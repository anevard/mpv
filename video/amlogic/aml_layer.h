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

#include "misc/bstr.h"

// What the enhancement layer of a Dolby Vision film has in it (profile 7).
enum aml_layer {
    AML_LAYER_UNKNOWN,
    AML_LAYER_MINIMAL,  // nothing: the base layer and the metadata are all of the film ("MEL")
    AML_LAYER_FULL,     // a part of the picture ("FEL")
};

// Read it from the first unit of Dolby Vision's metadata (HEVC unit 62) in the
// data, whose units begin with a start code. It is unknown if there is no such
// unit, or if that one is damaged or has something in it that is not understood.
enum aml_layer aml_layer_read(bstr data);
