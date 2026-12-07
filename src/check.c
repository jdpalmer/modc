/*
 * Post-parse checks: uninit, fall-off, exhaust, unused, …
 *
 * Compilation pipeline: lex → pp → parse → [type check] → emit → QBE
 * Entry: type_check_unit. Runs after parse+type_expr on a finished AST.
 */
#include "ast.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* ---- dead initializer (da_) ---- */
/*
 * Prefix da_ — dead/unused initializer on scalar and aggregate locals.
 * Required init at decl already rules out uninit reads in .mc; this pass
 * flags initializers that are always overwritten before any read
 * (placeholder init). Scalars and whole-object assigns (`p = q`) kill;
 * top-level struct field stores (`p.x = …`) kill that field only — when
 * every named field is overwritten with no intervening read of remaining
 * init, the decl init is dead. Unions / ranged / tuples / nested paths
 * stay whole-object. Joins union "init still reaching"; loops keep
 * pre-loop reach (body may not run). Skipped for headers and for
 * functions that contain goto (by design; goto-over-decl is separate).
 * Growable — no silent cap drop.
 */
/* Defer bodies pending in enclosing blocks; loop = first index inside the innermost loop. */
typedef struct DADefers DADefers;
struct DADefers {
	Node** v;
	int n;
	int cap;
	int loop;
};

typedef struct DAState DAState;
struct DAState {
	Symbol** symbols;
	unsigned char* init_reach; /* decl init may still reach here */
	unsigned char* init_used;  /* init value observed on some path (sticky OR) */
	uint64_t* field_reach;     /* bits of fields still holding decl init */
	int n;
	int cap;
	DADefers* defers; /* shared by every copy */
};

static void
da_release(DAState* st) {
	if (st == NULL)
		return;
	free(st->symbols);
	free(st->init_reach);
	free(st->init_used);
	free(st->field_reach);
	st->symbols = NULL;
	st->init_reach = NULL;
	st->init_used = NULL;
	st->field_reach = NULL;
	st->n = 0;
	st->cap = 0;
}

static void
da_grow(DAState* st, int need) {
	int ncap, i;

	if (need <= st->cap)
		return;
	ncap = st->cap ? st->cap * 2 : 32;
	while (ncap < need)
		ncap *= 2;
	st->symbols = xrealloc(st->symbols, (size_t)ncap * sizeof(Symbol*));
	st->init_reach = xrealloc(st->init_reach, (size_t)ncap);
	st->init_used = xrealloc(st->init_used, (size_t)ncap);
	st->field_reach = xrealloc(st->field_reach, (size_t)ncap * sizeof(uint64_t));
	for (i = st->cap; i < ncap; i++) {
		st->init_reach[i] = 0;
		st->init_used[i] = 0;
		st->field_reach[i] = 0;
	}
	st->cap = ncap;
}

/* Named struct fields eligible for per-field kill; 0 = whole-object mode.
 * Anonymous embeds stay whole-object (promoted field stores are not top-level). */
static int
da_field_count(Type* t) {
	Field* f;
	int n;

	if (t == NULL || t->kind != TyStruct || is_ranged(t) || is_tuple(t))
		return 0;
	n = 0;
	for (f = t->fields; f; f = f->next) {
		if (f->name == NULL)
			return 0;
		n++;
		if (n > 64)
			return 0;
	}
	return n;
}

static uint64_t
da_all_fields_mask(Type* t) {
	int n;

	n = da_field_count(t);
	if (n <= 0)
		return 1ULL;
	return n == 64 ? ~0ULL : (1ULL << n) - 1ULL;
}

static int
da_field_index(Type* t, const char* name) {
	Field* f;
	int i;

	if (name == NULL || da_field_count(t) <= 0)
		return -1;
	i = 0;
	for (f = t->fields; f; f = f->next) {
		if (f->name == NULL)
			continue;
		if (strcmp(f->name, name) == 0)
			return i;
		i++;
	}
	return -1;
}

static int
da_has_goto(Node* n) {
	int i;

	if (n == NULL)
		return 0;
	if (n->kind == NdGoto)
		return 1;
	if (da_has_goto(n->a) || da_has_goto(n->b) || da_has_goto(n->c))
		return 1;
	for (i = 0; i < n->children_len; i++) {
		if (da_has_goto(n->children[i]))
			return 1;
	}
	return 0;
}

static int
da_trackable(Symbol* s) {
	if (s == NULL || s->kind != SkVar || s->storage != StLocal)
		return 0;
	if (s->maybe_unused)
		return 0;
	/* Scalars + assignable aggregates (struct/union, including T[..] / tuples).
	 * Fixed arrays are not assignable as wholes, so skip them. */
	return is_scalar(s->type) || is_aggr(s->type);
}

static int
da_find(DAState* st, Symbol* s) {
	int i;

	for (i = 0; i < st->n; i++) {
		if (st->symbols[i] == s)
			return i;
	}
	return -1;
}

/* Begin tracking a scalar/aggregate local whose decl initializer may reach uses. */
static void
da_track(DAState* st, Symbol* s) {
	int i;

	if (!da_trackable(s))
		return;
	i = da_find(st, s);
	if (i >= 0) {
		st->field_reach[i] = da_all_fields_mask(s->type);
		st->init_reach[i] = 1;
		return;
	}
	da_grow(st, st->n + 1);
	i = st->n++;
	st->symbols[i] = s;
	st->field_reach[i] = da_all_fields_mask(s->type);
	st->init_reach[i] = 1;
	st->init_used[i] = 0;
}

static void
da_kill(DAState* st, Symbol* s) {
	int i;

	i = da_find(st, s);
	if (i < 0)
		return;
	st->field_reach[i] = 0;
	st->init_reach[i] = 0;
}

static void
da_kill_field(DAState* st, Symbol* s, const char* fname) {
	int i, idx;

	i = da_find(st, s);
	if (i < 0 || s == NULL)
		return;
	/* Unions share storage — any field store kills the whole init. */
	if (s->type && s->type->kind == TyUnion) {
		da_kill(st, s);
		return;
	}
	idx = da_field_index(s->type, fname);
	if (idx < 0)
		return; /* nested / unknown field — leave reach alone */
	st->field_reach[i] &= ~(1ULL << idx);
	st->init_reach[i] = st->field_reach[i] != 0;
}

static void
da_copy(DAState* dst, DAState* src) {
	int i;

	da_grow(dst, src->n);
	if (src->n > 0) {
		memcpy(dst->symbols, src->symbols, (size_t)src->n * sizeof(Symbol*));
		memcpy(dst->init_reach, src->init_reach, (size_t)src->n);
		memcpy(dst->field_reach, src->field_reach, (size_t)src->n * sizeof(uint64_t));
	}
	dst->n = src->n;
	dst->defers = src->defers;
	/* Branch-local used bits start clear; OR into parent at join. */
	for (i = 0; i < dst->n; i++)
		dst->init_used[i] = 0;
}

/* Absorb a symbol from a branch into dst (inner decl). */
static void
da_absorb(DAState* dst, DAState* src, int si) {
	int i;
	Symbol* s;

	s = src->symbols[si];
	i = da_find(dst, s);
	if (i < 0) {
		da_grow(dst, dst->n + 1);
		i = dst->n++;
		dst->symbols[i] = s;
		dst->init_reach[i] = src->init_reach[si];
		dst->init_used[i] = src->init_used[si];
		dst->field_reach[i] = src->field_reach[si];
		return;
	}
	dst->field_reach[i] |= src->field_reach[si];
	dst->init_reach[i] = dst->field_reach[i] != 0;
	dst->init_used[i] =
		(unsigned char)(dst->init_used[i] | src->init_used[si]);
}

/*
 * After a branch whose arms were da_copy'd from dst: union reach; OR uses.
 * Inner decls tracked only on an arm are absorbed into dst.
 */
static void
da_join(DAState* dst, DAState* a, DAState* b) {
	int i;
	uint64_t fa, fb;

	for (i = 0; i < dst->n; i++) {
		int ja = da_find(a, dst->symbols[i]);
		int jb = da_find(b, dst->symbols[i]);

		fa = ja >= 0 ? a->field_reach[ja] : 0;
		fb = jb >= 0 ? b->field_reach[jb] : 0;
		dst->field_reach[i] = fa | fb;
		dst->init_reach[i] = dst->field_reach[i] != 0;
		dst->init_used[i] = (unsigned char)(
			dst->init_used[i] | (ja >= 0 ? a->init_used[ja] : 0) |
			(jb >= 0 ? b->init_used[jb] : 0));
	}
	for (i = 0; i < a->n; i++) {
		if (da_find(dst, a->symbols[i]) < 0)
			da_absorb(dst, a, i);
	}
	for (i = 0; i < b->n; i++) {
		if (da_find(dst, b->symbols[i]) < 0)
			da_absorb(dst, b, i);
	}
}

/* After a body that may not run: OR uses into dst, keep dst reach; absorb inner decls. */
static void
da_or_used(DAState* dst, DAState* src) {
	int i, j;

	for (i = 0; i < src->n; i++) {
		j = da_find(dst, src->symbols[i]);
		if (j >= 0)
			dst->init_used[j] = (unsigned char)(dst->init_used[j] | src->init_used[i]);
		else
			da_absorb(dst, src, i);
	}
}

/* A case label is also reached straight from the switch: rejoin the pre-switch reach. */
static void
da_case_entry(DAState* dst, DAState* entry) {
	int i, j;

	for (i = 0; i < entry->n; i++) {
		j = da_find(dst, entry->symbols[i]);
		if (j < 0)
			continue;
		dst->field_reach[j] |= entry->field_reach[i];
		dst->init_reach[j] = dst->field_reach[j] != 0;
	}
}

static void da_expr(Compiler* c, Node* n, DAState* st, int as_lval);
static void da_stmt(Compiler* c, Node* n, DAState* st);
static void da_init(Compiler* c, Initializer* in, DAState* st);

/* Read of x: if any decl-init field still reaches, it was observed. */
static void
da_use(DAState* st, Node* n) {
	int i;

	if (n == NULL || n->kind != NdName || n->symbol == NULL)
		return;
	i = da_find(st, n->symbol);
	if (i >= 0 && st->field_reach[i])
		st->init_used[i] = 1;
}

static void
da_mark_lhs(DAState* st, Node* n) {
	if (n == NULL)
		return;
	if (n->kind == NdName) {
		da_kill(st, n->symbol);
		return;
	}
	/* p.x = … — kill only field x when p is a tracked local Name. */
	if (n->kind == NdDot && n->a && n->a->kind == NdName && n->s)
		da_kill_field(st, n->a->symbol, n->s);
	if (n->kind == NdComma)
		da_mark_lhs(st, n->b);
}

static void
da_init(Compiler* c, Initializer* in, DAState* st) {
	int i;

	if (in == NULL)
		return;
	if (in->expr)
		da_expr(c, in->expr, st, 0);
	for (i = 0; i < in->items_len; i++)
		da_init(c, &in->items[i], st);
}

static void
da_expr(Compiler* c, Node* n, DAState* st, int as_lval) {
	DAState a = { 0 }, b = { 0 };
	int i;

	if (n == NULL)
		return;
	switch (n->kind) {
	case NdLit:
	case NdStr:
	case NdSizeofT:
	case NdTypeArg:
	case NdSkip:
		return;
	case NdSizeof:
		return;
	case NdName:
		if (!as_lval)
			da_use(st, n);
		return;
	case NdAddr:
		/* &x / &p.x / &a[i]: conservatively observe the current value. */
		da_expr(c, n->a, st, 0);
		return;
	case NdAssign:
		da_expr(c, n->b, st, 0);
		if (n->op != PnEq)
			da_expr(c, n->a, st, 0);
		else
			da_expr(c, n->a, st, 1);
		da_mark_lhs(st, n->a);
		return;
	case NdUn:
		if (n->op == PnPlusPlus || n->op == PnMinusMinus) {
			da_expr(c, n->a, st, 0);
			da_mark_lhs(st, n->a);
			return;
		}
		da_expr(c, n->a, st, 0);
		return;
	case NdPost:
		da_expr(c, n->a, st, 0);
		da_mark_lhs(st, n->a);
		return;
	case NdBin:
		if (n->op == PnAmpAmp || n->op == PnPipePipe) {
			da_expr(c, n->a, st, 0);
			da_copy(&a, st);
			da_expr(c, n->b, &a, 0);
			da_or_used(st, &a);
			/* RHS may not run — keep pre-op reach */
			da_release(&a);
			return;
		}
		da_expr(c, n->a, st, 0);
		da_expr(c, n->b, st, 0);
		return;
	case NdCond:
		da_expr(c, n->a, st, 0);
		da_copy(&a, st);
		da_copy(&b, st);
		da_expr(c, n->b, &a, 0);
		da_expr(c, n->c, &b, 0);
		da_join(st, &a, &b);
		da_release(&a);
		da_release(&b);
		return;
	case NdComma:
		da_expr(c, n->a, st, 0);
		da_expr(c, n->b, st, as_lval);
		return;
	case NdCall:
		for (i = 0; i < n->children_len; i++)
			da_expr(c, n->children[i], st, 0);
		da_expr(c, n->a, st, 0);
		return;
	case NdCast:
		/* (void)x observes x (same as a read for dead-init). */
		da_expr(c, n->a, st, 0);
		return;
	case NdDeref:
		/* *p / *p = … reads the pointer value even as a store address. */
		da_expr(c, n->a, st, 0);
		return;
	case NdArrow:
		da_expr(c, n->a, st, 0);
		return;
	case NdIndex:
		da_expr(c, n->a, st,
			as_lval && is_array(n->a ? n->a->type : NULL));
		da_expr(c, n->b, st, 0);
		return;
	case NdSubrange:
	case NdDot:
	case NdTupleLit:
		/* p.x on a pointer p reads p even as a store target. */
		da_expr(c, n->a, st,
			as_lval && n->kind == NdDot && !is_ptr(n->a ? n->a->type : NULL));
		da_expr(c, n->b, st, 0);
		da_expr(c, n->c, st, 0);
		for (i = 0; i < n->children_len; i++)
			da_expr(c, n->children[i], st, 0);
		return;
	case NdInit:
		da_init(c, n->init, st);
		return;
	default:
		da_expr(c, n->a, st, 0);
		da_expr(c, n->b, st, 0);
		da_expr(c, n->c, st, 0);
		for (i = 0; i < n->children_len; i++)
			da_expr(c, n->children[i], st, 0);
		if (n->init)
			da_init(c, n->init, st);
		return;
	}
}

static void
for_init_da(Compiler* c, Node* init, DAState* st) {
	if (init && init->kind == NdDecl)
		da_stmt(c, init, st);
	else
		da_expr(c, init, st, 0);
}

/* Run pending defer bodies registered at index from and up, last first. */
static void
da_run_defers(Compiler* c, DAState* st, int from) {
	int i;

	for (i = st->defers->n - 1; i >= from; i--)
		da_stmt(c, st->defers->v[i], st);
}

/* return/break/continue leave through these defers on this path only. */
static void
da_exit(Compiler* c, DAState* st, int from) {
	DAState a = { 0 };

	da_copy(&a, st);
	da_run_defers(c, &a, from);
	da_or_used(st, &a);
	da_release(&a);
}

static void
da_stmt(Compiler* c, Node* n, DAState* st) {
	DAState a = { 0 }, b = { 0 };
	DADefers* d = st->defers;
	int i, has_init, mark, loop;

	if (n == NULL)
		return;
	mark = d->n;
	loop = d->loop;
	switch (n->kind) {
	case NdDecl:
		da_init(c, n->init, st);
		has_init = n->init != NULL &&
			   (n->init->expr != NULL || n->init->items_len > 0 || n->init->is_list);
		if (n->symbol && has_init)
			da_track(st, n->symbol);
		return;
	case NdBlock:
		for (i = 0; i < n->children_len; i++)
			da_stmt(c, n->children[i], st);
		da_run_defers(c, st, mark);
		d->n = mark;
		return;
	case NdIf:
		da_expr(c, n->a, st, 0);
		da_copy(&a, st);
		da_copy(&b, st);
		da_stmt(c, n->b, &a);
		if (n->c)
			da_stmt(c, n->c, &b);
		da_join(st, &a, &b);
		da_release(&a);
		da_release(&b);
		return;
	case NdWhile:
		da_expr(c, n->a, st, 0);
		da_copy(&a, st);
		d->loop = mark;
		da_stmt(c, n->b, &a);
		d->loop = loop;
		da_or_used(st, &a);
		/* body may not run — keep pre-loop reach */
		da_release(&a);
		return;
	case NdDo:
		d->loop = mark;
		da_stmt(c, n->a, st);
		d->loop = loop;
		da_expr(c, n->b, st, 0);
		return;
	case NdFor:
		for_init_da(c, n->a, st);
		da_expr(c, n->b, st, 0);
		da_copy(&a, st);
		d->loop = mark;
		if (n->children_len > 0)
			da_stmt(c, n->children[0], &a);
		d->loop = loop;
		da_expr(c, n->c, &a, 0);
		da_or_used(st, &a);
		da_release(&a);
		return;
	case NdSwitch:
		/* Conservative: case assigns do not kill after the switch. */
		da_expr(c, n->a, st, 0);
		da_copy(&a, st);
		if (n->b && n->b->kind == NdBlock) {
			for (i = 0; i < n->b->children_len; i++) {
				Node* k = n->b->children[i];

				if (k->kind == NdCase || k->kind == NdDefault)
					da_case_entry(&a, st);
				else
					da_stmt(c, k, &a);
			}
			da_run_defers(c, &a, mark);
			d->n = mark;
		} else
			da_stmt(c, n->b, &a);
		da_or_used(st, &a);
		da_release(&a);
		return;
	case NdCase:
	case NdDefault:
		return;
	case NdLabel:
		da_stmt(c, n->a, st);
		return;
	case NdReturn:
		da_expr(c, n->a, st, 0);
		da_exit(c, st, 0);
		return;
	case NdDefer:
		/* Runs at scope exit, not here. */
		if (d->n == d->cap) {
			d->cap = d->cap ? d->cap * 2 : 8;
			d->v = xrealloc(d->v, (size_t)d->cap * sizeof(Node*));
		}
		d->v[d->n++] = n->a;
		return;
	case NdBreak:
	case NdContinue:
		/* break in a switch exits fewer defers; running down to the loop over-counts uses only. */
		da_exit(c, st, loop);
		return;
	case NdGoto:
	case NdFallthrough:
	case NdSkip:
		return;
	default:
		da_expr(c, n, st, 0);
		return;
	}
}

