# `modc doc`

`modc doc` prints package API documentation for `%C` sources and short language
topic pages for dialect rules. Ordinary comments immediately above an exported
declaration become the doc string for package APIs. Language topics are baked
into the toolchain for offline use.

There is no `//@` or `///` requirement and no `@param` tag syntax.

## Writing docs

Place `//` or `/* */` comments directly above a non-`static` file-scope
declaration (function, typedef, or package-visible variable). Any blank line or
token between the comment and the declaration drops the attachment.

```c
// add returns the sum of a and b.
int add(int a, int b) {
	return a + b;
}

// not exported: static (package-private) APIs never appear in modc doc
static int hide() {
	return 0;
}
```

Multi-line `//` runs attached by the lexer as one comment block work as
expected. Keep prose brief: describe what the API does and any preconditions.

### What gets exported

Exported means file scope, not `static`, local, or parameter, and not hidden or
dead (the same package-visible surface available through `#include`). `modc doc` lists:

- Functions and methods
- Typedefs
- Package-visible variables
- Complete named `struct`, `union`, and `enum` types **defined in the target package**

A comment above a tag-only definition (`struct T { … };` or `enum E { … };`)
attaches to that tag. A comment above an anonymous `enum { … }` (or
`enum : T { … }`) attaches to each enumerator. Leading `[[attributes]]` do not
steal the doc comment.

Output order is stable: types, then variables, then functions/methods, each group
sorted by name (methods as `Recv.name`). Anonymous enum constants appear as
`enum { Name = N }` or `enum : T { Name = N }` when they use a C23 fixed
underlying type. Header-only symbols, compiler builtins (`__modc_*`),
package-private (`static`) types, and symbols from imports or other packages
are omitted.

## Command

```sh
modc doc [options] [target]
```

### Hub

With no target, `modc doc` prints the documentation hub (start-here commands,
language topic index, stdlib package names, and how to open shipped guides).
`modc doc topics` and `modc doc lang` print the same hub.

```sh
modc doc                 # hub
modc doc topics          # same hub
modc doc lang            # same hub
```

### Language topics

Exact topic names are reserved and take precedence over package resolution:

```sh
modc doc defer           # one topic (rules + short examples)
modc doc const
modc doc escape
```

Topics today: `auto`, `const`, `defer`, `escape`, `goto`, `packages`, `methods`,
`pool`, `provides`, `slice`, `struct`, `switch`. Each page prints a title line,
a `Rules:` list, `OK` / `Not OK` snippets when useful, and `See also`
cross-links.

**Canonical topic text** for `modc doc <topic>` lives in
[`src/langdoc.c`](../src/langdoc.c) (baked into the binary for offline use).

### Guides

Longer narrative guides ship under `$PREFIX/lib/modc/docs/` (the in-tree
`docs/*.md`) and work without the source tree:

```sh
modc doc guide              # list shipped guides
modc doc guide quickstart   # print docs/quickstart.md
modc doc guide memory
modc doc guide defer        # long-form (short rules stay: modc doc defer)
```

`guide`, `guides`, `guide <name>`, and `guide.<name>` are reserved. Guide names
match the markdown basename (`quickstart`, `modc-doc`, `README`, …). The hub and
`modc doc guide` list whatever is installed (no hardcoded subset). Topic pages
end with `Longer: modc doc guide <name>` when a matching guide exists, or a
narrative alias (`pool`/`provides`/`escape` -> `memory`, `slice` -> `arrays`,
`goto` -> `defer`, `switch` -> `dialect`). When stdout
is a TTY, guides are paged with `$PAGER` (defaulting to `less -FRX` on POSIX);
pass `--no-pager` to print directly to stdout. Override the search root with
`MODC_DOCS` if needed. Longer guides may expand the short topic pages; if they
disagree, update `langdoc.c` first.

Dialect diagnostics may append a footnote pointing to the matching topic
(`defer`, `escape`, `provides`, `const`, `pool`, `methods`, …), deduplicated per
compile:

```text
note: modc doc defer
```

### Package API

With a package target, `modc doc` runs a check-only compile of that package
(using the same `-D` / `-I` / `-M` rules as other driver commands) and prints
its exports.

- `modc doc .`: document the current directory. `modc doc` always searches `.`
  for packages (implicit `-M .`), so sibling packages in an app tree resolve
  without an extra flag (`modc doc buffer` from an app tree with sibling packages).
- When `.` (or another directory) has sibling package subdirectories, output
  also lists `Local packages:` and a path-aware hint (`modc doc <pkg>` from
  cwd, or `modc doc -M <dir> <pkg>` for another directory).
- Path or `file.mc`: document that package root or file.
- Bare `pkg`: resolve via cwd / `-M` / `MODC_PATH` / the stdlib root and list
  all exports.
- Bare `Name`: prefers a local symbol in `.`; otherwise treated as a package
  name (unless it is a language topic).
- `pkg.Name`: resolve `pkg` and print only symbol `Name`.

At most one target is allowed. Full package dumps end with
`Language topics: modc doc topics`; single-symbol lookups omit it.

`--check` skips the API dump and warns on each export missing a doc comment
(`file:line:col: warning: undoc'd export 'Name'`). It exits `1` if any are
missing, `0` if all checked exports are documented. With no package target,
`--check` uses `.`; single-symbol targets check only that symbol.

Examples from the test corpus:

```sh
./modc doc -M test docpkg           # package API
./modc doc -M test docpkg.add       # one symbol
./modc doc --check -M test docpkg   # undoc'd export hygiene
(cd test/docapp && ../../modc doc beta)   # sibling imports, no -M
```

Common options: `-D`, `-I`, `-M`, `-F`, `--check`,
`--color auto|always|never`, `--no-system-includes`, `-v`, `-h`.

Color defaults to **auto**: on for a TTY, off when piped or when `NO_COLOR` is
set (`--color=always|never` overrides). Diagnostics bold the location and color
`error`/`warning`/`note` plus the caret. Package dumps color keywords, names,
`const`/`const?`, and `[[attrs]]`; topic pages bold the title and section headers.

## Package API output

Each export prints a signature line followed by its doc text (if any):

```text
add(int a, int b) -> int
add returns the sum of a and b.
```

- Functions: `name(type pname, …) -> ret` (varargs as `...`).
- Methods: `(T* recv).name(…) -> ret`.
- Types and attributes: `const` / `const?`, `[[provides]]`, `[[nodiscard]]`,
  and parameter attributes (`[[releases]]`, `[[retains]]`, `[[region]]`,
  `[[borrows]]`) appear on signatures.
- Multi-return types: `(T0, T1, …)` rather than `__TupleN`.
- Named aggregates: `struct Name { … }` / `union` / `enum` / `enum Name : T`
  with fields or enumerators.
- Typedefs: `typedef T Name` (skipped when they only restate a named tag).
- Other exports: `T name`.

Symbols without a doc comment still print their signature.

## Limitations

`modc doc` does not read or write `.pkg.*` artifacts; package mode always
re-parses and type-checks (cached docs via export data may come later). It emits
plain text on stdout, not HTML or markdown.

## Related

- Packages and package-aware `#include`: [packages.md](packages.md)
- Quickstart (`modc doc` tour): [quickstart.md](quickstart.md)
- Topic source: [`src/langdoc.c`](../src/langdoc.c)
