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
#include <string.h>
#include <unistd.h>

#include "aml_sysfs.h"
#include "common/common.h"
#include "common/msg.h"
#include "misc/bstr.h"
#include "mpv_talloc.h"

// The kernel gives a /sys value at most one page.
#define MAX_VALUE 4096

struct saved_value {
    char *path;
    char *first;
};

struct aml_sysfs {
    struct mp_log *log;
    struct saved_value *saved;
    int num_saved;
};

struct aml_sysfs *aml_sysfs_create(void *ta_parent, struct mp_log *log)
{
    struct aml_sysfs *s = talloc_zero(ta_parent, struct aml_sysfs);
    s->log = log;
    return s;
}

char *aml_sysfs_get(void *ta_parent, const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    char buf[MAX_VALUE];
    ssize_t len;
    do {
        len = read(fd, buf, sizeof(buf));
    } while (len < 0 && errno == EINTR);
    close(fd);
    if (len < 0)
        return NULL;
    return bstrto0(ta_parent, bstr_strip((bstr){buf, len}));
}

// A driver takes a value only as one whole write.
static bool write_value(struct aml_sysfs *s, const char *path, bstr value)
{
    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
    ssize_t len = -1;
    if (fd >= 0) {
        do {
            len = write(fd, value.start, value.len);
        } while (len < 0 && errno == EINTR);
    }
    int err = errno;
    if (fd >= 0)
        close(fd);
    if (len != value.len) {
        MP_ERR(s, "Cannot write '%.*s' to %s: %s\n", BSTR_P(value), path,
               len < 0 ? mp_strerror(err) : "not all was taken");
        return false;
    }
    MP_VERBOSE(s, "%s = %.*s\n", path, BSTR_P(value));
    return true;
}

bool aml_sysfs_set(struct aml_sysfs *s, const char *path, const char *value)
{
    bool known = false;
    for (int n = 0; n < s->num_saved; n++)
        known |= strcmp(s->saved[n].path, path) == 0;

    if (known)
        return write_value(s, path, bstr0(value));

    char *first = aml_sysfs_get(s, path);
    // An empty value cannot be put back: a write of nothing changes nothing.
    if (!first || !first[0]) {
        MP_ERR(s, "%s %s, so it is left as it is.\n", path,
               first ? "reads as empty" : "cannot be read");
        talloc_free(first);
        return false;
    }
    // What was never changed is not put back: that would only fail once more.
    if (!write_value(s, path, bstr0(value))) {
        talloc_free(first);
        return false;
    }
    struct saved_value saved = {talloc_strdup(s, path), first};
    MP_TARRAY_APPEND(s, s->saved, s->num_saved, saved);
    return true;
}

// Some settings read as "1: enabled" or "1:full stretch" but are written as
// "1". The whole display reads as "0 0 -1 -1" but is written as "0 0 0 0".
static bstr writable_form(const char *text)
{
    bstr all = bstr0(text);
    int digits = bstrspn(all, "0123456789");
    if (digits && bstr_startswith0(bstr_cut(all, digits), ":"))
        return bstr_splice(all, 0, digits);
    return bstr_equals0(all, "0 0 -1 -1") ? bstr0("0 0 0 0") : all;
}

void aml_sysfs_restore_all(struct aml_sysfs *s)
{
    while (s->num_saved) {
        struct saved_value saved = s->saved[--s->num_saved];
        write_value(s, saved.path, writable_form(saved.first));
        talloc_free(saved.path);
        talloc_free(saved.first);
    }
}
