/*:*
 * ggaze — thumbnail cache
 *
 * freedesktop TMS: ~/.cache/thumbnails/{normal(128), large(256)} + a custom
 * x-large bucket (512) for >256 (decision #37/T). Caches PNG keyed by md5(URI),
 * stores Thumb::URI/MTime/Size and verifies all three on the way back in
 * (_entry_is_current()). An entry is written the way the spec asks: a temp
 * file in the bucket, mode 0600, renamed into place (_write_cache()), and
 * never larger than the picture it is of (the loader scales down to the
 * bucket, not up). Async decode via GTask.
 *
 * The cache is on disk and therefore survives across ggaze runs (and is shared
 * with every other TMS-compliant app, e.g. Nautilus) -- that is the whole point
 * of following the spec instead of hiding a private .ggaze directory next to
 * the pictures. Persistence only actually worked from ix0 on, though: the write
 * side was always correct, but the read side asked gdk-pixbuf for the wrong
 * option key and so judged *every* entry stale. See _thumb_option() below.
 *
 * Photo decoding goes through loader_load_pixbuf_scaled(), so the thumbnail of
 * a JXL/AVIF/HEIF file comes from the same backend the large view uses and the
 * oversized-JPEG guard is the loader's, not a copy. The cache READ is
 * guarded too: an entry is read into memory once, bounded at
 * GGAZE_THUMB_ENTRY_MAX_BYTES (thumbnail.h), and those bytes reach a
 * GdkPixbufLoader only after loader_sniff_bytes() says they are a PNG and
 * the PNG's header declares no more than the bucket the entry sits in (see
 * _read_entry_bounded(), _entry_fits_bucket() and _read_png_entry()).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "thumbnail.h"

#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <unistd.h>

#include "ggaze-config.h"
#include "navigator.h"
#include "texturecache.h"
#if GGAZE_HAVE_VIDEO
#include "video-stream.h"
#endif
#include "loader/detect.h"
#include "loader/loader.h"
#include "loader/pixbuf-util.h"

#define GGAZE_TMS_NORMAL 128
#define GGAZE_TMS_LARGE 256
#define GGAZE_TMS_XLARGE 512
#define GGAZE_DURATION_KEY "ggaze::DurationUS"

/* One read() of a cache entry (_read_entry_bounded()): large enough that a
 * real entry (tens of KB) arrives in one or two reads, small enough that
 * overshooting the cap costs one chunk, not a whole-file load. */
#define GGAZE_THUMB_READ_CHUNK (64u * 1024u)

/* What outlives the Thumbnail: thumbnail_delete() does not wait for the
 * pool's running decodes, and the queued requests are completed by the
 * pool's threads after it has returned, so "is the owner gone?" has to be
 * asked of memory the owner does not free. Refcounted: one ref per queued
 * request (ThumbTask) plus the Thumbnail's own. */
typedef struct {
   gint i_ref;
   gint i_dead; /* atomic; set once by thumbnail_delete() */
} ThumbShared;

struct Thumbnail {
   GThreadPool *p_pool;   /* bounded decode pool, keeps the laptop off 100% */
   ThumbShared *p_shared; /* owned ref */
};

typedef struct {
   ThumbShared *p_shared;     /* owned ref */
   GFile       *p_file;       /* owned */
   int          i_size;       /* requested size */
   int          i_bucket;     /* bucket size actually cached */
   char        *c_cache_path; /* owned */
} ThumbTask;

static ThumbShared *
_thumb_shared_ref(ThumbShared *p_s) {
   g_atomic_int_inc(&p_s->i_ref);
   return (p_s);
}

static void
_thumb_shared_unref(ThumbShared *p_s) {
   if (g_atomic_int_dec_and_test(&p_s->i_ref)) {
      g_free(p_s);
   }
}

/* --- helpers ------------------------------------------------------------- */

static int
_bucket_for(int i_size) {
   if (i_size <= GGAZE_TMS_NORMAL) {
      return (GGAZE_TMS_NORMAL);
   }
   if (i_size <= GGAZE_TMS_LARGE) {
      return (GGAZE_TMS_LARGE);
   }
   return (GGAZE_TMS_XLARGE);
}