/* .mc only: scalar/aggregate decl init never read before overwrite. */
static void
check_dead_init_func(Compiler* c, Node* fn) {
	DADefers defers = { 0 };
	DAState st = { 0 };
	int i;
	Symbol* s;

	if (fn == NULL || fn->kind != NdFunc || fn->a == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	if (da_has_goto(fn->a))
		return;
	st.defers = &defers;
	da_stmt(c, fn->a, &st);
	free(defers.v);
	for (i = 0; i < st.n; i++) {
		if (st.init_used[i])
			continue;
		s = st.symbols[i];
		if (s && s->name)
			error_at(c, s->span,
				 "initializer of '%s' is never used; every path assigns "
				 "before reading it (initialize at the first assignment "
				 "instead of a placeholder)",
				 s->name);
	}
	da_release(&st);
}

static int stmt_returns(Compiler* c, Node* n);

// True if a break appears outside an inner loop/switch (conservative for falloff).
static int node_has_break(Node* n) {
	if (n == NULL) {
		return 0;
	}
	if (n->kind == NdBreak) {
		return 1;
	}
	/* nested loop/switch break targets inner, not outer — still conservative */
	if (n->kind == NdWhile || n->kind == NdFor || n->kind == NdDo || n->kind == NdSwitch) {
		return 0;
	}
	if (node_has_break(n->a) || node_has_break(n->b) || node_has_break(n->c)) {
		return 1;
	}
	for (int i = 0; i < n->children_len; i++) {
		if (node_has_break(n->children[i])) {
			return 1;
		}
	}
	return 0;
}

// True if a goto label appears anywhere in n.
static int node_has_label(Node* n) {
	if (n == NULL) {
		return 0;
	}
	if (n->kind == NdLabel) {
		return 1;
	}
	if (node_has_label(n->a) || node_has_label(n->b) || node_has_label(n->c)) {
		return 1;
	}
	for (int i = 0; i < n->children_len; i++) {
		if (node_has_label(n->children[i])) {
			return 1;
		}
	}
	return 0;
}

// True if n is a constant expression evaluating to non-zero.
static int is_const_nonzero(Compiler* c, Node* n) {
	int64_t v;
	return n != NULL && eval_const(c, n, &v) && v != 0;
}

enum { SwitchCaseMax = 256,
       SwitchRangeMax = 256 };

typedef struct SwitchCases SwitchCases;
struct SwitchCases {
	int64_t v[SwitchCaseMax];
	int n;
	int has_default;
	int overflow;
};

// True if val is already listed in the collected switch cases.
static int swcases_has(SwitchCases* sc, int64_t val) {
	for (int i = 0; i < sc->n; i++) {
		if (sc->v[i] == val) {
			return 1;
		}
	}
	return 0;
}

// Add one case value; set overflow when the table is full.
static int swcases_add(SwitchCases* sc, int64_t val) {
	if (sc->has_default || sc->overflow) {
		return 0;
	}
	if (swcases_has(sc, val)) {
		return 0;
	}
	if (sc->n >= SwitchCaseMax) {
		sc->overflow = 1;
		return -1;
	}
	sc->v[sc->n++] = val;
	return 0;
}

// Expand an inclusive case range into individual values (bounded work).
static int swcases_add_range(SwitchCases* sc, int64_t lo, int64_t hi) {
	if (hi < lo) {
		return 0;
	}
	if ((uint64_t)hi - (uint64_t)lo > SwitchRangeMax) {
		sc->overflow = 1;
		return -1;
	}
	for (int64_t v = lo;;) {
		if (swcases_add(sc, v) < 0) {
			return -1;
		}
		if (v == hi) {
			break;
		}
		v++;
	}
	return 0;
}

// Recursively gather case labels from a switch body (not nested switches).
static void swcases_collect(Node* n, SwitchCases* sc) {
	if (n == NULL || sc->overflow) {
		return;
	}
	if (n->kind == NdCase) {
		if (swcases_add(sc, n->int_val) < 0) {
			return;
		}
		if (n->b) {
			(void)swcases_add_range(sc, n->int_val, n->b->int_val);
		}
		return;
	}
	if (n->kind == NdDefault) {
		sc->has_default = 1;
		return;
	}
	if (n->kind == NdSwitch)
		return;
	swcases_collect(n->a, sc);
	swcases_collect(n->b, sc);
	swcases_collect(n->c, sc);
	for (int i = 0; i < n->children_len; i++) {
		swcases_collect(n->children[i], sc);
	}
}

// Switch scrutinee type when it is a complete enum tag type.
static Type* switch_enum_type(Type* t) {
	if (t && t->kind == TyEnum && t->complete && t->tag) {
		return t;
	}
	return NULL;
}

// True if body covers every enumerator of et (or has default / overflow).
static int switch_enum_exhaustive(Compiler* c, Type* et, Node* body) {
	SwitchCases sc;
	Symbol* s;

	et = switch_enum_type(et);
	if (et == NULL) {
		return 0;
	}
	memset(&sc, 0, sizeof(sc));
	swcases_collect(body, &sc);
	if (sc.has_default || sc.overflow) {
		return sc.has_default;
	}
	for (s = c->syms.symbols; s; s = s->next) {
		if (s->hidden || s->dead) {
			continue;
		}
		if (s->kind != SkEnumCon || s->type == NULL || !type_eq(s->type, et)) {
			continue;
		}
		if (!swcases_has(&sc, s->int_val)) {
			return 0;
		}
	}
	return 1;
}

// Diagnose enum switches in user code that omit a constant.
static void
check_switch_enum_exhaust(Compiler* c, Node* sw) {
	Type* et;
	SwitchCases sc;
	Symbol* s;

	if (sw == NULL || sw->kind != NdSwitch) {
		return;
	}
	if (!user_source(c, sw->span))
		return;
	et = switch_enum_type(sw->a ? sw->a->type : NULL);
	if (et == NULL)
		return;
	memset(&sc, 0, sizeof(sc));
	swcases_collect(sw->b, &sc);
	if (sc.has_default || sc.overflow)
		return;
	for (s = c->syms.symbols; s; s = s->next) {
		if (s->hidden || s->dead)
			continue;
		if (s->kind != SkEnumCon || s->type == NULL || !type_eq(s->type, et))
			continue;
		if (!swcases_has(&sc, s->int_val))
			error_at(c, sw->span, "switch on %s is not exhaustive; missing case %s",
				 et->tag, s->name ? s->name : "?");
	}
}

// Recursively find switches and check enum exhaustiveness.
static void
walk_enum_exhaust(Compiler* c, Node* n) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdSwitch) {
		check_switch_enum_exhaust(c, n);
		walk_enum_exhaust(c, n->b);
		return;
	}
	walk_enum_exhaust(c, n->a);
	walk_enum_exhaust(c, n->b);
	walk_enum_exhaust(c, n->c);
	for (i = 0; i < n->children_len; i++)
		walk_enum_exhaust(c, n->children[i]);
}

