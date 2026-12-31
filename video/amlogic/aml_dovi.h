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

#include <stdbool.h>

#include "aml_layer.h"

struct aml_display;
struct aml_display_caps;
struct aml_mode;
struct aml_sysfs;
struct mp_log;

// Whether films go through the Dolby Vision part of the chip, and as what they
// leave the port. All calls come from the thread that has the display:
//
//  1. aml_dovi_create, once, when the display is open.
//  2. aml_dovi_begin for each film, before its decoder port is opened and with
//     the one of the film before closed; not again after a seek.
//  3. The film's display mode is set as for any film.
//  4. aml_dovi_commit_now, before the film's first picture and then after each
//     picture that the chip was given.
//  5. aml_dovi_end, once, with the last decoder port closed and before the
//     display is closed and struct aml_sysfs puts its values back.
//
// If 2 switches Dolby Vision on or off, the screen is black from then on to the
// film's first picture. If 5 does, it stays black.
struct aml_dovi;

// What to do with a film.
struct aml_dovi_choice {
    bool on;            // it goes through that part of the chip
    bool passed_on;     // and leaves the port as Dolby Vision
    bool two_layers;    // its second layer needs a decoder of its own
    int ll_policy, policy, mode;    // see enum aml_display_switch
    const char *why;
};

// The rule by itself; it changes nothing. profile is the film's, 0 if it is
// not Dolby Vision. layer counts only for profile 7. mode is the one that the
// film will be sent in, NULL if that is unknown. supported: the driver says that
// the device can do it.
struct aml_dovi_choice aml_dovi_choose(int profile, enum aml_layer layer,
                                       const struct aml_mode *mode,
                                       const struct aml_display_caps *caps,
                                       bool supported, bool force_sdr, bool always);

// Changes nothing yet. With force_sdr every film leaves the port as SDR. always
// is for tests: a display that takes no Dolby Vision gets what the chip makes of
// the film, also if its base layer could be played. For others it changes nothing.
struct aml_dovi *aml_dovi_create(void *ta_parent, struct mp_log *log,
                                 struct aml_display *display, struct aml_sysfs *s,
                                 bool force_sdr, bool always);

// Get the chip ready for a film. If it returns true, HEVC unit 62 has to stay
// in the film, and 63 for profile 7, whose full second layer also needs the port
// for two decoders; if not, 62 and 63 are taken out as ever.
// Between two films that both go through Dolby Vision it writes nothing, unless
// only one of them leaves the port as that or has a full second layer. Before
// the first of them and after the last it switches the video layer off until the
// next picture. The latter can take 1 s, and so can the first if another player
// left Dolby Vision on. The rest as for aml_dovi_choose: the mode is not set yet.
bool aml_dovi_begin(struct aml_dovi *dovi, int profile, enum aml_layer layer,
                    const struct aml_mode *mode);

// True if the port has the wrong colour format for the film and the time has
// come to correct it: call aml_display_commit_again then, at once. It is true
// once for a film at most, also if that fails.
bool aml_dovi_commit_now(struct aml_dovi *dovi);

// Switch Dolby Vision off if a film left it on, and put back what the driver had
// at aml_dovi_create. If the port still has its colour format, aml_display_close
// corrects that with the mode it puts back.
void aml_dovi_end(struct aml_dovi *dovi);
