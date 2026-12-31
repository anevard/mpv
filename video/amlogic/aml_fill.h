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

#include "aml_feed.h"

struct mp_log;

// How full to keep the driver's port for two decoders. It is filled before the
// first picture is taken, and it is not to run empty before the film's end.

// All zero for a port that was just opened.
struct aml_fill_rule {
    bool started;       // pictures are taken from now on
    bool ended;         // the film's last picture is written
};

struct aml_fill_answer {
    bool write;         // the next picture may be written, or the rest of it
    bool take;          // a decoded picture may be taken
    int driver_level;   // the driver decodes only with so many bytes in the port
};

// The rule alone, without any device. next is the size of the whole picture
// that is to be written, 0 if there is none yet. waiting is how many were
// written and are not out: aml_times_count.
// One of the two is always allowed.
struct aml_fill_answer aml_fill_decide(struct aml_fill_rule *rule,
                                       const struct aml_feed_level *level,
                                       size_t next, int waiting);

// The rule for one opened port, which also tells the driver its level. For one
// thread.
struct aml_fill;

// Never fails. Changes nothing yet.
struct aml_fill *aml_fill_create(struct mp_log *log);

// Ask before every write, the first one too, and before every take. If the
// driver's level cannot be set, there is a line in the log and the answer is
// the same.
struct aml_fill_answer aml_fill_ask(struct aml_fill *f, const struct aml_feed_level *level,
                                    size_t next, int waiting);

// The last picture is written. Call it before aml_feed_end: that wakes the
// driver only once, and it must not wait for more data then.
void aml_fill_end(struct aml_fill *f);

// Put the driver's level back as it was found. NULL is allowed.
void aml_fill_close(struct aml_fill *f);