// Per-function entry for exhaustive enum switch checking.
static void
check_enum_exhaust_func(Compiler* c, Node* fn) {
	if (fn == NULL || fn->kind != NdFunc || fn->a == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	walk_enum_exhaust(c, fn->a);
}

// Switch returns on every value if there is a default, an exhaustive enum
// switch, and no path leaves the switch without returning.
static int
switch_returns(Compiler* c, Node* body, Type* swty) {
	int i, has_default, path_open, path_returned, falling, ok;
	Node* s;

	if (body == NULL)
		return 0;
	if (body->kind != NdBlock)
		return stmt_returns(c, body);
	has_default = 0;
	path_open = 0;
	path_returned = 0;
	falling = 0;
	ok = 1;
	for (i = 0; i < body->children_len; i++) {
		s = body->children[i];
		if (s->kind == NdCase || s->kind == NdDefault) {
			if (s->kind == NdDefault)
				has_default = 1;
			if (!falling) {
				if (path_open && !path_returned)
					ok = 0;
				path_open = 0;
				path_returned = 0;
			}
			falling = 0;
			continue;
		}
		/* Code after a return is dead unless a goto can land in it. */
		if (path_open && path_returned && !node_has_label(s))
			continue;
		if (s->kind == NdDefer || s->kind == NdSkip)
			continue;
		if (s->kind == NdFallthrough) {
			path_open = 1;
			path_returned = 0;
			falling = 1;
			continue;
		}
		if (s->kind == NdBreak) {
			ok = 0;
			path_open = 1;
			path_returned = 1;
			falling = 0;
			continue;
		}
		path_open = 1;
		falling = 0;
		if (stmt_returns(c, s))
			path_returned = 1;
		else
			path_returned = 0;
	}
	if (path_open && !path_returned)
		ok = 0;
	if (!has_default && !switch_enum_exhaustive(c, swty, body))
		ok = 0;
	return ok;
}

// True if every path through n returns (or never falls off).
static int
stmt_returns(Compiler* c, Node* n) {
	int i, ret;

	if (n == NULL)
		return 0;
	switch (n->kind) {
	case NdReturn:
		return 1;
	case NdGoto:
		/* path leaves; labels may still fall off — OK for linear tails */
		return 1;
	case NdBlock:
		ret = 0;
		for (i = 0; i < n->children_len; i++) {
			if (n->children[i]->kind == NdDefer)
				continue;
			/* Code after a return is dead unless a goto can land in it. */
			if (!ret || node_has_label(n->children[i]))
				ret = stmt_returns(c, n->children[i]);
		}
		return ret;
	case NdIf:
		return stmt_returns(c, n->b) && n->c != NULL && stmt_returns(c, n->c);
	case NdLabel:
		return stmt_returns(c, n->a);
	case NdWhile:
		if (is_const_nonzero(c, n->a) && !node_has_break(n->b))
			return 1;
		return 0;
	case NdFor:
		/* for(;0;) never; for(;;)/for(;1;) without break never falls off */
		if ((n->b == NULL || is_const_nonzero(c, n->b)) && !node_has_break(n->children_len > 0 ? n->children[0] : NULL))
			return 1;
		return 0;
	case NdDo:
		if (stmt_returns(c, n->a))
			return 1;
		if (is_const_nonzero(c, n->b) && !node_has_break(n->a))
			return 1;
		return 0;
	case NdSwitch:
		return switch_returns(c, n->b, n->a ? n->a->type : NULL);
	default:
		return 0;
	}
}

// Error when a non-void function body can fall off the end.
static void
check_falloff_func(Compiler* c, Node* fn) {
	Type* ret;

	if (fn == NULL || fn->kind != NdFunc || fn->type == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	ret = fn->type->base;
	if (ret == NULL || ret->kind == TyVoid)
		return;
	if (stmt_returns(c, fn->a))
		return;
	error_at(c, fn->span, "control reaches end of non-void function");
}

enum { GEDecl = 1,
       GELabel,
       GEGoto,
       GEDefer };

typedef struct GEvent GEvent;
struct GEvent {
	int kind;
	Node* n;
	Node* scope;
};

typedef struct GEList GEList;
struct GEList {
	GEvent* v;
	int n;
	int cap;
};

// Append one GEvent (decl/label/goto) to the linearized timeline.
static void
ge_add(GEList* ev, int kind, Node* n, Node* scope) {
	if (ev->n >= ev->cap) {
		ev->cap = ev->cap ? ev->cap * 2 : 64;
		ev->v = xrealloc(ev->v, (size_t)ev->cap * sizeof(GEvent));
	}
	ev->v[ev->n].kind = kind;
	ev->v[ev->n].n = n;
	ev->v[ev->n].scope = scope;
	ev->n++;
}

// Linearize decls, labels, and gotos in statement order for goto-over-decl checks.
static void
ge_walk(Node* n, Node* scope, GEList* ev) {
	int i;

	if (n == NULL)
		return;
	switch (n->kind) {
	case NdDecl:
		ge_add(ev, GEDecl, n, scope);
		return;
	case NdLabel:
		ge_add(ev, GELabel, n, n->scope);
		ge_walk(n->a, scope, ev);
		return;
	case NdGoto:
		ge_add(ev, GEGoto, n, n->scope);
		return;
	case NdDefer:
		ge_add(ev, GEDefer, n, n->scope);
		return;
	case NdBlock:
		/* Decl-statement wrapper blocks have no scope; only lexical blocks do. */
		if (n->scope)
			scope = n;
		for (i = 0; i < n->children_len; i++)
			ge_walk(n->children[i], scope, ev);
		return;
	case NdIf:
		ge_walk(n->a, scope, ev);
		ge_walk(n->b, scope, ev);
		ge_walk(n->c, scope, ev);
		return;
	case NdWhile:
	case NdDo:
		ge_walk(n->a, scope, ev);
		ge_walk(n->b, scope, ev);
		return;
	case NdFor:
		ge_walk(n->a, scope, ev);
		ge_walk(n->b, scope, ev);
		ge_walk(n->c, scope, ev);
		for (i = 0; i < n->children_len; i++)
			ge_walk(n->children[i], scope, ev);
		return;
	case NdSwitch:
		ge_walk(n->a, scope, ev);
		ge_walk(n->b, scope, ev);
		return;
	default:
		ge_walk(n->a, scope, ev);
		ge_walk(n->b, scope, ev);
		ge_walk(n->c, scope, ev);
		for (i = 0; i < n->children_len; i++)
			ge_walk(n->children[i], scope, ev);
		return;
	}
}

// True when ancestor is scope itself or one of its lexical parents.
static int
scope_contains(Node* ancestor, Node* scope) {
	for (; scope; scope = scope->scope)
		if (scope == ancestor)
			return 1;
	return 0;
}

// Reject gotos that enter scopes or skip declarations/defer registration.
static void
check_goto_over_decl(Compiler* c, Node* fn) {
	GEList list = {0};
	GEvent* ev;
	int nev, i, j, k;
	Node *g, *lab, *d;
	const char* name;

	if (fn == NULL || fn->kind != NdFunc || fn->a == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	ge_walk(fn->a, fn->a, &list);
	ev = list.v;
	nev = list.n;
	for (i = 0; i < nev; i++) {
		if (ev[i].kind != GEGoto)
			continue;
		g = ev[i].n;
		name = g->s;
		if (name == NULL)
			continue;
		if (g->symbol == NULL || !g->symbol->defined) {
			error_at(c, g->span, "goto references undefined label '%s'", name);
			continue;
		}
		lab = NULL;
		for (j = 0; j < nev; j++) {
			if (ev[j].kind == GELabel && ev[j].n->s && strcmp(ev[j].n->s, name) == 0) {
				lab = ev[j].n;
				break;
			}
		}
		if (lab == NULL)
			continue;
		if (!scope_contains(lab->scope, g->scope)) {
			error_at(c, g->span, "goto enters a different lexical scope");
			continue;
		}
		if (j <= i)
			continue; /* backward goto */
		for (k = i + 1; k < j; k++) {
			/* Decls/defers in blocks closed before the label are out of scope there. */
			if (!scope_contains(ev[k].scope, lab->scope))
				continue;
			if (ev[k].kind == GEDefer) {
				error_at(c, g->span, "goto jumps over a defer");
				help_topic(c, "defer");
				break;
			}
			if (ev[k].kind != GEDecl)
				continue;
			d = ev[k].n;
			if (d->symbol && d->symbol->name)
				error_at(c, g->span,
					 "goto jumps over declaration of '%s'", d->symbol->name);
			else
				error_at(c, g->span, "goto jumps over a declaration");
			break;
		}
	}
	free(list.v);
}

static void check_unseq_init(Compiler* c, Initializer* in);

// True if evaluating n can modify symbol s (for unsequenced side-effect checks).
static int
expr_modifies_symbol(Node* n, Symbol* s) {
	int i;

	if (n == NULL || s == NULL)
		return 0;
	switch (n->kind) {
	case NdAssign:
		if (n->a && n->a->kind == NdName && n->a->symbol == s)
			return 1;
		return expr_modifies_symbol(n->a, s) || expr_modifies_symbol(n->b, s);
	case NdPost:
	case NdUn:
		if ((n->op == PnPlusPlus || n->op == PnMinusMinus) && n->a && n->a->kind == NdName && n->a->symbol == s)
			return 1;
		return expr_modifies_symbol(n->a, s);
	case NdCond:
		return expr_modifies_symbol(n->a, s) || expr_modifies_symbol(n->b, s) || expr_modifies_symbol(n->c, s);
	case NdCall:
		if (expr_modifies_symbol(n->a, s))
			return 1;
		for (i = 0; i < n->children_len; i++)
			if (expr_modifies_symbol(n->children[i], s))
				return 1;
		return 0;
	case NdComma:
	case NdBin:
	case NdIndex:
	case NdDot:
	case NdArrow:
		return expr_modifies_symbol(n->a, s) || expr_modifies_symbol(n->b, s);
	case NdCast:
	case NdAddr:
	case NdDeref:
	case NdSizeof:
		return expr_modifies_symbol(n->a, s);
	default:
		for (i = 0; i < n->children_len; i++)
			if (expr_modifies_symbol(n->children[i], s))
				return 1;
		return 0;
	}
}

// Diagnose a = f(a, …) style unsequenced updates in one expression.
static void
check_unseq_expr(Compiler* c, Node* n) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdAssign && n->a && n->a->kind == NdName && n->a->symbol && user_source(c, n->span) && expr_modifies_symbol(n->b, n->a->symbol))
		error_at(c, n->span, "unsequenced modification of '%s'", n->a->symbol->name);
	check_unseq_expr(c, n->a);
	check_unseq_expr(c, n->b);
	check_unseq_expr(c, n->c);
	for (i = 0; i < n->children_len; i++)
		check_unseq_expr(c, n->children[i]);
	if (n->init)
		check_unseq_init(c, n->init);
}

// Walk initializer expressions for unsequenced modification checks.
static void
check_unseq_init(Compiler* c, Initializer* in) {
	int i;

	if (in == NULL)
		return;
	check_unseq_expr(c, in->expr);
	for (i = 0; i < in->items_len; i++)
		check_unseq_init(c, &in->items[i]);
}

// Per-function pass for unsequenced assignment diagnostics.
static void
check_unseq_func(Compiler* c, Node* fn) {
	if (fn == NULL || fn->kind != NdFunc || fn->a == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	check_unseq_expr(c, fn->a);
}

/* ---- statement walk / unused / discard ---- */
/*
 * Structural statement walk — no CFG joins / state merge.
 * Visits statement children per the Node layout table in ast.h (bodies of
 * if/while/do/for/switch/label/defer; for init+step; block children). Conditions
 * are not walked (they are expressions, not statement positions).
 *
 * visit(c, n, ctx) runs on each reached node. Return 0 to recurse with the
 * default children; non-zero skips default recursion (handled or pruned).
 */
typedef int (*StmtVisitFn)(Compiler* c, Node* n, void* ctx);

// Depth-first walk of statement positions; visit may prune default recursion.
static void
walk_stmt(Compiler* c, Node* n, StmtVisitFn visit, void* ctx) {
	int i;

	if (n == NULL)
		return;
	if (visit && visit(c, n, ctx))
		return;
	switch (n->kind) {
	case NdBlock:
		for (i = 0; i < n->children_len; i++)
			walk_stmt(c, n->children[i], visit, ctx);
		return;
	case NdIf:
		walk_stmt(c, n->b, visit, ctx);
		walk_stmt(c, n->c, visit, ctx);
		return;
	case NdWhile:
		walk_stmt(c, n->b, visit, ctx);
		return;
	case NdDo:
		walk_stmt(c, n->a, visit, ctx);
		return;
	case NdFor:
		walk_stmt(c, n->a, visit, ctx);
		if (n->children_len > 0)
			walk_stmt(c, n->children[0], visit, ctx);
		walk_stmt(c, n->c, visit, ctx);
		return;
	case NdSwitch:
		walk_stmt(c, n->b, visit, ctx);
		return;
	case NdLabel:
	case NdDefer:
		walk_stmt(c, n->a, visit, ctx);
		return;
	default:
		return;
	}
}

// True if n is a cast to void.
static int
is_void_cast(Node* n) {
	return n && n->kind == NdCast && n->type && n->type->kind == TyVoid;
}

// Callee symbol for a typed call (after overload / method lowering).
static Symbol*
call_callee_symbol(Node* n) {
	if (n == NULL || n->kind != NdCall || n->a == NULL || n->a->kind != NdName)
		return NULL;
	return n->a->symbol;
}

// True if n is a discarded [[nodiscard]] call used as an expression statement.
static int
is_discarded_nodiscard_expr(Node* n) {
	Symbol* s;

	if (n == NULL)
		return 0;
	if (is_void_cast(n))
		return 0;
	if (n->kind == NdComma)
		return is_discarded_nodiscard_expr(n->b);
	if (n->kind != NdCall)
		return 0;
	if (n->type && n->type->kind == TyVoid)
		return 0;
	s = call_callee_symbol(n);
	return s && s->nodiscard;
}

// StmtVisitFn: error on discarded [[nodiscard]] returns; prune non-statement forms.
static int
discard_nodiscard_visit(Compiler* c, Node* n, void* ctx) {
	(void)ctx;
	switch (n->kind) {
	case NdBlock:
	case NdIf:
	case NdWhile:
	case NdDo:
	case NdFor:
	case NdSwitch:
	case NdLabel:
	case NdDefer:
		return 0;
	case NdCase:
	case NdDefault:
	case NdDecl:
	case NdReturn:
	case NdBreak:
	case NdContinue:
	case NdGoto:
	case NdFallthrough:
	case NdSkip:
		return 1;
	default:
		if (user_source(c, n->span) && is_discarded_nodiscard_expr(n))
			error_at(c, n->span,
				 "discarded [[nodiscard]] return value; assign it or cast to void");
		return 1;
	}
}

// Walk a statement tree for discarded [[nodiscard]] call results.
static void
check_discard_nodiscard_stmt(Compiler* c, Node* n) {
	walk_stmt(c, n, discard_nodiscard_visit, NULL);
}


// True if name looks like an internal __temp (skip unused warnings).
static int
is_compiler_temp_name(const char* name) {
	return name && name[0] == '_' && name[1] == '_';
}

// After marking uses, report unused locals and parameters in user functions.
static void
check_unused_func(Compiler* c, Node* fn) {
	Symbol *s, *owner;

	if (fn == NULL || fn->kind != NdFunc || fn->symbol == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	owner = fn->symbol;
	mark_symbol_used(fn->a);
	for (s = c->syms.symbols; s; s = s->next) {
		if (s->owner != owner || s->kind != SkVar || s->used || s->maybe_unused)
			continue;
		if (is_compiler_temp_name(s->name))
			continue;
		if (s->storage == StParam)
			error_at(c, s->span.file ? s->span : fn->span,
				 "unused parameter '%s'", s->name);
		else
			error_at(c, s->span.file ? s->span : fn->span,
				 "unused variable '%s'", s->name);
	}
}

// Per-function pass for discarded [[nodiscard]] return diagnostics.
static void
check_discard_nodiscard_func(Compiler* c, Node* fn) {
	if (fn == NULL || fn->kind != NdFunc || fn->a == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	check_discard_nodiscard_stmt(c, fn->a);
}

/* ---- method receiver: no null tests, no rebind ---- */

static Symbol*
method_receiver_param(Compiler* c, Node* fn) {
	Symbol *fs, *s;
	const char* rname;

	fs = fn->symbol;
	if (fs == NULL || !fs->is_method || fs->type == NULL || fs->type->param_names == NULL ||
	    fs->type->param_names[0] == NULL)
		return NULL;
	rname = fs->type->param_names[0];
	for (s = c->syms.symbols; s; s = s->next) {
		/* Params are marked dead after the function block closes; still valid. */
		if (s->owner != fs || s->kind != SkVar || s->storage != StParam)
			continue;
		if (s->name && strcmp(s->name, rname) == 0)
			return s;
	}
	return NULL;
}

static int
is_receiver_name(Node* n, Symbol* recv) {
	return n && n->kind == NdName && n->symbol == recv;
}

static void check_method_recv_expr(Compiler* c, Node* n, Symbol* recv);
static void check_method_recv_cond(Compiler* c, Node* n, Symbol* recv);
static void check_method_recv_init(Compiler* c, Initializer* in, Symbol* recv);

// Condition / boolean context: bare receiver is a null test.
static void
check_method_recv_cond(Compiler* c, Node* n, Symbol* recv) {
	if (n == NULL || recv == NULL)
		return;
	if (is_receiver_name(n, recv)) {
		error_at(c, n->span,
			 "cannot test method receiver '%s' for null; callers must pass a live object",
			 recv->name);
		help_topic(c, "methods");
		return;
	}
	if (n->kind == NdUn && n->op == PnBang && is_receiver_name(n->a, recv)) {
		error_at(c, n->span,
			 "cannot test method receiver '%s' for null; callers must pass a live object",
			 recv->name);
		help_topic(c, "methods");
		return;
	}
	if (n->kind == NdBin && (n->op == PnAmpAmp || n->op == PnPipePipe)) {
		check_method_recv_cond(c, n->a, recv);
		check_method_recv_cond(c, n->b, recv);
		return;
	}
	if (n->kind == NdCast) {
		check_method_recv_cond(c, n->a, recv);
		return;
	}
	check_method_recv_expr(c, n, recv);
}

static void
check_method_recv_expr(Compiler* c, Node* n, Symbol* recv) {
	int i;

	if (n == NULL || recv == NULL)
		return;
	if (n->kind == NdAssign) {
		if (is_receiver_name(n->a, recv)) {
			error_at(c, n->span,
				 "cannot rebind method receiver '%s'; mutate through it instead",
				 recv->name);
			help_topic(c, "methods");
		}
		check_method_recv_expr(c, n->a, recv);
		check_method_recv_expr(c, n->b, recv);
		return;
	}
	if (n->kind == NdBin && (n->op == PnEqEq || n->op == PnBangEq)) {
		if ((is_receiver_name(n->a, recv) && is_null_expr(n->b)) ||
		    (is_receiver_name(n->b, recv) && is_null_expr(n->a))) {
			error_at(c, n->span,
				 "cannot compare method receiver '%s' to null; callers must pass a live object",
				 recv->name);
			help_topic(c, "methods");
		}
		check_method_recv_expr(c, n->a, recv);
		check_method_recv_expr(c, n->b, recv);
		return;
	}
	if (n->kind == NdUn && n->op == PnBang && is_receiver_name(n->a, recv)) {
		error_at(c, n->span,
			 "cannot test method receiver '%s' for null; callers must pass a live object",
			 recv->name);
		help_topic(c, "methods");
		return;
	}
	if (n->kind == NdUn && (n->op == PnPlusPlus || n->op == PnMinusMinus) && is_receiver_name(n->a, recv)) {
		error_at(c, n->span,
			 "cannot rebind method receiver '%s'; mutate through it instead",
			 recv->name);
		help_topic(c, "methods");
		return;
	}
	if (n->kind == NdPost && is_receiver_name(n->a, recv)) {
		error_at(c, n->span,
			 "cannot rebind method receiver '%s'; mutate through it instead",
			 recv->name);
		help_topic(c, "methods");
		return;
	}
	switch (n->kind) {
	case NdIf:
	case NdWhile:
		check_method_recv_cond(c, n->a, recv);
		check_method_recv_expr(c, n->b, recv);
		check_method_recv_expr(c, n->c, recv);
		break;
	case NdDo:
		check_method_recv_expr(c, n->a, recv);
		check_method_recv_cond(c, n->b, recv);
		break;
	case NdFor:
		check_method_recv_expr(c, n->a, recv);
		check_method_recv_cond(c, n->b, recv);
		check_method_recv_expr(c, n->c, recv);
		for (i = 0; i < n->children_len; i++)
			check_method_recv_expr(c, n->children[i], recv);
		break;
	case NdCond:
		check_method_recv_cond(c, n->a, recv);
		check_method_recv_expr(c, n->b, recv);
		check_method_recv_expr(c, n->c, recv);
		break;
	case NdBin:
		if (n->op == PnAmpAmp || n->op == PnPipePipe) {
			check_method_recv_cond(c, n->a, recv);
			check_method_recv_cond(c, n->b, recv);
		} else {
			check_method_recv_expr(c, n->a, recv);
			check_method_recv_expr(c, n->b, recv);
		}
		break;
	default:
		check_method_recv_expr(c, n->a, recv);
		check_method_recv_expr(c, n->b, recv);
		check_method_recv_expr(c, n->c, recv);
		for (i = 0; i < n->children_len; i++)
			check_method_recv_expr(c, n->children[i], recv);
		if (n->init)
			check_method_recv_init(c, n->init, recv);
		break;
	}
}

static void
check_method_recv_init(Compiler* c, Initializer* in, Symbol* recv) {
	int i;

	if (in == NULL)
		return;
	check_method_recv_expr(c, in->expr, recv);
	for (i = 0; i < in->items_len; i++)
		check_method_recv_init(c, &in->items[i], recv);
}

static void
check_method_receiver_func(Compiler* c, Node* fn) {
	Symbol* recv;

	if (fn == NULL || fn->kind != NdFunc || fn->a == NULL || fn->symbol == NULL)
		return;
	if (!fn->symbol->is_method || !user_source(c, fn->span))
		return;
	recv = method_receiver_param(c, fn);
	if (recv == NULL)
		return;
	check_method_recv_expr(c, fn->a, recv);
}

/*
 * Stack escape + [[provides]] / [[releases]] / [[retains]] / [[region]].
 *
 * Cut (do not deepen without a new bug class):
 * - Whole-object taint on locals (one stack/owned/dead bit per name).
 *   Field stores into pointer-carrying aggregates are weak updates.
 * - No path correlation: outer owners on early-return arms are not reported.
 * - Loops: exactly two passes (silent, then reported), not a fixpoint.
 * - One infer walk for [[retains]]/[[borrows]], then one diagnostic walk.
 * Non-goals: per-field ownership, call-graph fixpoints, points-to.
 */
/* ---- stack escape + ownership (asymmetric: prove .mc) ---- */

enum {
	MaxRegionDeps = 4,
	MaxDeferKills = 32,
	MaxDeferOwned = 32
};

typedef struct EscapeState EscapeState;
struct EscapeState {
	Compiler* c; /* for fail-closed limit diagnostics */
	Symbol** syms;
	unsigned char* stack_taint;
	unsigned char* dead_taint; /* may hold a value a defer will release */
	unsigned char* owned_taint; /* still owes release / retain / provides-return */
	int* alias_gid; /* Name→Name pointer/T[..] copy groups; 0 = unset */
	int alias_gen; /* next fresh group id */
	Symbol** region_deps; /* n * MaxRegionDeps: views into [[region]] objects */
	unsigned char* region_dep_n;
	unsigned char* region_dep_overflow; /* deps truncated; treat conservatively */
	uint64_t* param_bits;
	unsigned char* leak_reported; /* owned-leak diagnostic already issued */
	int n;
	int cap;
	Symbol* params[MaxParams];
	int nparams;
	Type* fnty;
	Symbol* fnsym;
	int fn_provides;
	int infer;
	int diag;
	/* Defers in nested blocks: kill[i] invalidated at exit of scope i. */
	Symbol* kill[MaxDeferDepth][MaxDeferKills];
	int kill_n[MaxDeferDepth];
	int scope_depth;
	/* Innermost break target (loop/switch) and continue target (loop). */
	struct EscEdge* brk;
	struct EscEdge* cont;
	struct EscSwitch* sw; /* innermost switch whose body block is being walked */
};

/* Switch body walk: each case label restarts from the scrutinee state. */
typedef struct EscSwitch EscSwitch;
struct EscSwitch {
	Node* body;
	unsigned char* dead;
	unsigned char* owned;
	int dn, on;
	int exits; /* current case path already left (break/return/…) */
	int has_default;
};

/* Union of dead/owned bits over every break or continue edge to one target. */
typedef struct EscEdge EscEdge;
struct EscEdge {
	unsigned char* dead;
	unsigned char* owned;
	int n;
	int hit;
};

static int
sym_is_stack_object(Symbol* s) {
	if (s == NULL || s->kind != SkVar)
		return 0;
	return s->storage == StLocal || s->storage == StParam;
}

static int
type_may_carry_ptr(Type* t) {
	Field* f;

	if (t == NULL)
		return 0;
	if (is_ptr(t) || is_ranged(t))
		return 1;
	if (is_array(t))
		return type_may_carry_ptr(t->base);
	if (is_aggr(t) || is_tuple(t)) {
		for (f = t->fields; f; f = f->next) {
			if (type_may_carry_ptr(f->type))
				return 1;
		}
	}
	return 0;
}

static Symbol*
lvalue_stack_object(Node* n) {
	Type* bt;

	if (n == NULL)
		return NULL;
	if (n->kind == NdName && sym_is_stack_object(n->symbol))
		return n->symbol;
	if (n->kind == NdDot || n->kind == NdArrow) {
		bt = n->a ? n->a->type : NULL;
		if (bt && is_ptr(bt))
			return NULL;
		return lvalue_stack_object(n->a);
	}
	if (n->kind == NdIndex) {
		bt = n->a ? n->a->type : NULL;
		if (bt && is_ptr(bt))
			return NULL;
		return lvalue_stack_object(n->a);
	}
	return NULL;
}

/* Syntactic stack root in this frame (no taint). */
static Symbol*
expr_stack_addr_root(Node* n) {
	Symbol* s;
	Node* arg;
	const char* bn;

	if (n == NULL)
		return NULL;
	if (n->kind == NdAddr)
		return lvalue_stack_object(n->a);
	if (n->kind == NdCast)
		return expr_stack_addr_root(n->a);
	if (n->kind == NdComma)
		return expr_stack_addr_root(n->b);
	if (n->kind == NdCond) {
		s = expr_stack_addr_root(n->b);
		if (s)
			return s;
		return expr_stack_addr_root(n->c);
	}
	if (n->kind == NdName && sym_is_stack_object(n->symbol) && is_array(n->type))
		return n->symbol;
	if (n->kind == NdSubrange) {
		if (n->a && is_array(n->a->type))
			return lvalue_stack_object(n->a);
		return NULL;
	}
	if (n->kind == NdCall && n->a && n->a->kind == NdName && n->a->s && !n->a->symbol) {
		bn = n->a->s;
		if ((strcmp(bn, "ranged") == 0 || strcmp(bn, "ptr") == 0) &&
		    n->children_len >= 1) {
			arg = n->children[0];
			if (arg && arg->kind == NdName && sym_is_stack_object(arg->symbol) &&
			    is_array(arg->type))
				return arg->symbol;
			if (arg && is_array(arg->type)) {
				s = lvalue_stack_object(arg);
				if (s)
					return s;
			}
			return expr_stack_addr_root(arg);
		}
	}
	if (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0)
		return expr_stack_addr_root(n->a);
	if (n->kind == NdBin && (n->op == PnPlus || n->op == PnMinus)) {
		s = expr_stack_addr_root(n->a);
		if (s)
			return s;
		if (n->op == PnPlus)
			return expr_stack_addr_root(n->b);
	}
	return NULL;
}

static void
esc_release(EscapeState* st) {
	free(st->syms);
	free(st->stack_taint);
	free(st->dead_taint);
	free(st->owned_taint);
	free(st->alias_gid);
	free(st->region_deps);
	free(st->region_dep_n);
	free(st->region_dep_overflow);
	free(st->param_bits);
	free(st->leak_reported);
	st->leak_reported = NULL;
	st->syms = NULL;
	st->stack_taint = NULL;
	st->dead_taint = NULL;
	st->owned_taint = NULL;
	st->alias_gid = NULL;
	st->region_deps = NULL;
	st->region_dep_n = NULL;
	st->region_dep_overflow = NULL;
	st->param_bits = NULL;
	st->n = 0;
	st->cap = 0;
	st->alias_gen = 0;
}

static void
esc_grow(EscapeState* st, int need) {
	int ncap, i, j;

	if (need <= st->cap)
		return;
	ncap = st->cap ? st->cap * 2 : 32;
	while (ncap < need)
		ncap *= 2;
	st->syms = xrealloc(st->syms, (size_t)ncap * sizeof(Symbol*));
	st->stack_taint = xrealloc(st->stack_taint, (size_t)ncap);
	st->dead_taint = xrealloc(st->dead_taint, (size_t)ncap);
	st->owned_taint = xrealloc(st->owned_taint, (size_t)ncap);
	st->alias_gid = xrealloc(st->alias_gid, (size_t)ncap * sizeof(int));
	st->region_deps =
		xrealloc(st->region_deps, (size_t)ncap * MaxRegionDeps * sizeof(Symbol*));
	st->region_dep_n = xrealloc(st->region_dep_n, (size_t)ncap);
	st->region_dep_overflow = xrealloc(st->region_dep_overflow, (size_t)ncap);
	st->param_bits = xrealloc(st->param_bits, (size_t)ncap * sizeof(uint64_t));
	st->leak_reported = xrealloc(st->leak_reported, (size_t)ncap);
	for (i = st->cap; i < ncap; i++) {
		st->leak_reported[i] = 0;
		st->dead_taint[i] = 0;
		st->owned_taint[i] = 0;
		st->alias_gid[i] = 0;
		st->region_dep_n[i] = 0;
		st->region_dep_overflow[i] = 0;
		for (j = 0; j < MaxRegionDeps; j++)
			st->region_deps[i * MaxRegionDeps + j] = NULL;
	}
	st->cap = ncap;
}

static int
esc_find(EscapeState* st, Symbol* s) {
	int i;

	for (i = 0; i < st->n; i++) {
		if (st->syms[i] == s)
			return i;
	}
	return -1;
}

static int
esc_index(EscapeState* st, Symbol* s) {
	int i;

	if (s == NULL || s->kind != SkVar)
		return -1;
	if (s->storage != StLocal && s->storage != StParam)
		return -1;
	i = esc_find(st, s);
	if (i >= 0)
		return i;
	esc_grow(st, st->n + 1);
	i = st->n++;
	st->syms[i] = s;
	st->stack_taint[i] = 0;
	st->dead_taint[i] = 0;
	st->owned_taint[i] = 0;
	st->alias_gid[i] = ++st->alias_gen;
	st->region_dep_n[i] = 0;
	st->region_dep_overflow[i] = 0;
	st->param_bits[i] = 0;
	return i;
}

static void
esc_clear_region_deps(EscapeState* st, int i) {
	int j;

	if (i < 0)
		return;
	st->region_dep_n[i] = 0;
	st->region_dep_overflow[i] = 0;
	for (j = 0; j < MaxRegionDeps; j++)
		st->region_deps[i * MaxRegionDeps + j] = NULL;
}

static void
esc_add_region_dep(EscapeState* st, Symbol* dst, Symbol* region) {
	int i, j, n;

	if (dst == NULL || region == NULL)
		return;
	i = esc_index(st, dst);
	if (i < 0)
		return;
	if (st->region_dep_overflow[i])
		return;
	n = st->region_dep_n[i];
	for (j = 0; j < n; j++) {
		if (st->region_deps[i * MaxRegionDeps + j] == region)
			return;
	}
	if (n >= MaxRegionDeps) {
		st->region_dep_overflow[i] = 1;
		if (st->diag && st->c)
			error_at(st->c, dst->span,
				 "too many region dependencies on '%s' (limit %d); "
				 "split the local or reduce merges across pools",
				 dst->name ? dst->name : "", MaxRegionDeps);
		return;
	}
	st->region_deps[i * MaxRegionDeps + n] = region;
	st->region_dep_n[i] = (unsigned char)(n + 1);
}

static int
type_is_aliasable(Type* t) {
	return t != NULL && (is_ptr(t) || is_ranged(t));
}

/* Local/param that can share an alias group (ptr/T[..] or aggregate with pointers). */
static int
sym_can_alias(Symbol* s) {
	return s && sym_is_stack_object(s) &&
	       (type_is_aliasable(s->type) || type_may_carry_ptr(s->type));
}

/* Local/param Name (through cast/comma) or local.aggr.ptr field used as copy source. */
static Symbol*
alias_copy_src(Node* n) {
	Type* bt;

	if (n == NULL)
		return NULL;
	if (n->kind == NdCast)
		return alias_copy_src(n->a);
	if (n->kind == NdComma)
		return alias_copy_src(n->b);
	/* ranged(p, …) / ptr(s) view the same storage as p / s. */
	if (n->kind == NdCall && n->a && n->a->kind == NdName && n->a->s && !n->a->symbol &&
	    (strcmp(n->a->s, "ranged") == 0 || strcmp(n->a->s, "ptr") == 0) &&
	    n->children_len >= 1)
		return alias_copy_src(n->children[0]);
	if (n->kind == NdName && n->symbol && sym_can_alias(n->symbol) &&
	    type_is_aliasable(n->symbol->type))
		return n->symbol;
	/* b.p / b->p: alias with the local aggregate root when field is ptr/T[..]. */
	if ((n->kind == NdDot || n->kind == NdArrow) && n->a &&
	    type_is_aliasable(n->type)) {
		bt = n->a->type;
		if (n->a->kind == NdName && n->a->symbol && sym_can_alias(n->a->symbol) &&
		    bt && !is_ptr(bt) && type_may_carry_ptr(bt))
			return n->a->symbol;
	}
	return NULL;
}

/* Merge two symbols into one alias group; union dead bits (UAF). Owned bits
 * stay per-symbol — esc_mark_owned / propagate set them; do not paint borrows. */
static void
esc_alias_merge_syms(EscapeState* st, Symbol* a, Symbol* b) {
	int ia, ib, ga, gb, j;
	unsigned char dead;

	if (a == NULL || b == NULL || a == b)
		return;
	ia = esc_index(st, a);
	ib = esc_index(st, b);
	if (ia < 0 || ib < 0)
		return;
	ga = st->alias_gid[ia];
	gb = st->alias_gid[ib];
	if (ga == 0)
		st->alias_gid[ia] = ga = ++st->alias_gen;
	if (gb == 0)
		st->alias_gid[ib] = gb = ++st->alias_gen;
	if (ga == gb)
		return;
	dead = 0;
	for (j = 0; j < st->n; j++) {
		if ((st->alias_gid[j] == ga || st->alias_gid[j] == gb) && st->dead_taint[j])
			dead = 1;
	}
	for (j = 0; j < st->n; j++) {
		if (st->alias_gid[j] == gb)
			st->alias_gid[j] = ga;
		if (dead && st->alias_gid[j] == ga)
			st->dead_taint[j] = 1;
	}
}

static void
esc_alias_join(EscapeState* st, Symbol* dst, Node* src) {
	Symbol *from, *tarm, *earm;
	int di;

	if (dst == NULL || !sym_can_alias(dst))
		return;
	di = esc_index(st, dst);
	if (di < 0)
		return;
	/* Ptr/T[..] strong update leaves the old group before joining the new one. */
	if (type_is_aliasable(dst->type))
		st->alias_gid[di] = ++st->alias_gen;
	/* q = cond ? a : b — merge both arms, then join q. */
	if (src && src->kind == NdCond) {
		tarm = alias_copy_src(src->b);
		earm = alias_copy_src(src->c);
		if (tarm && earm)
			esc_alias_merge_syms(st, tarm, earm);
		from = tarm ? tarm : earm;
		if (from == NULL || from == dst) {
			st->alias_gid[di] = ++st->alias_gen;
			return;
		}
		esc_alias_merge_syms(st, dst, from);
		return;
	}
	/* Aggregates keep the group joined via field stores. */
	from = alias_copy_src(src);
	if (from != NULL && from != dst)
		esc_alias_merge_syms(st, dst, from);
}

static void
esc_clear_owned(EscapeState* st, Symbol* s) {
	int i, j, g;

	i = esc_find(st, s);
	if (i < 0)
		return;
	g = st->alias_gid[i];
	st->owned_taint[i] = 0;
	if (g == 0)
		return;
	for (j = 0; j < st->n; j++) {
		if (st->alias_gid[j] == g)
			st->owned_taint[j] = 0;
	}
}

static void
esc_mark_owned(EscapeState* st, Symbol* s) {
	int i;

	i = esc_index(st, s);
	if (i < 0)
		return;
	st->owned_taint[i] = 1;
}

static int
esc_owned_tainted(EscapeState* st, Symbol* s) {
	int i, j, g;

	i = esc_find(st, s);
	if (i < 0)
		return 0;
	g = st->alias_gid[i];
	for (j = 0; j < st->n; j++) {
		if (g != 0 && st->alias_gid[j] != g)
			continue;
		if (g == 0 && j != i)
			continue;
		if (st->owned_taint[j])
			return 1;
	}
	return 0;
}

static void
esc_mark_dead(EscapeState* st, Symbol* s) {
	int i, j, g;

	i = esc_index(st, s);
	if (i < 0)
		return;
	g = st->alias_gid[i];
	st->dead_taint[i] = 1;
	st->owned_taint[i] = 0; /* release discharges ownership */
	if (g == 0)
		return;
	for (j = 0; j < st->n; j++) {
		if (st->alias_gid[j] == g) {
			st->dead_taint[j] = 1;
			st->owned_taint[j] = 0;
		}
	}
}

/* Kill views minted from region R (pool/arena). Does not mark R itself dead. */
static void
esc_invalidate_region_views(EscapeState* st, Symbol* region) {
	int i, j, n;

	if (region == NULL)
		return;
	for (i = 0; i < st->n; i++) {
		/* Incomplete dep set: any region kill may apply — fail closed. */
		if (st->region_dep_overflow[i]) {
			esc_mark_dead(st, st->syms[i]);
			continue;
		}
		n = st->region_dep_n[i];
		for (j = 0; j < n; j++) {
			if (st->region_deps[i * MaxRegionDeps + j] == region) {
				esc_mark_dead(st, st->syms[i]);
				break;
			}
		}
	}
}

/* After free/releases of region R: R and views minted from R are dead. */
static void
esc_invalidate_region(EscapeState* st, Symbol* region) {
	if (region == NULL)
		return;
	esc_mark_dead(st, region);
	esc_invalidate_region_views(st, region);
}

static void
esc_add_param_bits(EscapeState* st, Symbol* s, uint64_t bits) {
	int i;

	if (bits == 0)
		return;
	i = esc_index(st, s);
	if (i < 0)
		return;
	st->param_bits[i] |= bits;
}

static int
esc_stack_tainted(EscapeState* st, Symbol* s) {
	int i;

	i = esc_find(st, s);
	return i >= 0 && st->stack_taint[i];
}

static int
esc_dead_tainted(EscapeState* st, Symbol* s) {
	int i;

	i = esc_find(st, s);
	return i >= 0 && st->dead_taint[i];
}

static uint64_t
esc_param_bits(EscapeState* st, Symbol* s) {
	int i;

	i = esc_find(st, s);
	return i >= 0 ? st->param_bits[i] : 0;
}

static int
sym_in_defer_kill(EscapeState* st, Symbol* s) {
	int d, j;

	if (s == NULL)
		return 0;
	for (d = 0; d < st->scope_depth; d++) {
		for (j = 0; j < st->kill_n[d]; j++) {
			if (st->kill[d][j] == s)
				return 1;
		}
	}
	return 0;
}

static void
esc_add_kill(EscapeState* st, Symbol* s) {
	int d, j;

	if (s == NULL || st->scope_depth <= 0)
		return;
	d = st->scope_depth - 1;
	for (j = 0; j < st->kill_n[d]; j++) {
		if (st->kill[d][j] == s)
			return;
	}
	if (st->kill_n[d] >= MaxDeferKills) {
		/* Fail closed: still mark dead so uses/escapes are rejected. */
		esc_mark_dead(st, s);
		esc_clear_owned(st, s);
		if (st->diag && st->c)
			error_at(st->c, s->span,
				 "too many deferred releases in one scope (limit %d)",
				 MaxDeferKills);
		return;
	}
	st->kill[d][st->kill_n[d]++] = s;
	esc_clear_owned(st, s); /* defer release discharges ownership */
}

/* Region R is scheduled for free/reset by a defer — views must not escape. */
static int
sym_region_killed(EscapeState* st, Symbol* s) {
	int i, j, n;
	Symbol* r;

	i = esc_find(st, s);
	if (i < 0)
		return 0;
	if (st->region_dep_overflow[i])
		return 1;
	n = st->region_dep_n[i];
	for (j = 0; j < n; j++) {
		r = st->region_deps[i * MaxRegionDeps + j];
		if (r && (sym_in_defer_kill(st, r) || esc_dead_tainted(st, r)))
			return 1;
	}
	return 0;
}

/* Region already freed/reset (not merely deferred) — local uses are invalid. */
static int
sym_region_already_dead(EscapeState* st, Symbol* s) {
	int i, j, n;
	Symbol* r;

	i = esc_find(st, s);
	if (i < 0)
		return 0;
	if (st->region_dep_overflow[i])
		return 1;
	n = st->region_dep_n[i];
	for (j = 0; j < n; j++) {
		r = st->region_deps[i * MaxRegionDeps + j];
		if (r && esc_dead_tainted(st, r))
			return 1;
	}
	return 0;
}

static Type* call_func_type(Node* call);
static int param_is_region(Type* ft, int i);
static int call_provides_result(Node* call);
static int expr_carries_owned(EscapeState* st, Node* n);
static void esc_clear_owned_in_expr(EscapeState* st, Node* n);
static Symbol* alias_copy_src(Node* n);
static Symbol* owned_slice_from_ptr_expr(EscapeState* st, Node* n);

static int
param_is_releases(Type* ft, int i) {
	if (ft == NULL || ft->param_releases == NULL || i < 0 || i >= ft->params_len)
		return 0;
	return ft->param_releases[i] != 0;
}

static int
param_is_region(Type* ft, int i) {
	if (ft == NULL || ft->param_region == NULL || i < 0 || i >= ft->params_len)
		return 0;
	return ft->param_region[i] != 0;
}

static int
call_name_is(Node* call, const char* want) {
	if (call == NULL || call->a == NULL || call->a->kind != NdName || call->a->s == NULL)
		return 0;
	return strcmp(call->a->s, want) == 0;
}

/*
 * Unbound runtime release names (no Symbol / header attr). Libc free/fclose/…
 * use [[releases]] on hermetic prototypes instead.
 */
static int
builtin_arg_releases(Symbol* callee, int i) {
	const char* n;

	if (i != 0)
		return 0;
	n = callee && callee->name ? callee->name : NULL;
	if (n && strcmp(n, "__modc_release") == 0)
		return 1;
	return 0;
}

static int
call_is_builtin_release(Node* call) {
	return call_name_is(call, "__modc_release");
}

static int
call_provides_result(Node* call) {
	Symbol* callee;
	Type* ft;

	if (call == NULL || call->kind != NdCall)
		return 0;
	/* Unbound builtins / alloc lowering — no header Symbol. */
	if (call_name_is(call, "__modc_alloc") || call_name_is(call, "__modc_alloc_slice") ||
	    call_name_is(call, "alloc") || call_name_is(call, "__modc_cstr"))
		return 1;
	callee = (call->a && call->a->kind == NdName) ? call->a->symbol : NULL;
	if (callee && callee->provides)
		return 1;
	ft = call_func_type(call);
	return ft && is_func(ft) && ft->provides;
}

static int
call_is_pool_free(Node* call) {
	return call_name_is(call, "__modc_pool_free");
}

static int
call_is_pool_reset(Node* call) {
	return call_name_is(call, "__modc_pool_reset");
}

/* free ends the pool; reset only kills minted views (slab reused). */
static int
call_is_pool_consume(Node* call) {
	return call_is_pool_free(call) || call_is_pool_reset(call);
}

static int
call_is_pool_region_mint(Node* call) {
	const char* n;

	if (call == NULL || call->a == NULL || call->a->kind != NdName || call->a->s == NULL)
		return 0;
	n = call->a->s;
	return strcmp(n, "__modc_pool_copy") == 0 || strcmp(n, "__modc_pool_append") == 0 ||
	       strcmp(n, "__modc_pool_push") == 0 || strcmp(n, "__modc_pool_join") == 0 ||
	       strcmp(n, "__modc_pool_replace") == 0 || strcmp(n, "__modc_pool_cstr") == 0 ||
	       strcmp(n, "__modc_pool_alloc_ptr") == 0 ||
	       strcmp(n, "__modc_pool_alloc_slice") == 0;
}

/* Local/param object whose lifetime a consuming call ends. */
static Symbol*
consume_target_sym(Node* arg) {
	Symbol* s;
	const char* bn;

	if (arg == NULL)
		return NULL;
	if (arg->kind == NdCast)
		return consume_target_sym(arg->a);
	if (arg->kind == NdComma)
		return consume_target_sym(arg->b);
	/*
	 * Embed upcast may rewrite Label*→Widget* as
	 * (Widget*)((char*)l + off). Still the same owned local.
	 */
	if (arg->kind == NdBin && (arg->op == PnPlus || arg->op == PnMinus))
		return consume_target_sym(arg->a);
	if (arg->kind == NdAddr)
		return lvalue_stack_object(arg->a);
	if (arg->kind == NdCall && arg->a && arg->a->kind == NdName && arg->a->s &&
	    !arg->a->symbol && arg->children_len >= 1) {
		bn = arg->a->s;
		if (strcmp(bn, "ptr") == 0 || strcmp(bn, "ranged") == 0)
			return consume_target_sym(arg->children[0]);
	}
	if (arg->kind == NdName && arg->symbol &&
	    (arg->symbol->storage == StLocal || arg->symbol->storage == StParam))
		return arg->symbol;
	s = lvalue_stack_object(arg);
	return s;
}

static int
call_arg_releases(Node* call, int i) {
	Type* ft;
	Symbol* callee;

	ft = call_func_type(call);
	callee = (call->a && call->a->kind == NdName) ? call->a->symbol : NULL;
	if (ft && param_is_releases(ft, i))
		return 1;
	if (builtin_arg_releases(callee, i))
		return 1;
	if (i == 0 && call_is_builtin_release(call))
		return 1;
	if (i == 0 && call_is_pool_consume(call))
		return 1;
	return 0;
}

static void
defer_register_releases(EscapeState* st, Node* n) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdBlock) {
		for (i = 0; i < n->children_len; i++)
			defer_register_releases(st, n->children[i]);
		return;
	}
	if (n->kind == NdCall) {
		for (i = 0; i < n->children_len; i++) {
			if (!call_arg_releases(n, i))
				continue;
			esc_add_kill(st, consume_target_sym(n->children[i]));
		}
		return;
	}
	/* Comma / cast wrappers around a call. */
	if (n->kind == NdCast || n->kind == NdComma)
		defer_register_releases(st, n->kind == NdComma ? n->b : n->a);
}

/* Collect owned locals/params mentioned as call args in a defer body.
 * Returns 1 if the MaxDeferOwned table filled (analysis truncated). */
static int
defer_collect_owned_args(EscapeState* st, Node* n, Symbol** out, int* nout, Node** spans) {
	int i;
	Symbol* s;

	if (n == NULL)
		return 0;
	if (*nout >= MaxDeferOwned)
		return 1;
	if (n->kind == NdBlock) {
		for (i = 0; i < n->children_len; i++) {
			if (defer_collect_owned_args(st, n->children[i], out, nout, spans))
				return 1;
		}
		return 0;
	}
	if (n->kind == NdCall) {
		for (i = 0; i < n->children_len; i++) {
			int j, dup;

			if (*nout >= MaxDeferOwned)
				return 1;
			s = consume_target_sym(n->children[i]);
			if (s == NULL || !esc_owned_tainted(st, s))
				continue;
			dup = 0;
			for (j = 0; j < *nout; j++) {
				if (out[j] == s) {
					dup = 1;
					break;
				}
			}
			if (dup)
				continue;
			out[*nout] = s;
			spans[*nout] = n->children[i];
			(*nout)++;
		}
		return *nout >= MaxDeferOwned;
	}
	if (n->kind == NdCast || n->kind == NdComma)
		return defer_collect_owned_args(st, n->kind == NdComma ? n->b : n->a, out, nout,
						spans);
	return 0;
}

/* Symbols that a recognized release in this defer body will kill.
 * Returns 1 if the MaxDeferOwned table filled (analysis truncated). */
static int
defer_collect_released(Node* n, Symbol** out, int* nout) {
	int i;
	Symbol* s;

	if (n == NULL)
		return 0;
	if (*nout >= MaxDeferOwned)
		return 1;
	if (n->kind == NdBlock) {
		for (i = 0; i < n->children_len; i++) {
			if (defer_collect_released(n->children[i], out, nout))
				return 1;
		}
		return 0;
	}
	if (n->kind == NdCall) {
		for (i = 0; i < n->children_len; i++) {
			if (*nout >= MaxDeferOwned)
				return 1;
			if (!call_arg_releases(n, i))
				continue;
			s = consume_target_sym(n->children[i]);
			if (s == NULL)
				continue;
			out[*nout] = s;
			(*nout)++;
		}
		return *nout >= MaxDeferOwned;
	}
	if (n->kind == NdCast || n->kind == NdComma)
		return defer_collect_released(n->kind == NdComma ? n->b : n->a, out, nout);
	return 0;
}

static int
defer_sym_in(Symbol** list, int n, Symbol* s) {
	int i;

	for (i = 0; i < n; i++) {
		if (list[i] == s)
			return 1;
	}
	return 0;
}

/*
 * Owned value used in a defer body must also be released in that same body
 * (flush(f); fclose(f); is OK). Otherwise the kill set is missed and escapes
 * of that value are not diagnosed.
 */
static void
esc_check_defer_owned_released(Compiler* c, EscapeState* st, Node* body) {
	Symbol* owned[MaxDeferOwned];
	Symbol* released[MaxDeferOwned];
	Node* spans[MaxDeferOwned];
	int nowned = 0, nrel = 0, i;

	if (!st->diag || body == NULL)
		return;
	if (defer_collect_owned_args(st, body, owned, &nowned, spans) ||
	    defer_collect_released(body, released, &nrel)) {
		error_at(c, body->span,
			 "defer body exceeds ownership analysis limit of %d values",
			 MaxDeferOwned);
		return;
	}
	for (i = 0; i < nowned; i++) {
		if (defer_sym_in(released, nrel, owned[i]))
			continue;
		error_at(c, spans[i]->span,
			 "deferred call uses owned '%s' without releasing it; mark a cleanup [[releases]] or use free/fclose/release in this defer",
			 owned[i]->name ? owned[i]->name : "");
	}
}

static void
esc_check_defer(Compiler* c, EscapeState* st, Node* n) {
	Node* body;

	body = n ? n->a : NULL;
	esc_check_defer_owned_released(c, st, body);
	defer_register_releases(st, body);
}

static uint64_t
expr_param_bits(EscapeState* st, Node* n);

static int
sym_is_released(EscapeState* st, Symbol* s) {
	int i, j, g;

	if (s == NULL)
		return 0;
	i = esc_find(st, s);
	if (i < 0)
		return sym_in_defer_kill(st, s) || sym_region_killed(st, s);
	g = st->alias_gid[i];
	for (j = 0; j < st->n; j++) {
		if (g != 0 && st->alias_gid[j] != g)
			continue;
		if (g == 0 && j != i)
			continue;
		if (st->dead_taint[j])
			return 1;
		if (sym_in_defer_kill(st, st->syms[j]))
			return 1;
		if (sym_region_killed(st, st->syms[j]))
			return 1;
	}
	return 0;
}

static int
expr_may_dead(EscapeState* st, Node* n) {
	Symbol* s;
	Type* bt;
	int i, j, lim;
	Type* ft;

	if (n == NULL)
		return 0;
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++) {
			if (expr_may_dead(st, n->children[i]))
				return 1;
		}
		return 0;
	}
	if (n->kind == NdCast || n->kind == NdComma)
		return expr_may_dead(st, n->kind == NdComma ? n->b : n->a);
	if (n->kind == NdAddr)
		return expr_may_dead(st, n->a);
	if (n->kind == NdCond)
		return expr_may_dead(st, n->b) || expr_may_dead(st, n->c);
	if (n->kind == NdName && n->symbol)
		return sym_is_released(st, n->symbol);
	if (n->kind == NdDeref)
		return expr_may_dead(st, n->a);
	if ((n->kind == NdDot || n->kind == NdArrow || n->kind == NdIndex) && n->a) {
		/* Any access through a released pointer is a use (including p[0] / p.x). */
		bt = n->a->type;
		if (bt && is_ptr(bt) && expr_may_dead(st, n->a))
			return 1;
		if (!type_may_carry_ptr(n->type) && !is_array(n->type))
			return 0;
		s = lvalue_stack_object(n->a);
		if (sym_is_released(st, s))
			return 1;
		if (n->a->kind == NdName && sym_is_released(st, n->a->symbol))
			return 1;
	}
	if (n->kind == NdBin && (n->op == PnPlus || n->op == PnMinus)) {
		if (expr_may_dead(st, n->a))
			return 1;
		if (n->op == PnPlus && expr_may_dead(st, n->b))
			return 1;
		return 0;
	}
	if (n->kind == NdCall) {
		ft = call_func_type(n);
		if (ft) {
			lim = n->children_len;
			if (lim > ft->params_len)
				lim = ft->params_len;
			for (j = 0; j < lim; j++) {
				if (param_is_region(ft, j)) {
					s = consume_target_sym(n->children[j]);
					if (sym_is_released(st, s))
						return 1;
				}
				if (ft->param_borrows && ft->param_borrows[j] &&
				    expr_may_dead(st, n->children[j]))
					return 1;
			}
		}
	}
	if (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0)
		return expr_may_dead(st, n->a);
	if (n->kind == NdCall && n->a && n->a->kind == NdName && n->a->s && !n->a->symbol &&
	    n->children_len >= 1 &&
	    (strcmp(n->a->s, "ptr") == 0 || strcmp(n->a->s, "ranged") == 0))
		return expr_may_dead(st, n->children[0]);
	return 0;
}

