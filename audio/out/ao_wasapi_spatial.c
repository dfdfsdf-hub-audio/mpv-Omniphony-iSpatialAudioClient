/*
 * This file is part of mpv.
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * either version 2.1 of the License, or (at your option) any later version.
 *
 * mpv is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with mpv. If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdint.h>
#include <libavutil/mathematics.h>
#include <stdatomic.h>
#include <string.h>

#include <initguid.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <windows.h>
#include <spatialaudioclient.h>

#include "ao.h"
#include "ao_wasapi.h"
#include "audio/chmap_sel.h"
#include "audio/format.h"
#include "common/common.h"
#include "common/msg.h"
#include "internal.h"
#include "mpv_talloc.h"
#include "osdep/threads.h"
#include "osdep/timer.h"
#include "osdep/windows_utils.h"

/*
 * The Windows SDK declares these Spatial Audio IIDs as extern constants,
 * but does not provide their definitions in every SDK/toolchain combination.
 * Keep the interface identifiers local so the backend does not depend on
 * optional UUID import-library coverage.
 */
static const IID spatial_audio_client_iid = {
    0xbbf8e066, 0xaaaa, 0x49be,
    {0x9a, 0x4d, 0xfd, 0x2a, 0x85, 0x8e, 0xa2, 0x7f}
};

static const IID spatial_audio_object_render_stream_iid = {
    0xbab5f473, 0xb423, 0x477b,
    {0x85, 0xf5, 0xb5, 0xa3, 0x32, 0xa0, 0x41, 0x53}
};

struct spatial_object {
    AudioObjectType type;
    ISpatialAudioObject *object;
    bool dynamic;
    float x, y, z;
};

struct priv {
    mp_thread thread;
    HANDLE init_done;
    HANDLE command_event;
    HANDLE render_event;
    atomic_bool shutdown;
    atomic_bool reset_requested;
    atomic_bool running_requested;
    bool init_ok;
    bool started;

    LPWSTR device_id;
    IMMDevice *device;
    ISpatialAudioClient *client;
    ISpatialAudioObjectRenderStream *stream;
    IAudioClock *clock;

    UINT64 clock_frequency;
    UINT64 qpc_frequency;
    UINT64 last_clock_position;
    UINT64 last_clock_qpc;
    bool clock_sample_valid;

    WAVEFORMATEX *object_format;

    AudioObjectType native_mask;
    AudioObjectType static_mask;
    UINT32 max_dynamic_objects;
    UINT32 num_dynamic_objects;
    UINT32 max_frames;

    struct spatial_object objects[MP_NUM_CHANNELS];
    int num_objects;

    uint64_t submitted_frames;

    /* Runtime diagnostics; updated only by the spatial render thread. */
    UINT64 last_render_qpc;
    UINT64 stats_last_report_qpc;
    UINT64 render_period_total_qpc;
    UINT64 render_period_max_qpc;
    UINT64 render_time_total_qpc;
    UINT64 render_time_max_qpc;

    uint64_t render_events;
    uint64_t render_timeouts;
    uint64_t beginupdate_failures;
    uint64_t getbuffer_failures;
    uint64_t endupdate_failures;
    uint64_t invalid_frame_counts;
    uint64_t clock_getposition_failures;
    uint64_t clock_fallbacks;
    uint64_t clock_invalidations;

    UINT32 last_frames;
    UINT32 min_frames;
    UINT32 max_observed_frames;

    uint64_t slow_render_events;

    /* Optional MMCSS registration. */
    HMODULE avrt_module;
    HANDLE mmcss_handle;
    bool mmcss_registered;
};

static void reset_clock_sample(struct priv *p)
{
    p->last_clock_position = 0;
    p->last_clock_qpc = 0;
    p->clock_sample_valid = false;
}

typedef HANDLE (WINAPI *av_set_mm_thread_characteristics_fn)(
    LPCWSTR, LPDWORD);

typedef BOOL (WINAPI *av_set_mm_thread_priority_fn)(
    HANDLE, int);

typedef BOOL (WINAPI *av_revert_mm_thread_characteristics_fn)(
    HANDLE);