static char *
_cache_dir_for_bucket(int i_bucket) {
   const char *c_sub   = (i_bucket <= GGAZE_TMS_NORMAL)  ? "normal"
                         : (i_bucket <= GGAZE_TMS_LARGE) ? "large"
                                                         : "x-large";
   const char *c_cache = g_get_user_cache_dir();
   char       *c_dir   = g_build_filename(c_cache, "thumbnails", c_sub, NULL);
   return (c_dir);
}

static char *
_cache_path(GFile *p_file, int i_bucket) {
   char      *c_uri = g_file_get_uri(p_file);
   GChecksum *p_sum = g_checksum_new(G_CHECKSUM_MD5);
   g_checksum_update(p_sum, (const guchar *)c_uri, strlen(c_uri));
   const char *c_hex  = g_checksum_get_string(p_sum);
   char       *c_dir  = _cache_dir_for_bucket(i_bucket);
   char       *c_path = g_strdup_printf("%s/%s.png", c_dir, c_hex);
   g_free(c_dir);
   g_checksum_free(p_sum);
   g_free(c_uri);
   return (c_path);
}

/* Read a Thumb::* value out of a loaded cache PNG.
 *
 * gdk-pixbuf is asymmetric about tEXt keys and that asymmetry is exactly the
 * ix0 bug: gdk_pixbuf_save() takes them as "tEXt::Thumb::MTime", but its PNG
 * *loader* also re-exposes them prefixed (io-png.c does
 * g_strconcat("tEXt::", key)), so the plain "Thumb::MTime" this module used to
 * ask for always came back NULL. Every lookup was therefore treated as stale
 * and every thumbnail re-decoded and re-written on every launch -- the on-disk
 * cache was effectively write-only, which is precisely what "thumbnails are
 * regenerated from scratch when I reopen ggaze" looked like from the outside.
 *
 * Ask for the prefixed spelling, then fall back to the bare one: entries
 * written by another TMS app through a loader that does not prefix (or a
 * future glycin-backed PNG loader with different conventions) then still count
 * as hits instead of being silently regenerated. */
static const char *
_thumb_option(GdkPixbuf *p_pix, const char *c_key) {
   char       *c_prefixed = g_strconcat("tEXt::", c_key, NULL);
   const char *c_val      = gdk_pixbuf_get_option(p_pix, c_prefixed);
   g_free(c_prefixed);
   if (c_val == NULL) {
      c_val = gdk_pixbuf_get_option(p_pix, c_key);
   }
   return (c_val);
}

/* The bytes of the cache entry at c_path (caller g_frees; *p_len set), or
 * NULL when it is missing, unreadable, empty or larger than
 * GGAZE_THUMB_ENTRY_MAX_BYTES. The entry is untrusted (thumbnail.h), so
 * its size is bounded by the read itself rather than by a stat beforehand
 * -- a stat is a second look at a file that can change in between, the
 * read is the one look that counts: chunk by chunk, abandoned the moment
 * the next chunk would take the total over the cap, so the memory and I/O
 * a decoy costs are one chunk past the cap and never the file's length.
 * A short read is not an error on a regular file (the loop just
 * continues), so the only "unreadable" is a read that fails. The task's
 * p_cancel goes into the open and every read, so a detached grid stops
 * paying for an entry chunk by chunk instead of at the next
 * _thumb_bail_if_cancelled(); a cancelled read is just "unreadable" here
 * and _thumb_run() reports the cancellation itself. What no cancellable
 * bounds is a FIFO or a character device planted under the entry name:
 * GIO's open(2) of it blocks before any read -- pre-existing and
 * accepted, as for every path the loader opens. */