static Symbol*
expr_released_sym(EscapeState* st, Node* n) {
	Symbol* s;

	if (n == NULL)
		return NULL;
	if (n->kind == NdCast || n->kind == NdComma)
		return expr_released_sym(st, n->kind == NdComma ? n->b : n->a);
	if (n->kind == NdAddr)
		return expr_released_sym(st, n->a);
	if (n->kind == NdName && n->symbol &&
	    (sym_is_released(st, n->symbol) || esc_dead_tainted(st, n->symbol) ||
	     sym_region_killed(st, n->symbol)))
		return n->symbol;
	if (n->kind == NdDeref || n->kind == NdUn || n->kind == NdPost)
		return expr_released_sym(st, n->a);
	if ((n->kind == NdDot || n->kind == NdArrow || n->kind == NdIndex) && n->a) {
		s = expr_released_sym(st, n->a);
		if (s)
			return s;
	}
	if (n->kind == NdBin) {
		s = expr_released_sym(st, n->a);
		if (s)
			return s;
		return expr_released_sym(st, n->b);
	}
	return NULL;
}

static Symbol*
prefer_user_sym(EscapeState* st, Symbol* s) {
	int i, j, g;

	if (s == NULL || s->name == NULL || !is_compiler_temp_name(s->name))
		return s;
	i = esc_find(st, s);
	if (i < 0)
		return s;
	g = st->alias_gid[i];
	if (g == 0)
		return s;
	for (j = 0; j < st->n; j++) {
		if (st->alias_gid[j] == g && st->syms[j] && st->syms[j]->name &&
		    !is_compiler_temp_name(st->syms[j]->name))
			return st->syms[j];
	}
	return s;
}

