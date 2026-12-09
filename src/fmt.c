/*
 * Token rewriter: Tok[] → formatted .mc source (K&R, tabs, no knobs).
 *
 * Pointer declarators attach * to the type: int* p, char[..]* s (not int *p).
 *
 * Used by `modc format`. Does not run the preprocessor or parser.
 * Source newlines are ignored except as blank-line hints and to end
 * `#` directive lines; the printer inserts breaks after `;` / `{` / `}`
 * (not inside () / []), after `,` in multi-item enum bodies, and keeps
 * single-item enum/union/`= { … }` bodies on one line with the opening brace;
 * multi-item initializers break after `{` and after each `,`, with `}` on its
 * own line (same shape as multi-item enums).
 */
#include "ast.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	char* buf;
	size_t n, cap;
	int col;
	int depth; /* { } */
	int paren; /* ( ) */
	int brack; /* [ ] */
	int blank;
	int in_dir;
	int bol; /* next token starts a line */
	unsigned char brace_kind[128]; /* Bk* for each open brace, index depth-1 */
} Out;

enum {
	BkOther = 0,
	BkEnum = 1,
	BkEnumMulti = 2,
	BkUnion = 3,
	BkUnionMulti = 4,
	BkInit = 5,
	BkStruct = 6,
	BkInitMulti = 7,
	BkDo = 8
};

/* Role of `){` — compound literal vs function/method body vs control. */
enum {
	RlOther = 0,
	RlFnBody = 1, /* f() { / .m() { / func-decl ){ */
	RlControl = 2, /* if/for/while/switch ( … ) { */
	RlCompoundLit = 3 /* (T){ … } */
};

static Tok* prev_code(Tok* tokens, int i);
static Tok* next_code(Tok* tokens, int n, int i);
static int lparen_is_func_decl(Tok* tokens, int n, int i);
static int paren_expr_is_cast(Tok* tokens, int rparen_i);
static int matching_lparen(Tok* tokens, int rparen_i);
static int matching_rparen(Tok* tokens, int n, int lparen_i);

static int
is_ctrl_paren_kw(int kw) {
	return kw == KwIf || kw == KwFor || kw == KwWhile || kw == KwSwitch;
}

static int
is_assign_punct(int p) {
	switch (p) {
	case PnEq:
	case PnPlusEq:
	case PnMinusEq:
	case PnStarEq:
	case PnSlashEq:
	case PnPercentEq:
	case PnAmpEq:
	case PnPipeEq:
	case PnCaretEq:
	case PnShlEq:
	case PnShrEq:
		return 1;
	default:
		return 0;
	}
}

static int
brace_is_multi(int kind) {
	return kind == BkEnumMulti || kind == BkUnionMulti || kind == BkInitMulti;
}

/* Single-item enum/union/init: keep `{` on the same line. */
static int
brace_stays_inline(int kind) {
	return kind == BkEnum || kind == BkUnion || kind == BkInit;
}

/*
 * Break after `,` inside the brace body.
 * BkEnum (single) is included so a trailing comma still wraps; BkInit is not —
 * one-item inits stay `= { 0 }` even with a trailing comma.
 */
static int
brace_break_on_comma(int kind) {
	return kind == BkEnum || kind == BkEnumMulti || kind == BkInitMulti;
}

/* struct/enum/union body that may be followed by a declarator name. */
static int
brace_tag_trailer(int kind) {
	return kind == BkStruct || kind == BkEnum || kind == BkEnumMulti ||
	       kind == BkUnion || kind == BkUnionMulti;
}

static int
brace_is_init(int kind) {
	return kind == BkInit || kind == BkInitMulti;
}

// Grow the output buffer when appending would exceed capacity.
static void
o_grow(Out* o, size_t need) {
	if (o->n + need < o->cap)
		return;
	while (o->n + need >= o->cap)
		o->cap = o->cap ? o->cap * 2 : 256;
	o->buf = xrealloc(o->buf, o->cap);
}

// Append one character and update column / blank-line tracking.
static void
o_putc(Out* o, char ch) {
	o_grow(o, 1);
	o->buf[o->n++] = ch;
	if (ch == '\n') {
		o->col = 0;
		o->blank++;
		o->bol = 1;
	} else {
		o->col++;
		o->blank = 0;
		o->bol = 0;
	}
}

// Append a C string to the output buffer.
static void
o_puts(Out* o, const char* s) {
	while (*s)
		o_putc(o, *s++);
}

// End the current line without duplicating consecutive blank lines.
static void
o_nl(Out* o) {
	if (o->col > 0 || o->n == 0)
		o_putc(o, '\n');
	else if (o->blank == 0)
		o_putc(o, '\n');
}

// Emit tabs for the current brace depth at the start of a line.
static void
o_indent(Out* o) {
	int i, d;

	d = o->depth;
	if (d < 0)
		d = 0;
	for (i = 0; i < d; i++)
		o_putc(o, '\t');
	o->bol = 0;
}

// True for keywords that begin a type specifier sequence.
static int
is_type_kw(int kw) {
	switch (kw) {
	case KwChar:
	case KwShort:
	case KwInt:
	case KwLong:
	case KwFloat:
	case KwDouble:
	case KwVoid:
	case KwBool:
	case KwStruct:
	case KwUnion:
	case KwEnum:
	case KwSigned:
	case KwUnsigned:
	case KwConst:
	case KwVolatile:
	case KwRestrict:
	case KwTypedef:
	case KwAuto:
		return 1;
	default:
		return 0;
	}
}