static guint8 *
_read_entry_bounded(const char *c_path, GCancellable *p_cancel, gsize *p_len) {
   GFile            *p_entry = g_file_new_for_path(c_path);
   GFileInputStream *p_in    = g_file_read(p_entry, p_cancel, NULL);
   g_object_unref(p_entry);
   if (p_in == NULL) {
      return (NULL);
   }
   GByteArray *p_buf   = g_byte_array_new();
   guint8     *p_chunk = g_malloc(GGAZE_THUMB_READ_CHUNK);
   gboolean    b_ok    = TRUE;
   for (;;) {
      gssize i_n = g_input_stream_read(G_INPUT_STREAM(p_in), p_chunk,
                                       GGAZE_THUMB_READ_CHUNK, p_cancel, NULL);
      if (i_n <= 0) {
         b_ok = (i_n == 0);
         break;
      }
      if ((gsize)p_buf->len + (gsize)i_n > GGAZE_THUMB_ENTRY_MAX_BYTES) {
         b_ok = FALSE; /* over the cap: junk, regenerate */
         break;
      }
      g_byte_array_append(p_buf, p_chunk, (guint)i_n);
   }
   g_free(p_chunk);
   g_object_unref(p_in);
   b_ok   = b_ok && p_buf->len > 0;
   *p_len = p_buf->len;
   /* g_byte_array_free() hands the segment over when told not to free
    * it; the failure branch frees it and returns NULL. */
   return (g_byte_array_free(p_buf, !b_ok));
}

/* TRUE when the PNG in p_buf declares a size an entry of the i_bucket
 * bucket can have: an IHDR where every decoder reads it
 * (detect_header_dims(), the loader's own header reader), neither side 0
 * and neither over i_bucket. The TMS makes the bucket the bound -- a
 * thumbnail fits a 128, 256 or 512 px square -- so an entry declaring
 * more was not written by a conforming program, and its Thumb::* keys
 * (which anyone can write) are no reason to believe the rest of it.
 *
 * Checked on the header bytes BEFORE the decode, which is the point (task
 * cp4): the decode used to run first and the only bound behind it was the
 * loader's 100-megapixel cap, so a 12 KB entry declaring 10001x10001 cost
 * a pool worker some 400 MB before it was refused (measured: 425 MB peak
 * RSS, up to GGAZE_THUMB_MAX_WORKERS of them at once), and one just under
 * that cap with the right keys was handed to the grid at its full size
 * as the "thumbnail". The bucket is far inside detect.h's caps, so
 * detect_header_within_bounds() has nothing left to refuse here, its
 * "first chunk is not IHDR" case included. */
static gboolean
_entry_fits_bucket(const guint8 *p_buf, gsize u_len, int i_bucket) {
   guint32 u_w = 0;
   guint32 u_h = 0;
   if (!detect_header_dims(p_buf, u_len, &u_w, &u_h)) {
      return (FALSE); /* a size no decoder would read where we looked */
   }
   return (u_w >= 1 && u_h >= 1 && u_w <= (guint32)i_bucket &&
           u_h <= (guint32)i_bucket);
}

/* The cache entry at c_path as a GdkPixbuf, or NULL when it is missing,
 * unreadable, oversize in bytes, not a PNG, larger in pixels than the
 * i_bucket bucket it sits in or undecodable -- every one of which means
 * "regenerate". The entry is read into memory ONCE (bounded, see
 * _read_entry_bounded()) and the gates and the decode all run on that
 * buffer: gdk-pixbuf never gets the path, so there is no second open for
 * a foreign writer to race, and no gdk-pixbuf sniff of its own to
 * disagree with ours. The gates are the loader's (loader_sniff_bytes():
 * empty, truncated, JXL without libjxl), "is a PNG" and the declared size
 * (_entry_fits_bucket()): the length gate alone would not do -- a JXL
 * longer than its minimum but garbage still hangs glycin-jxl forever
 * (task tb2), and this pool worker cannot be cancelled once a
 * GdkPixbufLoader has the bytes -- and a PNG says in 24 bytes how much
 * memory decoding it takes. The tEXt options _load_cached() verifies
 * survive the loader path (they are read from the PNG chunks, not from
 * the file name). */
static GdkPixbuf *
_read_png_entry(const char *c_path, int i_bucket, GCancellable *p_cancel) {
   gsize   u_len = 0;
   guint8 *p_buf = _read_entry_bounded(c_path, p_cancel, &u_len);
   if (p_buf == NULL) {
      return (NULL);
   }
   GgazeFormat e_format = GGAZE_FMT_UNKNOWN;
   GdkPixbuf  *p_pix    = NULL;
   if (loader_sniff_bytes(p_buf, u_len, &e_format, NULL) &&
       e_format == GGAZE_FMT_PNG &&
       _entry_fits_bucket(p_buf, u_len, i_bucket)) {
      p_pix = pixbuf_util_decode_bytes(p_buf, u_len, NULL);
   }
   g_free(p_buf);
   return (p_pix);
}