static void register_mmcss(struct ao *ao)
{
    struct priv *p = ao->priv;

    p->avrt_module = LoadLibraryW(L"avrt.dll");

    if (!p->avrt_module) {
        MP_VERBOSE(ao,
                   "MMCSS unavailable: avrt.dll could not be loaded.\n");
        return;
    }

    av_set_mm_thread_characteristics_fn set_characteristics =
        (av_set_mm_thread_characteristics_fn)GetProcAddress(
            p->avrt_module, "AvSetMmThreadCharacteristicsW");

    av_set_mm_thread_priority_fn set_priority =
        (av_set_mm_thread_priority_fn)GetProcAddress(
            p->avrt_module, "AvSetMmThreadPriority");

    if (!set_characteristics) {
        MP_VERBOSE(ao,
                   "MMCSS unavailable: registration API not found.\n");
        return;
    }

    DWORD task_index = 0;
    bool pro_audio_task = true;

    p->mmcss_handle =
        set_characteristics(L"Pro Audio", &task_index);

    if (!p->mmcss_handle) {
        pro_audio_task = false;
        p->mmcss_handle =
            set_characteristics(L"Audio", &task_index);
    }

    if (!p->mmcss_handle) {
        MP_VERBOSE(ao,
                   "MMCSS registration failed: %lu.\n",
                   GetLastError());
        return;
    }

    p->mmcss_registered = true;

    /* AVRT_PRIORITY_HIGH is 1. Avoid CRITICAL priority. */
    if (set_priority &&
        !set_priority(p->mmcss_handle, 1))
    {
        MP_VERBOSE(ao,
                   "Setting MMCSS thread priority failed: %lu.\n",
                   GetLastError());
    }

    MP_INFO(ao,
            "Registered render thread with MMCSS (%s task).\n",
            pro_audio_task ? "Pro Audio" : "Audio");
}

static void unregister_mmcss(struct ao *ao)
{
    struct priv *p = ao->priv;

    if (p->mmcss_handle && p->avrt_module) {
        av_revert_mm_thread_characteristics_fn revert =
            (av_revert_mm_thread_characteristics_fn)GetProcAddress(
                p->avrt_module,
                "AvRevertMmThreadCharacteristics");

        if (revert)
            revert(p->mmcss_handle);
    }

    p->mmcss_handle = NULL;
    p->mmcss_registered = false;

    if (p->avrt_module) {
        FreeLibrary(p->avrt_module);
        p->avrt_module = NULL;
    }
}

/* Map mpv speaker IDs to Windows static spatial-audio objects. */
static AudioObjectType speaker_to_object(int speaker)
{
    switch (speaker) {
    case MP_SPEAKER_ID_FL:  return AudioObjectType_FrontLeft;
    case MP_SPEAKER_ID_FR:  return AudioObjectType_FrontRight;
    case MP_SPEAKER_ID_FC:  return AudioObjectType_FrontCenter;
    case MP_SPEAKER_ID_LFE: return AudioObjectType_LowFrequency;
    case MP_SPEAKER_ID_SL:  return AudioObjectType_SideLeft;
    case MP_SPEAKER_ID_SR:  return AudioObjectType_SideRight;
    case MP_SPEAKER_ID_BL:  return AudioObjectType_BackLeft;
    case MP_SPEAKER_ID_BR:  return AudioObjectType_BackRight;
    case MP_SPEAKER_ID_BC:  return AudioObjectType_BackCenter;
    case MP_SPEAKER_ID_TFL: return AudioObjectType_TopFrontLeft;
    case MP_SPEAKER_ID_TFR: return AudioObjectType_TopFrontRight;
    case MP_SPEAKER_ID_TBL: return AudioObjectType_TopBackLeft;
    case MP_SPEAKER_ID_TBR: return AudioObjectType_TopBackRight;
    case MP_SPEAKER_ID_BFL: return AudioObjectType_BottomFrontLeft;
    case MP_SPEAKER_ID_BFR: return AudioObjectType_BottomFrontRight;
    case MP_SPEAKER_ID_BBL: return AudioObjectType_BottomBackLeft;
    case MP_SPEAKER_ID_BBR: return AudioObjectType_BottomBackRight;
    default:                return AudioObjectType_None;
    }
}

/* Convert Omniphony normalized coordinates (x right, y front, z up)
 * to Windows Spatial Audio metres (x right, y up, z behind).
 * The bundled 9.1.6 layout uses a 1 metre radius. */
static bool speaker_dynamic_position(int speaker, float *x, float *y, float *z)
{
    switch (speaker) {
    case MP_SPEAKER_ID_WL:  *x = -1.0f; *y = 0.0f; *z = -0.5f; return true;
    case MP_SPEAKER_ID_WR:  *x =  1.0f; *y = 0.0f; *z = -0.5f; return true;
    case MP_SPEAKER_ID_TSL: *x = -1.0f; *y = 1.0f; *z =  0.0f; return true;
    case MP_SPEAKER_ID_TSR: *x =  1.0f; *y = 1.0f; *z =  0.0f; return true;
    default: return false;
    }
}

static bool mask_has(AudioObjectType mask, AudioObjectType value)
{
    return value != AudioObjectType_None &&
           (((UINT32)mask & (UINT32)value) == (UINT32)value);
}

static void release_objects(struct ao *ao)
{
    struct priv *p = ao->priv;

    for (int n = 0; n < p->num_objects; n++) {
        if (p->objects[n].object) {
            ISpatialAudioObject_Release(p->objects[n].object);
            p->objects[n].object = NULL;
        }
    }
}

