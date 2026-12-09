/*
 * Parser: Tok stream → AST + symbol definitions.
 *
 * Compilation pipeline: lex → pp → [parse] → type check → emit → QBE
 *
 * Recursive-descent with Pratt binary ops. Declarations and statements are
 * typed as they are built (type_expr), so the AST leaving parse_unit is ready
 * for type_check_unit and emit. Entry: parse_unit. Token cursor: peek / take.
 */
#include "ast.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static int switch_depth;
static int loop_depth;
/* Nested `pool name { }` statements; freestanding Pool locals are rejected outside. */
static int pool_stmt_depth;
/* `const` / `const?` before a declarator: apply to the first pointer / ranged level. */
static int pending_pointee_const;
static int pending_poly;
/* Attributes seen inside declspecs (e.g. static [[nodiscard]] int f). */
static unsigned pending_decl_attrs;
/* Points at parse_decl_or_def's pending doc so parse_enum can attach it. */
static char** parse_decl_doc;

// Current token; never advances. Past EOF, returns the final TkEof.
static Tok*
peek(Compiler* c) {
	if (c->lex.pos >= c->lex.tokens_len)
		return &c->lex.tokens[c->lex.tokens_len - 1];
	return &c->lex.tokens[c->lex.pos];
}

// Lookahead n tokens ahead of pos (0 == peek).
static Tok*
peekn(Compiler* c, int n) {
	int i;

	i = c->lex.pos + n;
	if (i >= c->lex.tokens_len)
		return &c->lex.tokens[c->lex.tokens_len - 1];
	return &c->lex.tokens[i];
}

// Consume and return the current token (no-op at EOF).
static Tok*
take(Compiler* c) {
	Tok* t;

	t = peek(c);
	if (t->kind != TkEof && c->lex.pos < c->lex.tokens_len)
		c->lex.pos++;
	return t;
}

// True when the current token is the given punctuator.
static int
at(Compiler* c, int punct) {
	Tok* t = peek(c);
	return t->kind == TkPunct && t->punct == punct;
}

// True when the current token is the given keyword.
static int
atkw(Compiler* c, int kw) {
	Tok* t = peek(c);
	return t->kind == TkKw && t->kw == kw;
}

// Consume the punctuator if present; returns whether it matched.
static int
eat(Compiler* c, int punct) {
	if (at(c, punct)) {
		take(c);
		return 1;
	}
	return 0;
}

// Consume the keyword if present; returns whether it matched.
static int
eatkw(Compiler* c, int kw) {
	if (atkw(c, kw)) {
		take(c);
		return 1;
	}
	return 0;
}

// Require a punctuator or diagnose with a human-readable name.
static void
expect(Compiler* c, int punct, const char* what) {
	if (!eat(c, punct))
		error_tok(c, peek(c), "expected %s", what);
}

// Advance past tokens until ';' or matching '}' at the current brace depth (error recovery).
static void
skip_to_balance(Compiler* c) {
	int depth = 0;

	while (peek(c)->kind != TkEof) {
		if (at(c, PnLbrace)) {
			depth++;
			take(c);
		} else if (at(c, PnRbrace)) {
			if (depth == 0)
				return;
			depth--;
			take(c);
		} else if (at(c, PnSemi) && depth == 0) {
			take(c);
			return;
		} else
			take(c);
		if (c->diag.fatal)
			return;
	}
}

// Skip a braced block after consuming its opening '{'.
static void
skip_braced(Compiler* c) {
	int depth;

	if (!eat(c, PnLbrace))
		return;
	depth = 1;
	while (peek(c)->kind != TkEof && depth > 0) {
		if (at(c, PnLbrace))
			depth++;
		else if (at(c, PnRbrace))
			depth--;
		take(c);
		if (c->diag.fatal)
			return;
	}
}

/*
 * Skip one top-level declaration. Stops at ';' when depth is 0, or right after
 * a braced group returns to depth 0 (function body / aggregate init). For inits
 * the trailing ';' is still consumed when present; for function definitions
 * there may be none — do not keep scanning into the next declaration.
 */
static void
skip_toplevel_semi(Compiler* c) {
	int depth, saw_brace;

	depth = 0;
	saw_brace = 0;
	while (peek(c)->kind != TkEof) {
		if (at(c, PnLbrace)) {
			depth++;
			saw_brace = 1;
			take(c);
		} else if (at(c, PnRbrace) && depth > 0) {
			depth--;
			take(c);
			if (depth == 0 && saw_brace) {
				if (at(c, PnSemi))
					take(c);
				return;
			}
		} else if (at(c, PnSemi) && depth == 0) {
			take(c);
			return;
		} else
			take(c);
		if (c->diag.fatal)
			return;
	}
}

// Diagnose non-foreign function prototypes in user .mc files.
static void reject_user_prototype(Compiler* c, Span sp) {
	if (c->opt.iface_import)
		return;
	if (user_source(c, sp))
		error_at(c, sp,
			 "function prototypes are not allowed in %%C user code (allowed in headers), except file-scope extern foreign declarations");
}

static Symbol*
define_func_prototype(Compiler* c, const char* name, Type* ty, int storage, Span sp,
		      int isoverload, int ismethod, Type* recv_ty, const char* recv_tag) {
	int i;

	if (!c->opt.iface_import && user_source(c, sp) && storage == StExtern &&
	    !ismethod && !isoverload && c->syms.block == 0) {
		if (ty->base && (is_ranged(ty->base) || ty->base->is_tuple))
			error_at(c, sp, "foreign functions cannot return ranged or tuple types");
		for (i = 0; i < ty->params_len; i++)
			if (is_ranged(ty->params[i]) || ty->params[i]->is_tuple)
				error_at(c, sp, "foreign functions cannot take ranged or tuple types");
		return symbol_declare_foreign_func(c, name, ty, sp);
	}
	reject_user_prototype(c, sp);
	if (ismethod)
		return symbol_define_method(c, name, recv_ty, recv_tag, ty,
					    storage == StStatic ? StStatic : StExtern, sp);
	return symbol_define_func(c, name, ty, storage == StStatic ? StStatic : StExtern, sp, isoverload);
}

// Find a prescan-registered function symbol matching name, type, and overload flag.
static Symbol*
find_prescan_func(Compiler* c, const char* name, Type* ty, int isoverload) {
	Symbol* s;

	for (s = c->syms.symbols; s; s = s->next) {
		if (s->hidden || s->dead || s->kind != SkFunc || s->block != 0 || s->is_method)
			continue;
		if (strcmp(s->name, name) != 0)
			continue;
		if (isoverload != s->is_overload)
			continue;
		if (!type_eq(s->type, ty))
			continue;
		return s;
	}
	return NULL;
}

static Type*
ms_int_type(Compiler* c, const char* name) {
	if (strcmp(name, "__int64") == 0 || strcmp(name, "_int64") == 0)
		return c->types.type_llong;
	if (strcmp(name, "__int32") == 0 || strcmp(name, "_int32") == 0)
		return c->types.type_int;
	if (strcmp(name, "__int16") == 0 || strcmp(name, "_int16") == 0)
		return c->types.type_short;
	if (strcmp(name, "__int8") == 0 || strcmp(name, "_int8") == 0)
		return c->types.type_char;
	return NULL;
}

// True when a token can start a typename in a cast or declaration.
static int
is_typename_tok(Compiler* c, Tok* t) {
	Symbol* s;

	if (t->kind == TkKw) {
		switch (t->kw) {
		case KwVoid:
		case KwChar:
		case KwShort:
		case KwInt:
		case KwLong:
		case KwFloat:
		case KwDouble:
		case KwSigned:
		case KwUnsigned:
		case KwStruct:
		case KwUnion:
		case KwEnum:
		case KwBool:
		case KwConst:
		case KwVolatile:
		case KwRestrict:
			return 1;
		default:
			return 0;
		}
	}
	if (t->kind == TkIdent) {
		s = symbol_lookup(c, t->s);
		return s && (s->kind == SkTypedef || s->kind == SkTag);
	}
	return 0;
}

// True when the current token begins a typename.
static int
is_typename(Compiler* c) {
	return is_typename_tok(c, peek(c));
}

// True when the current token is a storage-class or overload specifier.
static int
is_storage(Compiler* c) {
	return atkw(c, KwTypedef) || atkw(c, KwExtern) || atkw(c, KwStatic) || atkw(c, KwAuto) || atkw(c, KwRegister) || atkw(c, KwInline) || atkw(c, KwOverload);
}

static Node* parse_expr(Compiler* c);
static Node* parse_comma_expr(Compiler* c);
static Node* parse_assign(Compiler* c);
static Node* parse_cond(Compiler* c);
static Node* parse_cast(Compiler* c);
static Node* parse_unary(Compiler* c);
static Node* parse_postfix(Compiler* c, Node* n);
static Node* parse_primary(Compiler* c);
static Node* parse_stmt(Compiler* c);
static Node* parse_compound(Compiler* c, int scoped);
static Node* parse_braced_body(Compiler* c, const char* what);
static Type* parse_typename(Compiler* c);
static Type* parse_declspec(Compiler* c, int* storage, int* saw_type);
static Type* parse_declarator(Compiler* c, Type* base, char** name, int abstract);
static int eat_vendor_attr(Compiler* c);
static int eat_attr_specifier(Compiler* c, unsigned* flags);
static unsigned parse_attr_seq(Compiler* c);
static void apply_decl_attrs(Compiler* c, Symbol* s, unsigned flags);
static int eat_pragma_op(Compiler* c);

static void
error_missing_decl_type(Compiler* c) {
	Tok* t = peek(c);
	Tok* next = peekn(c, 1);

	if (t->kind == TkIdent &&
	    (next->kind == TkIdent || (next->kind == TkPunct &&
	     (next->punct == PnStar || next->punct == PnLbrack))))
		error_tok(c, t, "unknown type '%s'", t->s);
	else if (t->kind == TkIdent)
		error_tok(c, t, "expected type specifier before '%s'", t->s);
	else
		error_tok(c, t, "expected type specifier");
}

/* C23 standard attribute flags collected from [[...]] sequences. */
enum {
	AtFallthrough = 1u << 0,
	AtMaybeUnused = 1u << 1,
	AtNodiscard = 1u << 2,
	AtRetains = 1u << 3,
	AtReleases = 1u << 4,
	AtProvides = 1u << 6,
	AtDeprecated = 1u << 7,
	AtFormat = 1u << 8
};

/* Optional message from [[deprecated("…")]]; consumed by apply_decl_attrs. */
static char* pending_deprecated_msg;
/* [[format(printf|scanf, N)]] — kind 1=printf, 2=scanf; idx is 1-based until apply. */
static int pending_format_kind;
static int pending_format_idx;
static Initializer* parse_init(Compiler* c);
static void parse_decl_or_def(Compiler* c, int in_func);
static void parse_static_assert(Compiler* c);
static int peek_range_for(Compiler* c);
static Node* parse_range_for(Compiler* c, Span sp);
static int peek_tuple_type(Compiler* c);
static int peek_method_receiver(Compiler* c);
static int peek_method_decl(Compiler* c);
static Type* parse_method_ret_prefix(Compiler* c, Type* base);
static Type* parse_method_declarator(Compiler* c, Type* ret, char** name, char** recv_name, Type** recv_ty, char** recv_tag);
static Type* parse_tuple_type(Compiler* c);
static Node* parse_tuple_lit(Compiler* c, Type* tuple, Span sp);
static int peek_destruct_decl(Compiler* c);
static int peek_auto_local(Compiler* c);
static int peek_for_init_decl(Compiler* c);
static Node* parse_for_init_decl(Compiler* c);
static Node* parse_destruct_decl(Compiler* c, Span sp, int allauto);
static void finish_array_from_init(Compiler* c, Type** pt, Initializer* in);
static void validate_initializer(Compiler* c, Type* t, Initializer* in, Span sp);
static Node* mknames(Symbol* s, Span sp);

// Parse static_assert / _Static_assert and evaluate the condition at compile time.
static void
parse_static_assert(Compiler* c) {
	Span sp;
	Node* cond;
	int64_t v;
	char* msg;

	sp = peek(c)->span;
	take(c); /* static_assert / _Static_assert */
	expect(c, PnLparen, "'('");
	cond = type_expr(c, parse_cond(c));
	msg = NULL;
	if (eat(c, PnComma)) {
		if (peek(c)->kind != TkString) {
			error_tok(c, peek(c), "expected string literal in static_assert");
			skip_to_balance(c);
			return;
		}
		msg = take(c)->s;
	}
	expect(c, PnRparen, "')'");
	expect(c, PnSemi, "';'");
	if (!eval_const(c, cond, &v))
		error_at(c, sp, "static_assert expression is not a constant");
	else if (v == 0) {
		if (msg && msg[0])
			error_at(c, sp, "static_assert failed: \"%s\"", msg);
		else
			error_at(c, sp, "static_assert failed");
	}
}

// Placeholder type for nested declarator parsing passes.
static Type*
dummy_type(Compiler* c) {
	return type_new(c, TyInt);
}

/* ---- types / declarators ---- */

// Parse a struct or union definition and lay out its fields.
// outer_storage StStatic marks a package-private type (and its tag).
static Type*
parse_struct(Compiler* c, int kind, int outer_storage) {
	char* tag;
	Type* t;
	Field *f, **tail;
	Type *ft, *base;
	char* fname;
	int storage, saw;
	Span sp;

	tag = NULL;
	sp = peek(c)->span;
	while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
		;
	if (peek(c)->kind == TkIdent) {
		tag = take(c)->s;
	}
	while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
		;
	t = type_struct(c, kind, tag, sp, outer_storage == StStatic ? StStatic : StNone);
	if (!eat(c, PnLbrace))
		return t;
	if (t->complete && t->fields) {
		error_at(c, sp, "redefinition of %s", tag ? tag : "struct");
	}
	tail = &t->fields;
	while (!at(c, PnRbrace) && peek(c)->kind != TkEof) {
		int pos_member, errors;
		Span member_sp;

		if (at(c, PnSemi)) {
			take(c);
			continue;
		}
		pos_member = c->lex.pos;
		member_sp = peek(c)->span;
		storage = StNone;
		saw = 0;
		errors = c->diag.error_count;
		base = parse_declspec(c, &storage, &saw);
		if (!saw && user_source(c, member_sp)) {
			if (c->diag.error_count == errors)
				error_missing_decl_type(c);
			while (!at(c, PnSemi) && !at(c, PnRbrace) && peek(c)->kind != TkEof)
				take(c);
			eat(c, PnSemi);
			continue;
		}
		if (!saw)
			base = c->types.type_int;
		fname = NULL;
		if (at(c, PnColon))
			ft = base;
		else
			ft = parse_declarator(c, base, &fname, 1);
		/* Bit-fields: headers only. Width is accepted; layout still uses base size. */
		if (eat(c, PnColon)) {
			Node* w;

			if (user_source(c, peek(c)->span))
				error_tok(c, peek(c), "bit-fields are for headers only");
			w = parse_cond(c);
			(void)w;
		}
		for (;;) {
			f = xmalloc(sizeof(*f));
			f->name = fname ? xstrdup(fname) : NULL;
			f->type = ft;
			f->pkg_private = 0;
			if (storage == StStatic) {
				if (!is_ptr(ft))
					error_at(c, sp,
						 "static struct fields must be pointers (package-private handles)");
				else
					f->pkg_private = 1;
			}
			*tail = f;
			tail = &f->next;
			if (!eat(c, PnComma))
				break;
			if (user_source(c, peek(c)->span)) {
				error_tok(c, peek(c), "%%C requires one variable declaration per line");
				while (!at(c, PnSemi) && !at(c, PnRbrace) && peek(c)->kind != TkEof)
					take(c);
				break;
			}
			fname = NULL;
			ft = parse_declarator(c, base, &fname, 1);
			if (eat(c, PnColon)) {
				Node* w;

				w = parse_cond(c);
				(void)w;
			}
		}
		if (!eat(c, PnSemi)) {
			error_tok(c, peek(c), "expected ';'");
			/* Force progress when declspec/declarator consumed nothing (e.g. `123;`). */
			while (!at(c, PnSemi) && !at(c, PnRbrace) && peek(c)->kind != TkEof)
				take(c);
			if (at(c, PnSemi))
				take(c);
			else if (c->lex.pos == pos_member && peek(c)->kind != TkEof)
				take(c);
		}
		if (c->diag.fatal)
			break;
	}
	expect(c, PnRbrace, "'}'");
	t->complete = 1;
	if (tag && c->paths.infile &&
	    (c->opt.iface_import || user_source(c, sp))) {
		char root[1024];

		pkg_file_root(c->paths.infile, root, sizeof(root));
		t->pkg_root = xstrdup(root);
	}
	type_layout(c, t);
	if (kind == TyUnion && user_source(c, sp)) {
		Field* uf;
		int saw_ptr, saw_other;

		saw_ptr = 0;
		saw_other = 0;
		for (uf = t->fields; uf; uf = uf->next) {
			if (uf->type == NULL)
				continue;
			/* Struct/union overlays can recreate pointer↔primitive punning
			 * at field offsets; ban in .mc (headers/FFI keep SDL-style unions). */
			if (is_aggr(uf->type)) {
				error_at(c, sp,
					 "union must not contain struct or union members in %%C user code (allowed in headers)");
				break;
			}
			if (is_ptr(uf->type))
				saw_ptr = 1;
			else
				saw_other = 1;
		}
		if (saw_ptr && saw_other)
			error_at(c, sp,
				 "union must not mix pointers with non-pointer members in %%C user code (allowed in headers)");
	}
	return t;
}

/* Apply C23 fixed underlying type to a tagged enum (size/sign/base). */
static void
enum_set_underlying(Type* et, Type* under) {
	if (et == NULL)
		return;
	if (under == NULL) {
		et->base = NULL;
		et->size = 4;
		et->align = 4;
		et->is_unsigned = 0;
		return;
	}
	et->base = under;
	et->size = under->size > 0 ? under->size : 4;
	et->align = under->align > 0 ? under->align : et->size;
	et->is_unsigned = under->is_unsigned;
}

/*
 * C23 `enum … : integer-type`. Returns NULL if no colon.
 * Anonymous enumerators use this type directly; tagged enums store it on et->base.
 */
static Type*
parse_enum_underlying(Compiler* c) {
	Type* t;
	Span sp;

	if (!eat(c, PnColon))
		return NULL;
	sp = peek(c)->span;
	/* An unknown name is not a declspec: parse_typename would take it as a declarator. */
	t = NULL;
	if (is_typename(c))
		t = parse_typename(c);
	else if (peek(c)->kind == TkIdent)
		take(c); /* skip it so only the type error is reported */
	if (t == NULL || is_error(t) || !is_int(t) || t->kind == TyEnum) {
		if (user_source(c, sp))
			error_at(c, sp, "enum underlying type must be an integer type");
		return c->types.type_int;
	}
	return t;
}