/* TRUE when the decoded cache entry p_pix really describes the current
 * state of p_file:
 *   - Thumb::MTime must equal i_mtime -- the spec's staleness check, so an
 *     edited/replaced source file gets a fresh thumbnail rather than the old
 *     picture;
 *   - Thumb::Size, when present, must equal i_size, the source's byte
 *     length. Thumb::MTime is whole seconds, and `cp -p`, `touch -r` or
 *     `exiftool -P` put another picture under the same second: the mtime
 *     alone then kept serving the old thumbnail while the large view
 *     (whose cache stamps mtime to the ns, size and inode) reloaded, and
 *     the grid and the viewer disagreed about one file (task xn4). Absent
 *     is tolerated: the key is optional in the spec and other writers
 *     leave it out;
 *   - Thumb::URI, when present, must equal p_file's URI -- the file name is
 *     only md5(URI), and ~/.cache/thumbnails is shared with every other TMS
 *     app, so this is what keeps a hash collision from showing the wrong
 *     image. Absent is tolerated (older/foreign writers omit it); a matching
 *     mtime alone is then the guarantee. */
static gboolean
_entry_is_current(GdkPixbuf *p_pix, GFile *p_file, gint64 i_mtime,
                  gint64 i_size) {
   const char *c_m = _thumb_option(p_pix, "Thumb::MTime");
   const char *c_s = _thumb_option(p_pix, "Thumb::Size");
   const char *c_u = _thumb_option(p_pix, "Thumb::URI");
   if (c_m == NULL || g_ascii_strtoll(c_m, NULL, 10) != i_mtime) {
      return (FALSE); /* stale or unverifiable */
   }
   if (c_s != NULL && g_ascii_strtoll(c_s, NULL, 10) != i_size) {
      return (FALSE); /* another file under the same second */
   }
   char    *c_uri     = g_file_get_uri(p_file);
   gboolean b_foreign = (c_u != NULL && !g_str_equal(c_u, c_uri));
   g_free(c_uri);
   return (!b_foreign);
}

/* A foreign poster can lack the clip length. Regenerate once to add it.
 * Zero means the decoder could not determine it. Photos need no key. */
static gboolean
_read_duration(GdkPixbuf *p_pix, gint64 *p_duration) {
   if (p_duration == NULL) {
      return (TRUE);
   }
   const char *c_value = _thumb_option(p_pix, GGAZE_DURATION_KEY);
   return (c_value != NULL && g_ascii_string_to_signed(
                                 c_value, 10, 0, G_MAXINT64, p_duration, NULL));
}

/* Load a cached PNG into a texture, but only if the entry really describes
 * the current file (_entry_is_current(): mtime, size, URI).
 *
 * Any failure -- missing file, corrupt or unreadable PNG, mismatch -- returns
 * NULL, which makes the caller regenerate. A cache must never be able to turn
 * a displayable image into an error.
 *
 * Only a PNG is decoded at all, and only one that declares no more pixels
 * a side than the requested bucket: a TMS entry is a PNG of
 * at most its bucket's size by spec, so anything else under our name is
 * someone's junk (a foreign writer, a torn write, a mislabelled file), to
 * be regenerated rather than decoded -- see _read_png_entry() for why the
 * checks are on the loaded bytes and ahead of the decode. */
static GdkTexture *
_load_cached(const ThumbTask *p_tt, gint64 i_mtime, gint64 i_size,
             gint64 *p_duration, GCancellable *p_cancel) {
   GdkPixbuf *p_pix =
      _read_png_entry(p_tt->c_cache_path, p_tt->i_bucket, p_cancel);
   if (p_pix == NULL) {
      return (NULL);
   }
   GdkTexture *p_tex = NULL;
   if (_entry_is_current(p_pix, p_tt->p_file, i_mtime, i_size) &&
       _read_duration(p_pix, p_duration)) {
      p_tex = pixbuf_util_to_texture(p_pix);
   }
   g_object_unref(p_pix);
   return (p_tex);
}

