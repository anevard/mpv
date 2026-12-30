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
#include <stdint.h>

#define AML_TIMES_MAX 64

// The times of the pictures that were written to the decoder and did not come
// out yet. All zero is an empty list. For one thread.
struct aml_times {
    struct {
        int64_t us;             // 0 if it was written without a time
        double pts;
    } written[AML_TIMES_MAX];   // in the order of writing
    int num;
};

// The time to write with a picture that has this pts, never below 0. It is 0,
// the driver's "no time", for MP_NOPTS_VALUE and for what no film has.
int64_t aml_times_us(double pts);

// A picture was written, with the time aml_times_us(pts). Not allowed while the
// list is full.
void aml_times_add(struct aml_times *t, double pts);

// A picture came out with this time. Return its pts: exactly the one that was
// added, if the time is in the list. Else the driver has made the time up. Then
// it is turned into a pts, or MP_NOPTS_VALUE if that would be below 0: without
// any time from the film the driver counts from 0. If it does so though each
// picture was written with a time, this is the earliest one in the list.
// The picture leaves the list, and with it those that should have come out
// before it: the decoder left them out.
double aml_times_take(struct aml_times *t, int64_t us);

// How many pictures are still to come. After the end of the film was told to
// the decoder, 0 means that the last one is out.
int aml_times_count(const struct aml_times *t);

// True with AML_TIMES_MAX pictures: write no more until one is out.
bool aml_times_full(const struct aml_times *t);

// Forget all pictures, after a seek for example.
void aml_times_reset(struct aml_times *t);