// Parse an enum tag and its enumerator list.
// outer_storage StStatic marks package-private enumerators (and tag, if any).
static Type*
parse_enum(Compiler* c, int outer_storage) {
	char* tag;
	char* enm;
	Type* et;
	Type* under;
	Type* con_ty;
	int64_t val;
	Symbol* s;
	Symbol* cons[64];
	Node* n;
	Span sp;
	Span vsp;
	int estorage, ncons, i;
	char* doc;

	sp = peek(c)->span;
	tag = NULL;
	under = NULL;
	et = c->types.type_int;
	estorage = outer_storage == StStatic ? StStatic : StNone;
	ncons = 0;
	if (peek(c)->kind == TkIdent)
		tag = take(c)->s;
	under = parse_enum_underlying(c);
	if (tag) {
		et = type_struct(c, TyEnum, tag, sp, estorage);
		if (under) {
			if (et->base && !type_eq(et->base, under) && user_source(c, sp))
				error_at(c, sp,
					 "enum underlying type conflicts with prior declaration");
			enum_set_underlying(et, under);
		} else if (et->base == NULL && !et->complete) {
			/* Keep incomplete forward decl defaults until a body or : type. */
			enum_set_underlying(et, NULL);
		}
	}
	if (!eat(c, PnLbrace))
		return et;
	/* Anonymous: constants are the underlying integer (default int). */
	con_ty = tag ? et : (under ? under : c->types.type_int);
	val = 0;
	while (!at(c, PnRbrace) && peek(c)->kind != TkEof) {
		if (peek(c)->kind != TkIdent) {
			error_tok(c, peek(c), "expected enumerator");
			break;
		}
		enm = take(c)->s;
		vsp = peek(c)->span;
		if (eat(c, PnEq)) {
			vsp = peek(c)->span;
			n = parse_cond(c);
			n = type_expr(c, n);
			if (!eval_const(c, n, &val))
				error_tok(c, peek(c), "enumerator is not a constant");
		}
		if (under && !int_lit_fits_type(under, val) && user_source(c, vsp))
			error_at(c, vsp, "enumerator value does not fit in underlying type");
		s = symbol_define(c, enm, SkEnumCon, con_ty, estorage, peek(c)->span);
		s->int_val = val;
		if (ncons < (int)(sizeof(cons) / sizeof(cons[0])))
			cons[ncons++] = s;
		if (val < INT64_MAX)
			val++;
		if (!eat(c, PnComma))
			break;
	}
	expect(c, PnRbrace, "'}'");
	if (tag) {
		et->complete = 1;
		if (et->base == NULL)
			enum_set_underlying(et, under);
		et->laid_out = 1;
		if (estorage == StStatic)
			et->pkg_private = 1;
		return et;
	}
	/*
	 * Anonymous enum: a comment above `enum { … }` attaches to each
	 * enumerator (same text).
	 */
	if (parse_decl_doc && *parse_decl_doc && estorage != StStatic && ncons > 0) {
		doc = *parse_decl_doc;
		*parse_decl_doc = NULL;
		for (i = 0; i < ncons; i++) {
			if (cons[i]->doc && cons[i]->doc[0])
				continue;
			cons[i]->doc = xstrdup(doc);
		}
		free(doc);
	}
	/* Anonymous enum: return the constant type (int or fixed underlying). */
	return con_ty;
}

// Consume a C-only keyword in user code and diagnose (headers may use it).
static int
eat_c_reject_kw(Compiler* c, int kw, const char* name) {
	Tok* t;

	if (!atkw(c, kw))
		return 0;
	t = peek(c);
	take(c);
	if (user_source(c, t->span))
		error_at(c, t->span, "%s is not used in %%C (allowed in headers)", name);
	return 1;
}

// Skip a balanced (...) group (used for __declspec(...) / __attribute__((...))).
static void
skip_paren_group(Compiler* c) {
	int depth;

	if (!eat(c, PnLparen))
		return;
	depth = 1;
	while (depth > 0 && peek(c)->kind != TkEof) {
		if (at(c, PnLparen)) {
			take(c);
			depth++;
		} else if (at(c, PnRparen)) {
			take(c);
			depth--;
		} else
			take(c);
	}
}

// True for MSVC/GCC vendor keywords (__declspec, __stdcall, …) skipped in decls.
static int
is_vendor_attr_ident(const char* s) {
	static const char* names[] = {
	    "__attribute__",
	    "__declspec",
	    "__pragma",
	    "_Pragma",
	    "__asm",
	    "__asm__",
	    "asm",
	    "__stdcall",
	    "__cdecl",
	    "__fastcall",
	    "__thiscall",
	    "__vectorcall",
	    "__unaligned",
	    "__forceinline",
	    "__inline",
	    "__w64",
	    "__ptr32",
	    "__ptr64",
	    "__sptr",
	    "__uptr",
	    "__clrcall",
	    "__noop",
	    "near",
	    "far",
	    "huge",
	    "_near",
	    "_far",
	    "_huge",
	    "__near",
	    "__far",
	    "__huge",
	    NULL,
	};
	int i;

	if (s == NULL)
		return 0;
	for (i = 0; names[i]; i++)
		if (strcmp(s, names[i]) == 0)
			return 1;
	return 0;
}

/*
 * Swallow MSVC/GNU calling-convention and attribute keywords in headers.
 * In user .mc sources they are rejected (headers only).
 */
static int
eat_vendor_attr(Compiler* c) {
	Tok* t;
	const char* name;

	t = peek(c);
	if (t->kind != TkIdent || !is_vendor_attr_ident(t->s))
		return 0;
	name = t->s;
	if (user_source(c, t->span))
		error_at(c, t->span, "%s is for headers only", name);
	take(c);
	if (strcmp(name, "__attribute__") == 0 || strcmp(name, "__declspec") == 0 ||
	    strcmp(name, "__pragma") == 0 || strcmp(name, "_Pragma") == 0 ||
	    strcmp(name, "__noop") == 0 || strcmp(name, "__asm") == 0 ||
	    strcmp(name, "__asm__") == 0 || strcmp(name, "asm") == 0)
		skip_paren_group(c);
	return 1;
}

// True when the next tokens begin a C23 [[ attribute-specifier.
static int
at_attr_specifier(Compiler* c) {
	Tok *t, *n;

	t = peek(c);
	n = peekn(c, 1);
	return t->kind == TkPunct && t->punct == PnLbrack && n->kind == TkPunct &&
	       n->punct == PnLbrack;
}

/*
 * Consume one [[ attribute-list ]] specifier. Known attributes OR into *flags
 * (when non-NULL). [[unsequenced]] / [[reproducible]] and scoped names (gnu::…)
 * are ignored. Unknown unscoped names are an error in .mc; headers keep C23
 * ignore. Returns 1 if a specifier was consumed.
 */
static int
eat_attr_specifier(Compiler* c, unsigned* flags) {
	Tok* t;

	if (!at_attr_specifier(c))
		return 0;
	take(c); /* [ */
	take(c); /* [ */
	while (peek(c)->kind != TkEof) {
		if (at(c, PnRbrack) && peekn(c, 1)->kind == TkPunct &&
		    peekn(c, 1)->punct == PnRbrack)
			break;
		if (eat(c, PnComma))
			continue;
		t = peek(c);
		if (t->kind == TkIdent) {
			const char* a;
			const char* ns;
			Span asp;

			ns = NULL;
			asp = t->span;
			a = take(c)->s;
			if (at(c, PnColon) && peekn(c, 1)->kind == TkPunct &&
			    peekn(c, 1)->punct == PnColon) {
				take(c);
				take(c);
				ns = a;
				if (peek(c)->kind != TkIdent)
					error_tok(c, peek(c), "expected attribute name after '::'");
				else {
					asp = peek(c)->span;
					a = take(c)->s;
				}
			}
			/* Scoped attributes (gnu::…) are ignored; only unscoped apply. */
			if (ns == NULL && a != NULL) {
				if (strcmp(a, "fallthrough") == 0) {
					if (flags != NULL)
						*flags |= AtFallthrough;
				} else if (strcmp(a, "maybe_unused") == 0) {
					if (flags != NULL)
						*flags |= AtMaybeUnused;
				} else if (strcmp(a, "nodiscard") == 0) {
					if (flags != NULL)
						*flags |= AtNodiscard;
				} else if (strcmp(a, "retains") == 0) {
					if (flags != NULL)
						*flags |= AtRetains;
				} else if (strcmp(a, "releases") == 0) {
					if (eat(c, PnQuestion)) {
						if (user_source(c, asp))
							error_at(c, asp, "unknown attribute 'releases?'");
					} else if (flags != NULL)
						*flags |= AtReleases;
				} else if (strcmp(a, "provides") == 0) {
					if (flags != NULL)
						*flags |= AtProvides;
				} else if (strcmp(a, "deprecated") == 0) {
					if (flags != NULL)
						*flags |= AtDeprecated;
					if (at(c, PnLparen)) {
						Tok* msg;

						take(c); /* ( */
						msg = peek(c);
						if (msg->kind == TkString && msg->s) {
							free(pending_deprecated_msg);
							pending_deprecated_msg = xstrdup(msg->s);
							take(c);
						}
						while (!at(c, PnRparen) && peek(c)->kind != TkEof)
							take(c);
						eat(c, PnRparen);
					}
					continue;
				} else if (strcmp(a, "format") == 0) {
					if (flags != NULL)
						*flags |= AtFormat;
					if (at(c, PnLparen)) {
						Tok* style;
						Tok* idx;

						take(c); /* ( */
						style = peek(c);
						pending_format_kind = 0;
						pending_format_idx = 0;
						if (style->kind == TkIdent && style->s) {
							if (strcmp(style->s, "printf") == 0)
								pending_format_kind = 1;
							else if (strcmp(style->s, "scanf") == 0)
								pending_format_kind = 2;
							else
								error_tok(c, style,
									  "[[format]] style must be printf or scanf");
							take(c);
						} else
							error_tok(c, style,
								  "expected printf or scanf in [[format]]");
						if (!eat(c, PnComma))
							error_tok(c, peek(c),
								  "expected ',' in [[format]]");
						idx = peek(c);
						if (idx->kind == TkNumber && idx->int_val >= 1 &&
						    idx->int_val <= 255) {
							pending_format_idx = (int)idx->int_val;
							take(c);
						} else {
							error_tok(c, idx,
								  "[[format]] expects a 1-based parameter index");
							pending_format_kind = 0;
							pending_format_idx = 0;
						}
						while (!at(c, PnRparen) && peek(c)->kind != TkEof)
							take(c);
						eat(c, PnRparen);
					} else
						error_tok(c, peek(c),
							  "[[format]] requires (printf|scanf, N)");
					continue;
				} else if (strcmp(a, "unsequenced") == 0 ||
					   strcmp(a, "reproducible") == 0) {
					/* Recognized C23 attrs; no effect in modc. */
				} else if (user_source(c, asp))
					error_at(c, asp, "unknown attribute '%s'", a);
			}
			if (at(c, PnLparen))
				skip_paren_group(c);
			continue;
		}
		/* Skip unexpected tokens inside [[...]] rather than looping forever. */
		take(c);
	}
	expect(c, PnRbrack, "']'");
	expect(c, PnRbrack, "']'");
	return 1;
}

// Consume a sequence of [[...]] attribute-specifiers; return combined flags.
static unsigned
parse_attr_seq(Compiler* c) {
	unsigned flags;

	flags = 0;
	while (eat_attr_specifier(c, &flags))
		;
	return flags;
}

// Apply declaration attributes to a symbol (OR onto existing flags).
static void
apply_decl_attrs(Compiler* c, Symbol* s, unsigned flags) {
	if (s == NULL) {
		free(pending_deprecated_msg);
		pending_deprecated_msg = NULL;
		pending_format_kind = 0;
		pending_format_idx = 0;
		return;
	}
	if ((flags & AtMaybeUnused) && s->kind == SkVar)
		s->maybe_unused = 1;
	if ((flags & AtNodiscard) && s->kind == SkFunc)
		s->nodiscard = 1;
	if ((flags & AtDeprecated) && (s->kind == SkFunc || s->kind == SkVar)) {
		s->deprecated = 1;
		if (pending_deprecated_msg) {
			free(s->deprecated_msg);
			s->deprecated_msg = pending_deprecated_msg;
			pending_deprecated_msg = NULL;
		}
	} else {
		free(pending_deprecated_msg);
		pending_deprecated_msg = NULL;
	}
	if ((flags & AtProvides) && s->kind == SkFunc) {
		Type* ret;

		s->provides = 1;
		if (s->type && is_func(s->type)) {
			s->type->provides = 1;
			ret = s->type->base;
			if (ret && is_tuple(ret))
				error_at(c, s->span,
					 "[[provides]] on a tuple return is ambiguous; mark elements "
					 "(e.g. ([[provides]] T, bool))");
			else if (ret && !(is_ptr(ret) || is_ranged(ret) || is_aggr(ret)))
				error_at(c, s->span,
					 "[[provides]] requires a pointer, T[..], or aggregate return");
		}
	}
	if ((flags & AtFormat) && s->kind == SkFunc) {
		if (s->type && is_func(s->type) && pending_format_kind && pending_format_idx >= 1) {
			if (pending_format_idx > s->type->params_len)
				error_at(c, s->span,
					 "[[format]] parameter index %d out of range for '%s'",
					 pending_format_idx, s->name ? s->name : "");
			else {
				s->type->format_kind = pending_format_kind;
				s->type->format_arg = pending_format_idx - 1;
			}
		}
	}
	pending_format_kind = 0;
	pending_format_idx = 0;
}

// Parse declaration specifiers: storage, qualifiers, and base type.
static Type*
parse_declspec(Compiler* c, int* storage, int* saw_type) {
	int nlong, nshort, nsigned, nunsigned, nint, nchar, nvoid, nfloat, ndouble, nbool;
	Type* t;
	Symbol* s;
	Span signed_sp, unsigned_sp, long_sp;

	pending_pointee_const = 0;
	pending_poly = 0;
	*storage = StNone;
	*saw_type = 0;
	nlong = nshort = nsigned = nunsigned = 0;
	nint = nchar = nvoid = nfloat = ndouble = nbool = 0;
	signed_sp.file = NULL;
	unsigned_sp.file = NULL;
	long_sp.file = NULL;
	t = NULL;
	for (;;) {
		if (eat_vendor_attr(c))
			continue;
		if (eat_attr_specifier(c, &pending_decl_attrs))
			continue;
		if (eatkw(c, KwTypedef)) {
			*storage = StTypedef;
			continue;
		}
		if (eatkw(c, KwExtern)) {
			if (*storage == StNone)
				*storage = StExtern;
			continue;
		}
		if (eatkw(c, KwStatic)) {
			if (*storage == StNone)
				*storage = StStatic;
			continue;
		}
		if (eatkw(c, KwAuto))
			error_tok(c, peek(c), "auto is only for initialized locals (auto x = expr)");
		if (atkw(c, KwConst)) {
			take(c);
			if (eat(c, PnQuestion))
				pending_poly = 1;
			else
				pending_pointee_const = 1;
			continue;
		}
		if (eat_c_reject_kw(c, KwRegister, "register") || eat_c_reject_kw(c, KwInline, "inline") || eat_c_reject_kw(c, KwVolatile, "volatile") || eat_c_reject_kw(c, KwRestrict, "restrict"))
			continue;
		if (eatkw(c, KwVoid)) {
			nvoid++;
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwChar)) {
			nchar++;
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwShort)) {
			nshort++;
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwInt)) {
			nint++;
			*saw_type = 1;
			continue;
		}
		if (atkw(c, KwLong)) {
			if (long_sp.file == NULL)
				long_sp = peek(c)->span;
			take(c);
			nlong++;
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwFloat)) {
			nfloat++;
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwDouble)) {
			ndouble++;
			*saw_type = 1;
			continue;
		}
		if (atkw(c, KwSigned)) {
			if (signed_sp.file == NULL)
				signed_sp = peek(c)->span;
			take(c);
			nsigned++;
			*saw_type = 1;
			continue;
		}
		if (atkw(c, KwUnsigned)) {
			if (unsigned_sp.file == NULL)
				unsigned_sp = peek(c)->span;
			take(c);
			nunsigned++;
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwBool)) {
			nbool++;
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwStruct)) {
			t = parse_struct(c, TyStruct, *storage);
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwUnion)) {
			t = parse_struct(c, TyUnion, *storage);
			*saw_type = 1;
			continue;
		}
		if (eatkw(c, KwEnum)) {
			t = parse_enum(c, *storage);
			*saw_type = 1;
			continue;
		}
		if (peek(c)->kind == TkIdent && peek(c)->s && strcmp(peek(c)->s, "Slice") == 0) {
			Span sp;

			sp = peek(c)->span;
			take(c);
			error_at(c, sp, "'Slice' is not a type");
			*saw_type = 1;
			continue;
		}
		/* MSVC __intN types (Windows SDK / CRT headers). */
		if (peek(c)->kind == TkIdent && peek(c)->s && peek(c)->s[0] == '_') {
			Type* it = ms_int_type(c, peek(c)->s);
			if (it) {
				take(c);
				t = it;
				*saw_type = 1;
				continue;
			}
		}
		if (peek(c)->kind == TkIdent && t == NULL && nvoid + nchar + nint + nlong + nshort + nfloat + ndouble + nbool + nsigned + nunsigned == 0) {
			s = symbol_lookup(c, peek(c)->s);
			if (s && (s->kind == SkTypedef || s->kind == SkTag)) {
				t = s->type;
				*saw_type = 1;
				take(c);
				continue;
			}
			if (s && s->kind != SkTag && s->kind != SkTypedef) {
				error_tok(c, peek(c), "%s is not a type", peek(c)->s);
				take(c);
				continue;
			}
		}
		break;
	}
	if (t)
		return t;
	if (nvoid)
		return c->types.type_void;
	if (nbool)
		return c->types.type_bool;
	if (nfloat)
		return c->types.type_float;
	if (ndouble)
		return c->types.type_double;
	if (nchar) {
		if (nsigned && user_source(c, signed_sp.file ? signed_sp : peek(c)->span))
			error_at(c, signed_sp.file ? signed_sp : peek(c)->span,
				 "%%C char is unsigned; signed char is not allowed");
		if (nunsigned && user_source(c, unsigned_sp.file ? unsigned_sp : peek(c)->span))
			error_at(c, unsigned_sp.file ? unsigned_sp : peek(c)->span,
				 "%%C char is already unsigned; use char, not unsigned char");
		/* Header `unsigned char` maps to %C char. */
		return c->types.type_char;
	}
	if (nshort)
		return nunsigned ? c->types.type_ushort : c->types.type_short;
	if (nlong >= 2) {
		/* long long — fixed 64-bit; headers / .pkg.mc ifaces (stdint / size_t). */
		if (!c->opt.iface_import &&
		    user_source(c, long_sp.file ? long_sp : peek(c)->span))
			error_at(c, long_sp.file ? long_sp : peek(c)->span,
				 "long long is not used in %%C; use int64_t");
		return nunsigned ? c->types.type_ullong : c->types.type_llong;
	}
	if (nlong == 1) {
		/* Host ABI long — headers / .pkg.mc ifaces (Win32 LLP64 vs Unix LP64). */
		if (!c->opt.iface_import &&
		    user_source(c, long_sp.file ? long_sp : peek(c)->span))
			error_at(c, long_sp.file ? long_sp : peek(c)->span,
				 "long is for headers; use int64_t");
		return nunsigned ? c->types.type_ulong : c->types.type_long;
	}
	if (nunsigned)
		return c->types.type_uint;
	if (nint || nsigned || *saw_type)
		return c->types.type_int;
	return c->types.type_int;
}

// True when '(' begins a nested declarator like (*fp)(int), not a param list.
static int
looks_nested(Compiler* c) {
	Tok* n;

	if (!at(c, PnLparen))
		return 0;
	n = peekn(c, 1);
	if (n->kind == TkPunct && n->punct == PnRparen)
		return 0;
	if (n->kind == TkPunct && (n->punct == PnStar || n->punct == PnLparen))
		return 1;
	if (n->kind == TkIdent && !is_typename_tok(c, n))
		return 1;
	return 0;
}

static Type* parse_suffix(Compiler* c, Type* base);
static Type* parse_pointers(Compiler* c, Type* base);