static void
report_released_use(Compiler* c, EscapeState* st, Node* n) {
	Symbol* s;
	int region;

	if (n == NULL)
		return;
	s = expr_released_sym(st, n);
	if (s == NULL && n->kind == NdName)
		s = n->symbol;
	s = prefer_user_sym(st, s);
	region = s && sym_region_already_dead(st, s) && !esc_dead_tainted(st, s);
	if (s && s->name && !is_compiler_temp_name(s->name))
		error_at(c, n->span, "use of released value '%s'", s->name);
	else
		error_at(c, n->span, "use of released value");
	help_topic(c, region ? "pool" : "provides");
}

static int
sym_defer_kill_alias(EscapeState* st, Symbol* s) {
	int i, j, g;

	if (s == NULL)
		return 0;
	if (sym_in_defer_kill(st, s))
		return 1;
	i = esc_find(st, s);
	if (i < 0)
		return 0;
	g = st->alias_gid[i];
	if (g == 0)
		return 0;
	for (j = 0; j < st->n; j++) {
		if (st->alias_gid[j] == g && sym_in_defer_kill(st, st->syms[j]))
			return 1;
	}
	return 0;
}

static void
report_defer_escape(Compiler* c, EscapeState* st, Node* n) {
	Symbol* s;
	int defer_kill, region;

	if (n == NULL)
		return;
	s = expr_released_sym(st, n);
	if (s == NULL && n->kind == NdName)
		s = n->symbol;
	defer_kill = s && sym_defer_kill_alias(st, s);
	region = s && (sym_region_killed(st, s) || sym_region_already_dead(st, s));
	if (s && s->name && defer_kill)
		error_at(c, n->span,
			 "'%s' is invalidated by a defer in this block and cannot escape",
			 s->name);
	else if (s && s->name && region)
		error_at(c, n->span, "pool view '%s' cannot escape", s->name);
	else if (s && s->name)
		error_at(c, n->span, "released value '%s' cannot escape", s->name);
	else if (defer_kill)
		error_at(c, n->span,
			 "value invalidated by a defer in this block cannot escape");
	else if (region)
		error_at(c, n->span, "pool view cannot escape");
	else
		error_at(c, n->span, "released value cannot escape");
	/* Pool lifetime bites are "pool"; plain defer-kill stays "defer". */
	help_topic(c, region ? "pool" : "defer");
}

/* Already released (free/[[releases]]), not merely scheduled by defer. */
static int
expr_may_already_released(EscapeState* st, Node* n) {
	Symbol* s;
	Type* bt;
	int i;

	if (n == NULL)
		return 0;
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++) {
			if (expr_may_already_released(st, n->children[i]))
				return 1;
		}
		return 0;
	}
	if (n->kind == NdCast || n->kind == NdComma)
		return expr_may_already_released(st, n->kind == NdComma ? n->b : n->a);
	if (n->kind == NdAddr) {
		/* &header for T[..] out-params (pool.copy dst) overwrites the local;
		 * not a read of the old view. Pointer locals still count (&p after free). */
		if (n->a && is_ranged(n->a->type))
			return 0;
		return expr_may_already_released(st, n->a);
	}
	if (n->kind == NdCond)
		return expr_may_already_released(st, n->b) ||
		       expr_may_already_released(st, n->c);
	if (n->kind == NdName && n->symbol)
		return esc_dead_tainted(st, n->symbol) ||
		       sym_region_already_dead(st, n->symbol);
	if (n->kind == NdDeref)
		return expr_may_already_released(st, n->a);
	if ((n->kind == NdDot || n->kind == NdArrow || n->kind == NdIndex) && n->a) {
		bt = n->a->type;
		if (bt && is_ptr(bt) && expr_may_already_released(st, n->a))
			return 1;
		s = lvalue_stack_object(n->a);
		if (s && (esc_dead_tainted(st, s) || sym_region_already_dead(st, s)))
			return 1;
		if (n->a->kind == NdName && n->a->symbol &&
		    (esc_dead_tainted(st, n->a->symbol) ||
		     sym_region_already_dead(st, n->a->symbol)))
			return 1;
	}
	if (n->kind == NdBin)
		return expr_may_already_released(st, n->a) ||
		       expr_may_already_released(st, n->b);
	if (n->kind == NdUn || n->kind == NdPost)
		return expr_may_already_released(st, n->a);
	if (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0)
		return expr_may_already_released(st, n->a);
	if (n->kind == NdCall && n->a && n->a->kind == NdName && n->a->s && !n->a->symbol &&
	    n->children_len >= 1 &&
	    (strcmp(n->a->s, "ptr") == 0 || strcmp(n->a->s, "ranged") == 0))
		return expr_may_already_released(st, n->children[0]);
	return 0;
}

static void esc_check_expr_use(Compiler* c, EscapeState* st, Node* n);

static void
esc_check_init_use(Compiler* c, EscapeState* st, Initializer* in) {
	int i;

	if (in == NULL)
		return;
	if (in->expr)
		esc_check_expr_use(c, st, in->expr);
	for (i = 0; i < in->items_len; i++)
		esc_check_init_use(c, st, &in->items[i]);
}

static void
esc_check_expr_use(Compiler* c, EscapeState* st, Node* n) {
	int i;

	if (n == NULL || !st->diag)
		return;
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++)
			esc_check_expr_use(c, st, n->children[i]);
		return;
	}
	if (n->kind == NdInit) {
		esc_check_init_use(c, st, n->init);
		return;
	}
	if (expr_may_already_released(st, n))
		report_released_use(c, st, n);
}

static int
expr_may_stack(EscapeState* st, Node* n) {
	Symbol* s;
	int i;

	if (n == NULL)
		return 0;
	if (expr_stack_addr_root(n))
		return 1;
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++) {
			if (expr_may_stack(st, n->children[i]))
				return 1;
		}
		return 0;
	}
	if (n->kind == NdCast || n->kind == NdComma)
		return expr_may_stack(st, n->kind == NdComma ? n->b : n->a);
	if (n->kind == NdCond)
		return expr_may_stack(st, n->b) || expr_may_stack(st, n->c);
	if (n->kind == NdName && n->symbol && esc_stack_tainted(st, n->symbol))
		return 1;
	if ((n->kind == NdDot || n->kind == NdArrow || n->kind == NdIndex) && n->a) {
		/* Only pointer-carrying field/element reads propagate stack taint. */
		if (!type_may_carry_ptr(n->type) && !is_array(n->type))
			return 0;
		s = lvalue_stack_object(n->a);
		if (s && esc_stack_tainted(st, s))
			return 1;
		if (n->a->kind == NdName && esc_stack_tainted(st, n->a->symbol))
			return 1;
	}
	if (n->kind == NdCall) {
		Type* ft;
		int j, lim;

		ft = call_func_type(n);
		if (ft && ft->param_borrows) {
			lim = n->children_len;
			if (lim > ft->params_len)
				lim = ft->params_len;
			for (j = 0; j < lim; j++) {
				if (ft->param_borrows[j] &&
				    expr_may_stack(st, n->children[j]))
					return 1;
			}
		}
	}
	if (n->kind == NdBin && (n->op == PnPlus || n->op == PnMinus))
		return expr_may_stack(st, n->a) ||
		       (n->op == PnPlus && expr_may_stack(st, n->b));
	if (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0)
		return expr_may_stack(st, n->a);
	return 0;
}

static uint64_t
expr_param_bits(EscapeState* st, Node* n) {
	uint64_t bits;
	int i;
	Symbol* s;

	if (n == NULL)
		return 0;
	if (n->kind == NdName && n->symbol)
		return esc_param_bits(st, n->symbol);
	if (n->kind == NdCast)
		return expr_param_bits(st, n->a);
	if (n->kind == NdComma)
		return expr_param_bits(st, n->b);
	if (n->kind == NdCond)
		return expr_param_bits(st, n->b) | expr_param_bits(st, n->c);
	if (n->kind == NdTupleLit) {
		bits = 0;
		for (i = 0; i < n->children_len; i++)
			bits |= expr_param_bits(st, n->children[i]);
		return bits;
	}
	if (n->kind == NdAddr) {
		s = lvalue_stack_object(n->a);
		if (s && s->storage == StParam) {
			for (i = 0; i < st->nparams; i++) {
				if (st->params[i] == s)
					return (uint64_t)1 << i;
			}
		}
		return expr_param_bits(st, n->a);
	}
	if (n->kind == NdDot || n->kind == NdArrow || n->kind == NdIndex) {
		if (!type_may_carry_ptr(n->type) && !is_array(n->type))
			return 0;
		return expr_param_bits(st, n->a);
	}
	if (n->kind == NdBin && (n->op == PnPlus || n->op == PnMinus)) {
		bits = expr_param_bits(st, n->a);
		if (n->op == PnPlus)
			bits |= expr_param_bits(st, n->b);
		return bits;
	}
	if (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0)
		return expr_param_bits(st, n->a);
	if (n->kind == NdCall && n->a && n->a->kind == NdName && n->a->s && !n->a->symbol &&
	    n->children_len >= 1 &&
	    (strcmp(n->a->s, "ranged") == 0 || strcmp(n->a->s, "ptr") == 0))
		return expr_param_bits(st, n->children[0]);
	if (n->kind == NdSubrange)
		return expr_param_bits(st, n->a);
	return 0;
}

static void
report_stack_escape(Compiler* c, Span sp, Symbol* s) {
	if (s == NULL) {
		error_at(c, sp, "stack address escapes this function");
		help_topic(c, "escape");
		return;
	}
	if (s->storage == StParam)
		error_at(c, sp, "address of parameter '%s' escapes this function",
			 s->name ? s->name : "");
	else if (s->type && is_array(s->type))
		error_at(c, sp, "address of local array '%s' escapes this function",
			 s->name ? s->name : "");
	else
		error_at(c, sp, "address of local '%s' escapes this function",
			 s->name ? s->name : "");
	help_topic(c, "escape");
}

static void
report_may_stack_escape(Compiler* c, EscapeState* st, Node* n) {
	Symbol* s;

	if (n == NULL || !expr_may_stack(st, n))
		return;
	s = expr_stack_addr_root(n);
	if (s) {
		report_stack_escape(c, n->span, s);
		return;
	}
	if (n->kind == NdName && n->symbol)
		error_at(c, n->span,
			 "stack address held in '%s' escapes this function",
			 n->symbol->name ? n->symbol->name : "");
	else
		error_at(c, n->span, "stack address escapes this function");
	help_topic(c, "escape");
}

static int
lhs_is_escape_dest(Node* lhs) {
	Type* bt;

	if (lhs == NULL)
		return 0;
	if (lhs->kind == NdName && lhs->symbol && lhs->symbol->kind == SkVar) {
		if (lhs->symbol->storage == StLocal || lhs->symbol->storage == StParam)
			return 0;
		return 1;
	}
	if (lhs->kind == NdDeref)
		return 1;
	if (lhs->kind == NdIndex) {
		bt = lhs->a ? lhs->a->type : NULL;
		if (bt && is_ptr(bt))
			return 1;
		return lhs_is_escape_dest(lhs->a);
	}
	if (lhs->kind == NdDot || lhs->kind == NdArrow) {
		bt = lhs->a ? lhs->a->type : NULL;
		if (bt && is_ptr(bt))
			return 1;
		return lhs_is_escape_dest(lhs->a);
	}
	return 0;
}

/* Pointer expression a store writes through (*p, p.field, p[i]), or NULL. */
static Node*
lhs_store_through(Node* lhs) {
	Type* bt;

	if (lhs == NULL)
		return NULL;
	if (lhs->kind == NdDeref)
		return lhs->a;
	if (lhs->kind == NdIndex) {
		bt = lhs->a ? lhs->a->type : NULL;
		if (bt && is_ptr(bt))
			return lhs->a;
		return lhs_store_through(lhs->a);
	}
	if (lhs->kind == NdDot || lhs->kind == NdArrow) {
		bt = lhs->a ? lhs->a->type : NULL;
		if (bt && is_ptr(bt))
			return lhs->a;
		return lhs_store_through(lhs->a);
	}
	return NULL;
}

