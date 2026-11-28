# utf8

Rune-oriented helpers over `char[..]` byte views. Import alongside `str` (bytes)
when you need Unicode-aware navigation, width, or validation:

```c
import "utf8";
```

Offsets are byte indexes. There is no grapheme clustering; width is a terminal
column heuristic (East Asian Width style), not Unicode UAX #11.

Readers are methods on `char[..]` (same pattern as `str` / `path`). Encode and
per-rune width stay free functions.

## Decode

| API | Behavior |
| --- | --- |
| `s.decode_rune(offset)` → `(rune, size)` | Tolerant: bad/truncated bytes yield `(first_byte, 1)`. Empty/OOB → `(0, 0)`. |
| `s.decode_strict(offset)` → `(rune, size)` | Rejects overlongs, surrogates, truncated sequences → `(0, 0)`. |
| `s.is_utf8()` | True iff every rune is well-formed (empty is valid). |
| `s.complete_len()` | Longest prefix ending on a rune boundary (drops an incomplete trail). |

Prefer the tolerant decode for editors and paint paths; use strict / `is_utf8`
for JSON and other interchange formats. `complete_len` is for buffered writers
(`fs.Writer.flush` holds a 1–3 byte trail).

## Encode and navigation

```c
size_t utf8_encode_rune(uint32_t r, char[..] out); /* needs cap ≥ 4; surrogates → U+FFFD */
size_t s.next_offset(size_t offset);
size_t s.prev_offset(size_t offset);
```

## Display width

```c
int rune_display_width(uint32_t r);   /* 0 / 1 / 2 columns; controls → 0 */
int s.prefix_cols(size_t byte_end);
```

`prefix_cols` sums widths over `s[0..byte_end)`, treating zero-width runes as
one column (caret / fill convention used by TUI tools).