// Parse a function parameter list and build a function type.
static Type*
parse_param_list(Compiler* c, Type* ret) {
	Type *params[MaxParams], *ty, *base;
	char *names[MaxParams], *nm;
	char was_arr[MaxParams];
	char maybe_unused[MaxParams];
	char retains[MaxParams];
	char consumes[MaxParams];
	int64_t fixed_len[MaxParams];
	int n, va, storage, saw, i, too_many;
	unsigned pattrs;

	n = 0;
	va = 0;
	too_many = 0;
	if (atkw(c, KwVoid) && peekn(c, 1)->kind == TkPunct && peekn(c, 1)->punct == PnRparen) {
		Span sp;

		sp = peek(c)->span;
		take(c);
		if (user_source(c, sp))
			error_at(c, sp, "%%C uses () for an empty parameter list; remove void");
		return type_func(c, ret, NULL, 0, 0);
	}
	if (at(c, PnRparen))
		return type_func(c, ret, NULL, 0, 0);
	while (!at(c, PnRparen) && peek(c)->kind != TkEof) {
		Span psp;

		if (at(c, PnEllipsis)) {
			take(c);
			va = 1;
			break;
		}
		pattrs = parse_attr_seq(c);
		storage = StNone;
		saw = 0;
		psp = peek(c)->span;
		base = parse_declspec(c, &storage, &saw);
		if (!saw) {
			if (user_source(c, psp))
				error_at(c, psp,
					 "parameter must have a type; %%C does not allow untyped parameters");
			base = c->types.type_int;
		}
		nm = NULL;
		ty = parse_declarator(c, base, &nm, 1);
		if (n < MaxParams) {
			was_arr[n] = 0;
			fixed_len[n] = -1;
			maybe_unused[n] = (char)!!(pattrs & AtMaybeUnused);
			retains[n] = (char)!!(pattrs & AtRetains);
			consumes[n] = (char)!!(pattrs & AtReleases);
			if (is_ranged(ty)) {
				/* ranged array parameter: pass by value */
			} else if (is_array(ty)) {
				int arr_ro = ty->is_readonly;
				int arr_poly = ty->is_poly;

				was_arr[n] = 1;
				if (user_source(c, psp) && ty->len >= 0)
					fixed_len[n] = ty->len;
				ty = type_ptr(c, ty->base);
				if (arr_ro || pending_pointee_const)
					ty->is_readonly = 1;
				if (arr_poly || pending_poly)
					ty->is_poly = 1;
				pending_pointee_const = 0;
				pending_poly = 0;
			} else if (is_func(ty))
				ty = type_ptr(c, ty);
			params[n] = ty;
			names[n] = nm;
			n++;
		} else if (!too_many) {
			error_at(c, psp, "function declarations are limited to %d parameters",
				 MaxParams);
			too_many = 1;
			pending_pointee_const = 0;
			pending_poly = 0;
		}
		if (eat(c, PnComma))
			continue;
		break;
	}
	ty = type_func(c, ret, params, n, va);
	for (i = 0; i < n; i++) {
		if (ty->param_names)
			ty->param_names[i] = names[i] ? xstrdup(names[i]) : NULL;
		if (ty->param_array)
			ty->param_array[i] = was_arr[i];
		if (ty->param_fixed_len)
			ty->param_fixed_len[i] = fixed_len[i];
		if (ty->param_maybe_unused)
			ty->param_maybe_unused[i] = maybe_unused[i];
		if (ty->param_retains)
			ty->param_retains[i] = retains[i];
		if (ty->param_releases)
			ty->param_releases[i] = consumes[i];
	}
	return ty;
}

// Parse declarator suffixes: [..], [N], ranged [..], and (params).
static Type*
parse_suffix(Compiler* c, Type* base) {
	Node* n;
	int64_t len;

	if (eat(c, PnLbrack)) {
		if (eat(c, PnDotDot)) {
			int ro, poly;

			expect(c, PnRbrack, "']'");
			ro = pending_pointee_const;
			poly = pending_poly;
			pending_pointee_const = 0;
			pending_poly = 0;
			base = type_ranged_full(c, base, ro, poly);
			base = parse_pointers(c, base);
			return parse_suffix(c, base);
		}
		if (eat(c, PnRbrack)) {
			base = parse_suffix(c, base);
			return type_array(c, base, -1);
		}
		n = parse_expr(c);
		n = type_expr(c, n);
		expect(c, PnRbrack, "']'");
		if (!eval_const(c, n, &len) || len <= 0) {
			/* Headers: C_ASSERT / SAL often need sizeof of structs we only
			 * partially layout; keep parsing with a dummy length. */
			if (user_source(c, peek(c)->span))
				error_tok(c, peek(c), "array size must be a positive constant");
			len = 1;
		}
		base = parse_suffix(c, base);
		return type_array(c, base, len);
	}
	if (eat(c, PnLparen)) {
		base = parse_param_list(c, base);
		expect(c, PnRparen, "')'");
		/* Darwin/GNU: int f(int) __asm("_f"); after the parameter list. */
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
			;
		base = parse_suffix(c, base);
		return base;
	}
	return base;
}

// Parse leading * declarators and optional pointee qualifiers.
static Type*
parse_pointers(Compiler* c, Type* base) {
	for (;;) {
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
			;
		if (!eat(c, PnStar))
			break;
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL) ||
		       eat_c_reject_kw(c, KwConst, "const") ||
		       eat_c_reject_kw(c, KwVolatile, "volatile") ||
		       eat_c_reject_kw(c, KwRestrict, "restrict"))
			;
		base = type_ptr(c, base);
		if (pending_pointee_const || pending_poly) {
			if (pending_pointee_const)
				base->is_readonly = 1;
			if (pending_poly)
				base->is_poly = 1;
			pending_pointee_const = 0;
			pending_poly = 0;
		}
	}
	return base;
}

/*
 * Leftover declspec const/const? after * / [..] were applied — object const on
 * scalars/arrays. Always clears pending so it cannot leak to the next declarator.
 */
static Type*
finish_decl_quals(Compiler* c, Type* ty) {
	int ro = pending_pointee_const;
	int poly = pending_poly;

	pending_pointee_const = 0;
	pending_poly = 0;
	if (!ro && !poly)
		return ty;
	if (ty == NULL || is_ptr(ty) || is_ranged(ty))
		return ty;
	return type_with_object_const(c, ty, ro, poly);
}

// Parse a declarator after declspecs: *, name, nested (…), then [] / ().
static Type*
parse_declarator(Compiler* c, Type* base, char** name, int abstract) {
	Type* ty;
	int save, end;

	*name = NULL;
	base = parse_pointers(c, base);
	while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
		;
	if (looks_nested(c)) {
		save = c->lex.pos;
		take(c); /* skip '(' */
		{
			char* dummy = NULL;
			int save_pc = pending_pointee_const;
			int save_poly = pending_poly;

			parse_declarator(c, dummy_type(c), &dummy, 1);
			pending_pointee_const = save_pc;
			pending_poly = save_poly;
		}
		expect(c, PnRparen, "')'");
		ty = parse_suffix(c, base);
		end = c->lex.pos;
		c->lex.pos = save;
		take(c);
		ty = parse_declarator(c, ty, name, abstract);
		expect(c, PnRparen, "')'");
		c->lex.pos = end;
		return ty;
	}
	if (peek(c)->kind != TkIdent && at(c, PnLbrack)) {
		ty = parse_suffix(c, base);
		if (peek(c)->kind == TkIdent)
			*name = take(c)->s;
		else if (!abstract)
			error_tok(c, peek(c), "expected identifier");
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
			;
		return finish_decl_quals(c, parse_suffix(c, ty));
	}
	if (peek(c)->kind == TkIdent) {
		*name = take(c)->s;
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
			;
	} else if (!abstract)
		error_tok(c, peek(c), "expected identifier");
	return finish_decl_quals(c, parse_suffix(c, base));
}

// Parse a typename for casts and sizeof (abstract declarator).
static Type*
parse_typename(Compiler* c) {
	int storage, saw;
	Type* base;
	char* name;

	storage = StNone;
	saw = 0;
	base = parse_declspec(c, &storage, &saw);
	name = NULL;
	return parse_declarator(c, base, &name, 1);
}

// Probe whether '(' begins a tuple type (multi-type parenthesized list).
static int
peek_tuple_type(Compiler* c) {
	int save, r, n, save_pc, save_poly;
	int storage, saw;
	Type *base, *ty;
	char* dummy;

	if (!at(c, PnLparen))
		return 0;
	save = c->lex.pos;
	save_pc = pending_pointee_const;
	save_poly = pending_poly;
	take(c);
	n = 0;
	r = 0;
	while (!at(c, PnRparen) && peek(c)->kind != TkEof) {
		storage = StNone;
		saw = 0;
		(void)parse_attr_seq(c);
		if (!is_typename(c) && !atkw(c, KwVoid)) {
			c->lex.pos = save;
			pending_pointee_const = save_pc;
			pending_poly = save_poly;
			return 0;
		}
		base = parse_declspec(c, &storage, &saw);
		if (!saw) {
			c->lex.pos = save;
			pending_pointee_const = save_pc;
			pending_poly = save_poly;
			return 0;
		}
		dummy = NULL;
		ty = parse_declarator(c, base, &dummy, 1);
		(void)ty;
		if (peek(c)->kind == TkIdent) {
			c->lex.pos = save;
			pending_pointee_const = save_pc;
			pending_poly = save_poly;
			return 0;
		}
		n++;
		if (eat(c, PnComma))
			continue;
		break;
	}
	if (!at(c, PnRparen) || n == 0) {
		c->lex.pos = save;
		pending_pointee_const = save_pc;
		pending_poly = save_poly;
		return 0;
	}
	take(c);
	r = peek(c)->kind == TkIdent || at(c, PnLparen);
	c->lex.pos = save;
	pending_pointee_const = save_pc;
	pending_poly = save_poly;
	return r;
}

/* True for T[..], T[..]*, or named struct/union T*. */
static int
method_receiver_type_ok(Type* ty) {
	if (ty == NULL)
		return 0;
	if (is_ranged(ty))
		return 1;
	if (!is_ptr(ty) || ty->base == NULL)
		return 0;
	if (is_ranged(ty->base))
		return 1;
	return is_aggr(ty->base) && !is_ranged(ty->base) && ty->base->tag != NULL;
}

// Parse receiver type T, T*, T[..], or T[..]* without consuming the receiver name.
static Type*
parse_receiver_type(Compiler* c) {
	int storage, saw, ro, poly;
	Type* ty;

	storage = StNone;
	saw = 0;
	ty = parse_declspec(c, &storage, &saw);
	if (!saw)
		error_tok(c, peek(c), "expected receiver type");
	ty = parse_pointers(c, ty);
	/* Optional [..] then more pointers: char[..] / char[..]*. */
	if (eat(c, PnLbrack)) {
		if (!eat(c, PnDotDot)) {
			error_tok(c, peek(c), "method receiver arrays must be T[..]");
			skip_to_balance(c);
			return ty;
		}
		expect(c, PnRbrack, "']'");
		ro = pending_pointee_const;
		poly = pending_poly;
		pending_pointee_const = 0;
		pending_poly = 0;
		ty = type_ranged_full(c, ty, ro, poly);
		ty = parse_pointers(c, ty);
	}
	return ty;
}

// True when '(' begins (T *recv).method or (T[..] recv).method, not a tuple return.
static int
peek_method_receiver(Compiler* c) {
	int save, save_pc, save_poly;
	Type* ty;

	if (!at(c, PnLparen))
		return 0;
	if (peek_tuple_type(c))
		return 0;
	save = c->lex.pos;
	save_pc = pending_pointee_const;
	save_poly = pending_poly;
	take(c);
	while (eat_attr_specifier(c, NULL))
		;
	if (!is_typename(c) && !atkw(c, KwStruct) && !atkw(c, KwUnion) && !atkw(c, KwEnum)) {
		c->lex.pos = save;
		pending_pointee_const = save_pc;
		pending_poly = save_poly;
		return 0;
	}
	ty = parse_receiver_type(c);
	if (!method_receiver_type_ok(ty)) {
		c->lex.pos = save;
		pending_pointee_const = save_pc;
		pending_poly = save_poly;
		return 0;
	}
	if (peek(c)->kind != TkIdent) {
		c->lex.pos = save;
		pending_pointee_const = save_pc;
		pending_poly = save_poly;
		return 0;
	}
	take(c);
	if (!at(c, PnRparen)) {
		c->lex.pos = save;
		pending_pointee_const = save_pc;
		pending_poly = save_poly;
		return 0;
	}
	take(c);
	if (!at(c, PnDot)) {
		c->lex.pos = save;
		pending_pointee_const = save_pc;
		pending_poly = save_poly;
		return 0;
	}
	take(c);
	if (peek(c)->kind != TkIdent) {
		c->lex.pos = save;
		pending_pointee_const = save_pc;
		pending_poly = save_poly;
		return 0;
	}
	c->lex.pos = save;
	pending_pointee_const = save_pc;
	pending_poly = save_poly;
	return 1;
}

// Skip * and [..]/[N]/[] prefixes that may precede a method receiver.
static void
skip_method_ret_prefix(Compiler* c) {
	int depth;

	for (;;) {
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
			;
		while (at(c, PnStar)) {
			take(c);
			while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL) ||
		       eat_c_reject_kw(c, KwConst, "const") ||
			       eat_c_reject_kw(c, KwVolatile, "volatile") ||
			       eat_c_reject_kw(c, KwRestrict, "restrict"))
				;
		}
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
			;
		if (!at(c, PnLbrack))
			return;
		take(c); /* [ */
		if (eat(c, PnDotDot)) {
			if (!eat(c, PnRbrack))
				return;
			continue;
		}
		if (eat(c, PnRbrack))
			continue;
		depth = 1;
		while (depth > 0 && peek(c)->kind != TkEof) {
			if (at(c, PnLbrack))
				depth++;
			else if (at(c, PnRbrack))
				depth--;
			take(c);
		}
	}
}

// Apply * and [..]/[N]/[] that precede (T *recv).method.
static Type*
parse_method_ret_prefix(Compiler* c, Type* base) {
	Node* n;
	int64_t len;

	for (;;) {
		base = parse_pointers(c, base);
		while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
			;
		if (!eat(c, PnLbrack))
			return base;
		if (eat(c, PnDotDot)) {
			int ro, poly;

			expect(c, PnRbrack, "']'");
			ro = pending_pointee_const;
			poly = pending_poly;
			pending_pointee_const = 0;
			pending_poly = 0;
			base = type_ranged_full(c, base, ro, poly);
			continue;
		}
		if (eat(c, PnRbrack)) {
			base = type_array(c, base, -1);
			continue;
		}
		n = parse_expr(c);
		n = type_expr(c, n);
		expect(c, PnRbrack, "']'");
		if (!eval_const(c, n, &len) || len <= 0) {
			if (user_source(c, peek(c)->span))
				error_tok(c, peek(c), "array size must be a positive constant");
			len = 1;
		}
		base = type_array(c, base, len);
	}
}

// True when the next tokens are optional * / [..] then (T *recv).method.
static int
peek_method_decl(Compiler* c) {
	int save, save_pc, save_poly, r;

	save = c->lex.pos;
	save_pc = pending_pointee_const;
	save_poly = pending_poly;
	skip_method_ret_prefix(c);
	r = peek_method_receiver(c);
	c->lex.pos = save;
	pending_pointee_const = save_pc;
	pending_poly = save_poly;
	return r;
}

// Parse (T *recv).method(params) after the return type has been read.
static Type*
parse_method_declarator(Compiler* c, Type* ret, char** name, char** recv_name, Type** recv_ty, char** recv_tag) {
	Type *ft, *fn, **params;
	char **param_names, *rname;
	const char* tag;
	int i, np;

	*recv_tag = NULL;
	expect(c, PnLparen, "'('");
	{
		unsigned recv_attrs;

		recv_attrs = parse_attr_seq(c);
		ft = parse_receiver_type(c);
		if (!method_receiver_type_ok(ft)) {
			error_tok(c, peek(c),
				  "method receiver must be T*, T[..], or T[..]* (T named struct/union or ranged)");
			help_topic(c, "methods");
		}
		*recv_ty = ft;
		*recv_tag = NULL;
		if (is_ptr(ft) && ft->base && is_aggr(ft->base) && !is_ranged(ft->base)) {
			tag = ft->base->tag;
			if (tag == NULL)
				error_tok(c, peek(c), "method receiver type needs a name");
			else
				*recv_tag = xstrdup(tag);
		}
		if (peek(c)->kind != TkIdent) {
			error_tok(c, peek(c), "expected receiver name");
			*recv_name = NULL;
			*name = NULL;
			return type_func(c, ret, NULL, 0, 0);
		}
		rname = take(c)->s;
		*recv_name = rname;
		expect(c, PnRparen, "')'");
		expect(c, PnDot, "'.'");
		if (peek(c)->kind != TkIdent) {
			error_tok(c, peek(c), "expected method name");
			*name = NULL;
			return type_func(c, ret, NULL, 0, 0);
		}
		*name = take(c)->s;
		expect(c, PnLparen, "'('");
		ft = parse_param_list(c, ret);
		expect(c, PnRparen, "')'");
		if (ft->params_len >= MaxParams)
			error_at(c, peek(c)->span,
				 "method declarations are limited to %d total parameters",
				 MaxParams);
		np = ft->params_len + 1;
		params = xmalloc((size_t)np * sizeof(Type*));
		param_names = xmalloc((size_t)np * sizeof(char*));
		params[0] = *recv_ty;
		param_names[0] = xstrdup(rname);
		for (i = 0; i < ft->params_len; i++) {
			params[i + 1] = ft->params[i];
			param_names[i + 1] = ft->param_names && ft->param_names[i]
						     ? xstrdup(ft->param_names[i])
						     : NULL;
		}
		fn = type_func(c, ret, params, np, ft->is_varargs);
		for (i = 0; i < np; i++)
			fn->param_names[i] = param_names[i];
		if (fn->param_retains)
			fn->param_retains[0] = (char)!!(recv_attrs & AtRetains);
		if (fn->param_releases)
			fn->param_releases[0] = (char)!!(recv_attrs & AtReleases);
		for (i = 0; i < ft->params_len; i++) {
			if (ft->param_array)
				fn->param_array[i + 1] = ft->param_array[i];
			if (ft->param_fixed_len)
				fn->param_fixed_len[i + 1] = ft->param_fixed_len[i];
			if (ft->param_maybe_unused && fn->param_maybe_unused)
				fn->param_maybe_unused[i + 1] = ft->param_maybe_unused[i];
			if (ft->param_retains && fn->param_retains)
				fn->param_retains[i + 1] = ft->param_retains[i];
			if (ft->param_releases && fn->param_releases)
				fn->param_releases[i + 1] = ft->param_releases[i];
		}
		free(params);
		free(param_names);
		return fn;
	}
}

// Parse a tuple type from (T1, T2, …); elements may carry [[provides]].
static Type*
parse_tuple_type(Compiler* c) {
	Type *elts[16], *base, *ty;
	char provides[16];
	int n, storage, saw;
	unsigned attrs;
	char* dummy;
	Span esp;

	expect(c, PnLparen, "'('");
	n = 0;
	while (!at(c, PnRparen) && peek(c)->kind != TkEof) {
		if (n >= 16) {
			error_tok(c, peek(c), "too many tuple elements");
			break;
		}
		esp = peek(c)->span;
		attrs = parse_attr_seq(c);
		if (attrs & ~(AtProvides))
			error_at(c, esp, "tuple elements only accept [[provides]]");
		storage = StNone;
		saw = 0;
		base = parse_declspec(c, &storage, &saw);
		if (!saw)
			base = c->types.type_int;
		dummy = NULL;
		ty = parse_declarator(c, base, &dummy, 1);
		if ((attrs & AtProvides) &&
		    !(is_ptr(ty) || is_ranged(ty) || is_aggr(ty)))
			error_at(c, esp,
				 "[[provides]] requires a pointer, T[..], or aggregate element");
		provides[n] = (char)!!(attrs & AtProvides);
		elts[n++] = ty;
		if (eat(c, PnComma))
			continue;
		break;
	}
	expect(c, PnRparen, "')'");
	return type_tuple_full(c, elts, provides, n);
}

// Parse a tuple literal (a, b, …) matching a known tuple type.
static Node*
parse_tuple_lit(Compiler* c, Type* tuple, Span sp) {
	Node* n;
	Field* f;
	int i;

	n = node(NdTupleLit, sp);
	n->type = tuple;
	expect(c, PnLparen, "'('");
	for (f = tuple ? tuple->fields : NULL, i = 0; f; f = f->next, i++) {
		if (i > 0)
			expect(c, PnComma, "','");
		node_add(n, type_expr(c, parse_assign(c)));
	}
	expect(c, PnRparen, "')'");
	return type_expr(c, n);
}

typedef struct {
	char* name;
	Type* type;
} TupleBind;

// Parse (a, b) or (int x, char* y) binding lists for destructuring.
static int
parse_tuple_bindings(Compiler* c, TupleBind* out, int max, int allauto) {
	int n, storage, saw;
	Type* base;
	char* nm;

	expect(c, PnLparen, "'('");
	n = 0;
	while (!at(c, PnRparen) && peek(c)->kind != TkEof) {
		if (n >= max) {
			error_tok(c, peek(c), "too many destructuring bindings");
			break;
		}
		if (allauto) {
			if (peek(c)->kind != TkIdent) {
				error_tok(c, peek(c), "expected identifier");
				break;
			}
			out[n].name = take(c)->s;
			out[n].type = NULL;
		} else {
			storage = StNone;
			saw = 0;
			base = parse_declspec(c, &storage, &saw);
			if (!saw)
				base = c->types.type_int;
			base = parse_pointers(c, base);
			if (peek(c)->kind != TkIdent) {
				error_tok(c, peek(c), "expected binding name");
				break;
			}
			nm = take(c)->s;
			out[n].name = nm;
			out[n].type = base;
		}
		n++;
		if (eat(c, PnComma))
			continue;
		break;
	}
	expect(c, PnRparen, "')'");
	return n;
}

