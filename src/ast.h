// Shared AST / Compiler definitions and the public surface of each module.
//
// Compilation pipeline: lex → pp → parse → type check → emit → QBE
//
#ifndef MODC_AST_H
#define MODC_AST_H

#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include "host_os.h"

typedef struct Span Span;
typedef struct Tok Tok;
typedef struct Type Type;
typedef struct Symbol Symbol;
typedef struct Node Node;
typedef struct Field Field;
typedef struct Initializer Initializer;
typedef struct Compiler Compiler;
typedef struct Macro Macro;
typedef struct CompOpt CompOpt;
typedef struct CompDiag CompDiag;
typedef struct CompPaths CompPaths;
typedef struct CompLex CompLex;
typedef struct CompPp CompPp;
typedef struct CompTypes CompTypes;
typedef struct CompSyms CompSyms;
typedef struct CompUnit CompUnit;

// ---- Span / tokens ----

// Source location for diagnostics and AST nodes (1-based line/column).
struct Span {
	// Path of the source file (interned / stable for the compile).
	const char* file;
	// Start line.
	int line;
	// Start column.
	int col;
	// End column (exclusive) on the start line.
	int endcol;
};

// Lexer / preprocessor token kinds (Tok.kind).
enum {
	TkEof = 0,
	TkIdent,
	TkNumber,
	TkString,
	TkCharLit,
	TkKw,
	TkPunct,
	TkNewline,
	TkHeader,
	TkComment,
	TkEmbed,
};

// Keyword ids (Tok.kw when Tok.kind == TkKw). Order matches lex.c kwname[].
enum {
	KwAuto,
	KwBreak,
	KwCase,
	KwChar,
	KwConst,
	KwContinue,
	KwDefault,
	KwDefer,
	KwDo,
	KwDouble,
	KwElse,
	KwEnum,
	KwExtern,
	KwFloat,
	KwFor,
	KwGoto,
	KwIf,
	KwInline,
	KwInt,
	KwLong,
	KwOverload,
	KwPool,
	KwRegister,
	KwRestrict,
	KwReturn,
	KwShort,
	KwSigned,
	KwSizeof,
	KwStatic,
	KwStaticAssert,
	KwStruct,
	KwSwitch,
	KwTypedef,
	KwUnion,
	KwUnsigned,
	KwVoid,
	KwVolatile,
	KwWhile,
	KwBool,
	KwTrue,
	KwFalse,
	KwNkw
};

// Punctuator ids (Tok.punct when Tok.kind == TkPunct).
enum {
	PnPlus,
	PnMinus,
	PnStar,
	PnSlash,
	PnPercent,
	PnAmp,
	PnPipe,
	PnCaret,
	PnTilde,
	PnBang,
	PnEq,
	PnPlusEq,
	PnMinusEq,
	PnStarEq,
	PnSlashEq,
	PnPercentEq,
	PnAmpEq,
	PnPipeEq,
	PnCaretEq,
	PnShlEq,
	PnShrEq,
	PnEqEq,
	PnBangEq,
	PnLt,
	PnGt,
	PnLe,
	PnGe,
	PnShl,
	PnShr,
	PnAmpAmp,
	PnPipePipe,
	PnPlusPlus,
	PnMinusMinus,
	PnQuestion,
	PnColon,
	PnComma,
	PnSemi,
	PnLparen,
	PnRparen,
	PnLbrack,
	PnRbrack,
	PnLbrace,
	PnRbrace,
	PnDot,
	PnDotDot,
	PnArrow,
	PnEllipsis,
	PnHash,
	PnHashHash,
	PnCount
};

// One lexer / preprocessor token.
struct Tok {
	// Token kind (Tk*).
	int kind;
	// Keyword id (Kw*) when kind == TkKw; #embed byte length when kind == TkEmbed.
	int kw;
	// Punctuator id (Pn*) when kind == TkPunct.
	int punct;
	// Source location of this token.
	Span span;
	// Spelling for ident / string / number text (and similar).
	char* s;
	// Pending doc comment attached to this token.
	char* doc;
	// Numeric or character literal value; #embed strpool offset when kind == TkEmbed.
	int64_t int_val;
	// Beginning of line (preprocessor directive recognition).
	int bol;
	// Had whitespace before this token.
	int ws;
};

// ---- Types ----