/* Skip leading [[…]] attributes; return the following code token (or t). */
static Tok*
skip_leading_attrs(Tok* tokens, int n, Tok* t) {
	int i, depth;
	Tok *second, *u, *close;

	while (t != NULL) {
		if (t->kind != TkPunct || t->punct != PnLbrack)
			return t;
		second = next_code(tokens, n, (int)(t - tokens));
		if (second == NULL || second->kind != TkPunct || second->punct != PnLbrack)
			return t;
		depth = 0;
		close = NULL;
		for (i = (int)(second - tokens) + 1; i < n; i++) {
			u = &tokens[i];
			if (u->kind == TkNewline || u->kind == TkComment)
				continue;
			if (u->kind != TkPunct)
				continue;
			if (u->punct == PnLbrack) {
				depth++;
				continue;
			}
			if (u->punct != PnRbrack)
				continue;
			if (depth > 0) {
				depth--;
				continue;
			}
			close = next_code(tokens, n, i);
			if (close == NULL || close->kind != TkPunct || close->punct != PnRbrack)
				return t;
			t = next_code(tokens, n, (int)(close - tokens));
			break;
		}
		if (close == NULL)
			return t;
	}
	return t;
}

/*
 * True when tokens[i] is '(' of a method declarator: (Recv).name(
 * Recv may be T* r, T[..] s, const? char[..] s, etc.
 */
static int
method_recv_lparen(Tok* tokens, int n, int i) {
	Tok *prev, *rp, *dot, *meth;
	int rp_i;

	if (i < 0 || i >= n || tokens[i].kind != TkPunct || tokens[i].punct != PnLparen)
		return 0;
	rp_i = matching_rparen(tokens, n, i);
	if (rp_i < 0)
		return 0;
	rp = &tokens[rp_i];
	dot = next_code(tokens, n, rp_i);
	if (dot == NULL || dot->kind != TkPunct || dot->punct != PnDot)
		return 0;
	meth = next_code(tokens, n, (int)(dot - tokens));
	if (meth == NULL || meth->kind != TkIdent)
		return 0;
	/*
	 * Decl site has a return type before '(' — not call chains like
	 * `ranged(p, n).len` / `x = foo(a).bar()`.
	 */
	prev = prev_code(tokens, i);
	if (prev == NULL)
		return 0;
	if (prev->kind == TkIdent || prev->kind == TkKw) {
		Tok* before = prev_code(tokens, (int)(prev - tokens));

		if (before == NULL)
			return 1; /* file-scope: Type (Recv).m */
		if (before->kind == TkKw) {
			if (before->kw == KwReturn || before->kw == KwCase)
				return 0; /* return ranged(...).m */
			if (is_type_kw(before->kw) || before->kw == KwStatic || before->kw == KwExtern ||
			    before->kw == KwInline || before->kw == KwOverload || before->kw == KwTypedef ||
			    before->kw == KwConst || before->kw == KwAuto)
				return 1;
			return 0;
		}
		if (before->kind == TkIdent)
			return 1; /* MyAlias (Recv).m */
		if (before->kind == TkPunct) {
			/* New declaration after ; { } */
			if (before->punct == PnSemi || before->punct == PnLbrace || before->punct == PnRbrace)
				return 1;
			/* Expression / call context. */
			return 0;
		}
		return 0;
	}
	if (prev->kind == TkPunct &&
	    (prev->punct == PnRbrack || prev->punct == PnRparen || prev->punct == PnStar ||
	     prev->punct == PnQuestion || prev->punct == PnGt))
		return 1;
	return 0;
}

static int attr_open_lbrack(Tok* tokens, int rbrack_i);

// True when a token can end a postfix/unary operand (no space before next op).
static int
is_atom(Tok* t) {
	if (t == NULL)
		return 0;
	if (t->kind == TkIdent || t->kind == TkNumber || t->kind == TkString || t->kind == TkCharLit)
		return 1;
	if (t->kind == TkKw && (t->kw == KwTrue || t->kw == KwFalse))
		return 1;
	if (t->kind == TkPunct) {
		switch (t->punct) {
		case PnRparen:
		case PnRbrack:
		case PnPlusPlus:
		case PnMinusMinus:
			return 1;
		default:
			return 0;
		}
	}
	return 0;
}

// True when a token can start an expression (for * spacing heuristics).
static int
starts_expr(Tok* t) {
	if (t == NULL)
		return 0;
	if (t->kind == TkIdent || t->kind == TkNumber || t->kind == TkString || t->kind == TkCharLit || t->kind == TkKw)
		return 1;
	if (t->kind == TkPunct) {
		switch (t->punct) {
		case PnLparen:
		case PnLbrack:
		case PnPlus:
		case PnMinus:
		case PnStar:
		case PnAmp:
		case PnBang:
		case PnTilde:
		case PnPlusPlus:
		case PnMinusMinus:
			return 1;
		default:
			return 0;
		}
	}
	return 0;
}

// Distinguish binary multiplication from declarator * (atom followed by expr).
static int
binary_star(Tok* tokens, Tok* left, Tok* right) {
	if (!is_atom(left) || !starts_expr(right))
		return 0;
	/* (T)*p — cast then unary *; not (T) * p multiply. */
	if (left->kind == TkPunct && left->punct == PnRparen &&
	    paren_expr_is_cast(tokens, (int)(left - tokens)))
		return 0;
	return 1;
}

// True when + - * & may be unary (operand follows a prefix context).
static int
unary_context(Tok* before) {
	if (before == NULL)
		return 1;
	if (before->kind == TkKw)
		return before->kw == KwReturn || before->kw == KwCase;
	if (before->kind != TkPunct)
		return 0;
	if (is_assign_punct(before->punct))
		return 1;
	switch (before->punct) {
	case PnLparen:
	case PnLbrack:
	case PnLbrace:
	case PnComma:
	case PnSemi:
	case PnColon:
	case PnQuestion:
	case PnEqEq:
	case PnBangEq:
	case PnLt:
	case PnGt:
	case PnLe:
	case PnGe:
	case PnShl:
	case PnShr:
	case PnPlus:
	case PnMinus:
	case PnStar:
	case PnSlash:
	case PnPercent:
	case PnAmp:
	case PnPipe:
	case PnCaret:
	case PnAmpAmp:
	case PnPipePipe:
	case PnBang:
	case PnTilde:
		return 1;
	default:
		return 0;
	}
}