// Probe whether the next tokens are a tuple destructuring declaration.
static int
peek_destruct_decl(Compiler* c) {
	int save, r, n, storage, saw;
	Type* base;

	save = c->lex.pos;
	if (atkw(c, KwAuto)) {
		take(c);
		if (!at(c, PnLparen)) {
			c->lex.pos = save;
			return 0;
		}
		take(c);
		n = 0;
		while (!at(c, PnRparen) && peek(c)->kind != TkEof) {
			if (peek(c)->kind != TkIdent) {
				c->lex.pos = save;
				return 0;
			}
			take(c);
			n++;
			if (eat(c, PnComma))
				continue;
			break;
		}
		if (!at(c, PnRparen) || n == 0) {
			c->lex.pos = save;
			return 0;
		}
		take(c);
		r = at(c, PnEq);
		c->lex.pos = save;
		return r;
	}
	if (!at(c, PnLparen)) {
		c->lex.pos = save;
		return 0;
	}
	take(c);
	n = 0;
	while (!at(c, PnRparen) && peek(c)->kind != TkEof) {
		if (!is_typename(c) && !atkw(c, KwVoid)) {
			c->lex.pos = save;
			return 0;
		}
		storage = StNone;
		saw = 0;
		base = parse_declspec(c, &storage, &saw);
		if (!saw) {
			c->lex.pos = save;
			return 0;
		}
		base = parse_pointers(c, base);
		if (peek(c)->kind != TkIdent) {
			c->lex.pos = save;
			return 0;
		}
		take(c);
		n++;
		if (eat(c, PnComma))
			continue;
		break;
	}
	if (!at(c, PnRparen) || n == 0) {
		c->lex.pos = save;
		return 0;
	}
	take(c);
	r = at(c, PnEq);
	c->lex.pos = save;
	return r;
}

// Probe for `auto name = …` local declaration syntax.
static int
peek_auto_local(Compiler* c) {
	int save, r;

	save = c->lex.pos;
	if (!atkw(c, KwAuto)) {
		c->lex.pos = save;
		return 0;
	}
	take(c);
	if (peek(c)->kind != TkIdent || at(c, PnLparen)) {
		c->lex.pos = save;
		return 0;
	}
	take(c);
	r = at(c, PnEq);
	c->lex.pos = save;
	return r;
}

// Parse (…) = rhs destructuring into locals via a temporary tuple.
static Node*
parse_destruct_decl(Compiler* c, Span sp, int allauto) {
	TupleBind binds[16];
	Node *rhs, *outer, *d, *dot;
	Symbol *tmp, *vsym;
	Type *tuplety, *vt;
	Field* f;
	int i, n, nf;
	static int ntmp;
	char tname[32];
	Initializer* in;

	if (allauto)
		eatkw(c, KwAuto);
	n = parse_tuple_bindings(c, binds, 16, allauto);
	expect(c, PnEq, "'='");
	rhs = type_expr(c, parse_assign(c));
	expect(c, PnSemi, "';'");
	tuplety = rhs ? rhs->type : NULL;
	if (tuplety == NULL || !is_tuple(tuplety)) {
		error_at(c, sp, "destructuring requires a multi-return value");
		return node(NdSkip, sp);
	}
	nf = 0;
	for (f = tuplety->fields; f; f = f->next)
		nf++;
	if (n != nf)
		error_at(c, sp, "destructuring arity mismatch");

	outer = node(NdBlock, sp);
	outer->int_val = c->syms.block;
	snprintf(tname, sizeof(tname), "__td%d", ntmp++);
	tmp = symbol_define(c, tname, SkVar, tuplety, StLocal, sp);
	/* All-blank `auto (_, _) = call;` still evaluates rhs; value is unused. */
	{
		int any_bind = 0;

		for (i = 0; i < n; i++)
			if (!(binds[i].name && strcmp(binds[i].name, "_") == 0))
				any_bind = 1;
		if (!any_bind)
			tmp->maybe_unused = 1;
	}
	d = node(NdDecl, sp);
	d->symbol = tmp;
	d->type = tuplety;
	in = xmalloc(sizeof(*in));
	memset(in, 0, sizeof(*in));
	in->expr = rhs;
	d->init = in;
	node_add(outer, d);

	for (i = 0, f = tuplety->fields; f && i < n; i++, f = f->next) {
		/* `_` is a destructure-only blank: no local, repeats allowed. */
		if (binds[i].name && strcmp(binds[i].name, "_") == 0)
			continue;
		vt = allauto ? f->type : binds[i].type;
		if (!allauto && vt && f->type && !conv_implicit_ok(c, vt, f->type, NULL))
			error_at(c, sp, "destructuring type mismatch for %s", binds[i].name);
		vsym = symbol_define(c, binds[i].name, SkVar, vt ? vt : f->type, StLocal, sp);
		if (f->provides)
			vsym->provides = 1;
		dot = node1(NdDot, sp, mknames(tmp, sp));
		dot->s = xstrdup(f->name);
		dot = type_expr(c, dot);
		d = node(NdDecl, sp);
		d->symbol = vsym;
		d->type = vsym->type;
		in = xmalloc(sizeof(*in));
		memset(in, 0, sizeof(*in));
		in->expr = dot;
		d->init = in;
		node_add(outer, d);
	}
	return outer;
}

// True when '(' begins (typename) for a cast, not a parenthesized expression.
static int
is_cast_lparen(Compiler* c) {
	int save, r;
	Tok* n;

	if (!at(c, PnLparen))
		return 0;
	n = peekn(c, 1);
	if (!is_typename_tok(c, n))
		return 0;
	save = c->lex.pos;
	take(c);
	/* typename then ) */
	{
		int storage, saw;
		char* nm = NULL;
		Type* b;
		storage = StNone;
		saw = 0;
		b = parse_declspec(c, &storage, &saw);
		parse_declarator(c, b, &nm, 1);
		r = at(c, PnRparen);
	}
	c->lex.pos = save;
	return r;
}

// Build an untyped binary-op AST node.
static Node*
mkbin(int op, Span sp, Node* a, Node* b) {
	Node* n;

	n = node2(NdBin, sp, a, b);
	n->op = op;
	return n;
}

// Lowercase one ASCII letter for case-insensitive suffix comparison.
static int
lit_lower(int ch) {
	if (ch >= 'A' && ch <= 'Z')
		return ch - 'A' + 'a';
	return ch;
}

// Case-insensitive exact match of a numeric literal suffix spelling.
static int
suf_is(const char* suf, const char* want) {
	int i;

	for (i = 0; want[i]; i++) {
		if (lit_lower((unsigned char)suf[i]) != lit_lower((unsigned char)want[i]))
			return 0;
	}
	return suf[i] == 0;
}

// Classify a numeric literal spelling: value, suffix, and ModC type.
static Type*
type_number_lit(Compiler* c, Span sp, const char* s, int64_t* out) {
	int i, isfloat, ishex, isbin;
	const char* suf;
	char num[128];
	uint64_t uv;
	char* end;

	*out = 0;
	if (s == NULL || s[0] == 0)
		return c->types.type_int;

	i = 0;
	isfloat = 0;
	ishex = 0;
	isbin = 0;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		ishex = 1;
		i = 2;
		while (isxdigit((unsigned char)s[i]))
			i++;
	} else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B') && (s[2] == '0' || s[2] == '1')) {
		isbin = 1;
		i = 2;
		while (s[i] == '0' || s[i] == '1')
			i++;
	} else {
		while (isdigit((unsigned char)s[i]))
			i++;
		if (s[i] == '.') {
			isfloat = 1;
			i++;
			while (isdigit((unsigned char)s[i]))
				i++;
		}
		if (s[i] == 'e' || s[i] == 'E') {
			isfloat = 1;
			i++;
			if (s[i] == '+' || s[i] == '-')
				i++;
			while (isdigit((unsigned char)s[i]))
				i++;
		}
	}
	suf = s + i;
	if ((size_t)i >= sizeof(num)) {
		error_at(c, sp, "integer literal is too long");
		i = (int)sizeof(num) - 1;
	}
	memcpy(num, s, (size_t)i);
	num[i] = 0;

	if (suf_is(suf, "ull") || suf_is(suf, "llu") || suf_is(suf, "ll")) {
		error_at(c, sp, "%%C does not support ll suffix; use l or ul (int64_t)");
		return c->types.type_llong;
	}
	if (suf_is(suf, "f")) {
		if (ishex || isbin) {
			error_at(c, sp, "invalid suffix on integer literal");
			return c->types.type_int;
		}
		return c->types.type_float;
	}
	if (isfloat) {
		if (suf[0] == 0)
			return c->types.type_double;
		if (suf_is(suf, "l")) {
			error_at(c, sp, "%%C does not support long double");
			return c->types.type_double;
		}
		error_at(c, sp, "invalid suffix on floating literal");
		return c->types.type_double;
	}
	/* integer value */
	if (isbin) {
		uv = 0;
		for (i = 2; s[i] == '0' || s[i] == '1'; i++)
			uv = (uv << 1) | (unsigned)(s[i] - '0');
		*out = (int64_t)uv;
	} else if (ishex) {
		uv = strtoull(num, &end, 16);
		*out = (int64_t)uv;
	} else {
		uv = strtoull(num, &end, 10);
		*out = (int64_t)uv;
	}

	if (suf[0] == 0) {
		/* Classify by unsigned magnitude: 0xffffffffffffffff must not
		 * look like int just because (int64_t)uv wrapped to -1. */
		if (uv <= 2147483647ULL)
			return c->types.type_int;
		return c->types.type_llong; /* fixed 64-bit, not host long */
	}
	if (suf_is(suf, "ul") || suf_is(suf, "lu"))
		return c->types.type_ullong;
	if (suf_is(suf, "us"))
		return c->types.type_ushort;
	if (suf_is(suf, "u"))
		return c->types.type_uint;
	if (suf_is(suf, "l"))
		return c->types.type_llong;
	if (suf_is(suf, "s"))
		return c->types.type_short;
	error_at(c, sp, "invalid suffix on integer literal");
	return c->types.type_int;
}

/* ---- expressions ---- */

// Literals, identifiers, (expr), sizeof, and tuple literals.
static Node*
parse_primary(Compiler* c) {
	Tok* t;
	Node* n;
	Symbol* s;

	t = peek(c);
	if (t->kind == TkNumber) {
		take(c);
		n = node(NdLit, t->span);
		n->s = t->s;
		n->type = type_number_lit(c, t->span, t->s, &n->int_val);
		return n;
	}
	if (t->kind == TkCharLit) {
		take(c);
		n = node(NdLit, t->span);
		n->int_val = t->int_val;
		n->type = c->types.type_int;
		n->is_char_lit = 1;
		return n;
	}
	if (t->kind == TkString) {
		char* acc;
		size_t len;
		acc = xstrdup(t->s);
		len = strlen(acc);
		take(c);
		while (peek(c)->kind == TkString) {
			size_t n2 = strlen(peek(c)->s);
			acc = xrealloc(acc, len + n2 + 1);
			memcpy(acc + len, peek(c)->s, n2 + 1);
			len += n2;
			take(c);
		}
		n = node(NdStr, t->span);
		n->s = acc;
		{
			int nbytes;

			n->int_val = intern_str(c, acc, &nbytes);
			/* Array bound is decoded size (incl. NUL), not source spelling. */
			n->type = type_array(c, c->types.type_char, (int64_t)nbytes);
			n->type->is_readonly = 1;
		}
		return n;
	}
	if (t->kind == TkEmbed) {
		take(c);
		n = node(NdStr, t->span);
		n->int_val = t->int_val;
		n->is_embed = 1;
		n->type = type_array(c, c->types.type_char, (int64_t)t->kw);
		n->type->is_readonly = 1;
		return n;
	}
	if (atkw(c, KwTrue) || atkw(c, KwFalse)) {
		int v = atkw(c, KwTrue);
		t = take(c);
		n = node(NdLit, t->span);
		n->int_val = v;
		n->type = c->types.type_bool;
		return n;
	}
	if (t->kind == TkIdent) {
		/* MSVC intrinsic used in SAL macros; treat as (void)0 in headers. */
		if (t->s && strcmp(t->s, "__noop") == 0) {
			take(c);
			if (at(c, PnLparen))
				skip_paren_group(c);
			n = node(NdLit, t->span);
			n->int_val = 0;
			n->type = c->types.type_int;
			return n;
		}
		take(c);
		n = node(NdName, t->span);
		n->s = t->s;
		/* Builtins may be undeclared; user defs still bind. */
		if (t->s &&
		    (strcmp(t->s, "ranged") == 0 || strcmp(t->s, "len") == 0 ||
		     strcmp(t->s, "cap") == 0 || strcmp(t->s, "ptr") == 0 ||
		     strcmp(t->s, "cstr") == 0 ||
		     strcmp(t->s, "alloc") == 0 || strcmp(t->s, "free") == 0 ||
		     strcmp(t->s, "reserve") == 0 ||
		     strcmp(t->s, "push") == 0 || strcmp(t->s, "append") == 0 ||
		     strcmp(t->s, "copy") == 0) &&
		    at(c, PnLparen)) {
			s = symbol_lookup(c, t->s);
			if (s) {
				n->symbol = s;
				n->type = s->type;
			}
			return n;
		}
		s = symbol_lookup(c, t->s);
		n->symbol = s;
		if (s == NULL) {
			/*
			 * Headers (esp. Windows SDK inlines) often call CRT helpers whose
			 * declarations live in <string.h>/<wchar.h> not yet included —
			 * C89-style: invent an extern function placeholder.
			 */
			if (!user_source(c, t->span) && t->s) {
				Type* ft;

				ft = type_func(c, c->types.type_int, NULL, 0, 1);
				s = symbol_define(c, t->s, SkFunc, ft, StExtern, t->span);
				n->symbol = s;
				n->type = ft;
			} else {
				error_tok(c, t, "undeclared identifier %s", t->s);
				n->type = c->types.type_error;
			}
		} else {
			n->type = s->type;
			n->int_val = s->int_val;
			if (s->kind == SkEnumCon) {
				n->kind = NdLit;
				n->int_val = s->int_val;
				n->type = s->type ? s->type : c->types.type_int;
			} else if (s->kind == SkVar || s->kind == SkFunc)
				n->is_lvalue = s->kind == SkVar;
		}
		return n;
	}
	if (eat(c, PnLparen)) {
		if (is_typename_tok(c, peek(c))) {
			Type* ty;
			ty = parse_typename(c);
			expect(c, PnRparen, "')'");
			n = node1(NdCast, t->span, parse_cast(c));
			n->type = ty;
			return type_expr(c, n);
		}
		n = parse_expr(c);
		expect(c, PnRparen, "')'");
		if (n)
			n->paren = 1;
		return n;
	}
	error_tok(c, t, "expected expression");
	take(c);
	n = node(NdLit, t->span);
	n->type = c->types.type_error;
	return n;
}

// Postfix [], (), ., ->, ++/-- on a primary expression.
static Node*
parse_postfix(Compiler* c, Node* n) {
	Span sp;
	Node *idx, *call, *m;
	Tok* t;

	for (;;) {
		sp = peek(c)->span;
		if (eat(c, PnLbrack)) {
			Node *lo, *hi, *sr;

			lo = NULL;
			hi = NULL;
			idx = NULL;
			if (eat(c, PnDotDot)) {
				if (!at(c, PnRbrack))
					hi = parse_expr(c);
			} else {
				idx = parse_expr(c);
				if (eat(c, PnDotDot)) {
					lo = idx;
					idx = NULL;
					if (!at(c, PnRbrack))
						hi = parse_expr(c);
				}
			}
			expect(c, PnRbrack, "']'");
			n = type_expr(c, n);
			if (idx) {
				idx = type_expr(c, idx);
				n = node2(NdIndex, sp, n, idx);
			} else {
				if (lo)
					lo = type_expr(c, lo);
				if (hi)
					hi = type_expr(c, hi);
				sr = node(NdSubrange, sp);
				sr->a = n;
				sr->b = lo;
				sr->c = hi;
				n = sr;
			}
			n = type_expr(c, n);
			continue;
		}
		if (eat(c, PnLparen)) {
			int allow_type =
				n && n->kind == NdName && n->s && strcmp(n->s, "alloc") == 0;
			int first = 1;

			call = node1(NdCall, sp, n);
			if (!at(c, PnRparen)) {
				for (;;) {
					if (allow_type && first && is_typename(c)) {
						Node* targ;

						targ = node(NdTypeArg, peek(c)->span);
						targ->type = parse_typename(c);
						node_add(call, targ);
					} else
						node_add(call, type_expr(c, parse_assign(c)));
					first = 0;
					if (!eat(c, PnComma))
						break;
				}
			}
			expect(c, PnRparen, "')'");
			n = type_expr(c, call);
			continue;
		}
		if (at(c, PnDot) || at(c, PnArrow)) {
			int arrow = at(c, PnArrow);

			take(c);
			if (peek(c)->kind != TkIdent) {
				error_tok(c, peek(c), "expected field name");
				continue;
			}
			t = take(c);
			if (!arrow && at(c, PnLparen)) {
				Node* call;
				int allow_type = t->s && strcmp(t->s, "alloc") == 0;
				int first = 1;

				call = node1(NdCall, sp, node1(NdMethod, sp, n));
				call->a->s = t->s;
				take(c);
				if (!at(c, PnRparen)) {
					for (;;) {
						if (allow_type && first && is_typename(c)) {
							Node* targ;

							targ = node(NdTypeArg, peek(c)->span);
							targ->type = parse_typename(c);
							node_add(call, targ);
						} else
							node_add(call, type_expr(c, parse_assign(c)));
						first = 0;
						if (!eat(c, PnComma))
							break;
					}
				}
				expect(c, PnRparen, "')'");
				n = type_expr(c, call);
				continue;
			}
			m = node1(arrow ? NdArrow : NdDot, sp, n);
			m->s = t->s;
			n = type_expr(c, m);
			continue;
		}
		if (at(c, PnPlusPlus) || at(c, PnMinusMinus)) {
			int op = peek(c)->punct;
			take(c);
			n = node1(NdPost, sp, type_expr(c, n));
			n->op = op;
			n = type_expr(c, n);
			continue;
		}
		break;
	}
	return n;
}

// Unary + - * & ! ~ ++/-- and cast/(expr) prefix forms.
static Node*
parse_unary(Compiler* c) {
	Tok* t;
	Node* n;
	Span sp;
	int op;

	sp = peek(c)->span;
	if (eatkw(c, KwSizeof)) {
		if (at(c, PnLparen) && is_typename_tok(c, peekn(c, 1))) {
			take(c);
			n = node(NdSizeofT, sp);
			n->type = parse_typename(c);
			expect(c, PnRparen, "')'");
			return n;
		}
		n = node1(NdSizeof, sp, parse_unary(c));
		n = type_expr(c, n);
		return n;
	}
	if (at(c, PnPlusPlus) || at(c, PnMinusMinus) || at(c, PnAmp) || at(c, PnStar) || at(c, PnPlus) || at(c, PnMinus) || at(c, PnTilde) || at(c, PnBang)) {
		op = peek(c)->punct;
		t = take(c);
		n = node1(NdUn, t->span, parse_cast(c));
		n->op = op;
		if (op == PnAmp)
			n->kind = NdAddr;
		else if (op == PnStar)
			n->kind = NdDeref;
		return type_expr(c, n);
	}
	return parse_postfix(c, parse_primary(c));
}

/* True when a brace list is element values for (T[..]){…}, not header fields. */
static int
init_is_ranged_elem_list(Initializer* in) {
	int i;

	if (in == NULL || !in->is_list)
		return 0;
	for (i = 0; i < in->items_len; i++) {
		if (in->items[i].designator == IdFieldDot)
			return 0;
	}
	return 1;
}

