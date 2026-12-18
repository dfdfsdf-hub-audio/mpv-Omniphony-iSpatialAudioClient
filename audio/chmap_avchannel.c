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

#include <string.h>

#include "chmap.h"
#include "chmap_avchannel.h"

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
        if (src->nb_channels > MP_NUM_CHANNELS || !src->u.map)
            return false;
        dst->num = src->nb_channels;
        for (int n = 0; n < dst->num; n++) {
            const AVChannelCustom *channel = &src->u.map[n];
            if (channel->id == AV_CHAN_UNKNOWN) {
                if (strcmp(channel->name, "bbl") == 0)
                    dst->speaker[n] = MP_SPEAKER_ID_BBL;
                else if (strcmp(channel->name, "bbr") == 0)
                    dst->speaker[n] = MP_SPEAKER_ID_BBR;
                else
                    dst->speaker[n] = MP_SPEAKER_ID_NA;
            } else if (channel->id >= 0 && channel->id < 64) {
                dst->speaker[n] = channel->id;
            } else {
                return false;
            }
        }
        return mp_chmap_is_valid(dst);
    default:
        // TODO: handle custom layouts
        return false;
    }
}

void mp_chmap_to_av_layout(AVChannelLayout *dst, const struct mp_chmap *src)
{
    av_channel_layout_uninit(dst);
    *dst = (AVChannelLayout){
        .order = AV_CHANNEL_ORDER_UNSPEC,
        .nb_channels = src->num,
    };

    if (mp_chmap_is_unknown(src))
        return;

    if (mp_chmap_is_lavc(src)) {
        av_channel_layout_from_mask(dst, mp_chmap_to_lavc(src));
        return;
    }

    // Preserve non-native speaker order and mpv-only speakers (such as the
    // Windows Spatial Audio bottom-back channels) in a custom AV layout.
    if (av_channel_layout_custom_init(dst, src->num) < 0)
        return;

    for (int n = 0; n < src->num; n++) {
        int speaker = src->speaker[n];
        if (speaker == MP_SPEAKER_ID_BBL) {
            dst->u.map[n].id = AV_CHAN_UNKNOWN;
            memcpy(dst->u.map[n].name, "bbl", sizeof("bbl"));
        } else if (speaker == MP_SPEAKER_ID_BBR) {
            dst->u.map[n].id = AV_CHAN_UNKNOWN;
            memcpy(dst->u.map[n].name, "bbr", sizeof("bbr"));
        } else if (speaker == MP_SPEAKER_ID_NA) {
            dst->u.map[n].id = AV_CHAN_UNKNOWN;
        } else if (speaker < 64) {
            dst->u.map[n].id = speaker;
        } else {
            dst->u.map[n].id = AV_CHAN_UNKNOWN;
        }
    }
}
