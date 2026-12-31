/*:*
 * ggaze — destructive file-operation policy
 *
 * See fileops.h.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "fileops.h"

#include <gio/gio.h>
#include <glib.h>

#include "pathutil.h"

struct FileOps {
   Mover          *p_mover; /* borrowed */
   Undo           *p_undo;  /* borrowed */
   Navigator      *p_nav;   /* borrowed, NULL when no folder is open */
   Trash          *p_trash; /* borrowed, NULL when no folder is open */
   gboolean        b_hide_hints;
   FileOpsReportFn fn_report;
   gpointer        p_host;
   /* Background trash / delete (see "background jobs" below). */
   GThreadPool *p_pool;     /* one worker, created on first use */
   GAsyncQueue *p_done;     /* JobDone*: worker -> main thread */
   GHashTable  *p_busy;     /* GFile* (owned refs): queued or in flight */
   gint         i_running;  /* jobs the worker has not finished (atomic) */
   guint        u_drain_id; /* main-thread poll of p_done, 0 = idle */
};

/* Failures are reported on screen through the host; the log line is
 * g_message, not g_warning, because the status line IS the report and a
 * warning would abort the unit tests that exercise these failures. */
static void
_report(FileOps *p_fo, const char *c_msg) {
   if (p_fo->fn_report != NULL) {
      p_fo->fn_report(p_fo->p_host, c_msg);
   }
}

static void _reportf(FileOps *p_fo, const char *c_fmt, ...) G_GNUC_PRINTF(2, 3);

static void
_reportf(FileOps *p_fo, const char *c_fmt, ...) {
   va_list t_args;
   va_start(t_args, c_fmt);
   char *c_msg = g_strdup_vprintf(c_fmt, t_args);
   va_end(t_args);
   _report(p_fo, c_msg);
   g_free(c_msg);
}

static void _reportf_noted(FileOps *p_fo, const char *c_note, const char *c_fmt,
                           ...) G_GNUC_PRINTF(3, 4);

/* Like _reportf, with c_note appended after a separator when there is one
 * (the RAW twins a successful action left behind, _raw_twins_note). */
static void
_reportf_noted(FileOps *p_fo, const char *c_note, const char *c_fmt, ...) {
   va_list t_args;
   va_start(t_args, c_fmt);
   char *c_msg = g_strdup_vprintf(c_fmt, t_args);
   va_end(t_args);
   if (c_note != NULL) {
      char *c_full = g_strconcat(c_msg, " \u00b7 ", c_note, NULL);
      g_free(c_msg);
      c_msg = c_full;
   }
   _report(p_fo, c_msg);
   g_free(c_msg);
}

/* What an action on p_files leaves behind without the user seeing it: the
 * RAW twins the listing hides behind those JPEGs (the hide-raw
 * preference). A RAW+JPEG shooter culls by the JPEGs; the RAWs stay in a
 * folder that then looks empty, so the report names them. Report text
 * (caller frees), or NULL when there is none. Main thread, BEFORE the
 * action: a relist drops the twin table's entry with the JPEG. */
static char *
_raw_twins_note(Navigator *p_nav, GList *p_files) {
   guint       u_twins = 0;
   const char *c_first = NULL;
   for (GList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      const char *c_twin =
         navigator_get_hidden_raw_twin(p_nav, G_FILE(p_it->data));
      if (c_twin != NULL && u_twins++ == 0) {
         c_first = c_twin;
      }
   }
   if (u_twins == 0) {
      return (NULL);
   }
   return (
      (u_twins == 1)
         ? g_strdup_printf("RAW twin %s kept (hidden by Preferences)", c_first)
         : g_strdup_printf("%u RAW twins kept (hidden by Preferences)",
                           u_twins));
}

FileOps *
fileops_new(Mover *p_mover, Undo *p_undo, FileOpsReportFn fn_report,
            gpointer p_host) {
   FileOps *p_fo   = g_new0(FileOps, 1);
   p_fo->p_mover   = p_mover;
   p_fo->p_undo    = p_undo;
   p_fo->fn_report = fn_report;
   p_fo->p_host    = p_host;
   return (p_fo);
}

void
fileops_set_hints(FileOps *p_fo, gboolean b_enabled) {
   p_fo->b_hide_hints = !b_enabled;
}

static const char *
_undo_hint(FileOps *p_fo) {
   return (p_fo->b_hide_hints ? "" : " — u to undo");
}

void
fileops_delete(FileOps *p_fo) {
   if (p_fo == NULL) {
      return;
   }
   p_fo->p_nav = NULL; /* whatever is still in flight has nobody to tell */
   fileops_flush(p_fo);
   if (p_fo->p_pool != NULL) {
      g_thread_pool_free(p_fo->p_pool, FALSE, TRUE);
   }
   g_clear_pointer(&p_fo->p_done, g_async_queue_unref);
   g_clear_pointer(&p_fo->p_busy, g_hash_table_unref);
   g_free(p_fo);
}