// Cast expressions, C99 compound literals (T){…}, or unary.
static Node*
parse_cast(Compiler* c) {
	Tok* t;
	Node* n;
	Type* ty;

	if (is_cast_lparen(c)) {
		t = take(c);
		ty = parse_typename(c);
		expect(c, PnRparen, "')'");
		/* (T){ … } — C99 compound literal (lvalue temporary). */
		if (at(c, PnLbrace)) {
			n = node(NdInit, t->span);
			n->type = ty;
			n->init = parse_init(c);
			/*
			 * (T[..]){ e0, e1, … } → (T[N]){ … }. Fixed temp then converts
			 * to T[..] at ranged sinks (same as (T[N]){ … } today).
			 * Field designators (.ptr = …) keep the ranged header type.
			 */
			if (is_ranged(ty) && init_is_ranged_elem_list(n->init)) {
				if (n->init->items_len == 0)
					error_at(c, n->span,
						 "empty (T[..]){ } compound literal");
				else
					n->type = type_array(c, ty->base, -1);
			}
			finish_array_from_init(c, &n->type, n->init);
			validate_initializer(c, n->type, n->init, n->span);
			n->is_lvalue = 1;
			return parse_postfix(c, n);
		}
		n = node1(NdCast, t->span, parse_cast(c));
		n->type = ty;
		return type_expr(c, n);
	}
	return parse_unary(c);
}

// Map a punctuator to Pratt precedence (and right-associativity flag).
static int
is_binop(Tok* t, int* prec, int* rassoc) {
	*rassoc = 0;
	if (t->kind != TkPunct)
		return 0;
	switch (t->punct) {
	case PnStar:
	case PnSlash:
	case PnPercent:
		*prec = 13;
		return 1;
	case PnPlus:
	case PnMinus:
		*prec = 12;
		return 1;
	case PnShl:
	case PnShr:
		*prec = 11;
		return 1;
	case PnLt:
	case PnGt:
	case PnLe:
	case PnGe:
		*prec = 10;
		return 1;
	case PnEqEq:
	case PnBangEq:
		*prec = 9;
		return 1;
	case PnAmp:
		*prec = 8;
		return 1;
	case PnCaret:
		*prec = 7;
		return 1;
	case PnPipe:
		*prec = 6;
		return 1;
	case PnAmpAmp:
		*prec = 5;
		return 1;
	case PnPipePipe:
		*prec = 4;
		return 1;
	default:
		return 0;
	}
}

// Binary operators via precedence climbing (Pratt parsing).
static Node*
parse_bin(Compiler* c, int minprec) {
	Node *left, *right;
	int prec, r, op;
	Span sp;

	left = parse_cast(c);
	for (;;) {
		if (!is_binop(peek(c), &prec, &r))
			break;
		if (prec < minprec)
			break;
		op = peek(c)->punct;
		sp = peek(c)->span;
		take(c);
		right = parse_bin(c, prec + 1);
		left = type_expr(c, mkbin(op, sp, type_expr(c, left), type_expr(c, right)));
	}
	return left;
}

// Ternary ?: on top of binary expressions. Nested ?: is rejected in user TUs.
static int
expr_has_cond(Node* n)
{
	int i;

	if (n == NULL)
		return 0;
	if (n->kind == NdCond)
		return 1;
	if (expr_has_cond(n->a) || expr_has_cond(n->b) || expr_has_cond(n->c))
		return 1;
	for (i = 0; i < n->children_len; i++) {
		if (expr_has_cond(n->children[i]))
			return 1;
	}
	return 0;
}

// Parse ?: ternary; %C rejects nested ternaries in user source (use if/else).
static Node*
parse_cond(Compiler* c) {
	Node *n, *t, *e;
	Span sp;
	Node* a;

	n = parse_bin(c, 0);
	if (!at(c, PnQuestion))
		return n;
	sp = peek(c)->span;
	take(c);
	a = n;
	t = parse_expr(c);
	expect(c, PnColon, "':'");
	e = parse_assign(c);
	if (user_source(c, sp) && (expr_has_cond(a) || expr_has_cond(t) || expr_has_cond(e)))
		error_at(c, sp, "%%C does not allow nested ternary operators; use if/else");
	n = node(NdCond, sp);
	n->a = type_expr(c, a);
	n->b = type_expr(c, t);
	n->c = type_expr(c, e);
	return type_expr(c, n);
}

// Assignment and compound-assignment expressions (right-associative).
static Node*
parse_assign(Compiler* c) {
	Node *left, *right;
	int op;
	Span sp;

	left = parse_cond(c);
	if (at(c, PnEq) || at(c, PnPlusEq) || at(c, PnMinusEq) || at(c, PnStarEq) || at(c, PnSlashEq) || at(c, PnPercentEq) || at(c, PnAmpEq) || at(c, PnPipeEq) || at(c, PnCaretEq) || at(c, PnShlEq) || at(c, PnShrEq)) {
		op = peek(c)->punct;
		sp = peek(c)->span;
		take(c);
		right = parse_assign(c);
		left = node2(NdAssign, sp, type_expr(c, left), type_expr(c, right));
		left->op = op;
		left = type_expr(c, left);
	}
	return left;
}

// Top-level expression entry (comma operator rejected in user .mc; headers OK).
static Node*
parse_expr(Compiler* c) {
	Node* n;
	int saw_comma;
	Span sp;

	n = parse_assign(c);
	saw_comma = 0;
	while (eat(c, PnComma)) {
		if (!saw_comma && user_source(c, peek(c)->span))
			error_tok(c, peek(c), "%%C does not support the comma operator");
		saw_comma = 1;
		/* Headers (assert.h) need NdComma so LHS side effects run. */
		sp = peek(c)->span;
		n = node2(NdComma, sp, n, parse_assign(c));
		n = type_expr(c, n);
	}
	return n;
}

// Comma-separated expressions (used where C allows comma, e.g. for-init).
static Node*
parse_comma_expr(Compiler* c) {
	Node* n;
	Span sp;

	n = parse_assign(c);
	while (eat(c, PnComma)) {
		sp = peek(c)->span;
		n = node2(NdComma, sp, n, parse_assign(c));
		n = type_expr(c, n);
	}
	return n;
}

static Initializer* parse_init(Compiler* c);
static Initializer* parse_init_elem(Compiler* c);

// Parse one initializer element, optionally with a designator.
static Initializer*
parse_init_elem(Compiler* c) {
	Initializer* in;
	char* fields[32];
	int fields_len, save, des;
	int64_t idx;
	Node* ix;

	des = IdNone;
	fields_len = 0;
	idx = 0;
	if (at(c, PnDot)) {
		des = IdFieldDot;
		take(c);
		for (;;) {
			if (peek(c)->kind != TkIdent) {
				error_tok(c, peek(c), "expected field name after '.'");
				break;
			}
			if (fields_len >= 32) {
				error_tok(c, peek(c), "too many nested field designators");
				break;
			}
			fields[fields_len++] = take(c)->s;
			if (!eat(c, PnDot))
				break;
		}
		expect(c, PnEq, "'='");
	} else if (at(c, PnLbrack)) {
		take(c);
		ix = parse_cond(c);
		ix = type_expr(c, ix);
		if (!eval_const(c, ix, &idx))
			error_tok(c, peek(c), "array designator index is not a constant");
		if (idx < 0)
			error_tok(c, peek(c), "negative array designator index");
		expect(c, PnRbrack, "']'");
		if (at(c, PnColon)) {
			error_tok(c, peek(c), "%%C uses C99 designated initializers ([n] =); not Plan 9 [n]:");
			take(c);
		} else
			expect(c, PnEq, "'='");
		des = IdIndexEq;
	} else if (peek(c)->kind == TkIdent && !at(c, PnLbrace)) {
		save = c->lex.pos;
		take(c);
		while (eat(c, PnDot)) {
			if (peek(c)->kind != TkIdent) {
				c->lex.pos = save;
				break;
			}
			take(c);
		}
		if (at(c, PnColon)) {
			error_tok(c, peek(c), "%%C uses C99 designated initializers (.field =); not Plan 9 field:");
			take(c);
			des = IdNone;
			fields_len = 0;
			/* continue parsing the init value to recover */
		} else
			c->lex.pos = save;
	}
	in = parse_init(c);
	in->designator = des;
	if (des == IdFieldDot) {
		int i;

		in->fields = xmalloc(fields_len * sizeof(char*));
		in->fields_len = fields_len;
		for (i = 0; i < fields_len; i++)
			in->fields[i] = xstrdup(fields[i]);
	} else if (des == IdIndexEq)
		in->index = idx;
	return in;
}

// Parse a scalar or braced initializer list.
static Initializer*
parse_init(Compiler* c) {
	Initializer *in, *it;
	int cap;

	in = xmalloc(sizeof(*in));
	if (eat(c, PnLbrace)) {
		in->is_list = 1;
		cap = 0;
		if (!at(c, PnRbrace)) {
			for (;;) {
				if (in->items_len >= cap) {
					cap = cap ? cap * 2 : 4;
					in->items = xrealloc(in->items, cap * sizeof(Initializer));
				}
				it = parse_init_elem(c);
				in->items[in->items_len++] = *it;
				free(it);
				if (!eat(c, PnComma))
					break;
				if (at(c, PnRbrace))
					break;
			}
		}
		expect(c, PnRbrace, "'}'");
		return in;
	}
	in->expr = type_expr(c, parse_assign(c));
	return in;
}

// Record a file-scope global declaration node for later emission.
static void add_global(Compiler* c, Node* n) {
	if (c->unit.globals_len >= c->unit.globals_cap) {
		c->unit.globals_cap = c->unit.globals_cap ? c->unit.globals_cap * 2 : 16;
		c->unit.globals = xrealloc(c->unit.globals, c->unit.globals_cap * sizeof(Node*));
	}
	c->unit.globals[c->unit.globals_len++] = n;
}

// Record a function definition node for later emission.
static void add_func(Compiler* c, Node* n) {
	if (c->unit.funcs_len >= c->unit.funcs_cap) {
		c->unit.funcs_cap = c->unit.funcs_cap ? c->unit.funcs_cap * 2 : 16;
		c->unit.funcs = xrealloc(c->unit.funcs, c->unit.funcs_cap * sizeof(Node*));
	}
	c->unit.funcs[c->unit.funcs_len++] = n;
}

// Parse a compound statement and optionally push/pop a symbol scope.
static Node*
parse_compound(Compiler* c, int scoped) {
	Node *blk, *s, *parent;
	Span sp;

	sp = peek(c)->span;
	expect(c, PnLbrace, "'{'");
	if (!scoped)
		symbol_push_block(c);
	blk = node(NdBlock, sp);
	blk->int_val = c->syms.block;
	parent = c->syms.current_scope;
	blk->scope = parent;
	c->syms.current_scope = blk;
	while (!at(c, PnRbrace) && peek(c)->kind != TkEof && !c->diag.fatal) {
		s = parse_stmt(c);
		if (s)
			node_add(blk, s);
	}
	expect(c, PnRbrace, "'}'");
	c->syms.current_scope = parent;
	if (!scoped)
		symbol_pop_block(c);
	return blk;
}

static void parse_local_decl(Compiler* c, Node* blk);
static void parse_local_decl_attrs(Compiler* c, Node* blk, unsigned attrs);

// Build an NdName node for a resolved symbol.
static Node*
mknames(Symbol* s, Span sp) {
	Node* n;

	n = node(NdName, sp);
	n->s = s->name;
	n->symbol = s;
	n->type = s->type;
	n->is_lvalue = 1;
	return n;
}

// Build a typed integer literal AST node.
static Node*
mklitnode(Span sp, int64_t v, Type* t) {
	Node* n;

	n = node(NdLit, sp);
	n->int_val = v;
	n->type = t;
	return n;
}

// Wrap an expression as a single-element initializer.
static Initializer*
mkexpr_init(Node* expr) {
	Initializer* in;

	in = xmalloc(sizeof(*in));
	memset(in, 0, sizeof(*in));
	in->expr = expr;
	return in;
}

// Build a binary-op node and run type_expr on it.
static Node*
typed_bin(Compiler* c, int op, Span sp, Node* a, Node* b) {
	Node* n;

	n = node2(NdBin, sp, a, b);
	n->op = op;
	return type_expr(c, n);
}

// Build an assignment node and run type_expr on it.
static Node*
typed_assign(Compiler* c, Span sp, Node* lhs, Node* rhs) {
	Node* n;

	n = node2(NdAssign, sp, lhs, rhs);
	n->op = PnEq;
	return type_expr(c, n);
}

// Build an index/subscript node and run type_expr on it.
static Node*
typed_index(Compiler* c, Span sp, Node* base, Node* idx) {
	Node* n;

	n = node2(NdIndex, sp, base, idx);
	return type_expr(c, n);
}

// Build a field-access node and run type_expr on it.
static Node*
typed_dot(Compiler* c, Span sp, Node* base, const char* field) {
	Node* n;

	n = node1(NdDot, sp, base);
	n->s = xstrdup(field);
	n->is_synth = 1;
	return type_expr(c, n);
}

typedef struct {
	Type* elem;
	Node* count;
	Node* base;
	Symbol* tmpsym;
	Symbol* at_sym;
	int needtmp;
	int use_hooks;
	int use_at;
} RangeInfo;

// Build a call to a known function symbol with typed arguments.
static Node*
mkcall_resolved(Compiler* c, Span sp, Symbol* fn, Node** args, int args_len) {
	Node *nm, *call;
	int i;

	nm = node(NdName, sp);
	nm->s = fn->name;
	nm->symbol = fn;
	nm->type = fn->type;
	call = node1(NdCall, sp, nm);
	call->int_val = 1; /* already resolved */
	for (i = 0; i < args_len; i++)
		node_add(call, args[i]);
	return type_expr(c, call);
}

// Build an address-of node and run type_expr on it.
static Node*
typed_addr(Compiler* c, Span sp, Node* e) {
	Node* n;

	n = node1(NdAddr, sp, e);
	return type_expr(c, n);
}

// Analyze a range-for iterable and fill RangeInfo for desugaring.
static int
range_for_info(Compiler* c, Span sp, Node* range, RangeInfo* ri) {
	Type *t, *elem;
	Symbol* cs;

	memset(ri, 0, sizeof(*ri));
	if (range == NULL || range->type == NULL) {
		error_at(c, sp, "expression is not iterable in range-for");
		return 0;
	}
	t = range->type;
	if (is_array(t)) {
		if (t->len < 0) {
			error_at(c, sp, "cannot range-for over an array of unknown bound");
			return 0;
		}
		if (!range->is_lvalue) {
			error_at(c, sp, "range-for over array requires an array lvalue");
			return 0;
		}
		ri->elem = t->base;
		ri->count = mklitnode(sp, t->len, c->types.type_ullong);
		ri->base = range;
		return 1;
	}
	if (is_ranged(t)) {
		ri->elem = t->base;
		if (range->is_lvalue)
			ri->base = range;
		else {
			ri->needtmp = 1;
			ri->tmpsym = NULL;
		}
		return 1;
	}
	if (is_ptr(t)) {
		if (range->kind == NdName && range->symbol && range->symbol->array_param && range->symbol->param_fixed_len >= 0) {
			ri->elem = t->base;
			ri->count = mklitnode(sp, range->symbol->param_fixed_len, c->types.type_ullong);
			ri->base = range;
			return 1;
		}
		error_at(c, sp, "raw pointer is not iterable in range-for; use ranged(ptr, len) or a fixed array");
		return 0;
	}
	cs = symbol_resolve_range_count(c, t, &elem, sp);
	if (cs == NULL) {
		error_at(c, sp, "expression is not iterable in range-for");
		return 0;
	}
	ri->at_sym = symbol_resolve_range_at(c, t, elem, sp);
	if (ri->at_sym == NULL) {
		error_at(c, sp,
			 "range-for hooks require both range_count and range_at for this type");
		return 0;
	}
	ri->elem = elem;
	ri->use_hooks = 1;
	ri->use_at = 1;
	if (range->is_lvalue)
		ri->base = range;
	else {
		ri->needtmp = 1;
		ri->base = NULL;
	}
	return 1;
}

// Probe for `for (auto x : range)` or `for (T x : range)` syntax.
static int
peek_range_for(Compiler* c) {
	int save, r;
	int storage, saw;
	Type *base, *ty;
	char* name;

	save = c->lex.pos;
	if (atkw(c, KwAuto)) {
		take(c);
		if (at(c, PnStar))
			take(c);
		if (peek(c)->kind != TkIdent) {
			c->lex.pos = save;
			return 0;
		}
		take(c);
		r = at(c, PnColon);
		c->lex.pos = save;
		return r;
	}
	if (!is_typename(c)) {
		c->lex.pos = save;
		return 0;
	}
	storage = StNone;
	saw = 0;
	base = parse_declspec(c, &storage, &saw);
	if (!saw) {
		c->lex.pos = save;
		return 0;
	}
	name = NULL;
	ty = parse_declarator(c, base, &name, 0);
	(void)ty;
	if (name == NULL) {
		c->lex.pos = save;
		return 0;
	}
	r = at(c, PnColon);
	c->lex.pos = save;
	return r;
}

// Desugar range-for into a conventional for loop over index/hooks.
static Node*
parse_range_for(Compiler* c, Span sp) {
	int isauto, byref;
	Type* vtype;
	char* vname;
	Node *range, *body, *outer, *f, *bodyblk, *xdecl, *elem;
	Node *args[2], *countcall, *atcall;
	Symbol *isym, *vsym, *rsym, *psym, *nsym, *cs, *ats;
	RangeInfo ri;
	static int ngen;
	char iname[32], rname[32], pname[32], nname[32];
	Initializer* xin;

	isauto = 0;
	byref = 0;
	vtype = NULL;
	vname = NULL;
	if (eatkw(c, KwAuto)) {
		isauto = 1;
		if (eat(c, PnStar))
			byref = 1;
		if (peek(c)->kind != TkIdent)
			error_tok(c, peek(c), "expected range-for loop variable");
		else
			vname = take(c)->s;
	} else {
		int storage, saw;

		storage = StNone;
		saw = 0;
		vtype = parse_declspec(c, &storage, &saw);
		if (!saw)
			vtype = c->types.type_int;
		vname = NULL;
		vtype = parse_declarator(c, vtype, &vname, 0);
		if (vname == NULL)
			error_tok(c, peek(c), "expected range-for loop variable");
		if (vtype && is_ptr(vtype))
			byref = 1;
	}
	expect(c, PnColon, "':'");
	range = type_expr(c, parse_expr(c));
	expect(c, PnRparen, "')'");
	if (vname == NULL)
		return node(NdSkip, sp);
	if (!range_for_info(c, sp, range, &ri))
		return node(NdSkip, sp);
	if (byref && ri.use_hooks && ri.use_at)
		error_at(c, sp,
			 "range-for pointer binding requires contiguous elements; use by-value for range_at-only types");
	if (isauto)
		vtype = byref ? type_ptr(c, ri.elem) : ri.elem;
	else if (byref) {
		if (vtype == NULL || !is_ptr(vtype) || ri.elem == NULL || !type_eq(vtype->base, ri.elem))
			error_at(c, sp, "range-for pointer variable type mismatch with element type");
	} else if (vtype && ri.elem && !conv_implicit_ok(c, vtype, ri.elem, NULL))
		error_at(c, sp, "range-for variable type mismatch with element type");

	snprintf(iname, sizeof(iname), "__ri%d", ngen++);
	snprintf(rname, sizeof(rname), "__rr%d", ngen++);
	snprintf(pname, sizeof(pname), "__rp%d", ngen++);
	snprintf(nname, sizeof(nname), "__rn%d", ngen++);

	symbol_push_block(c);
	outer = node(NdBlock, sp);
	outer->int_val = c->syms.block;
	outer->scope = c->syms.current_scope;
	c->syms.current_scope = outer;

	if (ri.needtmp) {
		rsym = symbol_define(c, rname, SkVar, range->type, StLocal, sp);
		xdecl = node(NdDecl, sp);
		xdecl->symbol = rsym;
		xdecl->type = range->type;
		xdecl->init = mkexpr_init(range);
		node_add(outer, xdecl);
		ri.base = mknames(rsym, sp);
	} else
		rsym = NULL;
	(void)rsym;

	if (ri.use_hooks) {
		Type* ptrty;

		ptrty = type_ptr(c, ri.elem);
		psym = symbol_define(c, pname, SkVar, ptrty, StLocal, sp);
		xdecl = node(NdDecl, sp);
		xdecl->symbol = psym;
		xdecl->type = ptrty;
		node_add(outer, xdecl);

		cs = symbol_resolve_range_count(c, range->type, NULL, sp);
		args[0] = ri.base;
		args[1] = typed_addr(c, sp, mknames(psym, sp));
		countcall = mkcall_resolved(c, sp, cs, args, 2);

		nsym = symbol_define(c, nname, SkVar, countcall->type ? countcall->type : c->types.type_ullong,
				  StLocal, sp);
		xdecl = node(NdDecl, sp);
		xdecl->symbol = nsym;
		xdecl->type = nsym->type;
		xdecl->init = mkexpr_init(countcall);
		node_add(outer, xdecl);
		ri.count = mknames(nsym, sp);

		ats = ri.at_sym;
	} else {
		psym = NULL;
		ats = NULL;
		nsym = NULL;
		if (is_ranged(range->type))
			ri.count = typed_dot(c, sp, ri.base, "len");
		else if (is_array(range->type))
			ri.count = mklitnode(sp, range->type->len, c->types.type_ullong);
	}

	isym = symbol_define(c, iname, SkVar, c->types.type_ullong, StLocal, sp);
	vsym = symbol_define(c, vname, SkVar, vtype ? vtype : ri.elem, StLocal, sp);
	loop_depth++;
	body = parse_braced_body(c, "for");
	loop_depth--;

	bodyblk = node(NdBlock, sp);
	bodyblk->int_val = c->syms.block;
	if (ri.use_hooks && ats) {
		args[0] = ri.base;
		args[1] = mknames(isym, sp);
		atcall = mkcall_resolved(c, sp, ats, args, 2);
		elem = atcall;
	} else if (ri.use_hooks) {
		elem = typed_index(c, sp, mknames(psym, sp), mknames(isym, sp));
	} else
		elem = typed_index(c, sp, ri.base, mknames(isym, sp));
	if (byref)
		elem = typed_addr(c, sp, elem);
	xdecl = node(NdDecl, sp);
	xdecl->symbol = vsym;
	xdecl->type = vsym->type;
	xin = mkexpr_init(elem);
	xdecl->init = xin;
	node_add(bodyblk, xdecl);
	if (body)
		node_add(bodyblk, body);

	f = node(NdFor, sp);
	f->a = typed_assign(c, sp, mknames(isym, sp), mklitnode(sp, 0, c->types.type_ullong));
	f->b = typed_bin(c, PnLt, sp, mknames(isym, sp), ri.count);
	{
		Node* inc;

		inc = node1(NdPost, sp, mknames(isym, sp));
		inc->op = PnPlusPlus;
		f->c = type_expr(c, inc);
	}
	node_add(f, bodyblk);

	node_add(outer, f);
	c->syms.current_scope = outer->scope;
	symbol_pop_block(c);
	return outer;
}

