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

#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>

#include "chmap.h"
#include "chmap_avchannel.h"

static bool mp_speaker_to_av_channel(uint8_t speaker, enum AVChannel *channel)
{
    char name[32];

    if (speaker >= MP_SPEAKER_ID_NA)
        return false;

    enum AVChannel id = (enum AVChannel)speaker;
    if (av_channel_name(name, sizeof(name), id) < 0)
        return false;

    *channel = id;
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
            enum AVChannel id = src->u.map[n].id;
            char name[32];
            if (id >= 0 && id < MP_SPEAKER_ID_NA &&
                av_channel_name(name, sizeof(name), id) >= 0)
                dst->speaker[n] = id;
            else
                dst->speaker[n] = MP_SPEAKER_ID_NA;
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

    uint64_t mask = mp_chmap_to_lavc(src);
    if (mask) {
        av_channel_layout_from_mask(dst, mask);
        return;
    }

    // Native channel masks cannot express arbitrary speaker order. Use a
    // custom AVChannelLayout so layouts such as Omniphony's 9.1.6 retain
    // their per-channel speaker identities through libavfilter/libswresample.
    enum AVChannel channels[MP_NUM_CHANNELS];
    for (int n = 0; n < src->num; n++) {
        if (!mp_speaker_to_av_channel(src->speaker[n], &channels[n]))
            return;
    }

    AVChannelCustom *map = av_calloc(src->num, sizeof(*map));
    if (!map)
        return;

    for (int n = 0; n < src->num; n++)
        map[n].id = channels[n];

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
