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

struct mp_log;

// Reads and writes driver settings in /sys, and puts back what it changed.
struct aml_sysfs;

struct aml_sysfs *aml_sysfs_create(void *ta_parent, struct mp_log *log);

// Return the value without its line end, or NULL if it cannot be read.
char *aml_sysfs_get(void *ta_parent, const char *path);

// Write a value. The value found before the first change of a path is
// remembered; a path that cannot be read, or reads as empty, is not written.
bool aml_sysfs_set(struct aml_sysfs *s, const char *path, const char *value);

// Put back every remembered value, the last one changed first, and forget it.
void aml_sysfs_restore_all(struct aml_sysfs *s);