static Node* parse_stmt(Compiler* c);

// Deferred code is emitted at each scope exit and therefore cannot transfer control.
static int
defer_has_control(Node* n) {
	int i;

	if (n == NULL)
		return 0;
	switch (n->kind) {
	case NdReturn:
	case NdBreak:
	case NdContinue:
	case NdGoto:
	case NdLabel:
	case NdFallthrough:
	case NdDefer:
		return 1;
	default:
		break;
	}
	if (defer_has_control(n->a) || defer_has_control(n->b) ||
	    defer_has_control(n->c))
		return 1;
	for (i = 0; i < n->children_len; i++)
		if (defer_has_control(n->children[i]))
			return 1;
	return 0;
}

// True when a statement cannot fall through (return, break, goto, etc.).
static int
stmt_terminates(Node* n) {
	int i, ret;

	if (n == NULL)
		return 0;
	switch (n->kind) {
	case NdBreak:
	case NdContinue:
	case NdReturn:
	case NdGoto:
	case NdFallthrough:
		return 1;
	case NdBlock:
		ret = 0;
		for (i = 0; i < n->children_len; i++) {
			if (n->children[i]->kind == NdDefer)
				continue;
			if (!ret || n->children[i]->kind == NdLabel)
				ret = stmt_terminates(n->children[i]);
		}
		return ret;
	case NdIf:
		return stmt_terminates(n->b) && n->c != NULL && stmt_terminates(n->c);
	case NdLabel:
		return stmt_terminates(n->a);
	default:
		return 0;
	}
}

// Track switch case arms for implicit-fallthrough diagnosis.
static void
walk_switch_fallthrough(Compiler* c, Node* n, int* has_code, int* terminated) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdCase || n->kind == NdDefault) {
		if (*has_code && !*terminated && user_source(c, n->span))
			error_at(c, n->span,
				 "implicit fallthrough; insert '[[fallthrough]];' or 'break'");
		*has_code = 0;
		*terminated = 0;
		return;
	}
	if (n->kind == NdSwitch) {
		/* nested switch checked when parsed */
		*has_code = 1;
		*terminated = 0;
		return;
	}
	if (n->kind == NdBlock) {
		for (i = 0; i < n->children_len; i++)
			walk_switch_fallthrough(c, n->children[i], has_code, terminated);
		return;
	}
	if (n->kind == NdDefer || n->kind == NdSkip)
		return;
	/* ponytail: only a direct label revives dead code; labels nested in if/loops do not. */
	if (*terminated && n->kind != NdLabel)
		return;
	*has_code = 1;
	*terminated = stmt_terminates(n);
}

// Check a switch body for missing fallthrough/break between cases.
static void
check_switch_fallthrough(Compiler* c, Node* body) {
	int has_code, terminated;

	if (body == NULL)
		return;
	has_code = 0;
	terminated = 0;
	walk_switch_fallthrough(c, body, &has_code, &terminated);
}

// Reject bare assignment in if/while conditions unless parenthesized.
static void
check_cond_assign(Compiler* c, Node* n) {
	if (n == NULL || !user_source(c, n->span))
		return;
	if (n->kind == NdAssign && !n->paren)
		error_at(c, n->span,
			 "assignment in condition; use '==' or extra parentheses '((…))'");
	if (n->type && !is_scalar(decay(c, n->type)))
		error_at(c, n->span, "condition requires a scalar expression");
}

// Parse a statement body, requiring braces in user code.
static Node*
parse_braced_body(Compiler* c, const char* what) {
	Span sp;

	sp = peek(c)->span;
	if (!at(c, PnLbrace)) {
		if (user_source(c, sp))
			error_at(c, sp, "%%C requires braces around %s body", what);
		return parse_stmt(c);
	}
	return parse_compound(c, 0);
}

// Probe whether for-init is a declaration rather than an expression.
static int
peek_for_init_decl(Compiler* c) {
	int save, r;
	Tok* t;
	Symbol* s;

	save = c->lex.pos;
	r = 0;
	while (eat_attr_specifier(c, NULL))
		;
	if (peek_auto_local(c)) {
		r = 1;
		goto out;
	}
	if (atkw(c, KwTypedef) || atkw(c, KwStaticAssert) || peek_destruct_decl(c))
		goto out;
	if (is_typename(c)) {
		r = 1;
		goto out;
	}
	if (is_storage(c)) {
		while (is_storage(c))
			take(c);
		r = is_typename(c) || atkw(c, KwVoid);
		goto out;
	}
	t = peek(c);
	if (t->kind == TkIdent) {
		s = symbol_lookup(c, t->s);
		if (s && s->kind == SkTypedef)
			r = 1;
	}
out:
	c->lex.pos = save;
	return r;
}

// True if in carries an expression or brace list (not an empty Initializer).
static int
init_present(Initializer* in) {
	return in != NULL && (in->expr != NULL || in->items_len > 0 || in->is_list);
}

// Error on uninitialized locals in user code (storage StLocal only).
static void
require_local_init(Compiler* c, Span sp, const char* name, int storage, Initializer* in) {
	if (storage != StLocal)
		return;
	if (!user_source(c, sp))
		return;
	if (init_present(in))
		return;
	error_at(c, sp, "uninitialized local '%s'; initialize at declaration",
		 name != NULL ? name : "");
}

// Parse a declaration in for-loop init position.
static Node*
parse_for_init_decl(Compiler* c) {
	int storage, saw, isoverload;
	Type *base, *ty;
	char* name;
	Symbol* s;
	Node* d;
	Span sp;
	Initializer* in;
	unsigned attrs;

	sp = peek(c)->span;
	attrs = parse_attr_seq(c);
	if (peek_auto_local(c)) {
		eatkw(c, KwAuto);
		if (peek(c)->kind != TkIdent) {
			error_tok(c, peek(c), "expected identifier");
			return NULL;
		}
		name = take(c)->s;
		expect(c, PnEq, "'='");
		d = node(NdDecl, sp);
		d->init = parse_init(c);
		in = d->init;
		if (in == NULL || in->is_list || in->expr == NULL || in->expr->type == NULL) {
			error_at(c, sp, "auto requires an expression initializer with a known type");
			return d;
		}
		ty = decay(c, in->expr->type);
		s = symbol_define(c, name, SkVar, ty, StLocal, sp);
		apply_decl_attrs(c, s, attrs);
		d->symbol = s;
		d->type = ty;
		return d;
	}
	isoverload = 0;
	if (eatkw(c, KwOverload))
		isoverload = 1;
	storage = StNone;
	saw = 0;
	pending_decl_attrs = 0;
	base = parse_declspec(c, &storage, &saw);
	attrs |= pending_decl_attrs;
	pending_decl_attrs = 0;
	attrs |= parse_attr_seq(c);
	if (!saw) {
		error_at(c, sp, "expected declaration in for loop");
		return NULL;
	}
	name = NULL;
	ty = parse_declarator(c, base, &name, 0);
	if (eat(c, PnComma)) {
		error_tok(c, peek(c), "%%C requires one variable declaration per line");
		skip_to_balance(c);
		return NULL;
	}
	if (name == NULL) {
		error_at(c, sp, "expected declarator in for loop");
		return NULL;
	}
	if (!is_func(ty) && ty && (is_aggr(ty) || ty->kind == TyEnum) && !ty->complete)
		error_at(c, sp, "incomplete type %s", type_name(ty));
	if (storage == StTypedef) {
		error_at(c, sp, "typedef not allowed in for loop");
		return NULL;
	}
	if (is_func(ty)) {
		reject_user_prototype(c, sp);
		error_at(c, sp, "function declaration not allowed in for loop");
		(void)isoverload;
		return NULL;
	}
	if (storage == StStatic)
		storage = StStatic;
	else
		storage = StLocal;
	s = symbol_define(c, name, SkVar, ty, storage, sp);
	apply_decl_attrs(c, s, attrs);
	d = node(NdDecl, sp);
	d->symbol = s;
	d->type = ty;
	if (eat(c, PnEq)) {
		d->init = parse_init(c);
		finish_array_from_init(c, &s->type, d->init);
		d->type = s->type;
		validate_initializer(c, s->type, d->init, sp);
	}
	require_local_init(c, sp, name, storage, d->init);
	if (storage == StStatic) {
		s->int_val = ++c->unit.static_seq;
		add_global(c, d);
	}
	return d;
}

/* ---- statements ---- */

// Parse one statement: control flow, decls, or expression-stmt.
static Node*
parse_stmt(Compiler* c) {
	Tok* t;
	Node *n, *a, *b, *d;
	Span sp;
	Symbol* s;
	unsigned attrs;

	sp = peek(c)->span;
	attrs = parse_attr_seq(c);
	if (attrs & AtFallthrough) {
		if (switch_depth == 0)
			error_at(c, sp, "[[fallthrough]] outside of switch");
		if (attrs & ~AtFallthrough)
			error_at(c, sp, "[[fallthrough]] cannot be combined with other attributes");
		expect(c, PnSemi, "';'");
		return node(NdFallthrough, sp);
	}
	if (at(c, PnLbrace)) {
		if (attrs)
			error_at(c, sp, "attribute not allowed here");
		return parse_compound(c, 0);
	}
	if (atkw(c, KwStaticAssert)) {
		if (attrs)
			error_at(c, sp, "attribute not allowed here");
		parse_static_assert(c);
		return node(NdSkip, sp);
	}
	if (peek_destruct_decl(c) || peek_auto_local(c) || is_storage(c) || is_typename(c)) {
		n = node(NdBlock, sp);
		/* int_val = block depth; scope stays NULL — check.c treats scoped
		 * NdBlocks as lexical scopes for goto-over-decl. */
		n->int_val = c->syms.block;
		parse_local_decl_attrs(c, n, attrs);
		return n;
	}
	if (user_source(c, sp) && peek(c)->kind == TkIdent &&
	    peekn(c, 1)->kind == TkIdent && symbol_lookup(c, peek(c)->s) == NULL) {
		error_missing_decl_type(c);
		symbol_define(c, peekn(c, 1)->s, SkVar, c->types.type_error,
			      StLocal, peekn(c, 1)->span);
		skip_to_balance(c);
		return node(NdSkip, sp);
	}
	if (attrs)
		error_at(c, sp, "attribute not allowed here");
	if (eatkw(c, KwIf)) {
		expect(c, PnLparen, "'('");
		a = type_expr(c, parse_expr(c));
		expect(c, PnRparen, "')'");
		check_cond_assign(c, a);
		b = parse_braced_body(c, "if");
		n = node(NdIf, sp);
		n->a = a;
		n->b = b;
		if (eatkw(c, KwElse)) {
			if (atkw(c, KwIf))
				n->c = parse_stmt(c); /* else if */
			else
				n->c = parse_braced_body(c, "else");
		}
		return n;
	}
	if (eatkw(c, KwWhile)) {
		expect(c, PnLparen, "'('");
		a = type_expr(c, parse_expr(c));
		expect(c, PnRparen, "')'");
		check_cond_assign(c, a);
		n = node(NdWhile, sp);
		n->a = a;
		loop_depth++;
		n->b = parse_braced_body(c, "while");
		loop_depth--;
		return n;
	}
	if (eatkw(c, KwDo)) {
		n = node(NdDo, sp);
		loop_depth++;
		n->a = parse_braced_body(c, "do");
		loop_depth--;
		if (!eatkw(c, KwWhile))
			error_tok(c, peek(c), "expected 'while'");
		expect(c, PnLparen, "'('");
		n->b = type_expr(c, parse_expr(c));
		expect(c, PnRparen, "')'");
		check_cond_assign(c, n->b);
		expect(c, PnSemi, "';'");
		return n;
	}
	if (eatkw(c, KwFor)) {
		int for_scope;

		expect(c, PnLparen, "'('");
		if (peek_range_for(c))
			return parse_range_for(c, sp);
		n = node(NdFor, sp);
		for_scope = 0;
		if (!at(c, PnSemi)) {
			if (peek_for_init_decl(c)) {
				symbol_push_block(c);
				for_scope = 1;
				n->a = parse_for_init_decl(c);
			} else
				n->a = type_expr(c, parse_comma_expr(c));
		}
		expect(c, PnSemi, "';'");
		if (!at(c, PnSemi))
			n->b = type_expr(c, parse_expr(c));
		expect(c, PnSemi, "';'");
		check_cond_assign(c, n->b);
		if (!at(c, PnRparen))
			n->c = type_expr(c, parse_comma_expr(c));
		expect(c, PnRparen, "')'");
		loop_depth++;
		node_add(n, parse_braced_body(c, "for"));
		loop_depth--;
		if (for_scope)
			symbol_pop_block(c);
		return n;
	}
	if (eatkw(c, KwSwitch)) {
		expect(c, PnLparen, "'('");
		n = node(NdSwitch, sp);
		n->a = type_expr(c, parse_expr(c));
		if (n->a && n->a->type && !is_int(n->a->type))
			error_at(c, n->a->span, "switch expression must be an integer");
		expect(c, PnRparen, "')'");
		switch_depth++;
		n->b = parse_stmt(c);
		switch_depth--;
		check_switch_fallthrough(c, n->b);
		return n;
	}
	if (eatkw(c, KwCase)) {
		int64_t hi;

		if (switch_depth == 0)
			error_at(c, sp, "case label outside of switch");
		n = node(NdCase, sp);
		n->a = type_expr(c, parse_expr(c));
		if (!eval_const(c, n->a, &n->int_val))
			error_at(c, sp, "case label is not a constant");
		{
			int isrange = 0;

			if (eat(c, PnDotDot))
				isrange = 1;
			else if (at(c, PnEllipsis)) {
				error_tok(c, peek(c),
					  "case ranges use '..' ('...' is only for varargs)");
				(void)eat(c, PnEllipsis);
				isrange = 1;
			}
			if (isrange) {
				n->b = type_expr(c, parse_expr(c));
				if (!eval_const(c, n->b, &hi))
					error_at(c, sp, "case range end is not a constant");
				if (hi < n->int_val)
					error_at(c, sp, "empty case range");
				/* stash high as NdLit in b for emit */
				n->b = node(NdLit, sp);
				n->b->int_val = hi;
				n->b->type = c->types.type_int;
			}
		}
		expect(c, PnColon, "':'");
		return n;
	}
	if (eatkw(c, KwDefault)) {
		if (switch_depth == 0)
			error_at(c, sp, "default label outside of switch");
		expect(c, PnColon, "':'");
		return node(NdDefault, sp);
	}
	if (eatkw(c, KwBreak)) {
		if (loop_depth == 0 && switch_depth == 0)
			error_at(c, sp, "break outside of loop or switch");
		expect(c, PnSemi, "';'");
		return node(NdBreak, sp);
	}
	if (eatkw(c, KwContinue)) {
		if (loop_depth == 0)
			error_at(c, sp, "continue outside of loop");
		expect(c, PnSemi, "';'");
		return node(NdContinue, sp);
	}
	if (eatkw(c, KwPool)) {
		Tok* id;
		Symbol* ps;
		Node *blk, *decl, *def, *call, *meth, *nm;
		Initializer* in;

		if (peek(c)->kind != TkIdent) {
			error_tok(c, peek(c), "expected pool name");
			return node(NdSkip, sp);
		}
		id = take(c);
		if (!at(c, PnLbrace)) {
			error_tok(c, peek(c), "expected '{' after pool name");
			return node(NdSkip, sp);
		}
		symbol_push_block(c);
		blk = node(NdBlock, sp);
		blk->int_val = c->syms.block;
		blk->scope = c->syms.current_scope;
		c->syms.current_scope = blk;
		pool_stmt_depth++;
		ps = symbol_define(c, id->s, SkVar, c->types.type_pool, StLocal, id->span);
		decl = node(NdDecl, id->span);
		decl->symbol = ps;
		decl->type = c->types.type_pool;
		in = xmalloc(sizeof(*in));
		memset(in, 0, sizeof(*in));
		in->is_list = 1;
		decl->init = in;
		node_add(blk, decl);
		/* defer p.free(); — typecheck now so Pool.free lowers to __modc_pool_free. */
		nm = mknames(ps, id->span);
		meth = node(NdMethod, id->span);
		meth->a = nm;
		meth->s = xstrdup("free");
		call = node1(NdCall, id->span, meth);
		call = type_expr(c, call);
		def = node(NdDefer, id->span);
		def->scope = blk;
		def->a = call;
		node_add(blk, def);
		take(c); /* { */
		while (!at(c, PnRbrace) && peek(c)->kind != TkEof && !c->diag.fatal) {
			n = parse_stmt(c);
			if (n)
				node_add(blk, n);
		}
		expect(c, PnRbrace, "'}'");
		pool_stmt_depth--;
		c->syms.current_scope = blk->scope;
		symbol_pop_block(c);
		return blk;
	}
	if (eatkw(c, KwDefer)) {
		n = node(NdDefer, sp);
		n->scope = c->syms.current_scope;
		n->a = parse_stmt(c);
		if (defer_has_control(n->a))
			error_at(c, sp,
				 "deferred statement cannot contain a control transfer or another defer");
		return n;
	}
	if (eatkw(c, KwReturn)) {
		n = node(NdReturn, sp);
		if (!at(c, PnSemi)) {
			Type* rt;

			rt = c->syms.current_fn && c->syms.current_fn->type ? c->syms.current_fn->type->base : NULL;
			if (at(c, PnLparen) && rt && is_tuple(rt))
				n->a = parse_tuple_lit(c, rt, sp);
			else
				n->a = type_expr(c, parse_expr(c));
			if (n->a && rt && !is_tuple(rt)) {
				n->a = apply_implicit_conversions(c, rt, n->a);
				check_implicit_conv(c, sp, rt, n->a);
			}
		}
		expect(c, PnSemi, "';'");
		return n;
	}
	if (eatkw(c, KwGoto)) {
		if (peek(c)->kind != TkIdent) {
			error_tok(c, peek(c), "expected label");
			expect(c, PnSemi, "';'");
			return node(NdSkip, sp);
		}
		t = take(c);
		s = symbol_define(c, t->s, SkLabel, NULL, StNone, t->span);
		n = node(NdGoto, sp);
		n->s = t->s;
		n->symbol = s;
		n->scope = c->syms.current_scope;
		expect(c, PnSemi, "';'");
		return n;
	}
	if (peek(c)->kind == TkIdent && peekn(c, 1)->kind == TkPunct && peekn(c, 1)->punct == PnColon) {
		t = take(c);
		take(c); /* : */
		s = symbol_define(c, t->s, SkLabel, NULL, StNone, t->span);
		if (s->defined)
			error_at(c, t->span, "duplicate label '%s'", t->s);
		else {
			s->defined = 1;
			s->label_scope = c->syms.current_scope;
			s->span = t->span;
		}
		n = node(NdLabel, sp);
		n->s = t->s;
		n->symbol = s;
		n->scope = c->syms.current_scope;
		n->a = parse_stmt(c);
		return n;
	}
	if (eat(c, PnSemi))
		return node(NdSkip, sp);
	n = type_expr(c, parse_expr(c));
	type_reject_pending_overload(c, n);
	expect(c, PnSemi, "';'");
	(void)d;
	return n;
}

