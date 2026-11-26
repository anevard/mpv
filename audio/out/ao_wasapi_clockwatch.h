/*
 * ao_wasapi_clockwatch: watch the audio device's play clock against the
 * system clock, and the audio thread's feed events against the device period.
 *
 * The lag is the time since the stream started, on the system clock, less
 * the play time the device reports. Two crystals drift, so the lag creeps
 * (20 ppm is 0.02 ms a second); a device that loses or gains play time at
 * once moves it by a step that stays. The smallest lag of each second is
 * compared with the smallest of the second before: a position the device
 * updates only once a period lifts single readings, never the smallest.
 *
 * Pure C, no Windows or mpv headers, so a test program can drive it.
 *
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

#ifndef MP_AO_WASAPI_CLOCKWATCH_H_
#define MP_AO_WASAPI_CLOCKWATCH_H_

#include <stdbool.h>
#include <stdint.h>

#define CLOCKWATCH_WINDOW_NS 1000000000LL // the smallest lag is taken per second
#define CLOCKWATCH_STEP_NS   2000000.0    // a change this big between seconds
#define CLOCKWATCH_SETTLE    2            // seconds left out after each start
#define CLOCKWATCH_LATE      1.5          // a feed this many periods apart

struct clockwatch {
    bool running;           // false while stopped, paused or reset
    bool have_base;
    int64_t base_ns;        // the first reading's system time
    uint64_t base_pos;      // the first reading's device position
    int64_t window_end_ns;  // the current second ends here
    int windows;            // seconds closed since the start
    double window_min_ns;   // the smallest lag in the current second
    bool have_ref;
    double ref_min_ns;      // the smallest lag in the second before
    bool have_feed;
    int64_t last_feed_ns;   // the previous feed event's system time
};

// Every start (running = true), stop, pause and reset begins afresh.
void clockwatch_restart(struct clockwatch *cw, bool running);

// A feed event woke the audio thread at now_ns. Returns the time since the
// previous one when it is more than CLOCKWATCH_LATE periods, else 0.
int64_t clockwatch_feed(struct clockwatch *cw, int64_t now_ns,
                        int64_t period_ns);

// The device read its play position pos (in units of freq a second) at
// time_ns on the system clock. Returns true when the second just closed
// differs from the one before by CLOCKWATCH_STEP_NS or more, the change in
// *step_ns: positive when the device lost play time, negative when it gained.
bool clockwatch_position(struct clockwatch *cw, int64_t time_ns, uint64_t pos,
                         uint64_t freq, double *step_ns);

#endif