// Previous non-newline, non-comment token (for spacing decisions).
static Tok*
prev_code(Tok* tokens, int i) {
	int j;

	for (j = i - 1; j >= 0; j--) {
		if (tokens[j].kind == TkNewline || tokens[j].kind == TkComment)
			continue;
		return &tokens[j];
	}
	return NULL;
}

// Next non-newline, non-comment token (for spacing decisions).
static Tok*
next_code(Tok* tokens, int n, int i) {
	int j;

	for (j = i + 1; j < n; j++) {
		if (tokens[j].kind == TkEof)
			return NULL;
		if (tokens[j].kind == TkNewline || tokens[j].kind == TkComment)
			continue;
		return &tokens[j];
	}
	return NULL;
}

// True for infix operators that take spaces on both sides.
static int
is_binary_punct(int p) {
	switch (p) {
	case PnPlus:
	case PnMinus:
	case PnStar:
	case PnSlash:
	case PnPercent:
	case PnAmp:
	case PnPipe:
	case PnCaret:
	case PnShl:
	case PnShr:
	case PnEqEq:
	case PnBangEq:
	case PnLt:
	case PnGt:
	case PnLe:
	case PnGe:
	case PnAmpAmp:
	case PnPipePipe:
		return 1;
	default:
		return 0;
	}
}

// Token kinds that may follow a closing ')' in a cast expression.
static int
operand_after_cast(Tok* cur) {
	if (cur == NULL)
		return 0;
	if (cur->kind == TkIdent || cur->kind == TkNumber || cur->kind == TkCharLit || cur->kind == TkString)
		return 1;
	if (cur->kind == TkKw && cur->kw == KwSizeof)
		return 1; /* (int)sizeof(x) */
	if (cur->kind == TkPunct) {
		switch (cur->punct) {
		case PnLparen:
		case PnStar:
		case PnAmp:
		case PnBang:
		case PnTilde:
		case PnPlus:
		case PnMinus: /* (size_t)-1 */
		case PnPlusPlus:
		case PnMinusMinus:
			return 1;
		default:
			return 0;
		}
	}
	return 0;
}

// Keywords that need a space before their operand (return x, case N:).
static int
kw_space_after(Tok* prev) {
	if (prev == NULL || prev->kind != TkKw)
		return 0;
	switch (prev->kw) {
	case KwReturn:
	case KwCase:
	case KwAuto:
		return 1;
	default:
		return 0;
	}
}

// Whether to insert a space before '(' (calls vs casts vs declarators).
static int
space_before_lparen(Tok* tokens, int n, int i) {
	Tok *prev, *left;

	prev = prev_code(tokens, i);
	if (prev == NULL)
		return 0;
	if (method_recv_lparen(tokens, n, i))
		return 1;
	if (prev->kind == TkKw) {
		if (is_ctrl_paren_kw(prev->kw) || kw_space_after(prev))
			return 1;
		return 0;
	}
	if (prev->kind == TkPunct) {
		if (prev->punct == PnComma || is_assign_punct(prev->punct) ||
		    prev->punct == PnQuestion || prev->punct == PnColon)
			return 1; /* a ? (T)x : (U)y */
		/* [[provides]] (T, bool) — space after attribute close. */
		if (prev->punct == PnRbrack &&
		    attr_open_lbrack(tokens, (int)(prev - tokens)) >= 0)
			return 1;
		if (prev->punct == PnPlus || prev->punct == PnMinus) {
			left = prev_code(tokens, (int)(prev - tokens));
			if (left && is_atom(left))
				return 1;
			return 0;
		}
		if (prev->punct == PnStar) {
			left = prev_code(tokens, (int)(prev - tokens));
			if (binary_star(tokens, left, next_code(tokens, n, i)))
				return 1;
			return 0;
		}
		/* Unary &: `&(T){…}` / `&x` — no space. Binary `a & (b)` keeps space. */
		if (prev->punct == PnAmp) {
			left = prev_code(tokens, (int)(prev - tokens));
			if (left && is_atom(left))
				return 1;
			return 0;
		}
		if (is_binary_punct(prev->punct))
			return 1;
	}
	return 0;
}

/* Matching '(' index for ')' at rparen_i, or -1. */
static int
matching_lparen(Tok* tokens, int rparen_i) {
	int depth, i;

	depth = 0;
	for (i = rparen_i; i >= 0; i--) {
		Tok* t = &tokens[i];

		if (t->kind == TkNewline || t->kind == TkComment)
			continue;
		if (t->kind != TkPunct)
			continue;
		if (t->punct == PnRparen) {
			depth++;
			continue;
		}
		if (t->punct == PnLparen) {
			depth--;
			if (depth == 0)
				return i;
		}
	}
	return -1;
}

/* Matching ')' index for '(' at lparen_i, or -1. */
static int
matching_rparen(Tok* tokens, int n, int lparen_i) {
	int depth, i;

	depth = 0;
	for (i = lparen_i; i < n; i++) {
		Tok* t = &tokens[i];

		if (t->kind == TkNewline || t->kind == TkComment)
			continue;
		if (t->kind == TkEof)
			return -1;
		if (t->kind != TkPunct)
			continue;
		if (t->punct == PnLparen) {
			depth++;
			continue;
		}
		if (t->punct == PnRparen) {
			depth--;
			if (depth == 0)
				return i;
		}
	}
	return -1;
}

/* True when ')' at rparen_i closes a function declarator `f(…)` / `f()`. */
static int
lparen_is_func_decl_before_rparen(Tok* tokens, int n, int rparen_i) {
	int lp;

	lp = matching_lparen(tokens, rparen_i);
	if (lp < 0)
		return 0;
	return lparen_is_func_decl(tokens, n, lp);
}

/*
 * Classify `){`: function/method body, control statement, or compound literal.
 * rparen_i is the index of `)`.
 */