/* Flushes first: a job still running was started on the folder being left
 * and borrows its Trash, which the caller frees right after this. */
void
fileops_set_folder(FileOps *p_fo, Navigator *p_nav, Trash *p_trash) {
   if (p_fo == NULL) {
      return; /* GObject dispose may run twice; the second pass has freed us */
   }
   fileops_flush(p_fo);
   p_fo->p_nav   = p_nav;
   p_fo->p_trash = p_trash;
}

/* --- targets ---------------------------------------------------------------
 */

GList *
fileops_capture_targets(FileOps *p_fo) {
   g_return_val_if_fail(p_fo != NULL, NULL);
   if (p_fo->p_nav == NULL) {
      return (NULL);
   }
   if (navigator_get_mark_count(p_fo->p_nav) > 0) {
      return (navigator_get_marks(p_fo->p_nav)); /* transfer full */
   }
   GFile *p_cur = navigator_get_current(p_fo->p_nav);
   if (p_cur == NULL) {
      return (NULL);
   }
   return (g_list_prepend(NULL, g_object_ref(p_cur)));
}

/* Two independent things can invalidate a target captured at key-press
 * time: the folder was replaced (single-instance open / drop) behind a
 * prompt, or the file was removed externally while the prompt was up (the
 * folder monitor keeps firing behind the input-only modal grab). */
gboolean
fileops_target_still_in_folder(FileOps *p_fo, GFile *p_file) {
   g_return_val_if_fail(p_fo != NULL, FALSE);
   if (p_fo->p_nav == NULL || p_file == NULL) {
      return (FALSE);
   }
   GFile   *p_dir    = navigator_get_dir(p_fo->p_nav);
   GFile   *p_parent = g_file_get_parent(p_file);
   gboolean b_ok =
      (p_dir != NULL && p_parent != NULL && g_file_equal(p_dir, p_parent));
   g_clear_object(&p_parent);
   return (b_ok && g_file_query_exists(p_file, NULL));
}

/* Computed BEFORE anything is removed: navigator_mark_removed emits
 * "changed" and can move current as a side effect. */
gboolean
fileops_files_include_current(FileOps *p_fo, GList *p_files) {
   g_return_val_if_fail(p_fo != NULL, FALSE);
   if (p_fo->p_nav == NULL) {
      return (FALSE);
   }
   GFile *p_cur = navigator_get_current(p_fo->p_nav);
   for (GList *p_it = p_files; p_cur != NULL && p_it != NULL;
        p_it        = p_it->next) {
      if (g_file_equal(p_cur, G_FILE(p_it->data))) {
         return (TRUE);
      }
   }
   return (FALSE);
}

/* --- trash / delete --------------------------------------------------------
 *
 * There is ONE implementation of `d` and `D`: the background jobs below.
 * A synchronous fileops_trash / fileops_delete_files pair used to sit here
 * as well; the window stopped calling it when the jobs arrived, and it had
 * since drifted (another cursor rule, its own copy of the wording) while
 * holding most of the tests. A caller that needs the result at once queues
 * the job and calls fileops_flush(). */

/* Report the outcome of a permanent delete over p_files, u_failed of which
 * could not be removed for c_error (the first failure's text). A partial
 * failure says both halves and the reason: "Delete failed for 2 files"
 * left open what had become of the others, and why. */
static void
_report_delete(FileOps *p_fo, GList *p_files, guint u_failed,
               const char *c_error, const char *c_raw_note) {
   guint       u_n    = g_list_length(p_files);
   guint       u_done = u_n - u_failed;
   const char *c_why  = c_error != NULL ? c_error : "?";
   char       *c_name = pathutil_display_basename(G_FILE(p_files->data));
   if (u_failed > 0 && u_done > 0) {
      _reportf(p_fo, "Deleted %u image%s permanently; %u failed: %s", u_done,
               u_done == 1 ? "" : "s", u_failed, c_why);
   } else if (u_failed > 1) {
      _reportf(p_fo, "Delete failed for %u images: %s", u_failed, c_why);
   } else if (u_failed == 1) {
      _reportf(p_fo, "Delete failed for %s: %s", c_name, c_why);
   } else if (u_done == 1) {
      _reportf_noted(p_fo, c_raw_note, "Deleted %s permanently (no undo)",
                     c_name);
   } else {
      _reportf_noted(p_fo, c_raw_note,
                     "Deleted %u images permanently (no undo)", u_done);
   }
   g_free(c_name);
}

