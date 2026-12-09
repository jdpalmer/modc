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

/* Ownership contract checks. */

typedef struct ContractEntry ContractEntry;
struct ContractEntry {
	Symbol* symbol;
	int owned;
	int obligation;
	int released;
	int active;
	int deferred_depth;
};

typedef struct ContractState ContractState;
struct ContractState {
	ContractEntry* entries;
	int n;
	int cap;
	int report_leaks;
	int depth;
};

static ContractEntry*
contract_find(ContractState* st, Symbol* s) {
	int i;

	for (i = 0; i < st->n; i++)
		if (st->entries[i].symbol == s)
			return &st->entries[i];
	return NULL;
}

static void
contract_bind(ContractState* st, Symbol* s, int owned, int obligation) {
	ContractEntry* e;

	if (s == NULL)
		return;
	e = contract_find(st, s);
	if (e == NULL) {
		if (st->n == st->cap) {
			st->cap = st->cap ? st->cap * 2 : 32;
			st->entries = xrealloc(st->entries, (size_t)st->cap * sizeof(*st->entries));
		}
		e = &st->entries[st->n++];
	}
	e->symbol = s;
	e->owned = owned;
	e->obligation = obligation;
	e->released = 0;
	e->active = 1;
	e->deferred_depth = 0;
}

static ContractState
contract_copy(ContractState* st) {
	ContractState copy = { 0 };

	if (st->n) {
		copy.entries = xmalloc((size_t)st->n * sizeof(*copy.entries));
		memcpy(copy.entries, st->entries, (size_t)st->n * sizeof(*copy.entries));
		copy.n = copy.cap = st->n;
	}
	copy.report_leaks = 0;
	copy.depth = st->depth;
	return copy;
}

static void
contract_report_leaks(Compiler* c, ContractState* st) {
	int i;

	if (!st->report_leaks)
		return;
	for (i = 0; i < st->n; i++) {
		ContractEntry* e = &st->entries[i];

		if (e->active && e->obligation && !e->released) {
			error_at(c, e->symbol->span, "owned value '%s' never released or retained",
				 e->symbol->name ? e->symbol->name : "");
			e->obligation = 0;
		}
	}
}

static void
contract_forget_all(ContractState* st) {
	int i;

	for (i = 0; i < st->n; i++)
		st->entries[i].active = 0;
}

static Node*
contract_uncast(Node* n) {
	while (n && n->kind == NdCast)
		n = n->a;
	return n;
}

static Symbol*
contract_name(Node* n) {
	n = contract_uncast(n);
	return n && n->kind == NdName ? n->symbol : NULL;
}

static void
contract_forget_expr(ContractState* st, Node* n) {
	ContractEntry* e;
	int i;

	if (n == NULL)
		return;
	n = contract_uncast(n);
	if (n->kind == NdName) {
		e = contract_find(st, n->symbol);
		if (e)
			e->active = 0;
	} else if (n->kind == NdCond) {
		contract_forget_expr(st, n->b);
		contract_forget_expr(st, n->c);
	} else if (n->kind == NdComma)
		contract_forget_expr(st, n->b);
	else if (n->kind == NdAddr || n->kind == NdSubrange ||
		 (n->kind == NdDot && n->is_synth && n->s && strcmp(n->s, "ptr") == 0))
		contract_forget_expr(st, n->a);
	else if (n->kind == NdTupleLit)
		for (i = 0; i < n->children_len; i++)
			contract_forget_expr(st, n->children[i]);
}

static Type*
contract_call_type(Node* call) {
	Type* t;

	if (call == NULL || call->kind != NdCall || call->a == NULL)
		return NULL;
	t = call->a->symbol ? call->a->symbol->type : call->a->type;
	if (t && is_ptr(t))
		t = t->base;
	return t && is_func(t) ? t : NULL;
}

static int
contract_call_named(Node* call, const char* name) {
	return call && call->kind == NdCall && call->a && call->a->kind == NdName &&
	       call->a->s && strcmp(call->a->s, name) == 0;
}

static int
contract_provided(Node* n) {
	Type* ft;

	n = contract_uncast(n);
	if (n == NULL || n->kind != NdCall)
		return 0;
	if (contract_call_named(n, "__modc_alloc") ||
	    contract_call_named(n, "__modc_alloc_slice") ||
	    contract_call_named(n, "alloc") || contract_call_named(n, "__modc_cstr"))
		return 1;
	if (n->a && n->a->symbol && n->a->symbol->provides)
		return 1;
	ft = contract_call_type(n);
	return ft && ft->provides;
}