static int
rparen_lbrace_kind(Tok* tokens, int n, int rparen_i) {
	int lp;
	Tok* b;

	if (lparen_is_func_decl_before_rparen(tokens, n, rparen_i))
		return RlFnBody;
	lp = matching_lparen(tokens, rparen_i);
	b = lp >= 0 ? prev_code(tokens, lp) : NULL;
	if (b && b->kind == TkIdent)
		return RlFnBody; /* name() { / .name() { */
	if (b && b->kind == TkKw && is_ctrl_paren_kw(b->kw))
		return RlControl;
	return RlCompoundLit; /* (T){ … } */
}

/*
 * True when (…) before the current token is a cast, not a parenthesized expr.
 * (int)x / (Fs*)p / (char[..]*)s are casts; (a + b)& c is grouping.
 */
static int
paren_expr_is_cast(Tok* tokens, int rparen_i) {
	int lp, depth, i;
	int has_type_kw, has_star_or_brack, nident;

	lp = matching_lparen(tokens, rparen_i);
	if (lp < 0)
		return 0;
	depth = 0;
	has_type_kw = 0;
	has_star_or_brack = 0;
	nident = 0;
	for (i = rparen_i - 1; i > lp; i--) {
		Tok* t = &tokens[i];

		if (t->kind == TkNewline || t->kind == TkComment)
			continue;
		if (t->kind == TkPunct) {
			if (t->punct == PnRparen) {
				depth++;
				continue;
			}
			if (t->punct == PnLparen) {
				if (depth == 0)
					continue; /* shouldn't reach outer '(' */
				depth--;
				continue;
			}
			if (depth != 0)
				continue;
			if (t->punct == PnComma)
				return 0;
			if (t->punct == PnStar || t->punct == PnAmp) {
				has_star_or_brack = 1;
				continue;
			}
			if (t->punct == PnLbrack || t->punct == PnRbrack || t->punct == PnDotDot) {
				has_star_or_brack = 1;
				continue;
			}
			/* Infix ops → parenthesized expression, not a cast. */
			if (is_binary_punct(t->punct) || is_assign_punct(t->punct) ||
			    t->punct == PnQuestion || t->punct == PnColon ||
			    t->punct == PnPlusPlus || t->punct == PnMinusMinus ||
			    t->punct == PnBang || t->punct == PnTilde)
				return 0;
			continue;
		}
		if (depth != 0)
			continue;
		if (t->kind == TkKw && is_type_kw(t->kw)) {
			has_type_kw = 1;
			continue;
		}
		if (t->kind == TkIdent) {
			nident++;
			continue;
		}
		if (t->kind == TkNumber || t->kind == TkString || t->kind == TkCharLit)
			return 0;
		if (t->kind == TkKw)
			return 0;
	}
	return has_type_kw || has_star_or_brack || nident > 0;
}

/* No space between cast `)` and the following operand: (T)x / (T)*p / (int)sizeof. */
static int
tight_after_cast_rparen(Tok* tokens, Tok* rparen, Tok* cur) {
	if (rparen == NULL || cur == NULL)
		return 0;
	if (rparen->kind != TkPunct || rparen->punct != PnRparen)
		return 0;
	if (!paren_expr_is_cast(tokens, (int)(rparen - tokens)))
		return 0;
	return operand_after_cast(cur);
}

// True when ( … ) at i opens a function parameter list (name/kw before '(').
static int
func_param_lparen(Tok* tokens, int i) {
	Tok* t;
	int j;

	for (j = i - 1; j >= 0; j--) {
		t = &tokens[j];
		if (t->kind == TkNewline || t->kind == TkComment)
			continue;
		if (t->kind == TkIdent)
			return 1;
		if (t->kind == TkKw && (t->kw == KwTypedef || is_type_kw(t->kw)))
			continue;
		if (t->kind == TkPunct && (t->punct == PnStar || t->punct == PnRparen || t->punct == PnComma))
			continue;
		return 0;
	}
	return 0;
}

/*
 * True when '(' at i starts a function declarator / method receiver, not a call.
 * malloc(n * elemsz) is a call; int f(Fs *p) / (T, bool) g(Pool *p) are decls.
 */
static int
lparen_is_func_decl(Tok* tokens, int n, int i) {
	Tok *name, *before;
	int attr;

	if (method_recv_lparen(tokens, n, i))
		return 1;
	if (!func_param_lparen(tokens, i))
		return 0;
	name = prev_code(tokens, i);
	if (name == NULL)
		return 0;
	before = prev_code(tokens, (int)(name - tokens));
	while (before && before->kind == TkPunct && before->punct == PnRbrack) {
		attr = attr_open_lbrack(tokens, (int)(before - tokens));
		if (attr < 0)
			break;
		before = prev_code(tokens, attr);
	}
	if (before == NULL)
		return 0;
	if (before->kind == TkKw &&
	    (is_type_kw(before->kw) || before->kw == KwStatic || before->kw == KwTypedef ||
	     before->kw == KwExtern || before->kw == KwInline || before->kw == KwOverload))
		return 1;
	if (before->kind == TkIdent)
		return 1; /* MyType f( / multi-token return type */
	if (before->kind == TkPunct && before->punct == PnDot)
		return 1; /* .method( params ) */
	if (before->kind == TkPunct &&
	    (before->punct == PnStar || before->punct == PnRparen || before->punct == PnRbrack))
		return 1; /* T* f( / (T, bool) f( / T[..] f( */
	return 0; /* call: f( after = ; { } return … */
}

/*
 * If tokens[rbrack_i] is the final ] of a C23 [[…]] attribute, return the
 * index of the opening [, else -1. Attributes may contain () (e.g. format).
 */