/* --- background jobs --------------------------------------------------------
 *
 * `d` and `D` from the window: the disk work (a rename into .Trash, an
 * unlink per file -- slow on a network mount or for a few hundred marked
 * files) runs on ONE worker thread, in key-press order, so the UI never
 * waits for it. Everything else stays on the main thread: the worker hands
 * each finished file back through p_done, and a short poll that only runs
 * while jobs are pending applies the results. Publish all completed removals
 * together so the grid updates once per job per poll, including when a
 * filter hides the removed rows. Each job reports once after its last file. A
 * file is dimmed within milliseconds of leaving the disk, usually before the
 * rescan. Usually is not always -- a debounced rescan for some EARLIER change
 * can fire in the gap between the worker's rename and the poll -- so every
 * queued file is announced to the navigator as "removal pending" until its
 * result is applied: a rescan in that gap then keeps the cell as a removed
 * placeholder where it was, instead of dropping it and leaving the apply
 * with a file that is no longer listed.
 *
 * The Trash engine is not thread-safe and the worker borrows it, so the
 * main thread touches it only after fileops_flush(): undo, a folder
 * change, the window's Empty Trash. The flush waits for the worker (a few
 * file operations) and applies what it handed back. */

typedef struct {
   Navigator  *p_nav;    /* owned ref: the folder the job was started in */
   Trash      *p_trash;  /* borrowed; NULL for a permanent delete */
   GList      *p_files;  /* GFile* (owned refs), in order */
   GHashTable *p_set;    /* the same files as a set (borrowed from p_files) */
   gboolean    b_noted;  /* main thread: this job's undo batch is recorded */
   gboolean    b_binned; /* worker: a file of this job is in the Trash's
                          * undo batch already (the next one joins it) */
   gboolean b_kept_current; /* main thread, at the start: the image on
                             * screen was none of the targets */
   char *c_raw_note;        /* main thread, at the start: the RAW twins the
                             * targets leave behind, as report text (owned,
                             * NULL for none) */
   guint u_failed;          /* main thread: files that could not be removed */
   char *c_error;           /* main thread: the first failure's text (owned) */
} Job;

typedef struct {
   Job     *p_job;
   GFile   *p_file; /* borrowed from the job */
   gboolean b_ok;
   char    *c_error; /* owned, NULL on success */
   gboolean b_last;  /* the job's last file: report, then free the job */
} JobDone;

static void
_job_free(Job *p_job) {
   g_object_unref(p_job->p_nav);
   g_hash_table_unref(p_job->p_set);
   g_list_free_full(p_job->p_files, (GDestroyNotify)g_object_unref);
   g_free(p_job->c_error);
   g_free(p_job->c_raw_note);
   g_free(p_job);
}

/* Worker thread: remove one file of p_job -- unlink it, or move it into the
 * job's Trash as part of the job's one undo batch. */
static gboolean
_job_remove_file(Job *p_job, GFile *p_f, GError **p_err) {
   if (p_job->p_trash == NULL) {
      return (trash_permanently_delete(p_f, p_err));
   }
   if (p_job->b_binned) {
      return (trash_bin_more(p_job->p_trash, p_f, p_err));
   }
   /* The job's first file to reach the bin starts the undo batch. */
   p_job->b_binned = trash_bin(p_job->p_trash, p_f, p_err);
   return (p_job->b_binned);
}

/* Worker thread: remove the job's files one by one, handing each result to
 * the main thread as it happens. Touches nothing of the FileOps but the
 * queue and the running count.
 *
 * The job belongs to the main thread from the moment its LAST result is
 * pushed: _job_apply frees it (list nodes included) as soon as the drain
 * tick pops that result, which can be before this thread runs again. So the
 * next node is read BEFORE the push, and nothing of the job is touched
 * after it -- the loop used to step with p_it->next afterwards, a read of a
 * freed node whenever the worker was descheduled right there. */
static void
_job_run(gpointer p_data, gpointer p_user) {
   Job     *p_job  = (Job *)p_data;
   FileOps *p_fo   = (FileOps *)p_user;
   GList   *p_next = NULL;
   for (GList *p_it = p_job->p_files; p_it != NULL; p_it = p_next) {
      GError  *p_err = NULL;
      JobDone *p_d   = g_new0(JobDone, 1);
      p_d->p_job     = p_job;
      p_d->p_file    = G_FILE(p_it->data);
      p_d->b_ok      = _job_remove_file(p_job, p_d->p_file, &p_err);
      p_d->c_error   = (p_err != NULL) ? g_strdup(p_err->message) : NULL;
      g_clear_error(&p_err);
      p_next      = p_it->next;
      p_d->b_last = (p_next == NULL);
      g_async_queue_push(p_fo->p_done, p_d); /* p_job may be gone now */
   }
   g_atomic_int_dec_and_test(&p_fo->i_running);
}

