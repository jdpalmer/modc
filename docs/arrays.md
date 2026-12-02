# Arrays in %C

%C has three bracket forms for arrays, each with a distinct role at compile time and across C boundaries:

| Array Kind       | Syntax  | Representation & Semantics                                                                           |
| ---------------- | ------- | ---------------------------------------------------------------------------------------------------- |
| **Fixed array**  | `T[N]`  | Fixed compile-time size `N`. Allocates stack storage or establishes an exact-size parameter contract. |
| **Open array**   | `T[]`   | C-compatible parameter syntax. Decays directly to `T *` with no length metadata preserved in the type. |
| **Ranged array** | `T[..]` | Opaque `{ T *ptr; size_t len; size_t cap }` header (interned per element type `T`). Like `T *`: address plus bounds; ownership is convention. |

## Fixed Arrays `T[N]`

Use a fixed array when storage is local and the element count is known at compile time:

```c
int a[4] = {0};
char buf[64] = {0};
```

### `#embed` binary blobs

C23-style `#embed` injects a file’s bytes as a compile-time constant. Paths
resolve like `#include` (`"…"` relative to the including file; `<…>` on the
include path). Optional `limit(N)` truncates to the first N bytes. Empty files
are an error. Soft size cap is 1 MiB (larger assets should stay out of the QBE
`data` path for now).

```c
static char icon[] = {
#embed "assets/icon.bin"
};

static char head[4] = {
#embed "assets/icon.bin" limit(4)
};

/* Brace-less form (same idea as `char s[] = "hi"`): */
static char blob[] =
#embed "assets/payload.bin"
;

/* Or as a ranged view: */
const char[..] view =
#embed "assets/payload.bin"
;
```

Bytes land in the same QBE string/data pool as string literals, so no host
assembler `.incbin` is required for icon-sized blobs.

**Intentionally omitted (C23 `#embed` extras):** `prefix`, `suffix`,
`if_empty`, and `__has_embed`. Those exist for header metaprogramming and
optional-resource probing. %C’s use case is app assets in `.mc`; missing files
are hard errors, and stubs are preferred over growing the preprocessor. Revisit
only if a real stub or dogfood file needs them.

Fixed arrays implicitly convert to `T[..]` where a ranged type is expected. In user translation units, declaring a parameter as `void f(int a[N])` enforces an exact `T[N]` matching requirement at call sites. Within `f`, `len(a)` returns `N`, indexing uses that length (unless `--release`), and `a[lo..hi]` is allowed like a fixed array.

## Open Arrays `T[]`

Open arrays are C-compatible parameters with no size metadata in the type:

```c
void legacy(int a[]);   /* same as int * at the ABI */
```

Reserve open arrays for external C headers and foreign function boundaries where length is not part of the parameter contract. In user source code, evaluating `sizeof` on an open array parameter is a compile-time error because the parameter behaves as a raw pointer, and indexing an open `T[]` parameter is rejected for the same reason; wrap with `ranged(p, n)` or take `T[N]` / `T[..]`.

## Ranged Arrays `T[..]`

A ranged array is an opaque `{ T *ptr; size_t len; size_t cap }` header
(interned per element type). User code does not name those fields; use
`len(s)`, `cap(s)`, `ptr(s)` for the counted base pointer, and `ranged(s, …)`
to rebind length/capacity on the same base. Rebind the header by assignment
(`s = …`); element writes through `s[i]` are fine. The language does not
allocate or `free` through the header, same as `T *`.

**Ownership is convention, like `char *`.** The type is not “view-only” and
not an owning container. A `char[..]` (or `T[..]`) field or local may be:

- the only handle to a `malloc` / `realloc` block (`str_free(&s)` /
  `release(&s)` when done),
- a window into stack storage, a pool region, or a caller buffer,
- a subslice or string literal (must not free).

Returning a stack-backed `T[..]` (for example `return a[i..j]` or
`return ranged(a, n)` when `a` is a local array) is rejected: the view would
dangle when the frame unwinds. The same check follows the view through local
variables. Passing such a view into a callee for the duration of the call is
fine unless that parameter is `[[retains]]` (or inferred) on a `%C`
function.

