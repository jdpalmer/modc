# Memory management in %C

%C uses stack, pool, and heap allocation. Ownership annotations provide
**explicit lifetime and ownership documentation backed by limited contract
checks**, not memory safety. A successful build does not prove the absence of
leaks, dangling pointers, or double frees. There is no garbage collector or
borrow checker.

## Rules of thumb

Choose the shortest lifetime that fits:

- **Stack:** fixed-size data local to the current scope.
- **Pool:** short-lived scratch allocations freed together.
- **Heap:** data that must outlive the creating scope or grow dynamically.

## Stack allocations

Local scalars, arrays, and aggregates need no explicit free. Their addresses
and views must not outlive their storage. The compiler does not generally
check stack escapes.

```c
void process_buffer() {
	uint8_t buffer[256] = { 0 };
	do_work(buffer, sizeof(buffer));
}
```

## Pool allocations

A `pool p { ... }` block owns a bump slab, automatically freed at block exit.
Pool allocations and views expire at block exit or on `p.reset()` / `p.free()`.
Do not return or retain them past that point; the compiler does not generally
check their lifetimes.

```c
void format_request(const char[..] input) {
	pool p {
		char[..] buf = { 0 };
		p.copy(&buf, "req: ");
		p.append(&buf, input);
		puts(p.cstr(buf));
	}
}
```

`p.alloc(T)` / `p.alloc(T, n)` allocate objects or slices; `p.copy`,
`p.append`, `p.push`, `p.join`, and `p.replace` construct pool-backed slices.
`p.cstr(s)` gives a NUL-terminated pointer in the pool. Reuse a pool across
iterations with `p.reset()`, remembering that reset invalidates its views.
Copy to heap storage if a result must outlive the pool.

## Heap allocations

Heap allocations last until explicitly released or handed off. `alloc(T)`
returns a `T*`; `alloc(T, n)` returns a `T[..]`. Pair allocations with cleanup,
often using `defer`:

```c
Widget* w = alloc(Widget);
uint8_t[..] buffer = alloc(uint8_t, 1024);
defer free(w);
defer release(&buffer);
```

Grow a heap slice using `reserve`, `push`, and `append`, then release it with
`release(&slice)`. A pointer element successfully inserted with `push` is
retained; on failure ownership remains with the caller. This is a runtime
contract, not a proof by the compiler.

`malloc`, `calloc`, `realloc`, and `strdup` have `[[provides]]` declarations
in the hermetic headers. `realloc`'s input is unannotated: on failure the
original allocation may still need freeing, and this conditional ownership
cannot be expressed by the attributes. Dynamic `cstr(s)` also allocates a heap string that
must be freed. A string literal or `char[N]` passed to `cstr` does not allocate.

## Compile-time contracts

### Ownership attributes

| Attribute | Marks | Meaning |
| :--- | :--- | :--- |
| **`[[provides]]`** | Function result | The caller receives ownership and must release it or hand it off. |
| **`[[releases]]`** | Parameter or receiver | The callee takes responsibility and releases the value. |
| **`[[releases?]]`** | Parameter or receiver | The callee may release the value; the caller must assume it may be invalid afterward. |
| **`[[retains]]`** | Parameter or receiver | The callee keeps the value; ownership transfers if the caller owns it. |

A local initialized directly from a single pointer or slice result of a
`[[provides]]` function receives an owned contract. `alloc` and heap `cstr`
are treated similarly. A multi-result or aggregate `[[provides]]` declaration
documents the API but does not automatically make each unpacked result owned.
Follow the API's documentation. These attributes are part of function types and
package interfaces, including on function pointers when the call's type
carries them. Hermetic libc declarations annotate APIs such as `malloc`,
`free`, `fclose`, and `putenv`.

The compiler catches some direct conflicts: an owned value passed to
`[[releases?]]`, a direct stack address passed to `[[retains]]` or
`[[releases?]]`, use of an annotated value after an annotated release, and
some straight-line leaks. A deferred release discharges a direct owned local;
using it before the defer runs is allowed. Checks do not prove that a callee
actually fulfills its contract.

