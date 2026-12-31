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
#include <math.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "aml_feed.h"
#include "aml_ioctl.h"
#include "aml_vfm.h"
#include "common/common.h"
#include "common/msg.h"
#include "mpv_talloc.h"
#include "osdep/io.h"

// No film that the chip can decode is wider or higher.
#define MAX_SIDE 8192

// Without a memory block for its data, the driver tries a few times to get one
// and then never again: it stays empty and still takes nothing.
#define MAX_EMPTY_TRIES 10

struct codec {
    const char *name;       // mpv's
    const char *device;
    enum aml_vformat vformat;
    uintptr_t param;        // 1: the times come from AML_SET_TSTAMP_US64
    enum aml_dec_format format;
    bool old;               // the port refuses AML_SET_FRAME_BASE_PATH
    bool two_layers;        // it is only for films with a second layer
};

// The driver decodes VC-1 only from a stream: it finds the pictures in it by
// their start codes, and their times by the place where each was written.
static const struct codec codecs[] = {
    {"mpeg2video", "/dev/amstream_vframe",     AML_VFORMAT_MPEG12, 0},
    {"h264",       "/dev/amstream_vframe",     AML_VFORMAT_H264,   1},
    {"hevc",       "/dev/amstream_hevc_frame", AML_VFORMAT_HEVC,   1},
    {"vc1",        "/dev/amstream_vbuf",       AML_VFORMAT_VC1,    0,
     AML_DEC_FORMAT_WVC1, .old = true},
    // The driver makes a second decoder only for a port that takes a stream.
    {"hevc",       "/dev/amstream_dves_hevc",  AML_VFORMAT_HEVC,   1, .two_layers = true},
};

struct aml_feed {
    struct mp_log *log;
    int fd;
    struct aml_vfm *vfm;    // the way of the decoded pictures, if the port has none
    bool time_given;        // the driver has the time of the picture being written
    size_t taken;           // and this many bytes of it
    int empty_tries;        // in a row: nothing was taken though the port is empty
    bool ended;
    bool failed;
};

static void set_failed(struct aml_feed *f, const char *what)
{
    MP_ERR(f, "Cannot %s: %s\n", what, mp_strerror(errno));
    f->failed = true;
}

static bool call_driver(struct aml_feed *f, unsigned long request, void *arg,
                        const char *what)
{
    int ret;
    do {
        ret = ioctl(f->fd, request, arg);
    } while (ret < 0 && errno == EINTR);
    if (ret < 0)
        set_failed(f, what);
    return ret >= 0;
}

static bool set(struct aml_feed *f, uint32_t cmd, uint64_t value, const char *what)
{
    struct aml_parm parm = {.data_64 = value, .cmd = cmd};
    return call_driver(f, AML_IOC_SET, &parm, what);
}

static const struct codec *find_codec(const char *name, bool two_layers)
{
    for (int n = 0; name && n < MP_ARRAY_SIZE(codecs); n++) {
        if (strcmp(codecs[n].name, name) == 0 && codecs[n].two_layers == two_layers)
            return &codecs[n];
    }
    return NULL;
}

// Return 0 if it is none of the two.
static uint32_t driver_path(enum aml_feed_path path)
{
    switch (path) {
    case AML_FEED_DEINTERLACE:      return AML_PATH_AMLVIDEO_AMVIDEO;
    case AML_FEED_NO_DEINTERLACE:   return AML_PATH_AMLVIDEO_FENCE;
    }
    return 0;
}

// The duration of a picture in 1/96000 s. A rate that no film has is unknown.
static unsigned int picture_duration(double fps)
{
    bool known = fps >= 1 && fps <= 240;
    return lrint(96000 / (known ? fps : 30000 / 1001.0));
}

static bool set_path(struct aml_feed *f, const struct codec *codec, enum aml_feed_path path)
{
    if (!codec->old) {
        return set(f, AML_SET_FRAME_BASE_PATH, driver_path(path),
                   "set the way of the decoded pictures");
    }
    f->vfm = aml_vfm_set(f->log, path == AML_FEED_DEINTERLACE ?
                         "amlvideo deinterlace amvideo" : "amlvideo amvideo");
    return f->vfm;
}

