# term

Full-screen TTY helpers on top of [`tty`](os.md): alternate screen, Kitty/ANSI
key decode, and cursor/SGR escapes. For the full list of generated signatures, run `modc doc term`.

```c
#include <term>
```

Open with a config (or `term_set_config` then `term_open()`):

```c
TermConfig cfg = {0};
cstr_write(cfg.prog, "myapp");
cfg.require_kitty = true;   /* hard-require Kitty */
cfg.mouse = true;           /* mouse + bracketed paste */
cfg.allow_non_tty = true;   /* degrade to 24×80 */
cfg.reserve_bottom = 1;     /* hide one row (modeline) */
cstr_write(cfg.title, "MyApp"); /* optional initial OSC title */
cfg.on_paste = my_paste;    /* owns malloc'd char[..]; free(ptr); optional */
cfg.on_resize = my_resize;  /* optional */

if (!term_open(cfg)) {
    return 1;
}
defer term_close();
```

Defaults (zero `TermConfig`; `prog` becomes `"term"`): Kitty optional, no
mouse/paste, require a real TTY, no reserved rows, no handlers. Paste and resize
handlers are borrowed for the session and must outlive `term_open`.
`term_set_config` / `term_open(TermConfig)` take the config by value with
`[[retains]]`: the struct is copied, but function-pointer fields stay borrowed
for the session (do not free or reload the handler bodies while open).

Key and modifier codes (`TermKeyUp`, `TermCTL`, …) are `uint32_t` constants so
they combine with `uint32_t` without a helper.

| API | Role |
| --- | --- |
| `term_open` / `term_open(TermConfig)` / `term_close` | lifecycle |
| `term_set_config` | update policy without opening (also used by resume) |
| `term_suspend` / `term_resume` | hand TTY to a child shell |
| `term_read_key` / `term_try_read_key` | decode Kitty CSI-u or classic ANSI |
| `term_move` / `term_erase_*` / `term_write` / `term_flush` | paint |
| `term_rows` / `term_cols` / `term_refresh_size` | geometry (`reserve_bottom` applied) |
| `term_set_title` | OSC 0 title (`const char[..]`) |

`term_write` takes `const char[..]`; an overload accepts `(const char* s, size_t n)` for C-sized buffers.

Host plumbing stays in `tty` (raw/cooked, size, stdio). Set `TERM_DEBUG=1` for
a byte trace at `/tmp/term_debug.log`.

Paste and resize are delivered only through `TermConfig` handlers; there is no
stdlib event bus. `on_paste` receives an owned `char[..]` (`free(ptr(data))`
when finished). Apps that want a ring queue keep a local `event` package and
wire `on_paste` / `on_resize` to `event_enqueue`.
