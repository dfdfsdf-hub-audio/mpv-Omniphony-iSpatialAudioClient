/*
 * This file is part of mpv.
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * mpv is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with mpv.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <string.h>

#include <libavutil/avstring.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>

#include "chmap.h"
#include "chmap_avchannel.h"

/*
 * Do not cast mp_speaker_id to AVChannel: the numeric values currently
 * overlap for many channels, but the enums are separate APIs and may diverge.
 * Keep the mapping explicit so that unsupported mpv-only speakers are never
 * silently assigned an unrelated FFmpeg channel.
 */
static bool mp_speaker_to_av_channel(uint8_t speaker, enum AVChannel *channel,
                                     const char **custom_name)
{
    *custom_name = NULL;
    switch (speaker) {
    case MP_SPEAKER_ID_FL:   *channel = AV_CHAN_FRONT_LEFT; break;
    case MP_SPEAKER_ID_FR:   *channel = AV_CHAN_FRONT_RIGHT; break;
    case MP_SPEAKER_ID_FC:   *channel = AV_CHAN_FRONT_CENTER; break;
    case MP_SPEAKER_ID_LFE:  *channel = AV_CHAN_LOW_FREQUENCY; break;
    case MP_SPEAKER_ID_BL:   *channel = AV_CHAN_BACK_LEFT; break;
    case MP_SPEAKER_ID_BR:   *channel = AV_CHAN_BACK_RIGHT; break;
    case MP_SPEAKER_ID_FLC:  *channel = AV_CHAN_FRONT_LEFT_OF_CENTER; break;
    case MP_SPEAKER_ID_FRC:  *channel = AV_CHAN_FRONT_RIGHT_OF_CENTER; break;
    case MP_SPEAKER_ID_BC:   *channel = AV_CHAN_BACK_CENTER; break;
    case MP_SPEAKER_ID_SL:   *channel = AV_CHAN_SIDE_LEFT; break;
    case MP_SPEAKER_ID_SR:   *channel = AV_CHAN_SIDE_RIGHT; break;
    case MP_SPEAKER_ID_TC:   *channel = AV_CHAN_TOP_CENTER; break;
    case MP_SPEAKER_ID_TFL:  *channel = AV_CHAN_TOP_FRONT_LEFT; break;
    case MP_SPEAKER_ID_TFC:  *channel = AV_CHAN_TOP_FRONT_CENTER; break;
    case MP_SPEAKER_ID_TFR:  *channel = AV_CHAN_TOP_FRONT_RIGHT; break;
    case MP_SPEAKER_ID_TBL:  *channel = AV_CHAN_TOP_BACK_LEFT; break;
    case MP_SPEAKER_ID_TBC:  *channel = AV_CHAN_TOP_BACK_CENTER; break;
    case MP_SPEAKER_ID_TBR:  *channel = AV_CHAN_TOP_BACK_RIGHT; break;
    case MP_SPEAKER_ID_DL:   *channel = AV_CHAN_STEREO_LEFT; break;
    case MP_SPEAKER_ID_DR:   *channel = AV_CHAN_STEREO_RIGHT; break;
    case MP_SPEAKER_ID_WL:   *channel = AV_CHAN_WIDE_LEFT; break;
    case MP_SPEAKER_ID_WR:   *channel = AV_CHAN_WIDE_RIGHT; break;
    case MP_SPEAKER_ID_SDL:  *channel = AV_CHAN_SURROUND_DIRECT_LEFT; break;
    case MP_SPEAKER_ID_SDR:  *channel = AV_CHAN_SURROUND_DIRECT_RIGHT; break;
    case MP_SPEAKER_ID_LFE2: *channel = AV_CHAN_LOW_FREQUENCY_2; break;
    case MP_SPEAKER_ID_TSL:  *channel = AV_CHAN_TOP_SIDE_LEFT; break;
    case MP_SPEAKER_ID_TSR:  *channel = AV_CHAN_TOP_SIDE_RIGHT; break;
    case MP_SPEAKER_ID_BFC:  *channel = AV_CHAN_BOTTOM_FRONT_CENTER; break;
    case MP_SPEAKER_ID_BFL:  *channel = AV_CHAN_BOTTOM_FRONT_LEFT; break;
    case MP_SPEAKER_ID_BFR:  *channel = AV_CHAN_BOTTOM_FRONT_RIGHT; break;
    case MP_SPEAKER_ID_BBL:
        *channel = AV_CHAN_UNKNOWN;
        *custom_name = "BBL";
        break;
    case MP_SPEAKER_ID_BBR:
        *channel = AV_CHAN_UNKNOWN;
        *custom_name = "BBR";
        break;
    default:
        // Includes MP_SPEAKER_ID_NA.
        return false;
    }
    return true;
}