/* A new, empty temp file next to c_cache_path -- same directory, so the
 * rename over the entry stays on one filesystem and is atomic -- created
 * exclusively with mode 0600 (g_mkstemp_full: the name is unpredictable
 * and the file is never group- or world-readable, not even while it is
 * being written). "<entry>.XXXXXX.tmp": not a "*.png", so no other TMS
 * application takes it for an entry. Returns the path (caller g_frees and
 * renames or unlinks it), or NULL when it cannot be created. */
static char *
_entry_temp_new(const char *c_cache_path) {
   char *c_tmp = g_strconcat(c_cache_path, ".XXXXXX.tmp", NULL);
   int   i_fd  = g_mkstemp_full(c_tmp, O_WRONLY, 0600);
   if (i_fd < 0) {
      g_free(c_tmp);
      return (NULL);
   }
   /* gdk_pixbuf_save() opens the name itself; the file keeps its mode. */
   close(i_fd);
   return (c_tmp);
}

/* Best-effort write of p_use to c_cache_path as a TMS PNG (Thumb::URI/MTime/
 * Size), the way the freedesktop spec asks for it: saved to a temp file in
 * the same bucket directory, mode 0600, then renamed over the entry. A
 * reader in another window or another application therefore sees the old
 * entry or the complete new one, never a half-written PNG, and the entry is
 * readable by its owner only (it used to be written in place with the
 * umask's 0644; task xn4). The temp file is unlinked when the save or the
 * rename fails, so a full disk or a read-only entry leaves nothing behind.
 * Failure to write is non-fatal -- the texture is still returned to the
 * caller even if the on-disk cache entry could not be created. */
static void
_write_cache(const ThumbTask *p_tt, GdkPixbuf *p_use, gint64 i_mtime,
             gint64 i_size, const gint64 *p_duration) {
   char *c_tmp = _entry_temp_new(p_tt->c_cache_path);
   if (c_tmp == NULL) {
      return; /* unwritable bucket: the cache just misses */
   }
   char c_mtime[32];
   char c_size[32];
   char c_duration[32];
   if (p_duration != NULL) {
      g_snprintf(c_duration, sizeof(c_duration), "%" G_GINT64_FORMAT,
                 *p_duration);
   }
   g_snprintf(c_mtime, sizeof(c_mtime), "%" G_GINT64_FORMAT, i_mtime);
   g_snprintf(c_size, sizeof(c_size), "%" G_GINT64_FORMAT, i_size);
   char    *c_uri = g_file_get_uri(p_tt->p_file);
   gboolean b_ok  = gdk_pixbuf_save(
      p_use, c_tmp, "png", NULL, "tEXt::Thumb::URI", c_uri,
      "tEXt::Thumb::MTime", c_mtime, "tEXt::Thumb::Size", c_size,
      p_duration != NULL ? "tEXt::" GGAZE_DURATION_KEY : NULL, c_duration,
      NULL);
   /* The mode is 0600 from the create; set again in case the save replaced
    * the file rather than rewriting it. */
   b_ok = b_ok && g_chmod(c_tmp, 0600) == 0 &&
          g_rename(c_tmp, p_tt->c_cache_path) == 0;
   if (!b_ok) {
      g_unlink(c_tmp);
   }
   g_free(c_uri);
   g_free(c_tmp);
}

/* Use the large view's corresponding decoder at the bucket size. Only a
 * video requests a duration. Cache the poster and its duration together. */
static GdkTexture *
_generate(const ThumbTask *p_tt, gint64 i_mtime, gint64 i_size,
          gint64 *p_duration, GCancellable *p_cancel, GError **p_err) {
   GdkPixbuf *p_use;
#if GGAZE_HAVE_VIDEO
   if (p_duration != NULL) {
      p_use = video_stream_thumbnail(p_tt->p_file, p_tt->i_bucket, p_cancel,
                                     p_duration, p_err);
   } else
#endif
   {
      p_use = loader_load_pixbuf_scaled(p_tt->p_file, p_tt->i_bucket, p_cancel,
                                        p_err);
   }
   if (p_use == NULL) {
      return (NULL);
   }

   _write_cache(p_tt, p_use, i_mtime, i_size, p_duration);

   GdkTexture *p_tex = pixbuf_util_to_texture(p_use);
   g_object_unref(p_use);
   if (p_tex == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "could not build thumbnail texture");
   }
   return (p_tex);
}

