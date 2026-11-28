# `modc doc`

`modc doc` prints package documentation for %C sources, and short language
topic pages for dialect rules. Ordinary comments immediately above an exported
declaration become the doc string for package APIs. Language topics are baked
into the toolchain for offline use by people and agents.

There is no `//@` or `///` requirement and no `@param` tag language.

## Writing docs

Place `//` or `/* */` comments directly above a non-`static` file-scope
declaration (function, typedef, or package-visible variable). Blank lines or
other tokens between the comment and the declaration drop the attachment.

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

Multi-line `//` runs that the lexer attaches as one pending doc block are fine.
Prefer short prose that describes what the API does and any preconditions (see
[quickstart.md](quickstart.md)).

Exported means file scope, not `static` / local / param, and not hidden or
dead. That is the same surface importers see via `import`. Functions,
typedefs, package-visible variables, and complete named `struct` / `union` /
`enum` types **defined in the target package** are listed. A comment above a
tag-only definition (`struct T { … };` / `enum E { … };`) attaches to that
tag. A comment above an anonymous `enum { … }` (or `enum : T { … }`) attaches
to each enumerator. Leading `[[attributes]]` do not steal the doc comment.
Output order is stable: types, then variables, then functions/methods; each
group sorted by name (methods as `Recv.name`). Anonymous enum constants appear
as `enum { Name = N }` or `enum : T { Name = N }` when they use a C23 fixed
underlying type. Header-only symbols, compiler builtins (`__modc_*`),
package-private (`static`) types, and symbols from imports / other packages
are omitted.

## Command

```sh
modc doc [options] [target]
```

### Hub

With no target, `modc doc` prints the documentation hub: how to reach language
topics, shipped guides, package APIs, and stdlib packages. `modc doc topics`
and `modc doc lang` print the same hub.

```sh
modc doc                 # hub
modc doc topics          # same hub
modc doc lang            # same hub
```

### Language topics

Exact topic names are reserved and win over package resolution:

```sh
modc doc defer           # one topic (rules + short examples)
modc doc const
modc doc escape
```

Topics today: `auto`, `const`, `defer`, `escape`, `goto`, `import`, `methods`,
`pool`, `provides`, `slice`. Each page lists hard rules, OK / not-OK snippets
when useful, and `See also` cross-links.

**Canonical topic text** for `modc doc <topic>` lives in
[`src/langdoc.c`](../src/langdoc.c) (baked into the binary for offline agents).

### Guides

Longer narrative guides ship with the distribution under
`$PREFIX/lib/modc/docs/` (the in-tree `docs/*.md`). They are available without
the source tree:

```sh
modc doc guide              # list shipped guides
modc doc guide.quickstart   # print docs/quickstart.md
modc doc guide.memory
modc doc guide.defer        # long-form (short rules stay: modc doc defer)
```

`guide` / `guides` / `guide.<name>` are reserved. Guide names match the markdown
basename (`quickstart`, `modc-doc`, `README`, …). The hub and `modc doc guide`
list whatever is installed (no hardcoded subset). Topic pages end with
`Longer: modc doc guide.<name>` when a matching guide exists, otherwise a
narrative alias (`pool`/`provides`/`escape` → `memory`, `slice` → `arrays`,
`import` → `packages`, `goto` → `defer`). Override the search root with
`MODC_DOCS` if needed. Longer guides may expand the short topic pages; if they
disagree, update `langdoc.c` first.

Dialect diagnostics may append a footnote:

```text
note: modc doc defer
```

That points at the matching topic (`defer`, `escape`, `provides`, `const`,
`pool`, `methods`, …). Footnotes are deduplicated per compile.

### Package API

With a package target, the command runs a check-only compile of the chosen
package (same `-D` / `-I` / `-M` rules as other driver commands), then prints
matching exports from that package only. Use `modc doc .` for the current
directory. `modc doc` always searches the current directory for packages
(implicit `-M .`), so sibling packages in an app tree resolve without an
extra flag (`modc doc buffer` from a jem-style root). When `.` (or another
directory) has sibling package subdirectories, output also lists
`Local packages:` and a path-aware hint (`modc doc <pkg>` from cwd, or
`modc doc -M <dir> <pkg>` when documenting another directory). A path or
`file.mc` documents that package root or file. A bare name `pkg` resolves the
package via cwd / `-M` / `MODC_PATH` / the stdlib root and lists all exports.
A bare `Name` prefers a local symbol in `.`, otherwise it is treated as a
package name (unless it is a language topic). `pkg.Name` resolves `pkg` and
prints only symbol `Name`. At most one target is allowed. Full package dumps
end with `Language topics: modc doc topics`; single-symbol lookups omit it.

`--check` skips the API dump and warns on each export that has no attached
doc comment (`file:line:col: warning: undoc'd export 'Name'`). Exit status is
`1` if any are missing, `0` if the (possibly filtered) export set is fully
documented. With no package target, `--check` uses `.`. Useful for stdlib /
package hygiene; single-symbol targets check only that symbol.

Examples from the test corpus:

```sh
./modc doc -M test docpkg           # package API
./modc doc -M test docpkg.add       # one symbol
./modc doc --check -M test docpkg   # undoc'd export hygiene
(cd test/docapp && ../../modc doc beta)   # sibling imports, no -M
```

Common options: `-D`, `-I`, `-M`, `-F`, `--check`,
`--color auto|always|never`, `--no-system-includes`, `-v`, `-h`.

Color (diagnostics and `modc doc` accents) defaults to **auto**: on for a TTY,
off when piped, and off when `NO_COLOR` is set. `--color=always|never`
overrides. Diagnostics bold the location and color `error`/`warning`/`note`
plus the caret. Package dumps color keywords, names, `const`/`const?`, and
`[[attrs]]`; topic pages bold the title and section headers.

## Output

### Hub

Plain text sections: start-here commands, language topic index, stdlib package
names, and how to open shipped guides (`modc doc guide`).

### Language topics

Plain text: a title line, a `Rules:` list, optional OK / Not OK snippets, and
`See also`.

### Package API

Each export is a signature line, then its doc text (if any):

```text
add(int a, int b) -> int
add returns the sum of a and b.
```

Functions print as `name(type pname, …) -> ret` (varargs as `...`). Methods
print as `(T *recv).name(…) -> ret` so receiver dispatch is obvious.
`const` / `const?` appear on types; `[[provides]]`, `[[nodiscard]]`, and
parameter attrs (`[[releases]]`, `[[retains]]`, `[[region]]`, `[[borrows]]`)
appear on signatures. Multi-return types print as `(T0, T1, …)` rather than
opaque `__TupleN`. Named aggregates print as `struct Name { … }` / `union` /
`enum` / `enum Name : T` with fields or enumerators. Typedefs print as
`typedef T Name` (skipped when they only restate a named tag). Other exports
print as `T name`. Symbols without a doc comment still print the signature.

## What it does not do

`modc doc` does not read or write `.pkg.*` artifacts; package mode always
re-parses and type-checks (cached docs via export data may come later). It emits
plain text on stdout, not HTML or markdown. Package mode does not document
`static` helpers, locals, header-only symbols, import/transitive APIs, or
`__modc_*` builtins, and it does not require special comment markers beyond
adjacency to the declaration. Language topics are a curated index (canonical
text in `src/langdoc.c`). Full narrative guides ship as markdown under
`lib/modc/docs/` and print via `modc doc guide.<name>`.

## Related

- Packages and `import`: [packages.md](packages.md)
- Quickstart (`modc doc` tour): [quickstart.md](quickstart.md)
- Topic source: [`src/langdoc.c`](../src/langdoc.c)