/* Main thread: the job's last file is done -- say how it went. */
/* Appended to a report whose targets did not include the image on screen. */
#define _NOT_ON_SCREEN " (not the image on screen)"

static void
_job_report(FileOps *p_fo, Job *p_job) {
   if (p_job->p_trash == NULL) {
      _report_delete(p_fo, p_job->p_files, p_job->u_failed, p_job->c_error,
                     p_job->c_raw_note);
      return;
   }
   guint u_n = g_list_length(p_job->p_files);
   if (p_job->u_failed > 0 && u_n > 1) {
      _reportf(p_fo, "Trash failed for %u of %u images: %s", p_job->u_failed,
               u_n, p_job->c_error != NULL ? p_job->c_error : "?");
   } else if (u_n > 1) {
      /* The targets were captured at key-press time -- the marks, or the
       * image that was current then. When the image on screen NOW is none
       * of them, say so: "Trashed 2 images" read as if it had gone too. */
      _reportf_noted(p_fo, p_job->c_raw_note, "Trashed %u images%s%s", u_n,
                     p_job->b_kept_current ? _NOT_ON_SCREEN : "",
                     _undo_hint(p_fo));
   } else {
      char *c_name = pathutil_display_basename(G_FILE(p_job->p_files->data));
      if (p_job->u_failed == 0) {
         _reportf_noted(p_fo, p_job->c_raw_note, "Trashed %s%s%s", c_name,
                        p_job->b_kept_current ? _NOT_ON_SCREEN : "",
                        _undo_hint(p_fo));
      } else {
         _reportf(p_fo, "Trash failed for %s: %s", c_name,
                  p_job->c_error != NULL ? p_job->c_error : "?");
      }
      g_free(c_name);
   }
}

/* TRUE iff the entry at i_idx can take the cursor for good: listed, not
 * removed, and not one of p_job's files (those are on their way out). */
static gboolean
_can_take_cursor(FileOps *p_fo, Job *p_job, gint i_idx) {
   if (i_idx < 0 || (guint)i_idx >= navigator_get_count(p_fo->p_nav)) {
      return (FALSE);
   }
   GFile *p_f = navigator_get_file(p_fo->p_nav, (guint)i_idx);
   return (p_f != NULL && !navigator_is_removed(p_fo->p_nav, p_f) &&
           !g_hash_table_contains(p_job->p_set, p_f));
}

/* The current file was just removed by p_job: put the cursor on the
 * NEAREST entry that stays -- the next one when both neighbours are equally
 * near, which is the plain "trash, then next" of a single `d`. For a
 * multi-selection that keeps the cursor beside where it was: stepping to
 * the next live entry instead walked it through the files still being
 * removed and left it behind the whole block, rows away from a selection
 * that had been made upwards, and the view scrolled after it. With nothing
 * left to go to, navigator_next parks the cursor. */
static void
_leave_removed_current(FileOps *p_fo, Job *p_job) {
   gint i_cur = navigator_get_current_index(p_fo->p_nav);
   gint i_n   = (gint)navigator_get_count(p_fo->p_nav);
   for (gint i_d = 1; i_cur >= 0 && i_d < i_n; i_d++) {
      gint i_to = _can_take_cursor(p_fo, p_job, i_cur + i_d)   ? i_cur + i_d
                  : _can_take_cursor(p_fo, p_job, i_cur - i_d) ? i_cur - i_d
                                                               : -1;
      if (i_to >= 0) {
         navigator_set_current(p_fo->p_nav, (guint)i_to);
         return;
      }
   }
   navigator_next(p_fo->p_nav); /* skip removed -> next live, or park */
}

/* Only step off a placeholder if filtering has not already moved the
 * cursor. A file the job failed on can be a placeholder too: it vanished
 * by other hands while it was pending, and a re-read in that window kept
 * its cell (the navigator cannot know the job will fail). If it was the
 * current file, the cursor leaves it as it leaves any removed entry --
 * nothing else would, and current must never rest on a file that is gone.
 * The cell itself stays grey until a refresh, like a removed one. */
static void
_leave_placeholder(FileOps *p_fo, Job *p_job, GFile *p_file) {
   GFile *p_cur = navigator_get_current(p_fo->p_nav);
   if (p_cur != NULL && g_file_equal(p_cur, p_file) &&
       navigator_is_removed(p_fo->p_nav, p_file)) {
      _leave_removed_current(p_fo, p_job);
   }
}

/* Successful files borrowed from one job. Publish them before the job
 * reports and frees them, or when the worker queue runs dry mid-job. */