/* --- GTask worker -------------------------------------------------------- */

static void
_thumb_task_free(gpointer p_void) {
   ThumbTask *p_tt = (ThumbTask *)p_void;
   _thumb_shared_unref(p_tt->p_shared);
   g_clear_object(&p_tt->p_file);
   g_free(p_tt->c_cache_path);
   g_free(p_tt);
}

/* Return TRUE (having completed p_task with G_IO_ERROR_CANCELLED) if the
 * request was cancelled. Checked twice in _thumb_run: once before any I/O so a
 * detached grid releases the GTask -- and the picture ref it carries --
 * promptly, and again right before the expensive decode. Neither check is
 * the only guard: every GIO call the worker makes takes the task's
 * cancellable and refuses a cancelled one before touching the file
 * (g_file_query_info(), g_file_read()), so the pre-I/O contract the test
 * pins (nothing opened, no directory created) holds through GIO as well;
 * the bails are what keep the worker from making those calls at all and
 * the one place this module states the rule. */
static gboolean
_thumb_bail_if_cancelled(GTask *p_task, GCancellable *p_cancel) {
   if (!g_cancellable_is_cancelled(p_cancel)) {
      return (FALSE);
   }
   g_task_return_new_error(p_task, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                           "thumbnail request cancelled");
   return (TRUE);
}

/* Ensure the cache entry's directory exists, 0700 as the TMS requires.
 * Best-effort: if it cannot be created (read-only $XDG_CACHE_HOME, a file
 * in the way, quota) the lookup just misses and _generate() still returns
 * a texture -- an unusable cache degrades ggaze to "slow", never to
 * "broken". */
static void
_ensure_cache_dir(const char *c_cache_path) {
   char *c_dir = g_path_get_dirname(c_cache_path);
   g_mkdir_with_parents(c_dir, 0700);
   g_free(c_dir);
}

static void
_thumb_run(GTask *p_task) {
   ThumbTask    *p_tt     = (ThumbTask *)g_task_get_task_data(p_task);
   GCancellable *p_cancel = g_task_get_cancellable(p_task);
   GError       *p_err    = NULL;

   if (_thumb_bail_if_cancelled(p_task, p_cancel)) {
      return;
   }

   /* File mtime + size (for verify + Thumb::Size). The stat takes the
    * task's cancellable like every other call here: a request cancelled
    * between the bail above and this line is refused by GIO instead of
    * going on to create the bucket directory for nothing. */
   TextureStamp t_stamp;
   if (!texturecache_stamp_query(p_tt->p_file, &t_stamp, p_cancel, &p_err)) {
      g_task_return_error(p_task, p_err);
      return;
   }
   gint64 i_mtime = (gint64)t_stamp.u_mtime;
   gint64 i_size  = t_stamp.i_size;

   _ensure_cache_dir(p_tt->c_cache_path);

   gint64  i_duration = 0;
   gint64 *p_duration =
      navigator_is_video_file(p_tt->p_file) ? &i_duration : NULL;
   GdkTexture *p_tex =
      _load_cached(p_tt, i_mtime, i_size, p_duration, p_cancel);
   if (p_tex == NULL) {
      /* The decode is the expensive step; re-check cancellation first so a
       * detached grid doesn't pay for a decode of the source plus a cache
       * write it no longer needs. */
      g_clear_error(&p_err); /* nothing has set it yet; hand _generate() a
                                pristine GError either way */
      if (_thumb_bail_if_cancelled(p_task, p_cancel)) {
         return;
      }
      p_tex = _generate(p_tt, i_mtime, i_size, p_duration, p_cancel, &p_err);
   }
   if (p_tex == NULL) {
      g_task_return_error(p_task, p_err);
   } else {
      if (i_duration > 0) {
         g_object_set_data_full(G_OBJECT(p_tex), GGAZE_DURATION_KEY,
                                g_memdup2(&i_duration, sizeof(i_duration)),
                                g_free);
      }
      g_object_set_data_full(G_OBJECT(p_tex), "ggaze-thumb-source",
                             g_memdup2(&t_stamp, sizeof(t_stamp)), g_free);
      g_task_return_pointer(p_task, p_tex, (GDestroyNotify)g_object_unref);
   }
}

