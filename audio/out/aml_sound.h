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

struct mp_log;
struct mpv_global;

// The sound card of the Amlogic video chips. What its devices play goes to the
// HDMI port, as PCM, unless the card's mixer said before that a bitstream
// comes, and which one.

// Is this card number of ALSA such a card?
bool aml_sound_is_card(int card);

// Will mpv's sound go to such a card? The options say so before anything is
// opened: ALSA is the only output named, by --ao or by --audio-device. Another
// one named behind it would get the bitstream that ALSA could not play.
bool aml_sound_is_output(struct mpv_global *global);

struct aml_sound {
    bool is_set;        // the mixer was set, for the card of that number
    int card;
    char device[32];    // ALSA's name of the device for a bitstream, else empty
};

// Set the mixer for a sound in this AF_FORMAT_*, before the device is opened.
// `name` is ALSA's name of the device that was asked for. On another card
// nothing is done. PCM goes to that device, a bitstream to s->device: only one
// device of the card takes it, and that one has to get it unchanged. Return
// false, with a line in the log, if the card cannot send this bitstream.
bool aml_sound_set(struct aml_sound *s, struct mp_log *log, const char *name,
                   int format, int channels);

// Set the mixer for PCM again, once the device is closed. This does nothing if
// aml_sound_set() did nothing.
void aml_sound_unset(struct aml_sound *s, struct mp_log *log);
