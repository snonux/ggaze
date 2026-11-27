#ifndef GGAZE_RUNNER_H
#define GGAZE_RUNNER_H

/*:*
 * ggaze — async shell script runner (`!`) with %f/%d expansion
 *
 * Holds an ordered list of scripts (SettingsPair: name + command, the command
 * may contain %f and %d) read from GSettings. Plain-C.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "settings-pair.h"

#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct Runner Runner;

Runner          *runner_new(void);
void             runner_delete(Runner *p_r);
void             runner_set_scripts(Runner *p_r, const GPtrArray *p_scripts);
const GPtrArray *runner_get_scripts(Runner *p_r);

/* Run the script (p_script->c_value) via /bin/sh -c. %f stands for the path
 * of p_file and %d for that of p_dir ("" when NULL): each reaches the script
 * as one argument, bare or inside the template's own quotes alike, and is
 * never parsed as shell text. Async: calls p_cb (on the main thread) when
 * the process exits. p_data is passed to p_cb as-is. */
gboolean runner_run(Runner *p_r, GFile *p_file, GFile *p_dir,
                    const SettingsPair *p_script, GAsyncReadyCallback p_cb,
                    gpointer p_data, GError **p_err);

/* TRUE iff the template c_command names the image: it has a %f placeholder
 * ("%%f" is a literal "%f", not one). A script that does cannot run
 * without an image; one that only uses %d works on the folder. */
gboolean runner_command_uses_file(const char *c_command);

/* Finish: returns the exit code, or -1 on error. Stateless (no Runner).
 * With p_said non-NULL, *p_said receives the first non-empty line the
 * script wrote to stderr -- trimmed, valid UTF-8, at most a status line
 * long; caller frees -- or NULL when it wrote none. That is the script's
 * own word on why it failed; "exit 1" alone tells the user nothing.
 * Everything it wrote (up to 64 KiB) is passed on to ggaze's own stderr
 * here, so a terminal or the journal still shows it. */
int runner_run_finish(GAsyncResult *p_res, char **p_said, GError **p_err);

G_END_DECLS

#endif /* GGAZE_RUNNER_H */