static int
attr_open_lbrack(Tok* tokens, int rbrack_i) {
	Tok *r1, *r0, *t, *l0;
	int i, depth;

	r1 = &tokens[rbrack_i];
	if (r1->kind != TkPunct || r1->punct != PnRbrack)
		return -1;
	r0 = prev_code(tokens, rbrack_i);
	if (r0 == NULL || r0->kind != TkPunct || r0->punct != PnRbrack)
		return -1;
	depth = 0;
	for (i = (int)(r0 - tokens) - 1; i >= 0; i--) {
		t = &tokens[i];
		if (t->kind == TkNewline || t->kind == TkComment)
			continue;
		if (t->kind != TkPunct)
			continue;
		if (t->punct == PnRbrack) {
			depth++;
			continue;
		}
		if (t->punct == PnLbrack) {
			if (depth > 0) {
				depth--;
				continue;
			}
			l0 = prev_code(tokens, i);
			if (l0 && l0->kind == TkPunct && l0->punct == PnLbrack)
				return (int)(l0 - tokens);
			return -1;
		}
	}
	return -1;
}

// True when * at i sits in a declaration/parameter context (not an expression).
static int
decl_star_context(Tok* tokens, int n, int i) {
	int j;

	(void)n;
	for (j = i - 1; j >= 0; j--) {
		Tok* t = &tokens[j];
		int attr;

		if (t->kind == TkNewline || t->kind == TkComment)
			continue;
		if (t->kind == TkPunct) {
			if (t->punct == PnHash)
				return 1; /* after #else / #endif / … */
			if (t->punct == PnLparen) {
				if (lparen_is_func_decl(tokens, n, j))
					return 1;
				return 0; /* call argument: a * b is multiply */
			}
			if (t->punct == PnComma)
				continue; /* keep scanning; decide at '(' or '=' */
			if (t->punct == PnSemi || t->punct == PnLbrace || t->punct == PnRbrace)
				return 1;
			if (t->punct == PnRbrack) {
				Tok* before;

				attr = attr_open_lbrack(tokens, j);
				if (attr >= 0) {
					j = attr; /* continue walks before [[ */
					continue;
				}
				/* Prior param/type T[..] — keep scanning to '(' / ';'. */
				before = prev_code(tokens, j);
				if (before && before->kind == TkPunct && before->punct == PnDotDot)
					continue;
				return 0;
			}
			/*
			 * Keep scanning through #include <...> angle brackets.
			 * Treating < / > as expression ops would make
			 * `#include <stdio.h>` / `FILE* f` look like a binary *.
			 */
			if (t->punct == PnLt || t->punct == PnGt)
				continue;
			/* Prior Type* / & / const? / T[..] in a parameter list — keep scanning. */
			if (t->punct == PnStar || t->punct == PnAmp || t->punct == PnQuestion ||
			    t->punct == PnLbrack || t->punct == PnDotDot)
				continue;
			if (is_binary_punct(t->punct) || is_assign_punct(t->punct) || t->punct == PnColon)
				return 0;
			continue;
		}
		if (t->kind == TkKw) {
			Tok* before;

			if (t->kw == KwReturn || is_ctrl_paren_kw(t->kw) || t->kw == KwCase || t->kw == KwElse) {
				/* `#else` / `#if` — not a control statement. */
				before = prev_code(tokens, j);
				if (before && before->kind == TkPunct && before->punct == PnHash)
					return 1;
				return 0;
			}
		}
	}
	/* Start of file: treat Type * name as a declarator. */
	return 1;
}

// Pointer declarator * (T* name): attach * to the type, not unary/binary *.
static int
pointer_decl_star(Tok* tokens, int n, int i) {
	Tok *prev, *next, *before;

	if (tokens[i].kind != TkPunct || tokens[i].punct != PnStar)
		return 0;
	prev = prev_code(tokens, i);
	next = next_code(tokens, n, i);
	if (prev == NULL)
		return 0;
	if (prev->kind == TkKw && is_type_kw(prev->kw))
		return 1;
	/* T** p: each * after a declarator * stays a declarator. */
	if (prev->kind == TkPunct && prev->punct == PnStar)
		return pointer_decl_star(tokens, n, (int)(prev - tokens));
	/* char[..]* s */
	if (prev->kind == TkPunct && prev->punct == PnRbrack) {
		before = prev_code(tokens, (int)(prev - tokens));
		if (before && before->kind == TkPunct && before->punct == PnDotDot)
			return 1;
	}
	/* const?* — rare; const? T* handled via Ident path after ?. */
	if (prev->kind == TkPunct && prev->punct == PnQuestion)
		return 0;
	/* (Type*) cast — * before ')' */
	if (prev->kind == TkIdent && next && next->kind == TkPunct && next->punct == PnRparen)
		return 1;
	/* (File *, …) return/param tuple — * before ',' */
	if (prev->kind == TkIdent && next && next->kind == TkPunct && next->punct == PnComma)
		return 1;
	/* Type * name / Type*[..] / Type ** / Type (*fp) */
	if (prev->kind == TkIdent && next &&
	    (next->kind == TkIdent ||
	     (next->kind == TkPunct &&
	      (next->punct == PnStar || next->punct == PnLparen || next->punct == PnLbrack))))
		return decl_star_context(tokens, n, i);
	if (binary_star(tokens, prev, next))
		return 0;
	return 0;
}

// Spacing rules inside #include and other preprocessor lines.
static int
dir_space(Tok* prev, Tok* cur) {
	int pp, cp;

	if (prev == NULL)
		return 0;
	cp = cur->kind == TkPunct ? cur->punct : -1;
	pp = prev->kind == TkPunct ? prev->punct : -1;

	if (pp == PnHash)
		return 0; /* #include */
	if (cp == PnLt)
		return 1; /* include <...> */
	if (pp == PnLt)
		return 0; /* <stdio.h> glued */
	if (cp == PnGt || pp == PnDot || cp == PnDot || pp == PnSlash || cp == PnSlash)
		return 0;
	if (cp == PnLparen && (prev->kind == TkIdent || prev->kind == TkKw) && !cur->ws)
		return 0;
	if (pp == PnLparen || pp == PnLbrack)
		return 0; /* c_libs(ws2_32), defined(FOO) */
	if (cp == PnComma || cp == PnRparen || cp == PnRbrack)
		return 0;
	if (prev->kind == TkString || cur->kind == TkString)
		return 1;
	if (prev->kind == TkKw || prev->kind == TkIdent)
		return 1;
	return 1;
}