/* Local/param aggregate or scalar that can be stack-tainted by an assignment. */
static Symbol*
lhs_taint_target(Node* lhs) {
	Type* bt;

	if (lhs == NULL)
		return NULL;
	if (lhs->kind == NdName && lhs->symbol &&
	    (lhs->symbol->storage == StLocal || lhs->symbol->storage == StParam))
		return lhs->symbol;
	if (lhs->kind == NdDot || lhs->kind == NdArrow) {
		bt = lhs->a ? lhs->a->type : NULL;
		if (bt && is_ptr(bt))
			return NULL;
		return lhs_taint_target(lhs->a);
	}
	if (lhs->kind == NdIndex) {
		bt = lhs->a ? lhs->a->type : NULL;
		if (bt && is_ptr(bt))
			return NULL;
		return lhs_taint_target(lhs->a);
	}
	return NULL;
}

static void
mark_param_flag(EscapeState* st, char* flags, int i) {
	if (st->fnty == NULL || flags == NULL)
		return;
	if (i < 0 || i >= st->fnty->params_len)
		return;
	if (flags[i])
		return;
	flags[i] = 1;
}

/* Stash past the call (global / *out / [[retains]] callee) — not mere return. */
static void
note_retains_param_bits(EscapeState* st, uint64_t bits) {
	int i;

	if (!st->infer || bits == 0 || st->fnty == NULL)
		return;
	for (i = 0; i < st->nparams && i < MaxParams; i++) {
		if (bits & ((uint64_t)1 << i))
			mark_param_flag(st, st->fnty->param_retains, i);
	}
}

static void
note_borrows_param_bits(EscapeState* st, uint64_t bits) {
	int i;

	if (!st->infer || bits == 0 || st->fnty == NULL)
		return;
	for (i = 0; i < st->nparams && i < MaxParams; i++) {
		if (bits & ((uint64_t)1 << i))
			mark_param_flag(st, st->fnty->param_borrows, i);
	}
}

static int
param_is_retains(Type* ft, int i) {
	if (ft == NULL || ft->param_retains == NULL || i < 0 || i >= ft->params_len)
		return 0;
	return ft->param_retains[i] != 0;
}

static Type*
call_func_type(Node* call) {
	Type* t;

	if (call == NULL || call->kind != NdCall || call->a == NULL)
		return NULL;
	if (call->a->kind == NdName && call->a->symbol && call->a->symbol->type &&
	    is_func(call->a->symbol->type))
		return call->a->symbol->type;
	t = call->a->type;
	if (t && is_ptr(t))
		t = t->base;
	if (t && is_func(t))
		return t;
	return NULL;
}

static void
esc_add_region_deps_from_expr(EscapeState* st, Symbol* dst, Node* src) {
	int i, j, lim, si, n;
	Type* ft;
	Symbol* r;

	if (dst == NULL || src == NULL)
		return;
	if (src->kind == NdCast || src->kind == NdComma) {
		esc_add_region_deps_from_expr(st, dst,
					      src->kind == NdComma ? src->b : src->a);
		return;
	}
	if (src->kind == NdCond) {
		esc_add_region_deps_from_expr(st, dst, src->b);
		esc_add_region_deps_from_expr(st, dst, src->c);
		return;
	}
	if (src->kind == NdTupleLit) {
		for (i = 0; i < src->children_len; i++)
			esc_add_region_deps_from_expr(st, dst, src->children[i]);
		return;
	}
	if (src->kind == NdName && src->symbol) {
		si = esc_find(st, src->symbol);
		if (si < 0)
			return;
		if (st->region_dep_overflow[si]) {
			i = esc_index(st, dst);
			if (i >= 0) {
				st->region_dep_overflow[i] = 1;
				if (st->diag && st->c)
					error_at(st->c, dst->span,
						 "too many region dependencies on '%s' (limit %d); "
						 "split the local or reduce merges across pools",
						 dst->name ? dst->name : "", MaxRegionDeps);
			}
			return;
		}
		n = st->region_dep_n[si];
		for (j = 0; j < n; j++)
			esc_add_region_dep(st, dst, st->region_deps[si * MaxRegionDeps + j]);
		return;
	}
	if ((src->kind == NdDot || src->kind == NdArrow || src->kind == NdIndex) &&
	    src->a) {
		if (!type_may_carry_ptr(src->type) && !is_array(src->type))
			return;
		esc_add_region_deps_from_expr(st, dst, src->a);
		return;
	}
	if (src->kind == NdDot && src->is_synth && src->s && strcmp(src->s, "ptr") == 0) {
		esc_add_region_deps_from_expr(st, dst, src->a);
		return;
	}
	if (src->kind == NdSubrange) {
		esc_add_region_deps_from_expr(st, dst, src->a);
		return;
	}
	if (src->kind == NdCall) {
		if (src->a && src->a->kind == NdName && src->a->s && !src->a->symbol &&
		    src->children_len >= 1 &&
		    (strcmp(src->a->s, "ptr") == 0 || strcmp(src->a->s, "ranged") == 0)) {
			esc_add_region_deps_from_expr(st, dst, src->children[0]);
			return;
		}
		if ((call_name_is(src, "__modc_pool_cstr") ||
		     call_name_is(src, "__modc_pool_alloc_ptr") ||
		     call_name_is(src, "__modc_pool_alloc_slice")) &&
		    src->children_len >= 1) {
			esc_add_region_dep(st, dst, consume_target_sym(src->children[0]));
			return;
		}
		ft = call_func_type(src);
		if (ft == NULL)
			return;
		lim = src->children_len;
		if (lim > ft->params_len)
			lim = ft->params_len;
		for (j = 0; j < lim; j++) {
			if (param_is_region(ft, j)) {
				r = consume_target_sym(src->children[j]);
				esc_add_region_dep(st, dst, r);
			}
			if (ft->param_borrows && ft->param_borrows[j])
				esc_add_region_deps_from_expr(st, dst, src->children[j]);
		}
	}
}

/* ranged(p, …) takes ownership of owned pointer p into the T[..] value. */
static Symbol*
ranged_owned_ptr_sym(EscapeState* st, Node* n) {
	Node* a;

	if (n == NULL || n->kind != NdCall || !call_name_is(n, "ranged") ||
	    n->children_len < 1)
		return NULL;
	a = n->children[0];
	if (a && a->kind == NdCast)
		a = a->a;
	if (a && a->kind == NdName && a->symbol && esc_owned_tainted(st, a->symbol))
		return a->symbol;
	return NULL;
}

static int
expr_carries_owned(EscapeState* st, Node* n) {
	int i;

	if (n == NULL || st == NULL)
		return 0;
	if (n->kind == NdCall) {
		if (call_provides_result(n))
			return 1;
		if (ranged_owned_ptr_sym(st, n))
			return 1;
		return 0;
	}
	if (n->kind == NdName && n->symbol)
		return esc_owned_tainted(st, n->symbol);
	if (n->kind == NdDot || n->kind == NdArrow) {
		/* Owned aggregate → ptr/T[..]/owning-struct field (destructure). */
		if (n->a && n->a->kind == NdName && n->a->symbol &&
		    esc_owned_tainted(st, n->a->symbol) && n->type &&
		    (is_ptr(n->type) || is_ranged(n->type) || is_aggr(n->type)))
			return 1;
		return 0;
	}
	if (n->kind == NdCast || n->kind == NdComma)
		return expr_carries_owned(st, n->kind == NdComma ? n->b : n->a);
	if (n->kind == NdBin && (n->op == PnPlus || n->op == PnMinus))
		return expr_carries_owned(st, n->a);
	if (n->kind == NdCond)
		return expr_carries_owned(st, n->b) || expr_carries_owned(st, n->c);
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++) {
			if (expr_carries_owned(st, n->children[i]))
				return 1;
		}
	}
	return 0;
}

static void
esc_propagate_to(EscapeState* st, Symbol* dst, Node* src, int weak_stack) {
	int i;

	if (dst == NULL || src == NULL)
		return;
	if (!type_may_carry_ptr(dst->type) && !is_array(dst->type))
		return;
	i = esc_index(st, dst);
	if (i < 0)
		return;
	if (expr_may_stack(st, src))
		st->stack_taint[i] = 1;
	else if (!weak_stack)
		st->stack_taint[i] = 0; /* whole-object assign clears; field stores do not */
	/*
	 * Only already-released (free/reset), not defer-scheduled. Defer still
	 * blocks escapes; copying ptr(s) into a local must remain usable until
	 * the deferred release runs (or the region is invalidated).
	 */
	if (expr_may_already_released(st, src))
		st->dead_taint[i] = 1;
	else
		st->dead_taint[i] = 0;
	esc_alias_join(st, dst, src);
	if (ranged_owned_ptr_sym(st, src)) {
		/* ranged(p, …) view: p stays the owner; the shared alias group carries it. */
	} else if (expr_carries_owned(st, src)) {
		Symbol* slice = owned_slice_from_ptr_expr(st, src);

		/* Clear the source before marking dst: they may now share an alias group. */
		if (slice)
			esc_clear_owned(st, slice);
		/* Destructure: move ownership out of the temporary aggregate. */
		else if ((src->kind == NdDot || src->kind == NdArrow) && src->a &&
			 src->a->kind == NdName && src->a->symbol && src->a->symbol != dst)
			esc_clear_owned(st, src->a->symbol);
		/* Owning aggregate move (File f = opened), not ptr field store. */
		else if (src->kind == NdName && src->symbol && src->symbol != dst &&
			 dst->type && !is_ptr(dst->type) && !is_ranged(dst->type) &&
			 src->symbol->type && !is_ptr(src->symbol->type) &&
			 !is_ranged(src->symbol->type))
			esc_clear_owned(st, src->symbol);
		esc_mark_owned(st, dst);
	} else if (type_is_aliasable(dst->type)) {
		/* Ptr/T[..] rebind clears ownership; aggregate field stores do not. */
		st->owned_taint[i] = 0;
	}
	esc_clear_region_deps(st, i);
	esc_add_region_deps_from_expr(st, dst, src);
	esc_add_param_bits(st, dst, expr_param_bits(st, src));
}

static void
esc_apply_releases(EscapeState* st, Node* call) {
	int i;
	Symbol *pool, *slice;

	if (call == NULL || call->kind != NdCall)
		return;
	for (i = 0; i < call->children_len; i++) {
		Node* arg = call->children[i];

		if (!call_arg_releases(call, i))
			continue;
		while (arg && arg->kind == NdCast)
			arg = arg->a;
		/* Releasing one element (free(a[i])) discharges ownership but leaves the container live. */
		if (arg && arg->kind == NdIndex) {
			esc_clear_owned(st, consume_target_sym(arg));
			continue;
		}
		/* reset: invalidate views only; pool stays reusable. */
		if (i == 0 && call_is_pool_reset(call))
			esc_invalidate_region_views(st, consume_target_sym(call->children[i]));
		else
			esc_invalidate_region(st, consume_target_sym(call->children[i]));
	}
	/* Mutating pool ops: destination slice header is tied to the pool.
	 * Returning mints (alloc_ptr / alloc_slice / z) attach deps via assign. */
	if (call_is_pool_region_mint(call) && call->children_len >= 2 &&
	    !call_name_is(call, "__modc_pool_cstr") &&
	    !call_name_is(call, "__modc_pool_alloc_ptr") &&
	    !call_name_is(call, "__modc_pool_alloc_slice")) {
		pool = consume_target_sym(call->children[0]);
		slice = consume_target_sym(call->children[1]);
		esc_add_region_dep(st, slice, pool);
		/* In-place rewrite of *dst: header is live again. */
		if (slice) {
			i = esc_find(st, slice);
			if (i >= 0)
				st->dead_taint[i] = 0;
		}
	}
}

static int
call_is_modc_push(Node* call) {
	return call_name_is(call, "__modc_push") || call_name_is(call, "__modc_pool_push");
}

/* Rewritten push/pool_push: element bytes pointer is the last arg. */
static Node*
push_elem_arg(Node* call) {
	if (call == NULL || !call_is_modc_push(call) || call->children_len < 1)
		return NULL;
	return call->children[call->children_len - 1];
}

/* T in T[..]* destination of a rewritten push, or NULL. */
static Type*
push_slice_elem_type(Node* call) {
	Node* sarg;
	Type* t;

	if (call == NULL || !call_is_modc_push(call) || call->children_len < 1)
		return NULL;
	/* __modc_push(s, esz, elem) / __modc_pool_push(pool, s, esz, elem) */
	sarg = call_name_is(call, "__modc_pool_push") && call->children_len >= 2
		       ? call->children[1]
		       : call->children[0];
	t = sarg ? sarg->type : NULL;
	if (t && is_ptr(t))
		t = t->base;
	if (t && is_ranged(t))
		return t->base;
	return NULL;
}

/* Owned pointer expression that push copies into a T*[..] (peels &p). */
static Node*
push_owned_ptr_expr(EscapeState* st, Node* call) {
	Node* elem;
	Type* et;

	et = push_slice_elem_type(call);
	if (et == NULL || !is_ptr(et))
		return NULL;
	elem = push_elem_arg(call);
	if (elem == NULL)
		return NULL;
	if (elem->kind == NdAddr)
		elem = elem->a;
	if (!expr_carries_owned(st, elem))
		return NULL;
	return elem;
}

/*
 * Successful push of an owned pointer element retains it (like a store into
 * the slice). Scalar pushes and non-owned pointer values are unchanged.
 */
static void
esc_apply_push_retain(Compiler* c, EscapeState* st, Node* call) {
	Node* elem;

	elem = push_owned_ptr_expr(st, call);
	if (elem == NULL)
		return;
	if (st->diag && expr_may_stack(st, elem))
		error_at(c, elem->span,
			 "passing stack address to push into a pointer slice");
	note_retains_param_bits(st, expr_param_bits(st, elem));
	esc_clear_owned_in_expr(st, elem);
}

/* if (push(…)) / if (!push(…)) → the call, and whether the if tests failure. */
static Node*
cond_push_call(Node* cond, int* fail_then) {
	if (fail_then)
		*fail_then = 0;
	if (cond == NULL)
		return NULL;
	if (cond->kind == NdCast)
		return cond_push_call(cond->a, fail_then);
	if (cond->kind == NdUn && cond->op == PnBang) {
		Node* call;

		call = cond_push_call(cond->a, fail_then);
		if (call && fail_then)
			*fail_then = !*fail_then;
		return call;
	}
	if (cond->kind == NdCall && call_is_modc_push(cond))
		return cond;
	return NULL;
}

/*
 * Apply [[retains]] at the call site from the callee's type — including
 * annotated hermetic headers. Bodies of header functions stay unanalyzed;
 * only the attribute on the prototype matters.
 */
static void
esc_check_call(Compiler* c, EscapeState* st, Node* call) {
	Type* ft;
	Symbol* callee;
	Node* arg;
	int i, n;
	const char* pname;
	const char* fname;

	ft = call_func_type(call);
	if (ft == NULL || !is_func(ft))
		return;
	callee = (call->a && call->a->kind == NdName) ? call->a->symbol : NULL;
	n = call->children_len;
	if (n > ft->params_len)
		n = ft->params_len;
	for (i = 0; i < n; i++) {
		arg = call->children[i];
		if (!param_is_retains(ft, i))
			continue;
		note_retains_param_bits(st, expr_param_bits(st, arg));
		esc_clear_owned(st, consume_target_sym(arg));
		if (st->diag && expr_may_stack(st, arg)) {
			pname = (ft->param_names && ft->param_names[i]) ? ft->param_names[i]
								       : "";
			fname = (callee && callee->name) ? callee->name
							: (call->a && call->a->s ? call->a->s : "");
			if (pname[0])
				error_at(c, arg->span,
					 "passing stack address to [[retains]] parameter '%s' of '%s'",
					 pname, fname);
			else
				error_at(c, arg->span,
					 "passing stack address to [[retains]] parameter of '%s'",
					 fname);
		}
	}
}

static void esc_walk_stmt(Compiler* c, EscapeState* st, Node* n);

/* True if every path through n leaves straight-line flow (return/goto/break/continue). */
static int
stmt_always_exits(Node* n) {
	int i;

	if (n == NULL)
		return 0;
	if (n->kind == NdReturn || n->kind == NdGoto || n->kind == NdBreak ||
	    n->kind == NdContinue)
		return 1;
	if (n->kind == NdBlock) {
		for (i = 0; i < n->children_len; i++) {
			if (stmt_always_exits(n->children[i]))
				return 1;
		}
		return 0;
	}
	if (n->kind == NdIf) {
		if (n->c == NULL)
			return 0;
		return stmt_always_exits(n->b) && stmt_always_exits(n->c);
	}
	return 0;
}

static unsigned char*
esc_snapshot_bits(unsigned char* src, int n, int* out_n) {
	unsigned char* copy;

	*out_n = n;
	if (n <= 0 || src == NULL)
		return NULL;
	copy = xmalloc((size_t)n);
	memcpy(copy, src, (size_t)n);
	return copy;
}

static unsigned char*
esc_snapshot_dead(EscapeState* st, int* out_n) {
	return esc_snapshot_bits(st->dead_taint, st->n, out_n);
}

static unsigned char*
esc_snapshot_owned(EscapeState* st, int* out_n) {
	return esc_snapshot_bits(st->owned_taint, st->n, out_n);
}

static void
esc_restore_bits(unsigned char* dst, int dst_n, unsigned char* snap, int snap_n) {
	int i;

	if (snap_n > 0 && snap != NULL && dst != NULL)
		memcpy(dst, snap, (size_t)snap_n);
	for (i = snap_n; i < dst_n; i++)
		dst[i] = 0;
}

static void
esc_restore_dead(EscapeState* st, unsigned char* snap, int snap_n) {
	esc_restore_bits(st->dead_taint, st->n, snap, snap_n);
}

static void
esc_restore_owned(EscapeState* st, unsigned char* snap, int snap_n) {
	esc_restore_bits(st->owned_taint, st->n, snap, snap_n);
}

static void
esc_union_bits(unsigned char* dst, int n, unsigned char* a, int an, unsigned char* b, int bn) {
	int i;

	for (i = 0; i < n; i++) {
		unsigned char av = (i < an && a) ? a[i] : 0;
		unsigned char bv = (i < bn && b) ? b[i] : 0;
		dst[i] = (unsigned char)(av | bv);
	}
}

static void
esc_union_dead(EscapeState* st, unsigned char* a, int an, unsigned char* b, int bn) {
	esc_union_bits(st->dead_taint, st->n, a, an, b, bn);
}

static void
esc_union_owned(EscapeState* st, unsigned char* a, int an, unsigned char* b, int bn) {
	esc_union_bits(st->owned_taint, st->n, a, an, b, bn);
}