// Type kinds (Type.kind).
enum {
	TyVoid,
	TyChar,
	TyUChar,
	TyShort,
	TyUShort,
	TyInt,
	TyUInt,
	TyLong,
	TyULong,
	TyLLong,
	TyULLong,
	TyFloat,
	TyDouble,
	TyBool,
	TyPtr,
	TyArray,
	TyFunc,
	TyStruct,
	TyUnion,
	TyEnum,
	/* Poison for error recovery (FPC generrordef); suppresses cascade diagnostics. */
	TyError
};

// One struct/union field (linked list via next).
struct Field {
	// Field name; NULL for an anonymous embed.
	char* name;
	// Field type.
	Type* type;
	// Byte offset within the aggregate.
	int offset;
	// Static pointer field: package-private.
	int pkg_private;
	// Tuple element: [[provides]] — unpacking binds an owned contract.
	int provides;
	// Next field in the aggregate.
	Field* next;
};

// A type node (primitives, pointers, arrays, funcs, aggregates).
struct Type {
	// Type kind (Ty*).
	int kind;
	// Size in bytes (0 until laid out when applicable).
	int size;
	// Alignment in bytes.
	int align;
	// Integer types: unsigned.
	int is_unsigned;
	// Pointee / element / function return type.
	Type* base;
	// Array bound; -1 = incomplete / open.
	int64_t len;
	// Function parameter types.
	Type** params;
	// Function parameter names (may be NULL entries).
	char** param_names;
	// Number of function parameters.
	int params_len;
	// Function is variadic (...).
	int is_varargs;
	// Per-param: open/fixed array param (decays to pointer).
	char* param_array;
	// Per-param: N for fixed array param, else -1.
	int64_t* param_fixed_len;
	// Per-param: [[maybe_unused]] on the parameter.
	char* param_maybe_unused;
	// Per-param: [[retains]] — callee may keep the pointer/view past the call.
	char* param_retains;
	// Per-param: [[releases]] — callee ends the lifetime of this pointer/view.
	char* param_releases;
	/* TyFunc: [[provides]] — callee hands the caller an owning pointer/T[..]. */
	int provides;
	/* TyFunc: [[format(printf|scanf, N)]] — N is 1-based; format_arg is 0-based. */
	int format_kind; /* 0 none; 1 printf-style; 2 scanf-style */
	int format_arg;
	// Tag name for struct/union/enum.
	char* tag;
	// Struct/union fields (or enum members as fields in some paths).
	Field* fields;
	// Owning package directory for user struct/union.
	char* pkg_root;
	// Static struct/union/enum: package-private type.
	int pkg_private;
	// Aggregate/enum has a complete definition.
	int complete;
	// Size/align/offsets have been computed.
	int laid_out;
	// Ranged array T[..]; base is the element type.
	int is_ranged;
	// Multi-return anonymous struct (tuple).
	int is_tuple;
	// TyPtr: pointee read-only; ranged/array: element const; other: object const (const int x).
	int is_readonly;
	// const? — call-site binds with arg constness; body treats as const.
	int is_poly;
	// Emit aggregate id; 0 = not yet assigned.
	int emit_id;
	// Next type in the compiler's type list.
	Type* next;
	// Intern hash chain (ranged/tuple tables); not the type_list link.
	Type* hash_next;
};

// ---- Symbols ----

// Symbol kinds (Symbol.kind).
enum {
	SkNone,
	SkVar,
	SkFunc,
	SkTypedef,
	SkEnumCon,
	SkLabel,
	SkTag
};

// Storage classes (Symbol.storage).
enum {
	StNone,
	StExtern,
	StStatic,
	StLocal,
	StParam,
	StTypedef
};