// Infer array bound from initializer when declared as T a[].
static void
finish_array_from_init(Compiler* c, Type** pt, Initializer* in) {
	Type* t;
	int64_t len, i, idx;
	int64_t pos;

	t = *pt;
	if (t == NULL || t->kind != TyArray)
		return;
	/* Sole #embed inside braces acts like a string-style whole-array init. */
	if (in && in->is_list && in->items_len == 1 && !in->items[0].is_list &&
	    in->items[0].expr && in->items[0].expr->kind == NdStr &&
	    in->items[0].expr->is_embed) {
		in->expr = in->items[0].expr;
		in->is_list = 0;
		free(in->items);
		in->items = NULL;
		in->items_len = 0;
	}
	if (t->len >= 0)
		return;
	len = 0;
	if (in && in->is_list) {
		pos = 0;
		for (i = 0; i < in->items_len; i++) {
			if (in->items[i].designator == IdIndexEq) {
				idx = in->items[i].index + 1;
				pos = idx;
				if (idx > len)
					len = idx;
			} else {
				pos++;
				if (pos > len)
					len = pos;
			}
		}
		*pt = type_array(c, t->base, len);
	} else if (in && in->expr && in->expr->kind == NdStr)
		*pt = type_array(c, t->base, in->expr->type ? in->expr->type->len : 1);
	(void)c;
}

typedef struct InitRange InitRange;
struct InitRange {
	int off, len;
	Span span;
};

typedef struct InitCheck InitCheck;
struct InitCheck {
	InitRange* ranges;
	int len, cap;
	Span declspan;
};

static Span
init_span(Initializer* in, Span fallback) {
	if (in && in->expr)
		return in->expr->span;
	return fallback;
}

static void
init_record_range(Compiler* c, InitCheck* ck, int off, int len, Span sp) {
	int i;

	if (len <= 0)
		return;
	for (i = 0; i < ck->len; i++)
		if (off < ck->ranges[i].off + ck->ranges[i].len &&
		    ck->ranges[i].off < off + len) {
			error_at(c, sp, "subobject is initialized more than once");
			return;
		}
	if (ck->len >= ck->cap) {
		ck->cap = ck->cap ? ck->cap * 2 : 8;
		ck->ranges = xrealloc(ck->ranges,
				     (size_t)ck->cap * sizeof(*ck->ranges));
	}
	ck->ranges[ck->len].off = off;
	ck->ranges[ck->len].len = len;
	ck->ranges[ck->len].span = sp;
	ck->len++;
}

static Type*
init_field_type(Compiler* c, Type* t, Initializer* in, int* off,
		int* cursor, Span sp) {
	Field *f, *outer;
	Type* cur;
	int i, inner, pos;

	if (!is_aggr(t)) {
		error_at(c, sp, "field designator for non-aggregate type");
		return NULL;
	}
	cur = t;
	*off = 0;
	*cursor = 0;
	for (i = 0; i < in->fields_len; i++) {
		if (!is_aggr(cur)) {
			error_at(c, sp, "field designator passes through non-aggregate type");
			return NULL;
		}
		f = find_field(cur, in->fields[i], &inner);
		if (f == NULL) {
			error_at(c, sp, "no field named %s in initializer",
				 in->fields[i]);
			return NULL;
		}
		if (i == 0) {
			for (outer = cur->fields, pos = 0; outer; outer = outer->next, pos++) {
				if ((outer->name && strcmp(outer->name, in->fields[i]) == 0) ||
				    (!outer->name && is_aggr(outer->type) &&
				     find_field(outer->type, in->fields[i], NULL))) {
					*cursor = pos + 1;
					break;
				}
			}
		}
		*off += inner;
		cur = f->type;
	}
	return cur;
}

static void
validate_initializer_rec(Compiler* c, Type* t, Initializer* in, int base,
			 InitCheck* ck) {
	Initializer* it;
	Field* f;
	Type* child;
	Span sp;
	int i, j, next, off, cursor, nfields;

	if (t == NULL || in == NULL)
		return;
	sp = init_span(in, ck->declspan);
	if (!in->is_list) {
		int64_t zero;

		if (in->expr == NULL)
			return;
		if ((is_aggr(t) || t->kind == TyArray) &&
		    eval_const(c, in->expr, &zero) && zero == 0) {
			init_record_range(c, ck, base, type_size(c, t), sp);
			return;
		}
		if (t->kind == TyArray) {
			if (in->expr->kind != NdStr || t->base == NULL ||
			    type_size(c, t->base) != 1)
				error_at(c, sp, "array initializer must be a compatible string or list");
			else {
				int64_t dstlen, srclen;

				dstlen = t->len;
				srclen = in->expr->type ? in->expr->type->len : 1;
				if (in->expr->is_embed) {
					if (dstlen >= 0 && srclen > dstlen)
						error_at(c, sp, "embedded resource is too large for array");
				} else {
					/* C permits `char a[2] = "hi"` with the final NUL omitted. */
					if (dstlen >= 0 && srclen > dstlen + 1)
						error_at(c, sp, "string literal is too long for array");
				}
				init_record_range(c, ck, base, type_size(c, t), sp);
			}
			return;
		}
		in->expr = apply_implicit_conversions(c, t, in->expr);
		check_implicit_conv(c, sp, t, in->expr);
		init_record_range(c, ck, base, type_size(c, t), sp);
		return;
	}
	if (!is_aggr(t) && t->kind != TyArray) {
		int64_t zero;

		if (in->items_len > 1)
			error_at(c, sp, "excess elements in scalar initializer");
		if (in->items_len == 1 && t->kind == TyEnum &&
		    in->items[0].expr &&
		    eval_const(c, in->items[0].expr, &zero) && zero == 0) {
			init_record_range(c, ck, base, type_size(c, t),
					  init_span(&in->items[0], ck->declspan));
			return;
		}
		if (in->items_len > 0)
			validate_initializer_rec(c, t, &in->items[0], base, ck);
		return;
	}
	nfields = 0;
	for (f = t->fields; f; f = f->next)
		nfields++;
	next = 0;
	for (i = 0; i < in->items_len; i++) {
		it = &in->items[i];
		sp = init_span(it, ck->declspan);
		off = 0;
		child = NULL;
		if (it->designator == IdIndexEq) {
			if (t->kind != TyArray) {
				error_at(c, sp, "array designator for non-array type");
				continue;
			}
			if (it->index < 0 || (t->len >= 0 && it->index >= t->len)) {
				error_at(c, sp, "array designator index %" PRId64
					 " is outside array bound %" PRId64,
					 it->index, t->len);
				continue;
			}
			off = (int)(it->index * type_size(c, t->base));
			child = t->base;
			next = (int)it->index + 1;
		} else if (it->designator == IdFieldDot) {
			child = init_field_type(c, t, it, &off, &cursor, sp);
			if (child == NULL)
				continue;
			next = cursor;
		} else if (t->kind == TyArray) {
			if (t->len >= 0 && next >= t->len) {
				error_at(c, sp, "excess elements in array initializer");
				continue;
			}
			off = next * type_size(c, t->base);
			child = t->base;
			next++;
		} else {
			if (next >= nfields) {
				error_at(c, sp, "excess elements in aggregate initializer");
				continue;
			}
			for (f = t->fields, j = 0; f && j < next; j++)
				f = f->next;
			child = f->type;
			off = f->offset;
			next++;
		}
		validate_initializer_rec(c, child, it, base + off, ck);
	}
}

static void
validate_initializer(Compiler* c, Type* t, Initializer* in, Span sp) {
	InitCheck ck;

	memset(&ck, 0, sizeof(ck));
	ck.declspan = sp;
	validate_initializer_rec(c, t, in, 0, &ck);
	free(ck.ranges);
}

// Parse `auto name = expr;` and define the local with inferred type.
static void
parse_auto_local(Compiler* c, Node* blk, Span sp, unsigned attrs) {
	char* name;
	Type* ty;
	Symbol* s;
	Node* d;
	Initializer* in;

	eatkw(c, KwAuto);
	if (peek(c)->kind != TkIdent) {
		error_tok(c, peek(c), "expected identifier");
		return;
	}
	name = take(c)->s;
	expect(c, PnEq, "'='");
	d = node(NdDecl, sp);
	d->init = parse_init(c);
	in = d->init;
	if (in == NULL || in->is_list || in->expr == NULL || in->expr->type == NULL) {
		error_at(c, sp, "auto requires an expression initializer with a known type");
		expect(c, PnSemi, "';'");
		return;
	}
	ty = decay(c, in->expr->type);
	s = symbol_define(c, name, SkVar, ty, StLocal, sp);
	apply_decl_attrs(c, s, attrs);
	d->symbol = s;
	d->type = ty;
	expect(c, PnSemi, "';'");
	node_add(blk, d);
}

// Parse one local variable declaration and append it to a block.
static void
parse_local_decl_attrs(Compiler* c, Node* blk, unsigned attrs) {
	int storage, saw, isoverload, errors;
	Type *base, *ty;
	char* name;
	Symbol* s;
	Node* d;
	Span sp;

	sp = peek(c)->span;
	if (atkw(c, KwStaticAssert)) {
		parse_static_assert(c);
		return;
	}
	if (peek_destruct_decl(c)) {
		node_add(blk, parse_destruct_decl(c, sp, atkw(c, KwAuto)));
		return;
	}
	if (peek_auto_local(c)) {
		parse_auto_local(c, blk, sp, attrs);
		return;
	}
	isoverload = 0;
	if (eatkw(c, KwOverload))
		isoverload = 1;
	storage = StNone;
	saw = 0;
	pending_decl_attrs = 0;
	errors = c->diag.error_count;
	base = parse_declspec(c, &storage, &saw);
	attrs |= pending_decl_attrs;
	pending_decl_attrs = 0;
	attrs |= parse_attr_seq(c);
	if (!saw && user_source(c, sp)) {
		if (c->diag.error_count == errors)
			error_missing_decl_type(c);
		skip_to_balance(c);
		return;
	}
	if (at(c, PnSemi)) {
		take(c);
		return;
	}
	name = NULL;
	ty = parse_declarator(c, base, &name, 0);
	for (;;) {
		if (name == NULL) {
			expect(c, PnSemi, "';'");
			return;
		}
		if (!is_func(ty) && ty && (is_aggr(ty) || ty->kind == TyEnum) && !ty->complete)
			error_at(c, sp, "incomplete type %s", type_name(ty));
		if (storage == StTypedef) {
			symbol_define(c, name, SkTypedef, ty, StTypedef, sp);
		} else if (is_func(ty)) {
			reject_user_prototype(c, sp);
			s = symbol_define_func(c, name, ty, storage == StNone ? StExtern : storage, sp, isoverload);
			apply_decl_attrs(c, s, attrs);
		} else {
			int st = storage == StStatic ? StStatic : StLocal;

			if (ty == c->types.type_pool && pool_stmt_depth == 0)
				error_at(c, sp,
					 "Pool variables must be created with 'pool name { ... }'");
			s = symbol_define(c, name, SkVar, ty, st, sp);
			apply_decl_attrs(c, s, attrs);
			d = node(NdDecl, sp);
			d->symbol = s;
			d->type = ty;
			if (eat(c, PnEq)) {
				d->init = parse_init(c);
				finish_array_from_init(c, &s->type, d->init);
				d->type = s->type;
				/* Scalar `T x = {e}` → same as `T x = e` for emission/checks.
				 * Skip enums: distinct enum types reject bare `0` as an expr. */
				if (d->init && d->init->is_list && s->type && !is_aggr(s->type) &&
				    s->type->kind != TyArray && s->type->kind != TyEnum &&
				    d->init->items_len == 1 && d->init->items[0].expr &&
				    !d->init->items[0].is_list) {
					d->init->expr = d->init->items[0].expr;
					d->init->is_list = 0;
					free(d->init->items);
					d->init->items = NULL;
					d->init->items_len = 0;
				}
				validate_initializer(c, s->type, d->init, sp);
			}
			require_local_init(c, sp, name, st, d->init);
			if (st == StStatic) {
				s->int_val = ++c->unit.static_seq;
				add_global(c, d);
			}
			node_add(blk, d);
		}
		if (!eat(c, PnComma)) {
			expect(c, PnSemi, "';'");
			return;
		}
		if (user_source(c, peek(c)->span)) {
			error_tok(c, peek(c), "%%C requires one variable declaration per line");
			skip_to_balance(c);
			return;
		}
		name = NULL;
		ty = parse_declarator(c, base, &name, 0);
	}
}

static void
parse_local_decl(Compiler* c, Node* blk) {
	parse_local_decl_attrs(c, blk, 0);
}

// Skip MSVC/Clang pragma operators used as free-standing statements in headers.
static int
eat_pragma_op(Compiler* c) {
	Tok* t;

	t = peek(c);
	if (t->kind != TkIdent || t->s == NULL)
		return 0;
	if (strcmp(t->s, "__pragma") != 0 && strcmp(t->s, "_Pragma") != 0)
		return 0;
	if (user_source(c, t->span))
		error_at(c, t->span, "%s is for headers only", t->s);
	take(c);
	skip_paren_group(c);
	return 1;
}

/* ---- declarations / unit ---- */

// Parse a top-level or in-function declaration or function definition.
static void
parse_decl_or_def(Compiler* c, int in_func) {
	int storage, saw, i, isoverload, ismethod, errors;
	Type *base, *ty, *recv_ty;
	char *name, *recv_name, *recv_tag;
	char* doc;
	Symbol *s, *ps;
	Node *fn, *body, *d;
	Span sp;
	unsigned attrs;

	while (eat_pragma_op(c))
		;
	/*
	 * Capture the pending doc before leading [[attrs]] / __declspec: the
	 * lexer attaches it to the first token (often `[[`), and attribute
	 * parsing would otherwise drop it (e.g. [[provides]] str_dup).
	 */
	doc = peek(c)->doc;
	peek(c)->doc = NULL;
	parse_decl_doc = &doc;
	pending_decl_attrs = 0;
	attrs = parse_attr_seq(c);
	while (eat_vendor_attr(c) || eat_attr_specifier(c, &attrs))
		;
	sp = peek(c)->span;
	isoverload = 0;
	ismethod = 0;
	recv_tag = NULL;
	recv_name = NULL;
	recv_ty = NULL;
	if (atkw(c, KwStaticAssert)) {
		parse_decl_doc = NULL;
		free(doc);
		parse_static_assert(c);
		return;
	}
	if (eatkw(c, KwOverload))
		isoverload = 1;
	if (at(c, PnSemi)) {
		free(doc);
		take(c);
		return;
	}
	storage = StNone;
	saw = 0;
	pending_decl_attrs = 0;
	errors = c->diag.error_count;
	if (at(c, PnLparen) && peek_tuple_type(c)) {
		base = parse_tuple_type(c);
		saw = 1;
	} else {
		base = parse_declspec(c, &storage, &saw);
		attrs |= pending_decl_attrs;
		pending_decl_attrs = 0;
		/* `static (T, U) f(...)` — storage class precedes the tuple type. */
		if (at(c, PnLparen) && peek_tuple_type(c)) {
			base = parse_tuple_type(c);
			saw = 1;
		}
	}
	attrs |= parse_attr_seq(c);
	/* Anon-enum attach runs inside parse_declspec; stop sharing doc now. */
	parse_decl_doc = NULL;
	if (!saw && user_source(c, sp)) {
		if (c->diag.error_count == errors)
			error_missing_decl_type(c);
		free(doc);
		skip_to_balance(c);
		return;
	}
	/*
	 * Tag-only defs (`struct Point { … };` / `enum Color { … };`) have no
	 * declarator name — attach the pending doc to the SkTag instead of
	 * dropping it on ';'.
	 */
	if (at(c, PnSemi)) {
		if (doc && !in_func && c->syms.block == 0 && storage != StStatic && base &&
		    base->tag && base->tag[0] &&
		    (base->kind == TyStruct || base->kind == TyUnion ||
		     base->kind == TyEnum)) {
			s = symbol_lookup_tag(c, base->tag);
			if (s && s->type == base && (s->doc == NULL || s->doc[0] == 0)) {
				s->doc = doc;
				doc = NULL;
			}
		}
		free(doc);
		take(c);
		return;
	}
	name = NULL;
	if (peek_method_decl(c)) {
		ismethod = 1;
		if (in_func || c->syms.block != 0) {
			free(doc);
			error_at(c, sp, "methods must have file scope");
			skip_to_balance(c);
			return;
		}
		if (isoverload) {
			free(doc);
			error_at(c, sp, "methods cannot be overload");
			skip_to_balance(c);
			return;
		}
		base = parse_method_ret_prefix(c, base);
		ty = parse_method_declarator(c, base, &name, &recv_name, &recv_ty, &recv_tag);
	} else
		ty = parse_declarator(c, base, &name, 1);
	if (name == NULL) {
		free(doc);
		if (!eat(c, PnSemi)) {
			error_tok(c, peek(c), "expected declaration");
			skip_to_balance(c);
		}
		return;
	}
	if (storage == StTypedef) {
		for (;;) {
			s = symbol_define(c, name, SkTypedef, ty, StTypedef, sp);
			if (!in_func && c->syms.block == 0 && storage != StStatic && doc) {
				s->doc = doc;
				doc = NULL;
			}
			if (!eat(c, PnComma)) {
				free(doc);
				expect(c, PnSemi, "';'");
				return;
			}
			if (user_source(c, peek(c)->span)) {
				free(doc);
				error_tok(c, peek(c), "%%C requires one variable declaration per line");
				skip_to_balance(c);
				return;
			}
			name = NULL;
			ty = parse_declarator(c, base, &name, 1);
			if (name == NULL) {
				free(doc);
				expect(c, PnSemi, "';'");
				return;
			}
		}
	}
	if (is_func(ty) && at(c, PnLbrace)) {
		if (eat(c, PnComma)) {
			free(doc);
			error_tok(c, peek(c), "%%C requires one variable declaration per line");
			skip_to_balance(c);
			return;
		}
		if (ismethod) {
			s = symbol_find_method(c, recv_ty, recv_tag, name, ty);
			if (s == NULL)
				s = symbol_define_method(c, name, recv_ty, recv_tag, ty, storage, sp);
			else {
				if (s->defined)
					error_at(c, sp, "redefinition of method %s", name);
				/* Keep prescanned Type* so earlier call sites share the same type. */
				if (s->type)
					ty = s->type;
				else
					s->type = ty;
			}
		} else {
			if (!c->opt.iface_import && user_source(c, sp))
				symbol_check_foreign_definition(c, name, sp);
			s = find_prescan_func(c, name, ty, isoverload);
			if (s == NULL)
				s = symbol_define_func(c, name, ty, storage, sp, isoverload);
			else {
				if (s->defined)
					error_at(c, sp, "redefinition of %s", name);
				if (s->type)
					ty = s->type;
				else
					s->type = ty;
			}
		}
		s->defined = 1;
		apply_decl_attrs(c, s, attrs);
		if (!in_func && c->syms.block == 0 && storage != StStatic)
			s->doc = doc;
		else
			free(doc);
		if (storage == StStatic && s->linkname == NULL && !ismethod) {
			char buf[160];

			snprintf(buf, sizeof(buf), "__f%d_%s", ++c->unit.static_seq, name);
			s->linkname = xstrdup(buf);
		}
		/*
		 * parse_only (FPC-style): keep the signature, skip the body.
		 * Used by modc check / API export refresh — bodies are typechecked
		 * on build (or when parse_only is clear).
		 */
		if (c->opt.parse_only) {
			skip_braced(c);
			fn = node(NdFunc, sp);
			fn->symbol = s;
			fn->type = ty;
			fn->a = NULL;
			s->node = fn;
			add_func(c, fn);
			(void)in_func;
			return;
		}
		c->syms.current_fn = s;
		symbol_push_block(c);
		for (i = 0; i < ty->params_len; i++) {
			if (ty->param_names && ty->param_names[i]) {
				ps = symbol_define(c, ty->param_names[i], SkVar, ty->params[i], StParam, sp);
				if (ty->param_array && ty->param_array[i])
					ps->array_param = 1;
				if (ty->param_fixed_len)
					ps->param_fixed_len = ty->param_fixed_len[i];
				else
					ps->param_fixed_len = -1;
				if (ty->param_maybe_unused && ty->param_maybe_unused[i])
					ps->maybe_unused = 1;
			}
		}
		body = parse_compound(c, 1);
		symbol_pop_block(c);
		fn = node(NdFunc, sp);
		fn->symbol = s;
		fn->type = ty;
		fn->a = body;
		s->node = fn;
		add_func(c, fn);
		c->syms.current_fn = NULL;
		(void)in_func;
		return;
	}
	for (;;) {
		if (is_func(ty)) {
			s = define_func_prototype(c, name, ty, storage, sp, isoverload, ismethod,
						  recv_ty, recv_tag);
			apply_decl_attrs(c, s, attrs);
			if (!in_func && c->syms.block == 0 && storage != StStatic && doc) {
				s->doc = doc;
				doc = NULL;
			}
			(void)s;
		} else {
			s = symbol_define(c, name, SkVar, ty, storage, sp);
			apply_decl_attrs(c, s, attrs);
			if (!in_func && c->syms.block == 0 && storage != StStatic && doc) {
				s->doc = doc;
				doc = NULL;
			}
			d = node(NdDecl, sp);
			d->symbol = s;
			d->type = ty;
			if (eat(c, PnEq)) {
				d->init = parse_init(c);
				finish_array_from_init(c, &s->type, d->init);
				d->type = s->type;
				s->type = d->type;
				s->defined = 1;
				validate_initializer(c, s->type, d->init, sp);
			}
			if (c->syms.block == 0)
				add_global(c, d);
		}
		if (!eat(c, PnComma)) {
			free(doc);
			expect(c, PnSemi, "';'");
			return;
		}
		if (user_source(c, peek(c)->span) || ismethod) {
			free(doc);
			error_tok(c, peek(c), "%%C requires one variable declaration per line");
			skip_to_balance(c);
			return;
		}
		name = NULL;
		ty = parse_declarator(c, base, &name, 1);
		if (name == NULL) {
			free(doc);
			expect(c, PnSemi, "';'");
			return;
		}
	}
}