/* Record the current state on a break/continue edge. */
static void
esc_edge_add(EscapeState* st, EscEdge* e) {
	int i;

	if (e == NULL)
		return;
	if (e->n < st->n) {
		e->dead = xrealloc(e->dead, (size_t)st->n);
		e->owned = xrealloc(e->owned, (size_t)st->n);
		memset(e->dead + e->n, 0, (size_t)(st->n - e->n));
		memset(e->owned + e->n, 0, (size_t)(st->n - e->n));
		e->n = st->n;
	}
	for (i = 0; i < st->n; i++) {
		e->dead[i] |= st->dead_taint[i];
		e->owned[i] |= st->owned_taint[i];
	}
	e->hit = 1;
}

static void
esc_edge_merge(EscapeState* st, EscEdge* e) {
	int i;

	for (i = 0; i < e->n && i < st->n; i++) {
		st->dead_taint[i] |= e->dead[i];
		st->owned_taint[i] |= e->owned[i];
	}
}

static void
esc_edge_free(EscEdge* e) {
	free(e->dead);
	free(e->owned);
	memset(e, 0, sizeof(*e));
}

static int
expr_is_null_const(Node* n) {
	if (n == NULL)
		return 0;
	if (n->kind == NdCast)
		return expr_is_null_const(n->a);
	if (n->kind == NdLit && n->int_val == 0)
		return 1;
	return 0;
}

/* p / (T*)p / ptr(p) / synthetic p.ptr → owned local, else NULL. */
static Symbol*
cond_null_checked_operand_sym(Node* n) {
	if (n == NULL)
		return NULL;
	if (n->kind == NdCast)
		return cond_null_checked_operand_sym(n->a);
	if (n->kind == NdName && n->symbol)
		return n->symbol;
	/* ptr(s) builtin call before/without synth rewrite. */
	if (n->kind == NdCall && n->a && n->a->kind == NdName && n->a->s &&
	    !n->a->symbol && strcmp(n->a->s, "ptr") == 0 && n->children_len >= 1)
		return cond_null_checked_operand_sym(n->children[0]);
	/* Typed ptr(s) → synthetic s.ptr field. */
	if (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0)
		return cond_null_checked_operand_sym(n->a);
	return NULL;
}

/* if (!p) / if (p == NULL) / if (ptr(p) == NULL) / … → owned local */
static Symbol*
cond_null_checked_sym(Node* cond) {
	Node *a, *b;
	Symbol* s;

	if (cond == NULL)
		return NULL;
	if (cond->kind == NdUn && cond->op == PnBang)
		return cond_null_checked_operand_sym(cond->a);
	if (cond->kind == NdBin && cond->op == PnEqEq) {
		a = cond->a;
		b = cond->b;
		if (expr_is_null_const(b)) {
			s = cond_null_checked_operand_sym(a);
			if (s)
				return s;
		}
		if (expr_is_null_const(a)) {
			s = cond_null_checked_operand_sym(b);
			if (s)
				return s;
		}
	}
	return NULL;
}

/* if (p != NULL) / if (ptr(p) != NULL) / … → owned local (null path is else) */
static Symbol*
cond_nonnull_checked_sym(Node* cond) {
	Node *a, *b;
	Symbol* s;

	if (cond == NULL)
		return NULL;
	if (cond->kind != NdBin || cond->op != PnBangEq)
		return NULL;
	a = cond->a;
	b = cond->b;
	if (expr_is_null_const(b)) {
		s = cond_null_checked_operand_sym(a);
		if (s)
			return s;
	}
	if (expr_is_null_const(a)) {
		s = cond_null_checked_operand_sym(b);
		if (s)
			return s;
	}
	return NULL;
}

/* ptr(owned_slice) / synth slice.ptr → the owned T[..] header, else NULL. */
static Symbol*
owned_slice_from_ptr_expr(EscapeState* st, Node* n) {
	Node* a;

	if (n == NULL || st == NULL)
		return NULL;
	if (n->kind == NdCast || n->kind == NdComma)
		return owned_slice_from_ptr_expr(st, n->kind == NdComma ? n->b : n->a);
	if (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0)
		a = n->a;
	else if (n->kind == NdCall && n->a && n->a->kind == NdName && n->a->s &&
		 !n->a->symbol && strcmp(n->a->s, "ptr") == 0 && n->children_len >= 1)
		a = n->children[0];
	else
		return NULL;
	if (a && a->kind == NdCast)
		a = a->a;
	if (a && a->kind == NdName && a->symbol && is_ranged(a->symbol->type) &&
	    esc_owned_tainted(st, a->symbol))
		return a->symbol;
	return NULL;
}

static void
esc_clear_owned_in_expr(EscapeState* st, Node* n) {
	Symbol* rs;
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdName && n->symbol) {
		esc_clear_owned(st, n->symbol);
		return;
	}
	if (n->kind == NdAddr) {
		esc_clear_owned_in_expr(st, n->a);
		return;
	}
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++)
			esc_clear_owned_in_expr(st, n->children[i]);
		return;
	}
	if (n->kind == NdCast || n->kind == NdComma)
		esc_clear_owned_in_expr(st, n->kind == NdComma ? n->b : n->a);
	else if (n->kind == NdBin && (n->op == PnPlus || n->op == PnMinus))
		esc_clear_owned_in_expr(st, n->a);
	else if (n->kind == NdCond) {
		esc_clear_owned_in_expr(st, n->b);
		esc_clear_owned_in_expr(st, n->c);
	} else if ((rs = owned_slice_from_ptr_expr(st, n)) != NULL) {
		/* return ptr(buf) / retain(ptr(buf)): hand off the owned header. */
		esc_clear_owned(st, rs);
	} else if (n->kind == NdCall) {
		rs = ranged_owned_ptr_sym(st, n);
		if (rs)
			esc_clear_owned(st, rs);
		/* Fresh provide call transfers ownership out — no local to clear. */
	} else if (n->kind == NdDot || n->kind == NdArrow) {
		/* Owned aggregate field peel (same as expr_carries_owned). */
		if (n->a && n->a->kind == NdName && n->a->symbol &&
		    esc_owned_tainted(st, n->a->symbol))
			esc_clear_owned(st, n->a->symbol);
	}
}

static void
esc_on_escape_value(Compiler* c, EscapeState* st, Node* n, int via_return) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++)
			esc_on_escape_value(c, st, n->children[i], via_return);
		return;
	}
	if (via_return) {
		note_borrows_param_bits(st, expr_param_bits(st, n));
		if (expr_carries_owned(st, n)) {
			if (!st->fn_provides) {
				if (st->diag)
					error_at(c, n->span,
						 "returning owned value requires [[provides]] on the function");
			} else
				esc_clear_owned_in_expr(st, n);
		}
	} else {
		note_retains_param_bits(st, expr_param_bits(st, n));
		if (expr_carries_owned(st, n))
			esc_clear_owned_in_expr(st, n);
	}
	if (st->diag) {
		report_may_stack_escape(c, st, n);
		if (expr_may_dead(st, n))
			report_defer_escape(c, st, n);
	}
}

static void esc_walk_init(Compiler* c, EscapeState* st, Initializer* in, Symbol* dest);

/* Calls in any rvalue position: same arg use-check + consume apply as stmt calls. */
static void
esc_walk_rvalue(Compiler* c, EscapeState* st, Node* n) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdCall) {
		esc_check_call(c, st, n);
		for (i = 0; i < n->children_len; i++) {
			esc_check_expr_use(c, st, n->children[i]);
			esc_walk_rvalue(c, st, n->children[i]);
		}
		esc_walk_rvalue(c, st, n->a);
		esc_apply_releases(st, n);
		/* Optimistic retain; if (!push) restores owned on the failure arm. */
		esc_apply_push_retain(c, st, n);
		return;
	}
	if (n->kind == NdTupleLit) {
		for (i = 0; i < n->children_len; i++)
			esc_walk_rvalue(c, st, n->children[i]);
		return;
	}
	if (n->kind == NdInit) {
		esc_walk_init(c, st, n->init, NULL);
		return;
	}
	if (n->kind == NdCast || n->kind == NdDeref || n->kind == NdAddr ||
	    n->kind == NdUn || n->kind == NdPost) {
		esc_walk_rvalue(c, st, n->a);
		return;
	}
	if (n->kind == NdComma) {
		esc_walk_rvalue(c, st, n->a);
		esc_walk_rvalue(c, st, n->b);
		return;
	}
	if (n->kind == NdCond) {
		esc_walk_rvalue(c, st, n->a);
		esc_walk_rvalue(c, st, n->b);
		esc_walk_rvalue(c, st, n->c);
		return;
	}
	if (n->kind == NdBin || n->kind == NdDot || n->kind == NdArrow ||
	    n->kind == NdIndex) {
		esc_walk_rvalue(c, st, n->a);
		esc_walk_rvalue(c, st, n->b);
		return;
	}
	if (n->kind == NdAssign) {
		esc_walk_rvalue(c, st, n->b);
		esc_walk_rvalue(c, st, n->a);
		return;
	}
	for (i = 0; i < n->children_len; i++)
		esc_walk_rvalue(c, st, n->children[i]);
}

static void
esc_walk_init(Compiler* c, EscapeState* st, Initializer* in, Symbol* dest) {
	int i;

	if (in == NULL)
		return;
	if (in->expr) {
		esc_walk_rvalue(c, st, in->expr);
		esc_check_expr_use(c, st, in->expr);
		if (dest && (dest->storage == StLocal || dest->storage == StParam))
			esc_propagate_to(st, dest, in->expr, 0);
		else if (dest && dest->storage != StLocal && dest->storage != StParam)
			esc_on_escape_value(c, st, in->expr, 0);
	}
	for (i = 0; i < in->items_len; i++)
		esc_walk_init(c, st, &in->items[i], dest);
}

/* Owned locals (index >= from) still held where control leaves are leaked; once per local. */
static void
esc_report_leaks(Compiler* c, EscapeState* st, int from) {
	Symbol* s;
	int i;

	if (!st->diag)
		return;
	for (i = from; i < st->n; i++) {
		s = st->syms[i];
		if (s == NULL || s->storage != StLocal || !st->owned_taint[i] ||
		    st->leak_reported[i])
			continue;
		st->leak_reported[i] = 1;
		error_at(c, s->span, "owned value '%s' never released or retained",
			 s->name ? s->name : "");
	}
}

/* Apply a defer body's releases, as when it runs at scope exit. */
static void
esc_apply_deferred(EscapeState* st, Node* n) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdBlock) {
		for (i = n->children_len - 1; i >= 0; i--)
			esc_apply_deferred(st, n->children[i]);
	} else if (n->kind == NdCall)
		esc_apply_releases(st, n);
	else if (n->kind == NdCast || n->kind == NdComma)
		esc_apply_deferred(st, n->kind == NdComma ? n->b : n->a);
}

static void
esc_walk_block_children(Compiler* c, EscapeState* st, Node* n) {
	EscSwitch* sw = st->sw && st->sw->body == n ? st->sw : NULL;
	Node* k;
	int i;

	for (i = 0; i < n->children_len; i++) {
		k = n->children[i];
		if (sw && (k->kind == NdCase || k->kind == NdDefault)) {
			/* Reached by the switch jump, plus fallthrough if the last case did not leave. */
			if (sw->exits) {
				esc_restore_dead(st, sw->dead, sw->dn);
				esc_restore_owned(st, sw->owned, sw->on);
			} else {
				esc_union_dead(st, sw->dead, sw->dn, st->dead_taint, st->n);
				esc_union_owned(st, sw->owned, sw->on, st->owned_taint, st->n);
			}
			sw->exits = 0;
			if (k->kind == NdDefault)
				sw->has_default = 1;
			continue;
		}
		esc_walk_stmt(c, st, k);
		if (sw && stmt_always_exits(k))
			sw->exits = 1;
	}
	/* Falling off the block runs its defers, last registered first. */
	for (i = n->children_len - 1; i >= 0; i--) {
		if (n->children[i]->kind == NdDefer)
			esc_apply_deferred(st, n->children[i]->a);
	}
}

/* One loop iteration from the head: cond/body/step in execution order. */
static void
esc_walk_loop_iter(Compiler* c, EscapeState* st, Node* n, EscEdge* cont) {
	int i;

	if (n->kind == NdDo) {
		esc_walk_stmt(c, st, n->a);
		esc_edge_merge(st, cont);
		esc_check_expr_use(c, st, n->b);
		esc_walk_stmt(c, st, n->b);
		return;
	}
	if (n->kind == NdWhile) {
		esc_check_expr_use(c, st, n->a);
		esc_walk_stmt(c, st, n->a);
		esc_walk_stmt(c, st, n->b);
		esc_edge_merge(st, cont);
		return;
	}
	esc_check_expr_use(c, st, n->b);
	esc_walk_stmt(c, st, n->b);
	for (i = 0; i < n->children_len; i++)
		esc_walk_stmt(c, st, n->children[i]);
	esc_edge_merge(st, cont);
	esc_check_expr_use(c, st, n->c);
	esc_walk_stmt(c, st, n->c);
}

/*
 * Walk a loop: a silent pass finds the back-edge state, then the reported
 * pass starts from entry ∪ back edge so second-iteration uses are seen.
 * ponytail: two passes, not a fixpoint; taint needing 3+ trips around is missed.
 */
static void
esc_walk_loop(Compiler* c, EscapeState* st, Node* n) {
	EscEdge brk = { 0 }, cont = { 0 };
	EscEdge *obrk = st->brk, *ocont = st->cont;
	unsigned char *head_d = NULL, *head_o = NULL;
	int head_dn = 0, head_on = 0, diag = st->diag, forever;

	if (n->kind == NdFor) {
		esc_check_expr_use(c, st, n->a);
		esc_walk_stmt(c, st, n->a);
		forever = n->b == NULL || is_const_nonzero(c, n->b);
	} else
		forever = is_const_nonzero(c, n->kind == NdWhile ? n->a : n->b);
	st->brk = &brk;
	st->cont = &cont;
	head_d = esc_snapshot_dead(st, &head_dn);
	head_o = esc_snapshot_owned(st, &head_on);
	st->diag = 0;
	esc_walk_loop_iter(c, st, n, &cont);
	st->diag = diag;
	esc_union_dead(st, head_d, head_dn, st->dead_taint, st->n);
	esc_union_owned(st, head_o, head_on, st->owned_taint, st->n);
	esc_edge_free(&brk);
	esc_edge_free(&cont);
	free(head_d);
	free(head_o);
	head_d = esc_snapshot_dead(st, &head_dn);
	head_o = esc_snapshot_owned(st, &head_on);
	esc_walk_loop_iter(c, st, n, &cont);
	/* Exit: a false cond at the head (while/for) or after the body (do), or a break. */
	if (forever) {
		/* No break: nothing after the loop is reachable, so carry no state. */
		esc_restore_dead(st, brk.dead, brk.n);
		esc_restore_owned(st, brk.owned, brk.n);
	} else {
		Symbol* nonsym = cond_nonnull_checked_sym(n->kind == NdWhile ? n->a : n->b);

		if (n->kind != NdDo) {
			esc_union_dead(st, head_d, head_dn, st->dead_taint, st->n);
			esc_union_owned(st, head_o, head_on, st->owned_taint, st->n);
		}
		/* while (p) / while (p != NULL) exits with p null. */
		if (nonsym)
			esc_clear_owned(st, nonsym);
		esc_edge_merge(st, &brk);
	}
	free(head_d);
	free(head_o);
	esc_edge_free(&brk);
	esc_edge_free(&cont);
	st->brk = obrk;
	st->cont = ocont;
}