// A named entity in the symbol table (var, func, typedef, tag, …).
struct Symbol {
	// Identifier spelling.
	char* name;
	// Symbol kind (Sk*).
	int kind;
	// Storage class (St*).
	int storage;
	// Declared type.
	Type* type;
	// Function body or initializer AST.
	Node* node;
	// Enum constant value, or emit label / static seq id.
	int64_t int_val;
	// Unused for stack; emit reuses for label numbers.
	int offset;
	// Lexical block nesting depth at definition.
	int block;
	// Definition seen (vs declaration only).
	int defined;
	// Already emitted to QBE.
	int emitted;
	// Member of an overload set.
	int is_overload;
	// Method (T *r).name — linkname pkg_t_name.
	int is_method;
	// Lexical block containing a label.
	Node* label_scope;
	// Method receiver type as written (T *).
	Type* recv_type;
	// Struct tag for method lookup.
	char* recv_tag;
	// Parameter written as array; type already a pointer.
	int array_param;
	// Fixed array param element count, else -1.
	int64_t param_fixed_len;
	// Reserved; package-private uses storage == StStatic.
	int hidden;
	// Left scope; lookup skips; kept for unused analysis.
	int dead;
	// Name referenced (unused local/param diagnostics).
	int used;
	// [[maybe_unused]] — suppress unused local/param errors.
	int maybe_unused;
	// [[nodiscard]] — discarding a non-void call result is an error.
	int nodiscard;
	// [[deprecated]] — calling from .mc is an error (optional message).
	int deprecated;
	char* deprecated_msg;
	// [[provides]] — call result is an owning pointer/T[..] (also Type.provides).
	int provides;
	// Definition / declaration source location.
	Span span;
	// Enclosing function, if any.
	Symbol* owner;
	// Mangled name when overload / method.
	char* linkname;
	// Go-style doc comment (file-scope API).
	char* doc;
	// Defining file (header or .mc).
	char* home;
	// File-local declaration (from #include or an explicit foreign prototype).
	int header;
	// Explicit file-local foreign function declaration in .mc.
	int foreign_decl;
	// Previous symbol shadowed by this one.
	Symbol* shadow;
	// Symbols declared in the same lexical scope.
	Symbol* scope_next;
	// Parameters owned by a function, and next parameter in that list.
	Symbol* params;
	Symbol* param_next;
	// Next in scope chain.
	Symbol* next;
	// Next in hash bucket.
	Symbol* hash_next;
};

// ---- AST nodes ----

// AST node kinds (Node.kind).
enum {
	NdLit,
	NdStr,
	NdName,
	NdBin,
	NdUn,
	NdPost,
	NdCall,
	NdMethod,
	NdIndex,
	NdSubrange,
	NdDot,
	NdArrow,
	NdAddr,
	NdDeref,
	NdCast,
	NdSizeof,
	NdSizeofT,
	NdTypeArg, /* typename as call arg (alloc(T)); Node.type holds T */
	NdCond,
	NdComma,
	NdAssign,
	NdStmtExpr,
	NdBlock,
	NdIf,
	NdWhile,
	NdDo,
	NdFor,
	NdSwitch,
	NdCase,
	NdDefault,
	NdBreak,
	NdContinue,
	NdReturn,
	NdGoto,
	NdLabel,
	NdDecl,
	NdInit,
	NdFunc,
	NdDefer,
	NdTupleLit,
	NdFallthrough,
	NdSkip
};

// Initializer designator kinds (Initializer.designator).
enum {
	IdNone,
	IdFieldDot,
	IdIndexEq
};

// One initializer: a scalar expr, or a brace list of nested Initializers.
struct Initializer {
	// Scalar / string expression when not a brace list.
	Node* expr;
	// Nested elements when is_list.
	Initializer* items;
	// Length of items.
	int items_len;
	// Brace-enclosed list ({ … }).
	int is_list;
	// Designator kind (Id*).
	int designator;
	// Field path for IdFieldDot (.a.b =).
	char** fields;
	// Length of fields.
	int fields_len;
	// Index for IdIndexEq ([n] =).
	int64_t index;
};

