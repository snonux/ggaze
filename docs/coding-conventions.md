# Coding Conventions

ggaze follows the **c-best-practices** skill
(`~/.agents/skills/c-best-practices/SKILL.md`). That skill and its references
are authoritative; this page summarizes the conventions as they apply to
ggaze so contributors don't have to context-switch. When in doubt, the skill
wins.

## Source style

- **Indentation**: 3 spaces, no tabs.
- **Line length**: max 80 chars.
- **Braces**: K&R — opening brace on the same line as the statement/condition.
- **Pointer asterisk**: on the variable, not the type — `Token *p_token`, not
  `Token* p_token`.
- **Returns**: parenthesized — `return (p_token);`. Return type on its own
  line above the function name.
- **Comments**: `/* ... */` throughout (the tree has no `//` comments). A
  short trailing comment behind a declaration or a statement is normal
  here (struct fields are documented that way); a comment that explains
  *why* goes on its own lines above the code. clang-format reflows and
  aligns trailing comments, so keep them short.
- **Checked by a machine**: `clang-format --dry-run --Werror` (layout,
  clean under both clang-format 18 and the current release),
  `build-aux/check-return-parens.sh` (the `return (x);` rule, which
  clang-format cannot see) and `build-aux/check-module-map.sh` (every
  source file is in AGENTS.md's module map). The last two run as unit
  tests, so every CI lane runs them.

## Naming

| Category          | Convention                  | ggaze examples                          |
|-------------------|-----------------------------|------------------------------------------|
| Types             | PascalCase                  | `GgazeWindow`, `GgazeViewer`, `GgazeGrid`, `Navigator`, `Thumbnail`, `TextureCache`, `FileOps` |
| Functions         | `module_action` (snake_case)| `navigator_new`, `navigator_next`, `ggaze_viewer_set_texture`, `ggaze_grid_get_selected_file`, `trash_bin`, `mover_move`, `opener_launch`, `runner_run`, `loader_load_async`, `clipboard_copy_uris` |
| Variables         | `prefix_name` (type prefix) | `p_nav`, `p_texture`, `i_count`, `c_path`, `u_idx`, `b_disposed`, `d_zoom` |
| Macros/constants  | UPPER_SNAKE_CASE            | `GGAZE_APP_ID`, `GGAZE_IMAGE_MAX_SIDE`, `GGAZE_GRID_MAX_COLUMNS` |
| Enum values       | `MODULE_PREFIX_NAME`        | `GGAZE_SORT_NAME`, `GGAZE_BG_DARK` |
| Callbacks         | `_name_cb` (static)         | `_nav_changed_cb`, `_load_finish_cb`, `_save_done_cb` |
| Static/private fns| `_name`                     | `_set_grid_size`, `_anim_start`, `_report_delete` |

Variable prefixes: `p_` pointer, `i_` int, `c_` char/string, `u_` unsigned,
`b_` bool, `d_` double, and `st_` / `t_` for a struct held by value. Use
them consistently. GObject widget types carry the `ggaze_` function prefix
(`ggaze_viewer_*`, `ggaze_grid_*`, `ggaze_window_*`); plain-C modules use
their bare module name.

## Module layout (one module per file pair)

Every module is a `foo.h` + `foo.c` pair named after its main type. Related
types (element, iterator, state) live in the same pair, not split out.

```
navigator.h / navigator.c   → Navigator
viewer.h    / viewer.c      → GgazeViewer
gridview.h  / gridview.c    → GgazeGrid
loader/loader.h / loader.c  → functions only (sniff, dispatch, load); the
                              decoders are loader/backends/*.c
trash.h     / trash.c       → Trash
mover.h     / mover.c       → Mover      (its entries are SettingsPair)
opener.h    / opener.c      → Opener     (likewise)
runner.h    / runner.c      → Runner     (likewise)
enhancer.h  / enhancer.c    → Enhancer   [GEGL, optional]
clipboard.h / clipboard.c   → helpers (no type)
thumbnail.h / thumbnail.c   → Thumbnail
settings.h  / settings.c    → Settings, a wrapper over GSettings
```

The full, current list is the module map in `AGENTS.md`.

### Lifecycle: `_new` / `_delete`

Every concrete type gets `Type *type_new(...)` and `void type_delete(Type *p)`.
Pair every `_new` with a `_delete`; never leave allocation unbalanced.

```c
Navigator *
navigator_new(GFile *p_dir, GgazeSort e_sort, gboolean b_wrap,
              gboolean b_hide_raw);

void
navigator_delete(Navigator *p_nav);
```

Where a free function goes to a generic callback (`g_list_free_full`,
`g_ptr_array_new_with_free_func`, a `GTask`'s data), the tree passes the
`_free` / `_delete` function itself, cast to `GDestroyNotify` where the
signature differs (`settings_pair_free`, `(GDestroyNotify)g_object_unref`);
there are no separate `_cb` wrappers.

### Traversal

No module has an iterator type. A container is walked by index
(`navigator_get_count` + `navigator_get_file`) or hands out a borrowed
`GPtrArray` / `GList` (`opener_get_progs`); say in the header comment who
owns what comes back.

### Accessors

`module_get_field(obj)`, `module_set_field(obj, val)` — functions, also for
trivial access (the structs are opaque outside their `.c`).

## Headers

- **Header guards** UPPERCASE, project-prefixed, derived from filename:
  `#ifndef GGAZE_NAVIGATOR_H` / `#define GGAZE_NAVIGATOR_H`.
- **Header order** inside a header: guard, includes, macros, enums, structs,
  `new`/`delete`, then the rest.
- **`.c` include order**: own header first, a blank line, system `<...>`
  headers, then project `"..."` headers. Forward declarations of statics
  follow the includes.

## Errors

- **Programming errors** (a NULL where the contract forbids one) are caught
  at the top of public functions with `g_return_if_fail` /
  `g_return_val_if_fail`: a logged critical and an early return, not an
  abort. There is no project-specific fatal macro.
- **Recoverable** errors via a documented return: a `gboolean` (or `NULL`)
  plus a `GError **` (loader, file I/O, the edit engine), following GLib's
  conventions; what the user is told is a status line built from the
  error's message.
- Decoders return `NULL` + set `GError **` on failure; the window shows a
  placeholder and advances — never crash on a bad file.

## Globals

Minimal. Any global is named UPPER or `_prefix` and lives in the module that
owns it. No module reaches into another's globals — go through accessors.

## GObject / GTK notes

GTK/GObject types (`GgazeWindow`, `GgazeViewer`, `GgazeGrid`) use `G_DEFINE_TYPE`
and GObject conventions (constructed/dispose) for the GObject side; the
`_new`/`_delete` skill pattern still applies to the plain-C modules
(`Navigator`, `Trash`, `Mover`, `Opener`, `Runner`, `Enhancer`, `Thumbnail`,
`TextureCache`, `FileOps`, ...) that have no GObject parent.
Keep the two worlds clean: plain-C modules own no GtkWidget and are unit-testable
without a display.

## Testing

Each plain-C module pair ships a `tests/test_<module>.c` using GLib's `GTest`
framework, run via `meson test`; the line-coverage target and how CI gates
it are in `AGENTS.md` ("Build / test / coverage", "Two test tracks").
GObject/GTK widgets and cross-module flows are covered by the integration
track (real GTK on a real display, Xvfb in CI); the logic lives in the
plain-C modules so it is testable without a display.
Beyond tests, run the `auditing-code-quality` skill (C-adapted:
`c-best-practices` + `find-code-bugs` + `solid-principles` +
`beyond-solid-principles`) at milestone boundaries and track findings via
`agent-task-management`.