/*
 * ao_wasapi_clockwatch: see ao_wasapi_clockwatch.h.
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

#include <math.h>

#include "ao_wasapi_clockwatch.h"

void clockwatch_restart(struct clockwatch *cw, bool running)
{
    *cw = (struct clockwatch){ .running = running };
}

int64_t clockwatch_feed(struct clockwatch *cw, int64_t now_ns,
                        int64_t period_ns)
{
    if (!cw->running || period_ns <= 0)
        return 0;
    int64_t gap_ns = cw->have_feed ? now_ns - cw->last_feed_ns : 0;
    cw->have_feed = true;
    cw->last_feed_ns = now_ns;
    return gap_ns > CLOCKWATCH_LATE * period_ns ? gap_ns : 0;
}

bool clockwatch_position(struct clockwatch *cw, int64_t time_ns, uint64_t pos,
                         uint64_t freq, double *step_ns)
{
    if (!cw->running || !freq)
        return false;
    if (!cw->have_base) {
        cw->have_base = true;
        cw->base_ns = time_ns;
        cw->base_pos = pos;
        cw->window_end_ns = time_ns + CLOCKWATCH_WINDOW_NS;
        cw->window_min_ns = 0;
        return false;
    }

    double lag_ns = (double)(time_ns - cw->base_ns)
                    - (double)(int64_t)(pos - cw->base_pos) * 1e9 / freq;
    if (time_ns < cw->window_end_ns) {
        if (lag_ns < cw->window_min_ns)
            cw->window_min_ns = lag_ns;
        return false;
    }

    // This reading closes the second and opens the next one.
    bool step = false;
    cw->windows++;
    if (cw->windows > CLOCKWATCH_SETTLE) {
        double change_ns = cw->window_min_ns - cw->ref_min_ns;
        if (cw->have_ref && fabs(change_ns) >= CLOCKWATCH_STEP_NS) {
            *step_ns = change_ns;
            step = true;
        }
        cw->have_ref = true;
        cw->ref_min_ns = cw->window_min_ns;
    }
    cw->window_end_ns = time_ns + CLOCKWATCH_WINDOW_NS;
    cw->window_min_ns = lag_ns;
    return step;
}