static bool stop_stream(struct ao *ao)
{
    struct priv *p = ao->priv;

    if (!p->stream || !p->started) {
        reset_clock_sample(p);
        return true;
    }

    HRESULT hr =
        ISpatialAudioObjectRenderStream_Stop(p->stream);

    p->started = false;
    reset_clock_sample(p);

    if (FAILED(hr)) {
        MP_ERR(ao,
               "Stopping the spatial audio stream failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    return true;
}

static bool reset_stream(struct ao *ao)
{
    struct priv *p = ao->priv;

    if (!stop_stream(ao))
        return false;

    HRESULT hr =
        ISpatialAudioObjectRenderStream_Reset(p->stream);

    release_objects(ao);

    p->submitted_frames = 0;
    reset_clock_sample(p);

    if (FAILED(hr)) {
        MP_ERR(ao,
               "Resetting the spatial audio stream failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    return true;
}

static bool start_stream(struct ao *ao)
{
    struct priv *p = ao->priv;

    if (p->started)
        return true;

    HRESULT hr =
        ISpatialAudioObjectRenderStream_Start(p->stream);

    if (FAILED(hr)) {
        MP_ERR(ao,
               "Starting the spatial audio stream failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    p->started = true;
    reset_clock_sample(p);

    return true;
}

static void release_spatial(struct ao *ao)
{
    struct priv *p = ao->priv;

    if (p->stream) {
        stop_stream(ao);
        ISpatialAudioObjectRenderStream_Reset(p->stream);
    }

    release_objects(ao);
    p->num_objects = 0;

    if (p->clock) {
        IAudioClock_Release(p->clock);
        p->clock = NULL;
    }

    if (p->stream) {
        ISpatialAudioObjectRenderStream_Release(p->stream);
        p->stream = NULL;
    }

    if (p->object_format) {
        CoTaskMemFree(p->object_format);
        p->object_format = NULL;
    }

    if (p->client) {
        ISpatialAudioClient_Release(p->client);
        p->client = NULL;
    }

    if (p->device) {
        IMMDevice_Release(p->device);
        p->device = NULL;
    }

    talloc_free(p->device_id);
    p->device_id = NULL;
}

static bool is_float32_object_format(const WAVEFORMATEX *format)
{
    if (format->nChannels != 1 ||
        format->wBitsPerSample != 32)
        return false;

    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
        return true;

    if (format->wFormatTag != WAVE_FORMAT_EXTENSIBLE ||
        format->cbSize <
            sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
        return false;

    static const GUID ieee_float_subtype = {
        WAVE_FORMAT_IEEE_FLOAT, 0x0000, 0x0010,
        {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71},
    };

    const WAVEFORMATEXTENSIBLE *ext =
        (const WAVEFORMATEXTENSIBLE *)format;

    return memcmp(&ext->SubFormat,
                  &ieee_float_subtype,
                  sizeof(ieee_float_subtype)) == 0;
}

static bool select_object_format(struct ao *ao)
{
    struct priv *p = ao->priv;
    IAudioFormatEnumerator *formats = NULL;

    HRESULT hr =
        ISpatialAudioClient_GetSupportedAudioObjectFormatEnumerator(
            p->client, &formats);

    if (FAILED(hr) || !formats) {
        MP_ERR(ao,
               "Enumerating spatial audio formats failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    UINT32 count = 0;
    hr = IAudioFormatEnumerator_GetCount(formats, &count);

    if (SUCCEEDED(hr)) {
        for (UINT32 n = 0; n < count; n++) {
            WAVEFORMATEX *format = NULL;

            hr = IAudioFormatEnumerator_GetFormat(
                formats, n, &format);

            if (FAILED(hr))
                break;

            if (format && is_float32_object_format(format)) {
                p->object_format = format;
                break;
            }

            CoTaskMemFree(format);
        }
    }

    IAudioFormatEnumerator_Release(formats);

    if (FAILED(hr)) {
        MP_ERR(ao,
               "Reading a spatial audio format failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    if (!p->object_format) {
        MP_ERR(ao,
               "No mono 32-bit float spatial audio format is available.\n");
        return false;
    }

    return true;
}

static bool select_channel_layout(struct ao *ao)
{
    struct priv *p = ao->priv;
    struct mp_chmap_sel sel = {.tmp = ao};

    for (int speaker = 0; speaker < MP_SPEAKER_ID_COUNT; speaker++) {
        AudioObjectType type = speaker_to_object(speaker);
        float x, y, z;
        bool dynamic = speaker_dynamic_position(speaker, &x, &y, &z);

        if (mask_has(p->native_mask, type) ||
            (dynamic && p->max_dynamic_objects >= 4))
            mp_chmap_sel_add_speaker(&sel, speaker);
    }

    // If the endpoint cannot represent all four dynamic channels required by
    // 9.1.6, preserve the static speakers from the requested layout instead
    // of allowing the generic fallback to collapse the output to stereo.
    if (p->max_dynamic_objects < 4) {
        struct mp_chmap fallback = {0};

        for (int n = 0; n < ao->channels.num; n++) {
            int speaker = ao->channels.speaker[n];
            float x, y, z;

            if (speaker_dynamic_position(speaker, &x, &y, &z))
                continue;

            AudioObjectType type = speaker_to_object(speaker);
            if (mask_has(p->native_mask, type) &&
                fallback.num < MP_NUM_CHANNELS)
                fallback.speaker[fallback.num++] = speaker;
        }

        if (fallback.num)
            mp_chmap_sel_add_map(&sel, &fallback);
    }

    if (!ao_chmap_sel_adjust(ao, &sel, &ao->channels)) {
        MP_ERR(ao,
               "The spatial renderer can't represent the requested "
               "channel layout.\n");
        return false;
    }

    p->static_mask = AudioObjectType_None;
    p->num_objects = ao->channels.num;
    p->num_dynamic_objects = 0;

    for (int n = 0; n < p->num_objects; n++) {
        int speaker = ao->channels.speaker[n];
        AudioObjectType type = speaker_to_object(speaker);
        float x = 0, y = 0, z = 0;
        bool dynamic = speaker_dynamic_position(speaker, &x, &y, &z);

        if (dynamic) {
            if (p->max_dynamic_objects < 4) {
                MP_ERR(ao, "9.1.6 needs four dynamic objects; endpoint maximum is %u.\n",
                       p->max_dynamic_objects);
                return false;
            }
            p->objects[n].type = AudioObjectType_Dynamic;
            p->objects[n].dynamic = true;
            p->num_dynamic_objects++;
            p->objects[n].x = x;
            p->objects[n].y = y;
            p->objects[n].z = z;
        } else {
            if (!mask_has(p->native_mask, type)) {
                MP_ERR(ao,
                       "The spatial renderer doesn't expose speaker %d.\n",
                       speaker);
                return false;
            }
            p->objects[n].type = type;
            p->objects[n].dynamic = false;
            p->static_mask = (AudioObjectType)(
                (UINT32)p->static_mask | (UINT32)type
            );
        }
    }

    return true;
}

static bool activate_spatial(struct ao *ao)
{
    struct priv *p = ao->priv;

    p->device_id = wasapi_find_deviceID(ao);

    if (!p->device_id)
        return false;

    if (!wasapi_load_device(ao->log,
                            &p->device,
                            p->device_id))
        return false;

    HRESULT hr = IMMDevice_Activate(
        p->device,
        &spatial_audio_client_iid,
        CLSCTX_INPROC_SERVER,
        NULL,
        (void **)&p->client
    );

    if (FAILED(hr)) {
        MP_ERR(ao,
               "Activating Windows Spatial Audio failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    if (!select_object_format(ao))
        return false;

    hr = ISpatialAudioClient_GetNativeStaticObjectTypeMask(
        p->client, &p->native_mask);

    if (FAILED(hr)) {
        MP_ERR(ao,
               "Querying static spatial audio objects failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    hr = ISpatialAudioClient_GetMaxDynamicObjectCount(
        p->client, &p->max_dynamic_objects);
    if (FAILED(hr)) {
        MP_ERR(ao, "Querying maximum dynamic objects failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    if (!select_channel_layout(ao))
        return false;

    ao->samplerate = p->object_format->nSamplesPerSec;
    ao->format = AF_FORMAT_FLOATP;

    hr = ISpatialAudioClient_GetMaxFrameCount(
        p->client,
        p->object_format,
        &p->max_frames
    );

    if (FAILED(hr) || p->max_frames == 0) {
        MP_ERR(ao,
               "Querying the spatial audio buffer size failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    MP_INFO(ao,
            "Spatial Audio buffer capacity: %u frames (%.3f ms at %u Hz).\n",
            p->max_frames,
            (double)p->max_frames * 1000.0 / ao->samplerate,
            ao->samplerate);

    SpatialAudioObjectRenderStreamActivationParams params = {
        .ObjectFormat = p->object_format,
        .StaticObjectTypeMask = p->static_mask,
        .MinDynamicObjectCount = p->num_dynamic_objects,
        .MaxDynamicObjectCount = p->num_dynamic_objects,
        .Category = AudioCategory_Movie,
        .EventHandle = p->render_event,
        .NotifyObject = NULL,
    };

    PROPVARIANT activation = {0};
    activation.vt = VT_BLOB;
    activation.blob.cbSize = sizeof(params);
    activation.blob.pBlobData = (BYTE *)&params;

    hr = ISpatialAudioClient_ActivateSpatialAudioStream(
        p->client,
        &activation,
        &spatial_audio_object_render_stream_iid,
        (void **)&p->stream
    );

    if (FAILED(hr) || !p->stream) {
        MP_ERR(ao,
               "Activating the spatial audio stream failed: %s\n",
               mp_HRESULT_to_str(hr));
        return false;
    }

    hr = ISpatialAudioObjectRenderStream_GetService(
        p->stream,
        &IID_IAudioClock,
        (void **)&p->clock
    );

    if (SUCCEEDED(hr) && p->clock) {
        hr = IAudioClock_GetFrequency(
            p->clock, &p->clock_frequency);

        if (FAILED(hr) || p->clock_frequency == 0) {
            IAudioClock_Release(p->clock);
            p->clock = NULL;
            p->clock_frequency = 0;
        }
    }

    LARGE_INTEGER qpc_frequency;

    if (QueryPerformanceFrequency(&qpc_frequency) &&
        qpc_frequency.QuadPart > 0)
    {
        p->qpc_frequency = (UINT64)qpc_frequency.QuadPart;
    } else {
        p->qpc_frequency = 0;
    }

    reset_clock_sample(p);

    if (p->clock &&
        p->clock_frequency &&
        p->qpc_frequency)
    {
        MP_DBG(ao,
               "IAudioClock enabled: frequency=%llu, QPC frequency=%llu.\n",
               (unsigned long long)p->clock_frequency,
               (unsigned long long)p->qpc_frequency);
    } else {
        MP_VERBOSE(ao,
                   "IAudioClock/QPC unavailable; using buffer-based "
                   "output-time estimation.\n");
    }

    MP_INFO(ao,
            "Using Windows Spatial Audio: %s at %d Hz "
            "(%d channel objects; endpoint dynamic maximum %u).\n",
            mp_chmap_to_str(&ao->channels),
            ao->samplerate,
            p->num_objects,
            p->max_dynamic_objects);

    return true;
}

static bool get_qpc_time_100ns(struct priv *p, UINT64 *time)
{
    LARGE_INTEGER counter;

    if (!p->qpc_frequency ||
        !QueryPerformanceCounter(&counter) ||
        counter.QuadPart < 0)
        return false;

    *time = (UINT64)av_rescale(
        counter.QuadPart,
        10000000,
        (int64_t)p->qpc_frequency
    );

    return true;
}

static double estimate_played_frames(
    struct ao *ao,
    UINT64 position,
    UINT64 qpc_position,
    bool have_qpc)
{
    struct priv *p = ao->priv;

    double played =
        (double)position * ao->samplerate /
        (double)p->clock_frequency;

    UINT64 now_qpc = 0;

    if (have_qpc &&
        get_qpc_time_100ns(p, &now_qpc) &&
        now_qpc >= qpc_position)
    {
        UINT64 elapsed_100ns = now_qpc - qpc_position;

        if (elapsed_100ns < 10ULL * 10000000ULL) {
            played +=
                (double)elapsed_100ns *
                ao->samplerate / 10000000.0;
        }
    }

    return played;
}

static int64_t estimate_output_time(struct ao *ao, UINT32 frames)
{
    struct priv *p = ao->priv;

    double queued_frames = frames;

    if (p->clock && p->clock_frequency) {
        UINT64 position = 0;
        UINT64 qpc_position = 0;

        HRESULT hr = IAudioClock_GetPosition(
            p->clock,
            &position,
            &qpc_position
        );

        bool have_sample = SUCCEEDED(hr);

        if (!have_sample) {
            p->clock_getposition_failures++;
            p->clock_fallbacks++;
        }

        if (have_sample) {
            p->last_clock_position = position;
            p->last_clock_qpc = qpc_position;
            p->clock_sample_valid = true;
        } else {
            MP_TRACE(ao,
                     "IAudioClock_GetPosition failed: %s; "
                     "using the last valid clock sample if available.\n",
                     mp_HRESULT_to_str(hr));

            if (p->clock_sample_valid) {
                position = p->last_clock_position;
                qpc_position = p->last_clock_qpc;

                UINT64 now_qpc = 0;

                if (!get_qpc_time_100ns(p, &now_qpc) ||
                    now_qpc < qpc_position ||
                    now_qpc - qpc_position >= 10ULL * 10000000ULL)
                {
                    reset_clock_sample(p);
                    p->clock_invalidations++;
                } else {
                    have_sample = true;
                }
            }
        }

        if (have_sample) {
            double played = estimate_played_frames(
                ao,
                position,
                qpc_position,
                p->qpc_frequency != 0
            );

            if (played > (double)p->submitted_frames)
                played = (double)p->submitted_frames;

            if ((double)p->submitted_frames > played) {
                queued_frames +=
                    (double)p->submitted_frames - played;
            }
        } else {
            queued_frames += frames;
        }
    } else {
        p->clock_fallbacks++;
        queued_frames += frames;
    }

    return mp_time_ns() +
        (int64_t)(
            queued_frames * 1000000000.0 /
            ao->samplerate
        );
}

static bool get_qpc_counter(UINT64 *value)
{
    LARGE_INTEGER counter;

    if (!QueryPerformanceCounter(&counter) ||
        counter.QuadPart < 0)
        return false;

    *value = (UINT64)counter.QuadPart;
    return true;
}

static double qpc_ticks_to_ms(struct priv *p, UINT64 ticks)
{
    if (!p->qpc_frequency)
        return 0.0;

    return (double)ticks * 1000.0 /
           (double)p->qpc_frequency;
}

static void report_spatial_stats(struct ao *ao, bool force)
{
    struct priv *p = ao->priv;
    UINT64 now = 0;

    if (!p->qpc_frequency ||
        !get_qpc_counter(&now))
        return;

    if (!p->stats_last_report_qpc) {
        p->stats_last_report_qpc = now;

        if (!force)
            return;
    }

    if (!force &&
        (now < p->stats_last_report_qpc ||
         now - p->stats_last_report_qpc <
             p->qpc_frequency * 5))
        return;

    p->stats_last_report_qpc = now;

    double avg_period_ms = 0.0;
    double avg_processing_ms = 0.0;

    if (p->render_events > 1) {
        avg_period_ms = qpc_ticks_to_ms(
            p,
            p->render_period_total_qpc /
                (p->render_events - 1));
    }

    if (p->render_events > 0) {
        avg_processing_ms = qpc_ticks_to_ms(
            p,
            p->render_time_total_qpc /
                p->render_events);
    }

    MP_VERBOSE(ao,
        "WASAPI Spatial diagnostics:\n"
        "  Buffer frames: capacity=%u, last=%u, min=%u, max=%u\n"
        "  Render: events=%llu, period avg/max=%.3f/%.3f ms, "
        "processing avg/max=%.3f/%.3f ms\n"
        "  Failures: timeouts=%llu, Begin=%llu, GetBuffer=%llu, "
        "EndUpdate=%llu, invalid-frames=%llu\n"
        "  Audio clock: GetPosition failures=%llu, fallbacks=%llu, "
        "invalidations=%llu\n"
        "  Scheduling: MMCSS=%s, slow-render-events=%llu\n",
        p->max_frames,
        p->last_frames,
        p->min_frames == UINT32_MAX ? 0 : p->min_frames,
        p->max_observed_frames,
        (unsigned long long)p->render_events,
        avg_period_ms,
        qpc_ticks_to_ms(p, p->render_period_max_qpc),
        avg_processing_ms,
        qpc_ticks_to_ms(p, p->render_time_max_qpc),
        (unsigned long long)p->render_timeouts,
        (unsigned long long)p->beginupdate_failures,
        (unsigned long long)p->getbuffer_failures,
        (unsigned long long)p->endupdate_failures,
        (unsigned long long)p->invalid_frame_counts,
        (unsigned long long)p->clock_getposition_failures,
        (unsigned long long)p->clock_fallbacks,
        (unsigned long long)p->clock_invalidations,
        p->mmcss_registered ? "active" : "unavailable",
        (unsigned long long)p->slow_render_events);
}

static bool feed_spatial(struct ao *ao)
{
    struct priv *p = ao->priv;

    UINT64 render_start_qpc = 0;
    UINT64 render_end_qpc = 0;

    bool have_render_start =
        get_qpc_counter(&render_start_qpc);

    if (have_render_start) {
        if (p->last_render_qpc &&
            render_start_qpc >= p->last_render_qpc)
        {
            UINT64 period =
                render_start_qpc - p->last_render_qpc;

            p->render_period_total_qpc += period;

            if (period > p->render_period_max_qpc)
                p->render_period_max_qpc = period;
        }

        p->last_render_qpc = render_start_qpc;
    }

    UINT32 available_dynamic = 0;
    UINT32 frames = 0;

    HRESULT hr =
        ISpatialAudioObjectRenderStream_BeginUpdatingAudioObjects(
            p->stream,
            &available_dynamic,
            &frames
        );

    if (FAILED(hr)) {
        p->beginupdate_failures++;

        MP_ERR(ao,
               "Starting a spatial audio update failed: %s\n",
               mp_HRESULT_to_str(hr));

        report_spatial_stats(ao, false);
        return false;
    }

    p->last_frames = frames;

    if (frames > 0 && frames <= p->max_frames) {
        if (frames < p->min_frames)
            p->min_frames = frames;

        if (frames > p->max_observed_frames)
            p->max_observed_frames = frames;
    } else {
        p->invalid_frame_counts++;
    }

    void *planes[MP_NUM_CHANNELS] = {0};

    bool valid =
        frames > 0 && frames <= p->max_frames;

    for (int n = 0; valid && n < p->num_objects; n++) {
        if (!p->objects[n].object) {
            if (p->objects[n].dynamic && available_dynamic == 0) {
                MP_ERR(ao, "No dynamic object slot is available for channel %d.\n", n);
                valid = false;
                break;
            }

            hr =
                ISpatialAudioObjectRenderStream_ActivateSpatialAudioObject(
                    p->stream,
                    p->objects[n].type,
                    &p->objects[n].object
                );

            if (FAILED(hr) || !p->objects[n].object) {
                MP_ERR(ao,
                       "Activating spatial object %d failed: %s\n",
                       n, mp_HRESULT_to_str(hr));
                valid = false;
                break;
            }
            if (p->objects[n].dynamic)
                available_dynamic--;
        }

        if (p->objects[n].dynamic) {
            hr = ISpatialAudioObject_SetPosition(
                p->objects[n].object,
                p->objects[n].x, p->objects[n].y, p->objects[n].z);
            if (FAILED(hr)) {
                MP_ERR(ao, "Setting dynamic object position %d failed: %s\n",
                       n, mp_HRESULT_to_str(hr));
                valid = false;
                break;
            }
        }

        BYTE *buffer = NULL;
        UINT32 bytes = 0;

        hr = ISpatialAudioObject_GetBuffer(
            p->objects[n].object,
            &buffer,
            &bytes
        );

        if (FAILED(hr) ||
            !buffer ||
            bytes < frames * sizeof(float))
        {
            p->getbuffer_failures++;

            MP_ERR(ao,
                   "Getting the buffer for spatial object %d failed: %s\n",
                   n,
                   mp_HRESULT_to_str(hr));

            valid = false;
            break;
        }

        planes[n] = buffer;
    }

    bool eof = false;

    if (valid) {
        ao_read_data(
            ao,
            planes,
            frames,
            estimate_output_time(ao, frames),
            &eof,
            true,
            true
        );
    }

    hr =
        ISpatialAudioObjectRenderStream_EndUpdatingAudioObjects(
            p->stream
        );

    if (FAILED(hr)) {
        p->endupdate_failures++;

        MP_ERR(ao,
               "Finishing a spatial audio update failed: %s\n",
               mp_HRESULT_to_str(hr));

        valid = false;
    }

    if (valid)
        p->submitted_frames += frames;

    if (have_render_start &&
        get_qpc_counter(&render_end_qpc) &&
        render_end_qpc >= render_start_qpc)
    {
        UINT64 duration =
            render_end_qpc - render_start_qpc;

        p->render_time_total_qpc += duration;

        if (duration > p->render_time_max_qpc)
            p->render_time_max_qpc = duration;

        p->render_events++;

        /*
         * Flag work consuming at least 80% of this callback's
         * audio period. This is diagnostic, not proof of underrun.
         */
        if (ao->samplerate > 0 &&
            frames > 0 &&
            p->qpc_frequency > 0)
        {
            double budget_ticks =
                (double)frames * p->qpc_frequency /
                (double)ao->samplerate;

            if ((double)duration >= budget_ticks * 0.80)
                p->slow_render_events++;
        }
    }

    report_spatial_stats(ao, false);

    if (eof)
        ao_stop_streaming(ao);

    return valid;
}

static bool process_requests(struct ao *ao)
{
    struct priv *p = ao->priv;

    if (atomic_load(&p->shutdown))
        return false;

    if (atomic_exchange(&p->reset_requested, false) &&
        !reset_stream(ao))
        return false;

    bool should_run =
        atomic_load(&p->running_requested);

    if (should_run && !p->started)
        return start_stream(ao);

    if (!should_run && p->started)
        return stop_stream(ao);

    return true;
}

static MP_THREAD_VOID spatial_thread(void *ctx)
{
    struct ao *ao = ctx;
    struct priv *p = ao->priv;

    mp_thread_set_name("ao/wasapi-spatial");

    register_mmcss(ao);

    HRESULT co_hr =
        CoInitializeEx(NULL, COINIT_MULTITHREADED);

    p->init_ok =
        SUCCEEDED(co_hr) && activate_spatial(ao);

    SetEvent(p->init_done);

    if (!p->init_ok)
        goto done;

    int render_timeouts = 0;

    HANDLE waits[] = {
        p->command_event,
        p->render_event
    };

    while (true) {
        DWORD timeout =
            p->started ? 100 : INFINITE;

        DWORD result = WaitForMultipleObjects(
            MP_ARRAY_SIZE(waits),
            waits,
            false,
            timeout
        );

        if (result == WAIT_OBJECT_0) {
            render_timeouts = 0;

            if (!process_requests(ao))
                break;

        } else if (result == WAIT_OBJECT_0 + 1) {
            render_timeouts = 0;

            if (p->started && !feed_spatial(ao)) {
                ao_request_reload(ao);
                break;
            }

        } else if (result == WAIT_TIMEOUT) {
            p->render_timeouts++;

            if (++render_timeouts >= 10) {
                MP_WARN(ao,
                        "The spatial audio render event stopped. "
                        "Reloading the audio output.\n");

                ao_request_reload(ao);
                break;
            }

        } else {
            MP_ERR(ao,
                   "Waiting for the spatial audio stream failed: %lu\n",
                   GetLastError());

            ao_request_reload(ao);
            break;
        }
    }

done:
    report_spatial_stats(ao, true);

    release_spatial(ao);
    unregister_mmcss(ao);

    if (SUCCEEDED(co_hr))
        CoUninitialize();

    MP_THREAD_RETURN();
}

static void signal_requests(struct ao *ao)
{
    struct priv *p = ao->priv;

    SetEvent(p->command_event);
}

static void uninit(struct ao *ao)
{
    struct priv *p = ao->priv;

    if (p->thread) {
        atomic_store(&p->shutdown, true);

        signal_requests(ao);

        mp_thread_join(p->thread);
        p->thread = NULL;
    }

    if (p->init_done) {
        CloseHandle(p->init_done);
        p->init_done = NULL;
    }

    if (p->command_event) {
        CloseHandle(p->command_event);
        p->command_event = NULL;
    }

    if (p->render_event) {
        CloseHandle(p->render_event);
        p->render_event = NULL;
    }
}

static int init(struct ao *ao)
{
    struct priv *p = ao->priv;

    if ((ao->init_flags & AO_INIT_EXCLUSIVE) ||
        af_fmt_is_spdif(ao->format))
    {
        MP_ERR(ao,
               "Windows Spatial Audio accepts decoded PCM only and "
               "doesn't support exclusive mode.\n");
        return -1;
    }

    p->init_done =
        CreateEventW(NULL, false, false, NULL);

    p->command_event =
        CreateEventW(NULL, false, false, NULL);

    p->render_event =
        CreateEventW(NULL, false, false, NULL);

    if (!p->init_done ||
        !p->command_event ||
        !p->render_event)
    {
        MP_ERR(ao,
               "Creating spatial audio events failed.\n");

        uninit(ao);
        return -1;
    }

    atomic_store(&p->shutdown, false);
    atomic_store(&p->reset_requested, false);
    atomic_store(&p->running_requested, false);

    reset_clock_sample(p);

    p->last_render_qpc = 0;
    p->stats_last_report_qpc = 0;

    p->render_period_total_qpc = 0;
    p->render_period_max_qpc = 0;
    p->render_time_total_qpc = 0;
    p->render_time_max_qpc = 0;

    p->render_events = 0;
    p->render_timeouts = 0;
    p->beginupdate_failures = 0;
    p->getbuffer_failures = 0;
    p->endupdate_failures = 0;
    p->invalid_frame_counts = 0;

    p->clock_getposition_failures = 0;
    p->clock_fallbacks = 0;
    p->clock_invalidations = 0;

    p->last_frames = 0;
    p->min_frames = UINT32_MAX;
    p->max_observed_frames = 0;

    p->slow_render_events = 0;

    p->avrt_module = NULL;
    p->mmcss_handle = NULL;
    p->mmcss_registered = false;

    if (mp_thread_create(&p->thread,
                         spatial_thread,
                         ao))
    {
        MP_ERR(ao,
               "Creating the spatial audio thread failed.\n");

        uninit(ao);
        return -1;
    }

    DWORD result =
        WaitForSingleObject(p->init_done, 15000);

    if (result != WAIT_OBJECT_0 || !p->init_ok) {
        if (result == WAIT_TIMEOUT) {
            MP_ERR(ao,
                   "Windows Spatial Audio initialization timed out.\n");
        }

        uninit(ao);
        return -1;
    }

    return 0;
}

static void reset(struct ao *ao)
{
    struct priv *p = ao->priv;

    atomic_store(&p->running_requested, false);
    atomic_store(&p->reset_requested, true);

    signal_requests(ao);
}

static void start(struct ao *ao)
{
    struct priv *p = ao->priv;

    atomic_store(&p->running_requested, true);

    signal_requests(ao);
}

static bool set_pause(struct ao *ao, bool paused)
{
    struct priv *p = ao->priv;

    atomic_store(&p->running_requested, !paused);

    signal_requests(ao);

    return true;
}

const struct ao_driver audio_out_wasapi_spatial = {
    .description = "Windows Spatial Audio output",
    .name = "wasapi-spatial",
    .init = init,
    .uninit = uninit,
    .reset = reset,
    .start = start,
    .set_pause = set_pause,
    .list_devs = wasapi_list_devs,
    .priv_size = sizeof(struct priv),
};