static bool mp_av_channel_to_speaker(const AVChannelCustom *channel,
                                     uint8_t *speaker)
{
    // FFmpeg 6.1 has no dedicated AVChannel IDs for Windows' bottom-back
    // speakers. Preserve those positions in AVChannelCustom.name while using
    // AV_CHAN_UNKNOWN as the channel ID.
    if (channel->id == AV_CHAN_UNKNOWN) {
        if (strcmp(channel->name, "BBL") == 0) {
            *speaker = MP_SPEAKER_ID_BBL;
            return true;
        }
        if (strcmp(channel->name, "BBR") == 0) {
            *speaker = MP_SPEAKER_ID_BBR;
            return true;
        }
        return false;
    }

    switch (channel->id) {
    case AV_CHAN_FRONT_LEFT:            *speaker = MP_SPEAKER_ID_FL; break;
    case AV_CHAN_FRONT_RIGHT:           *speaker = MP_SPEAKER_ID_FR; break;
    case AV_CHAN_FRONT_CENTER:          *speaker = MP_SPEAKER_ID_FC; break;
    case AV_CHAN_LOW_FREQUENCY:         *speaker = MP_SPEAKER_ID_LFE; break;
    case AV_CHAN_BACK_LEFT:             *speaker = MP_SPEAKER_ID_BL; break;
    case AV_CHAN_BACK_RIGHT:            *speaker = MP_SPEAKER_ID_BR; break;
    case AV_CHAN_FRONT_LEFT_OF_CENTER:  *speaker = MP_SPEAKER_ID_FLC; break;
    case AV_CHAN_FRONT_RIGHT_OF_CENTER: *speaker = MP_SPEAKER_ID_FRC; break;
    case AV_CHAN_BACK_CENTER:           *speaker = MP_SPEAKER_ID_BC; break;
    case AV_CHAN_SIDE_LEFT:             *speaker = MP_SPEAKER_ID_SL; break;
    case AV_CHAN_SIDE_RIGHT:            *speaker = MP_SPEAKER_ID_SR; break;
    case AV_CHAN_TOP_CENTER:            *speaker = MP_SPEAKER_ID_TC; break;
    case AV_CHAN_TOP_FRONT_LEFT:        *speaker = MP_SPEAKER_ID_TFL; break;
    case AV_CHAN_TOP_FRONT_CENTER:      *speaker = MP_SPEAKER_ID_TFC; break;
    case AV_CHAN_TOP_FRONT_RIGHT:       *speaker = MP_SPEAKER_ID_TFR; break;
    case AV_CHAN_TOP_BACK_LEFT:         *speaker = MP_SPEAKER_ID_TBL; break;
    case AV_CHAN_TOP_BACK_CENTER:       *speaker = MP_SPEAKER_ID_TBC; break;
    case AV_CHAN_TOP_BACK_RIGHT:        *speaker = MP_SPEAKER_ID_TBR; break;
    case AV_CHAN_STEREO_LEFT:           *speaker = MP_SPEAKER_ID_DL; break;
    case AV_CHAN_STEREO_RIGHT:          *speaker = MP_SPEAKER_ID_DR; break;
    case AV_CHAN_WIDE_LEFT:             *speaker = MP_SPEAKER_ID_WL; break;
    case AV_CHAN_WIDE_RIGHT:            *speaker = MP_SPEAKER_ID_WR; break;
    case AV_CHAN_SURROUND_DIRECT_LEFT:  *speaker = MP_SPEAKER_ID_SDL; break;
    case AV_CHAN_SURROUND_DIRECT_RIGHT: *speaker = MP_SPEAKER_ID_SDR; break;
    case AV_CHAN_LOW_FREQUENCY_2:       *speaker = MP_SPEAKER_ID_LFE2; break;
    case AV_CHAN_TOP_SIDE_LEFT:         *speaker = MP_SPEAKER_ID_TSL; break;
    case AV_CHAN_TOP_SIDE_RIGHT:        *speaker = MP_SPEAKER_ID_TSR; break;
    case AV_CHAN_BOTTOM_FRONT_CENTER:   *speaker = MP_SPEAKER_ID_BFC; break;
    case AV_CHAN_BOTTOM_FRONT_LEFT:     *speaker = MP_SPEAKER_ID_BFL; break;
    case AV_CHAN_BOTTOM_FRONT_RIGHT:    *speaker = MP_SPEAKER_ID_BFR; break;
    default:
        // Do not turn an unknown FFmpeg channel into a potentially misleading
        // speaker position. The caller can retain the channel count as UNSPEC.
        return false;
    }
    return true;
}