**The boundary is explicit.** Passing or copying an annotated value to an
unannotated parameter, variable, field, or other storage is permitted, without
warnings or casts. The destination does not acquire an annotation and the
compiler stops applying that local contract; the programmer is responsible for
both names and their lifetimes. Ordinary parameters have no inferred ownership
contract. Returning to an unannotated result is likewise a handoff. No
ownership is inferred through aliases, fields, ordinary calls, or arbitrary
control flow. Branches and loops can end local checking, so not every leak or
use after release is diagnosed. An assignment does not infer a new ownership
contract from its right-hand side; only direct initialization does.

```c
[[provides]] Widget* create();
void destroy([[releases]] Widget* p);
void use(Widget* p); /* no ownership annotation */

void example() {
	Widget* w = create(); /* direct initialization: owned contract */
	destroy(w);           /* releases w */
	/* w is invalid here; a direct use is diagnosed */
}

void boundary() {
	Widget* w = create();
	Widget* alias = w; /* unannotated handoff: programmer handles both names */
	use(alias);
	destroy(alias);
}
```

`[[releases?]]` cannot be combined with `[[releases]]` or `[[retains]]` on
the same parameter. It does not guarantee disposal, so a directly owned value
cannot be passed to it. `[[borrows]]` and `[[region]]` are not contracts;
in `.mc` they are unknown attributes and rejected. Document view lifetimes
in API comments instead.

### Escapes and lifetimes

Results that view an input, such as `Dir.next` or string slices, must not
outlive their documented source. A return value is evaluated before deferred
cleanup runs, so returning a value freed by that cleanup produces a dangling
pointer. These are programmer responsibilities: the compiler does not generally
check stack, pool, field, or alias escapes.

Passing `&local` directly to a `[[retains]]` parameter is diagnosed, but
stashing it in an unannotated variable first crosses the boundary and is not
generally diagnosed. Similarly, returning a direct annotated local scheduled
for release by `defer` is diagnosed, but an alias or unannotated handoff may
not be. See [defer.md](defer.md).

### Slices and the C edge

A `T[..]` is a pointer plus a length and capacity. Indexing and slicing use
the length; bare `p[i]` and `*(p + i)` are rejected in `.mc` files. Attach a
length with `ranged(p, n)` or use an array or slice. At a C boundary, use
`ptr(s)` for a pointer plus length, `cstr(s)` for a heap NUL-terminated
string, or `p.cstr(s)` for a pool string.

```c
int[..] s = alloc(int, 10);
defer release(&s);
write(fd, ptr(s), len(s));
```

Prefer `copy(dst, src)` to `memcpy` when both sides are slices: it checks
lengths and handles overlap. The compiler rewrites calls such as `strlen(s)`
and `printf("%s", s)` to use the slice length. See [arrays.md](arrays.md)
and [interop.md](interop.md).

### Runtime checks

Default builds trap on slice bounds, null method receivers, allocation size
overflow, integer division faults, signed overflow, and invalid signed left
shifts. `--release` omits some traps and changes some operations to soft
failure or wrapping. See the full inventory in [safety.md](safety.md).

## The foreign C boundary

The compiler checks `.mc` call sites against available annotations, but does
not analyze foreign C bodies. It trusts annotated prototypes; unannotated C
parameters are handoffs across the same unchecked boundary as unannotated
%C parameters. Function-pointer calls use the contract present in their type;
annotations absent from the type are not inferred from the target.
Raw pointers, casts, foreign code, and aliases remain the programmer's
responsibility. See [safety.md](safety.md).

For example, `putenv` is `[[retains]]` in the hermetic headers:

```c
void install_env(const char[..] env_str) {
	char* z = cstr(env_str);
	putenv(z); /* do not free while still in the environment */
}
```