// Main heuristic: whether to insert a space before token i.
static int
space_between(Tok* tokens, int n, int i) {
	Tok *prev, *cur, *next, *left;
	int pp, cp;

	cur = &tokens[i];
	prev = prev_code(tokens, i);
	if (prev == NULL)
		return 0;
	next = next_code(tokens, n, i);

	if (cur->kind == TkComment)
		return 1;

	cp = cur->kind == TkPunct ? cur->punct : -1;
	pp = prev->kind == TkPunct ? prev->punct : -1;

	if (cp == PnComma || cp == PnSemi || cp == PnRparen || cp == PnRbrack)
		return 0;
	/* const? stays glued; ternary `a ? b` takes spaces. */
	if (cp == PnQuestion) {
		if (prev->kind == TkKw && prev->kw == KwConst)
			return 0;
		if (prev->kind == TkIdent && prev->s && strcmp(prev->s, "releases") == 0 &&
		    next && next->kind == TkPunct &&
		    (next->punct == PnRbrack || next->punct == PnComma))
			return 0;
		return 1;
	}
	if (cp == PnDot || cp == PnArrow) {
		/* Designated init: `{ .field` / `, .field`; member access stays tight. */
		if (pp == PnLbrace || pp == PnComma)
			return 1;
		return 0;
	}
	if (cp == PnDotDot) {
		if (prev->kind == TkPunct && prev->punct == PnLbrack)
			return 0;
		return 1;
	}
	if (cp == PnPlusPlus || cp == PnMinusMinus)
		return 0;
	if (cp == PnLbrack) {
		/* Designated index: `{ [0] =` / `, [1] =`. */
		if (pp == PnLbrace || pp == PnComma)
			return 1;
		return 0;
	}
	/*
	 * Colon spacing: `enum : T` and ternary `a ? b : c` take a space before
	 * `:`; labels / `case` do not (`label:`, `case 1:`).
	 */
	if (cp == PnColon) {
		int depth, j;

		if (prev->kind == TkKw && prev->kw == KwEnum)
			return 1;
		if (prev->kind == TkIdent) {
			Tok* b = prev_code(tokens, (int)(prev - tokens));

			if (b && b->kind == TkKw && b->kw == KwEnum)
				return 1;
		}
		depth = 0;
		for (j = i - 1; j >= 0; j--) {
			Tok* t = &tokens[j];

			if (t->kind == TkNewline || t->kind == TkComment)
				continue;
			if (t->kind == TkKw && (t->kw == KwCase || t->kw == KwDefault) && depth == 0)
				return 0;
			if (t->kind != TkPunct)
				continue;
			if (t->punct == PnRparen || t->punct == PnRbrack || t->punct == PnRbrace) {
				depth++;
				continue;
			}
			if (t->punct == PnLparen || t->punct == PnLbrack || t->punct == PnLbrace) {
				if (depth == 0)
					return 0;
				depth--;
				continue;
			}
			if (depth != 0)
				continue;
			if (t->punct == PnQuestion)
				return 1; /* ternary */
			if (t->punct == PnSemi)
				return 0;
		}
		return 0;
	}

	if (cp == PnLparen)
		return space_before_lparen(tokens, n, i);

	if (cp == PnLbrace) {
		/* (T){…} — no space; `f() {` / `switch (x) {` keep space. */
		if (pp == PnRparen && rparen_lbrace_kind(tokens, n, (int)(prev - tokens)) == RlCompoundLit)
			return 0;
		return 1;
	}

	if (cp == PnStar) {
		if (is_assign_punct(pp))
			return 1;
		if (pp == PnSemi || pp == PnQuestion || pp == PnColon)
			return 1; /* for (; *p; …) / a ? *p : *q */
		if (pointer_decl_star(tokens, n, i))
			return 0;
		if (binary_star(tokens, prev, next))
			return 1;
		if (prev->kind == TkIdent || pp == PnStar)
			return 1;
		/* a && *p — space before unary * after a binary op */
		if (pp >= 0 && is_binary_punct(pp))
			return 1;
		return 0;
	}

	if (pp == PnDotDot) {
		if (cur->kind == TkPunct && cur->punct == PnRbrack)
			return 0;
		return 1;
	}
	if (pp == PnRparen && tight_after_cast_rparen(tokens, prev, cur))
		return 0;
	if (pp == PnLparen || pp == PnLbrack || pp == PnDot || pp == PnArrow)
		return 0;
	if (pp == PnBang || pp == PnTilde || pp == PnPlusPlus || pp == PnMinusMinus)
		return 0;

	if (pp == PnStar) {
		if (pointer_decl_star(tokens, n, (int)(prev - tokens)) && cur->kind == TkIdent)
			return 1;
		left = prev_code(tokens, (int)(prev - tokens));
		if (!binary_star(tokens, left, cur)) {
			if (cur->kind == TkIdent || cur->kind == TkNumber ||
			    (cur->kind == TkPunct &&
			     (cur->punct == PnStar || cur->punct == PnLparen || cur->punct == PnAmp ||
			      cur->punct == PnLbrack)))
				return 0;
		}
	}
	if (pp == PnAmp) {
		left = prev_code(tokens, (int)(prev - tokens));
		/* (T)&x — cast then unary & */
		if (left && tight_after_cast_rparen(tokens, left, prev) &&
		    (cur->kind == TkIdent || cur->kind == TkKw ||
		     (cur->kind == TkPunct && cur->punct == PnLparen)))
			return 0;
		if (!is_atom(left)) {
			if (cur->kind == TkIdent || cur->kind == TkKw || (cur->kind == TkPunct && cur->punct == PnLparen))
				return 0;
		}
	}
	if (pp == PnPlus || pp == PnMinus) {
		left = prev_code(tokens, (int)(prev - tokens));
		/* (size_t)-1 — unary after cast (')' is an atom, so check cast explicitly). */
		if (left && tight_after_cast_rparen(tokens, left, prev) &&
		    (cur->kind == TkIdent || cur->kind == TkNumber ||
		     (cur->kind == TkPunct && cur->punct == PnLparen)))
			return 0;
		if (unary_context(left) && !is_atom(left)) {
			if (cur->kind == TkIdent || cur->kind == TkNumber || (cur->kind == TkPunct && cur->punct == PnLparen))
				return 0;
		}
	}

	if (pp == PnRbrace && cur->kind == TkKw && cur->kw == KwElse)
		return 1;

	return 1;
}

