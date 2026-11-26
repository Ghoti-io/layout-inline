/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Layout Inline.
 *
 * Ghoti.io Layout Inline is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Layout Inline is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file namespace.h
 *
 * Maps every public name of this library into its version namespace.
 *
 * Kept in one file rather than beside each declaration: a type rename has to
 * be in effect before any struct tag that uses the name, and an internal
 * header may define such a tag without including the public header that
 * declares the typedef.
 *
 * `make check-symbols` fails if an exported symbol is missing from this list.
 */

#ifndef GHOTI_IO_GLAYINLINE_NAMESPACE_H
#define GHOTI_IO_GLAYINLINE_NAMESPACE_H

#include <ghoti.io/layout-inline/libver.h>

/// @cond HIDDEN_SYMBOLS

/* Public types. */
#define GLAYINLINE_Allocator GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Allocator)
#define GLAYINLINE_Result GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Result)

/* Public functions. */
#define glayinline_allocator_default                                           \
  GHOTIIO_LAYOUT_INLINE(glayinline_allocator_default)
#define glayinline_result_string GHOTIIO_LAYOUT_INLINE(glayinline_result_string)
#define glayinline_version_number                                              \
  GHOTIIO_LAYOUT_INLINE(glayinline_version_number)
#define glayinline_version_string                                              \
  GHOTIIO_LAYOUT_INLINE(glayinline_version_string)

/// @endcond

#endif // GHOTI_IO_GLAYINLINE_NAMESPACE_H
