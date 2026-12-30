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

// A mode the display accepts.
struct aml_mode {
    int w, h;
    int rate;           // whole number of refreshes per second, 24 also for 23.976
    bool interlaced;
};

struct aml_mode_choice {
    int index;          // in the list
    bool fractional;    // run it at 1000/1001 of its rate
};

// Pick the mode for a film. A width or rate of 0 means unknown.
// With max_1080p, a mode wider or higher than 1920x1080 is never picked.
// Return false if the list has no mode that can be used.
bool aml_mode_choose(const struct aml_mode *modes, int num_modes,
                     int film_w, int film_h, double film_fps, bool max_1080p,
                     struct aml_mode_choice *out);

// The mode's exact rate.
double aml_mode_hz(const struct aml_mode *mode, bool fractional);