/* True for keywords that can appear in a C23 enum underlying type. */
static int
is_enum_underlying_kw(int kw) {
	switch (kw) {
	case KwChar:
	case KwShort:
	case KwInt:
	case KwLong:
	case KwSigned:
	case KwUnsigned:
	case KwBool:
	case KwConst:
		return 1;
	default:
		return 0;
	}
}

/*
 * KwStruct / KwEnum / KwUnion introducing the `{` at i.
 * Skips optional tag and C23 `: underlying-type` (idents / int-type kws).
 */
static int
tag_kw_before_lbrace(Tok* tokens, int i) {
	Tok* p;
	int saw_colon, nident;

	p = prev_code(tokens, i);
	saw_colon = 0;
	nident = 0;
	while (p) {
		if (p->kind == TkKw && (p->kw == KwStruct || p->kw == KwEnum || p->kw == KwUnion))
			return p->kw;
		if (p->kind == TkPunct && p->punct == PnColon) {
			if (saw_colon)
				return 0;
			saw_colon = 1;
			p = prev_code(tokens, (int)(p - tokens));
			continue;
		}
		if (p->kind == TkIdent) {
			nident++;
			if (nident > 2)
				return 0;
			p = prev_code(tokens, (int)(p - tokens));
			continue;
		}
		if (p->kind == TkKw && is_enum_underlying_kw(p->kw)) {
			p = prev_code(tokens, (int)(p - tokens));
			continue;
		}
		return 0;
	}
	return 0;
}

/*
 * True when `{` opens an initializer: `= { … }`, `(T){ … }` compound literal,
 * or a nested brace inside an initializer. Not a function/type/control body.
 */
static int
is_init_lbrace(Tok* tokens, int n, int i, Out* o) {
	Tok* p;
	int pk;

	p = prev_code(tokens, i);
	if (p && p->kind == TkPunct && p->punct == PnEq)
		return 1;
	if (p && p->kind == TkPunct && p->punct == PnRparen)
		return rparen_lbrace_kind(tokens, n, (int)(p - tokens)) == RlCompoundLit;
	if (o->depth <= 0 || o->depth > (int)sizeof(o->brace_kind))
		return 0;
	pk = o->brace_kind[o->depth - 1];
	if (!brace_is_init(pk))
		return 0;
	/* Nested aggregate: `{`, `,`, or designated `.field = {` (eq already). */
	return p && p->kind == TkPunct && (p->punct == PnLbrace || p->punct == PnComma);
}

// Count enumerators (enum_style) or fields (union) in the brace body at lbrace_i.
static int
brace_body_items(Tok* tokens, int n, int lbrace_i, int enum_style) {
	int depth, paren, brack, items, saw, i;

	depth = 0;
	paren = 0;
	brack = 0;
	items = 0;
	saw = 0;
	for (i = lbrace_i + 1; i < n; i++) {
		Tok* t = &tokens[i];

		if (t->kind == TkNewline || t->kind == TkComment || t->kind == TkEof)
			continue;
		if (t->kind == TkPunct) {
			if (t->punct == PnLbrace) {
				/* Nested `{ … }` is an item of the parent initializer/enum. */
				if (depth == 0 && paren == 0 && brack == 0)
					saw = 1;
				depth++;
				continue;
			}
			if (t->punct == PnRbrace) {
				if (depth == 0)
					break;
				depth--;
				continue;
			}
			if (t->punct == PnLparen) {
				paren++;
				continue;
			}
			if (t->punct == PnRparen) {
				if (paren > 0)
					paren--;
				continue;
			}
			if (t->punct == PnLbrack) {
				brack++;
				continue;
			}
			if (t->punct == PnRbrack) {
				if (brack > 0)
					brack--;
				continue;
			}
			if (depth == 0 && paren == 0 && brack == 0) {
				if (enum_style && t->punct == PnComma) {
					items++;
					saw = 0;
					continue;
				}
				if (!enum_style && t->punct == PnSemi) {
					items++;
					saw = 0;
					continue;
				}
			}
		}
		if (depth == 0 && paren == 0 && brack == 0)
			saw = 1;
	}
	if (enum_style && saw)
		items++;
	return items;
}

// Write one token's spelling into the output buffer.
static void
emit_tok(Out* o, Tok* t) {
	if (t->kind == TkIdent || t->kind == TkKw || t->kind == TkNumber)
		o_puts(o, t->s ? t->s : "");
	else if (t->kind == TkString) {
		o_putc(o, '"');
		o_puts(o, t->s ? t->s : "");
		o_putc(o, '"');
	} else if (t->kind == TkCharLit) {
		o_putc(o, '\'');
		o_puts(o, t->s ? t->s : "");
		o_putc(o, '\'');
	} else if (t->kind == TkHeader)
		o_puts(o, t->s ? t->s : "");
	else if (t->kind == TkComment)
		o_puts(o, t->s ? t->s : "");
	else if (t->kind == TkPunct)
		o_puts(o, punct_spell(t->punct));
}