static void
_publish_removals(FileOps *p_fo, Job *p_job, GList **pp_removed) {
   GList *p_removed = g_steal_pointer(pp_removed);
   if (p_removed == NULL) {
      return;
   }
   if (p_removed->next == NULL) {
      navigator_mark_removed(p_job->p_nav, p_removed->data);
   } else {
      navigator_mark_removed_list(p_job->p_nav, p_removed);
   }
   g_list_free(p_removed);
   /* A filter can already have moved the cursor. Otherwise leave the
    * dimmed placeholder once, after all completed files are marked. */
   GFile *p_cur = navigator_get_current(p_job->p_nav);
   if (p_cur != NULL && p_fo->p_nav == p_job->p_nav &&
       g_hash_table_contains(p_job->p_set, p_cur) &&
       navigator_is_removed(p_job->p_nav, p_cur)) {
      _leave_removed_current(p_fo, p_job);
   }
}

/* Main thread: one file of a job is done. Applied only while the folder
 * the job was started in is still the open one; after a folder change the
 * file is removed on disk all the same and there is nothing to update. */
static void
_job_apply(FileOps *p_fo, JobDone *p_d, GList **pp_removed) {
   Job     *p_job  = p_d->p_job;
   gboolean b_here = (p_fo->p_nav != NULL && p_fo->p_nav == p_job->p_nav);
   g_hash_table_remove(p_fo->p_busy, p_d->p_file);
   /* Decided either way now. On the job's own navigator (it holds a ref),
    * whether or not that folder is still the open one. */
   navigator_set_removal_pending(p_job->p_nav, p_d->p_file, FALSE);
   if (!p_d->b_ok) {
      g_message("ggaze: remove failed: %s",
                p_d->c_error != NULL ? p_d->c_error : "?");
      p_job->u_failed++;
      if (p_job->c_error == NULL) {
         p_job->c_error = g_steal_pointer(&p_d->c_error);
      }
      if (b_here) {
         _leave_placeholder(p_fo, p_job, p_d->p_file);
      }
   } else if (b_here) {
      *pp_removed = g_list_prepend(*pp_removed, p_d->p_file);
      /* Once per job: its files are ONE batch on the Trash's undo stack,
       * and the coordinator counts batches. Recorded per file, a marked
       * set of three counted as three steps newer than an earlier move. */
      if (p_job->p_trash != NULL && !p_job->b_noted) {
         undo_record_trash(p_fo->p_undo);
         p_job->b_noted = TRUE;
      }
   }
   if (p_d->b_last) {
      _publish_removals(p_fo, p_job, pp_removed);
      if (b_here) {
         _job_report(p_fo, p_job);
      }
      _job_free(p_job);
   }
   g_free(p_d->c_error);
   g_free(p_d);
}

/* One worker processes one job at a time, so results from different
 * jobs cannot interleave. */
static void
_drain(FileOps *p_fo) {
   GList   *p_removed = NULL;
   Job     *p_partial = NULL;
   JobDone *p_d;
   while (p_fo->p_done != NULL &&
          (p_d = (JobDone *)g_async_queue_try_pop(p_fo->p_done)) != NULL) {
      p_partial = p_d->b_last ? NULL : p_d->p_job;
      _job_apply(p_fo, p_d, &p_removed);
   }
   if (p_partial != NULL) {
      _publish_removals(p_fo, p_partial, &p_removed);
   }
}

static gboolean
_drain_tick(gpointer p_data) {
   FileOps *p_fo = (FileOps *)p_data;
   /* Read before the drain: a job that finishes in between is caught by
    * the next tick, never lost. */
   gboolean b_running = g_atomic_int_get(&p_fo->i_running) > 0;
   _drain(p_fo);
   if (b_running) {
      return (G_SOURCE_CONTINUE);
   }
   p_fo->u_drain_id = 0;
   return (G_SOURCE_REMOVE);
}

/* How often the main thread looks for finished files while a job runs. */
#define GGAZE_FILEOPS_POLL_MS 10

/* Queue p_files (transfer full) for removal on the worker: into p_trash,
 * or permanently for NULL. Each is announced to the navigator as pending
 * until _job_apply has dealt with it (see "background jobs" above). */
