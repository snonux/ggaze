/*:*
 * ggaze tests — hand-built PNG files
 *
 * See png_build.h. The chunk CRC is streamread's (the one the product
 * verifies PNG chunks with), the IDAT a zlib stream from GIO's compressor.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "png_build.h"

#include <gio/gio.h>
#include <glib.h>
#include <string.h>

#include "streamread.h"

void
ggtest_png_append_chunk(GByteArray *p_out, const char *c_type,
                        const guint8 *p_data, guint32 u_len) {
   guint32 u_be = GUINT32_TO_BE(u_len);
   g_byte_array_append(p_out, (const guint8 *)&u_be, 4);
   g_byte_array_append(p_out, (const guint8 *)c_type, 4);
   guint32 u_crc =
      streamread_crc32(STREAMREAD_CRC32_INIT, (const guint8 *)c_type, 4);
   if (u_len > 0) {
      g_byte_array_append(p_out, p_data, u_len);
      u_crc = streamread_crc32(u_crc, p_data, u_len);
   }
   u_be = GUINT32_TO_BE(u_crc ^ STREAMREAD_CRC32_INIT);
   g_byte_array_append(p_out, (const guint8 *)&u_be, 4);
}

/* The zlib stream of u_rows scanlines of u_row_len zero bytes each (the
 * filter byte included): megabytes of zeros deflate to kilobytes. */
static GBytes *
_deflate_zero_rows(guint u_rows, guint u_row_len) {
   GOutputStream *p_mem = g_memory_output_stream_new_resizable();
   GConverter    *p_z =
      G_CONVERTER(g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB, -1));
   GOutputStream *p_out = g_converter_output_stream_new(p_mem, p_z);
   guint8        *p_row = g_malloc0(u_row_len);
   for (guint u = 0; u < u_rows; u++) {
      g_assert_true(
         g_output_stream_write_all(p_out, p_row, u_row_len, NULL, NULL, NULL));
   }
   g_assert_true(g_output_stream_close(p_out, NULL, NULL));
   GBytes *p_bytes =
      g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(p_mem));
   g_free(p_row);
   g_object_unref(p_out);
   g_object_unref(p_z);
   g_object_unref(p_mem);
   return (p_bytes);
}

/* One tEXt chunk: the keyword, a NUL, the text (no terminator). */
static void
_append_text_chunk(GByteArray *p_png, const char *c_key, const char *c_text) {
   GByteArray *p_data = g_byte_array_new();
   g_byte_array_append(p_data, (const guint8 *)c_key, (guint)strlen(c_key) + 1);
   g_byte_array_append(p_data, (const guint8 *)c_text, (guint)strlen(c_text));
   ggtest_png_append_chunk(p_png, "tEXt", p_data->data, p_data->len);
   g_byte_array_unref(p_data);
}

GByteArray *
ggtest_png_1bit_new(guint32 u_w, guint32 u_h, const char *const *c_text) {
   const guint8 sig[]  = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
   guint8       ihdr[] = {0, 0, 0, 0, 0, 0, 0, 0, 1 /* depth */, 0 /* grey */,
                          0, 0, 0};
   guint32      u_be   = GUINT32_TO_BE(u_w);
   memcpy(ihdr, &u_be, 4);
   u_be = GUINT32_TO_BE(u_h);
   memcpy(ihdr + 4, &u_be, 4);
   GByteArray *p_png = g_byte_array_new();
   g_byte_array_append(p_png, sig, sizeof(sig));
   ggtest_png_append_chunk(p_png, "IHDR", ihdr, sizeof(ihdr));
   for (gsize u = 0; c_text != NULL && c_text[u] != NULL; u += 2) {
      g_assert_nonnull(c_text[u + 1]); /* pairs */
      _append_text_chunk(p_png, c_text[u], c_text[u + 1]);
   }
   GBytes *p_idat = _deflate_zero_rows(u_h, 1 + (u_w + 7) / 8);
   ggtest_png_append_chunk(p_png, "IDAT", g_bytes_get_data(p_idat, NULL),
                           (guint32)g_bytes_get_size(p_idat));
   ggtest_png_append_chunk(p_png, "IEND", NULL, 0);
   g_bytes_unref(p_idat);
   return (p_png);
}