static int
contract_stack_address(Node* n) {
	n = contract_uncast(n);
	if (n == NULL)
		return 0;
	if (n->kind == NdAddr)
		n = n->a;
	else if (!n->type || !is_array(n->type))
		return 0;
	while (n && (n->kind == NdDot || n->kind == NdIndex))
		n = n->a;
	return n && n->kind == NdName && n->symbol &&
	       (n->symbol->storage == StLocal || n->symbol->storage == StParam);
}

static void contract_walk(Compiler* c, ContractState* st, Node* n);

static void
contract_walk_init(Compiler* c, ContractState* st, Initializer* init) {
	int i;

	if (init == NULL)
		return;
	contract_walk(c, st, init->expr);
	for (i = 0; i < init->items_len; i++)
		contract_walk_init(c, st, &init->items[i]);
}

static void
contract_forget_init(ContractState* st, Initializer* init) {
	int i;

	if (init == NULL)
		return;
	contract_forget_expr(st, init->expr);
	for (i = 0; i < init->items_len; i++)
		contract_forget_init(st, &init->items[i]);
}

static void
contract_walk_call(Compiler* c, ContractState* st, Node* n) {
	ContractEntry* e;
	Type* ft;
	Node* arg;
	int i, release, retains;

	ft = contract_call_type(n);
	for (i = 0; i < n->children_len; i++) {
		arg = n->children[i];
		contract_walk(c, st, arg);
	}
	for (i = 0; i < n->children_len; i++) {
		arg = n->children[i];
		e = contract_find(st, contract_name(arg));
		if (!e && i == 0 && contract_call_named(n, "__modc_release") &&
		    arg && arg->kind == NdAddr)
			e = contract_find(st, contract_name(arg->a));
		release = ft && i < ft->params_len && ft->param_releases ?
				  ft->param_releases[i] : ReleaseNone;
		retains = ft && i < ft->params_len && ft->param_retains &&
			  ft->param_retains[i];
		if (i == 0 && contract_call_named(n, "__modc_release"))
			release = ReleaseAlways;
		if (release == ReleaseMaybe) {
			if ((e && e->active && e->owned) || contract_provided(arg))
				error_at(c, arg->span,
					 "cannot pass an owned value to [[releases?]]; it may not be released");
			if (contract_stack_address(arg))
				error_at(c, arg->span,
					 "cannot pass a stack address to [[releases?]]");
		}
		if (release != ReleaseNone && e && e->active && e->deferred_depth)
			error_at(c, arg->span,
				 "cannot release a value scheduled for release by defer");
		if (retains && contract_stack_address(arg)) {
			const char* pname = ft->param_names && ft->param_names[i] ?
						    ft->param_names[i] : "";
			const char* fname = n->a && n->a->symbol && n->a->symbol->name ?
						    n->a->symbol->name : "";

			if (pname[0])
				error_at(c, arg->span,
					 "passing stack address to [[retains]] parameter '%s' of '%s'",
					 pname, fname);
			else
				error_at(c, arg->span,
					 "passing stack address to [[retains]] parameter of '%s'", fname);
		}
		if (release != ReleaseNone) {
			if (e && e->active)
				e->released = 1;
		} else {
			/* Retained or unannotated destinations leave local checking. */
			contract_forget_expr(st, arg);
		}
	}
}