// AST node. Child slots a/b/c/children[] by kind:
//   NdBin/NdAssign/NdIndex/NdDot/NdArrow  a=lhs, b=rhs/index/field-expr
//   NdUn/NdPost/NdAddr/NdDeref/NdCast     a=operand
//   NdCall/NdMethod                       a=callee, children[]=args
//   NdCond                                a=cond, b=then, c=else
//   NdComma                               a=left, b=right
//   NdSizeof                              a=expr; NdSizeofT / NdTypeArg use type only
//   NdStmtExpr                            a=block
//   NdBlock                               children[]=stmts
//   NdIf                                  a=cond, b=then, c=else
//   NdWhile                               a=cond, b=body
//   NdDo                                  a=body, b=cond
//   NdFor                                 a=init, b=cond, c=step, children[0]=body
//   NdSwitch                              a=expr, b=body
//   NdCase                                a=low, b=high (range); children unused
//   NdDefault/NdBreak/NdContinue/…        mostly leaf; NdLabel/NdDefer/NdReturn a=…
//   NdDecl                                init=Initializer*; symbol set; optional a=…
//   NdInit                                compound literal (T){…}; type=T, init=Initializer*
//   NdFunc                                a=body; symbol=function
//   NdTupleLit                            children[]=elements
// Statement walkers still recurse into for-init/step (a/c) when those hold exprs.
struct Node {
	// Node kind (Nd*).
	int kind;
	// Source location.
	Span span;
	// Type after checking (or known earlier for some literals).
	Type* type;
	// Bound symbol (name, decl, func, …).
	Symbol* symbol;
	// Operator punct (Pn*) for bin/un/assign.
	int op;
	// Literal value, string-pool offset, block id, case value, ….
	int64_t int_val;
	// Spelling or other string payload when needed.
	char* s;
	// Child slot (meaning depends on kind; see layout above).
	Node* a;
	// Child slot (meaning depends on kind; see layout above).
	Node* b;
	// Child slot (meaning depends on kind; see layout above).
	Node* c;
	// Containing lexical block; for NdBlock, its parent.
	Node* scope;
	// Variable-length children (args, stmts, tuple elements, …).
	Node** children;
	// Length of children.
	int children_len;
	// Initializer for NdDecl / NdInit (compound literal).
	Initializer* init;
	// Expression is an lvalue.
	int is_lvalue;
	// Wrapped in (…); assign-in-condition rules.
	int paren;
	// NdLit from a '…' character constant.
	int is_char_lit;
	// NdStr from #embed (raw bytes; no synthetic NUL).
	int is_embed;
	// Compiler-built node (e.g. ranged → pointer decay).
	int is_synth;
	// Unnecessary-cast diagnostic already emitted.
	int cast_checked;
	/* Overloaded free-fn name / &name not yet bound by target type or call. */
	int overload_pending;
};

// ---- Macros ----

// Preprocessor macro (#define).
struct Macro {
	// Macro name.
	char* name;
	// Function-like (1) vs object-like (0).
	int func;
	// Parameter names for function-like macros.
	char** params;
	// Number of parameters.
	int params_len;
	// Has ... / __VA_ARGS__.
	int varargs;
	// Replacement token list.
	Tok* body;
	// Length of body.
	int body_len;
	// Hidden during its own expansion (prevents recursion).
	int hide;
	// Next in the linear macro list.
	Macro* next;
	// Next in the name hash bucket.
	Macro* hash_next;
};

// ---- Compiler session ----

// Hard compiler limits (params, control nesting, switch arms, …).
enum {
	MaxErr = 20,
	MaxParams = 64,
	MaxControlDepth = 32,
	MaxDeferDepth = 64,
	MaxDefersPerScope = 64,
	MaxSwitchCases = 128
};

// Codegen / ABI target (--target=…; TargetHost = build machine).
enum {
	TargetHost = 0,
	TargetWindows,
	TargetMacos,
	TargetLinux
};

// Driver / session options (often mirrored from CliOpts).
struct CompOpt {
	// Check only; do not emit/link.
	int check_only;
	/* Parse decls + signatures only; skip function bodies (FPC parse_only). */
	int parse_only;
	/* Loading a generated .pkg.mc iface: allow prototypes; set pkg_root. */
	int iface_import;
	/* Runtime traps (on by default): index/subrange bounds, method null,
	 * and count*elemsz overflow at alloc/growth sinks. Cleared by --release. */
	int runtime_check;
	// Codegen / ABI target (Target*).
	int target;
};

// Diagnostics and error state.
struct CompDiag {
	// Number of errors reported so far.
	int error_count;
	// Stop the current phase after a fatal diagnostic.
	int fatal;
	// Suppress preprocessor diagnostics.
	int quiet_pp;
	// Suppress stderr diagnostics (capture to diag_log instead).
	int quiet_diag;
	// Captured diagnostic text when quiet_diag (selftest needles).
	char* diag_log;
	// Length of diag_log.
	size_t diag_log_len;
	// Capacity of diag_log.
	size_t diag_log_cap;
	/* Dedup'd `note: modc doc <topic>` footnotes for this compile (interned names). */
	const char* help_topics[8];
	int help_topics_len;
};

