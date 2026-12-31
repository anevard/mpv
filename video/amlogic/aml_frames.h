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

struct mp_log;

// The decoded pictures: takes them from the driver and gives them back, shown
// or dropped, in the same order. Every call may come from any thread, but see
// aml_frames_close.
struct aml_frames;

// A picture that was taken. Its pixels stay in the driver.
struct aml_frame {
    int64_t pts;                // the time given to the decoder with it, in us
    int w, h;
    struct aml_frames *owner;   // from here on for aml_frames only
    uint32_t index;
    bool dropped;
};

// Return NULL if there is no such device, or if another program has it.
struct aml_frames *aml_frames_open(struct mp_log *log);

enum aml_take_result {
    AML_TAKEN,
    // None is ready: wake is called once when to try again, at the latest after
    // 10 ms, so that the caller can also look for the end or for a hang.
    // Or 16 are out: the same, but not before one of them is given back.
    AML_TAKE_LATER,
    AML_TAKE_FAILED,    // no more pictures before the next run
};

// Take the next picture. Never waits. The end of the film looks like
// AML_TAKE_LATER: the driver does not report it.
enum aml_take_result aml_frames_take(struct aml_frames *f, struct aml_frame **frame);

// For a caller that must not take a picture yet: wake is called once, after
// 10 ms and not before, also if a picture is ready. If 16 are out, the 10 ms
// begin when one of them is given back. After an error it is called at once.
void aml_frames_wake_later(struct aml_frames *f);

// Show the picture from the next refresh on; every earlier one is dropped.
// Return false and do nothing if it cannot be shown any more: it or a later one
// was shown already, or a new run has begun. It still has to be dropped.
bool aml_frames_show(struct aml_frame *frame);

// The caller is done with the picture, shown or not. Allowed after
// aml_frames_close too.
void aml_frames_drop(struct aml_frame *frame);

// Start anew for another film or after a seek: all pictures still out are
// dropped. Call it before the decoder port is closed or reset, and take nothing
// until the port is open again. Right after a picture was shown it waits, up to
// 84 ms, until the display reads only what the driver keeps at that close.
// wake may be NULL. It is called from another thread, must not call aml_frames,
// and is not called any more once the next aml_frames_new_run has returned.
void aml_frames_new_run(struct aml_frames *f, void (*wake)(void *ctx), void *ctx);

// Drop all pictures still out and close the device. NULL is allowed.
// No other thread may be in aml_frames_take or aml_frames_new_run by then: f is
// gone afterwards. A take that comes too late gets no picture.
void aml_frames_close(struct aml_frames *f);