Do not invent a parallel `{ char *p; size_t len; size_t cap }` struct to “own”
what `char[..]` already is. Prefer storing `char[..]` in structs when you
need length-aware text; keep `char *` for foreign NUL C boundaries, then
convert once with `ranged` / `str_from_cstr`. Heap growth:
`reserve` / `push` / `append` / `release` (or `str_reserve` / `str_append` /
`str_free` in `str`).
Element copy into an existing window: `copy(dst, src)` (requires
`len(src) <= len(dst)`; traps if not unless `--release`).
Region lifetimes: `pool p { … }` (auto-free at block end).

```c
int[..] s = {0};
char[..] line = {0};

void upload(Vertex[..] verts);

struct Token {
	char[..] text;   /* fine: header in a struct; who frees is separate */
};
```

`len(s)` is the initialized window. Indexing (`s[i]`), `len(s)`, and range-for
stop there. `cap(s)` is how many elements are addressable from the base
(`len <= cap`). Spare room is for mutators that grow into the same block; it is
not inherited by a subslice.

### Runtime checks (on by default)

Inventory and limitations: [safety.md](safety.md). By default, `modc build` /
`run` / `test` / `emit` insert traps via the `crash` package (message,
cleanups, abort). Pass `--release` to omit them (production):

- **`a[i]` / `s[i]`:** require `i < N` or `i < len(s)` (`__modc_bounds_fail`;
  when `index == len`, the message notes a likely off-by-one)
- **`void f(int a[N])`:** `a[i]` uses the parameter’s fixed `N`
- **`a[lo..hi]` / `s[lo..hi]`:** require `lo <= hi` and `hi <=` parent length
  (end exclusive; `a[2..]` checks `2 <= len`)
- **method entry:** pointer receiver must be non-null (`__modc_null_fail`)
- **`alloc(T, n)` / `reserve` / `push` / `append` (and pool twins):** trap when
  `count * sizeof(T)` would wrap (`__modc_size_fail`)
- **integer `/` and `%` (and `/=` / `%=`):** trap on a zero divisor or signed
  `MIN / -1` (`__modc_div_fail`); constant cases are a compile-time error.
  Floating-point division is unchecked (IEEE)
- **signed `+` `-` `*` and unary `-` (including `++`/`--` and compound assigns):**
  trap on overflow (`__modc_overflow_fail`); constant overflow is a
  compile-time error. With `--release`, signed overflow wraps (two’s
  complement). Unsigned arithmetic already wraps and is not trapped
- **`copy(dst, src)`:** require `len(src) <= len(dst)` (`__modc_bounds_fail`);
  soft-fails (false, no write) under `--release`
- **signed `<<`:** trap when the left operand is negative or the shifted result
  is not representable (`__modc_shift_fail`); constant cases are compile-time
  errors. Shift counts are still masked to the type width; `--release` omits
  the traps
- **signed `>>` / `>>=`:** **arithmetic** (sign-preserving), not trapped; unsigned
  `>>` is logical. Float→int casts and related gaps: [safety.md](safety.md)

In `.mc` sources, indexing a raw `T*` (or open `T[]`) is a compile-time error;
use `T[N]`, `T[..]`, or `ranged(p, n)` first. Forming `*(p + i)` / `*(i + p)`
on a raw pointer is likewise rejected (`*p` alone remains allowed). Headers
and C still allow unchecked pointer subscripting.

Closed windows (string literals, `T[N]` → `T[..]`, and `s[lo..hi]`) set
`len == cap`. Writable scratch over a block is `ranged(p, 0, n)` (length
zero, capacity `n`). To grow length into spare capacity, assign a new header
(`s = ranged(s, new_len, cap(s))`); do not write fields.

### Constructing Ranged Arrays

```c
int a[4] = {0};
int[..] s = {0};
const char[..] line = {0};

s = a;                  /* implicit at ranged sites; len == cap == 4 */
s = ranged(a, 2);       /* pointer + count; len == cap == 2 */
s = ranged(a, 0, 4);    /* empty scratch over a; len 0, cap 4 */
s = a[1..3];            /* subrange; end exclusive; len == cap */
s = a[2..];             /* open end through len(a) */
line = "James";         /* requires const char[..]; NUL excluded from len and cap */
```

