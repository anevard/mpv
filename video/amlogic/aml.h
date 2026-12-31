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

#pragma once

#include "video/amlogic/aml_feed.h"
#include "video/amlogic/aml_layer.h"
#include "video/hwdec.h"

struct aml_frames;
struct mp_decoder_fns;
struct vo;

// What the output has to know of a film before it gets its first picture.
struct aml_film {
    int dovi_profile;   // that of Dolby Vision, 0 for a film without it
    enum aml_layer dovi_layer;  // the second layer of one of profile 7
    int w, h;           // these and the rate as for aml_mode_choose
    double fps;
    bool none;          // there is no film after all; the others are 0 then
};

// What the output has for the decoder. It is in the output's list of devices,
// under IMGFMT_AMLOGIC, for as long as the output is there.
struct aml {
    struct mp_hwdec_ctx hwdec;  // the entry in that list, so it comes first
    struct aml_frames *frames;  // NULL if the device could not be opened
    enum aml_feed_path path;

    // Get the chip ready for a film, before its decoder port is opened and with
    // the one of the film before closed; not again after a seek. Return whether
    // the metadata of Dolby Vision have to stay in the film, with the second
    // layer if its profile is 7. The decoder may ask
    // from any thread but the output's. Without an answer in time it is false,
    // and the film plays as its base layer. If the film cannot be played, call
    // it once more, with none.
    bool (*begin_film)(struct aml *aml, const struct aml_film *film);
    struct vo *vo;
};

// The only decoder whose pictures this output can show.
extern const struct mp_decoder_fns vd_amlogic;
