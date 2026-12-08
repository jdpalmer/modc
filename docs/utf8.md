# utf8

Rune-oriented helpers over `char[..]` byte views. Import alongside `str` (bytes)
when you need Unicode-aware navigation, width, or validation. For the full list of
generated signatures, run `modc doc utf8`. Import with:

```c
#include <utf8>
```

Offsets are byte indexes. There is no grapheme clustering; width is a terminal
column heuristic (East Asian Width style), not Unicode UAX #11.

Readers are methods on `char[..]` (same pattern as `str` / `path`). Encode,
per-rune width, and scalar checks stay free functions.

## Decode

| API | Behavior |
| --- | --- |
| `s.decode_rune(offset)` → `(rune, size)` | Tolerant: well-formed runes as usual; invalid/truncated → `(first_byte, 1)` (checks continuations, overlongs, surrogates). Empty/OOB → `(0, 0)`, not U+FFFD. |
| `s.decode_strict(offset)` → `(rune, size)` | Rejects overlongs, surrogates, truncated sequences → `(0, 0)`. |
| `s.is_utf8()` | True iff every rune is well-formed (empty is valid). |
| `s.complete_len()` | Longest prefix ending on a rune boundary (drops an incomplete trail). |
| `s.rune_count()` | Rune count under tolerant decode (bad bytes count as one each). |

Prefer tolerant decode for editors and paint paths; use strict decode or `is_utf8`
for JSON and other interchange formats. `complete_len` is for buffered writers
(`fs.Writer.flush` holds a 1–3 byte trail). Unlike Go's `utf8.DecodeRune`,
empty input yields `(0, 0)` rather than `(U+FFFD, 0)`.

## Encode and scalars

```c
bool utf8_valid_rune(uint32_t r);           /* not surrogate / ≤ U+10FFFF */
bool utf8_rune_start(char b);               /* not a continuation byte */
int utf8_rune_len(uint32_t r);              /* 1..4, or -1 if invalid */
size_t utf8_encode_rune(uint32_t r, char[..] out); /* needs cap ≥ 4; bad → U+FFFD */
size_t s.next_offset(size_t offset);
size_t s.prev_offset(size_t offset);
```

Constants: `Utf8RuneError` (U+FFFD), `Utf8MaxBytes` (4), `Utf8RuneSelf` (0x80),
`Utf8MaxRune` (U+10FFFF).

## Display width

```c
int utf8_rune_width(uint32_t r);   /* 0 / 1 / 2 columns; controls → 0 */
int s.prefix_cols(size_t byte_end);
```

`prefix_cols` sums widths over `s[0..byte_end)`, treating zero-width runes as
one column (caret / fill convention used by TUI tools).