**Literal slices.** At a `T[..]` sink you can pass a fixed-array compound
literal without a named temporary:

```c
int sum(int[..] s);

sum((int[3]){1, 2, 3});   /* C99 compound literal → T[..] */
sum((int[..]){1, 2, 3});  /* same: (T[..]){…} lowers to (T[N]){…} */
```

`(T[..]){ e0, e1, … }` is sugar for a stack temp of type `T[N]` (N from the
brace list) that then converts like any other `T[N]` → `T[..]`. Empty
`(T[..]){ }` is an error. Field designators (`.ptr = …`) are not element
lists; they keep the ranged header type. There is still no heap allocation
and no VLA; the backing storage is the compound-literal temporary.

Assigning a string literal to `const char[..]` sets length and capacity to the byte
length of the text **excluding** the trailing NUL terminator. The
backing read-only memory still keeps the NUL byte for C API compatibility.
This works at file scope as well as in locals
(`const char[..] kws[] = {"one", "two"};`). Mutable `char[..]` cannot bind a
literal without a cast; use `char buf[] = "..."` to copy into a mutable array.
See [const.md](const.md).

### Implicit conversions

Implicit conversions depend on whether the target expects a ranged type or a raw C pointer.

At ranged-typed parameters and assignments:

- `T[N]` → `T[..]`
- `"text"` → `const char[..]` (NUL excluded; needs `const` / `const?` sink)

At pointer-typed parameters and assignments (C boundary):

- **`T[..]` does not decay to `T *` or `void *`:** use `ptr(s)` for a counted base pointer
- **`char[..]` does not decay to `char *`:** use `cstr(s)` / `pool.cstr(s)` for NUL C strings (`cstr` on a dynamic slice heap-allocates and is `[[provides]]`; `free` it; literals / `char[N]` do not allocate; `pool.cstr` is region-minted)
- Explicit `(void*)s` / `(T*)s` still extract `.ptr` (except `char[..]` → `char *`, which stays banned)

There is no implicit conversion from `T *` to `T[..]`. You must supply a length with
`ranged(p, n)`.

### C Interoperability

Hosted string queries are length-aware when given `char[..]`:

```c
#include <string.h>

const char[..] name = "James";
strlen(name);           /* → len(name); O(1), no NUL scan */

const char[..] word = name[0 .. 4];
strlen(word);           /* → 4, not a scan past the slice */
```

`printf("%s", slice)` is rewritten to `%.*s` (see [interop.md](interop.md)).
Foreign sinks that need a real C string take `cstr` / `pool.cstr`:

```c
pool p {
	fopen(p.cstr(path), "r");
}
char* z = cstr(path);   /* heap copy + NUL; caller frees */
```

String literals still bind to `const char *` directly (`fopen("x", "r")`).

### `main(const char[..][..] args)`

Hosted programs may take process arguments as a slice of slices instead of
`int argc, char **argv`:

```c
int main(const char[..][..] args) {
	if (len(args) < 2) {
		return 1;
	}
	/* args[0] is the program name; args[i] views argv (NUL excluded). */
	return len(args[1]) == 0 ? 2 : 0;
}
```

The compiler emits a C `main(int, char **)` shim that builds `args` as views into
`argv` (no string copies). Classic `main()` / `main(int, char **)` remain valid.

## Range-for

Fixed arrays and ranged arrays support ranged iteration without an explicit index. Bind by value with `auto x`, or bind a pointer into the range with `auto *p`:

```c
int a[4] = {1, 2, 3, 4};
int sum = 0;

for (auto x : a) {
    sum = sum + x;
}

for (auto *p : a) {
    *p = *p * 2;
}
```

The same forms work over `T[..]`.

Custom types can participate by providing **both** `overload` hooks.
`range_count` supplies a length (and optionally a base pointer via an
out-parameter). `range_at` supplies per-index element access. A type with
`range_count` but no matching `range_at` is not iterable:

