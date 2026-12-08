# `str` package

`#include <str>` provides length-aware `char[..]` string helpers and `cstr_*` utilities for NUL-terminated C boundaries. For the full list of generated signatures, run `modc doc str`.

## Example

```c
#include <str>
#include <stdio.h>

int main() {
    auto s = "  hello, world\n".trim();
    auto (head, tail) = s.split_once(",");
    if (head.eq("hello")) {
        printf("tail: %.*s\n", (int)len(tail), ptr(tail));
    }
    return 0;
}
```

## Views vs. owned strings

A `char[..]` is a `{ char* ptr; size_t len; size_t cap }` view. Ownership is by convention:

- **Views (do not free):** string literals, stack slices, pool allocations, `str_empty()`, `str_from_bytes(p, n)`, and `str_from_cstr(p)` (`NULL` yields an empty view).
- **Heap-owned:** `str_dup(src)` returns `(char[..], bool)` and allocates with `malloc`; release it with `str_free(&s)`. Mutators `str_reserve`, `str_append`, `str_append_byte`, and `str_set` grow or replace heap-owned buffers. Never call `str_free` on a literal, subslice, or pool view.
- **Region-owned:** inside `pool p { ... }`, pool allocations are freed automatically at block exit.

## Common operations

- **Comparison and predicates:** `s.is_empty()`, `a.eq(b)`, `str_eq_cstr(a, z)`, `a.cmp(b)`, `a.icmp(b)`, `s.starts_with(prefix)`, `str_starts_with_cstr(s, prefix)`, `s.ends_with(suffix)`.
- **Searching and splitting:** `hay.find(needle)`, `rfind`, `ifind`, `irfind` return `(bool, char[..])`. `s.split_once(delims)` returns `(token, rest)` (if no delimiter matches, `rest` is empty). Note that `icmp`, `ifind`, and `irfind` do ASCII case folding only, not full Unicode.
- **Trimming and parsing:** `s.trim()`, `ltrim()`, `rtrim()`, `trim_set(chars)`, `chomp()` (strips trailing `\r`/`\n`), and `s.to_long(base)` returning `(bool, int64_t)`.

## C boundary (`cstr_*`)

When passing strings to C APIs that require a NUL-terminated buffer (`char[N]` or `char[]` + capacity):

- `cstr_write(buf, s)` copies `s` into `buf` and NUL-terminates it (or `cstr_write(dst, s, cap)` for open arrays; `cap == 0` or `dst == NULL` returns the required length without writing).
- `cstr_zlen(buf)` returns the NUL-terminated length, and `cstr_reset(buf)` writes `'\0'` at index `0`.

See [arrays.md](arrays.md) for `cstr()` and `ptr()`, and [memory.md](memory.md) for ownership rules.