// Reformat lexed tokens into canonical ModC source (K&R, tabs, T* style).
char* fmt_source(Compiler* c) {
	Out o;
	Tok *tokens, *cur, *next;
	int i, n, nln, pending_blank;

	memset(&o, 0, sizeof(o));
	o.bol = 1;
	tokens = c->lex.tokens;
	n = c->lex.tokens_len;
	if (n == 0)
		return xstrdup("");

	pending_blank = 0;
	for (i = 0; i < n; i++) {
		int closed_kind;

		cur = &tokens[i];
		closed_kind = -1;
		if (cur->kind == TkEof)
			break;

		if (cur->kind == TkNewline) {
			nln = 0;
			while (i < n && tokens[i].kind == TkNewline) {
				nln++;
				i++;
			}
			i--;
			/* Directives end at newline — never glue following code onto #if/#else. */
			if (o.in_dir) {
				o.in_dir = 0;
				o_nl(&o);
			}
			if (nln >= 2 && o.depth == 0 && o.paren == 0)
				pending_blank = 1;
			continue;
		}

		next = next_code(tokens, n, i);

		/* start # directive */
		if (cur->kind == TkPunct && cur->punct == PnHash && o.paren == 0 && (o.bol || cur->bol)) {
			if (!o.bol && o.col > 0)
				o_nl(&o);
			if (pending_blank && o.n > 0) {
				if (o.blank < 2)
					o_putc(&o, '\n');
				pending_blank = 0;
			}
			o.in_dir = 1;
			o.bol = 0;
			emit_tok(&o, cur);
			continue;
		}

		if (pending_blank && o.depth == 0 && o.paren == 0 && !o.in_dir) {
			if (o.col > 0)
				o_nl(&o);
			if (o.blank < 2)
				o_putc(&o, '\n');
			pending_blank = 0;
			o.bol = 1;
		}

		if (cur->kind == TkComment) {
			if (o.bol && !o.in_dir)
				o_indent(&o);
			else if (o.col > 0)
				o_putc(&o, ' ');
			emit_tok(&o, cur);
			if (cur->s && cur->s[0] == '/' && cur->s[1] == '/')
				o_nl(&o);
			else if (next && next->kind != TkEof)
				o_nl(&o);
			continue;
		}

		if (cur->kind == TkPunct && cur->punct == PnRbrace && o.depth > 0) {
			closed_kind = (o.depth <= (int)sizeof(o.brace_kind)) ? o.brace_kind[o.depth - 1] : BkOther;
			o.depth--;
			/* Multi-item enum/union/init: put `}` on its own line. */
			if (brace_is_multi(closed_kind) && !o.bol && o.col > 0)
				o_nl(&o);
		}

		{
			int line_start;

			line_start = o.bol;
			if (line_start && !o.in_dir)
				o_indent(&o);

			if (!line_start && o.col > 0) {
				int space;

				if (o.in_dir)
					space = dir_space(prev_code(tokens, i), cur);
				else
					space = space_between(tokens, n, i);
				if (space)
					o_putc(&o, ' ');
			}
		}

		emit_tok(&o, cur);

		if (cur->kind == TkPunct) {
			if (cur->punct == PnLparen)
				o.paren++;
			else if (cur->punct == PnRparen && o.paren > 0)
				o.paren--;
			else if (cur->punct == PnLbrack)
				o.brack++;
			else if (cur->punct == PnRbrack && o.brack > 0)
				o.brack--;
			else if (cur->punct == PnLbrace) {
				int kw, kind, items;
				Tok* prev;

				kw = tag_kw_before_lbrace(tokens, i);
				kind = BkOther;
				prev = prev_code(tokens, i);
				if (prev && prev->kind == TkKw && prev->kw == KwDo)
					kind = BkDo;
				else if (kw == KwStruct)
					kind = BkStruct;
				else if (kw == KwEnum || kw == KwUnion) {
					items = brace_body_items(tokens, n, i, kw == KwEnum);
					if (kw == KwEnum)
						kind = items >= 2 ? BkEnumMulti : BkEnum;
					else
						kind = items >= 2 ? BkUnionMulti : BkUnion;
				} else if (is_init_lbrace(tokens, n, i, &o)) {
					items = brace_body_items(tokens, n, i, 1);
					kind = items >= 2 ? BkInitMulti : BkInit;
				}
				o.depth++;
				if (o.depth <= (int)sizeof(o.brace_kind))
					o.brace_kind[o.depth - 1] = (unsigned char)kind;
				/* Single-item enum/union/init stay on the `{` line. */
				if (!brace_stays_inline(kind))
					o_nl(&o);
			}
		}

		if (o.in_dir)
			continue;

		if (cur->kind == TkPunct) {
			if (cur->punct == PnComma && o.paren == 0 && o.brack == 0 && o.depth > 0 &&
			    o.depth <= (int)sizeof(o.brace_kind) &&
			    brace_break_on_comma(o.brace_kind[o.depth - 1]))
				o_nl(&o);
			else if (cur->punct == PnSemi && o.paren == 0 && o.brack == 0) {
				/* Single-field union stays `union U { int x; };` on one line. */
				if (!(o.depth > 0 && o.depth <= (int)sizeof(o.brace_kind) &&
				      o.brace_kind[o.depth - 1] == BkUnion))
					o_nl(&o);
			}
			else if (cur->punct == PnRbrace) {
				if (next && next->kind == TkKw && next->kw == KwElse) {
					/* } else on same line */
				} else if (closed_kind == BkDo && next && next->kind == TkKw && next->kw == KwWhile) {
					/* } while — do-while only */
				} else if (next && next->kind == TkPunct && (next->punct == PnSemi || next->punct == PnComma)) {
					/* }; or }, */
				} else if (brace_is_init(closed_kind)) {
					/* initializer `}` hugs `;` / `,` / parent `}` / `)` */
				} else if (brace_tag_trailer(closed_kind)) {
					/* typedef/struct trailing declarator: } Name;  } *p; */
					if (!(next && (next->kind == TkIdent ||
						       (next->kind == TkPunct &&
							(next->punct == PnStar || next->punct == PnLparen)))))
						o_nl(&o);
				} else
					o_nl(&o);
			}
		}
	}

	if (o.n == 0 || o.buf[o.n - 1] != '\n')
		o_putc(&o, '\n');
	o_grow(&o, 1);
	o.buf[o.n] = 0;
	return o.buf;
}
