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

#include <string.h>

#include "aml_sysfs.h"
#include "aml_vfm.h"
#include "common/msg.h"
#include "misc/bstr.h"
#include "mpv_talloc.h"

#define MAP "/sys/class/vfm/map"

struct aml_vfm {
    struct aml_sysfs *sysfs;    // only writes: the map is not written as it reads
    char *found;                // the parts of the way that was there, NULL if none was
};

// The map has a line for each way: "[00]  default { decoder(0) amvideo}". The
// number behind a part says whether it is in use.
static char *find_default(void *ta_parent, const char *map)
{
    static const char begin[] = " default { ";
    const char *line = strstr(map, begin);
    if (!line)
        return NULL;
    bstr parts = bstr0(line + strlen(begin)), rest;
    bstr_split_tok(parts, "}", &parts, &rest);
    char *way = talloc_strdup(ta_parent, "");
    while (parts.len) {
        bstr part = bstr_split(parts, " ", &parts);
        bstr_split_tok(part, "(", &part, &rest);
        if (part.len)
            way = talloc_asprintf_append(way, "%s%.*s", way[0] ? " " : "", BSTR_P(part));
    }
    return way;
}

// The driver keeps a way that is there, so the old one goes first.
static bool write_default(struct aml_vfm *v, const char *way)
{
    bool ok = aml_sysfs_set(v->sysfs, MAP, "rm default");
    if (way) {
        char *add = talloc_asprintf(NULL, "add default %s", way);
        ok = aml_sysfs_set(v->sysfs, MAP, add);
        talloc_free(add);
    }
    return ok;
}

struct aml_vfm *aml_vfm_set(struct mp_log *log, const char *parts)
{
    struct aml_vfm *v = talloc_zero(NULL, struct aml_vfm);
    v->sysfs = aml_sysfs_create(v, log);
    char *map = aml_sysfs_get(v, MAP);
    if (!map) {
        mp_err(log, "Cannot read %s.\n", MAP);
        talloc_free(v);
        return NULL;
    }
    v->found = find_default(v, map);
    char *way = talloc_asprintf(v, "decoder %s", parts);
    if (!write_default(v, way)) {
        aml_vfm_restore(v);
        return NULL;
    }
    return v;
}

void aml_vfm_restore(struct aml_vfm *v)
{
    if (!v)
        return;
    write_default(v, v->found);
    talloc_free(v);
}
