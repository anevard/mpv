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

#include <math.h>

#include "aml_times.h"
#include "common/common.h"
#include "misc/mp_assert.h"
#include "mpv_talloc.h"

// Added to every time. The driver takes 0 for "no time", but a film can begin
// at 0, and some begin a little below it.
#define SHIFT_S 1000
#define SHIFT_US (SHIFT_S * INT64_C(1000000))

// No film has a time as late as this.
#define TOO_LATE_S 1e9

int64_t aml_times_us(double pts)
{
    // False for NaN too.
    bool known = pts > -SHIFT_S && pts < TOO_LATE_S;
    return known ? llrint(pts * 1e6) + SHIFT_US : 0;
}

void aml_times_add(struct aml_times *t, double pts)
{
    mp_assert(!aml_times_full(t));
    t->written[t->num].us = aml_times_us(pts);
    t->written[t->num].pts = pts;
    t->num++;
}

// Return the place of the first one with this time, or -1.
static int find(const struct aml_times *t, int64_t us)
{
    for (int n = 0; n < t->num; n++) {
        if (t->written[n].us == us)
            return n;
    }
    return -1;
}

// Return the place of the one with the lowest time, or -1.
static int find_earliest(const struct aml_times *t)
{
    int first = t->num ? 0 : -1;
    for (int n = 1; n < t->num; n++) {
        if (t->written[n].us < t->written[first].us)
            first = n;
    }
    return first;
}

double aml_times_take(struct aml_times *t, int64_t us)
{
    double pts = us >= SHIFT_US ? (us - SHIFT_US) / 1e6 : MP_NOPTS_VALUE;
    int own = us ? find(t, us) : -1;
    if (own >= 0)
        pts = t->written[own].pts;

    // Those with an earlier time were left out, and so were those without a
    // time that were written before one that goes. Of two with the same time
    // only the first goes: the other one is still to come.
    bool any = false;
    for (int n = t->num - 1; n >= 0; n--) {
        int64_t written = t->written[n].us;
        if (written ? written < us || n == own : any) {
            MP_TARRAY_REMOVE_AT(t->written, t->num, n);
            any = true;
        }
    }

    if (any)
        return pts;

    // If there was none, it is the next of those written without a time. If
    // there is none of those either, and the driver counts from 0, then it has
    // lost all times after a fault in the film. The pictures still come out in
    // order, so this is the earliest one.
    int next = find(t, 0);
    if (next < 0 && us < SHIFT_US) {
        next = find_earliest(t);
        if (next >= 0)
            pts = t->written[next].pts;
    }
    if (next >= 0)
        MP_TARRAY_REMOVE_AT(t->written, t->num, next);
    return pts;
}

int aml_times_count(const struct aml_times *t)
{
    return t->num;
}

bool aml_times_full(const struct aml_times *t)
{
    return t->num == AML_TIMES_MAX;
}

void aml_times_reset(struct aml_times *t)
{
    t->num = 0;
}