static void
esc_walk_stmt(Compiler* c, EscapeState* st, Node* n) {
	Symbol* dst;
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdReturn) {
		esc_walk_rvalue(c, st, n->a);
		esc_on_escape_value(c, st, n->a, 1);
		return;
	}
	if (n->kind == NdAssign) {
		/* Plain reassignment of a local/param is not a use; compound assignment is. */
		if (n->op != PnEq || !(n->a->kind == NdName && lhs_taint_target(n->a)))
			esc_check_expr_use(c, st, n->a);
		/* Rvalue first so release apply lands before propagate. */
		esc_walk_rvalue(c, st, n->b);
		esc_check_expr_use(c, st, n->b);
		if (lhs_is_escape_dest(n->a)) {
			/* Write-back into the object reached through param P is not
			 * retaining P; only bits that escape into foreign storage count. */
			uint64_t rhs_bits, through_bits;

			rhs_bits = expr_param_bits(st, n->b);
			through_bits = expr_param_bits(st, lhs_store_through(n->a));
			note_retains_param_bits(st, rhs_bits & ~through_bits);
			if (expr_carries_owned(st, n->b))
				esc_clear_owned_in_expr(st, n->b);
			if (st->diag) {
				report_may_stack_escape(c, st, n->b);
				if (expr_may_dead(st, n->b))
					report_defer_escape(c, st, n->b);
			}
		}
		dst = lhs_taint_target(n->a);
		if (dst && n->a->kind != NdName && type_is_aliasable(dst->type)) {
			/* Element store into a T[..]: the slice is not rebound, so only add taint. */
			int di = esc_index(st, dst);

			if (di >= 0 && expr_may_stack(st, n->b))
				st->stack_taint[di] = 1;
			if (expr_carries_owned(st, n->b)) {
				esc_clear_owned_in_expr(st, n->b);
				esc_mark_owned(st, dst);
			}
			esc_add_region_deps_from_expr(st, dst, n->b);
			esc_add_param_bits(st, dst, expr_param_bits(st, n->b));
		} else if (dst) {
			if (st->diag && esc_owned_tainted(st, dst) &&
			    expr_carries_owned(st, n->b)) {
				Symbol* from = alias_copy_src(n->b);
				int di = esc_find(st, dst);
				int si = from ? esc_find(st, from) : -1;
				int same = (di >= 0 && si >= 0 &&
					    st->alias_gid[di] == st->alias_gid[si]);
				int others = 0;
				int j, g;

				if (di >= 0 && !same) {
					g = st->alias_gid[di];
					for (j = 0; j < st->n; j++) {
						if (j != di && g != 0 && st->alias_gid[j] == g &&
						    st->owned_taint[j])
							others = 1;
					}
				}
				/* Peeling an aliased owner (q = p; p = alloc()) keeps
				 * ownership on the remaining aliases — not a leak. */
				if (!same && !others)
					error_at(c, n->span,
						 "owned value '%s' overwritten without release",
						 dst->name ? dst->name : "");
			}
			/* Field store into a pointer-carrying aggregate is a weak update. */
			esc_propagate_to(st, dst, n->b,
					 (n->a->kind == NdDot || n->a->kind == NdArrow) &&
					 dst->type && !is_ptr(dst->type) &&
					 type_may_carry_ptr(dst->type));
			/* Local aggregate.field = ptr: join alias groups (b.p = z). */
			if ((n->a->kind == NdDot || n->a->kind == NdArrow) &&
			    dst->type && !is_ptr(dst->type) && type_may_carry_ptr(dst->type)) {
				Symbol* from = alias_copy_src(n->b);

				if (from == NULL)
					from = consume_target_sym(n->b);
				if (from && from != dst)
					esc_alias_merge_syms(st, dst, from);
			}
		}
		esc_walk_rvalue(c, st, n->a);
		return;
	}
	if (n->kind == NdDecl) {
		/* A (re)declaration, e.g. on a later loop trip, starts a fresh object. */
		i = n->symbol ? esc_find(st, n->symbol) : -1;
		if (i >= 0) {
			st->stack_taint[i] = 0;
			st->dead_taint[i] = 0;
			st->owned_taint[i] = 0;
			st->alias_gid[i] = ++st->alias_gen;
			st->param_bits[i] = 0;
			esc_clear_region_deps(st, i);
		}
		if (n->init && n->init->expr) {
			esc_walk_rvalue(c, st, n->init->expr);
			esc_check_expr_use(c, st, n->init->expr);
			if (n->symbol)
				esc_propagate_to(st, n->symbol, n->init->expr, 0);
		} else if (n->init)
			esc_walk_init(c, st, n->init, n->symbol);
		esc_walk_stmt(c, st, n->a);
		return;
	}
	if (n->kind == NdDefer) {
		esc_check_defer(c, st, n);
		return;
	}
	if (n->kind == NdCall) {
		esc_walk_rvalue(c, st, n);
		return;
	}
	if (n->kind == NdBreak) {
		esc_edge_add(st, st->brk);
		return;
	}
	if (n->kind == NdContinue) {
		esc_edge_add(st, st->cont);
		return;
	}
	switch (n->kind) {
	case NdBlock:
		if (st->scope_depth < MaxDeferDepth) {
			st->kill_n[st->scope_depth] = 0;
			st->scope_depth++;
			esc_walk_block_children(c, st, n);
			st->scope_depth--;
			st->kill_n[st->scope_depth] = 0;
		} else
			esc_walk_block_children(c, st, n);
		break;
	case NdIf: {
		/* Path-sensitive dead/owned: free/releases in a returning branch
		 * must not poison the fall-through path (common fail/return ladders). */
		unsigned char *pre_d = NULL, *after_d = NULL;
		unsigned char *then_dead = NULL, *else_dead = NULL;
		unsigned char *pre_o = NULL, *after_o = NULL;
		unsigned char *then_o = NULL, *else_o = NULL;
		int pre_dn = 0, after_dn = 0, then_n = 0, else_n = 0;
		int pre_on = 0, after_on = 0, then_on = 0, else_on = 0;
		int then_exits, else_exits;
		int push_fail_then = 0;
		Symbol *nullsym, *nonsym;
		Node* pushcall;

		pushcall = cond_push_call(n->a, &push_fail_then);
		nullsym = cond_null_checked_sym(n->a);
		nonsym = cond_nonnull_checked_sym(n->a);
		/* pre: before cond (push failure must not keep an optimistic retain). */
		pre_d = esc_snapshot_dead(st, &pre_dn);
		pre_o = esc_snapshot_owned(st, &pre_on);
		esc_check_expr_use(c, st, n->a);
		esc_walk_stmt(c, st, n->a);
		/* after: cond side effects ([[retains]], push retain, releases) stick. */
		after_d = esc_snapshot_dead(st, &after_dn);
		after_o = esc_snapshot_owned(st, &after_on);
		/* Null path drops ownership: then for == NULL / !p, else for != NULL. */
		if (nullsym)
			esc_clear_owned(st, nullsym);
		/*
		 * Push: cond retained optimistically. Failure arm restores pre-cond
		 * owned; success arm keeps after-cond.
		 */
		if (pushcall && push_fail_then)
			esc_restore_owned(st, pre_o, pre_on);
		else if (pushcall && !push_fail_then)
			esc_apply_push_retain(c, st, pushcall);
		esc_walk_stmt(c, st, n->b);
		then_exits = stmt_always_exits(n->b);
		/* Locals first bound in an exiting branch die with it; their state is not joined. */
		if (then_exits)
			esc_report_leaks(c, st, after_on);
		then_dead = esc_snapshot_dead(st, &then_n);
		then_o = esc_snapshot_owned(st, &then_on);
		esc_restore_dead(st, after_d, after_dn);
		esc_restore_owned(st, after_o, after_on);
		if (nonsym)
			esc_clear_owned(st, nonsym);
		/* if (push(…)) else: failure — restore pre. if (!push) else: already after. */
		if (pushcall && !push_fail_then)
			esc_restore_owned(st, pre_o, pre_on);
		esc_walk_stmt(c, st, n->c);
		else_exits = stmt_always_exits(n->c);
		if (else_exits)
			esc_report_leaks(c, st, after_on);
		else_dead = esc_snapshot_dead(st, &else_n);
		else_o = esc_snapshot_owned(st, &else_on);
		if (then_exits && (else_exits || n->c == NULL)) {
			/*
			 * Fall-through after then-exits: keep cond retains
			 * (if (!take(p)) return; must leave p retained).
			 * if (!push) return; — after already retained in cond.
			 */
			esc_restore_dead(st, after_d, after_dn);
			esc_restore_owned(st, after_o, after_on);
			if (pushcall && !push_fail_then && n->c == NULL && !else_exits)
				/* if (push) { exit… }; fall-through is failure */
				esc_restore_owned(st, pre_o, pre_on);
		} else if (then_exits) {
			esc_restore_dead(st, else_dead, else_n);
			esc_restore_owned(st, else_o, else_on);
		} else if (else_exits) {
			esc_restore_dead(st, then_dead, then_n);
			esc_restore_owned(st, then_o, then_on);
		} else if (n->c == NULL) {
			/*
			 * Implicit else is the false branch (= after-cond, with
			 * nonsym / push adjustments already applied above).
			 */
			esc_union_dead(st, after_d, after_dn, then_dead, then_n);
			if (nonsym || pushcall)
				esc_union_owned(st, else_o, else_on, then_o, then_on);
			else
				esc_union_owned(st, after_o, after_on, then_o, then_on);
		} else {
			esc_union_dead(st, then_dead, then_n, else_dead, else_n);
			esc_union_owned(st, then_o, then_on, else_o, else_on);
		}
		free(pre_d);
		free(after_d);
		free(then_dead);
		free(else_dead);
		free(pre_o);
		free(after_o);
		free(then_o);
		free(else_o);
		break;
	}
	case NdWhile:
	case NdDo:
	case NdFor:
		esc_walk_loop(c, st, n);
		break;
	case NdSwitch: {
		EscEdge brk = { 0 };
		EscEdge* obrk = st->brk;
		EscSwitch sw = { 0 };
		EscSwitch* osw = st->sw;

		esc_check_expr_use(c, st, n->a);
		esc_walk_stmt(c, st, n->a);
		sw.body = n->b;
		sw.dead = esc_snapshot_dead(st, &sw.dn);
		sw.owned = esc_snapshot_owned(st, &sw.on);
		st->brk = &brk;
		st->sw = &sw;
		esc_walk_stmt(c, st, n->b);
		st->sw = osw;
		st->brk = obrk;
		/* Exit: fall off the last case, any break, or no case matched. */
		if (sw.exits) {
			esc_restore_dead(st, NULL, 0);
			esc_restore_owned(st, NULL, 0);
		}
		if (!sw.has_default) {
			esc_union_dead(st, sw.dead, sw.dn, st->dead_taint, st->n);
			esc_union_owned(st, sw.owned, sw.on, st->owned_taint, st->n);
		}
		esc_edge_merge(st, &brk);
		esc_edge_free(&brk);
		free(sw.dead);
		free(sw.owned);
		break;
	}
	case NdCase:
	case NdDefault:
	case NdLabel:
		esc_check_expr_use(c, st, n->a);
		esc_walk_stmt(c, st, n->a);
		esc_walk_stmt(c, st, n->b);
		esc_walk_stmt(c, st, n->c);
		for (i = 0; i < n->children_len; i++)
			esc_walk_stmt(c, st, n->children[i]);
		break;
	default:
		esc_walk_stmt(c, st, n->a);
		esc_walk_stmt(c, st, n->b);
		esc_walk_stmt(c, st, n->c);
		for (i = 0; i < n->children_len; i++)
			esc_walk_stmt(c, st, n->children[i]);
		if (n->init)
			esc_walk_init(c, st, n->init, NULL);
		break;
	}
}

static void
escape_analyze_func(Compiler* c, Node* fn, int infer, int diag) {
	EscapeState st = { 0 };
	Symbol *owner, *s;
	Type* ty;
	int i;

	if (fn == NULL || fn->kind != NdFunc || fn->a == NULL || fn->symbol == NULL)
		return;
	if (!user_source(c, fn->span))
		return;
	owner = fn->symbol;
	ty = owner->type;
	st.c = c;
	st.fnty = ty;
	st.fnsym = owner;
	st.fn_provides = owner->provides || (ty && is_func(ty) && ty->provides);
	st.infer = infer;
	st.diag = diag;
	st.nparams = 0;
	if (ty && is_func(ty)) {
		for (s = owner->params; s; s = s->param_next) {
			for (i = 0; i < ty->params_len && i < MaxParams; i++) {
				if (ty->param_names && ty->param_names[i] && s->name &&
				    strcmp(ty->param_names[i], s->name) == 0) {
					st.params[i] = s;
					if (i + 1 > st.nparams)
						st.nparams = i + 1;
					if (type_may_carry_ptr(s->type))
						esc_add_param_bits(&st, s, (uint64_t)1 << i);
					break;
				}
			}
		}
	}
	esc_walk_stmt(c, &st, fn->a);
	esc_report_leaks(c, &st, 0);
	esc_release(&st);
}

static void
check_stack_escape_unit(Compiler* c) {
	int i;

	/* Infer [[retains]]/[[borrows]] from bodies, then diagnose. One pass each. */
	for (i = 0; i < c->unit.funcs_len; i++)
		escape_analyze_func(c, c->unit.funcs[i], 1, 0);
	for (i = 0; i < c->unit.funcs_len; i++)
		escape_analyze_func(c, c->unit.funcs[i], 0, 1);
}

static int global_pointer_constant(Compiler* c, Node* n);

// Recognize the lvalue portion of an address constant.
static int
global_const_lvalue(Compiler* c, Node* n) {
	int64_t index;

	if (n == NULL)
		return 0;
	if (n->kind == NdName && n->symbol &&
	    (n->symbol->kind == SkFunc ||
	     (n->symbol->kind == SkVar && n->symbol->storage != StLocal &&
	      n->symbol->storage != StParam)))
		return 1;
	if (n->kind == NdDeref)
		return global_pointer_constant(c, n->a);
	if (n->kind == NdDot)
		return global_const_lvalue(c, n->a);
	if (n->kind == NdArrow)
		return global_pointer_constant(c, n->a);
	if (n->kind == NdIndex)
		return global_pointer_constant(c, n->a) &&
		       eval_const(c, n->b, &index);
	return 0;
}

// Recognize null, string, function, array, and address-plus-constant pointers.
static int
global_pointer_constant(Compiler* c, Node* n) {
	int64_t v;

	if (n == NULL)
		return 0;
	if (n->kind == NdCast)
		return global_pointer_constant(c, n->a);
	if (n->kind == NdStr)
		return 1;
	if (eval_const(c, n, &v))
		return v == 0;
	if (n->kind == NdAddr)
		return global_const_lvalue(c, n->a);
	if (n->kind == NdName && n->symbol &&
	    (n->symbol->kind == SkFunc || is_array(n->type)))
		return 1;
	if (n->kind == NdBin && (n->op == PnPlus || n->op == PnMinus)) {
		if (global_pointer_constant(c, n->a) && eval_const(c, n->b, &v))
			return 1;
		if (n->op == PnPlus && eval_const(c, n->a, &v) &&
		    global_pointer_constant(c, n->b))
			return 1;
	}
	return 0;
}

/* ranged("…") from string→const char[..] conversion; arg is the NdStr. */
static Node*
ranged_string_lit_arg(Node* n) {
	if (n == NULL || n->kind != NdCall || n->a == NULL || n->a->kind != NdName)
		return NULL;
	if (n->a->s == NULL || strcmp(n->a->s, "ranged") != 0 || n->a->symbol)
		return NULL;
	if (n->children_len != 1 || n->children[0] == NULL ||
	    n->children[0]->kind != NdStr)
		return NULL;
	return n->children[0];
}

static void
check_global_init(Compiler* c, Initializer* in) {
	double fv;
	int64_t iv;
	int i, ok;

	if (in == NULL)
		return;
	if (in->expr) {
		if (in->expr->kind == NdStr)
			ok = 1;
		else if (ranged_string_lit_arg(in->expr))
			ok = 1;
		else if ((in->expr->type && is_ptr(in->expr->type)) ||
			 (in->expr->kind == NdName && in->expr->symbol &&
			  (in->expr->symbol->kind == SkFunc ||
			   is_array(in->expr->type))))
			ok = global_pointer_constant(c, in->expr);
		else if (in->expr->type &&
			 (in->expr->type->kind == TyFloat ||
			  in->expr->type->kind == TyDouble))
			ok = eval_float_const(c, in->expr, &fv);
		else
			ok = eval_const(c, in->expr, &iv);
		if (!ok)
			error_at(c, in->expr->span,
				 "global initializer is not a constant expression");
	}
	for (i = 0; i < in->items_len; i++)
		check_global_init(c, &in->items[i]);
}

static void
check_global_initializers(Compiler* c) {
	int i;
	Node* d;

	for (i = 0; i < c->unit.globals_len; i++) {
		d = c->unit.globals[i];
		if (d && d->kind == NdDecl && d->init)
			check_global_init(c, d->init);
	}
}

static int
switch_case_count(Node* n) {
	int i, total;

	if (n == NULL || n->kind == NdSwitch)
		return 0;
	if (n->kind == NdCase)
		return 1;
	total = switch_case_count(n->a) + switch_case_count(n->b) +
		switch_case_count(n->c);
	for (i = 0; i < n->children_len; i++)
		total += switch_case_count(n->children[i]);
	return total;
}

// Enforce fixed emitter capacities before any QBE is written.
static void
check_emitter_limits_node(Compiler* c, Node* n, int control_depth,
			  int defer_depth) {
	int i, ndefers, ncases;

	if (n == NULL)
		return;
	if (n->kind == NdWhile || n->kind == NdDo || n->kind == NdFor ||
	    n->kind == NdSwitch) {
		control_depth++;
		if (control_depth == MaxControlDepth + 1)
			error_at(c, n->span,
				 "control-flow nesting exceeds implementation limit of %d",
				 MaxControlDepth);
	}
	if (n->kind == NdBlock) {
		defer_depth++;
		if (defer_depth == MaxDeferDepth + 1)
			error_at(c, n->span,
				 "block nesting exceeds implementation limit of %d",
				 MaxDeferDepth);
		ndefers = 0;
		for (i = 0; i < n->children_len; i++)
			if (n->children[i] && n->children[i]->kind == NdDefer)
				ndefers++;
		if (ndefers > MaxDefersPerScope)
			error_at(c, n->span,
				 "scope has %d defers; implementation limit is %d",
				 ndefers, MaxDefersPerScope);
	}
	if (n->kind == NdSwitch) {
		ncases = switch_case_count(n->b);
		if (ncases > MaxSwitchCases)
			error_at(c, n->span,
				 "switch has %d cases; implementation limit is %d",
				 ncases, MaxSwitchCases);
	}
	check_emitter_limits_node(c, n->a, control_depth, defer_depth);
	check_emitter_limits_node(c, n->b, control_depth, defer_depth);
	check_emitter_limits_node(c, n->c, control_depth, defer_depth);
	for (i = 0; i < n->children_len; i++)
		check_emitter_limits_node(c, n->children[i], control_depth,
					  defer_depth);
}

static void
check_emitter_limits(Compiler* c) {
	int i;

	for (i = 0; i < c->unit.funcs_len; i++)
		check_emitter_limits_node(c, c->unit.funcs[i], 0, 0);
}

/* ---- type_check_unit ---- */

// True if t (or any nested component) is a package-private type.
// Self-referential pointer layouts (T* / T** fields) must not recurse forever.
static int
type_mentions_pkg_private_rec(Type* t, Type** stack, int depth) {
	int i;
	Field* f;

	if (t == NULL)
		return 0;
	for (i = 0; i < depth; i++) {
		if (stack[i] == t)
			return 0;
	}
	if (t->pkg_private)
		return 1;
	if (depth >= 64)
		return 0;
	stack[depth] = t;
	if (t->base && type_mentions_pkg_private_rec(t->base, stack, depth + 1))
		return 1;
	if (t->kind == TyFunc) {
		for (i = 0; i < t->params_len; i++) {
			if (type_mentions_pkg_private_rec(t->params[i], stack, depth + 1))
				return 1;
		}
	}
	if ((t->kind == TyStruct || t->kind == TyUnion) && t->fields) {
		for (f = t->fields; f; f = f->next) {
			if (type_mentions_pkg_private_rec(f->type, stack, depth + 1))
				return 1;
		}
	}
	return 0;
}

static int
type_mentions_pkg_private(Type* t) {
	Type* stack[64];

	return type_mentions_pkg_private_rec(t, stack, 0);
}

// Public API must not mention package-private types.
static void
check_pkg_private_leaks(Compiler* c) {
	Symbol* s;

	for (s = c->syms.symbols; s; s = s->next) {
		if (s->dead || s->hidden || s->header || s->block != 0)
			continue;
		if (s->storage == StStatic || s->storage == StLocal || s->storage == StParam)
			continue;
		if (!user_source(c, s->span))
			continue;
		if (s->kind != SkFunc && s->kind != SkVar && s->kind != SkTypedef && s->kind != SkTag)
			continue;
		if (!type_mentions_pkg_private(s->type))
			continue;
		error_at(c, s->span,
			 "public %s '%s' must not use a static (package-private) type",
			 s->kind == SkFunc	 ? "function"
			 : s->kind == SkVar	 ? "variable"
			 : s->kind == SkTypedef ? "typedef"
						 : "type",
			 s->name ? s->name : "");
	}
}

// Whole-unit diagnostics after parse+type_expr. Each check walks function
// bodies independently; order is “safety first, then hygiene.”
void type_check_unit(Compiler* c) {
	int i;

	check_global_initializers(c);
	check_emitter_limits(c);
	check_pkg_private_leaks(c);
	/* parse_only: no bodies — skip CFG / body walks. */
	if (c->opt.parse_only)
		return;
	for (i = 0; i < c->unit.funcs_len; i++) {
		check_dead_init_func(c, c->unit.funcs[i]);
		check_falloff_func(c, c->unit.funcs[i]);
		check_enum_exhaust_func(c, c->unit.funcs[i]);
		check_goto_over_decl(c, c->unit.funcs[i]);
		check_unseq_func(c, c->unit.funcs[i]);
		check_discard_nodiscard_func(c, c->unit.funcs[i]);
		check_method_receiver_func(c, c->unit.funcs[i]);
		check_unused_func(c, c->unit.funcs[i]);
	}
	check_stack_escape_unit(c);
}