// Include / package / link search paths and related driver knobs.
struct CompPaths {
	// Current input file path (stable; spans alias it).
	char* infile;
	// -I user include paths.
	char** incpaths;
	int incpaths_len;
	// System include paths.
	char** sysincpaths;
	int sysincpaths_len;
	// System library search paths.
	char** syslibpaths;
	int syslibpaths_len;
	// Do not add default system includes.
	int no_system_includes;
	// Hosted stub include root (lib/modc/include).
	char* modc_include;
	// -M package search paths.
	char** pkgpaths;
	int pkgpaths_len;
	// Nearest modc.ini directory, else entry directory.
	char project_root[HOST_PATH_MAX];
	// Stdlib package root (install or in-tree).
	char* modc_pkg;
	// Absolute path of this modc binary (cache knobs / driver stamp).
	char* modc_driver;
	// #pragma modc c_libs
	char** c_libs;
	int c_libs_len;
	// -F / SDK Frameworks paths.
	char** framework_paths;
	int framework_paths_len;
	// #pragma modc frameworks → -framework
	char** frameworks;
	int frameworks_len;
	// Link pragmas attributed to the translation unit's package.
	char** link_names;
	char** link_pkgs;
	int* link_is_framework;
	int link_owners_len;
	/* #pragma modc c_sources → folded into owning package .pkg.o */
	char** csources;
	/* Parallel to csources: package root (pkg_file_root) that declared each. */
	char** csource_pkgs;
	int csources_len;
	// -D from CLI; reapplied per TU
	char** cli_defs;
	int cli_defs_len;
};

// Lexer token stream and format-mode flags.
struct CompLex {
	// Token buffer after lex / pp.
	Tok* tokens;
	int tokens_len;
	int tokens_cap;
	// Parse cursor into tokens.
	int pos;
	// Lexer: doc comment pending for next token.
	char* pending_doc;
	// Lexer: emit TkComment (for modc format).
	int keep_comments;
};

// Preprocessor tables and string intern pool.
struct CompPp {
	// Defined macros (list + hash).
	Macro* macros;
	Macro** macro_tab;
	int macro_tab_cap;
	int macros_len;
	// #pragma once paths.
	char** once_files;
	int once_files_len;
	struct PpOnce** once_tab;
	int once_tab_cap;
	// #include path cache.
	struct PpInc** include_tab;
	int include_tab_cap;
	// String intern pool for idents/macros.
	struct Intern** intern_tab;
	int intern_tab_cap;
	int interns_len;
	// Approx set of defined macro name hashes.
	uint32_t* macro_bits;
	int macro_bits_cap;
	// Bitset: first chars of #define names.
	uint32_t macro_start[8];
};

// Builtin and allocated types.
struct CompTypes {
	Type *type_void, *type_char, *type_uchar, *type_short, *type_ushort;
	Type *type_int, *type_uint, *type_long, *type_ulong;
	Type *type_llong, *type_ullong;
	Type *type_float, *type_double, *type_bool, *type_void_ptr;
	/* Builtin region type for `pool p { }` / Pool*. */
	Type* type_pool;
	/* Singleton poison type for parse/type recovery. */
	Type* type_error;
	// All heap types (never freed individually).
	Type* type_list;
	/* Hash intern for T[..] / tuples (avoids O(n) type_list scans). */
	Type** ranged_tab;
	int ranged_tab_cap;
	int ranged_len;
	Type** tuple_tab;
	int tuple_tab_cap;
	int tuple_len;
};

// Symbol table and lexical scope.
struct CompSyms {
	// All symbols (list + hash).
	Symbol* symbols;
	Symbol** symbol_tab;
	int symbol_tab_cap;
	int symbols_len;
	// Current lexical block nesting depth.
	int block;
	// Symbols declared in each active block.
	Symbol** block_symbols;
	int block_symbols_cap;
	// Current lexical block node.
	Node* current_scope;
	// Function being parsed/checked/emitted.
	Symbol* current_fn;
};

// Per-translation-unit AST, sources, and string/embed pool.
struct CompUnit {
	// Function definitions.
	Node** funcs;
	int funcs_len;
	int funcs_cap;
	// File-scope variable declarations.
	Node** globals;
	int globals_len;
	int globals_cap;
	// Opened source paths and texts (includes + embeds).
	char** src_files;
	char** src_text;
	int src_files_len;
	// src_files index where the current compile began.
	int unit_src_start;
	// Compile-time string / #embed byte pool.
	int strpool_len;
	unsigned char* strpool;
	int strpool_cap;
	// Static local sequence counter for unique QBE names.
	int static_seq;
	// TU roots in this compile (user_source).
	char** unit_files;
	int unit_files_len;
};

// Compilation session: options plus nested phase state.
struct Compiler {
	// Driver / session options.
	CompOpt opt;
	// Diagnostics.
	CompDiag diag;
	// Search paths and package/link metadata.
	CompPaths paths;
	// Token stream.
	CompLex lex;
	// Preprocessor + intern.
	CompPp pp;
	// Types.
	CompTypes types;
	// Symbols.
	CompSyms syms;
	// Current unit outputs and pools.
	CompUnit unit;
};