static void
contract_walk(Compiler* c, ContractState* st, Node* n) {
	ContractState branch;
	ContractEntry* e;
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdSizeof || n->kind == NdSizeofT)
		return;
	if (n->kind == NdName) {
		e = contract_find(st, n->symbol);
		if (e && e->active && e->released)
			error_at(c, n->span, "use of released value '%s'",
				 n->symbol && n->symbol->name ? n->symbol->name : "");
		return;
	}
	if (n->kind == NdCall) {
		contract_walk_call(c, st, n);
		return;
	}
	if (n->kind == NdDecl) {
		contract_walk_init(c, st, n->init);
		if (n->symbol && n->init && n->init->expr &&
		    n->symbol->type && (is_ptr(n->symbol->type) || is_ranged(n->symbol->type)) &&
		    contract_provided(n->init->expr))
			contract_bind(st, n->symbol, 1, 1);
		else
			contract_forget_init(st, n->init);
		contract_walk(c, st, n->a);
		return;
	}
	if (n->kind == NdAssign) {
		contract_walk(c, st, n->b);
		if (n->a && (n->a->kind != NdName || n->op != PnEq))
			contract_walk(c, st, n->a);
		contract_forget_expr(st, n->b);
		e = contract_find(st, contract_name(n->a));
		if (e)
			e->active = 0;
		return;
	}
	if (n->kind == NdReturn) {
		contract_walk(c, st, n->a);
		e = contract_find(st, contract_name(n->a));
		if (e && e->active && e->deferred_depth)
			error_at(c, n->a->span,
				 "value '%s' is invalidated by a defer in this block and cannot escape",
				 e->symbol->name);
		contract_forget_expr(st, n->a);
		contract_report_leaks(c, st);
		contract_forget_all(st);
		return;
	}
	if (n->kind == NdDefer) {
		branch = contract_copy(st);
		contract_walk(c, &branch, n->a);
		for (i = 0; i < st->n && i < branch.n; i++) {
			if (!branch.entries[i].active)
				st->entries[i].active = 0;
			else if (branch.entries[i].released && !st->entries[i].released) {
				st->entries[i].obligation = 0;
				st->entries[i].deferred_depth = st->depth;
			}
		}
		free(branch.entries);
		return;
	}
	if (n->kind == NdBlock) {
		st->depth++;
		for (i = 0; i < n->children_len; i++)
			contract_walk(c, st, n->children[i]);
		for (i = 0; i < st->n; i++) {
			e = &st->entries[i];
			if (e->active && e->deferred_depth == st->depth) {
				e->deferred_depth = 0;
				e->released = 1;
			}
		}
		st->depth--;
		return;
	}
	if (n->kind == NdIf) {
		contract_walk(c, st, n->a);
		branch = contract_copy(st);
		contract_walk(c, &branch, n->b);
		free(branch.entries);
		branch = contract_copy(st);
		contract_walk(c, &branch, n->c);
		free(branch.entries);
		contract_forget_all(st);
		return;
	}
	if (n->kind == NdCond ||
	    (n->kind == NdBin && (n->op == PnAmpAmp || n->op == PnPipePipe))) {
		contract_walk(c, st, n->a);
		branch = contract_copy(st);
		contract_walk(c, &branch, n->b);
		free(branch.entries);
		if (n->kind == NdCond) {
			branch = contract_copy(st);
			contract_walk(c, &branch, n->c);
			free(branch.entries);
		}
		contract_forget_all(st);
		return;
	}
	if (n->kind == NdWhile || n->kind == NdDo ||
	    n->kind == NdFor || n->kind == NdSwitch) {
		branch = contract_copy(st);
		contract_walk(c, &branch, n->a);
		contract_walk(c, &branch, n->b);
		contract_walk(c, &branch, n->c);
		for (i = 0; i < n->children_len; i++)
			contract_walk(c, &branch, n->children[i]);
		free(branch.entries);
		contract_forget_all(st);
		return;
	}
	if (n->kind == NdBreak || n->kind == NdContinue || n->kind == NdGoto) {
		contract_forget_all(st);
		return;
	}
	contract_walk(c, st, n->a);
	contract_walk(c, st, n->b);
	contract_walk(c, st, n->c);
	for (i = 0; i < n->children_len; i++)
		contract_walk(c, st, n->children[i]);
	contract_walk_init(c, st, n->init);
}

static void
check_contracts(Compiler* c) {
	ContractState st;
	Node* fn;
	Symbol* s;
	Type* ft;
	int i, j;

	for (i = 0; i < c->unit.funcs_len; i++) {
		fn = c->unit.funcs[i];
		if (!fn || fn->kind != NdFunc || !fn->a || !fn->symbol ||
		    !user_source(c, fn->span))
			continue;
		memset(&st, 0, sizeof(st));
		st.report_leaks = 1;
		ft = fn->symbol->type;
		if (ft && is_func(ft)) {
			for (s = fn->symbol->params; s; s = s->param_next) {
				for (j = 0; j < ft->params_len; j++) {
					if (!ft->param_names || !ft->param_names[j] || !s->name ||
					    strcmp(ft->param_names[j], s->name) != 0)
						continue;
					if ((ft->param_releases && ft->param_releases[j]) ||
					    (ft->param_retains && ft->param_retains[j]))
						contract_bind(&st, s,
							(ft->param_releases &&
							 ft->param_releases[j] == ReleaseAlways) ||
							(ft->param_retains && ft->param_retains[j]), 0);
					break;
				}
			}
		}
		contract_walk(c, &st, fn->a);
		contract_report_leaks(c, &st);
		free(st.entries);
	}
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
	check_contracts(c);
}