/* Bounded pool worker: run the decode, then drop our task ref. g_task_return_*
 * marshals the callback to the main thread regardless of which thread calls
 * it, so this is safe from a worker.
 *
 * A request the pool gets to after thumbnail_delete() is completed as
 * CANCELLED without touching the file: the grid that asked is gone, and
 * this is the ONLY path by which a queued request reliably completes at
 * shutdown (hd2). thumbnail_delete() used to free the pool with
 * immediate=TRUE, trusting g_thread_pool_new_full()'s item free func for
 * the queue -- but a worker that was idle in the queue's pop when the
 * requests arrived, and gets the CPU only after the free, wakes holding a
 * request the pool then neither runs nor frees (glib/gthreadpool.c
 * g_thread_pool_thread_proxy: a task popped after "running" dropped and
 * "immediate" set is discarded). That never happens unloaded, and read
 * "23 == 24" once on a loaded parallel lane: one grid cell whose callback
 * never ran, its GtkPicture ref leaked. With immediate=FALSE every queued
 * request is handed to a worker and answered here. */
static void
_thumb_pool_func(gpointer p_data, gpointer p_user) {
   (void)p_user;
   GTask     *p_task = G_TASK(p_data);
   ThumbTask *p_tt   = (ThumbTask *)g_task_get_task_data(p_task);
   if (g_atomic_int_get(&p_tt->p_shared->i_dead)) {
      g_task_return_new_error(p_task, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                              "thumbnail pool shut down");
   } else {
      _thumb_run(p_task);
   }
   g_object_unref(p_task);
}

/* Pool item free func (g_thread_pool_new_full): runs for whatever is still
 * in the queue when the pool is finally freed. Since thumbnail_delete()
 * frees with immediate=FALSE and the workers drain the queue (see
 * _thumb_pool_func), in practice that is only GLib's own wake-up marker
 * (skipped below), never a request. The one known way a real GTask could
 * still be queued is theoretical -- no pool thread could be created at all:
 * g_thread_pool_push() queues the task even when starting a thread fails,
 * and with immediate=FALSE a pool with no thread is neither drained nor
 * freed, so those requests' callbacks never run and this func never sees
 * them either. Completing a task here as CANCELLED is kept for any queued
 * request GLib does hand over (it is what immediate=TRUE used to rely on
 * for the whole queue): the owner's callback still runs and releases its
 * refs -- the GTask, its GFile/ThumbTask and the grid's GtkPicture ref --
 * instead of the task being discarded and leaked. */
static void
_thumb_item_drop(gpointer p_data) {
   /* g_thread_pool_free() pushes its private wake-up marker
    * (glib/gthreadpool.c wakeup_thread_marker == GUINT_TO_POINTER(1)) into
    * the queue once per thread before draining it, and GLib 2.88 hands that
    * marker to the item free func too (verified by backtrace). It is not a
    * task; skip it. */
   if (p_data == GUINT_TO_POINTER(1)) {
      return;
   }
   GTask *p_task = G_TASK(p_data);
   g_task_return_new_error(p_task, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                           "thumbnail pool shut down");
   g_object_unref(p_task);
}

/* GTaskThreadFunc wrapper for the (unlikely) fallback to g_task_run_in_thread
 * if the bounded pool could not be created. */
static void
_thumb_pool_func_wrap(GTask *p_task, gpointer p_src, gpointer p_task_data,
                      GCancellable *p_cancel) {
   (void)p_src;
   (void)p_task_data;
   (void)p_cancel;
   _thumb_run(p_task);
}

/* --- public ------------------------------------------------------------- */