// ---- Public API ----

// Memory, strings, diagnostics, AST helpers
void* xmalloc(size_t n);
void* xmalloc_raw(size_t n);
void* xrealloc(void* p, size_t n);
char* xstrdup(const char* s);
char* xstrndup(const char* s, size_t n);
unsigned str_hash(const char* s);
char* str_intern(Compiler* c, const char* s);
char* str_intern_n(Compiler* c, const char* s, size_t n);
void error_at(Compiler* c, Span sp, const char* fmt, ...);
void error_tok(Compiler* c, Tok* t, const char* fmt, ...);
/* Emit `note: modc doc <topic>` once per topic per compile (dialect help). */
void help_topic(Compiler* c, const char* topic);
int langdoc_is_topic(const char* name);
int langdoc_print_topic(Compiler* c, const char* name); /* 1 if printed */
void langdoc_print_index(Compiler* c);
int langdoc_print_guide_index(Compiler* c); /* 0 ok */
int langdoc_print_guide(Compiler* c, const char* name); /* 0 ok */
int langdoc_print_guide_paged(Compiler* c, const char* name, int use_pager);
int langdoc_suggest_target(Compiler* c, const char* name, char* out, size_t n);
void die(const char* fmt, ...);
/* Terminal color: auto (tty + no NO_COLOR), always, never. */
enum { ColorAuto = 0, ColorAlways = 1, ColorNever = 2 };
void color_set_mode(int mode); /* ColorAuto / ColorAlways / ColorNever */
int color_mode(void);
int color_enabled(FILE* f); /* 1 when ANSI SGR should be emitted on f */
void color_sev(FILE* f, const char* kind); /* "error"/"warning"/"note" + ": " */
void color_span(FILE* f, const char* sgr, const char* text); /* text with optional SGR */
/* Driver/diagnostic output: text (default) or NDJSON on stderr (--format=json). */
enum { FmtText = 0, FmtJson = 1 };
void out_set_format(int fmt); /* FmtText / FmtJson */
int out_format(void);
/* One record: type is error|note|warning|info|fatal. file may be NULL; line/col 0 if N/A. */
void out_record(const char* type, const char* file, int line, int col, const char* message);
/* Printf-style driver line: text → "modc: …\n"; json → {"type":…,"message":…}. */
void out_modc(const char* type, const char* fmt, ...);
/* Common SGR snippets (empty when color off — prefer color_span). */
#define COL_RESET "\033[0m"
#define COL_BOLD "\033[1m"
#define COL_DIM "\033[2m"
#define COL_RED "\033[31m"
#define COL_GREEN "\033[32m"
#define COL_YELLOW "\033[33m"
#define COL_BLUE "\033[34m"
#define COL_MAGENTA "\033[35m"
#define COL_CYAN "\033[36m"
/* Clear a held TTY progress line before diagnostics (cli_build.c). */
void progress_interrupt(void);
Node* node(int kind, Span sp);
Node* node1(int kind, Span sp, Node* a);
Node* node2(int kind, Span sp, Node* a, Node* b);
void node_add(Node* n, Node* k);

// Lex
void lex_file(Compiler* c, const char* path, const char* text, int bol_start);
char* read_file(const char* path, size_t* outlen);
int keyword(const char* s);
const char* punct_spell(int p);

// Preprocessor
void pp_init(Compiler* c);
void pp_clear_macros(Compiler* c);
void pp_clear_once(Compiler* c);
void pp_define(Compiler* c, const char* def);
void pp_define_cli(Compiler* c, const char* def);
void pp_run(Compiler* c);

// Parse
void prescan_unit_type_names(Compiler* c);
void prescan_unit_decl_starts(Compiler* c);
void prescan_unit_type_bodies(Compiler* c);
void prescan_unit_funcs(Compiler* c);
void parse_unit(Compiler* c);