static void parse_local_decl(Compiler* c, Node* blk);
static void parse_decl_or_def(Compiler* c, int in_func);
static void prescan_toplevel(Compiler* c);

/* ---- prescan ---- */


/* Prefer Ident in (*Name) for function-pointer typedefs; else last depth-0 Ident. */
static char*
typedef_declarator_name(Tok* toks, int start, int end) {
	int i, d, brace, after_star;
	char *last0, *fp;
	Tok* t;

	d = 0;
	brace = 0;
	after_star = 0;
	last0 = NULL;
	fp = NULL;
	for (i = start; i < end; i++) {
		t = &toks[i];
		if (t->kind == TkPunct) {
			if (t->punct == PnLbrace) {
				brace++;
				after_star = 0;
			} else if (t->punct == PnRbrace) {
				brace--;
				after_star = 0;
			} else if (t->punct == PnLparen || t->punct == PnLbrack) {
				d++;
				after_star = 0;
			} else if (t->punct == PnRparen || t->punct == PnRbrack) {
				d--;
				after_star = 0;
			} else if (t->punct == PnStar && d == 1 && brace == 0)
				after_star = 1;
			else if (t->punct == PnSemi && d == 0 && brace == 0)
				break;
			else
				after_star = 0;
			continue;
		}
		if (t->kind == TkIdent && t->s) {
			/* Ignore idents inside a struct/union body; *field is not (*fn). */
			if (brace != 0) {
				after_star = 0;
				continue;
			}
			if (d == 0)
				last0 = t->s;
			else if (d == 1 && after_star) {
				/*
				 * First (*Name) wins. Later *param in the prototype
				 * (e.g. typedef void (*Fn)(T *buf)) must not replace Name.
				 */
				if (fp == NULL)
					fp = t->s;
				after_star = 0;
			} else
				after_star = 0;
			continue;
		}
		after_star = 0;
	}
	return fp ? fp : last0;
}

// Register incomplete tags / typedef stubs from user tokens so later files can
// name types before their defining file is type-prescanned.
void
prescan_unit_type_names(Compiler* c) {
	int i, depth, d, n;
	Tok *t, *n1;
	char* last;
	Span sp;
	Symbol* s;
	Type *ty, *tagged;

	n = c->lex.tokens_len;
	depth = 0;
	for (i = 0; i < n; i++) {
		int tag_storage;

		t = &c->lex.tokens[i];
		if (t->kind == TkPunct) {
			if (t->punct == PnLbrace)
				depth++;
			else if (t->punct == PnRbrace)
				depth--;
			continue;
		}
		if (depth != 0)
			continue;
		if (!user_source(c, t->span))
			continue;
		tag_storage = StNone;
		if (t->kind == TkKw && t->kw == KwStatic) {
			n1 = (i + 1 < n) ? &c->lex.tokens[i + 1] : NULL;
			if (n1 && n1->kind == TkKw &&
			    (n1->kw == KwStruct || n1->kw == KwUnion || n1->kw == KwEnum)) {
				tag_storage = StStatic;
				t = n1;
				i++;
			} else
				continue;
		}
		if (t->kind == TkKw && (t->kw == KwStruct || t->kw == KwUnion || t->kw == KwEnum)) {
			n1 = (i + 1 < n) ? &c->lex.tokens[i + 1] : NULL;
			if (n1 && n1->kind == TkIdent && n1->s)
				(void)type_struct(c, t->kw == KwUnion ? TyUnion : (t->kw == KwEnum ? TyEnum : TyStruct),
						  n1->s, n1->span, tag_storage);
			continue;
		}
		if (t->kind != TkKw || t->kw != KwTypedef)
			continue;
		sp = t->span;
		last = NULL;
		tagged = NULL;
		d = 0;
		{
			int start;

			start = i + 1;
			for (i++; i < n; i++) {
				n1 = &c->lex.tokens[i];
				if (n1->kind == TkPunct) {
					if (n1->punct == PnLbrace || n1->punct == PnLparen || n1->punct == PnLbrack)
						d++;
					else if (n1->punct == PnRbrace || n1->punct == PnRparen || n1->punct == PnRbrack)
						d--;
					else if (n1->punct == PnSemi && d == 0)
						break;
				}
				if (d == 0 && n1->kind == TkKw &&
				    (n1->kw == KwStruct || n1->kw == KwUnion || n1->kw == KwEnum)) {
					Tok* n2 = (i + 1 < n) ? &c->lex.tokens[i + 1] : NULL;
					if (n2 && n2->kind == TkIdent && n2->s) {
						int k = n1->kw == KwUnion ? TyUnion : (n1->kw == KwEnum ? TyEnum : TyStruct);
						tagged = type_struct(c, k, n2->s, n2->span, StNone);
					}
				}
			}
			last = typedef_declarator_name(c->lex.tokens, start, i);
		}
		if (last == NULL)
			continue;
		s = symbol_lookup(c, last);
		if (s && (s->kind == SkTypedef || s->kind == SkTag))
			continue;
		if (tagged)
			ty = tagged;
		else {
			/*
			 * Untagged typedef (int, (*fn), …): do not type_struct(last) —
			 * that installs SkTag last and then SkTypedef collides on the
			 * real typedef in the bodies pass ("redefinition of last").
			 */
			ty = type_new(c, TyStruct);
			ty->complete = 0;
		}
		(void)symbol_define(c, last, SkTypedef, ty, StTypedef, sp);
	}
}

// Reject impossible declaration starts before parsing any type bodies.
void
prescan_unit_decl_starts(Compiler* c) {
	c->lex.pos = 0;
	while (peek(c)->kind != TkEof && !c->diag.fatal) {
		int pos = c->lex.pos;

		if (eat(c, PnSemi))
			continue;
		while (eat_pragma_op(c))
			;
		while (eat_attr_specifier(c, NULL))
			;
		while (is_storage(c) || atkw(c, KwConst)) {
			int is_const = atkw(c, KwConst);
			take(c);
			if (is_const)
				eat(c, PnQuestion);
			while (eat_attr_specifier(c, NULL))
				;
		}
		if (user_source(c, peek(c)->span) && peek(c)->kind == TkIdent) {
			Tok* next = peekn(c, 1);

			if (next->kind != TkIdent && next->kind != TkKw &&
			    !(next->kind == TkPunct &&
			      (next->punct == PnStar || next->punct == PnLbrack ||
			       next->punct == PnLparen || next->punct == PnSemi ||
			       next->punct == PnEq))) {
				if (next->kind == TkString)
					error_tok(c, next, "unexpected string literal in declaration");
				else
					error_tok(c, next, "expected declarator after '%s'", peek(c)->s);
			}
		}
		c->lex.pos = pos;
		skip_toplevel_semi(c);
	}
}

// Parse typedefs and tag definitions (bodies); stubs should already exist.
void
prescan_unit_type_bodies(Compiler* c) {
	c->lex.pos = 0;
	while (peek(c)->kind != TkEof && !c->diag.fatal) {
		if (at(c, PnSemi)) {
			take(c);
			continue;
		}
		while (eat_pragma_op(c))
			;
		if (!c->opt.iface_import && user_source(c, peek(c)->span) &&
		    peek(c)->kind == TkIdent && ms_int_type(c, peek(c)->s) == NULL &&
		    !is_typename(c) && symbol_lookup(c, peek(c)->s) == NULL &&
		    !is_vendor_attr_ident(peek(c)->s) && strcmp(peek(c)->s, "Slice") != 0) {
			error_missing_decl_type(c);
			break;
		}
		if (atkw(c, KwStaticAssert)) {
			parse_static_assert(c);
			continue;
		}
		if (atkw(c, KwTypedef) || atkw(c, KwStruct) || atkw(c, KwUnion) || atkw(c, KwEnum)) {
			int err0 = c->diag.error_count;

			parse_decl_or_def(c, 0);
			/* Only resync when the next token is not already a new decl. */
			if (c->diag.error_count > err0 && peek(c)->kind != TkEof &&
			    !is_typename(c) && !is_storage(c) && !atkw(c, KwTypedef) &&
			    !atkw(c, KwStruct) && !atkw(c, KwUnion) && !atkw(c, KwEnum) &&
			    !atkw(c, KwStaticAssert))
				skip_to_balance(c);
			continue;
		}
		if (atkw(c, KwStatic) || atkw(c, KwExtern)) {
			int pos0 = c->lex.pos;

			take(c);
			if (atkw(c, KwStruct) || atkw(c, KwUnion) || atkw(c, KwEnum)) {
				int err0 = c->diag.error_count;

				c->lex.pos = pos0;
				parse_decl_or_def(c, 0);
				if (c->diag.error_count > err0 && peek(c)->kind != TkEof &&
				    !is_typename(c) && !is_storage(c) && !atkw(c, KwTypedef) &&
				    !atkw(c, KwStruct) && !atkw(c, KwUnion) && !atkw(c, KwEnum) &&
				    !atkw(c, KwStaticAssert))
					skip_to_balance(c);
				continue;
			}
			c->lex.pos = pos0;
		}
		skip_toplevel_semi(c);
	}
}

// Second pass: file-scope function / method signatures (bodies skipped).
void
prescan_unit_funcs(Compiler* c) {
	c->lex.pos = 0;
	while (peek(c)->kind != TkEof && !c->diag.fatal) {
		if (at(c, PnSemi)) {
			take(c);
			continue;
		}
		{
			int err0 = c->diag.error_count;

			prescan_toplevel(c);
			if (c->diag.error_count > err0 && peek(c)->kind != TkEof &&
			    !is_typename(c) && !is_storage(c) && !atkw(c, KwTypedef) &&
			    !atkw(c, KwStruct) && !atkw(c, KwUnion) && !atkw(c, KwEnum) &&
			    !atkw(c, KwStaticAssert) &&
			    !atkw(c, KwOverload))
				skip_to_balance(c);
		}
	}
}

// True when a typedef declaration's name is already in the symbol table.
static int
typedef_decl_names_known(Compiler* c) {
	int pos0, start, end, depth;
	char* last;
	Tok* t;
	Symbol* s;

	pos0 = c->lex.pos;
	take(c); /* typedef */
	start = c->lex.pos;
	depth = 0;
	while (peek(c)->kind != TkEof) {
		t = peek(c);
		if (t->kind == TkPunct) {
			if (t->punct == PnLparen || t->punct == PnLbrack || t->punct == PnLbrace)
				depth++;
			else if (t->punct == PnRparen || t->punct == PnRbrack || t->punct == PnRbrace)
				depth--;
			else if (t->punct == PnSemi && depth == 0) {
				take(c);
				break;
			}
		}
		take(c);
		if (c->diag.fatal)
			break;
	}
	end = c->lex.pos;
	last = typedef_declarator_name(c->lex.tokens, start, end);
	if (last == NULL) {
		c->lex.pos = pos0;
		return 0;
	}
	s = symbol_lookup(c, last);
	if (s && (s->kind == SkTypedef || (s->kind == SkTag && s->type && s->type->complete)))
		return 1;
	c->lex.pos = pos0;
	return 0;
}

// Skip a complete tag/typedef declaration if already parsed in prescan.
static int
skip_parsed_type_decl(Compiler* c) {
	Tok* t;
	Symbol* s;
	int pos0;
	int is_enum;

	if (!(atkw(c, KwStatic) || atkw(c, KwExtern) || atkw(c, KwStruct) || atkw(c, KwUnion) ||
	      atkw(c, KwEnum))) {
		if (atkw(c, KwTypedef) && typedef_decl_names_known(c))
			return 1;
		return 0;
	}
	pos0 = c->lex.pos;
	if (atkw(c, KwStatic) || atkw(c, KwExtern)) {
		take(c);
		if (!(atkw(c, KwStruct) || atkw(c, KwUnion) || atkw(c, KwEnum))) {
			c->lex.pos = pos0;
			return 0;
		}
	}
	is_enum = atkw(c, KwEnum);
	take(c); /* struct / union / enum */
	/* SDK: struct __declspec(deprecated(...)) Tag { ... }; */
	while (eat_vendor_attr(c) || eat_attr_specifier(c, NULL))
		;
	t = peek(c);
	if (t->kind == TkIdent && t->s) {
		s = symbol_lookup_tag(c, t->s);
		if (s && s->type && s->type->complete) {
			c->lex.pos = pos0;
			skip_toplevel_semi(c);
			return 1;
		}
	} else if (is_enum) {
		/* C23 `enum : type` before `{` (anonymous or after skipping tag). */
		if (at(c, PnColon)) {
			take(c);
			(void)parse_typename(c);
		}
		if (at(c, PnLbrace)) {
			/*
			 * Anonymous enum { A, ... }: no tag to look up. Prescan already
			 * defined the enumerators - skip so main parse does not
			 * report "redefinition of A".
			 */
			t = peekn(c, 1);
			if (t && t->kind == TkIdent && t->s) {
				s = symbol_lookup(c, t->s);
				if (s && s->kind == SkEnumCon && s->block == c->syms.block) {
					c->lex.pos = pos0;
					skip_toplevel_semi(c);
					return 1;
				}
			}
		}
	}
	c->lex.pos = pos0;
	if (atkw(c, KwTypedef) && typedef_decl_names_known(c))
		return 1;
	return 0;
}

// Register file-scope function signatures without parsing bodies.
// Leave Tok.doc alone — the main parse attaches docs to symbols.
static void
prescan_toplevel(Compiler* c) {
	int pos0, storage, saw, isoverload, ismethod;
	Type *base, *ty, *recv_ty;
	char *name, *recv_name, *recv_tag;
	Symbol* s;
	Span sp;
	unsigned attrs;

	pos0 = c->lex.pos;
	sp = peek(c)->span;
	isoverload = 0;
	ismethod = 0;
	recv_tag = NULL;
	recv_name = NULL;
	recv_ty = NULL;
	if (atkw(c, KwStaticAssert)) {
		parse_static_assert(c);
		return;
	}
	if (eatkw(c, KwOverload))
		isoverload = 1;
	if (at(c, PnSemi)) {
		take(c);
		return;
	}
	/*
	 * Leading __pragma / __declspec must not hide a following typedef/tag
	 * from the skip path — otherwise parse_declspec probes the enum/struct
	 * body, defines enumerators, then rewind+skip leaves them allocated and
	 * the main parse redefines them (Windows excpt.h / _CRT_BEGIN_C_HEADER).
	 */
	while (eat_pragma_op(c))
		;
	attrs = parse_attr_seq(c);
	while (eat_vendor_attr(c) || eat_attr_specifier(c, &attrs))
		;
	if (atkw(c, KwTypedef) || atkw(c, KwStruct) || atkw(c, KwUnion) || atkw(c, KwEnum)) {
		skip_toplevel_semi(c);
		return;
	}
	if (atkw(c, KwStatic) || atkw(c, KwExtern)) {
		int p0 = c->lex.pos;

		take(c);
		if (atkw(c, KwStruct) || atkw(c, KwUnion) || atkw(c, KwEnum)) {
			c->lex.pos = p0;
			skip_toplevel_semi(c);
			return;
		}
		c->lex.pos = p0;
	}
	storage = StNone;
	saw = 0;
	pending_decl_attrs = 0;
	if (at(c, PnLparen) && peek_tuple_type(c)) {
		base = parse_tuple_type(c);
		saw = 1;
	} else {
		base = parse_declspec(c, &storage, &saw);
		attrs |= pending_decl_attrs;
		pending_decl_attrs = 0;
		if (at(c, PnLparen) && peek_tuple_type(c)) {
			base = parse_tuple_type(c);
			saw = 1;
		}
	}
	attrs |= parse_attr_seq(c);
	if (at(c, PnSemi)) {
		take(c);
		return;
	}
	name = NULL;
	if (peek_method_decl(c)) {
		ismethod = 1;
		base = parse_method_ret_prefix(c, base);
		ty = parse_method_declarator(c, base, &name, &recv_name, &recv_ty, &recv_tag);
	} else
		ty = parse_declarator(c, base, &name, 1);
	if (name == NULL || !is_func(ty)) {
		c->lex.pos = pos0;
		skip_toplevel_semi(c);
		return;
	}
	if (eat(c, PnComma)) {
		c->lex.pos = pos0;
		skip_toplevel_semi(c);
		return;
	}
	if (storage == StTypedef) {
		c->lex.pos = pos0;
		skip_toplevel_semi(c);
		return;
	}
	if (at(c, PnLbrace)) {
		if (ismethod)
			s = symbol_define_method(c, name, recv_ty, recv_tag, ty, storage, sp);
		else {
			if (!c->opt.iface_import && user_source(c, sp))
				symbol_check_foreign_definition(c, name, sp);
			s = symbol_define_func(c, name, ty, storage, sp, isoverload);
		}
		apply_decl_attrs(c, s, attrs);
		skip_braced(c);
		(void)s;
		return;
	}
	s = define_func_prototype(c, name, ty, storage, sp, isoverload, ismethod,
				  recv_ty, recv_tag);
	apply_decl_attrs(c, s, attrs);
	expect(c, PnSemi, "';'");
	(void)s;
}

// Top-level: decl/def until EOF (package #includes are consumed in pp).
void parse_unit(Compiler* c) {
	c->lex.pos = 0;
	while (peek(c)->kind != TkEof && !c->diag.fatal) {
		if (at(c, PnSemi)) {
			take(c);
			continue;
		}
		while (eat_pragma_op(c))
			;
		if (skip_parsed_type_decl(c))
			continue;
		{
			int err0 = c->diag.error_count;

			parse_decl_or_def(c, 0);
			if (c->diag.error_count > err0 && peek(c)->kind != TkEof) {
				/* recover at next likely declaration */
				if (!is_typename(c) && !is_storage(c) && peek(c)->kind != TkEof)
					skip_to_balance(c);
			}
		}
	}
}