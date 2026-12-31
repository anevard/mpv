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
#include <stddef.h>
#include <stdint.h>

#include "misc/bstr.h"

struct mp_log;

// The decoder's port: takes the film's pictures as aml_bitstream makes them.
// They come out again through aml_frames. For one thread.
struct aml_feed;

// Whether the pictures go through the driver's deinterlacer. There is no
// default: 0 is refused.
enum aml_feed_path {
    AML_FEED_DEINTERLACE = 1,
    AML_FEED_NO_DEINTERLACE,
};

struct aml_feed_params {
    const char *codec;          // mpv's name: mpeg2video, h264, hevc or vc1
    int w, h;
    double fps;                 // whole pictures, not fields; 0 if unknown
    enum aml_feed_path path;
    // Only for hevc: the pictures have a second layer of Dolby Vision in them,
    // and the driver sets a second decoder to it.
    bool two_layers;
};

// Start a decoder. Return NULL, with one line in the log, if it is refused.
// Waits up to 2 s while another program has the decoder.
struct aml_feed *aml_feed_open(struct mp_log *log, const struct aml_feed_params *params);

enum aml_write_result {
    AML_WRITTEN,
    AML_WRITE_LATER,    // not all of it is taken: call again with the same picture
    AML_WRITE_FAILED,   // of no use any more, one line is in the log: close it
};

// Write one whole picture with its time in us. Never waits, and nothing tells
// when to try again: wait for a decoded picture or some ms between two tries.
// AML_WRITE_LATER can last as long as the port has data that is not decoded.
// An empty picture, or one after aml_feed_end, is a failure.
enum aml_write_result aml_feed_write(struct aml_feed *f, int64_t pts_us, bstr picture);

// Whether to write a picture of this size now, or to let the decoder use up
// some data first. Only advice: the port takes more than it says. An empty one
// has room for any picture. True after a failure too: the next write tells.
bool aml_feed_room(struct aml_feed *f, size_t size);

// How full the port's buffer is, in bytes.
struct aml_feed_level {
    int size;       // 0 while the driver has no memory for it
    int data;       // what is in it and not decoded yet
    size_t part;    // so much of a picture was taken, and the rest is to be written
};

// Return false if the port has failed.
bool aml_feed_get_level(struct aml_feed *f, struct aml_feed_level *level);

// The last picture is written: the decoder gives out all it still holds.
// Return false if the port has failed.
bool aml_feed_end(struct aml_feed *f);

// Can take 2 s if the chip hangs. NULL is allowed.
void aml_feed_close(struct aml_feed *f);