// Symbols
Symbol* symbol_lookup(Compiler* c, const char* name);
Symbol* symbol_lookup_tag(Compiler* c, const char* name);
Symbol* symbol_define(Compiler* c, const char* name, int kind, Type* t, int storage, Span sp);
Symbol* symbol_define_func(Compiler* c, const char* name, Type* t, int storage, Span sp, int isoverload);
Symbol* symbol_declare_foreign_func(Compiler* c, const char* name, Type* t, Span sp);
void symbol_check_foreign_definition(Compiler* c, const char* name, Span sp);
Symbol* symbol_define_method(Compiler* c, const char* name, Type* recv, const char* recv_tag, Type* t, int storage, Span sp);
Symbol* symbol_find_method(Compiler* c, Type* recv, const char* recv_tag, const char* name, Type* t);
Symbol* symbol_resolve_method_call(Compiler* c, Type* recv_ty, const char* method, Node** args, int args_len, Span sp);
int symbol_has_overload(Compiler* c, const char* name);
int symbol_overload_candidates(Compiler* c, const char* name);
Symbol* symbol_resolve_overload(Compiler* c, const char* name, Node** args, int args_len, Span sp);
Symbol* symbol_resolve_overload_addr(Compiler* c, const char* name, Type* target, Span sp);
Symbol* symbol_resolve_range_count(Compiler* c, Type* range_ty, Type** elem_out, Span sp);
Symbol* symbol_resolve_range_at(Compiler* c, Type* range_ty, Type* elem, Span sp);
void symbol_push_block(Compiler* c);
void symbol_pop_block(Compiler* c);

// Types
void type_init(Compiler* c);
Type* type_new(Compiler* c, int kind);
Type* type_ptr(Compiler* c, Type* base);
Type* type_array(Compiler* c, Type* base, int64_t len);
/* Object-level const/const? on a non-pointer type (fresh copy for shared primitives). */
Type* type_with_object_const(Compiler* c, Type* t, int readonly, int poly);
Type* type_func(Compiler* c, Type* ret, Type** params, int n, int va);
Type* type_struct(Compiler* c, int kind, char* tag, Span sp, int storage);
Type* type_ranged_full(Compiler* c, Type* elem, int readonly, int poly);
Type* type_tuple(Compiler* c, Type** elts, int n);
Type* type_tuple_full(Compiler* c, Type** elts, const char* provides, int n);
/* Register ranged/tuple built outside type_ranged_full / type_tuple (export load). */
void type_intern_add(Compiler* c, Type* t);
void type_layout(Compiler* c, Type* t);
void type_layout_pending(Compiler* c);
int type_size(Compiler* c, Type* t);
int type_align(Compiler* c, Type* t);
const char* type_name(Type* t);
int type_eq(Type* a, Type* b);
int type_eq_qual(Type* a, Type* b);
int is_int(Type* t);
int int_lit_fits_type(Type* t, int64_t v);
int is_scalar(Type* t);
int is_ptr(Type* t);
int is_func(Type* t);
/* True if t is the TyError poison (cascade suppression). */
int is_error(Type* t);
int is_array(Type* t);
int is_aggr(Type* t);
int is_ranged(Type* t);
int is_tuple(Type* t);
int is_null_expr(Node* n);
Type* decay(Compiler* c, Type* t);
Type* promote(Compiler* c, Type* t);
char qbe_class(Type* t);
Type* type_canon(Type* t);
int user_source(Compiler* c, Span sp);
int anon_embed_offset(Type* outer, Type* inner, int* off);
int anon_embed_unique_ranged(Type* outer, Type** ranged, int* off);
int conv_implicit_ok(Compiler* c, Type* dst, Type* src, Node* expr);
Node* apply_implicit_conversions(Compiler* c, Type* dst, Node* src);
void check_implicit_conv(Compiler* c, Span sp, Type* dst, Node* src);
void check_format_call(Compiler* c, Node* call, Type* ft);
void check_deprecated_call(Compiler* c, Node* call);
int intern_str(Compiler* c, const char* raw, int* out_len);
/* Decode one C escape at p (points after '\\'). Writes decoded byte to *out.
 * Returns chars consumed from p, or 0 if invalid/incomplete. */
int decode_c_escape(const char* p, unsigned* out);
int intern_bytes(Compiler* c, const void* bytes, int nbytes);
int eval_const(Compiler* c, Node* n, int64_t* out);
int eval_float_const(Compiler* c, Node* n, double* out);
Node* type_expr(Compiler* c, Node* n);
void type_reject_pending_overload(Compiler* c, Node* n);
void mark_symbol_used(Node* n);
Field* find_field(Type* t, const char* name, int* off);
Type* field_lhs(Type* t);

// Check
void type_check_unit(Compiler* c);

// Emit
int emit_qbe(Compiler* c, FILE* out);
int emit_qbe_pkg(Compiler* c, FILE* out, const char* pkg_dir, const char* str_symbol);

