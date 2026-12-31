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

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "aml_frames.h"
#include "aml_ioctl.h"
#include "common/common.h"
#include "common/msg.h"
#include "mpv_talloc.h"
#include "osdep/io.h"
#include "osdep/threads.h"
#include "osdep/timer.h"

#define DEVICE "/dev/video10"
#define DRIVER_NAME "amlvideo"

// The driver gives out no more pictures than this at a time.
#define MAX_OUT 16

// The decoder is woken after this time without a picture too. Nothing tells
// that the film is over, or that the chip needs more data for the next picture.
// The driver can also report a picture as ready and still not give it, for
// example while the display has too many waiting, and not tell when that is over.
#define RETRY_MS 10

// The driver takes a shown picture at the next refresh, and the display still
// reads the one before it until the refresh after that. When the decoder's port
// closes, the driver keeps only the picture it took last. The memory of the one
// before is cleared for the next decoder: what the display has not read of it by
// then turns green. So this is two refreshes, at 23.976 Hz, the slowest rate.
#define ON_SCREEN_MS 84

struct aml_frames {
    struct mp_log *log;
    int fd;
    int wakeup[2];
    mp_thread thread;
    atomic_int refs;            // one until close, and one for each picture not dropped

    mp_mutex lock;              // for all below, and for every call of the driver
    struct aml_frame *out[MAX_OUT];     // not given back to the driver, oldest first
    int num_out;
    int64_t shown_time;         // when the last one was given back to be shown, or 0
    void (*wake)(void *ctx);
    void *wake_ctx;
    bool wanted;                // the last take found none
    bool woken;                 // the driver reported one, and no take has asked for it yet
    bool refused;               // the driver did not give what it reported, or none may be taken
                                // yet: wake by the time alone, do not look at the device
    bool failed;
    bool closing;
};

static bool call_driver(int fd, unsigned long request, void *arg)
{
    int ret;
    do {
        ret = ioctl(fd, request, arg);
    } while (ret < 0 && errno == EINTR);
    return ret >= 0;
}

static void set_failed(struct aml_frames *f, const char *what)
{
    if (!f->failed)
        MP_ERR(f, "Cannot %s: %s\n", what, mp_strerror(errno));
    f->failed = true;
}

static void unblock_thread(struct aml_frames *f)
{
    (void)write(f->wakeup[1], &(char){0}, 1);
}

// Look for the next picture while one is wanted, and wake the decoder when one
// may be there or the time is over.
static MP_THREAD_VOID watch_device(void *arg)
{
    struct aml_frames *f = arg;
    mp_thread_set_name("amlogic/frames");

    mp_mutex_lock(&f->lock);
    while (!f->closing) {
        bool look = f->wanted && f->num_out < MAX_OUT;
        struct pollfd fds[2] = {
            {.fd = f->wakeup[0], .events = POLLIN},
            {.fd = look && !f->refused ? f->fd : -1, .events = POLLIN},
        };
        mp_mutex_unlock(&f->lock);
        int num = poll(fds, 2, look ? RETRY_MS : -1);
        if (num > 0 && fds[0].revents)
            mp_flush_wakeup_pipe(f->wakeup[0]);
        mp_mutex_lock(&f->lock);

        // An error wakes too: the next take reports it.
        bool ready = num > 0 && fds[1].revents;
        if (f->wanted && (ready || num == 0 || f->failed)) {
            f->wanted = false;
            f->woken = ready;
            if (f->wake)
                f->wake(f->wake_ctx);
        }
    }
    mp_mutex_unlock(&f->lock);
    MP_THREAD_RETURN();
}

struct aml_frames *aml_frames_open(struct mp_log *log)
{
    int fd = open(DEVICE, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        mp_err(log, "Cannot open %s: %s\n", DEVICE, mp_strerror(errno));
        return NULL;
    }
    struct v4l2_capability cap = {0};
    if (!call_driver(fd, VIDIOC_QUERYCAP, &cap) ||
        strncmp(cap.driver, DRIVER_NAME, sizeof(cap.driver)) != 0)
    {
        mp_err(log, "%s does not belong to the Amlogic decoder.\n", DEVICE);
        close(fd);
        return NULL;
    }

    struct aml_frames *f = talloc_zero(NULL, struct aml_frames);
    f->log = log;
    f->fd = fd;
    f->refs = 1;
    mp_mutex_init(&f->lock);
    bool have_pipe = mp_make_wakeup_pipe(f->wakeup) >= 0;
    if (!have_pipe || mp_thread_create(&f->thread, watch_device, f)) {
        MP_ERR(f, "Cannot start the thread for %s.\n", DEVICE);
        if (have_pipe) {
            close(f->wakeup[0]);
            close(f->wakeup[1]);
        }
        close(fd);
        mp_mutex_destroy(&f->lock);
        talloc_free(f);
        return NULL;
    }
    return f;
}

static void unref(struct aml_frames *f)
{
    if (atomic_fetch_sub(&f->refs, 1) == 1) {
        mp_mutex_destroy(&f->lock);
        talloc_free(f);
    }
}

// How many of the pictures that are out the driver does not know any more. After
// a fault in a film the VC-1 decoder starts again by itself, and the driver then
// forgets all that are out, without a word.
static int count_forgotten(struct aml_frames *f)
{
    int known = 0;
    return call_driver(f->fd, AML_IOC_GET_VFQ, &known) ? f->num_out - known : 0;
}

