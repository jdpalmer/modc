# Scope-Based Cleanup with defer

Short rule page for agents: `modc doc defer` (canonical text in
[`src/langdoc.c`](../src/langdoc.c)).

`defer` runs cleanup at the end of the enclosing block, not at function return like Go. Deferred statements or blocks run in LIFO (last-in, first-out) order whenever control leaves the scope (via normal fallthrough, `return`, `break`, `continue`, or `goto`).

## Basic usage and syntax

Attach `defer` to a single statement or a compound block:

```c
defer stmt;
defer { /* several statements */ }
```

Placing `defer` right after allocation replaces `goto err` cleanup ladders:

```c
char* p = malloc(500);
defer free(p);
/* … use p … */
/* free runs on every exit path from this block */
```

Deferred statements cannot contain `return`, `break`, `continue`, `goto`,
labels, `[[fallthrough]]`, or another `defer`. Cleanup code may call a function
that performs its own ordinary control flow.

## Evaluation order on return

On `return` (including multi-value returns), the compiler:

1. Evaluates all return expressions into temporary variables.
2. Runs all pending `defer` tasks for exiting blocks in LIFO order.
3. Returns the saved temporary values to the caller.

```c
void write_log(char* path) {
    FILE* f = fopen(path, "w");
    if (f == NULL) {
        return;
    }
    defer fclose(f);
    /* … write … */
    /* f is not returned; fclose runs on every exit */
}
```

Returning a pointer freed by deferred cleanup is unsafe. The compiler catches
some direct cases for annotated locals, but aliases, unannotated handoffs,
pool views, and control flow are not generally checked. A recognized deferred
release discharges a direct owned local; uses before cleanup runs are allowed.
Pool views expire when their pool ends, resets, or is freed. See
[memory.md](memory.md#ownership-attributes) for the contract boundary.

## Patterns and limits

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