// Packages, vendor, cache, format (driver)
void pkg_add_search_path(Compiler* c, const char* dir);
/* 0 recorded/duplicate, 1 rejected (unsafe name or path). */
int pkg_add_clib(Compiler* c, const char* lib);
int pkg_add_framework(Compiler* c, const char* name);
int pkg_add_owned_link(Compiler* c, const char* name, const char* from_file, int framework);
void pkg_clear_link_owners(Compiler* c);
int pkg_add_csource(Compiler* c, const char* from_file, const char* relpath);
void comp_add_framework_path(Compiler* c, const char* dir);
int pkg_discover(Compiler* c, const char* root, char*** out_files, int* out_n);
/* Append stdlib package sources (e.g. "crash") to a discovery list if missing. */
int pkg_ensure(Compiler* c, const char* spec, char*** files, int* nfiles);
int pkg_is_test_src(const char* path);
/* True for generated ".pkg.mc" / "stem.pkg.mc" iface files. */
int pkg_is_iface_src(const char* path);
/*
 * Paths for package build products beside the package:
 * directory pkg → dir/.pkg.{mc,o,meta}; single-file → stem.pkg.{mc,o,meta}.
 * Any out_* may be NULL. 0 ok.
 */
int pkg_artifact_paths(const char* pkg_root, char* mc_out, size_t mc_n, char* o_out,
		       size_t o_n, char* meta_out, size_t meta_n);
int is_pkg_artifact_name(const char* name);
void pkg_file_root(const char* mcfile, char* out, size_t out_len);
void pkg_mangle_from_root(const char* root, char* out, size_t out_len);
void pkg_mangle_from_file(const char* mcfile, char* out, size_t out_len);
int pkg_list_tests(const char* root, char*** out, int* out_len);
int pkg_resolve_spec(Compiler* c, const char* spec, char* out, size_t out_len);
/*
 * Map a package identity directory to its .mc directory using optional
 * [package] root= in dir/modc.ini. 0 ok (out written); 1 config error.
 */
int pkg_effective_dir(const char* dir, char* out, size_t out_len);
/* Resolve a package-shaped #include. 0 found, 1 miss, -1 path/config error. */
int pkg_resolve_include(Compiler* c, const char* spec, const char* from_file,
			int angled, char* out, size_t out_len);
/* Resolve package #includes in path to absolute package roots. */
int pkg_import_roots(Compiler* c, const char* path, char*** out_roots, int* out_n);
/* Parse a literal #include/#embed operand; advances i past the name. */
char* pp_header_name(Tok* src, int src_files_len, int* i, int* angled);
int vendor_cmd(int argc, char** argv);
/* 0 if vendor/NAME/.modc-vendor-rev matches that package's modc.lock rev. */
int vendor_pkg_rev_matches(const char* projroot, const char* pkg_dir);
/* Single on-disk cache/export schema; bump when layout or export format changes. */
enum { ModcCacheSchema = 10 };

uint64_t cache_hash_str(const char* s);
uint64_t cache_hash_file(const char* path);
uint64_t cache_mix_file(uint64_t h, const char* path);
uint64_t cache_hash_tool(const char* tool);
uint64_t cache_hash_mix(uint64_t a, uint64_t b);
void cache_hash_hex(uint64_t h, char* out, size_t out_len);
int cache_root_for(const char* entry, char* out, size_t out_len);
int cache_project_root(const char* entry, char* out, size_t out_len);
void cache_path_key(const char* path, const char* projroot, char* out, size_t out_len);
/* Package cache id: basename + "-" + hex(path key); unique per package root. */
void cache_pkg_id(const char* pkg_dir, const char* projroot, char* out, size_t out_len);
void cache_log(int verbose, const char* hitmiss, const char* what);
int cache_copy_file(const char* src, const char* dst);
int cache_write_bytes(const char* path, const void* data, size_t n);
int cache_write_str(const char* path, const char* s);
int cache_read_str(const char* path, char* out, size_t out_len);
int cache_write_deps(const char* path, char** files, int nfiles);
int cache_deps_valid(const char* path);
int cache_deps_add_depfile(const char* path, const char* depfile);
/* Write public API of pkg_dir as real interface %C source (prototypes, no bodies). */
int iface_write_pkg(Compiler* c, const char* pkg_dir, const char* path);
/* Load generated .pkg.mc into Compiler (parse; symbols only). 0 ok. */
int iface_load(Compiler* c, const char* path, const char* pkg_dir);
char* fmt_source(Compiler* c);

#endif