// Give the oldest pictures back, to be shown or dropped. The driver treats all
// up to the named one the same way, and also all others if it does not know it.
static bool give_back(struct aml_frames *f, int num, bool show)
{
    struct v4l2_buffer buf = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .index = f->out[num - 1]->index,
        .flags = show ? 0 : V4L2_BUF_FLAG_DONE,
    };
    bool ok = num <= count_forgotten(f) || call_driver(f->fd, VIDIOC_QBUF, &buf);
    if (!ok)
        set_failed(f, "give a picture back to the decoder");

    for (int n = 0; n < num; n++) {
        if (f->out[n]->dropped)
            talloc_free(f->out[n]);
    }
    bool was_full = f->num_out == MAX_OUT;
    f->num_out -= num;
    memmove(f->out, f->out + num, f->num_out * sizeof(f->out[0]));
    if (was_full || !ok)
        unblock_thread(f);
    return ok;
}

// Give the oldest pictures back as far as the caller is done with them.
static void give_back_dropped(struct aml_frames *f)
{
    int num = 0;
    while (num < f->num_out && f->out[num]->dropped)
        num++;
    if (num)
        give_back(f, num, false);
}

enum aml_take_result aml_frames_take(struct aml_frames *f, struct aml_frame **frame)
{
    enum aml_take_result result = AML_TAKE_LATER;
    struct v4l2_buffer buf = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    *frame = NULL;

    mp_mutex_lock(&f->lock);
    f->wanted = false;
    if (f->failed || f->closing) {
        result = AML_TAKE_FAILED;
    } else if (f->num_out == MAX_OUT) {
        f->wanted = true;
    } else if (call_driver(f->fd, VIDIOC_DQBUF, &buf)) {
        struct aml_frame *new = talloc_ptrtype(NULL, new);
        *new = (struct aml_frame){
            // The driver splits a 64 bit time between the two fields.
            .pts = (uint64_t)buf.timestamp.tv_sec << 32 | (uint32_t)buf.timestamp.tv_usec,
            // And it has no better place for the size.
            .w = buf.timecode.type,
            .h = buf.timecode.flags,
            .owner = f,
            .index = buf.index,
        };
        atomic_fetch_add(&f->refs, 1);
        f->out[f->num_out++] = new;
        f->woken = f->refused = false;
        *frame = new;
        result = AML_TAKEN;
    } else if (errno == EAGAIN) {
        f->refused = f->woken;
        f->woken = false;
        f->wanted = true;
        unblock_thread(f);
    } else {
        set_failed(f, "take a picture from the decoder");
        result = AML_TAKE_FAILED;
    }
    mp_mutex_unlock(&f->lock);
    return result;
}

void aml_frames_wake_later(struct aml_frames *f)
{
    mp_mutex_lock(&f->lock);
    f->wanted = f->refused = true;
    unblock_thread(f);
    mp_mutex_unlock(&f->lock);
}

// Return its place in the list, or -1 if the driver has it back already.
static int find_out(struct aml_frames *f, struct aml_frame *frame)
{
    for (int n = 0; n < f->num_out; n++) {
        if (f->out[n] == frame)
            return n;
    }
    return -1;
}

bool aml_frames_show(struct aml_frame *frame)
{
    struct aml_frames *f = frame->owner;
    bool shown = false;
    mp_mutex_lock(&f->lock);
    int n = find_out(f, frame);
    if (n > 0)
        give_back(f, n, false);
    if (n >= 0) {
        shown = give_back(f, 1, true);
        f->shown_time = mp_time_ns();
        give_back_dropped(f);
    }
    mp_mutex_unlock(&f->lock);
    return shown;
}

void aml_frames_drop(struct aml_frame *frame)
{
    struct aml_frames *f = frame->owner;
    mp_mutex_lock(&f->lock);
    if (find_out(f, frame) >= 0) {
        // It has to wait for the earlier ones, and is freed with them.
        frame->dropped = true;
        give_back_dropped(f);
    } else {
        talloc_free(frame);
    }
    mp_mutex_unlock(&f->lock);
    unref(f);
}

void aml_frames_new_run(struct aml_frames *f, void (*wake)(void *ctx), void *ctx)
{
    mp_mutex_lock(&f->lock);
    if (f->num_out)
        give_back(f, f->num_out, false);
    f->wanted = f->woken = f->refused = f->failed = false;
    f->wake = wake;
    f->wake_ctx = ctx;
    int64_t until = f->shown_time ? f->shown_time + MP_TIME_MS_TO_NS(ON_SCREEN_MS) : 0;
    mp_mutex_unlock(&f->lock);

    // No picture is out any more, so none can be shown while this waits.
    int64_t left = until - mp_time_ns();
    if (left > 0)
        mp_sleep_ns(left);
}

void aml_frames_close(struct aml_frames *f)
{
    if (!f)
        return;
    mp_mutex_lock(&f->lock);
    f->closing = true;
    mp_mutex_unlock(&f->lock);
    aml_frames_new_run(f, NULL, NULL);
    unblock_thread(f);
    mp_thread_join(f->thread);
    close(f->fd);
    close(f->wakeup[0]);
    close(f->wakeup[1]);
    unref(f);
}
