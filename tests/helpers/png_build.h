#ifndef GGAZE_PNG_BUILD_H
#define GGAZE_PNG_BUILD_H

/*:*
 * ggaze tests — hand-built PNG files
 *
 * A complete, VALID PNG of any declared size in a few kilobytes: 1-bit
 * greyscale, every pixel zero, so megabytes of scanlines deflate to next
 * to nothing. It is how a test gets a file whose header declares far more
 * than a guard admits without the test itself ever holding those pixels
 * (a 10001x10001 picture is 12 KB), and -- with tEXt chunks -- a
 * thumbnail cache entry of any size that carries the Thumb::* keys a real
 * one has. Built chunk by chunk with CRCs, never by patching a fixture, so
 * a decoder without the guard really decodes it.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <glib.h>

G_BEGIN_DECLS

/* Append one PNG chunk (length, type, data, CRC) to p_out. c_type is the
 * 4-character chunk type; p_data may be NULL when u_len is 0. */
void ggtest_png_append_chunk(GByteArray *p_out, const char *c_type,
                             const guint8 *p_data, guint32 u_len);

/* A complete u_w x u_h 1-bit greyscale PNG of zeros (caller unrefs).
 * c_text is a NULL-terminated flat list of (keyword, text) pairs, each
 * written as one tEXt chunk between IHDR and IDAT, or NULL for none.
 * The builder holds u_h scanlines of (u_w + 7) / 8 + 1 bytes only while
 * deflating them, one row at a time. */
GByteArray *ggtest_png_1bit_new(guint32 u_w, guint32 u_h,
                                const char *const *c_text);

G_END_DECLS

#endif /* GGAZE_PNG_BUILD_H */