bool mp_chmap_from_av_layout(struct mp_chmap *dst, const AVChannelLayout *src)
{
    *dst = (struct mp_chmap) {0};

    switch (src->order) {
    case AV_CHANNEL_ORDER_UNSPEC:
        mp_chmap_from_channels(dst, src->nb_channels);
        return dst->num == src->nb_channels;
    case AV_CHANNEL_ORDER_NATIVE:
        mp_chmap_from_lavc(dst, src->u.mask);
        return dst->num == src->nb_channels;
    case AV_CHANNEL_ORDER_CUSTOM:
        if (!src->u.map || src->nb_channels <= 0 ||
            src->nb_channels > MP_NUM_CHANNELS)
            return false;
        dst->num = src->nb_channels;
        for (int n = 0; n < src->nb_channels; n++) {
            if (!mp_av_channel_to_speaker(&src->u.map[n],
                                          &dst->speaker[n])) {
                *dst = (struct mp_chmap) {0};
                return false;
            }
        }
        return mp_chmap_is_valid(dst);
    default:
        return false;
    }
}

void mp_chmap_to_av_layout(AVChannelLayout *dst, const struct mp_chmap *src)
{
    *dst = (AVChannelLayout){
        .order = AV_CHANNEL_ORDER_UNSPEC,
        .nb_channels = src->num,
    };

    if (!mp_chmap_is_valid(src) || mp_chmap_is_unknown(src))
        return;

    // Resolve every speaker before using a native mask. mp_chmap's
    // WAVEFORMATEXTENSIBLE-derived IDs include Windows-only extensions such
    // as BBL/BBR; their numeric values must not be mistaken for FFmpeg mask
    // bits merely because they are below 64.
    enum AVChannel channels[MP_NUM_CHANNELS];
    const char *custom_names[MP_NUM_CHANNELS];
    bool has_custom_names = false;
    for (int n = 0; n < src->num; n++) {
        if (!mp_speaker_to_av_channel(src->speaker[n], &channels[n],
                                      &custom_names[n]))
            return;
        has_custom_names |= custom_names[n] != NULL;
    }

    uint64_t mask = mp_chmap_to_lavc(src);
    if (mask && !has_custom_names) {
        av_channel_layout_from_mask(dst, mask);
        return;
    }

    // Native channel masks cannot express arbitrary speaker order. Use a
    // custom AVChannelLayout so layouts such as Omniphony's 9.1.6 retain
    // their per-channel speaker identities through libavfilter/libswresample.

    AVChannelCustom *map = av_calloc(src->num, sizeof(*map));
    if (!map)
        return;

    for (int n = 0; n < src->num; n++) {
        map[n].id = channels[n];
        if (custom_names[n])
            av_strlcpy(map[n].name, custom_names[n], sizeof(map[n].name));
    }

    *dst = (AVChannelLayout){
        .order = AV_CHANNEL_ORDER_CUSTOM,
        .nb_channels = src->num,
        .u.map = map,
    };

    if (!av_channel_layout_check(dst)) {
        av_channel_layout_uninit(dst);
        *dst = (AVChannelLayout){
            .order = AV_CHANNEL_ORDER_UNSPEC,
            .nb_channels = src->num,
        };
    }
}
