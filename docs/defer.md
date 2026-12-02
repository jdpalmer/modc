# Scope-Based Cleanup with defer

Short rule page for agents: `modc doc defer` (canonical text in
[`src/langdoc.c`](../src/langdoc.c)).

`defer` runs cleanup at the end of the enclosing block, not at function return like Go. Deferred statements or blocks run in Last-In, First-Out (LIFO) order whenever control leaves the scope (via normal fallthrough, `return`, `break`, `continue`, or `goto`).

## Basic Usage and Syntax

Attach `defer` to a single statement or a compound block:

```c
defer stmt;
defer { /* several statements */ }
```

Placing `defer` right after allocation replaces `goto err` cleanup ladders:

```c
char *p = malloc(500);
defer free(p);
/* … use p … */
/* free runs on every exit path from this block */
```

Deferred statements cannot contain `return`, `break`, `continue`, `goto`,
labels, `[[fallthrough]]`, or another `defer`. Cleanup code may call a function
that performs its own ordinary control flow.

## Evaluation Order on return

On `return` (including multi-value returns), the compiler:

1. Evaluates all return expressions into temporary variables.
2. Runs all pending `defer` tasks for exiting blocks in LIFO order.
3. Returns the saved temporary values to the caller.

```c
void write_log(char *path) {
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return;
    }
    defer fclose(f);
    /* … write … */
    /* f is not returned; fclose runs on every exit */
}
```

Returning a pointer freed by a deferred cleanup is a compile-time error when the
cleanup is recognized as consuming: `free` / `fclose`, or a `%C` parameter marked
`[[releases]]` (including method receivers). Pool blocks schedule `p.free()`
like a defer; views minted via pool ops (`p.copy` / `p.append` / `p.cstr`, …) are
tied to that pool and cannot escape past block end / `p.free()` / `p.reset()`.
The `defer` keyword still only schedules cleanup order; `[[releases]]` / `[[region]]`
are what make the lifetime contract checkable. Owned values from `alloc` /
`[[provides]]` are discharged by a deferred release. The same release markers also
reject straight-line use-after-free and double-free of that local after an immediate
`free(p)` / `fclose(f)` / `[[releases]]` call (uses before a deferred cleanup still run
are allowed; the kill is at block exit).

If a `defer` uses an owned pointer as a call argument, the same `defer` must also
release it (`free` / `fclose` / `release` / `[[releases]]`); otherwise the kill
set is missed and a later `return` of that pointer can slip through. Teardown
helpers before the release are allowed (`defer { flush(f); fclose(f); }`). Pure
side-effect defers that do not touch owned values are fine.

## Patterns and Limits

Use `defer` for temporary state changes, lock guards, and scoped pool allocation:

```c
mtx_lock(&m);
defer mtx_unlock(&m);

pool p {
	char[..] s = {0};
	p.copy(&s, "hi");
}
```

By design, `defer` has no generalized effect system, function-level scoping, or ownership type dependencies. Native headers do not parse `defer`; cleanup routines belong in user `.mc` source files.

A `goto` may remain in its current lexical block or jump to an enclosing block.
Jumps into child or sibling blocks are rejected, as are forward jumps that
would bypass a `defer` registration in a scope that remains active.
