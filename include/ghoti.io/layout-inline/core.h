/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Layout Inline.
 *
 * Ghoti.io Layout Inline is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version 3
 * as published by the Free Software Foundation.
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
 * @file core.h
 *
 * Result codes and the version this build reports.
 */

#ifndef GHOTI_IO_GLAYINLINE_CORE_H
#define GHOTI_IO_GLAYINLINE_CORE_H

#include <ghoti.io/font/core.h>
#include <ghoti.io/layout-inline/macros.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Result of an operation.
 *
 * Zero is success.  ::GLAYINLINE_RESULT_COUNT closes the enum so that a test
 * can check the string table is complete.  This is the vocabulary the Ghoti.io
 * libraries share, so some of these no function of this library returns. Each
 * function's own description says which it does.
 */
typedef enum {
  GLAYINLINE_OK = 0,          ///< Operation succeeded.
  GLAYINLINE_ERR_IO,          ///< I/O error (read/write/seek failed).
  GLAYINLINE_ERR_FORMAT,      ///< Unrecognized or invalid format.
  GLAYINLINE_ERR_UNSUPPORTED, ///< Feature not supported.
  GLAYINLINE_ERR_LIMIT,       ///< Resource or size limit exceeded.
  GLAYINLINE_ERR_CORRUPT,     ///< Corrupt or invalid data.
  GLAYINLINE_ERR_OOM,         ///< Out of memory.
  GLAYINLINE_ERR_INVALID,     ///< Invalid argument.
  GLAYINLINE_ERR_INTERNAL,    ///< Internal library error.
  GLAYINLINE_RESULT_COUNT     ///< Number of result codes; not itself one.
} GLAYINLINE_Result;

/**
 * @brief Convert a result code to a human-readable string.
 *
 * @param result The result code, including a value outside the enum.
 * @return A static description, never NULL; it must not be freed.
 */
GLAYINLINE_API const char * glayinline_result_string(GLAYINLINE_Result result);

/**
 * @brief A diagnostic: what failed, where in the text, and font's own when the failure came from it.
 *
 * Every function that takes one writes it on failure and leaves it alone on success, as font's do.
 */
typedef struct GLAYINLINE_Error {
  GLAYINLINE_Result result; ///< The failure. ::GLAYINLINE_OK when nothing is recorded.
  size_t offset;            ///< Byte offset in the paragraph's text it concerns, or 0.
  uint32_t glyph;           ///< Glyph involved, or ::GFNT_GLYPH_NONE.
  const char * message;     ///< Static description, or NULL when nothing is recorded.
  /**
   * When the failure came from a call into font (shaping, an outline, a face's metrics), font's
   * diagnostic, with its table, offset and glyph; otherwise cleared (result ::GFNT_OK).
   */
  GFNT_Error font;
} GLAYINLINE_Error;

/**
 * @brief Clear a diagnostic to "nothing recorded".
 *
 * @param error The diagnostic, or NULL.
 */
GLAYINLINE_API void glayinline_error_clear(GLAYINLINE_Error * error);

/**
 * @brief Record a diagnostic and hand back its result code.
 *
 * font's part is cleared.
 *
 * @param error The diagnostic, or NULL to record nothing.
 * @param result The failure.
 * @param offset Byte offset in the text, or 0.
 * @param glyph The glyph involved, or ::GFNT_GLYPH_NONE.
 * @param message A static description.
 * @return @p result.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_error_set(GLAYINLINE_Error * error,
    GLAYINLINE_Result result, size_t offset, uint32_t glyph, const char * message);

/**
 * @brief Write a diagnostic to a stream, one line, human-readable; font's part follows when set.
 *
 * @return ::GLAYINLINE_OK, or ::GLAYINLINE_ERR_INVALID for a NULL argument, or
 *   ::GLAYINLINE_ERR_IO when the stream fails.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_error_dump(const GLAYINLINE_Error * error, FILE * out);


/**
 * @brief The version of the library that is linked.
 *
 * ::GLAYINLINE_VERSION_STRING is the version of the headers a program was
 * compiled against; this is the version of the library it runs with.
 *
 * @return A static string such as "1.2.3", never NULL.
 */
GLAYINLINE_API const char * glayinline_version_string(void);

/**
 * @brief The linked library's version, packed as ::GLAYINLINE_MAKE_VERSION.
 *
 * @return The packed version.
 */
GLAYINLINE_API unsigned glayinline_version_number(void);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLAYINLINE_CORE_H