Thumbnail *
thumbnail_new(void) {
   Thumbnail *p_t       = g_new(Thumbnail, 1);
   p_t->p_shared        = g_new(ThumbShared, 1);
   p_t->p_shared->i_ref = 1;
   g_atomic_int_set(&p_t->p_shared->i_dead, FALSE);
   /* Bound the decode pool to ~half the cores (at most
    * GGAZE_THUMB_MAX_WORKERS) so a large folder's thumbnail generation
    * doesn't peg every CPU at 100%. g_task_return_* still delivers each
    * result to the main thread. */
   gint i_max =
      MAX(1, MIN(g_get_num_processors() / 2, GGAZE_THUMB_MAX_WORKERS));
   GError *p_err = NULL;

   p_t->p_pool = g_thread_pool_new_full(_thumb_pool_func, NULL,
                                        _thumb_item_drop, i_max, FALSE, &p_err);
   if (p_err != NULL) {
      g_warning("ggaze: thumbnail pool: %s", p_err->message);
      g_error_free(p_err);
   }
   return (p_t);
}

void
thumbnail_delete(Thumbnail *p_t) {
   if (p_t == NULL) {
      return;
   }
   /* Mark the owner gone BEFORE the pool is released: every queued request
    * a worker takes from now on is answered CANCELLED by _thumb_pool_func
    * without a decode. immediate=FALSE so the workers really take them
    * all (immediate=TRUE can drop one: see _thumb_pool_func); wait=FALSE
    * so a decode already running does not block the caller -- the last
    * worker out frees the pool. */
   g_atomic_int_set(&p_t->p_shared->i_dead, TRUE);
   if (p_t->p_pool != NULL) {
      g_thread_pool_free(p_t->p_pool, FALSE, FALSE);
   }
   _thumb_shared_unref(p_t->p_shared);
   g_free(p_t);
}

GTask *
thumbnail_get_async(Thumbnail *p_t, GFile *p_file, int i_size,
                    GCancellable *p_cancel, GAsyncReadyCallback p_cb,
                    gpointer p_data) {
   g_return_val_if_fail(p_t != NULL, NULL);
   g_return_val_if_fail(G_IS_FILE(p_file), NULL);
   int        i_bucket = _bucket_for(i_size);
   ThumbTask *p_tt     = g_new(ThumbTask, 1);
   p_tt->p_shared      = _thumb_shared_ref(p_t->p_shared);
   p_tt->p_file        = (GFile *)g_object_ref(p_file);
   p_tt->i_size        = i_size;
   p_tt->i_bucket      = i_bucket;
   p_tt->c_cache_path  = _cache_path(p_file, i_bucket);
   GTask *p_task       = g_task_new(p_file, p_cancel, p_cb, p_data);
   g_task_set_task_data(p_task, p_tt, _thumb_task_free);
   if (p_t->p_pool != NULL) {
      /* The worker takes our reference and GTask keeps the task alive
       * through the callback on the initiating context. */
      g_thread_pool_push(p_t->p_pool, p_task, NULL);
   } else {
      /* Fallback if the pool failed to create: unbounded GTask pool. */
      g_task_run_in_thread(p_task, _thumb_pool_func_wrap);
      g_object_unref(p_task);
   }
   return (p_task);
}

void
thumbnail_prioritize(Thumbnail *p_t, GTask *p_task) {
   g_return_if_fail(p_t != NULL);
   g_return_if_fail(G_IS_TASK(p_task));
   if (p_t->p_pool != NULL) {
      g_thread_pool_move_to_front(p_t->p_pool, p_task);
   }
}

char *
thumbnail_cache_path(GFile *p_file, int i_size) {
   g_return_val_if_fail(G_IS_FILE(p_file), NULL);
   return (_cache_path(p_file, _bucket_for(i_size)));
}

GdkTexture *
thumbnail_get_finish(GAsyncResult *p_res, GError **p_err) {
   g_return_val_if_fail(G_IS_TASK(p_res), NULL);
   return ((GdkTexture *)g_task_propagate_pointer((GTask *)p_res, p_err));
}

gint64
thumbnail_get_duration_us(GdkTexture *p_tex) {
   const gint64 *p_duration =
      g_object_get_data(G_OBJECT(p_tex), GGAZE_DURATION_KEY);
   return (p_duration != NULL ? *p_duration : 0);
}

gboolean
thumbnail_is_current(GdkTexture *p_tex, GFile *p_file) {
   const TextureStamp *p_stamp =
      g_object_get_data(G_OBJECT(p_tex), "ggaze-thumb-source");
   return (p_stamp != NULL && texturecache_stamp_matches(p_file, p_stamp));
}