// The driver only stores what comes before AML_PORT_INIT.
static bool start_decoder(struct aml_feed *f, const struct codec *codec,
                          const struct aml_feed_params *params)
{
    struct aml_sysinfo info = {
        .format = codec->format,
        .width = params->w,
        .height = params->h,
        .rate = picture_duration(params->fps),
        .param = (void *)codec->param,
    };
    return set(f, AML_SET_VFORMAT, codec->vformat, "set the decoder's codec") &&
           call_driver(f, AML_IOC_SYSINFO, &info, "set the decoder's picture size") &&
           set_path(f, codec, params->path) &&
           set(f, AML_PORT_INIT, 0, "start the decoder");
}

struct aml_feed *aml_feed_open(struct mp_log *log, const struct aml_feed_params *params)
{
    const struct codec *codec = find_codec(params->codec, params->two_layers);
    if (!codec || !driver_path(params->path) || params->w <= 0 || params->h <= 0 ||
        params->w > MAX_SIDE || params->h > MAX_SIDE)
    {
        mp_err(log, "The video chip cannot decode %s, %dx%d, path %d.\n",
               params->codec ? params->codec : "(no codec)", params->w, params->h,
               params->path);
        return NULL;
    }

    // Without O_NONBLOCK a write to a full port waits.
    int fd = open(codec->device, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        mp_err(log, "Cannot open %s: %s\n", codec->device, mp_strerror(errno));
        return NULL;
    }

    struct aml_feed *f = talloc_zero(NULL, struct aml_feed);
    f->log = log;
    f->fd = fd;
    if (!start_decoder(f, codec, params)) {
        aml_feed_close(f);
        return NULL;
    }
    return f;
}

static bool read_status(struct aml_feed *f, struct aml_buf_status *status)
{
    struct aml_parm_ex parm = {.cmd = AML_GET_EX_VB_STATUS};
    if (!call_driver(f, AML_IOC_GET_EX, &parm, "read how full the decoder is"))
        return false;
    *status = parm.status;
    return true;
}

// The driver took nothing. With data in it that can last, for example in a
// pause; without any, only for a moment.
static enum aml_write_result nothing_taken(struct aml_feed *f)
{
    struct aml_buf_status status;
    if (!read_status(f, &status))
        return AML_WRITE_FAILED;
    f->empty_tries = status.data_len > 0 ? 0 : f->empty_tries + 1;
    if (f->empty_tries < MAX_EMPTY_TRIES)
        return AML_WRITE_LATER;
    MP_ERR(f, "The decoder is empty and takes no more data.\n");
    f->failed = true;
    return AML_WRITE_FAILED;
}

enum aml_write_result aml_feed_write(struct aml_feed *f, int64_t pts_us, bstr picture)
{
    if (f->failed)
        return AML_WRITE_FAILED;
    if (f->ended || picture.len <= f->taken) {
        MP_ERR(f, "Cannot decode a picture %s.\n",
               f->ended ? "after the end" : "without data");
        f->failed = true;
        return AML_WRITE_FAILED;
    }

    // The driver keeps the time until it takes the picture.
    if (!f->time_given && !set(f, AML_SET_TSTAMP_US64, pts_us, "set a picture's time"))
        return AML_WRITE_FAILED;
    f->time_given = true;

    ssize_t len;
    do {
        len = write(f->fd, picture.start + f->taken, picture.len - f->taken);
    } while (len < 0 && errno == EINTR);
    if (len == 0 || (len < 0 && errno == EAGAIN))
        return nothing_taken(f);
    if (len < 0) {
        set_failed(f, "write to the decoder");
        return AML_WRITE_FAILED;
    }

    f->empty_tries = 0;
    f->taken += len;
    if (f->taken < picture.len)
        return AML_WRITE_LATER;
    f->taken = 0;
    f->time_given = false;
    return AML_WRITTEN;
}

bool aml_feed_room(struct aml_feed *f, size_t size)
{
    struct aml_buf_status status;
    if (f->failed || !read_status(f, &status))
        return true;
    return status.data_len <= 0 || (status.free_len > 0 && size <= status.free_len);
}

bool aml_feed_get_level(struct aml_feed *f, struct aml_feed_level *level)
{
    struct aml_buf_status status = {0};
    bool ok = !f->failed && read_status(f, &status);
    *level = (struct aml_feed_level){
        .size = status.size,
        .data = status.data_len,
        .part = f->taken,
    };
    return ok;
}

bool aml_feed_end(struct aml_feed *f)
{
    if (!f->failed && !f->ended)
        f->ended = set(f, AML_SET_EOS, 1, "tell the decoder of the film's end");
    return !f->failed;
}

void aml_feed_close(struct aml_feed *f)
{
    if (!f)
        return;
    close(f->fd);
    aml_vfm_restore(f->vfm);
    talloc_free(f);
}