static void
_job_start(FileOps *p_fo, Trash *p_trash, GList *p_files) {
   if (p_fo->p_pool == NULL) {
      p_fo->p_pool = g_thread_pool_new(_job_run, p_fo, 1, TRUE, NULL);
      p_fo->p_done = g_async_queue_new();
   }
   /* (A statement of its own: a multi-line one inside the aligned run
    * below is laid out differently by clang-format 18 and 22.) */
   gboolean b_kept = navigator_get_current(p_fo->p_nav) != NULL &&
                     !fileops_files_include_current(p_fo, p_files);

   Job *p_job            = g_new0(Job, 1);
   p_job->p_nav          = (Navigator *)g_object_ref(p_fo->p_nav);
   p_job->p_trash        = p_trash;
   p_job->p_files        = p_files;
   p_job->b_kept_current = b_kept;
   p_job->c_raw_note     = _raw_twins_note(p_fo->p_nav, p_files);
   p_job->p_set =
      g_hash_table_new((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal);
   for (GList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      g_hash_table_add(p_job->p_set, p_it->data);
      navigator_set_removal_pending(p_job->p_nav, G_FILE(p_it->data), TRUE);
   }
   g_atomic_int_inc(&p_fo->i_running);
   g_thread_pool_push(p_fo->p_pool, p_job, NULL);
   if (p_fo->u_drain_id == 0) {
      p_fo->u_drain_id =
         g_timeout_add(GGAZE_FILEOPS_POLL_MS, _drain_tick, p_fo);
   }
}

/* The files of p_files that are not already queued or in flight, each
 * noted as busy now (transfer full). A second `d` on a file whose first one
 * has not landed yet (key repeat) must not queue it again: the second job
 * could only fail on a file that is gone. */
static GList *
_claim_files(FileOps *p_fo, GList *p_files) {
   if (p_fo->p_busy == NULL) {
      p_fo->p_busy =
         g_hash_table_new_full((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal,
                               (GDestroyNotify)g_object_unref, NULL);
   }
   GList *p_out = NULL;
   for (GList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      if (g_hash_table_add(p_fo->p_busy, g_object_ref(p_it->data))) {
         p_out = g_list_prepend(p_out, g_object_ref(p_it->data));
      }
   }
   return (g_list_reverse(p_out));
}

void
fileops_flush(FileOps *p_fo) {
   g_return_if_fail(p_fo != NULL);
   while (g_atomic_int_get(&p_fo->i_running) > 0) {
      g_usleep(200); /* the worker is on a handful of file operations */
   }
   _drain(p_fo);
   if (p_fo->u_drain_id != 0) {
      g_source_remove(p_fo->u_drain_id);
      p_fo->u_drain_id = 0;
   }
}

/* The files of p_files (transfer full, consumed) that are still in the open
 * folder; the others are un-claimed again and dropped. */
static GList *
_keep_present(FileOps *p_fo, GList *p_files) {
   GList *p_out = NULL;
   for (GList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      GFile *p_f = G_FILE(p_it->data);
      if (fileops_target_still_in_folder(p_fo, p_f)) {
         p_out = g_list_prepend(p_out, g_object_ref(p_f));
      } else {
         g_hash_table_remove(p_fo->p_busy, p_f);
      }
   }
   g_list_free_full(p_files, (GDestroyNotify)g_object_unref);
   return (g_list_reverse(p_out));
}

void
fileops_trash_async(FileOps *p_fo, GList *p_files) {
   g_return_if_fail(p_fo != NULL);
   if (p_fo->p_nav == NULL || p_fo->p_trash == NULL || p_files == NULL) {
      return;
   }
   GList *p_claimed = _claim_files(p_fo, p_files);
   if (p_claimed == NULL) {
      return; /* already on their way to the bin */
   }
   p_claimed = _keep_present(p_fo, p_claimed);
   if (p_claimed == NULL) {
      _report(p_fo, "Nothing trashed — the file is gone");
      return;
   }
   _job_start(p_fo, p_fo->p_trash, p_claimed);
}

void
fileops_delete_files_async(FileOps *p_fo, GList *p_files) {
   g_return_if_fail(p_fo != NULL);
   if (p_fo->p_nav == NULL || p_files == NULL) {
      return;
   }
   GList *p_claimed = _claim_files(p_fo, p_files);
   if (p_claimed != NULL) {
      _job_start(p_fo, NULL, p_claimed);
   }
}

/* --- move -------------------------------------------------------------------
 */

/* After mover_move() (success or partial failure), dim every LISTED target
 * that is no longer at its original path, so the grid never shows a file
 * that is not where it thinks it is. That is a statement about the grid,
 * not about the move: a target can be gone because it was moved, or because
 * it had vanished before the move ran -- how many files MOVED is the
 * mover's to say (mover_get_moved_count), and counting here reported a
 * vanished file as "Moved 1 of 1" and recorded an undo for it. A target the
 * listing has dropped already has no cell to dim, and marking it would put
 * a file that is not listed into the removed set. */
static void
_dim_gone_targets(FileOps *p_fo, GList *p_files) {
   /* All of them in one go: dimmed one by one, each file was a "changed"
    * emission that made the grid walk every cell -- N x N for a selection
    * the size of the folder. (Unlisted targets are the navigator's to
    * ignore.) */
   GList *p_gone = NULL;
   for (GList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      if (!g_file_query_exists(G_FILE(p_it->data), NULL)) {
         p_gone = g_list_prepend(p_gone, p_it->data);
      }
   }
   navigator_mark_removed_list(p_fo->p_nav, p_gone);
   g_list_free(p_gone);
}

/* The file that was current when a move began (p_was, NULL if none of the
 * targets) is dimmed now and still current: step off it. Decided by the
 * cell, not by the move's count, for both ways a move can end badly -- a
 * current target that failed to move and is still there keeps the cursor,
 * and one that had vanished (dimmed, although nothing moved) loses it:
 * current is never a removed entry. */
static void
_leave_moved_current(FileOps *p_fo, GFile *p_was) {
   GFile *p_cur = navigator_get_current(p_fo->p_nav);
   if (p_was != NULL && p_cur != NULL && g_file_equal(p_cur, p_was) &&
       navigator_is_removed(p_fo->p_nav, p_cur)) {
      navigator_next(p_fo->p_nav);
   }
}

static void
_report_move(FileOps *p_fo, const SettingsPair *p_dest, gboolean b_ok,
             guint u_moved, guint u_n, const GError *p_err,
             const char *c_raw_note) {
   const char *c_why = p_err != NULL ? p_err->message : "(no detail)";
   if (b_ok) {
      /* A move is undoable, and says so like a trash does. */
      _reportf_noted(p_fo, c_raw_note, "Moved %u image%s to %s%s", u_n,
                     u_n == 1 ? "" : "s", p_dest->c_name, _undo_hint(p_fo));
      return;
   }
   g_message("ggaze: move to '%s' failed: %s", p_dest->c_name, c_why);
   if (u_moved > 0) {
      _reportf(p_fo, "Moved %u of %u images to %s; then failed: %s", u_moved,
               u_n, p_dest->c_name, c_why);
   } else {
      _reportf(p_fo, "Move to %s failed: %s", p_dest->c_name, c_why);
   }
}

gboolean
fileops_move(FileOps *p_fo, guint u_dest_idx, GList *p_files) {
   g_return_val_if_fail(p_fo != NULL, FALSE);
   if (p_fo->p_nav == NULL || p_fo->p_mover == NULL || p_files == NULL) {
      return (FALSE);
   }
   const GPtrArray *p_dests = mover_get_dests(p_fo->p_mover);
   if (p_dests == NULL || u_dest_idx >= p_dests->len) {
      return (FALSE);
   }
   const SettingsPair *p_dest =
      g_ptr_array_index((GPtrArray *)p_dests, u_dest_idx);
   /* What `d` / `D` queued before this `m` is applied first: a trash still
    * in flight noted its undo batch only when its first result was
    * drained, i.e. AFTER this move, and `u` then took the two back in the
    * wrong order. (It also makes the targets' removed state current.) */
   fileops_flush(p_fo);
   guint u_n        = g_list_length(p_files);
   char *c_raw_note = _raw_twins_note(p_fo->p_nav, p_files);
   /* Before mover_move/_dim_gone_targets: navigator_mark_removed emits
    * "changed" and can move current as a side effect. The targets were
    * captured at key-press time, so by the time a prompt is answered
    * current may have moved on by itself: only a current file that is one
    * of them is stepped off afterwards. */
   GFile *p_was = NULL;
   if (fileops_files_include_current(p_fo, p_files)) {
      p_was = g_object_ref(navigator_get_current(p_fo->p_nav));
   }
   GError  *p_err   = NULL;
   gboolean b_ok    = mover_move(p_fo->p_mover, p_files, p_dest, &p_err);
   guint    u_moved = mover_get_moved_count(p_fo->p_mover);
   _dim_gone_targets(p_fo, p_files);
   if (u_moved > 0) {
      undo_record_move(p_fo->p_undo); /* the mover recorded these */
   }
   _leave_moved_current(p_fo, p_was);
   _report_move(p_fo, p_dest, b_ok, u_moved, u_n, p_err, c_raw_note);
   g_free(c_raw_note);
   g_clear_error(&p_err);
   g_clear_object(&p_was);
   return (b_ok);
}

/* --- undo -------------------------------------------------------------------
 */

/* An undo that could not put every file back. c_done says what DID come
 * back ("Restored a.jpg from Trash", "Moved 2 back"; NULL when nothing
 * did), u_failed files did not, and p_err is the first failure, which names
 * its file. Both are said: "Undo failed: ..." alone, for a batch of which
 * all but one file had come back, hid the files that were restored. */
static void
_report_undo_failure(FileOps *p_fo, const char *c_done, guint u_failed,
                     const GError *p_err) {
   const char *c_why = p_err != NULL ? p_err->message : "?";
   g_message("ggaze: undo failed for %u file(s): %s", u_failed, c_why);
   if (c_done != NULL) {
      _reportf(p_fo, "%s, %u failed: %s", c_done, u_failed, c_why);
   } else if (u_failed > 1) {
      _reportf(p_fo, "Undo failed for %u images: %s", u_failed, c_why);
   } else {
      _reportf(p_fo, "Undo failed: %s", c_why);
   }
}

/* What a trash undo brought back, for the status line (owned; NULL for
 * nothing): "Restored IMG_0003.jpg from Trash" for one file, "Restored 5
 * images from Trash" for a batch. By name, because `u` walks back through
 * one trash after the other now, and "Restored from Trash" did not say
 * which of them had just come back. */
static char *
_restored_text(GList *p_back) {
   guint u_n = g_list_length(p_back);
   if (u_n == 0) {
      return (NULL);
   }
   if (u_n > 1) {
      return (g_strdup_printf("Restored %u images from Trash", u_n));
   }
   char *c_name = pathutil_display_basename(G_FILE(p_back->data));
   char *c_text = g_strdup_printf("Restored %s from Trash", c_name);
   g_free(c_name);
   return (c_text);
}

/* Restore the newest batch on the Trash's undo stack; the next `u` gets the
 * one before it. The folder is re-read whenever a file is back -- after a
 * partial failure too, or the restored files would stay dimmed placeholders
 * next to a status line saying they are back. */
static void
_undo_trash(FileOps *p_fo) {
   Trash  *p_trash  = p_fo->p_trash;
   GError *p_err    = NULL;
   GList  *p_back   = NULL;
   guint   u_failed = 0;

   gboolean b_ok   = trash_restore_last(p_trash, &p_back, &u_failed, &p_err);
   char    *c_done = _restored_text(p_back);
   if (p_back != NULL) {
      navigator_rescan(p_fo->p_nav); /* re-list; restored files un-removed */
   }
   undo_note_done(p_fo->p_undo, GGAZE_UNDO_TRASH, b_ok);
   if (b_ok) {
      _report(p_fo, c_done);
   } else {
      _report_undo_failure(p_fo, c_done, u_failed, p_err);
   }
   g_free(c_done);
   g_clear_error(&p_err);
   g_list_free_full(p_back, (GDestroyNotify)g_object_unref);
}

/* The files reappear at their original path in the folder they came from,
 * so a rescan of the CURRENT folder only visibly restores them if that is
 * where they were moved from; the move itself is undone on disk either way
 * -- for every file that will go back, like the trash undo above. */
static void
_undo_move(FileOps *p_fo) {
   GError  *p_err    = NULL;
   guint    u_back   = 0;
   guint    u_failed = 0;
   gboolean b_ok = mover_undo_last(p_fo->p_mover, &u_back, &u_failed, &p_err);
   if (u_back > 0) {
      navigator_rescan(p_fo->p_nav);
   }
   undo_note_done(p_fo->p_undo, GGAZE_UNDO_MOVE, b_ok);
   if (b_ok) {
      _report(p_fo, "Move undone");
   } else {
      char *c_done =
         (u_back > 0) ? g_strdup_printf("Moved %u back", u_back) : NULL;
      _report_undo_failure(p_fo, c_done, u_failed, p_err);
      g_free(c_done);
   }
   g_clear_error(&p_err);
}

/* Neither engine has anything left to undo. That is not the same as an
 * empty .Trash: files binned before the folder was (re)opened, or pushed
 * out of the bounded undo stack, are still in it -- a dot-folder the grid
 * never lists. A bare "Nothing to undo" after `u u u` read as "everything
 * is back"; the count says what is not. */
static void
_report_nothing_to_undo(FileOps *p_fo) {
   guint u_left = (p_fo->p_trash != NULL) ? trash_count(p_fo->p_trash) : 0;
   if (u_left == 0) {
      _report(p_fo, "Nothing to undo");
      return;
   }
   _reportf(p_fo, "Nothing more to undo — %u earlier image%s still in .Trash",
            u_left, u_left == 1 ? " is" : "s are");
}

/* One step back per call, most recent first across both engines
 * (undo_choose): every trash batch still on the Trash's stack, and the one
 * move the mover holds. */
void
fileops_undo(FileOps *p_fo) {
   g_return_if_fail(p_fo != NULL);
   if (p_fo->p_nav == NULL) {
      return;
   }
   fileops_flush(p_fo); /* a `d` still in flight is what `u` is about */
   gboolean b_trash_ok = p_fo->p_trash != NULL && trash_can_undo(p_fo->p_trash);
   gboolean b_move_ok  = p_fo->p_mover != NULL && mover_can_undo(p_fo->p_mover);
   switch (undo_choose(p_fo->p_undo, b_trash_ok, b_move_ok)) {
   case GGAZE_UNDO_MOVE:
      _undo_move(p_fo);
      break;
   case GGAZE_UNDO_TRASH:
      _undo_trash(p_fo);
      break;
   default:
      _report_nothing_to_undo(p_fo);
      break;
   }
}