```c
overload size_t range_count(MyBuf b, int** out_ptr) {
    *out_ptr = b.data;
    return (size_t)b.n;
}

overload size_t range_count(Triple t, int** out_ptr) {
    (void)t;
    *out_ptr = 0;
    return 3;
}

overload int range_at(Triple t, size_t i) {
    if (i == 0) {
        return t.a;
    }
    if (i == 1) {
        return t.b;
    }
    return t.c;
}
```

See `test/range_for_test.mc` and `test/range_hooks_test.mc`. Overload rules are in [methods.md](methods.md).

## Const and strings

Prefer `const char[..]` for read-only text (like `const char *`, with length).
Stores through `const` are errors; rebind of the header is allowed. String
literals require a `const` / `const?` sink (or a mutable array copy via
`char buf[] = "..."`):

```c
const char[..] name = "James";
name[0] = 'x';         /* Error: not a modifiable lvalue */

char *p = "James";     /* Error: literal is const */
const char *q = "James";

char buf[8] = {0};
char[..] s = {0};
s = buf;
s[0] = 'x';             /* ok: mutates buf[0] */
```

Passthrough APIs use `const?` so a mutable argument stays mutable at the
result. See [const.md](const.md).

For string literals, prefer `const char[..]` rather than wrapping with `str_from_cstr`. Pass `"..."` where a `const` / `const?` `char[..]` parameter is expected. Use `a.eq("x")` and `s.starts_with("pre")`; reserve `str_from_cstr` / `*_cstr` for foreign NUL-terminated `const char *` values. See [packages.md](packages.md) and `str/mod.mc`.

## Quick Reference

| **Need**                                     | **Use**                                                                                    |
| -------------------------------------------- | ------------------------------------------------------------------------------------------ |
| **Stack Allocation**                         | Fixed array `T[N]`                                                                         |
| **Unbounded C API Boundary**                 | Open array `T[]` or raw pointer `T *`                                                      |
| **Pointer + length (+ cap)**                 | Opaque `T[..]` in locals/structs; `ranged(p, n)`, `ranged(p, len, cap)`, `len()` / `cap()` |
| **C String Integration (`strlen`/`printf`)** | `const char[..]` / `char[..]` (queries intercept; `cstr` / `pool.cstr` at NUL sinks)       |
| **Literal Text Management**                  | `const char[..] = "..."` or `char buf[] = "..."`; `const?` for passthrough                 |
| **Subrange Slicing**                         | Syntax forms `s[lo..hi]`, `s[lo..]`, or `s[..hi]`                                          |
| **Who frees the bytes**                      | Convention (like `char *`): `release` / pool / stack, not the type                         |

## Standard Library Packages

Importing `str` (`import "str";`) attaches **reader methods** on `char[..]`
(`s.eq`, `s.cmp`, `s.starts_with` / `s.ends_with`, `s.find` / `s.rfind` /
`s.ifind` / `s.irfind`, `s.split_once`, `s.trim` / `s.ltrim` / `s.rtrim` /
`s.chomp`, `s.to_long`, `s.is_empty`). Factories and null-tolerant mutators
stay free: `str_dup`, `str_from_cstr`, `str_reserve` / `str_append` /
`str_append_byte` / `str_set` / `str_free`. C-boundary: `cstr_write` /
`cstr_zlen` / `cstr_reset` and `*_cstr` variants for foreign `char *`. Prefer
`"..."`.eq / method calls for literals; use `str_from_cstr` / `*_cstr` only
for NUL-terminated pointers. See `str/mod.mc`.

A `pool p { … }` statement is bump allocation into a region. `p.alloc(T)` and
`p.alloc(T, n)` return a `T*` or `T[..]` minted in the pool; `p.copy`,
`p.join`, `p.replace`, `p.append` / `p.push` rewrite slice headers in place;
`p.cstr(s)` mints a NUL C string in the pool. Views stay valid until block end
/ `p.free()` / `p.reset()`. Heap twins: `alloc(T)` / `alloc(T, n)` and
`cstr(s)`. See `test/pool_pkg_test.mc`.

`path`, `fs`, and `os` sit beside `str`: slash paths, `File` handles, and process helpers, with `(T, bool)` results rather than POSIX or Win32 types. See [os.md](os.md).
