# Source code formatting

`modc format` rewrites `.mc` files in place in a single deterministic style with no configuration. It runs strictly at the lexer level, preserving comments while re-emitting tokens according to fixed K&R rules. Because it does not run the preprocessor or parser, it never expands macros, resolves types, or reformats included headers.

For language conventions beyond formatting, see [dialect.md](dialect.md).

## Command

```sh
modc format file.mc...
```

Accepts one or more `.mc` files and modifies them in place. There is no `-o` flag or built-in diff mode; for CI checks, use `diff` or `make format-check`.

```sh
./modc format hello.mc util/mod.mc
make format          # rewrite tree .mc (skips format golden inputs)
make format-check    # fail if any formattable .mc differs from formatter output
```

On a lexing error, target files are left untouched and `modc format` exits non-zero.

## Formatting rules

- **Indentation and braces:** Hard tabs driven by brace depth. Opening braces stay on the same line (`if (cond) {`, `int main() {`). Control keywords take a single space before `(` (`if (`, `for (`, `while (`, `switch (`); `sizeof` has no space (`sizeof(x)`).
- **Pointers:** Attach `*` to the type (`int* p`, `char[..]* s`), never `int *p`.
- **Attributes:** Space after `]]` before the type or `(` (`[[provides]] (Reader, bool)`, `[[retains]] File* f`, `[[releases?]] File* f`, `[[nodiscard]] int foo`); no space before `;` (`[[fallthrough]];`).
- **Line breaks:** Inserted after `;`, `{`, and `}` outside parentheses or brackets. Inside `enum` and `union` bodies, a single item stays on the same line (`enum { A = 1 };`); two or more items put each on its own line, breaking after every enumerator comma. C23 fixed underlying types keep spaces around `:` (`enum : unsigned int { … }`, `enum Color : uint8_t { … }`) with the same multi-item rules. Initializers follow the same shape: one item stays on one line (`static int n = { 0 };`); two or more break after `{` and after each `,`, with `}` on its own line (`T x = {\n\ta,\n\tb\n};`), including nested aggregates.
- **Blank lines, comments, and directives:** Author-chosen line breaks are mostly ignored, though source newlines act as blank-line hints and end `#` directive lines. Consecutive top-level blank lines collapse to at most one. Both `//` and `/* … */` comments are preserved in place. Preprocessor directives (`#include`, `#define`) are not reflowed and end at their original newline.

Config files, column alignment options, and `clang-format` compatibility are not supported. Compiler source files (`src/*.c`) use `.clang-format` and are not touched by `modc format`.
