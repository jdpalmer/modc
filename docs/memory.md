# Memory management in %C

Memory management in %C is built around three **kinds of allocation** (stack,
pool, and heap) plus **compile-time contracts** that check ownership, bounds,
and escapes on top of those. Where C leaves leaks uncaught and treats
use-after-free and dangling stack or pool pointers as undefined behavior, %C’s
contracts reject those mistakes at compile time, without a garbage collector,
hidden runtime, or borrow checker.

## Rules of thumb

The three allocation kinds differ in lifetime and who frees them. Prefer the shortest lifetime that fits:

- **Stack** for local, fixed-size data tied to the current scope.
- **Pool** for short-lived scratch where per-object `free` would cost more than
  it is worth (tight loops, multi-step work).
- **Heap** for data that must outlive the creating scope, or grow dynamically.

## Stack allocations

Stack allocations live in the current call frame. Use them for fixed-size
scalars, arrays, and local aggregates that only need to last until the block
ends. They are cheap, need no explicit free, and are reclaimed automatically
when the frame exits.

```c
void process_buffer() {
	uint8_t buffer[256] = { 0 };
	Point p = { 10, 20 };

	do_work(buffer, sizeof(buffer), &p);
} // buffer and p reclaimed here
```

Frame-rooted addresses and `T[..]` views must not outlive the frame (see [Escapes](#escapes)).

## Pool allocations

Pool allocations live in a lexical bump slab (`pool p { … }`). Use them for
short-lived scratch where many small allocations should die together. They are
cheap, need no per-object free, and are reclaimed when the block ends (or
earlier via `p.reset()` / `p.free()`).

```c
void format_request(const char[..] input) {
	pool p {
		char[..] buf = { 0 };
		p.copy(&buf, "req: ");
		p.append(&buf, input);
		puts(p.cstr(buf)); /* NUL view dies with the pool */
	}
}
```

Inside a `pool p { … }` block you can:

- **`p.alloc(T)`** / **`p.alloc(T, n)`**: allocate a `T*` or `T[..]` in the pool
- **`p.copy` / `p.append` / `p.push`**: grow and fill slice headers in the pool
- **`p.join` / `p.replace`**: build strings in the pool
- **`p.cstr(s)`**: get a NUL-terminated `char*` in the slab (no separate heap alloc)
- **`p.reset()`**: rewind the offset, keep capacity, and invalidate views from
  the pool
- **`p.free()`**: end the pool early (same invalidation as leaving the block)

### Reusing a pool in a loop

When work repeats (for example each frame of a loop), keep one pool and call
`reset` each iteration. That reuses the slab’s capacity instead of nesting a
new pool every time:

```c
void event_loop(int nframes) {
	pool frame_pool {
		for (int i = 0; i < nframes; i++) {
			char[..] msg = { 0 };
			frame_pool.copy(&msg, "frame");
			/* … use msg … */
			frame_pool.reset();
		}
	}
}
```

Views from the pool die with the block (or with `reset` / `p.free()`). See [Escapes](#escapes) for the escape rules and copy-out pattern.

## Heap allocations

Heap allocations live on the global `malloc` heap. Use them for data that must
outlive the creating scope, or that needs to grow. Each owned block must be
freed, retained, or returned; pair allocation with `defer` so every exit path
releases.

- **`alloc(T)`** allocates one object and returns a `T*`
- **`alloc(T, n)`** allocates `n` elements and returns a `T[..]`
- **`cstr(s)`** on a dynamic `char[..]` allocates a heap NUL string marked
  `[[provides]]` (free it with `free` or `defer free`); string literals and
  `char[N]` buffers do not allocate
- **`malloc` / `calloc` / `realloc` / `strdup`** are tracked the same way as
  other owned heap values

```c
Widget* w = alloc(Widget);
uint8_t[..] buffer = alloc(uint8_t, 1024);
defer free(w);
defer release(&buffer);
```

`defer` covers early returns as well as the normal exit:

```c
bool process_file(const char[..] path) {
	uint8_t[..] data = alloc(uint8_t, 4096);
	if (ptr(data) == NULL) {
		return false;
	}
	defer release(&data);

	if (!read_bytes(path, data)) {
		return false;
	}
	return parse_contents(data);
}
```

### Growing a heap slice

Once you have a heap `T[..]`, grow it with `reserve`, `push`, and `append`.
Those resize the existing header in place. Free the slice with `release(&s)`.
Do not call `free` on the header itself:

```c
void build_dataset() {
	int[..] numbers = alloc(int, 0);
	defer release(&numbers);

	for (int i = 0; i < 10; i++) {
		push(&numbers, i * 10);
	}
	print_stats(numbers);
}
```

`push` into a pointer slice (`T*[..]`) **retains** an owned / `[[provides]]`
element on success (`push(&items, alloc(T))`, or `if (!push(&items, p)) …`).
A failed `push` leaves ownership with the caller. Scalar element pushes are
unchanged (bitwise copy only).

See [Ownership attributes](#ownership-attributes-provides--releases--retains--borrows--region) for how ownership moves across calls.

## Compile-time contracts

Stack, pool, and heap choose **where** a value lives. On top of that, the
checker tracks ownership across calls, rejects escapes of short-lived storage,
and keeps `T[..]` lengths intact until you take a raw pointer.

### Ownership attributes (`[[provides]]` / `[[releases]]` / `[[retains]]` / `[[borrows]]` / `[[region]]`)

Five attributes say how a value’s obligation or lifetime moves at a call. The
set is closed; see [stability.md](stability.md).

| Attribute | Marks | Means |
| :--- | :--- | :--- |
| **`[[provides]]`** | Function result | Caller receives ownership and must release or hand it off |
| **`[[releases]]`** | Parameter or method receiver | Callee takes ownership and ends the value’s lifetime |
| **`[[retains]]`** | Parameter | Callee keeps the value past the call; the caller’s obligation ends without freeing at that call |
| **`[[borrows]]`** | Parameter or method receiver | Result may be a view of / derived from this argument (must not outlive it) |
| **`[[region]]`** | Parameter | Pointer / view results are allocated from this region (typically a `Pool*`) |

Ordinary parameters (no attribute) only **borrow** for the duration of the
call. That is enough for `fopen`, `strlen`, and most C APIs. Use
`[[retains]]` only when the callee stores the pointer or slice somewhere that
outlives the call (a field, global, registry, or similar). Use `[[borrows]]`
when the *result* is a subslice or derived view of an argument. Use
`[[region]]` when the callee mints storage into a caller-supplied pool.

**`[[provides]]`** belongs on factories (`file_open`, `str_dup`, and similar).
Hermetic libc prototypes carry the same attribute (and `[[nodiscard]]`) for
`malloc` / `calloc` / `realloc` / `aligned_alloc` / `strdup` / `strndup`,
`fopen` / `fdopen` / `popen` / `tmpfile` / `freopen`, and `opendir`. Built-ins
such as `alloc` and heap `cstr(s)` provide ownership even without a header
symbol.

**`[[releases]]`** belongs on cleanups (`str_free`, `f.close()`, and similar).
Hermetic prototypes mark `free`, `fclose` / `pclose`, and `closedir`; the
`release` builtin consumes ownership the same way.

On every path, an owned local must do one of these:

1. Pass it to a `[[releases]]` cleanup (or `free` / `release` / `fclose`),
   directly or via `defer`
2. Pass it to a `[[retains]]` parameter
3. Return it from a `[[provides]]` function

`[[provides]]` results may be null (as with `malloc`). A null value has no
release obligation. The checker drops the obligation on the null path of
`if (!p)`, `if (p == NULL)`, `if (ptr(s) == NULL)`, and the duals
`if (p != NULL)` / `if (ptr(s) != NULL)` (null is the else / implicit-else arm).

```c
struct Widget {
	int id;
};

struct Registry {
	Widget* w;
};

[[provides]] Widget* create_widget(int id) {
	Widget* w = alloc(Widget);
	w.id = id;
	return w;
}

void register_widget(Registry* r, [[retains]] Widget* w) {
	r.w = w;
}

void ([[releases]] Widget* w).destroy() {
	free(w);
}

void pipeline(Registry* r) {
	Widget* w = create_widget(101); /* provides: caller owns */
	register_widget(r, w);          /* retains: registry owns */
	r.w.destroy();                  /* releases: lifetime ends */
}
```

#### `[[borrows]]` (result views an argument)

`[[borrows]]` marks a parameter (or method receiver) that the **result** may
alias. The returned pointer or `T[..]` view must not outlive that argument.
Escape checking treats a `[[borrows]]` result like a view of the borrowed
input: do not return it past the input’s lifetime, and do not stash it in a
longer-lived location.

Typical uses: directory iterators (`Dir.next` returns a name view into the
`Dir`), and string helpers that return a subslice of the receiver (`trim`,
`find`, `split_once`). On `%C` package functions, the compiler can **infer**
`[[borrows]]` when a result is clearly a view of a parameter (for example
returning a receiver subslice) and export it on the package iface.

```c
/* Result is a view into d; valid until the next next() or close(). */
(char[..], bool) ([[borrows]] Dir* d).next();

void print_entries(Dir* d) {
	for (;;) {
		auto (name, ok) = d.next();
		if (!ok || len(name) == 0) {
			break;
		}
		/* use name here; do not stash it past the next next()/close() */
	}
}
```

Ordinary (unmarked) parameters are still call-duration borrows only: the
callee may read them during the call, but must not return a view of them
unless the parameter is `[[borrows]]` (or the result is a fresh
`[[provides]]` / `[[region]]` allocation).

#### `[[region]]` (results minted from a pool)

`[[region]]` marks a parameter that supplies the **allocation region** for
pointer or `T[..]` results—almost always a `Pool*`. Those results are tied to
the pool: they die at block end, `p.reset()`, or `p.free()`, the same as
views from `p.copy` / `p.append` / `p.alloc`. Escaping a `[[region]]` result
past the pool is a compile-time error; copy out to the heap (`str_dup`,
`alloc`, …) when the value must survive.

Stdlib path and process helpers take an explicit pool this way (`path_join`,
`os_cwd`, `fs_realpath`, `ln.addr`, …):

```c
pool p {
	auto (cwd, ok) = os_cwd(&p);
	if (!ok) {
		return;
	}
	auto (joined, jok) = path_join(&p, cwd, "out");
	/* cwd and joined die with p; str_dup if they must escape */
	(void)joined;
	(void)jok;
}
```

Inside `pool p { … }`, builtin pool ops already mint into `p` without an
extra attribute on every call. Mark `[[region]]` on your own APIs when a
callee allocates into a caller-owned `Pool*` (or similar region object).

#### Parented factories and embed upcast

UI-style APIs often take a base pointer (`Widget*`) while factories mint a
subtype that **anonymously embeds** that base (see [struct.md](struct.md)).
Pass the subtype pointer **without a cast**: the compiler inserts the embed
upcast, and `[[retains]]` still clears ownership of the outer local.

```c
struct Widget {
	int kind;
};

struct Label {
	Widget; /* anonymous embed; Label* converts to Widget* */
	char[..] text;
};

void group_add(Group* g, [[retains]] Widget* child) {
	/* parent stores child; caller’s obligation ends */
	(void)g;
	(void)child;
}

/* Parent retains; return is a borrow (no [[provides]]). */
Label* label_new(Group* parent, const char[..] text) {
	Label* l = alloc(Label);

	l.kind = 1;
	l.text = text;
	group_add(parent, l); /* OK: embed upcast; retains consumes l */
	return l;             /* borrow; do not free; parent owns */
}
```

Prefer that form. An explicit `(Widget*)l` also clears ownership when it is
only a cast (including when the embed sits at offset zero). Avoid inventing
casts “to please the checker”: if the types are related by embed, the implicit
upcast is enough. Unrelated pointer casts remain a separate dialect rule and
do not establish a subtype relationship.

When the factory should hand ownership to the* caller* instead of a parent,
mark it `[[provides]]` and do **not** pass the value to a `[[retains]]`
parameter before returning (or re-provide after a retain only if that matches
the real lifetime).

C bodies are not analyzed. Annotate hermetic (or project) prototypes with
`[[retains]]` when a foreign API keeps a pointer (`putenv`, registration
callbacks). A `%C` wrapper with `[[retains]]` works the same way when the
header is unannotated. See [The foreign C boundary](#the-foreign-c-boundary).

#### Leak, overwrite, and use-after-free

The checker rejects common ownership mistakes. Leaving an owned local without
releasing or handing it off is a leak. Overwriting an owned name without
releasing the old value first loses that block. Using or freeing a value after
it has already been released is a use-after-free or double-free:

```c
void leak_example() {
	int* z = alloc(int);
	/* Error: owned value 'z' never released or retained */
}

void overwrite_example() {
	int* z = alloc(int);
	z = alloc(int); /* Error: owned value 'z' overwritten without release */
	free(z);
}

void uaf_example() {
	char[..] s = alloc(char, 16); /* alloc(T, n) → T[..]; alloc(T) → T* */
	release(&s);
	s[0] = 'x';  /* Error: use of released value 's' */
	release(&s); /* Error: double-free */
}
```

#### Aliases

Copying a name (`q = p`), storing into a top-level field (`b.p = z`), or
assigning through a ternary (`q = c ? a : b`) joins those names into an alias
group. Releasing one name makes the others unusable as well. For a ternary,
both arms join the group, so releasing either arm (or `q`) poisons all of them:

```c
void alias_example() {
	int* p = alloc(int);
	int* q = p;
	free(p);
	*q = 10; /* Error: 'q' aliased to released 'p' */
}

typedef struct {
	char* p;
} Box;

void field_alias_example() {
	Box b = { 0 };
	char* z = malloc(16);
	b.p = z;
	free(z);
	*b.p = 'x'; /* Error: field aliased to released 'z' */
}
```

### Escapes

Values whose storage will die must not outlive that storage: no returning
them, no storing them in globals or statics, and no writing them through
other pointers that outlive the block.

**Stack.** Returning a frame-rooted address or `T[..]` view is rejected:

```c
int* bad_get_count() {
	int count = 42;
	return &count; // Error: address of local 'count' escapes this function
}

int[..] bad_get_slice() {
	int arr[4] = { 1, 2, 3, 4 };
	return arr[0..4]; // Error: view of local array 'arr' escapes this function
}
```

Passing `&local` to an ordinary (borrow) parameter is fine. Passing it to a
`[[retains]]` parameter is not, because that callee may keep the pointer past
the call:

```c
struct PointRegistry {
	Point* p;
};

void register_point(PointRegistry* r, [[retains]] Point* p) {
	r.p = p;
}

void bad_register(PointRegistry* r) {
	Point pt = { 0 };
	register_point(r, &pt); /* Error: stack address to [[retains]] parameter */
}
```

**Pool.** Views allocated from a pool must not leave the block. Copy out to
the heap when the result must survive:

```c
#include <str>

[[provides]] (char[..], bool) process_name(const char[..] raw_input) {
	pool work_pool {
		char[..] temp = { 0 };
		work_pool.copy(&temp, raw_input);

		/* return (temp, true);  // Error: pool view escapes */
		return str_dup(temp); /* heap copy; caller releases with str_free */
	}
}
```

After `p.reset()` or `p.free()`, using a view that came from that pool is also
an error.

**Defer.** A `defer free(p)`, `defer release(&s)`, or deferred `[[releases]]`
call marks the value and its aliases dead at block exit:

```c
char* bad_defer() {
	char* p = alloc(char);
	defer free(p);
	return p; /* Error: invalidated by defer */
}
```

If a defer body uses an owned value as a call argument, that same defer must
also release it (`free` / `fclose` / `release` / `[[releases]]` / pool end).
Helpers before the release are fine (`defer { flush(f); fclose(f); }`). A defer
that only calls an unmarked cleanup (`defer my_free(p);`) is an error. Side-effect
defers that do not touch owned values remain fine.

When a `%C` package function stores a parameter somewhere that outlives the
call, the compiler infers `[[retains]]` on that parameter and exports it.
In-place write-back through the same borrow (`c.p = c.p + 1`, `a[i] = a[j]`)
does not count as retaining. How `[[retains]]` fits the ownership model is
under
[Ownership attributes](#ownership-attributes-provides--releases--retains--borrows--region).

See [defer.md](defer.md).

### Slices and the C edge (`T[..]`, `ptr()`, `cstr()`)

A `T[..]` is a pointer plus a length. Indexing and slicing use that length.
When you need a bare C pointer, ask for one explicitly with `ptr` or `cstr`.

```c
int[..] s = alloc(int, 10);
defer release(&s);
```

- **Raw pointers:** Bare `p[i]` and `*(p + i)` are errors in `.mc` files.
  Attach a length with `ranged(p, n)` (see [arrays.md](arrays.md)), or keep
  the data in a `T[N]` or `T[..]`.
- **Calling C:** Use `ptr(s)` when the API wants a pointer and a separate
  length. Use `cstr(s)` or `p.cstr(s)` when it wants a NUL-terminated string.
- **`p.cstr(s)`** returns a `char*` in the pool slab; it dies with the pool.
- **`cstr(s)`** on a dynamic `char[..]` allocates a heap NUL string marked
  `[[provides]]`. Free it with `free`. String literals and `char[N]` buffers
  do not allocate; they are assumed to already be NUL-terminated.

```c
write(fd, ptr(s), len(s));
copy(dst, src); /* requires len(src) <= len(dst); traps if not (omit --release) */

void open_file(const char[..] path) {
	/* fopen(path, "r");      // Error: char[..] is not const char* */
	/* fopen(ptr(path), "r"); // Wrong tool: fopen wants NUL, not pointer+length */

	pool p {
		FILE* f = fopen(p.cstr(path), "r");
		if (f != NULL) {
			defer fclose(f);
		}
	}
}
```

Prefer `copy(dst, src)` over `memcpy(ptr(dst), ptr(src), …)` when both sides are
`T[..]`: same element type, bounds-checked, overlap-safe (`memmove`). Use
`ptr` + libc only at a true C boundary.

You still write ordinary calls such as `strlen(s)` or `printf("%s", slice)`;
the compiler rewrites them to use the length: `strlen` becomes an O(1) `len`
call, `strcmp` compares by length, and `printf("%s", slice)` becomes `%.*s`
with `(int)len(slice)` and `ptr(slice)`.

See [arrays.md](arrays.md) and [interop.md](interop.md).

### Runtime checks (bounds, null receivers, size, division, signed overflow)

Inventory and limitations: [safety.md](safety.md). Compile-time contracts catch
ownership and escape mistakes. Runtime traps catch indexing, method-call,
allocation-size, integer-division, and signed overflow bugs unless you pass
`--release`:

- **Bounds:** `s[i]` and `s[lo..hi]` on `T[..]` / `T[N]` check against the
  length and trap on overflow (`__modc_bounds_fail`).
- **Null receivers:** A method call on `(T* r)` traps if `r` is null at entry
  (`__modc_null_fail`). Callers must pass a live receiver. Methods must not
  null-check `r` at the start of the body; express “already closed” with an
  object field instead.
- **Size overflow:** `alloc(T, n)`, `reserve`, `push` / `append`, and the
  matching pool ops trap when `count * sizeof(T)` would wrap
  (`__modc_size_fail`). Constant overflowing counts are a compile-time error.
  With `--release`, the runtime soft-fails (NULL / false) instead of trapping.
- **Integer division:** `/`, `%`, `/=`, and `%=` trap on a zero divisor or
  signed `MIN / -1` (`__modc_div_fail`). Constant `/0`, `%0`, and `MIN/-1` are
  compile-time errors. Floating-point `/` follows IEEE and is not trapped.
- **Signed overflow:** `+`, `-`, `*`, unary `-`, `++`/`--`, and matching
  compound assigns trap on overflow (`__modc_overflow_fail`). Constant
  overflow is a compile-time error. With `--release`, signed overflow wraps
  (two’s complement). Unsigned wrap is defined and unchecked.
- **`copy(dst, src)`:** requires `len(src) <= len(dst)` (`__modc_bounds_fail`).
  With `--release`, returns false and does not write.
- **Signed `<<`:** negative left operand or unrepresentable result traps
  (`__modc_shift_fail`); constant cases are compile-time errors.

```c
void (File* f).close() {
	/* if (f == NULL) return;  // Error: null test on method receiver */
	if (f.native == NULL) {
		return; /* already closed / never opened */
	}
	/* … */
}
```

See [arrays.md](arrays.md) and [methods.md](methods.md).

## The foreign C boundary

Compile-time contracts apply to `.mc` code. Once a call crosses into foreign C,
the checker trusts the declarations and does not look inside the callee:

- **`.mc` code** is checked for escapes and ownership.
- **Host C / libc** bodies are not analyzed; hermetic prototypes carry
  `[[provides]]` / `[[releases]]` / `[[retains]]` (and `[[deprecated]]` for
  classic unbounded sinks). Unbound builtins (`alloc`, `release`, …) keep
  name-based fallbacks.
- **`putenv` / `_putenv`** are `[[retains]]` in the hermetic headers; an owned
  argument is discharged at the call (stack addresses are still rejected).
- **Raw `T*`** after `ptr()` or casts leaves the checked world (`p[i]` /
  `*(p + i)` banned in `.mc`; `p - q` / `p < q` and one-past-end arithmetic
  stay C UB; see [safety.md](safety.md)).
- **Ownership tracking is local**, not a full heap alias analyzer; see
  [safety.md](safety.md).
- **Calls through function pointers** do not track retain, release, or
  escapes. Ownership attributes on a function-pointer type are not applied at
  an indirect call; use a direct call when the checker must enforce the
  contract (see [safety.md](safety.md)).

Most C APIs only borrow their arguments for the duration of the call
(`strlen`, the path argument to `fopen`). For those, pass a short-lived C
string from a pool (`p.cstr(s)`), or allocate a heap `cstr` and `free` it
after the call returns.

APIs that keep the pointer should declare `[[retains]]` on the prototype (see
[Ownership attributes](#ownership-attributes-provides--releases--retains--borrows--region)):

```c
void install_env(const char[..] env_str) {
	char* z = cstr(env_str);
	putenv(z); /* hermetic [[retains]]; do not free while still in the environment */
}
```
