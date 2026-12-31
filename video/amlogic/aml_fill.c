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

#include <stdint.h>
#include <stdio.h>

#include "aml_fill.h"
#include "aml_sysfs.h"
#include "aml_times.h"
#include "mpv_talloc.h"

#define DRIVER_LEVEL "/sys/module/amvdec_h265/parameters/pre_decode_buf_level"

// In percent of the port's size.
#define START_ABOVE 90
#define WRITE_BELOW 95
#define LOW 10

// The driver's level while pictures are taken, in bytes.
#define PLAY_LEVEL 0x1000

// With a low bit rate the port is never full. So many waiting pictures are
// enough to take one from a port that is low.
#define MANY_WAITING (AML_TIMES_MAX / 2)

struct aml_fill {
    struct aml_sysfs *sysfs;
    struct aml_fill_rule rule;
    int driver_level;           // the last one that was set, -1 if none was
};

struct aml_fill_answer aml_fill_decide(struct aml_fill_rule *rule,
                                       const struct aml_feed_level *level,
                                       size_t next, int waiting)
{
    int64_t size = level->size, data = level->data;
    int64_t with_next = data + (int64_t)next - (int64_t)level->part;
    bool low = size <= 0 || data * 100 <= size * LOW;
    bool full = waiting >= AML_TIMES_MAX;

    // A short film, or one with a low bit rate, does not fill the port.
    if (rule->ended || full || (size > 0 && with_next * 100 > size * START_ABOVE))
        rule->started = true;

    struct aml_fill_answer answer = {
        // The decoder cannot go on with half a picture, so its rest always goes in.
        .write = !rule->ended && !full &&
                 (low || level->part || with_next * 100 < size * WRITE_BELOW),
        .take = rule->started && (rule->ended || !low || waiting >= MANY_WAITING),
        .driver_level = PLAY_LEVEL,
    };
    if (!rule->started) {
        answer.driver_level = size * LOW / 100;
    } else if (rule->ended || (!answer.write && data < PLAY_LEVEL)) {
        // The driver would wait for data that does not come.
        answer.driver_level = 0;
    }
    return answer;
}

struct aml_fill *aml_fill_create(struct mp_log *log)
{
    struct aml_fill *f = talloc_zero(NULL, struct aml_fill);
    f->sysfs = aml_sysfs_create(f, log);
    f->driver_level = -1;
    return f;
}

// Each level is tried only once, so that a failure does not fill the log.
static void set_driver_level(struct aml_fill *f, int level)
{
    if (level == f->driver_level)
        return;
    f->driver_level = level;
    char text[20];
    snprintf(text, sizeof(text), "%d", level);
    aml_sysfs_set(f->sysfs, DRIVER_LEVEL, text);
}

struct aml_fill_answer aml_fill_ask(struct aml_fill *f, const struct aml_feed_level *level,
                                    size_t next, int waiting)
{
    struct aml_fill_answer answer = aml_fill_decide(&f->rule, level, next, waiting);
    set_driver_level(f, answer.driver_level);
    return answer;
}

void aml_fill_end(struct aml_fill *f)
{
    f->rule.ended = true;
    set_driver_level(f, 0);
}

void aml_fill_close(struct aml_fill *f)
{
    if (!f)
        return;
    aml_sysfs_restore_all(f->sysfs);
    talloc_free(f);
}
