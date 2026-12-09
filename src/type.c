/*
 * Types, conversions, constant folding, and type_expr.
 *
 * Compilation pipeline: lex → pp → parse → [type check] → emit → QBE
 * (type_expr also runs during parse; type_check_unit lives in check.c.)
 *
 * Owns the Compiler type pool (type_list). Symbols are in symbol.c;
 * post-parse analyses are in check.c.
 */
#include "ast.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Multiply len * elem into *out; 1 if the product would not fit in int. */
static int
size_mul_overflow(int64_t len, int elem, int* out) {
	if (out == NULL)
		return 1;
	if (len < 0 || elem < 0) {
		*out = 0;
		return 1;
	}
	if (len > 0 && elem > 0 && len > (int64_t)INT_MAX / elem)
		return 1;
	*out = (int)(len * (int64_t)elem);
	return 0;
}

/* Add a + b into *out; 1 on signed int overflow. */
static int
size_add_overflow(int a, int b, int* out) {
	if (out == NULL)
		return 1;
	if (b > 0 && a > INT_MAX - b)
		return 1;
	if (b < 0 && a < INT_MIN - b)
		return 1;
	*out = a + b;
	return 0;
}

static void
type_size_overflow(Compiler* c, Type* t) {
	Span sp = {0};

	if (t && t->tag)
		error_at(c, sp, "type size of '%s' overflows", t->tag);
	else
		error_at(c, sp, "type size overflows");
}

// Allocate a primitive Type with fixed size/align/signedness.
static Type*
mkprim(Compiler* c, int kind, int size, int align, int is_unsigned) {
	Type* t;

	t = type_new(c, kind);
	t->size = size;
	t->align = align;
	t->is_unsigned = is_unsigned;
	return t;
}

// Wire up the standard primitive types on Compiler (void, integers, floats, bool, void*).
// Clears type_list / intern tabs first so repeated init (e.g. compile_graph after reset)
// does not leave duplicate builtins or stale hash entries.
void type_init(Compiler* c) {
	c->types.type_list = NULL;
	free(c->types.ranged_tab);
	c->types.ranged_tab = NULL;
	c->types.ranged_tab_cap = 0;
	c->types.ranged_len = 0;
	free(c->types.tuple_tab);
	c->types.tuple_tab = NULL;
	c->types.tuple_tab_cap = 0;
	c->types.tuple_len = 0;
	c->types.type_void = mkprim(c, TyVoid, 0, 1, 0);
	c->types.type_char = mkprim(c, TyChar, 1, 1, 1); /* %C: char is unsigned 8-bit */
	c->types.type_uchar = mkprim(c, TyUChar, 1, 1, 1);
	c->types.type_short = mkprim(c, TyShort, 2, 2, 0);
	c->types.type_ushort = mkprim(c, TyUShort, 2, 2, 1);
	c->types.type_int = mkprim(c, TyInt, 4, 4, 0);
	c->types.type_uint = mkprim(c, TyUInt, 4, 4, 1);
	/* Host ABI long: LLP64 (Windows) is 4; else host sizeof(long). */
	if (c->opt.target == TargetWindows) {
		c->types.type_long = mkprim(c, TyLong, 4, 4, 0);
		c->types.type_ulong = mkprim(c, TyULong, 4, 4, 1);
	} else {
		c->types.type_long = mkprim(c, TyLong, (int)sizeof(long), (int)sizeof(long), 0);
		c->types.type_ulong = mkprim(c, TyULong, (int)sizeof(unsigned long),
				    (int)sizeof(unsigned long), 1);
	}
	/* Fixed 64-bit for int64_t and dialect literal suffixes l/ul. */
	c->types.type_llong = mkprim(c, TyLLong, 8, 8, 0);
	c->types.type_ullong = mkprim(c, TyULLong, 8, 8, 1);
	c->types.type_float = mkprim(c, TyFloat, 4, 4, 0);
	c->types.type_double = mkprim(c, TyDouble, 8, 8, 0);
	c->types.type_bool = mkprim(c, TyBool, 1, 1, 0);
	c->types.type_void_ptr = type_ptr(c, c->types.type_void);
	/* Builtin Pool: { char *base; size_t cap; size_t off } — matches crash __modc_pool. */
	{
		Type* t;
		Field *base, *cap, *off;
		Symbol* s;
		Span sp = {0};

		t = type_new(c, TyStruct);
		t->tag = xstrdup("Pool");
		t->complete = 1;
		base = xmalloc(sizeof(*base));
		memset(base, 0, sizeof(*base));
		base->name = xstrdup("base");
		base->type = type_ptr(c, c->types.type_char);
		cap = xmalloc(sizeof(*cap));
		memset(cap, 0, sizeof(*cap));
		cap->name = xstrdup("cap");
		cap->type = c->types.type_ullong;
		off = xmalloc(sizeof(*off));
		memset(off, 0, sizeof(*off));
		off->name = xstrdup("off");
		off->type = c->types.type_ullong;
		base->next = cap;
		cap->next = off;
		t->fields = base;
		type_layout(c, t);
		c->types.type_pool = t;
		/* Always-visible builtin typedef — not owned by any package (home ""). */
		s = symbol_define(c, "Pool", SkTypedef, t, StTypedef, sp);
		if (s) {
			s->header = 0;
			free(s->home);
			s->home = xstrdup("");
		}
	}
	/* Poison: complete/laid out so size/align queries are safe during recovery. */
	c->types.type_error = mkprim(c, TyError, 0, 1, 0);
	c->types.type_error->complete = 1;
	c->types.type_error->laid_out = 1;
}

// Allocate a Type on the Compiler pool; nodes are never freed so Type* stays stable.
Type* type_new(Compiler* c, int kind) {
	Type* t;

	t = xmalloc(sizeof(*t));
	memset(t, 0, sizeof(*t));
	t->kind = kind;
	t->len = -1;
	t->next = c->types.type_list;
	c->types.type_list = t;
	return t;
}

/* Structural hash aligned with type_eq (char≡uchar; nominal aggregates by identity). */
static unsigned
type_hash(Type* t) {
	unsigned h;
	Field* f;
	int i;

	if (t == NULL)
		return 0;
	if (t->kind == TyChar || t->kind == TyUChar)
		return 0xC4A5u; /* char ≡ uchar */
	h = (unsigned)t->kind * 0x9e3779b9u;
	switch (t->kind) {
	case TyPtr:
		return h ^ type_hash(t->base);
	case TyArray:
		h ^= type_hash(t->base);
		if (t->len >= 0)
			h ^= (unsigned)t->len * 0x85ebca6bu;
		return h;
	case TyFunc:
		h ^= type_hash(t->base);
		h ^= (unsigned)t->params_len * 0x1000193u;
		h ^= (unsigned)t->is_varargs;
		for (i = 0; i < t->params_len; i++)
			h = h * 0x1000193u ^ type_hash(t->params[i]);
		return h;
	case TyStruct:
	case TyUnion:
	case TyEnum:
		if (t->is_ranged) {
			h ^= 0x524E4745u; /* 'RNGE' */
			h ^= (unsigned)t->is_readonly;
			h ^= (unsigned)t->is_poly << 1;
			return h ^ type_hash(t->base);
		}
		if (t->is_tuple) {
			h ^= 0x5455504Cu; /* 'TUPL' */
			for (f = t->fields; f; f = f->next) {
				h = h * 0x1000193u ^ type_hash(f->type);
				h ^= (unsigned)(f->provides ? 1 : 0);
			}
			return h;
		}
		return h ^ (unsigned)(uintptr_t)t;
	default:
		return h;
	}
}

static unsigned
ranged_key_hash(Type* elem, int readonly, int poly) {
	unsigned h;

	h = type_hash(elem) ^ 0x524E4745u;
	h ^= (unsigned)(readonly ? 1 : 0);
	h ^= (unsigned)(poly ? 1 : 0) << 1;
	return h;
}

static unsigned
tuple_key_hash(Type** elts, const char* provides, int n) {
	unsigned h;
	int i;

	h = 0x5455504Cu;
	for (i = 0; i < n; i++) {
		h = h * 0x1000193u ^ type_hash(elts[i]);
		h ^= (unsigned)(provides && provides[i] ? 1 : 0);
	}
	return h;
}

static void
ranged_tab_rebuild(Compiler* c, int cap) {
	Type *t, **tab;
	unsigned i;

	tab = xmalloc((size_t)cap * sizeof(Type*));
	memset(tab, 0, (size_t)cap * sizeof(Type*));
	for (t = c->types.type_list; t; t = t->next) {
		if (!t->is_ranged)
			continue;
		i = ranged_key_hash(t->base, t->is_readonly, t->is_poly) & (unsigned)(cap - 1);
		t->hash_next = tab[i];
		tab[i] = t;
	}
	free(c->types.ranged_tab);
	c->types.ranged_tab = tab;
	c->types.ranged_tab_cap = cap;
}

static void
tuple_tab_rebuild(Compiler* c, int cap) {
	Type *t, **tab;
	unsigned i;

	tab = xmalloc((size_t)cap * sizeof(Type*));
	memset(tab, 0, (size_t)cap * sizeof(Type*));
	for (t = c->types.type_list; t; t = t->next) {
		if (!t->is_tuple)
			continue;
		i = type_hash(t) & (unsigned)(cap - 1);
		t->hash_next = tab[i];
		tab[i] = t;
	}
	free(c->types.tuple_tab);
	c->types.tuple_tab = tab;
	c->types.tuple_tab_cap = cap;
}

static void
ranged_tab_add(Compiler* c, Type* t) {
	unsigned i;

	c->types.ranged_len++;
	if (c->types.ranged_tab_cap == 0 ||
	    c->types.ranged_len * 2 >= c->types.ranged_tab_cap) {
		ranged_tab_rebuild(c, c->types.ranged_tab_cap ? c->types.ranged_tab_cap * 2 : 64);
		return;
	}
	i = ranged_key_hash(t->base, t->is_readonly, t->is_poly) &
	    (unsigned)(c->types.ranged_tab_cap - 1);
	t->hash_next = c->types.ranged_tab[i];
	c->types.ranged_tab[i] = t;
}

static void
tuple_tab_add(Compiler* c, Type* t) {
	unsigned i;

	c->types.tuple_len++;
	if (c->types.tuple_tab_cap == 0 ||
	    c->types.tuple_len * 2 >= c->types.tuple_tab_cap) {
		tuple_tab_rebuild(c, c->types.tuple_tab_cap ? c->types.tuple_tab_cap * 2 : 64);
		return;
	}
	i = type_hash(t) & (unsigned)(c->types.tuple_tab_cap - 1);
	t->hash_next = c->types.tuple_tab[i];
	c->types.tuple_tab[i] = t;
}

void
type_intern_add(Compiler* c, Type* t) {
	if (t == NULL)
		return;
	if (t->is_ranged)
		ranged_tab_add(c, t);
	else if (t->is_tuple)
		tuple_tab_add(c, t);
}

// Fresh pointer type with host pointer size; equality is structural via type_eq.
Type* type_ptr(Compiler* c, Type* base) {
	Type* t;

	t = type_new(c, TyPtr);
	t->base = base;
	t->size = 8;
	t->align = 8;
	t->complete = 1;
	t->laid_out = 1;
	return t;
}

/*
 * Apply object-level const / const? to a non-pointer type. Arrays are exclusive
 * (mutate in place). Shared primitives get a fresh copy so type_int stays clean.
 * Struct/union/enum/func are unchanged (caller must clear pending quals).
 */
Type* type_with_object_const(Compiler* c, Type* t, int readonly, int poly) {
	Type* q;

	if (t == NULL || (!readonly && !poly))
		return t;
	if (is_array(t)) {
		if (readonly)
			t->is_readonly = 1;
		if (poly)
			t->is_poly = 1;
		return t;
	}
	switch (t->kind) {
	case TyChar:
	case TyUChar:
	case TyShort:
	case TyUShort:
	case TyInt:
	case TyUInt:
	case TyLong:
	case TyULong:
	case TyLLong:
	case TyULLong:
	case TyFloat:
	case TyDouble:
	case TyBool:
		q = type_new(c, t->kind);
		q->size = t->size;
		q->align = t->align;
		q->is_unsigned = t->is_unsigned;
		q->complete = 1;
		q->laid_out = 1;
		q->is_readonly = readonly;
		q->is_poly = poly;
		return q;
	default:
		return t;
	}
}

// Fixed-length array; size is known when len and the element layout are complete.
Type* type_array(Compiler* c, Type* base, int64_t len) {
	Type* t;
	int sz;

	t = type_new(c, TyArray);
	t->base = base;
	t->len = len;
	if (len >= 0 && base && base->size > 0) {
		if (size_mul_overflow(len, base->size, &sz)) {
			type_size_overflow(c, t);
			t->size = 1;
		} else
			t->size = sz;
		t->align = base->align > 0 ? base->align : 1;
		t->complete = 1;
		t->laid_out = 1;
	}
	return t;
}

// Function type with return type, parameter list, and optional varargs.
Type* type_func(Compiler* c, Type* ret, Type** params, int n, int va) {
	Type* t;
	int i;

	t = type_new(c, TyFunc);
	t->base = ret;
	t->params_len = n;
	t->is_varargs = va;
	t->size = 8;
	t->align = 8;
	t->complete = 1;
	t->laid_out = 1;
	if (n > 0) {
		t->params = xmalloc(n * sizeof(Type*));
		t->param_names = xmalloc(n * sizeof(char*));
		t->param_array = xmalloc(n);
		t->param_fixed_len = xmalloc(n * sizeof(int64_t));
		t->param_maybe_unused = xmalloc(n);
		t->param_retains = xmalloc(n);
		t->param_releases = xmalloc(n);
		for (i = 0; i < n; i++) {
			t->params[i] = params[i];
			t->param_names[i] = NULL;
			t->param_array[i] = 0;
			t->param_fixed_len[i] = -1;
			t->param_maybe_unused[i] = 0;
			t->param_retains[i] = 0;
			t->param_releases[i] = 0;
		}
	}
	return t;
}

// Named or anonymous struct/union/enum; registers a non-empty tag in the symbol table.
// storage StStatic marks the tag (and type) package-private.
Type* type_struct(Compiler* c, int kind, char* tag, Span sp, int storage) {
	Type* t;
	Symbol* s;

	if (tag && tag[0]) {
		s = symbol_lookup_tag(c, tag);
		if (s && s->type && (s->type->kind == TyStruct || s->type->kind == TyUnion || s->type->kind == TyEnum)) {
			if (storage == StStatic) {
				s->storage = StStatic;
				s->type->pkg_private = 1;
			}
			return s->type;
		}
	}
	t = type_new(c, kind);
	t->tag = tag ? xstrdup(tag) : NULL;
	t->align = 1;
	if (storage == StStatic)
		t->pkg_private = 1;
	if (tag && tag[0])
		symbol_define(c, tag, SkTag, t, storage == StStatic ? StStatic : StNone, sp);
	return t;
}

// Interned {ptr,len,cap} struct for T[..]; one ranged Type per element type.
// len is the initialized window; cap is addressable elements from ptr (len <= cap).
// Views (literals, subranges, T[N]→T[..]) set len == cap. Spare room is not inherited.
// readonly: const T[..] — element/string const (rebind header OK; no element stores).
// poly: const? T[..] — call-site binds constness; body treats as const.
Type* type_ranged_full(Compiler* c, Type* elem, int readonly, int poly) {
	Type* t;
	Field *ptr, *len, *cap;
	unsigned i;
	static int next;

	if (elem == NULL)
		elem = c->types.type_void;
	readonly = readonly ? 1 : 0;
	poly = poly ? 1 : 0;
	if (c->types.ranged_tab_cap) {
		i = ranged_key_hash(elem, readonly, poly) &
		    (unsigned)(c->types.ranged_tab_cap - 1);
		for (t = c->types.ranged_tab[i]; t; t = t->hash_next)
			if (t->is_readonly == readonly && t->is_poly == poly &&
			    type_eq(t->base, elem))
				return t;
	}
	t = type_new(c, TyStruct);
	t->is_ranged = 1;
	t->is_readonly = readonly;
	t->is_poly = poly;
	t->base = elem;
	t->tag = xmalloc(32);
	snprintf(t->tag, 32, "__Ranged%d", next++);
	ptr = xmalloc(sizeof(*ptr));
	memset(ptr, 0, sizeof(*ptr));
	ptr->name = xstrdup("ptr");
	ptr->type = type_ptr(c, elem);
	if (readonly || poly)
		ptr->type->is_readonly = 1;
	len = xmalloc(sizeof(*len));
	memset(len, 0, sizeof(*len));
	len->name = xstrdup("len");
	len->type = c->types.type_ullong; /* size_t */
	cap = xmalloc(sizeof(*cap));
	memset(cap, 0, sizeof(*cap));
	cap->name = xstrdup("cap");
	cap->type = c->types.type_ullong; /* size_t */
	ptr->next = len;
	len->next = cap;
	t->fields = ptr;
	type_layout(c, t);
	ranged_tab_add(c, t);
	return t;
}

static Type*
type_ranged_qual(Compiler* c, Type* elem, int readonly) {
	return type_ranged_full(c, elem, readonly, 0);
}

static Type*
type_ranged(Compiler* c, Type* elem) {
	return type_ranged_full(c, elem, 0, 0);
}

// True when t is a tuple with these element types and [[provides]] flags.
static int
tuple_matches(Type* t, Type** elts, const char* provides, int n) {
	Field* f;
	int i;

	if (t == NULL || !t->is_tuple)
		return 0;
	for (f = t->fields, i = 0; i < n; i++, f = f ? f->next : NULL) {
		if (f == NULL || !type_eq(f->type, elts[i]))
			return 0;
		if (!!f->provides != !!(provides && provides[i]))
			return 0;
	}
	return f == NULL;
}

// Interned multi-return struct so tuple types share one node for diagnostics.
Type* type_tuple_full(Compiler* c, Type** elts, const char* provides, int n) {
	Type* t;
	Field *f, **tail;
	char fname[16];
	int i;
	unsigned hi;
	static int nextid;

	if (n <= 0)
		return type_struct(c, TyStruct, NULL, (Span){0}, StNone);
	if (c->types.tuple_tab_cap) {
		hi = tuple_key_hash(elts, provides, n) & (unsigned)(c->types.tuple_tab_cap - 1);
		for (t = c->types.tuple_tab[hi]; t; t = t->hash_next)
			if (tuple_matches(t, elts, provides, n))
				return t;
	}
	t = type_new(c, TyStruct);
	t->is_tuple = 1;
	t->tag = xmalloc(32);
	snprintf(t->tag, 32, "__Tuple%d", nextid++);
	tail = &t->fields;
	for (i = 0; i < n; i++) {
		f = xmalloc(sizeof(*f));
		memset(f, 0, sizeof(*f));
		snprintf(fname, sizeof(fname), "f%d", i);
		f->name = xstrdup(fname);
		f->type = elts[i];
		f->provides = provides && provides[i] ? 1 : 0;
		*tail = f;
		tail = &f->next;
	}
	type_layout(c, t);
	tuple_tab_add(c, t);
	return t;
}

Type* type_tuple(Compiler* c, Type** elts, int n) {
	return type_tuple_full(c, elts, NULL, n);
}

// Round n up to the next multiple of alignment a.
static int
align_up(int n, int a) {
	if (a <= 1)
		return n;
	return (n + a - 1) / a * a;
}

// True when member m can participate in aggregate layout.
static int
member_layout_ready(Type* m) {
	if (m == NULL)
		return 0;
	while (m->kind == TyArray) {
		if (m->len < 0 || m->base == NULL)
			return 0;
		m = m->base;
	}
	if (m->kind == TyStruct || m->kind == TyUnion || m->kind == TyEnum)
		return m->complete;
	return 1;
}

// True when t's layout can be computed (no incomplete aggregate members).
static int
type_layout_ready(Type* t) {
	Field* f;

	if (t == NULL)
		return 0;
	if (t->kind == TyArray)
		return t->len >= 0 && member_layout_ready(t->base);
	if (t->kind != TyStruct && t->kind != TyUnion)
		return 1;
	/* Forward tags have no fields yet; ranged / bodies-in-progress have fields. */
	if (!t->complete && t->fields == NULL)
		return 0;
	for (f = t->fields; f; f = f->next) {
		if (!member_layout_ready(f->type))
			return 0;
	}
	return 1;
}

// Compute struct/union/array size, alignment, and field offsets once.
// Incomplete field types defer layout (cross-file embeds); call type_layout_pending later.
// Oversized arrays/aggregates that do not fit in int are diagnosed and laid out as size 1.
void type_layout(Compiler* c, Type* t) {
	Field* f;
	int off, al, maxal, sz, next;

	if (t == NULL || t->laid_out)
		return;
	if (t->kind == TyArray) {
		if (!type_layout_ready(t))
			return;
		type_layout(c, t->base);
		if (t->base == NULL || !t->base->laid_out)
			return;
		if (size_mul_overflow(t->len, type_size(c, t->base), &t->size)) {
			type_size_overflow(c, t);
			t->size = 1;
		}
		t->align = type_align(c, t->base);
		t->complete = 1;
		t->laid_out = 1;
		return;
	}
	if (t->kind != TyStruct && t->kind != TyUnion)
		return;
	if (!type_layout_ready(t))
		return;
	off = 0;
	maxal = 1;
	for (f = t->fields; f; f = f->next) {
		type_layout(c, f->type);
		if (f->type && !f->type->laid_out &&
		    (f->type->kind == TyStruct || f->type->kind == TyUnion || f->type->kind == TyArray))
			return;
		al = type_align(c, f->type);
		sz = type_size(c, f->type);
		if (al > maxal)
			maxal = al;
		if (t->kind == TyUnion) {
			f->offset = 0;
			if (sz > off)
				off = sz;
		} else {
			off = align_up(off, al);
			f->offset = off;
			if (size_add_overflow(off, sz, &next)) {
				type_size_overflow(c, t);
				t->size = 1;
				t->align = maxal > 0 ? maxal : 1;
				t->complete = 1;
				t->laid_out = 1;
				return;
			}
			off = next;
		}
	}
	if (maxal < 1)
		maxal = 1;
	t->align = maxal;
	t->size = align_up(off, maxal);
	if (t->size == 0)
		t->size = 1;
	t->complete = 1;
	t->laid_out = 1;
}

// After all package type bodies are known, finish deferred aggregate layouts.
void type_layout_pending(Compiler* c) {
	Type* t;
	int progress, guard;

	for (guard = 0; guard < 64; guard++) {
		progress = 0;
		for (t = c->types.type_list; t; t = t->next) {
			if (t->laid_out)
				continue;
			if (t->kind != TyStruct && t->kind != TyUnion && t->kind != TyArray)
				continue;
			type_layout(c, t);
			if (t->laid_out)
				progress = 1;
		}
		if (!progress)
			break;
	}
}

// Byte size of t, running layout first when the type is still incomplete.
int type_size(Compiler* c, Type* t) {
	int sz;

	if (t == NULL)
		return 0;
	if (!t->laid_out)
		type_layout(c, t);
	if (t->kind == TyArray && t->size == 0 && t->len >= 0 && t->base) {
		if (size_mul_overflow(t->len, type_size(c, t->base), &sz)) {
			type_size_overflow(c, t);
			return 1;
		}
		return sz;
	}
	return t->size;
}

/* sizeof requires a complete object type; diagnose incomplete aggregates. */
static void
check_sizeof_complete(Compiler* c, Span sp, Type* t) {
	if (!user_source(c, sp) || t == NULL || is_error(t))
		return;
	if (!t->laid_out)
		type_layout(c, t);
	if (t->kind == TyVoid) {
		error_at(c, sp, "invalid application of sizeof to void");
		return;
	}
	if ((t->kind == TyStruct || t->kind == TyUnion) && (!t->complete || !t->laid_out)) {
		error_at(c, sp, "sizeof of incomplete type %s", type_name(t));
		return;
	}
	if (t->kind == TyArray && (t->len < 0 || !t->laid_out))
		error_at(c, sp, "sizeof of incomplete array type");
}

// Alignment of t, running layout first when needed.
int type_align(Compiler* c, Type* t) {
	if (t == NULL)
		return 1;
	if (!t->laid_out)
		type_layout(c, t);
	return t->align > 0 ? t->align : 1;
}

// Integer kinds including bool and enum.
int is_int(Type* t) {
	if (t == NULL)
		return 0;
	switch (t->kind) {
	case TyChar:
	case TyUChar:
	case TyShort:
	case TyUShort:
	case TyInt:
	case TyUInt:
	case TyLong:
	case TyULong:
	case TyLLong:
	case TyULLong:
	case TyBool:
	case TyEnum:
		return 1;
	default:
		return 0;
	}
}

int is_error(Type* t) {
	return t && t->kind == TyError;
}

/* Mark n as poison-typed so later type_expr checks stay quiet. */
static Node*
type_poison(Compiler* c, Node* n) {
	if (n)
		n->type = c->types.type_error;
	return n;
}

// True if t is an integer or floating-point type.
static int
is_arith(Type* t) {
	return is_int(t) || (t && (t->kind == TyFloat || t->kind == TyDouble));
}

// Scalar in the C sense: arithmetic or pointer.
int is_scalar(Type* t) {
	return is_arith(t) || is_ptr(t);
}

// True if t is a pointer type.
int is_ptr(Type* t) {
	return t && t->kind == TyPtr;
}

// True if t is a function type.
int is_func(Type* t) {
	return t && t->kind == TyFunc;
}

// True if t is an array type.
int is_array(Type* t) {
	return t && t->kind == TyArray;
}

// True if t is a struct or union.
int is_aggr(Type* t) {
	return t && (t->kind == TyStruct || t->kind == TyUnion);
}

// Interned {ptr,len} ranged-array struct.
int is_ranged(Type* t) {
	return t && t->is_ranged;
}

// Interned multi-return tuple struct.
int is_tuple(Type* t) {
	return t && t->is_tuple;
}

// Signed integer kinds; excludes char and all unsigned variants.
static int
is_signed_int(Type* t) {
	if (t == NULL || t->is_unsigned)
		return 0;
	switch (t->kind) {
	case TyShort:
	case TyInt:
	case TyLong:
	case TyLLong:
	case TyBool:
	case TyEnum:
		return 1;
	default:
		return 0;
	}
}

// Array→pointer and function→pointer decay; other types are unchanged.
Type* decay(Compiler* c, Type* t) {
	Type* p;

	if (t == NULL || is_error(t))
		return t;
	if (t->kind == TyArray) {
		p = type_ptr(c, t->base);
		if (t->is_readonly)
			p->is_readonly = 1;
		return p;
	}
	if (t->kind == TyFunc)
		return type_ptr(c, t);
	return t;
}

// Integer promotions and array/func decay used before usual_arith and comparisons.
Type* promote(Compiler* c, Type* t) {
	if (t == NULL)
		return c->types.type_int;
	if (is_error(t))
		return t;
	if (t->kind == TyFloat || t->kind == TyDouble)
		return t;
	if (t->kind == TyPtr || t->kind == TyArray || t->kind == TyFunc)
		return decay(c, t);
	/* Fixed-underlying enums promote like their integer type (headers). */
	if (t->kind == TyEnum)
		t = type_canon(t);
	if (t->kind == TyLLong || t->kind == TyULLong)
		return t;
	if (t->kind == TyLong || t->kind == TyULong)
		return t;
	if (t->kind == TyUInt && t->size >= 4)
		return t;
	return c->types.type_int;
}

/* Conversion rank for usual arithmetic (after integer promotions). */
static int
int_rank(Type* t) {
	if (t == NULL)
		return 0;
	switch (t->kind) {
	case TyInt:
	case TyUInt:
		return 1;
	case TyLong:
	case TyULong:
		return 2;
	case TyLLong:
	case TyULLong:
		return 3;
	default:
		return 0;
	}
}

static Type*
unsigned_of_signed(Compiler* c, Type* t) {
	if (t == NULL)
		return c->types.type_uint;
	switch (t->kind) {
	case TyLong:
		return c->types.type_ulong;
	case TyLLong:
		return c->types.type_ullong;
	default:
		return c->types.type_uint;
	}
}

// Common type for binary arithmetic after integer promotions on both operands.
// Follows C99 6.3.1.8 signed/unsigned rules (not a pure kind ladder).
static Type*
usual_arith(Compiler* c, Type* a, Type* b) {
	Type *sig, *uns;
	int ra, rb, rs, ru;

	if (is_error(a) || is_error(b))
		return c->types.type_error;
	a = promote(c, a);
	b = promote(c, b);
	if (a->kind == TyDouble || b->kind == TyDouble)
		return c->types.type_double;
	if (a->kind == TyFloat || b->kind == TyFloat)
		return c->types.type_float;
	if (!is_int(a) || !is_int(b))
		return c->types.type_int;
	if (a->kind == b->kind)
		return a;
	ra = int_rank(a);
	rb = int_rank(b);
	if (a->is_unsigned == b->is_unsigned)
		return ra >= rb ? a : b;
	sig = a->is_unsigned ? b : a;
	uns = a->is_unsigned ? a : b;
	rs = int_rank(sig);
	ru = int_rank(uns);
	if (ru >= rs)
		return uns;
	/* Signed has greater rank: use it if it holds every value of uns. */
	if (sig->size > uns->size)
		return sig;
	return unsigned_of_signed(c, sig);
}

// Structural type equality for ptr/array/func/ranged/tuple; nominal aggregates
// compare by identity; char/uchar equated.
int type_eq(Type* a, Type* b) {
	int i;

	if (a == b)
		return 1;
	if (a == NULL || b == NULL)
		return 0;
	/* Poison equals only itself — conversions treat it as a soft match separately. */
	if (a->kind == TyError || b->kind == TyError)
		return 0;
	/* char and unsigned char are the same type (%C char is unsigned) */
	if ((a->kind == TyChar || a->kind == TyUChar) && (b->kind == TyChar || b->kind == TyUChar))
		return 1;
	if (a->kind != b->kind)
		return 0;
	switch (a->kind) {
	case TyPtr:
		return type_eq(a->base, b->base);
	case TyArray:
		return type_eq(a->base, b->base) && (a->len < 0 || b->len < 0 || a->len == b->len);
	case TyFunc:
		if (!type_eq(a->base, b->base) || a->params_len != b->params_len || a->is_varargs != b->is_varargs)
			return 0;
		for (i = 0; i < a->params_len; i++)
			if (!type_eq(a->params[i], b->params[i]))
				return 0;
		return 1;
	case TyStruct:
	case TyUnion:
	case TyEnum:
		/* Ranged views and tuples are shapes, not nominal tags. */
		if (a->is_ranged || b->is_ranged) {
			if (!a->is_ranged || !b->is_ranged)
				return 0;
			return a->is_readonly == b->is_readonly && a->is_poly == b->is_poly &&
			       type_eq(a->base, b->base);
		}
		if (a->is_tuple || b->is_tuple) {
			Field *fa, *fb;

			if (!a->is_tuple || !b->is_tuple)
				return 0;
			for (fa = a->fields, fb = b->fields; fa && fb;
			     fa = fa->next, fb = fb->next)
				if (!!fa->provides != !!fb->provides ||
				    !type_eq(fa->type, fb->type))
					return 0;
			return fa == NULL && fb == NULL;
		}
		return a == b;
	default:
		return 1;
	}
}

/*
 * Like type_eq, but pointer / ranged / array const and const? (is_poly) must
 * match. Used for address-of overload selection (C++ [over.over] exactness).
 */
int type_eq_qual(Type* a, Type* b) {
	int i;

	if (a == b)
		return 1;
	if (a == NULL || b == NULL)
		return 0;
	if (a->kind == TyError || b->kind == TyError)
		return 0;
	if ((a->kind == TyChar || a->kind == TyUChar) && (b->kind == TyChar || b->kind == TyUChar))
		return a->is_readonly == b->is_readonly && a->is_poly == b->is_poly;
	if (a->kind != b->kind)
		return 0;
	switch (a->kind) {
	case TyPtr:
		return a->is_readonly == b->is_readonly && a->is_poly == b->is_poly &&
		       type_eq_qual(a->base, b->base);
	case TyArray:
		return a->is_readonly == b->is_readonly && a->is_poly == b->is_poly &&
		       type_eq_qual(a->base, b->base) &&
		       (a->len < 0 || b->len < 0 || a->len == b->len);
	case TyFunc:
		if (!type_eq_qual(a->base, b->base) || a->params_len != b->params_len ||
		    a->is_varargs != b->is_varargs)
			return 0;
		for (i = 0; i < a->params_len; i++)
			if (!type_eq_qual(a->params[i], b->params[i]))
				return 0;
		return 1;
	case TyStruct:
	case TyUnion:
	case TyEnum:
		if (a->is_ranged || b->is_ranged) {
			if (!a->is_ranged || !b->is_ranged)
				return 0;
			return a->is_readonly == b->is_readonly && a->is_poly == b->is_poly &&
			       type_eq_qual(a->base, b->base);
		}
		if (a->is_tuple || b->is_tuple) {
			Field *fa, *fb;

			if (!a->is_tuple || !b->is_tuple)
				return 0;
			for (fa = a->fields, fb = b->fields; fa && fb;
			     fa = fa->next, fb = fb->next)
				if (!!fa->provides != !!fb->provides ||
				    !type_eq_qual(fa->type, fb->type))
					return 0;
			return fa == NULL && fb == NULL;
		}
		return a == b;
	default:
		return 1;
	}
}

// True when sp is in user code (unit files or main input), not header-only.
int user_source(Compiler* c, Span sp) {
	int i;

	if (c == NULL || sp.file == NULL)
		return 1;
	if (c->unit.unit_files_len > 0) {
		for (i = 0; i < c->unit.unit_files_len; i++)
			if (c->unit.unit_files[i] && strcmp(sp.file, c->unit.unit_files[i]) == 0)
				return 1;
		return 0;
	}
	if (c->paths.infile == NULL)
		return 1;
	return strcmp(sp.file, c->paths.infile) == 0;
}

Node* type_expr(Compiler* c, Node* n);

// Walk anonymous aggregate embeds; count inner matches and record the sole offset.
static void
count_anon_embed(Type* outer, Type* want, int base, int* count, int* off) {
	Field* f;

	if (outer == NULL || want == NULL || !is_aggr(outer))
		return;
	for (f = outer->fields; f; f = f->next) {
		if (f->name && f->name[0] != 0)
			continue;
		if (!is_aggr(f->type))
			continue;
		if (type_eq(f->type, want)) {
			(*count)++;
			*off = base + f->offset;
		}
		count_anon_embed(f->type, want, base + f->offset, count, off);
	}
}

// Locate a uniquely embedded inner type; 0 none, 1 ok, 2 ambiguous.
int anon_embed_offset(Type* outer, Type* inner, int* off) {
	int count, o;

	count = 0;
	o = 0;
	count_anon_embed(outer, inner, 0, &count, &o);
	if (count == 1) {
		if (off)
			*off = o;
		return 1;
	}
	if (count > 1)
		return 2;
	return 0;
}

// Walk anonymous embeds looking for ranged-array fields.
static void
count_anon_embed_ranged(Type* outer, Type** found, int base, int* count, int* off) {
	Field* f;

	if (outer == NULL || !is_aggr(outer))
		return;
	for (f = outer->fields; f; f = f->next) {
		if (f->name && f->name[0] != 0)
			continue;
		if (!is_aggr(f->type))
			continue;
		if (is_ranged(f->type)) {
			(*count)++;
			if (found)
				*found = f->type;
			if (off)
				*off = base + f->offset;
		}
		count_anon_embed_ranged(f->type, found, base + f->offset, count, off);
	}
}

// Find the sole anonymous ranged embed; same 0/1/2 tri-state as anon_embed_offset.
int anon_embed_unique_ranged(Type* outer, Type** ranged, int* off) {
	int count, o;
	Type* r;

	count = 0;
	o = 0;
	r = NULL;
	count_anon_embed_ranged(outer, &r, 0, &count, &o);
	if (count == 1) {
		if (ranged)
			*ranged = r;
		if (off)
			*off = o;
		return 1;
	}
	if (count > 1)
		return 2;
	return 0;
}

int
is_null_expr(Node* n);

// Reject null pointer literals projected into a ranged slice type.
static void
check_embed_ranged_null(Compiler* c, Span sp, Node* x) {
	Type* t;

	if (!user_source(c, sp) || x == NULL || x->type == NULL)
		return;
	t = decay(c, x->type);
	if (is_ptr(t) && is_null_expr(x))
		error_at(c, sp, "cannot use null pointer to %s",
			 type_name(t->base));
}

// True if t is a pointer to void.
static int
is_void_ptr(Type* t) {
	return is_ptr(t) && t->base && t->base->kind == TyVoid;
}

// Error in user code when arithmetic is done on void*.
static void
reject_void_ptr_arith(Compiler* c, Span sp, Type* t) {
	if (t && is_void_ptr(t) && user_source(c, sp))
		error_at(c, sp,
			 "`void *` arithmetic is not allowed in %%C user code (allowed in headers); cast to a typed pointer first");
}

// True if n is a null pointer constant (integer 0 or cast of 0 to a pointer).
int
is_null_expr(Node* n) {
	if (n == NULL)
		return 0;
	/* Float/double lits leave int_val at 0 — only integer 0 is an NPC. */
	if (n->kind == NdLit && n->int_val == 0 && n->type && is_int(n->type))
		return 1;
	if (n->kind == NdCast && n->type && is_ptr(n->type) && n->a &&
	    n->a->kind == NdLit && n->a->int_val == 0 && n->a->type && is_int(n->a->type))
		return 1;
	return 0;
}

// True if integer literal v fits in type t without truncation.
int
int_lit_fits_type(Type* t, int64_t v) {
	int64_t min, max;
	uint64_t umax;
	int bits;

	if (t == NULL || !is_int(t) || t->kind == TyEnum)
		return 0;
	if (t->size <= 0)
		return 0;
	bits = t->size * 8;
	if (t->is_unsigned) {
		if (v < 0)
			return 0;
		if (bits >= 64)
			return 1;
		umax = bits == 64 ? ~0ULL : ((1ULL << bits) - 1);
		return (uint64_t)v <= umax;
	}
	if (bits >= 64)
		return 1;
	min = -(1LL << (bits - 1));
	max = (1LL << (bits - 1)) - 1;
	return v >= min && v <= max;
}

static int
is_char_elem(Type* t) {
	return t && (t->kind == TyChar || t->kind == TyUChar);
}

// Whether an implicit conversion from src to dst is allowed for this expression.
int conv_implicit_ok(Compiler* c, Type* dst, Type* src, Node* expr) {
	Type *from, *to;

	if (dst == NULL || src == NULL)
		return 1;
	/* Poison participates in any conversion so recovery stays quiet. */
	if (is_error(dst) || is_error(src))
		return 1;
	to = dst;
	from = src;
	/* type_eq ignores is_readonly — still reject const→mutable (unless dst is const?). */
	if (type_eq(dst, src)) {
		if ((is_ptr(dst) || is_ranged(dst)) && src->is_readonly && !dst->is_readonly && !dst->is_poly)
			return 0;
		return 1;
	}
	if (is_array(to) && is_array(from) && type_eq(to->base, from->base)) {
		if (to->len < 0 || from->len < 0 || to->len == from->len)
			return 1;
		return 0;
	}
	from = decay(c, src);
	if (is_array(src) && is_ptr(to) && type_eq(src->base, to->base)) {
		/* const char[] → char * needs a cast; → const char * OK */
		if (src->is_readonly && !to->is_readonly && !to->is_poly)
			return 0;
		return 1;
	}
	if (is_null_expr(expr) && is_ptr(to))
		return 1;
	if (is_ptr(to) && is_ptr(from)) {
		if (type_eq(to->base, from->base)) {
			if (to->is_poly)
				return 1;
			/* mutable → const OK; const → mutable needs a cast */
			if (from->is_readonly && !to->is_readonly)
				return 0;
			return 1;
		}
		if (is_void_ptr(to) || is_void_ptr(from)) {
			if (from->is_readonly && !to->is_readonly && !is_void_ptr(to) && !to->is_poly)
				return 0;
			return 1;
		}
		if (is_aggr(from->base) && is_aggr(to->base) && anon_embed_offset(from->base, to->base, NULL) == 1) {
			if (to->is_poly)
				return 1;
			if (from->is_readonly && !to->is_readonly)
				return 0;
			return 1;
		}
		return 0;
	}
	if (is_aggr(to) && is_aggr(from) && !is_ranged(to) && !is_ranged(from)) {
		if (type_eq(to, from))
			return 1;
		if (anon_embed_offset(from, to, NULL) == 1)
			return 1;
		return 0;
	}
	if (is_aggr(to) && is_ptr(from) && is_aggr(from->base) && anon_embed_offset(from->base, to, NULL) == 1) {
		if (is_null_expr(expr))
			return 0;
		return 1;
	}
	if (is_ranged(to) && is_ranged(from) && to->base && from->base && type_eq(to->base, from->base)) {
		if (to->is_poly)
			return 1;
		if (from->is_readonly && !to->is_readonly)
			return 0;
		return 1;
	}
	if (is_ranged(to) && is_array(src) && src->len >= 0 && to->base && type_eq(to->base, src->base)) {
		if (src->is_readonly && !to->is_readonly && !to->is_poly)
			return 0;
		return 1;
	}
	if (is_ranged(to) && expr && expr->kind == NdStr && to->base && (to->base->kind == TyChar || to->base->kind == TyUChar)) {
		/* String literals are const — only const / const? char[..] */
		if (!to->is_readonly && !to->is_poly)
			return 0;
		return 1;
	}
	/* T[..] → T* / void* is never implicit; use ptr() (or cstr for NUL C strings). */
	if (is_ptr(to) && is_ranged(from))
		return 0;
	if (is_arith(to) && is_arith(from)) {
		if (to->kind == TyDouble)
			return 1;
		if (to->kind == TyFloat && from->kind != TyDouble)
			return 1;
		if (is_int(to) && is_int(from)) {
			/* Tagged enums are distinct: widen to int-like; not back, not cross-enum */
			if (to->kind == TyEnum && from->kind == TyEnum)
				return to == from;
			if (to->kind == TyEnum)
				return 0;
			if (expr && expr->kind == NdLit && !expr->is_char_lit && int_lit_fits_type(to, expr->int_val))
				return 1;
			if ((to->kind == TyChar || to->kind == TyUChar) && expr && expr->kind == NdLit &&
			    expr->is_char_lit &&
			    (uint64_t)(unsigned char)expr->int_val == (uint64_t)expr->int_val)
				return 1;
			if (from->size > to->size)
				return 0; /* narrowing */
			/*
			 * Same-width signed ↔ unsigned needs an explicit cast (int32_t ↔
			 * uint32_t, size_t ↔ int64_t on LP64, …). Literals that fit are
			 * already allowed above. bool ↔ char stays implicit (1-byte).
			 */
			if (from->size == to->size && is_signed_int(from) != is_signed_int(to) &&
			    from->kind != TyBool && to->kind != TyBool)
				return 0;
			return 1;
		}
		if (is_int(to) && (from->kind == TyFloat || from->kind == TyDouble))
			return 0;
		return 0;
	}
	if (is_int(from) && is_ptr(to) && is_null_expr(expr))
		return 1;
	return 0;
}

// True when converting src to dst preserves every value represented by src.
static int
cast_value_preserving(Type* dst, Type* src, Node* expr) {
	if (dst == NULL || src == NULL)
		return 0;
	if (type_eq(dst, src))
		return 1;
	if (is_int(dst) && is_int(src)) {
		if (dst->kind == TyEnum)
			return 0;
		if (expr && expr->kind == NdLit && int_lit_fits_type(dst, expr->int_val))
			return 1;
		if (dst->kind == TyBool)
			return 0;
		if (is_signed_int(dst) == is_signed_int(src))
			return dst->size >= src->size;
		if (is_signed_int(dst) && !is_signed_int(src))
			return dst->size > src->size;
		return 0;
	}
	return dst->kind == TyDouble && src->kind == TyFloat;
}

/* Reject casts that are not value conversions (aggregates, float↔pointer). */
static void
check_cast_ok(Compiler* c, Node* n) {
	Type *to, *from;

	if (c == NULL || n == NULL || n->kind != NdCast || n->is_synth ||
	    !user_source(c, n->span) || n->a == NULL)
		return;
	to = n->type;
	from = n->a->type ? decay(c, n->a->type) : NULL;
	if (to == NULL || from == NULL || is_error(to) || is_error(from))
		return;
	if (to->kind == TyVoid)
		return;
	if (is_ranged(to) || is_ranged(from))
		return; /* ranged casts have their own lowering */
	if (is_aggr(to)) {
		error_at(c, n->span, "cannot cast to aggregate type");
		return;
	}
	if (is_aggr(from)) {
		error_at(c, n->span, "cannot cast from aggregate type");
		return;
	}
	if (is_ptr(to) && (from->kind == TyFloat || from->kind == TyDouble)) {
		error_at(c, n->span, "cannot cast floating value to pointer");
		return;
	}
	if (is_ptr(from) && (to->kind == TyFloat || to->kind == TyDouble)) {
		error_at(c, n->span, "cannot cast pointer to floating type");
		return;
	}
}

// Diagnose a user cast that a typed boundary would perform identically.
static void
check_unnecessary_cast(Compiler* c, Type* expected, Node* n) {
	Type *from, *to;

	if (c == NULL || n == NULL || n->kind != NdCast || n->cast_checked ||
	    n->is_synth || !user_source(c, n->span) || n->a == NULL)
		return;
	to = n->type;
	from = n->a->type ? decay(c, n->a->type) : NULL;
	if (to == NULL || from == NULL || to->kind == TyVoid)
		return;
	/* Pointer/aggregate casts can alter provenance or perform projections. */
	if (!is_arith(to) || !is_arith(from))
		return;
	if (expected == NULL) {
		if (type_eq(to, from))
			; /* same-type cast is always unnecessary */
		else if (n->a->kind == NdLit && is_int(to) && is_int(from) &&
			 to->kind != TyEnum && from->kind != TyEnum &&
			 to->size < c->types.type_int->size &&
			 cast_value_preserving(to, from, n->a))
			/* (char)0x80 etc.: fits, then integer-promotes back to int */
			;
		else
			return;
	} else {
		if (!is_arith(expected) ||
		    !conv_implicit_ok(c, expected, from, n->a))
			return;
		if (!type_eq(to, expected) &&
		    !cast_value_preserving(to, from, n->a))
			return;
	}
	n->cast_checked = 1;
	error_at(c, n->span, "unnecessary cast from %s to %s; remove the cast",
		 type_name(from), type_name(to));
}

// Adjust pointer by anonymous-embed offset when upcasting to a base aggregate.
static Node*
maybe_embed_upcast(Compiler* c, Type* dst, Node* src) {
	Type *from, *to;
	int off, r;
	Node *n, *cp, *add, *lit;

	if (c == NULL || dst == NULL || src == NULL || src->type == NULL)
		return src;
	to = dst;
	from = decay(c, src->type);
	if (!is_ptr(to) || !is_ptr(from))
		return src;
	if (type_eq(to->base, from->base))
		return src;
	if (!is_aggr(from->base) || !is_aggr(to->base))
		return src;
	r = anon_embed_offset(from->base, to->base, &off);
	if (r != 1)
		return src;
	if (off == 0) {
		n = node1(NdCast, src->span, src);
		n->type = to;
		return n;
	}
	lit = node(NdLit, src->span);
	lit->int_val = off;
	lit->type = c->types.type_llong;
	cp = node1(NdCast, src->span, src);
	cp->type = type_ptr(c, c->types.type_char);
	add = node2(NdBin, src->span, cp, lit);
	add->op = PnPlus;
	add->type = cp->type;
	n = node1(NdCast, src->span, add);
	n->type = to;
	return n;
}

// Project src aggregate to outer dst when inner is uniquely anonymously embedded.
static Node*
maybe_embed_project(Compiler* c, Type* dst, Node* src) {
	Type* from;
	Node *addr, *up, *deref;

	if (c == NULL || dst == NULL || src == NULL || src->type == NULL)
		return src;
	from = src->type;
	if (!is_aggr(dst) || !is_aggr(from) || type_eq(dst, from))
		return src;
	if (anon_embed_offset(from, dst, NULL) != 1)
		return src;
	addr = node1(NdAddr, src->span, src);
	addr->type = type_ptr(c, from);
	up = maybe_embed_upcast(c, type_ptr(c, dst), addr);
	deref = node1(NdDeref, src->span, up);
	deref->type = dst;
	deref->is_lvalue = 0;
	return type_expr(c, deref);
}

// Deref a pointer and project through anonymous embed to reach dst aggregate.
static Node*
maybe_embed_deref_project(Compiler* c, Type* dst, Node* src) {
	Type* from;
	Node* load;

	if (c == NULL || dst == NULL || src == NULL || src->type == NULL)
		return src;
	from = decay(c, src->type);
	if (!is_ptr(from) || !is_aggr(dst) || !is_aggr(from->base))
		return src;
	if (anon_embed_offset(from->base, dst, NULL) != 1)
		return src;
	if (is_null_expr(src)) {
		if (user_source(c, src->span))
			error_at(c, src->span,
				 "cannot project through null pointer to %s",
				 type_name(from->base));
		return src;
	}
	load = node1(NdDeref, src->span, src);
	load->type = from->base;
	load->is_lvalue = 1;
	load = type_expr(c, load);
	return maybe_embed_project(c, dst, load);
}

// AST name node for a compiler-inserted builtin (e.g. ranged()).
static Node*
mk_builtin_name(Compiler* c, Span sp, const char* name) {
	Node* fn;

	fn = node(NdName, sp);
	fn->s = (char*)name;
	return fn;
}

// Wrap array or string literal in ranged() when the target is a ranged type.
static Node*
maybe_ranged_conv(Compiler* c, Type* dst, Node* src) {
	Node *call, *b, *carm;
	int want_ro;

	if (c == NULL || dst == NULL || src == NULL || src->type == NULL)
		return src;
	if (!is_ranged(dst))
		return src;
	if (is_ranged(src->type) && src->type->base && dst->base && type_eq(dst->base, src->type->base))
		return src;
	if (is_array(src->type) && src->type->len >= 0 && dst->base && type_eq(dst->base, src->type->base)) {
		call = node1(NdCall, src->span, mk_builtin_name(c, src->span, "ranged"));
		node_add(call, src);
		call->type = type_ranged_qual(c, src->type->base,
					     dst->is_readonly || src->type->is_readonly);
		return call;
	}
	if (src->kind == NdStr && dst->base && (dst->base->kind == TyChar || dst->base->kind == TyUChar)) {
		call = node1(NdCall, src->span, mk_builtin_name(c, src->span, "ranged"));
		node_add(call, src);
		/* Literals are const strings */
		call->type = type_ranged_qual(c, dst->base, 1);
		return call;
	}
	/*
	 * pick ? "yes" : "no" types as const char* (decayed arms). When the
	 * sink is const char[..], range each arm the same way a lone literal
	 * would — keep pointer-typed ternaries working for const char* sinks.
	 */
	if (src->kind == NdCond && dst->base && is_char_elem(dst->base) &&
	    (dst->is_readonly || dst->is_poly)) {
		b = maybe_ranged_conv(c, dst, src->b);
		carm = maybe_ranged_conv(c, dst, src->c);
		if (b && carm && is_ranged(b->type) && is_ranged(carm->type) &&
		    b->type->base && carm->type->base &&
		    type_eq(b->type->base, dst->base) &&
		    type_eq(carm->type->base, dst->base)) {
			src->b = b;
			src->c = carm;
			want_ro = dst->is_readonly || b->type->is_readonly ||
				  carm->type->is_readonly;
			src->type = type_ranged_qual(c, dst->base, want_ro);
			return src;
		}
	}
	return src;
}

/* Synthetic .ptr for ptr() / explicit casts / internal lowering. */
static Node*
synth_ranged_ptr(Compiler* c, Node* src) {
	Node* d;

	if (src == NULL || src->type == NULL || !is_ranged(src->type) || !src->type->base)
		return src;
	d = node(NdDot, src->span);
	d->a = src;
	d->s = "ptr";
	d->type = type_ptr(c, src->type->base);
	if (src->type->is_readonly || src->type->is_poly)
		d->type->is_readonly = 1;
	d->int_val = 0;
	d->is_lvalue = 0;
	d->is_synth = 1;
	return d;
}

/* Explicit cast only: (T*)/(void*)slice → .ptr. char[..]→char* still banned. */
static Node*
maybe_ranged_cast_ptr(Compiler* c, Type* dst, Node* src) {
	Node* d;

	if (c == NULL || dst == NULL || src == NULL || src->type == NULL)
		return src;
	if (!is_ptr(dst))
		return src;
	if (!is_ranged(src->type) || !src->type->base)
		return src;
	if (!type_eq(dst->base, src->type->base) && dst->base->kind != TyVoid)
		return src;
	/* char[..] → char* needs cstr / pool.cstr even under an explicit cast. */
	if (dst->base->kind != TyVoid && is_char_elem(src->type->base) &&
	    is_char_elem(dst->base))
		return src;
	d = synth_ranged_ptr(c, src);
	if (dst->base->kind == TyVoid)
		d->type = dst;
	return d;
}

/* Error if an overloaded free-fn value was never bound by call or target type. */
void
type_reject_pending_overload(Compiler* c, Node* n) {
	const char* name;

	if (c == NULL || n == NULL || !n->overload_pending)
		return;
	name = NULL;
	if (n->kind == NdName)
		name = n->s;
	else if (n->kind == NdAddr && n->a && n->a->kind == NdName)
		name = n->a->s;
	if (name)
		error_at(c, n->span,
			 "address of overloaded function %s requires a function pointer type",
			 name);
	else
		error_at(c, n->span,
			 "address of overloaded function requires a function pointer type");
	n->overload_pending = 0;
	n->type = c->types.type_error;
}

/*
 * When src is an overloaded function name or &name, rebind to the candidate
 * whose type exactly matches dst (function or pointer-to-function), like C++
 * [over.over]. Non-fnptr destinations with multiple candidates error.
 */
static Node*
maybe_resolve_overload_value(Compiler* c, Type* dst, Node* src) {
	Node* name;
	Symbol* s;

	if (c == NULL || src == NULL)
		return src;
	/* Resolve through a cast in place; never unwrap (would drop the cast). */
	if (src->kind == NdCast && src->a) {
		src->a = maybe_resolve_overload_value(c, src->type ? src->type : dst, src->a);
		return src;
	}
	if (src->kind == NdAddr && src->a && src->a->kind == NdName)
		name = src->a;
	else if (src->kind == NdName)
		name = src;
	else
		return src;
	if (name->s == NULL || !symbol_has_overload(c, name->s))
		return src;
	s = symbol_resolve_overload_addr(c, name->s, dst, src->span);
	if (s == NULL) {
		src->overload_pending = 0;
		if (name)
			name->overload_pending = 0;
		return src;
	}
	name->symbol = s;
	name->type = s->type;
	name->overload_pending = 0;
	src->overload_pending = 0;
	if (src->kind == NdAddr)
		src->type = type_ptr(c, s->type);
	else
		src->type = s->type;
	return src;
}

// Run embed and ranged rewrite passes before assignment or argument checking.
static Node*
apply_implicit_conversions_impl(Compiler* c, Type* dst, Node* src, int check_cast) {
	if (dst == NULL || src == NULL)
		return src;
	src = maybe_resolve_overload_value(c, dst, src);
	if (check_cast)
		check_unnecessary_cast(c, dst, src);
	src = maybe_embed_deref_project(c, dst, src);
	src = maybe_embed_project(c, dst, src);
	src = maybe_embed_upcast(c, dst, src);
	src = maybe_ranged_conv(c, dst, src);
	return src;
}

Node* apply_implicit_conversions(Compiler* c, Type* dst, Node* src) {
	return apply_implicit_conversions_impl(c, dst, src, 1);
}

// Enforce fixed array length at call sites that take T[n] parameters.
static void
check_fixed_array_arg(Compiler* c, Span sp, Type* param, Node* arg, int64_t fixed_n) {
	Type* at;

	if (fixed_n < 0 || param == NULL || arg == NULL)
		return;
	at = arg->type;
	if (at && is_array(at) && at->len >= 0) {
		if (at->len != fixed_n)
			error_at(c, sp,
				 "cannot pass fixed array of length %" PRId64 " to parameter expecting %" PRId64,
				 (int64_t)at->len, (int64_t)fixed_n);
		if (type_eq(at->base, param->base))
			return;
	}
	if (at && is_ptr(at) && type_eq(at->base, param->base))
		error_at(c, sp,
			 "cannot pass pointer where fixed array of length %" PRId64 " is required",
			 (int64_t)fixed_n);
}

/* True when the only reason conv_implicit_ok failed is const / const? / lit. */
static int
conv_failed_const(Compiler* c, Type* dst, Type* src, Node* expr) {
	Type *from, *to;

	if (dst == NULL || src == NULL)
		return 0;
	to = dst;
	from = src;
	if (type_eq(dst, src))
		return (is_ptr(dst) || is_ranged(dst)) && src->is_readonly &&
		       !dst->is_readonly && !dst->is_poly;
	from = decay(c, src);
	if (is_array(src) && is_ptr(to) && type_eq(src->base, to->base))
		return src->is_readonly && !to->is_readonly && !to->is_poly;
	if (is_ptr(to) && is_ptr(from)) {
		if (type_eq(to->base, from->base))
			return !to->is_poly && from->is_readonly && !to->is_readonly;
		if (is_void_ptr(to) || is_void_ptr(from))
			return from->is_readonly && !to->is_readonly && !is_void_ptr(to) &&
			       !to->is_poly;
		if (is_aggr(from->base) && is_aggr(to->base) &&
		    anon_embed_offset(from->base, to->base, NULL) == 1)
			return !to->is_poly && from->is_readonly && !to->is_readonly;
		return 0;
	}
	if (is_ranged(to) && is_ranged(from) && to->base && from->base &&
	    type_eq(to->base, from->base))
		return !to->is_poly && from->is_readonly && !to->is_readonly;
	if (is_ranged(to) && is_array(src) && src->len >= 0 && to->base &&
	    type_eq(to->base, src->base))
		return src->is_readonly && !to->is_readonly && !to->is_poly;
	if (is_ranged(to) && expr && expr->kind == NdStr && to->base &&
	    (to->base->kind == TyChar || to->base->kind == TyUChar))
		return !to->is_readonly && !to->is_poly;
	return 0;
}

// Diagnose implicit conversions that conv_implicit_ok would reject.
void check_implicit_conv(Compiler* c, Span sp, Type* dst, Node* src) {
	Type* from;
	int emb;

	if (!user_source(c, sp) || dst == NULL || src == NULL)
		return;
	if (is_error(dst) || is_error(src->type))
		return;
	if (is_array(dst))
		from = src->type;
	else
		from = src->type ? decay(c, src->type) : NULL;
	if (from && is_ptr(dst) && is_ptr(from) && is_aggr(from->base) && is_aggr(dst->base)) {
		emb = anon_embed_offset(from->base, dst->base, NULL);
		if (emb == 2) {
			error_at(c, sp, "ambiguous anonymous embed conversion to %s *",
				 type_name(dst->base));
			return;
		}
	}
	if (from && is_aggr(from) && is_aggr(dst) && !type_eq(from, dst)) {
		emb = anon_embed_offset(from, dst, NULL);
		if (emb == 2) {
			error_at(c, sp, "ambiguous anonymous embed conversion to %s",
				 type_name(dst));
			return;
		}
	}
	if (from && is_ptr(from) && is_aggr(from->base) && is_aggr(dst)) {
		emb = anon_embed_offset(from->base, dst, NULL);
		if (emb == 2) {
			error_at(c, sp, "ambiguous anonymous embed conversion to %s",
				 type_name(dst));
			return;
		}
		if (emb == 1 && is_null_expr(src)) {
			error_at(c, sp, "cannot project through null pointer to %s",
				 type_name(from->base));
			return;
		}
	}
	if (from && conv_implicit_ok(c, dst, from, src))
		return;
	if (src->type && is_ranged(src->type) && is_ptr(dst)) {
		if (is_char_elem(src->type->base) && dst->base && is_char_elem(dst->base))
			error_at(c, sp,
				 "cannot pass char[..] to %s; use cstr() or pool.cstr() for a NUL C string",
				 type_name(dst));
		else
			error_at(c, sp,
				 "cannot pass %s to %s; use ptr() for a counted base pointer",
				 type_name(src->type), type_name(dst));
		return;
	}
	error_at(c, sp, "implicit conversion from %s to %s requires a cast",
		 type_name(from), type_name(dst));
	if (src->type && conv_failed_const(c, dst, src->type, src))
		help_topic(c, "const");
}

// Error when a compile-time shift count is out of range for the lhs width.
static void
check_shift_count(Compiler* c, Span sp, Type* lhs, Node* count) {
	int64_t v;
	int bits;
	Type* pt;

	if (count == NULL || lhs == NULL || !is_int(lhs))
		return;
	pt = promote(c, lhs);
	bits = type_size(c, pt) * 8;
	if (bits <= 0)
		return;
	if (!eval_const(c, count, &v))
		return;
	if (v < 0 || v >= (int64_t)bits)
		error_at(c, sp, "shift count %" PRId64 " is out of range for %d-bit type",
			 (int64_t)v, bits);
}

/* Signed min/max for ty (after promote); 0 if not a signed integer type. */
static int
signed_type_bounds(Compiler* c, Type* ty, int64_t* min, int64_t* max) {
	int bits;
	Type* pt;

	if (min == NULL || max == NULL || ty == NULL || !is_signed_int(ty))
		return 0;
	pt = promote(c, ty);
	bits = type_size(c, pt) * 8;
	if (bits <= 0 || bits > 64)
		return 0;
	if (bits == 64) {
		*min = INT64_MIN;
		*max = INT64_MAX;
	} else {
		*max = (int64_t)((UINT64_C(1) << (bits - 1)) - 1);
		*min = -*max - 1;
	}
	return 1;
}

/*
 * C UB for signed <<: negative LHS, or nonnegative LHS whose value<<count
 * is not representable in the result type.
 */
static void
check_signed_shl(Compiler* c, Span sp, Type* lhs_ty, Node* lhs, Node* count) {
	int64_t a, b, min, max;
	int bits;
	Type* pt;

	if (lhs == NULL || lhs_ty == NULL || !is_signed_int(lhs_ty))
		return;
	if (!eval_const(c, lhs, &a))
		return;
	if (a < 0) {
		error_at(c, sp, "left shift of a negative value");
		return;
	}
	if (count == NULL || !eval_const(c, count, &b))
		return;
	if (!signed_type_bounds(c, lhs_ty, &min, &max))
		return;
	pt = promote(c, lhs_ty);
	bits = type_size(c, pt) * 8;
	if (bits <= 0 || b < 0 || b >= (int64_t)bits)
		return; /* count diagnostic already */
	if (a > (max >> b))
		error_at(c, sp, "left shift overflow");
}

static int
signed_type_min(Compiler* c, Type* ty, int64_t* out) {
	int64_t max;

	return signed_type_bounds(c, ty, out, &max);
}

/* 1 if signed op overflows; on success stores the mathematical result in *out. */
static int
signed_binop_ovf(int op, int64_t a, int64_t b, int64_t min, int64_t max, int64_t* out) {
	if (out == NULL)
		return 1;
	switch (op) {
	case PnPlus:
		if (b > 0 && a > max - b)
			return 1;
		if (b < 0 && a < min - b)
			return 1;
		*out = a + b;
		return 0;
	case PnMinus:
		if (b > 0 && a < min + b)
			return 1;
		if (b < 0 && a > max + b)
			return 1;
		*out = a - b;
		return 0;
	case PnStar:
		if (a == 0 || b == 0) {
			*out = 0;
			return 0;
		}
		if (a == -1) {
			if (b == min)
				return 1;
			*out = -b;
			return 0;
		}
		if (b == -1) {
			if (a == min)
				return 1;
			*out = -a;
			return 0;
		}
		if (a > 0) {
			if (b > 0) {
				if (a > max / b)
					return 1;
			} else if (b < min / a)
				return 1;
		} else {
			if (b > 0) {
				if (a < min / b)
					return 1;
			} else if (b < max / a)
				return 1;
		}
		*out = a * b;
		return 0;
	default:
		return 1;
	}
}

/*
 * Constant signed + - * overflow is an error (C undefined). Unsigned wrap and
 * float arithmetic are not diagnosed here.
 */
static void
check_signed_ovf_bin(Compiler* c, Span sp, int op, Type* ty, Node* lhs, Node* rhs) {
	int64_t a, b, min, max, r;

	if (lhs == NULL || rhs == NULL || ty == NULL || !is_signed_int(ty))
		return;
	if (!signed_type_bounds(c, ty, &min, &max))
		return;
	if (!eval_const(c, lhs, &a) || !eval_const(c, rhs, &b))
		return;
	if (signed_binop_ovf(op, a, b, min, max, &r))
		error_at(c, sp, "signed integer overflow");
}

static void
check_signed_ovf_neg(Compiler* c, Span sp, Type* ty, Node* operand) {
	int64_t a, min;

	if (operand == NULL || ty == NULL || !is_signed_int(ty))
		return;
	if (!eval_const(c, operand, &a))
		return;
	if (signed_type_min(c, ty, &min) && a == min)
		error_at(c, sp, "signed integer overflow");
}

/*
 * Constant /0 and signed MIN/-1 are errors (C undefined). Float /0 is IEEE
 * and is not diagnosed here.
 */
static void
check_div_op(Compiler* c, Span sp, Type* ty, Node* lhs, Node* rhs) {
	int64_t a, b, min;

	if (rhs == NULL || ty == NULL || !is_int(ty))
		return;
	if (!eval_const(c, rhs, &b))
		return;
	if (b == 0) {
		error_at(c, sp, "division by zero");
		return;
	}
	if (b != -1 || lhs == NULL || !is_signed_int(ty))
		return;
	if (!eval_const(c, lhs, &a))
		return;
	if (signed_type_min(c, ty, &min) && a == min)
		error_at(c, sp, "signed division overflow");
}

// True when signed constant v is non-negative and fits in unsigned type uty.
static int
signed_const_fits_unsigned(Compiler* c, Type* uty, int64_t v) {
	int bits;
	uint64_t max;

	if (v < 0 || uty == NULL || !is_int(uty) || is_signed_int(uty))
		return 0;
	bits = type_size(c, uty) * 8;
	if (bits <= 0)
		return 0;
	if (bits >= 64)
		return 1; /* any non-negative int64_t fits in uint64_t */
	max = (1ULL << bits) - 1;
	return (uint64_t)v <= max;
}

// Error on signed vs unsigned comparisons in user code, except when the signed
// side is a non-negative constant that fits in the unsigned operand's type.
static void
check_sign_compare(Compiler* c, Span sp, Node* a, Node* b) {
	Type *pa, *pb;
	int sa, sb;
	int64_t v;

	if (!user_source(c, sp))
		return;
	if (a == NULL || b == NULL || a->type == NULL || b->type == NULL)
		return;
	if (!is_int(a->type) || !is_int(b->type))
		return;
	pa = promote(c, a->type);
	pb = promote(c, b->type);
	if (!is_int(pa) || !is_int(pb))
		return;
	sa = is_signed_int(pa);
	sb = is_signed_int(pb);
	if (sa == sb)
		return;
	if (sa && !sb && eval_const(c, a, &v) && signed_const_fits_unsigned(c, pb, v))
		return;
	if (!sa && sb && eval_const(c, b, &v) && signed_const_fits_unsigned(c, pa, v))
		return;
	error_at(c, sp, "comparison between signed and unsigned integers");
}

// Apply implicit conversions and arity checks for a direct function call.
static void
check_call_args(Compiler* c, Span sp, Type* fn, Node** args, int args_len,
		     int overload_call) {
	int i, need;

	if (fn == NULL || !is_func(fn))
		return;
	if (fn->is_varargs) {
		if (args_len < fn->params_len) {
			error_at(c, sp, "too few arguments to function call");
			return;
		}
		need = fn->params_len;
	} else {
		if (args_len < fn->params_len) {
			error_at(c, sp, "too few arguments to function call");
			return;
		}
		if (args_len > fn->params_len) {
			error_at(c, sp, "too many arguments to function call");
			return;
		}
		need = fn->params_len;
	}
	for (i = 0; i < need; i++) {
		if (args[i] && fn->params[i]) {
			args[i] = apply_implicit_conversions_impl(c, fn->params[i], args[i],
								 !overload_call);
			if (fn->param_array && fn->param_array[i])
				check_fixed_array_arg(c, sp, fn->params[i], args[i],
						      fn->param_fixed_len ? fn->param_fixed_len[i] : -1);
			check_implicit_conv(c, sp, fn->params[i], args[i]);
		}
	}
	/* Const discard (const T * → T *) is rejected in conv_implicit_ok. */
	(void)need;
}

// Short diagnostic string for a type (not a full declaration printer).
const char*
type_name(Type* t) {
	if (t == NULL)
		return "<null>";
	switch (t->kind) {
	case TyVoid:
		return "void";
	case TyChar:
		return "char";
	case TyUChar:
		return "unsigned char";
	case TyShort:
		return "short";
	case TyUShort:
		return "unsigned short";
	case TyInt:
		return "int";
	case TyUInt:
		return "unsigned int";
	case TyLong:
		return "long";
	case TyULong:
		return "unsigned long";
	case TyLLong:
		return "long long";
	case TyULLong:
		return "unsigned long long";
	case TyFloat:
		return "float";
	case TyDouble:
		return "double";
	case TyBool:
		return "bool";
	case TyPtr:
		return "pointer";
	case TyArray:
		return "array";
	case TyFunc:
		return "function";
	case TyStruct:
		return t->is_ranged ? "ranged array" : (t->tag ? t->tag : "struct");
	case TyUnion:
		return t->tag ? t->tag : "union";
	case TyEnum:
		return t->tag ? t->tag : "enum";
	case TyError:
		return "<error>";
	default:
		return "?";
	}
}

// Backend view of a type: a fixed-underlying enum is its underlying integer.
Type* type_canon(Type* t) {
	if (t && t->kind == TyEnum && t->base)
		return t->base;
	return t;
}

// Map ModC type to QBE value class (w/l/s/d/@) for temps and calls.
char qbe_class(Type* t) {
	t = type_canon(t);
	if (t == NULL)
		return 'w';
	if (t->kind == TyPtr || t->kind == TyArray || t->kind == TyFunc)
		return 'l';
	if (is_aggr(t))
		return '@';
	switch (t->kind) {
	case TyLong:
	case TyULong:
		return t->size == 8 ? 'l' : 'w';
	case TyLLong:
	case TyULLong:
		return 'l';
	case TyFloat:
		return 's';
	case TyDouble:
		return 'd';
	default:
		return 'w';
	}
}

// Parse one hex digit for string-literal escape decoding.
static int
hexval(int ch) {
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F')
		return ch - 'A' + 10;
	return -1;
}

// Decode one C escape at p (after '\\'). Returns input chars consumed, or 0.
int
decode_c_escape(const char* p, unsigned* out) {
	unsigned v;
	int dig, hv, n;

	if (p == NULL || out == NULL || p[0] == 0)
		return 0;
	switch (p[0]) {
	case 'a':
		*out = '\a';
		return 1;
	case 'b':
		*out = '\b';
		return 1;
	case 'f':
		*out = '\f';
		return 1;
	case 'n':
		*out = '\n';
		return 1;
	case 'r':
		*out = '\r';
		return 1;
	case 't':
		*out = '\t';
		return 1;
	case 'v':
		*out = '\v';
		return 1;
	case '\\':
		*out = '\\';
		return 1;
	case '\'':
		*out = '\'';
		return 1;
	case '"':
		*out = '"';
		return 1;
	case '?':
		*out = '?';
		return 1;
	case 'x':
		if (!isxdigit((unsigned char)p[1]))
			return 0;
		v = 0;
		n = 1;
		while ((hv = hexval((unsigned char)p[n])) >= 0) {
			v = v * 16 + (unsigned)hv;
			n++;
		}
		*out = v & 0xffu;
		return n;
	default:
		if (p[0] < '0' || p[0] > '7')
			return 0;
		v = (unsigned)(p[0] - '0');
		n = 1;
		for (dig = 0; dig < 2 && p[n] >= '0' && p[n] <= '7'; dig++) {
			v = v * 8 + (unsigned)(p[n] - '0');
			n++;
		}
		*out = v & 0xffu;
		return n;
	}
}

// Append raw bytes to the compile-time pool (used by #embed; no forced NUL).
int intern_bytes(Compiler* c, const void* bytes, int nbytes) {
	int off;

	if (nbytes < 0)
		nbytes = 0;
	off = c->unit.strpool_len;
	if (c->unit.strpool_len + nbytes > c->unit.strpool_cap) {
		c->unit.strpool_cap = c->unit.strpool_cap ? c->unit.strpool_cap * 2 : 256;
		while (c->unit.strpool_cap < c->unit.strpool_len + nbytes)
			c->unit.strpool_cap *= 2;
		c->unit.strpool = xrealloc(c->unit.strpool, c->unit.strpool_cap);
	}
	if (nbytes > 0 && bytes != NULL)
		memcpy(c->unit.strpool + c->unit.strpool_len, bytes, (size_t)nbytes);
	c->unit.strpool_len += nbytes;
	return off;
}

// Decode C escapes and append a NUL-terminated string to the compile-time pool.
int intern_str(Compiler* c, const char* raw, int* out_len) {
	unsigned char* buf;
	int n, i, off, used;
	unsigned v;
	Span sp;

	n = 0;
	if (raw == NULL)
		raw = "";
	buf = xmalloc(strlen(raw) + 1);
	memset(&sp, 0, sizeof(sp));
	sp.file = c->paths.infile;
	sp.line = 1;
	for (i = 0; raw[i];) {
		if (raw[i] == '\\' && raw[i + 1]) {
			i++;
			used = decode_c_escape(raw + i, &v);
			if (used <= 0) {
				error_at(c, sp, "unknown escape sequence '\\%c'", raw[i]);
				buf[n++] = (unsigned char)raw[i++];
				continue;
			}
			buf[n++] = (unsigned char)v;
			i += used;
		} else
			buf[n++] = (unsigned char)raw[i++];
	}
	buf[n++] = 0;
	if (out_len)
		*out_len = n;
	off = c->unit.strpool_len;
	if (c->unit.strpool_len + n > c->unit.strpool_cap) {
		c->unit.strpool_cap = c->unit.strpool_cap ? c->unit.strpool_cap * 2 : 256;
		while (c->unit.strpool_cap < c->unit.strpool_len + n)
			c->unit.strpool_cap *= 2;
		c->unit.strpool = xrealloc(c->unit.strpool, c->unit.strpool_cap);
	}
	memcpy(c->unit.strpool + c->unit.strpool_len, buf, n);
	c->unit.strpool_len += n;
	free(buf);
	return off;
}

/* Truncate/sign-extend v into integer type t (after type_canon). */
static int
trunc_int_to_type(Compiler* c, Type* t, int64_t v, int64_t* out) {
	int bits;
	uint64_t uv, mask;

	t = type_canon(t);
	if (t == NULL || !is_int(t) || out == NULL)
		return 0;
	bits = type_size(c, t) * 8;
	if (bits <= 0 || bits > 64)
		return 0;
	uv = (uint64_t)v;
	mask = bits == 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
	uv &= mask;
	if (!t->is_unsigned && bits < 64 && (uv & (UINT64_C(1) << (bits - 1))))
		uv |= ~mask;
	*out = (int64_t)uv;
	return 1;
}

/* True when binary op should use unsigned arithmetic / comparison. */
static int
eval_bin_unsigned(Compiler* c, Node* n) {
	Type *ta, *tb, *u;

	if (n == NULL)
		return 0;
	if (n->type && is_int(n->type) && n->type->is_unsigned)
		return 1;
	ta = n->a && n->a->type ? promote(c, type_canon(n->a->type)) : NULL;
	tb = n->b && n->b->type ? promote(c, type_canon(n->b->type)) : NULL;
	if (ta == NULL || tb == NULL || !is_int(ta) || !is_int(tb))
		return 0;
	u = usual_arith(c, ta, tb);
	return u && is_int(u) && u->is_unsigned;
}

static int
eval_shift_bits(Compiler* c, Node* n, Type** typ) {
	Type* ty;
	int bits;

	ty = n->type;
	if (ty == NULL || !is_int(ty))
		ty = n->a ? n->a->type : NULL;
	ty = type_canon(ty);
	if (ty == NULL || !is_int(ty))
		return 0;
	ty = promote(c, ty);
	bits = type_size(c, ty) * 8;
	if (bits <= 0 || bits > 64)
		return 0;
	if (typ)
		*typ = ty;
	return bits;
}

// Recursively evaluate a constant expression tree into an int64.
static int
eval_rec(Compiler* c, Node* n, int64_t* out) {
	int64_t a, b, r;
	uint64_t ua, ub, ur;
	int bits, unsign;
	Type* ty;
	double d;

	if (n == NULL)
		return 0;
	switch (n->kind) {
	case NdLit:
		/* Float lits are not integer constants; cast path uses eval_float_const. */
		if (n->type && (n->type->kind == TyFloat || n->type->kind == TyDouble))
			return 0;
		*out = n->int_val;
		return 1;
	case NdSizeof:
	case NdSizeofT:
		if (n->type)
			*out = type_size(c, n->kind == NdSizeof && n->a && n->a->type ? n->a->type : n->type);
		else if (n->a && n->a->type)
			*out = type_size(c, n->a->type);
		else
			return 0;
		return 1;
	case NdCast: {
		Type* to = type_canon(n->type);
		Type* from = n->a ? n->a->type : NULL;

		if (to == NULL)
			return 0;
		if (to->kind == TyVoid)
			return 0;
		if (from && (from->kind == TyFloat || from->kind == TyDouble)) {
			if (!is_int(to))
				return 0;
			if (!eval_float_const(c, n->a, &d))
				return 0;
			return trunc_int_to_type(c, to, (int64_t)d, out);
		}
		if (!eval_rec(c, n->a, out))
			return 0;
		if (is_int(to))
			return trunc_int_to_type(c, to, *out, out);
		/* Pointer / other: keep integer bit pattern (null, intptr). */
		return 1;
	}
	case NdUn:
		if (!eval_rec(c, n->a, &a))
			return 0;
		switch (n->op) {
		case PnPlus:
			*out = a;
			return 1;
		case PnMinus: {
			int64_t min = INT64_MIN;

			if (n->type && is_int(n->type) && n->type->is_unsigned)
				return trunc_int_to_type(c, n->type, (int64_t)(0u - (uint64_t)a), out);
			if (n->type && is_signed_int(n->type))
				(void)signed_type_min(c, n->type, &min);
			else if (n->a && n->a->type && is_signed_int(n->a->type))
				(void)signed_type_min(c, n->a->type, &min);
			if (a == min)
				return 0;
			*out = -a;
			return 1;
		}
		case PnTilde:
			if (n->type && is_int(n->type))
				return trunc_int_to_type(c, n->type, ~a, out);
			*out = ~a;
			return 1;
		case PnBang:
			*out = !a;
			return 1;
		default:
			return 0;
		}
	case NdBin:
		if (!eval_rec(c, n->a, &a) || !eval_rec(c, n->b, &b))
			return 0;
		unsign = eval_bin_unsigned(c, n);
		switch (n->op) {
		case PnPlus:
		case PnMinus:
		case PnStar: {
			int64_t min = INT64_MIN, max = INT64_MAX;

			if (unsign) {
				ua = (uint64_t)a;
				ub = (uint64_t)b;
				if (n->op == PnPlus)
					ur = ua + ub;
				else if (n->op == PnMinus)
					ur = ua - ub;
				else
					ur = ua * ub;
				ty = n->type ? type_canon(n->type) : NULL;
				if (ty && is_int(ty))
					return trunc_int_to_type(c, ty, (int64_t)ur, out);
				*out = (int64_t)ur;
				return 1;
			}
			if (n->type && is_signed_int(n->type))
				(void)signed_type_bounds(c, n->type, &min, &max);
			else if (n->a && n->a->type && is_signed_int(n->a->type))
				(void)signed_type_bounds(c, n->a->type, &min, &max);
			if (signed_binop_ovf(n->op, a, b, min, max, &r))
				return 0;
			*out = r;
			return 1;
		}
		case PnSlash:
		case PnPercent: {
			int64_t min;

			if (b == 0)
				return 0;
			if (unsign) {
				ua = (uint64_t)a;
				ub = (uint64_t)b;
				ur = (n->op == PnSlash) ? ua / ub : ua % ub;
				ty = n->type ? type_canon(n->type) : NULL;
				if (ty && is_int(ty))
					return trunc_int_to_type(c, ty, (int64_t)ur, out);
				*out = (int64_t)ur;
				return 1;
			}
			if (b == -1) {
				min = INT64_MIN;
				if (n->type && is_signed_int(n->type))
					(void)signed_type_min(c, n->type, &min);
				else if (n->a && n->a->type && is_signed_int(n->a->type))
					(void)signed_type_min(c, n->a->type, &min);
				if (a == min)
					return 0;
			}
			*out = (n->op == PnSlash) ? a / b : a % b;
			return 1;
		}
		case PnAmp:
			*out = a & b;
			goto bin_trunc;
		case PnPipe:
			*out = a | b;
			goto bin_trunc;
		case PnCaret:
			*out = a ^ b;
			goto bin_trunc;
		case PnShl: {
			int64_t min, max;

			bits = eval_shift_bits(c, n, &ty);
			if (bits <= 0 || b < 0 || b >= (int64_t)bits)
				return 0;
			if (unsign || (ty && ty->is_unsigned)) {
				ua = (uint64_t)a;
				ur = ua << (unsigned)b;
				return trunc_int_to_type(c, ty ? ty : n->type, (int64_t)ur, out);
			}
			/* C UB: negative LHS or unrepresentable result; avoid host UB. */
			if (a < 0)
				return 0;
			if (ty && is_signed_int(ty) && signed_type_bounds(c, ty, &min, &max)) {
				if (a > (max >> b))
					return 0;
			}
			*out = a << b;
			return 1;
		}
		case PnShr:
			bits = eval_shift_bits(c, n, &ty);
			if (bits <= 0 || b < 0 || b >= (int64_t)bits)
				return 0;
			if (unsign || (ty && ty->is_unsigned)) {
				ua = (uint64_t)a;
				if (bits < 64)
					ua &= (UINT64_C(1) << bits) - 1;
				ur = ua >> (unsigned)b;
				*out = (int64_t)ur;
				return 1;
			}
			*out = a >> b;
			return 1;
		case PnEqEq:
			*out = unsign ? ((uint64_t)a == (uint64_t)b) : (a == b);
			return 1;
		case PnBangEq:
			*out = unsign ? ((uint64_t)a != (uint64_t)b) : (a != b);
			return 1;
		case PnLt:
			*out = unsign ? ((uint64_t)a < (uint64_t)b) : (a < b);
			return 1;
		case PnGt:
			*out = unsign ? ((uint64_t)a > (uint64_t)b) : (a > b);
			return 1;
		case PnLe:
			*out = unsign ? ((uint64_t)a <= (uint64_t)b) : (a <= b);
			return 1;
		case PnGe:
			*out = unsign ? ((uint64_t)a >= (uint64_t)b) : (a >= b);
			return 1;
		case PnAmpAmp:
			*out = a && b;
			return 1;
		case PnPipePipe:
			*out = a || b;
			return 1;
		default:
			return 0;
		bin_trunc:
			if (n->type && is_int(n->type))
				return trunc_int_to_type(c, n->type, *out, out);
			return 1;
		}
	case NdCond:
		if (!eval_rec(c, n->a, &a))
			return 0;
		return eval_rec(c, a ? n->b : n->c, out);
	case NdAddr:
		/* offsetof: &((T*)0)->member */
		if (n->a && (n->a->kind == NdArrow || n->a->kind == NdDot)) {
			*out = n->a->int_val;
			return 1;
		}
		return 0;
	case NdName:
		if (n->symbol && n->symbol->kind == SkEnumCon) {
			*out = n->symbol->int_val;
			return 1;
		}
		return 0;
	case NdComma:
		return eval_rec(c, n->b, out);
	default:
		return 0;
	}
}

// Evaluate a constant expression into *out; returns 0 on failure.
int eval_const(Compiler* c, Node* n, int64_t* out) {
	return eval_rec(c, n, out);
}

static int
has_float_const(Node* n) {
	if (n == NULL)
		return 0;
	if (n->type && (n->type->kind == TyFloat || n->type->kind == TyDouble))
		return 1;
	return has_float_const(n->a) || has_float_const(n->b) ||
	       has_float_const(n->c);
}

// Evaluate an arithmetic constant expression as a host double for global data.
int
eval_float_const(Compiler* c, Node* n, double* out) {
	double a, b;
	int64_t iv;
	uint64_t uv, mask;
	int bits;
	char* end;

	if (n == NULL || out == NULL)
		return 0;
	if (!has_float_const(n) && eval_rec(c, n, &iv)) {
		*out = (double)iv;
		return 1;
	}
	if (n->kind == NdLit) {
		if (n->type && (n->type->kind == TyFloat || n->type->kind == TyDouble)) {
			if (n->s == NULL)
				return 0;
			errno = 0;
			*out = strtod(n->s, &end);
			return end != n->s && errno != ERANGE;
		}
		if (!eval_rec(c, n, &iv))
			return 0;
		*out = (double)iv;
		return 1;
	}
	if (n->kind == NdCast) {
		if (!eval_float_const(c, n->a, &a))
			return 0;
		if (n->type && n->type->kind == TyFloat)
			a = (float)a;
		else if (n->type && is_int(n->type)) {
			bits = type_size(c, n->type) * 8;
			if (bits <= 0 || bits > 64)
				return 0;
			uv = (uint64_t)a;
			mask = bits == 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
			uv &= mask;
			if (!n->type->is_unsigned && bits < 64 &&
			    (uv & (UINT64_C(1) << (bits - 1))))
				uv |= ~mask;
			a = n->type->is_unsigned ? (double)uv : (double)(int64_t)uv;
		}
		*out = a;
		return 1;
	}
	if (n->kind == NdUn) {
		if (!eval_float_const(c, n->a, &a))
			return 0;
		if (n->op == PnPlus)
			*out = a;
		else if (n->op == PnMinus)
			*out = -a;
		else if (n->op == PnBang)
			*out = !a;
		else
			return 0;
		return 1;
	}
	if (n->kind == NdBin) {
		if (!eval_float_const(c, n->a, &a) ||
		    !eval_float_const(c, n->b, &b))
			return 0;
		switch (n->op) {
		case PnPlus: *out = a + b; return 1;
		case PnMinus: *out = a - b; return 1;
		case PnStar: *out = a * b; return 1;
		case PnSlash: *out = a / b; return 1;
		case PnEqEq: *out = a == b; return 1;
		case PnBangEq: *out = a != b; return 1;
		case PnLt: *out = a < b; return 1;
		case PnLe: *out = a <= b; return 1;
		case PnGt: *out = a > b; return 1;
		case PnGe: *out = a >= b; return 1;
		default: return 0;
		}
	}
	if (n->kind == NdCond) {
		if (!eval_float_const(c, n->a, &a))
			return 0;
		return eval_float_const(c, a != 0 ? n->b : n->c, out);
	}
	if (!eval_rec(c, n, &iv))
		return 0;
	*out = (double)iv;
	return 1;
}


// Look up a named field, including through anonymous aggregate embeds.
Field*
find_field(Type* t, const char* name, int* off) {
	Field *f, *g;
	int inner;

	if (t == NULL || name == NULL)
		return NULL;
	for (f = t->fields; f; f = f->next) {
		if (f->name && strcmp(f->name, name) == 0) {
			if (off)
				*off = f->offset;
			return f;
		}
		if ((f->name == NULL || f->name[0] == 0) && is_aggr(f->type)) {
			g = find_field(f->type, name, &inner);
			if (g) {
				if (off)
					*off = f->offset + inner;
				return g;
			}
		}
	}
	return NULL;
}

// Struct/union, or one peel of T* (C `->`). Arrays are not peeled — use a[i].f.
Type*
field_lhs(Type* t) {
	if (t == NULL)
		return NULL;
	if (is_aggr(t))
		return t;
	if (t && is_ptr(t))
		t = t->base;
	return t;
}

// Element type of an array or pointer; other types unchanged.
static Type*
ptr_base(Type* t) {
	if (t == NULL)
		return t;
	if (t->kind == TyArray || t->kind == TyPtr)
		return t->base;
	return t;
}

Node* type_expr(Compiler* c, Node* n);
void mark_symbol_used(Node* n);

// Type-check a call: overload resolution, builtins, method calls, and argument checking.
static Node* type_expr_call(Compiler* c, Node* n);
static Type* instantiate_poly_return(Compiler* c, Type* ft, Node** args, int nargs);

static int
is_pool_type(Compiler* c, Type* t) {
	if (t && is_ptr(t))
		t = t->base;
	return t != NULL && t == c->types.type_pool;
}

static Node*
mk_rt_name(Span sp, const char* name) {
	Node* nm;

	nm = node(NdName, sp);
	nm->s = xstrdup(name);
	return nm;
}

static Node*
mk_size_lit(Compiler* c, Span sp, int sz) {
	Node* lit;

	lit = node(NdLit, sp);
	lit->int_val = sz < 0 ? 0 : sz;
	lit->type = c->types.type_ullong;
	return lit;
}

/* Constant count*elemsz must not wrap (alloc / pool.alloc). */
static void
check_const_count_mul(Compiler* c, Span sp, Node* narg, int esz) {
	int64_t n;
	uint64_t un, uesz;

	if (c == NULL || narg == NULL || esz <= 0)
		return;
	if (!eval_rec(c, narg, &n))
		return;
	un = (uint64_t)n;
	uesz = (uint64_t)esz;
	if (un > UINT64_MAX / uesz)
		error_at(c, sp, "allocation size overflows (count * element size)");
}

/* Coerce string/array/T[..] into a T[..] value so emit can spill a header ptr. */
static Node*
coerce_slice_arg(Compiler* c, Node* a, Type* elem) {
	Type* want;

	if (a == NULL || elem == NULL)
		return a;
	if (a->type && is_ptr(a->type) && is_ranged(a->type->base))
		return a;
	want = type_ranged_qual(c, elem, 1);
	a = maybe_ranged_conv(c, want, a);
	if (a && is_ranged(a->type) && a->is_lvalue) {
		a = node1(NdAddr, a->span, a);
		a = type_expr(c, a);
	}
	return a;
}

/* Validate T for alloc(T) / alloc(T, n). Returns 0 and errors on bad T. */
static int
alloc_type_ok(Compiler* c, Type* t, Span sp) {
	int sz;

	if (t == NULL || is_error(t))
		return 0;
	if (t->kind == TyVoid) {
		error_at(c, sp, "cannot alloc void");
		return 0;
	}
	if (t->kind == TyFunc) {
		error_at(c, sp, "cannot alloc a function type");
		return 0;
	}
	sz = type_size(c, t);
	if (sz <= 0) {
		error_at(c, sp, "cannot alloc incomplete or zero-sized type");
		return 0;
	}
	return 1;
}

/* Pool builtin methods → __modc_pool_* runtime calls (crash package). */
static Node*
lower_pool_method(Compiler* c, Node* n, Node* recv, const char* method) {
	Node *call, *nm, *a0, *a1, *a2, *a3, *esz;
	Type *et, *st;
	int i, nargs;
	const char* rt;

	nargs = n->children_len;
	for (i = 0; i < nargs; i++)
		if (n->children[i])
			n->children[i] = type_expr(c, n->children[i]);

	if (strcmp(method, "free") == 0) {
		if (nargs != 0)
			error_at(c, n->span, "Pool.free takes no arguments");
		nm = mk_rt_name(n->span, "__modc_pool_free");
		call = node1(NdCall, n->span, nm);
		node_add(call, recv);
		call->type = c->types.type_void;
		return call;
	}
	if (strcmp(method, "reset") == 0) {
		if (nargs != 0)
			error_at(c, n->span, "Pool.reset takes no arguments");
		nm = mk_rt_name(n->span, "__modc_pool_reset");
		call = node1(NdCall, n->span, nm);
		node_add(call, recv);
		call->type = c->types.type_void;
		return call;
	}
	if (strcmp(method, "cstr") == 0) {
		if (nargs != 1)
			error_at(c, n->span, "Pool.cstr takes one argument");
		a0 = n->children_len > 0 ? n->children[0] : NULL;
		st = a0 ? a0->type : NULL;
		if (st && is_array(st) && st->base && is_char_elem(st->base))
			; /* string lit / fixed — ok via ranged conv at call */
		else if (!is_ranged(st) || st->base == NULL || !is_char_elem(st->base))
			error_at(c, n->span, "Pool.cstr requires char[..]");
		nm = mk_rt_name(n->span, "__modc_pool_cstr");
		call = node1(NdCall, n->span, nm);
		node_add(call, recv);
		if (a0 && a0->is_lvalue) {
			a0 = node1(NdAddr, n->span, a0);
			a0 = type_expr(c, a0);
		}
		node_add(call, a0);
		call->type = type_ptr(c, c->types.type_char);
		return call;
	}
	if (strcmp(method, "alloc") == 0) {
		Node *targ, *narg, *al;

		if (nargs != 1 && nargs != 2)
			error_at(c, n->span, "Pool.alloc takes (T) or (T, n)");
		targ = nargs > 0 ? n->children[0] : NULL;
		if (targ == NULL || targ->kind != NdTypeArg || targ->type == NULL) {
			error_at(c, n->span, "Pool.alloc requires a type as its first argument");
			n->type = type_ptr(c, c->types.type_void);
			return n;
		}
		et = targ->type;
		if (!alloc_type_ok(c, et, n->span)) {
			n->type = type_ptr(c, c->types.type_void);
			return n;
		}
		esz = mk_size_lit(c, n->span, type_size(c, et));
		al = mk_size_lit(c, n->span, type_align(c, et));
		if (nargs == 1) {
			nm = mk_rt_name(n->span, "__modc_pool_alloc_ptr");
			call = node1(NdCall, n->span, nm);
			node_add(call, recv);
			node_add(call, esz);
			node_add(call, al);
			call->type = type_ptr(c, et);
			return call;
		}
		narg = n->children[1];
		if (narg && narg->type && !is_int(narg->type) && !is_error(narg->type))
			error_at(c, n->span, "Pool.alloc count must be an integer");
		check_const_count_mul(c, n->span, narg, type_size(c, et));
		nm = mk_rt_name(n->span, "__modc_pool_alloc_slice");
		call = node1(NdCall, n->span, nm);
		node_add(call, recv);
		node_add(call, esz);
		node_add(call, narg);
		node_add(call, al);
		call->type = type_ranged(c, et);
		return call;
	}
	if (strcmp(method, "copy") == 0 || strcmp(method, "append") == 0 ||
	    strcmp(method, "push") == 0) {
		if (strcmp(method, "push") == 0) {
			if (nargs != 2)
				error_at(c, n->span, "Pool.push takes (T[..]* dst, T elem)");
		} else {
			if (nargs != 2)
				error_at(c, n->span, "Pool.%s takes (T[..]* dst, …)", method);
		}
		a0 = n->children_len > 0 ? n->children[0] : NULL;
		a1 = n->children_len > 1 ? n->children[1] : NULL;
		st = a0 ? a0->type : NULL;
		if (st && is_ptr(st))
			st = st->base;
		if (!is_ranged(st) || st->base == NULL) {
			error_at(c, n->span, "Pool.%s requires a T[..]* destination", method);
			n->type = c->types.type_bool;
			return n;
		}
		if (st->is_readonly) {
			error_at(c, n->span, "cannot grow a const T[..]");
			help_topic(c, "const");
		}
		et = st->base;
		esz = mk_size_lit(c, n->span, type_size(c, et));
		if (strcmp(method, "copy") == 0) {
			rt = "__modc_pool_copy";
			a1 = coerce_slice_arg(c, a1, et);
		} else if (strcmp(method, "append") == 0) {
			rt = "__modc_pool_append";
			a1 = coerce_slice_arg(c, a1, et);
		} else {
			rt = "__modc_pool_push";
			if (a1 && a1->is_lvalue) {
				a1 = node1(NdAddr, n->span, a1);
				a1 = type_expr(c, a1);
			} else if (a1) {
				/* Emit spills non-lvalue elems into a temp. */
				a1->is_lvalue = 0;
			}
		}
		nm = mk_rt_name(n->span, rt);
		call = node1(NdCall, n->span, nm);
		node_add(call, recv);
		node_add(call, a0);
		node_add(call, esz);
		node_add(call, a1);
		call->type = c->types.type_bool;
		return call;
	}
	if (strcmp(method, "join") == 0) {
		if (nargs != 4)
			error_at(c, n->span,
				 "Pool.join takes (char[..]* dst, sep, parts, nparts)");
		a0 = n->children_len > 0 ? n->children[0] : NULL;
		a1 = n->children_len > 1 ? n->children[1] : NULL;
		a2 = n->children_len > 2 ? n->children[2] : NULL;
		a3 = n->children_len > 3 ? n->children[3] : NULL;
		st = a0 && is_ptr(a0->type) ? a0->type->base : (a0 ? a0->type : NULL);
		if (!is_ranged(st) || !st->base ||
		    (st->base->kind != TyChar && st->base->kind != TyUChar))
			error_at(c, n->span, "Pool.join requires char[..]* destination");
		a1 = coerce_slice_arg(c, a1, c->types.type_char);
		nm = mk_rt_name(n->span, "__modc_pool_join");
		call = node1(NdCall, n->span, nm);
		node_add(call, recv);
		node_add(call, a0);
		node_add(call, a1);
		node_add(call, a2);
		node_add(call, a3);
		call->type = c->types.type_bool;
		return call;
	}
	if (strcmp(method, "replace") == 0) {
		if (nargs != 4)
			error_at(c, n->span,
				 "Pool.replace takes (char[..]* dst, src, old, new)");
		a0 = n->children_len > 0 ? n->children[0] : NULL;
		a1 = n->children_len > 1 ? n->children[1] : NULL;
		a2 = n->children_len > 2 ? n->children[2] : NULL;
		a3 = n->children_len > 3 ? n->children[3] : NULL;
		st = a0 && is_ptr(a0->type) ? a0->type->base : (a0 ? a0->type : NULL);
		if (!is_ranged(st) || !st->base ||
		    (st->base->kind != TyChar && st->base->kind != TyUChar))
			error_at(c, n->span, "Pool.replace requires char[..]* destination");
		a1 = coerce_slice_arg(c, a1, c->types.type_char);
		a2 = coerce_slice_arg(c, a2, c->types.type_char);
		a3 = coerce_slice_arg(c, a3, c->types.type_char);
		nm = mk_rt_name(n->span, "__modc_pool_replace");
		call = node1(NdCall, n->span, nm);
		node_add(call, recv);
		node_add(call, a0);
		node_add(call, a1);
		node_add(call, a2);
		node_add(call, a3);
		call->type = c->types.type_bool;
		return call;
	}
	error_at(c, n->span, "no method named %s for Pool", method);
	n->type = c->types.type_void;
	return n;
}

// Rewrite a method call into an ordinary call with receiver as first arg.
static Node*
lower_method_call(Compiler* c, Node* n) {
	Node *recv, *nm, *call, **args;
	Symbol* sym;
	int i, nargs;
	int byval_ranged;

	if (n == NULL || n->a == NULL || n->a->kind != NdMethod)
		return n;
	recv = type_expr(c, n->a->a);
	if (recv == NULL || recv->type == NULL)
		return n;
	if (is_error(recv->type)) {
		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		return type_poison(c, n);
	}
	byval_ranged = is_ranged(recv->type);
	/* String literals / fixed arrays → const T[..] for by-value ranged methods. */
	if (!byval_ranged && !is_ptr(recv->type)) {
		Type* want = NULL;

		if (recv->kind == NdStr)
			want = type_ranged_full(c, c->types.type_char, 1, 0);
		else if (is_array(recv->type) && recv->type->base &&
			 (recv->type->base->kind == TyChar || recv->type->base->kind == TyUChar ||
			  is_aggr(recv->type->base) || is_arith(recv->type->base)))
			want = type_ranged_full(c, recv->type->base, !!recv->type->is_readonly, 0);
		if (want) {
			recv = maybe_ranged_conv(c, want, recv);
			byval_ranged = recv && is_ranged(recv->type);
		}
	}
	if (!byval_ranged && !is_ptr(recv->type)) {
		if (!recv->is_lvalue)
			error_at(c, n->span, "method call requires an lvalue receiver");
		recv = node1(NdAddr, n->span, recv);
		recv = type_expr(c, recv);
	}
	if (is_pool_type(c, recv->type))
		return lower_pool_method(c, n, recv, n->a->s);
	for (i = 0; i < n->children_len; i++)
		if (n->children[i])
			n->children[i] = type_expr(c, n->children[i]);
	nargs = n->children_len + 1;
	args = xmalloc((size_t)nargs * sizeof(Node*));
	args[0] = recv;
	for (i = 0; i < n->children_len; i++)
		args[i + 1] = n->children[i];
	sym = symbol_resolve_method_call(c, recv->type, n->a->s, args, nargs, n->span);
	free(args);
	if (sym == NULL)
		return n;
	if (sym->recv_type && is_ptr(sym->recv_type) &&
	    sym->recv_type->base && !is_ranged(sym->recv_type->base))
		recv = maybe_embed_upcast(c, sym->recv_type, recv);
	nm = node(NdName, n->span);
	nm->s = sym->name;
	nm->symbol = sym;
	nm->type = sym->type;
	mark_symbol_used(nm);
	call = node1(NdCall, n->span, nm);
	call->int_val = n->int_val;
	node_add(call, recv);
	for (i = 0; i < n->children_len; i++)
		node_add(call, n->children[i]);
	return type_expr_call(c, call);
}

// True when an argument carries const string/pointer/view qualification.
static int
arg_provides_const(Compiler* c, Node* arg) {
	Type* t;

	if (arg == NULL || arg->type == NULL)
		return 0;
	if (arg->kind == NdStr)
		return 1;
	t = arg->type;
	if (is_array(t) && t->is_readonly)
		return 1;
	if (is_ranged(t) && (t->is_readonly || t->is_poly))
		return 1;
	t = decay(c, t);
	if (is_ptr(t) && (t->is_readonly || t->is_poly))
		return 1;
	return 0;
}

// Bind const? return type from poly parameter argument constness.
// Result is const only when every const? parameter argument is const (AND).
static Type*
instantiate_poly_return(Compiler* c, Type* ft, Node** args, int nargs) {
	Type* ret;
	int i, as_const, saw_poly;

	if (ft == NULL || !is_func(ft))
		return ft ? ft->base : NULL;
	ret = ft->base;
	if (ret == NULL || !ret->is_poly)
		return ret;
	as_const = 1;
	saw_poly = 0;
	for (i = 0; i < ft->params_len && i < nargs; i++) {
		if (ft->params[i] == NULL || !ft->params[i]->is_poly)
			continue;
		saw_poly = 1;
		if (!arg_provides_const(c, args[i]))
			as_const = 0;
	}
	if (!saw_poly)
		return ret;
	if (is_ptr(ret)) {
		Type* p = type_ptr(c, ret->base);

		p->is_readonly = as_const;
		return p;
	}
	if (is_ranged(ret))
		return type_ranged_qual(c, ret->base, as_const);
	if (is_tuple(ret)) {
		Type* elts[16];
		char provides[16];
		Field* f;
		int n;

		n = 0;
		for (f = ret->fields; f && n < 16; f = f->next) {
			provides[n] = (char)!!f->provides;
			if (f->type && f->type->is_poly) {
				if (is_ptr(f->type)) {
					elts[n] = type_ptr(c, f->type->base);
					elts[n]->is_readonly = as_const;
				} else if (is_ranged(f->type))
					elts[n] = type_ranged_qual(c, f->type->base, as_const);
				else
					elts[n] = f->type;
			} else
				elts[n] = f->type;
			n++;
		}
		return type_tuple_full(c, elts, provides, n);
	}
	return ret;
}

// Type-check a call: overload resolution, builtins, methods, and arguments.
static Node*
type_expr_call(Compiler* c, Node* n) {
	Type* ft;
	char* bn = NULL;
	Symbol* osym;
	int i;

	if (n->type == NULL && n->children_len > MaxParams)
		error_at(c, n->span, "calls are limited to %d arguments", MaxParams);
	if (n->a && n->a->kind == NdMethod)
		return lower_method_call(c, n);
	/* Already-lowered runtime helpers keep their type (NdCall re-enters type_expr). */
	if (n->type && n->a && n->a->kind == NdName && n->a->s &&
	    strncmp(n->a->s, "__modc_", 7) == 0 && !n->a->symbol)
		return n;
	n->a = type_expr(c, n->a);
	if (is_error(n->a ? n->a->type : NULL)) {
		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		return type_poison(c, n);
	}
	if (n->a && n->a->kind == NdName && n->a->s && symbol_has_overload(c, n->a->s) && !n->int_val) {
		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		osym = symbol_resolve_overload(c, n->a->s, n->children, n->children_len, n->span);
		if (osym) {
			n->a->symbol = osym;
			n->a->type = osym->type;
			n->a->overload_pending = 0;
		} else {
			n->a->overload_pending = 0;
			return type_poison(c, n);
		}
		n->int_val = 1;
	}
	ft = n->a ? n->a->type : NULL;
	if (ft && is_ptr(ft) && is_func(ft->base))
		ft = ft->base;
	if (ft && is_func(ft) == 0 && n->a && n->a->kind == NdName && n->a->symbol)
		ft = n->a->symbol->type;
	if (n->a && n->a->kind == NdName && n->a->s)
		bn = n->a->s;
	if (bn && strcmp(bn, "__builtin_va_start") == 0) {
		n->type = c->types.type_void;
		return n;
	}
	if (bn && strcmp(bn, "__builtin_va_end") == 0) {
		n->type = c->types.type_void;
		return n;
	}
	if (bn && strcmp(bn, "__builtin_va_copy") == 0) {
		n->type = c->types.type_void;
		return n;
	}
	if (bn && strcmp(bn, "__builtin_va_arg") == 0) {
		if (n->children_len >= 2 && n->children[1] && n->children[1]->type && is_ptr(n->children[1]->type))
			n->type = n->children[1]->type->base;
		else
			n->type = c->types.type_int;
		return n;
	}
	/*
	 * Builtin free(x): T* → __modc_free; T[..] lvalue or T[..]* → __modc_release.
	 * Slice forms win even if <stdlib.h> declared free (C free cannot clear a header).
	 * Pointer forms defer to a user/header free when one is in scope (Go-style).
	 */
	if (bn && strcmp(bn, "free") == 0) {
		Node *sarg, *nm, *call;
		Type* st;

		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		if (n->children_len != 1) {
			error_at(c, n->span, "free() takes one argument");
			n->type = c->types.type_void;
			return n;
		}
		sarg = n->children[0];
		st = sarg ? sarg->type : NULL;
		if (st && is_ranged(st)) {
			if (!sarg->is_lvalue) {
				error_at(c, n->span, "free() on T[..] requires an lvalue");
				n->type = c->types.type_void;
				return n;
			}
			sarg = node1(NdAddr, n->span, sarg);
			sarg = type_expr(c, sarg);
			nm = mk_rt_name(n->span, "__modc_release");
			call = node1(NdCall, n->span, nm);
			node_add(call, sarg);
			call->type = c->types.type_void;
			return call;
		}
		if (st && is_ptr(st) && is_ranged(st->base)) {
			nm = mk_rt_name(n->span, "__modc_release");
			call = node1(NdCall, n->span, nm);
			node_add(call, sarg);
			call->type = c->types.type_void;
			return call;
		}
		if (st && is_ptr(st) && !(n->a && n->a->symbol)) {
			nm = mk_rt_name(n->span, "__modc_free");
			call = node1(NdCall, n->span, nm);
			node_add(call, sarg);
			call->type = c->types.type_void;
			return call;
		}
		if (st && is_ptr(st) && n->a && n->a->symbol)
			; /* fall through to declared free (e.g. stdlib) */
		else if (st && !is_error(st)) {
			error_at(c, n->span, "free() requires a T* or T[..]");
			n->type = c->types.type_void;
			return n;
		}
	}
	/* Heap alloc(T) / alloc(T, n) — user symbols named alloc win (Go-style). */
	if (bn && strcmp(bn, "alloc") == 0 && !(n->a && n->a->symbol)) {
		Node *targ, *narg, *esz, *nm, *call;
		Type* et;

		for (i = 0; i < n->children_len; i++)
			if (n->children[i] && n->children[i]->kind != NdTypeArg)
				n->children[i] = type_expr(c, n->children[i]);
		if (n->children_len != 1 && n->children_len != 2)
			error_at(c, n->span, "alloc takes (T) or (T, n)");
		targ = n->children_len > 0 ? n->children[0] : NULL;
		if (targ == NULL || targ->kind != NdTypeArg || targ->type == NULL) {
			error_at(c, n->span, "alloc requires a type as its first argument");
			n->type = type_ptr(c, c->types.type_void);
			return n;
		}
		et = targ->type;
		if (!alloc_type_ok(c, et, n->span)) {
			n->type = type_ptr(c, c->types.type_void);
			return n;
		}
		esz = mk_size_lit(c, n->span, type_size(c, et));
		if (n->children_len == 1) {
			nm = mk_rt_name(n->span, "__modc_alloc");
			call = node1(NdCall, n->span, nm);
			node_add(call, esz);
			call->type = type_ptr(c, et);
			return call;
		}
		narg = n->children[1];
		if (narg && narg->type && !is_int(narg->type) && !is_error(narg->type))
			error_at(c, n->span, "alloc count must be an integer");
		check_const_count_mul(c, n->span, narg, type_size(c, et));
		nm = mk_rt_name(n->span, "__modc_alloc_slice");
		call = node1(NdCall, n->span, nm);
		node_add(call, esz);
		node_add(call, narg);
		call->type = type_ranged(c, et);
		return call;
	}
	/* Heap T[..] builtins — user symbols named the same win (Go-style). */
	if (bn && !(n->a && n->a->symbol) &&
	    (strcmp(bn, "reserve") == 0 || strcmp(bn, "push") == 0 ||
	     strcmp(bn, "append") == 0 || strcmp(bn, "copy") == 0)) {
		Node *sarg, *a1, *esz, *nm, *call;
		Type *st, *et;
		const char* rt;

		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		if (strcmp(bn, "copy") == 0) {
			if (n->children_len != 2)
				error_at(c, n->span,
					 "copy() takes (T[..] dst, const T[..] src)");
			sarg = n->children_len > 0 ? n->children[0] : NULL;
			a1 = n->children_len > 1 ? n->children[1] : NULL;
			st = sarg ? sarg->type : NULL;
			if (st && is_ptr(st) && is_ranged(st->base))
				st = st->base;
			else if (st && is_array(st) && st->base)
				sarg = maybe_ranged_conv(c, type_ranged(c, st->base), sarg);
			st = sarg ? sarg->type : NULL;
			if (st && is_ptr(st) && is_ranged(st->base))
				st = st->base;
			if (!is_ranged(st) || st->base == NULL) {
				error_at(c, n->span, "copy() requires a T[..] destination");
				n->type = c->types.type_bool;
				return n;
			}
			if (st->is_readonly) {
				error_at(c, n->span, "cannot copy into a const T[..]");
				help_topic(c, "const");
			}
			et = st->base;
			/* Spill header pointer: T[..]* as-is, else &lvalue or by-value spill. */
			if (sarg && sarg->type && is_ptr(sarg->type) &&
			    is_ranged(sarg->type->base)) {
				/* already T[..]* */
			} else if (sarg && is_ranged(sarg->type) && sarg->is_lvalue) {
				sarg = node1(NdAddr, n->span, sarg);
				sarg = type_expr(c, sarg);
			}
			a1 = coerce_slice_arg(c, a1, et);
			esz = mk_size_lit(c, n->span, type_size(c, et));
			nm = mk_rt_name(n->span, "__modc_copy");
			call = node1(NdCall, n->span, nm);
			node_add(call, sarg);
			node_add(call, esz);
			node_add(call, a1);
			call->type = c->types.type_bool;
			return call;
		}
		if (strcmp(bn, "reserve") == 0) {
			if (n->children_len != 2)
				error_at(c, n->span, "reserve() takes (T[..]* s, size_t need)");
			rt = "__modc_reserve";
		} else if (strcmp(bn, "push") == 0) {
			if (n->children_len != 2)
				error_at(c, n->span, "push() takes (T[..]* s, T elem)");
			rt = "__modc_push";
		} else {
			if (n->children_len != 2)
				error_at(c, n->span, "append() takes (T[..]* s, const T[..] extra)");
			rt = "__modc_append";
		}
		sarg = n->children_len > 0 ? n->children[0] : NULL;
		a1 = n->children_len > 1 ? n->children[1] : NULL;
		st = sarg ? sarg->type : NULL;
		if (st && is_ptr(st))
			st = st->base;
		if (!is_ranged(st) || st->base == NULL) {
			error_at(c, n->span, "%s() requires a T[..]*", bn);
			n->type = c->types.type_bool;
			return n;
		}
		if (st->is_readonly) {
			error_at(c, n->span, "cannot grow a const T[..]");
			help_topic(c, "const");
		}
		et = st->base;
		esz = mk_size_lit(c, n->span, type_size(c, et));
		if (strcmp(bn, "append") == 0)
			a1 = coerce_slice_arg(c, a1, et);
		else if (strcmp(bn, "push") == 0 && a1 && a1->is_lvalue) {
			a1 = node1(NdAddr, n->span, a1);
			a1 = type_expr(c, a1);
		}
		nm = mk_rt_name(n->span, rt);
		call = node1(NdCall, n->span, nm);
		node_add(call, sarg);
		node_add(call, esz);
		node_add(call, a1);
		call->type = c->types.type_bool;
		return call;
	}
	/* User funcs/methods named len/cap/ranged/ptr/cstr win over the builtins. */
	if (bn && strcmp(bn, "ranged") == 0 && !(n->a && n->a->symbol)) {
		Node *x, *y, *z;
		Type *et, *pt;
		int64_t lv, cv;

		if (n->children_len == 1) {
			x = n->children[0];
			if (x && is_array(x->type) && x->type->len >= 0 && x->type->base) {
				n->type = type_ranged(c, x->type->base);
				return n;
			}
			if (x && x->kind == NdStr && x->type && x->type->base && (x->type->base->kind == TyChar || x->type->base->kind == TyUChar)) {
				n->type = type_ranged(c, x->type->base);
				return n;
			}
			error_at(c, n->span,
				 "ranged() with one argument requires a fixed array or string literal");
			n->type = type_ranged(c, c->types.type_int);
			return n;
		}
		if (n->children_len == 2 || n->children_len == 3) {
			x = n->children[0];
			y = n->children[1];
			z = n->children_len == 3 ? n->children[2] : NULL;
			/* Rebind: ranged(slice, len[, cap]) keeps the same base pointer. */
			if (x && is_ranged(x->type) && x->type->base) {
				et = x->type->base;
				if (y && y->type && !is_int(y->type))
					error_at(c, n->span, "ranged() length must be an integer");
				if (z && z->type && !is_int(z->type))
					error_at(c, n->span, "ranged() capacity must be an integer");
				if (z && eval_const(c, y, &lv) && eval_const(c, z, &cv) && lv > cv)
					error_at(c, n->span, "ranged() length exceeds capacity");
				n->children[0] = synth_ranged_ptr(c, x);
				n->type = type_ranged_qual(c, et,
							    x->type->is_readonly || x->type->is_poly);
				return n;
			}
			pt = x ? decay(c, x->type) : NULL;
			if (pt && is_ptr(pt) && pt->base) {
				et = pt->base;
				if (y && y->type && !is_int(y->type))
					error_at(c, n->span, "ranged() length must be an integer");
				if (z && z->type && !is_int(z->type))
					error_at(c, n->span, "ranged() capacity must be an integer");
				if (z && eval_const(c, y, &lv) && eval_const(c, z, &cv) && lv > cv)
					error_at(c, n->span, "ranged() length exceeds capacity");
				n->type = type_ranged(c, et);
				return n;
			}
			error_at(c, n->span,
				 "ranged() with two or three arguments requires a pointer or T[..]");
			n->type = type_ranged(c, c->types.type_int);
			return n;
		}
		error_at(c, n->span, "ranged() takes one, two, or three arguments");
		n->type = type_ranged(c, c->types.type_int);
		return n;
	}
	if (bn && strcmp(bn, "len") == 0 && !(n->a && n->a->symbol)) {
		Node* x;
		Type* lt;

		if (n->children_len != 1) {
			error_at(c, n->span, "len() takes one argument");
			n->type = c->types.type_ullong;
			return n;
		}
		if (n->children[0])
			n->children[0] = type_expr(c, n->children[0]);
		x = n->children[0];
		lt = x ? x->type : NULL;
		if (is_ranged(lt)) {
			n->type = c->types.type_ullong;
			return n;
		}
		if (is_array(lt) && lt->len >= 0) {
			n->type = c->types.type_ullong;
			return n;
		}
		if (x && x->kind == NdName && x->symbol && x->symbol->array_param && x->symbol->param_fixed_len >= 0) {
			n->type = c->types.type_ullong;
			return n;
		}
		{
			Type *ag, *rg;
			int er;

			ag = field_lhs(lt);
			er = ag ? anon_embed_unique_ranged(ag, &rg, NULL) : 0;
			if (er == 2) {
				error_at(c, n->span,
					 "ambiguous anonymous embed for len()");
				n->type = c->types.type_ullong;
				return n;
			}
			if (er == 1) {
				check_embed_ranged_null(c, n->span, x);
				n->type = c->types.type_ullong;
				return n;
			}
		}
		error_at(c, n->span, "len() requires a fixed or ranged array");
		n->type = c->types.type_ullong;
		return n;
	}
	if (bn && strcmp(bn, "cap") == 0 && !(n->a && n->a->symbol)) {
		Node* x;
		Type* lt;

		if (n->children_len != 1) {
			error_at(c, n->span, "cap() takes one argument");
			n->type = c->types.type_ullong;
			return n;
		}
		if (n->children[0])
			n->children[0] = type_expr(c, n->children[0]);
		x = n->children[0];
		lt = x ? x->type : NULL;
		if (is_ranged(lt)) {
			n->type = c->types.type_ullong;
			return n;
		}
		if (is_array(lt) && lt->len >= 0) {
			n->type = c->types.type_ullong;
			return n;
		}
		if (x && x->kind == NdName && x->symbol && x->symbol->array_param && x->symbol->param_fixed_len >= 0) {
			n->type = c->types.type_ullong;
			return n;
		}
		{
			Type *ag, *rg;
			int er;

			ag = field_lhs(lt);
			er = ag ? anon_embed_unique_ranged(ag, &rg, NULL) : 0;
			if (er == 2) {
				error_at(c, n->span,
					 "ambiguous anonymous embed for cap()");
				n->type = c->types.type_ullong;
				return n;
			}
			if (er == 1) {
				check_embed_ranged_null(c, n->span, x);
				n->type = c->types.type_ullong;
				return n;
			}
		}
		error_at(c, n->span, "cap() requires a fixed or ranged array");
		n->type = c->types.type_ullong;
		return n;
	}
	/* ptr(s) → T* base of a T[..] header (counted FFI; no length). */
	if (bn && strcmp(bn, "ptr") == 0 && !(n->a && n->a->symbol)) {
		Node* x;
		Type* lt;

		if (n->children_len != 1)
			error_at(c, n->span, "ptr() takes one argument");
		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		x = n->children_len > 0 ? n->children[0] : NULL;
		lt = x ? x->type : NULL;
		if (!is_ranged(lt) || !lt->base) {
			error_at(c, n->span, "ptr() requires T[..]");
			n->type = c->types.type_void_ptr;
			return n;
		}
		return synth_ranged_ptr(c, x);
	}
	/* Heap cstr(s) → char* (NUL C string). Literals lower to the backing address. */
	if (bn && strcmp(bn, "cstr") == 0 && !(n->a && n->a->symbol)) {
		Node *x, *nm, *call, *a0;
		Type* lt;

		if (n->children_len != 1)
			error_at(c, n->span, "cstr() takes one argument");
		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		x = n->children_len > 0 ? n->children[0] : NULL;
		lt = x ? x->type : NULL;
		if (x && x->kind == NdStr && lt && lt->base && is_char_elem(lt->base)) {
			/* Literal backing includes NUL — no alloc. */
			x = node1(NdCast, n->span, x);
			x->type = type_ptr(c, c->types.type_char);
			return type_expr(c, x);
		}
		if (lt && is_array(lt) && lt->base && is_char_elem(lt->base)) {
			/* Fixed char[N] decays to pointer (may not be NUL — caller asserts). */
			x = node1(NdCast, n->span, x);
			x->type = type_ptr(c, c->types.type_char);
			return type_expr(c, x);
		}
		if (!is_ranged(lt) || !lt->base || !is_char_elem(lt->base)) {
			error_at(c, n->span, "cstr() requires char[..]");
			n->type = type_ptr(c, c->types.type_char);
			return n;
		}
		nm = mk_rt_name(n->span, "__modc_cstr");
		call = node1(NdCall, n->span, nm);
		a0 = x;
		if (a0 && a0->is_lvalue) {
			a0 = node1(NdAddr, n->span, a0);
			a0 = type_expr(c, a0);
		}
		node_add(call, a0);
		call->type = type_ptr(c, c->types.type_char);
		return call;
	}
	/* libc string queries: length-aware when args are char[..] / literals.
	 * Intercept even when <string.h> bound the name — slice args must not
	 * fall through to const char* (banned decay). */
	if (bn && (strcmp(bn, "strlen") == 0 || strcmp(bn, "strcmp") == 0 ||
		   strcmp(bn, "strncmp") == 0 || strcmp(bn, "puts") == 0)) {
		Node *a, *b, *nn, *nm, *call;
		int all_slice = 1;

		for (i = 0; i < n->children_len; i++)
			if (n->children[i])
				n->children[i] = type_expr(c, n->children[i]);
		for (i = 0; i < n->children_len; i++) {
			a = n->children[i];
			if (strcmp(bn, "strncmp") == 0 && i == 2)
				continue;
			if (a == NULL || a->type == NULL) {
				all_slice = 0;
				break;
			}
			/* Literals and char[..] only — fixed char[N] keeps libc
			 * NUL-terminated semantics (buffer capacity ≠ string length). */
			if (a->kind == NdStr)
				continue;
			if (is_ranged(a->type) && is_char_elem(a->type->base))
				continue;
			all_slice = 0;
			break;
		}
		if (all_slice && strcmp(bn, "strlen") == 0 && n->children_len == 1) {
			a = n->children[0];
			/* Literals include a trailing NUL in type len; convert to
			 * char[..] so len matches C strlen / slice semantics. */
			if (a && !is_ranged(a->type))
				a = maybe_ranged_conv(c, type_ranged(c, c->types.type_char), a);
			call = node1(NdCall, n->span, mk_builtin_name(c, n->span, "len"));
			node_add(call, a);
			return type_expr(c, call);
		}
		if (all_slice && strcmp(bn, "strcmp") == 0 && n->children_len == 2) {
			nm = mk_rt_name(n->span, "__modc_strcmp_slice");
			call = node1(NdCall, n->span, nm);
			a = n->children[0];
			b = n->children[1];
			if (a && !is_ranged(a->type))
				a = maybe_ranged_conv(c, type_ranged(c, c->types.type_char), a);
			if (b && !is_ranged(b->type))
				b = maybe_ranged_conv(c, type_ranged(c, c->types.type_char), b);
			if (a && a->is_lvalue) {
				a = node1(NdAddr, n->span, a);
				a = type_expr(c, a);
			}
			if (b && b->is_lvalue) {
				b = node1(NdAddr, n->span, b);
				b = type_expr(c, b);
			}
			node_add(call, a);
			node_add(call, b);
			call->type = c->types.type_int;
			return call;
		}
		if (all_slice && strcmp(bn, "strncmp") == 0 && n->children_len == 3) {
			nm = mk_rt_name(n->span, "__modc_strncmp_slice");
			call = node1(NdCall, n->span, nm);
			a = n->children[0];
			b = n->children[1];
			nn = n->children[2];
			if (a && !is_ranged(a->type))
				a = maybe_ranged_conv(c, type_ranged(c, c->types.type_char), a);
			if (b && !is_ranged(b->type))
				b = maybe_ranged_conv(c, type_ranged(c, c->types.type_char), b);
			if (a && a->is_lvalue) {
				a = node1(NdAddr, n->span, a);
				a = type_expr(c, a);
			}
			if (b && b->is_lvalue) {
				b = node1(NdAddr, n->span, b);
				b = type_expr(c, b);
			}
			node_add(call, a);
			node_add(call, b);
			node_add(call, nn);
			call->type = c->types.type_int;
			return call;
		}
		if (all_slice && strcmp(bn, "puts") == 0 && n->children_len == 1) {
			nm = mk_rt_name(n->span, "__modc_puts_slice");
			call = node1(NdCall, n->span, nm);
			a = n->children[0];
			if (a && !is_ranged(a->type))
				a = maybe_ranged_conv(c, type_ranged(c, c->types.type_char), a);
			if (a && a->is_lvalue) {
				a = node1(NdAddr, n->span, a);
				a = type_expr(c, a);
			}
			node_add(call, a);
			call->type = c->types.type_int;
			return call;
		}
		/* Mixed / non-slice: fall through to ordinary C call (Rule 2 blocks slice→char*). */
	}
	if (ft && is_func(ft)) {
		if (n->type == NULL) {
			for (i = 0; i < n->children_len; i++)
				if (n->children[i] && n->children[i]->type == NULL)
					n->children[i] = type_expr(c, n->children[i]);
			for (i = 0; i < n->children_len; i++)
				if (n->children[i] && is_error(n->children[i]->type))
					return type_poison(c, n);
			check_call_args(c, n->span, ft, n->children, n->children_len,
					n->a && n->a->symbol && n->a->symbol->is_overload);
			check_deprecated_call(c, n);
			check_format_call(c, n, ft);
		}
		n->type = instantiate_poly_return(c, ft, n->children, n->children_len);
	} else if (ft && is_ptr(ft) && is_func(ft->base)) {
		if (n->type == NULL) {
			for (i = 0; i < n->children_len; i++)
				if (n->children[i] && n->children[i]->type == NULL)
					n->children[i] = type_expr(c, n->children[i]);
			for (i = 0; i < n->children_len; i++)
				if (n->children[i] && is_error(n->children[i]->type))
					return type_poison(c, n);
			check_call_args(c, n->span, ft->base, n->children, n->children_len,
					n->a && n->a->symbol && n->a->symbol->is_overload);
			check_deprecated_call(c, n);
			check_format_call(c, n, ft->base);
		}
		n->type = instantiate_poly_return(c, ft->base, n->children, n->children_len);
	} else {
		for (i = 0; i < n->children_len; i++)
			if (n->children[i] && n->children[i]->type == NULL)
				n->children[i] = type_expr(c, n->children[i]);
		if (n->type == NULL && user_source(c, n->span))
			error_at(c, n->span, "called object is not a function");
		return type_poison(c, n);
	}
	return n;
}

static int
is_tagged_enum(Type* t) {
	return t && t->kind == TyEnum && t->tag;
}

// Tagged enums compare only with their own type and do not support arithmetic.
static void
check_enum_binop(Compiler* c, Node* n, Type* lt, Type* rt) {
	int cmp;

	if (!user_source(c, n->span) || (!is_tagged_enum(lt) && !is_tagged_enum(rt)))
		return;
	if (n->op == PnAmpAmp || n->op == PnPipePipe)
		return; /* Keep existing scalar truthiness rules. */
	cmp = n->op == PnEqEq || n->op == PnBangEq || n->op == PnLt ||
	      n->op == PnGt || n->op == PnLe || n->op == PnGe;
	if (cmp) {
		if (!is_tagged_enum(lt) || !is_tagged_enum(rt) || !type_eq(lt, rt))
			error_at(c, n->span,
				 "enum comparison requires operands of the same enum type; cast explicitly");
		return;
	}
	error_at(c, n->span, "operator '%s' is not allowed on an enum; cast explicitly",
		 punct_spell(n->op));
}

static int
compatible_ptrs(Type* a, Type* b) {
	if (!is_ptr(a) || !is_ptr(b) || a->base == NULL || b->base == NULL)
		return 0;
	return type_eq(a, b) || a->base->kind == TyVoid || b->base->kind == TyVoid;
}

static void
bad_binary_operands(Compiler* c, Node* n) {
	if (user_source(c, n->span))
		error_at(c, n->span, "invalid operands to binary operator '%s'",
			 punct_spell(n->op));
}

// Type-check binary operators: usual arithmetic, pointers, comparisons, shifts.
static Node*
type_expr_bin(Compiler* c, Node* n) {
	Type *lt, *rt;
	int enum_chk, valid;

	enum_chk = n->type == NULL;
	n->a = type_expr(c, n->a);
	n->b = type_expr(c, n->b);
	if (is_error(n->a ? n->a->type : NULL) || is_error(n->b ? n->b->type : NULL))
		return type_poison(c, n);
	lt = n->a ? decay(c, n->a->type) : NULL;
	rt = n->b ? decay(c, n->b->type) : NULL;
	if (enum_chk)
		check_enum_binop(c, n, lt, rt);
	valid = 1;
	if (n->op == PnPlus) {
		if (is_ptr(lt) && is_int(rt)) {
			if (n->type == NULL)
				reject_void_ptr_arith(c, n->span, lt);
			n->type = lt;
		} else if (is_int(lt) && is_ptr(rt)) {
			if (n->type == NULL)
				reject_void_ptr_arith(c, n->span, rt);
			n->type = rt;
		} else if (is_arith(lt) && is_arith(rt)) {
			n->type = usual_arith(c, lt, rt);
			if (enum_chk)
				check_signed_ovf_bin(c, n->span, PnPlus, n->type, n->a, n->b);
		} else {
			valid = 0;
			n->type = c->types.type_error;
		}
	} else if (n->op == PnMinus) {
		if (compatible_ptrs(lt, rt)) {
			if (n->type == NULL) {
				reject_void_ptr_arith(c, n->span, lt);
				reject_void_ptr_arith(c, n->span, rt);
			}
			n->type = c->types.type_llong; /* ptrdiff_t: signed pointer-width */
		} else if (is_ptr(lt) && is_int(rt)) {
			if (n->type == NULL)
				reject_void_ptr_arith(c, n->span, lt);
			n->type = lt;
		} else if (is_arith(lt) && is_arith(rt)) {
			n->type = usual_arith(c, lt, rt);
			if (enum_chk)
				check_signed_ovf_bin(c, n->span, PnMinus, n->type, n->a, n->b);
		} else {
			valid = 0;
			n->type = c->types.type_error;
		}
	} else if (n->op == PnStar || n->op == PnSlash) {
		valid = is_arith(lt) && is_arith(rt);
		n->type = valid ? usual_arith(c, lt, rt) : c->types.type_error;
		if (enum_chk && valid && n->op == PnSlash)
			check_div_op(c, n->span, n->type, n->a, n->b);
		if (enum_chk && valid && n->op == PnStar)
			check_signed_ovf_bin(c, n->span, PnStar, n->type, n->a, n->b);
	} else if (n->op == PnPercent || n->op == PnAmp ||
		   n->op == PnPipe || n->op == PnCaret) {
		valid = is_int(lt) && is_int(rt);
		n->type = valid ? usual_arith(c, lt, rt) : c->types.type_error;
		if (enum_chk && valid && n->op == PnPercent)
			check_div_op(c, n->span, n->type, n->a, n->b);
	} else if (n->op == PnAmpAmp || n->op == PnPipePipe) {
		valid = is_scalar(lt) && is_scalar(rt);
		n->type = valid ? c->types.type_bool : c->types.type_error;
	} else if (n->op == PnEqEq || n->op == PnBangEq) {
		valid = (is_arith(lt) && is_arith(rt)) || compatible_ptrs(lt, rt) ||
			(is_ptr(lt) && is_null_expr(n->b)) ||
			(is_ptr(rt) && is_null_expr(n->a));
		n->type = valid ? c->types.type_bool : c->types.type_error;
	} else if (n->op == PnLt || n->op == PnGt || n->op == PnLe || n->op == PnGe) {
		valid = (is_arith(lt) && is_arith(rt)) || compatible_ptrs(lt, rt);
		if (n->type == NULL && valid)
			check_sign_compare(c, n->span, n->a, n->b);
		n->type = valid ? c->types.type_bool : c->types.type_error;
	} else if (n->op == PnShl || n->op == PnShr) {
		valid = is_int(lt) && is_int(rt);
		if (n->type == NULL && valid) {
			check_shift_count(c, n->span, lt, n->b);
			if (n->op == PnShl)
				check_signed_shl(c, n->span, lt, n->a, n->b);
		}
		n->type = valid ? promote(c, lt) : c->types.type_error;
	} else {
		valid = 0;
		n->type = c->types.type_error;
	}
	if (enum_chk && !valid)
		bad_binary_operands(c, n);
	return n;
}

/*
 * Object-level const (const int x / const field), not pointee/element const.
 * T* / T[..] is_readonly means the pointee/elements are const; the variable
 * itself may still be reassigned (p = q, v = other).
 */
static int
object_const(Type* t) {
	if (t == NULL || is_ptr(t) || is_ranged(t))
		return 0;
	return t->is_readonly;
}

// True when an lvalue is reached through a readonly pointer, const ranged view,
// or a const-qualified object / field.
static int
readonly_lvalue(Node* n) {
	Type* t;

	if (n == NULL)
		return 0;
	if (object_const(n->type))
		return 1;
	if (n->kind == NdDeref) {
		t = n->a ? n->a->type : NULL;
		return t && is_ptr(t) && (t->is_readonly || t->is_poly);
	}
	if (n->kind == NdIndex) {
		t = n->a ? n->a->type : NULL;
		if (t && is_ptr(t) && (t->is_readonly || t->is_poly))
			return 1;
		if (t && is_ranged(t) && (t->is_readonly || t->is_poly))
			return 1;
		t = n->b ? n->b->type : NULL;
		return t && is_ptr(t) && (t->is_readonly || t->is_poly);
	}
	if (n->kind == NdDot || n->kind == NdArrow) {
		t = n->a ? n->a->type : NULL;
		if (t && is_ptr(t) && (t->is_readonly || t->is_poly))
			return 1;
		/* const char[..].ptr is a const char * — writing *p is caught via ptr type */
		return readonly_lvalue(n->a);
	}
	if (n->kind == NdComma)
		return readonly_lvalue(n->b);
	return 0;
}

// Arrays, functions, readonly targets, and non-lvalues cannot be stored to.
static int
is_modifiable_lvalue(Node* n) {
	return n && n->is_lvalue && n->type && !is_array(n->type) &&
	       n->type->kind != TyFunc && !readonly_lvalue(n);
}

// Type-check compound and simple assignment with conversions and side checks.
static Node*
type_expr_assign(Compiler* c, Node* n) {
	int enum_chk, shift_chk, div_chk, void_arith_chk, ptr_arith, valid;

	enum_chk = n->type == NULL;
	shift_chk = (n->op == PnShlEq || n->op == PnShrEq) && n->type == NULL;
	div_chk = (n->op == PnSlashEq || n->op == PnPercentEq) && n->type == NULL;
	void_arith_chk = (n->op == PnPlusEq || n->op == PnMinusEq) && n->type == NULL;
	n->a = type_expr(c, n->a);
	n->b = type_expr(c, n->b);
	if (is_error(n->a ? n->a->type : NULL) || is_error(n->b ? n->b->type : NULL))
		return type_poison(c, n);
	n->type = n->a ? n->a->type : c->types.type_error;
	n->is_lvalue = 0;
	ptr_arith = n->a && is_ptr(n->a->type);
	if (enum_chk && n->a && !is_modifiable_lvalue(n->a)) {
		error_at(c, n->a->span, "left operand of assignment is not a modifiable lvalue");
		if (readonly_lvalue(n->a))
			help_topic(c, "const");
	}
	if (enum_chk && n->op != PnEq && user_source(c, n->span) &&
	    ((n->a && is_tagged_enum(n->a->type)) ||
	     (n->b && is_tagged_enum(n->b->type))))
		error_at(c, n->span,
			 "compound assignment with an enum operand is not allowed; cast explicitly");
	valid = 1;
	if (ptr_arith && n->op != PnEq) {
		if (n->op != PnPlusEq && n->op != PnMinusEq)
			error_at(c, n->span,
				 "only += and -= are allowed as pointer compound assignments");
		else if (!n->b || !is_int(n->b->type))
			error_at(c, n->span,
				 "pointer compound assignment requires an integer offset");
	} else if (n->a && n->a->type) {
		if (n->op == PnPlusEq || n->op == PnMinusEq ||
		    n->op == PnStarEq || n->op == PnSlashEq)
			valid = n->b && is_arith(n->a->type) && is_arith(n->b->type);
		else if (n->op == PnPercentEq || n->op == PnAmpEq ||
			 n->op == PnPipeEq || n->op == PnCaretEq ||
			 n->op == PnShlEq || n->op == PnShrEq)
			valid = n->b && is_int(n->a->type) && is_int(n->b->type);
		if (enum_chk && n->op != PnEq && !valid)
			error_at(c, n->span,
				 "invalid operands to compound assignment '%s'",
				 punct_spell(n->op));
		if (n->op == PnEq || valid) {
			n->b = apply_implicit_conversions(c, n->a->type, n->b);
			check_implicit_conv(c, n->span, n->a->type, n->b);
		}
	}
	if (void_arith_chk && n->a)
		reject_void_ptr_arith(c, n->span, decay(c, n->a->type));
	if (shift_chk) {
		check_shift_count(c, n->span, n->a ? n->a->type : NULL, n->b);
		if (n->op == PnShlEq)
			check_signed_shl(c, n->span, n->a ? n->a->type : NULL, n->a, n->b);
	}
	if (div_chk)
		check_div_op(c, n->span, n->a ? n->a->type : NULL, n->a, n->b);
	if (enum_chk && n->a && n->b &&
	    (n->op == PnPlusEq || n->op == PnMinusEq || n->op == PnStarEq)) {
		int bop = n->op == PnPlusEq ? PnPlus :
			  n->op == PnMinusEq ? PnMinus : PnStar;

		check_signed_ovf_bin(c, n->span, bop, n->a->type, n->a, n->b);
	}
	return n;
}

// Reject access to package-private fields from another package root.
static void
check_pkg_private_field(Compiler* c, Type* aggr, Field* f, Span sp) {
	char cur[1024];

	if (f == NULL || !f->pkg_private || aggr == NULL || aggr->pkg_root == NULL)
		return;
	if (c->paths.infile == NULL)
		return;
	pkg_file_root(c->paths.infile, cur, sizeof(cur));
	if (strcmp(cur, aggr->pkg_root) == 0)
		return;
	error_at(c, sp, "field '%s' is static (package-private)", f->name ? f->name : "");
}

// Type-check . / -> field access and attach field type and offset.
// T[..] headers are opaque: use len()/cap()/ranged(), not .len/.cap/.ptr.
static Node*
type_expr_field(Compiler* c, Node* n) {
	Type* lt;
	Field* f;
	int off;

	n->a = type_expr(c, n->a);
	if (is_error(n->a ? n->a->type : NULL))
		return type_poison(c, n);
	if (n->kind == NdArrow && user_source(c, n->span))
		error_at(c, n->span, "%%C uses '.' for field access; '->' is for headers");
	lt = field_lhs(n->a ? n->a->type : NULL);
	if (!n->is_synth && is_ranged(lt) && n->s &&
	    (strcmp(n->s, "ptr") == 0 || strcmp(n->s, "len") == 0 || strcmp(n->s, "cap") == 0) &&
	    user_source(c, n->span)) {
		error_at(c, n->span,
			 "T[..] is opaque; use ptr(), len(), cap(), or ranged() (not .%s)",
			 n->s);
		n->type = c->types.type_void_ptr;
		return n;
	}
	f = find_field(lt, n->s, &off);
	if (f == NULL) {
		error_at(c, n->span, "no field named %s", n->s ? n->s : "");
		return type_poison(c, n);
	}
	check_pkg_private_field(c, lt, f, n->span);
	n->type = f->type;
	n->int_val = off;
	n->is_lvalue = 1;
	return n;
}

// Main expression type checker: recurse by kind and set result types.
Node* type_expr(Compiler* c, Node* n) {
	Type *lt, *rt;
	int i, nk;
	Field* f;

	if (n == NULL)
		return n;
	if (n->type && is_error(n->type))
		return n;
	if (n->type && n->kind != NdCast && n->kind != NdSizeof && n->kind != NdSizeofT && n->kind != NdBin && n->kind != NdUn && n->kind != NdPost && n->kind != NdCall && n->kind != NdIndex && n->kind != NdAddr && n->kind != NdDeref && n->kind != NdAssign && n->kind != NdCond && n->kind != NdComma && n->kind != NdDot && n->kind != NdArrow && n->kind != NdTupleLit && n->kind != NdInit && n->kind != NdName) {
		/* NdName must reach the overload_pending mark below. */
		return n;
	}

	switch (n->kind) {
	case NdLit:
		return n;
	case NdStr:
		n->is_lvalue = 1;
		return n;
	case NdName:
		if (n->symbol)
			n->type = n->symbol->type;
		if (n->s && symbol_has_overload(c, n->s) &&
		    symbol_overload_candidates(c, n->s) > 1)
			n->overload_pending = 1;
		return n;
	case NdSizeofT:
		if (is_error(n->type))
			return type_poison(c, n);
		check_sizeof_complete(c, n->span, n->type);
		n->int_val = type_size(c, n->type);
		n->type = c->types.type_ullong;
		n->kind = NdLit;
		return n;
	case NdSizeof:
		n->a = type_expr(c, n->a);
		if (is_error(n->a ? n->a->type : NULL))
			return type_poison(c, n);
		if (n->a && n->a->kind == NdName && n->a->symbol && n->a->symbol->array_param && user_source(c, n->span) && n->a->symbol->param_fixed_len < 0)
			error_at(c, n->span,
				 "sizeof on array parameter '%s' is the size of a pointer",
				 n->a->symbol->name);
		mark_symbol_used(n->a);
		if (n->a)
			check_sizeof_complete(c, n->span, n->a->type);
		n->int_val = n->a && n->a->type ? type_size(c, n->a->type) : 0;
		n->type = c->types.type_ullong;
		n->kind = NdLit;
		n->a = NULL;
		return n;
	case NdCast:
		n->a = type_expr(c, n->a);
		if (is_error(n->a ? n->a->type : NULL) || is_error(n->type))
			return type_poison(c, n);
		if (n->a)
			n->a = maybe_resolve_overload_value(c, n->type, n->a);
		check_cast_ok(c, n);
		check_unnecessary_cast(c, NULL, n);
		if (n->type && is_ranged(n->type))
			n->a = apply_implicit_conversions(c, n->type, n->a);
		/* Explicit (void*)/(T*)slice: extract .ptr (char[..]→char* still banned). */
		if (n->type && is_ptr(n->type) && n->a)
			n->a = maybe_ranged_cast_ptr(c, n->type, n->a);
		if (n->type && n->type->kind == TyVoid)
			return n;
		return n;
	case NdAddr:
		nk = n->type == NULL;
		n->a = type_expr(c, n->a);
		if (is_error(n->a ? n->a->type : NULL))
			return type_poison(c, n);
		if (nk && n->a && !n->a->is_lvalue &&
		    (!n->a->type || n->a->type->kind != TyFunc))
			error_at(c, n->span, "address-of requires an lvalue or function");
		if (n->a && n->a->type) {
			n->type = type_ptr(c, n->a->type);
			/* const object / field / *const T* → const T* (pointee const). */
			if (readonly_lvalue(n->a))
				n->type->is_readonly = 1;
		}
		if (n->a && (n->a->overload_pending ||
			     (n->a->kind == NdName && n->a->s && symbol_has_overload(c, n->a->s) &&
			      symbol_overload_candidates(c, n->a->s) > 1)))
			n->overload_pending = 1;
		n->is_lvalue = 0;
		return n;
	case NdDeref:
		n->a = type_expr(c, n->a);
		if (is_error(n->a ? n->a->type : NULL))
			return type_poison(c, n);
		lt = n->a ? decay(c, n->a->type) : NULL;
		if (lt && is_ptr(lt)) {
			/* Ban *(p+i) / *(i+p) in .mc; bare *p stays allowed. */
			if (n->type == NULL && user_source(c, n->span) && n->a &&
			    n->a->kind == NdBin &&
			    (n->a->op == PnPlus || n->a->op == PnMinus)) {
				Type *ta = n->a->a ? decay(c, n->a->a->type) : NULL;
				Type *tb = n->a->b ? decay(c, n->a->b->type) : NULL;
				int ptr_int = (is_ptr(ta) && is_int(tb)) ||
					      (n->a->op == PnPlus && is_int(ta) && is_ptr(tb));
				if (ptr_int)
					error_at(c, n->span,
						 "cannot form *(p + i) on a raw pointer; use T[N], T[..], or ranged(p, n)");
			}
			n->type = lt->base;
			n->is_lvalue = 1;
		} else {
			error_at(c, n->span, "indirection requires a pointer");
			return type_poison(c, n);
		}
		return n;
	case NdUn:
		nk = n->type == NULL;
		n->a = type_expr(c, n->a);
		if (is_error(n->a ? n->a->type : NULL))
			return type_poison(c, n);
		if (n->op == PnBang) {
			if (nk && n->a && !is_scalar(decay(c, n->a->type)))
				error_at(c, n->span, "operator '!' requires a scalar operand");
			n->type = c->types.type_bool;
			return n;
		}
		if (n->type == NULL && n->a && is_tagged_enum(n->a->type) &&
		    user_source(c, n->span))
			error_at(c, n->span,
				 "operator '%s' is not allowed on an enum; cast explicitly",
				 punct_spell(n->op));
		if (n->op == PnPlusPlus || n->op == PnMinusMinus) {
			if (n->type == NULL && n->a && !is_modifiable_lvalue(n->a))
				error_at(c, n->span, "operator '%s' requires a modifiable lvalue",
					 punct_spell(n->op));
			if (n->type == NULL && n->a && n->a->type &&
			    !is_scalar(decay(c, n->a->type)))
				error_at(c, n->span, "operator '%s' requires a scalar operand",
					 punct_spell(n->op));
			if (n->type == NULL && n->a)
				reject_void_ptr_arith(c, n->span, decay(c, n->a->type));
			n->type = n->a ? n->a->type : c->types.type_error;
			n->is_lvalue = 0;
			return n;
		}
		if (nk && n->a &&
		    ((n->op == PnTilde && !is_int(n->a->type)) ||
		     ((n->op == PnPlus || n->op == PnMinus) &&
		      !is_arith(n->a->type)))) {
			error_at(c, n->span, "invalid operand to unary operator '%s'",
				 punct_spell(n->op));
			return type_poison(c, n);
		}
		n->type = n->a ? promote(c, n->a->type) : c->types.type_error;
		if (nk && n->op == PnMinus)
			check_signed_ovf_neg(c, n->span, n->type, n->a);
		return n;
	case NdPost:
		n->a = type_expr(c, n->a);
		if (is_error(n->a ? n->a->type : NULL))
			return type_poison(c, n);
		if (n->type == NULL && n->a && !is_modifiable_lvalue(n->a))
			error_at(c, n->span, "operator '%s' requires a modifiable lvalue",
				 punct_spell(n->op));
		if (n->type == NULL && n->a && n->a->type &&
		    !is_scalar(decay(c, n->a->type)))
			error_at(c, n->span, "operator '%s' requires a scalar operand",
				 punct_spell(n->op));
		if (n->type == NULL && n->a && is_tagged_enum(n->a->type) &&
		    user_source(c, n->span))
			error_at(c, n->span,
				 "operator '%s' is not allowed on an enum; cast explicitly",
				 punct_spell(n->op));
		if (n->type == NULL && n->a && (n->op == PnPlusPlus || n->op == PnMinusMinus))
			reject_void_ptr_arith(c, n->span, decay(c, n->a->type));
		n->type = n->a ? n->a->type : c->types.type_error;
		return n;
	case NdIndex:
		nk = n->type == NULL;
		n->a = type_expr(c, n->a);
		n->b = type_expr(c, n->b);
		if (is_error(n->a ? n->a->type : NULL) || is_error(n->b ? n->b->type : NULL))
			return type_poison(c, n);
		lt = n->a ? n->a->type : NULL;
		if (is_ranged(lt) && lt->base) {
			if (nk && n->b && !is_int(n->b->type))
				error_at(c, n->b->span, "array subscript must be an integer");
			n->type = lt->base;
			n->is_lvalue = 1;
			return n;
		}
		if (lt && (is_array(lt) || is_ptr(lt))) {
			if (nk)
				reject_void_ptr_arith(c, n->span, decay(c, lt));
			if (nk && n->b && !is_int(n->b->type))
				error_at(c, n->b->span, "array subscript must be an integer");
			/* .mc: index only T[N] / T[..]; raw T* and open T[] are banned. */
			if (nk && user_source(c, n->span) &&
			    (is_ptr(lt) || (is_array(lt) && lt->len < 0)))
				error_at(c, n->span,
					 "cannot index a raw pointer; use T[N], T[..], or ranged(p, n)");
			n->type = ptr_base(lt);
		} else if (n->b && n->b->type && (is_array(n->b->type) || is_ptr(n->b->type))) {
			if (nk)
				reject_void_ptr_arith(c, n->span, decay(c, n->b->type));
			if (nk && lt && !is_int(lt))
				error_at(c, n->a->span, "array subscript must be an integer");
			if (nk && user_source(c, n->span) &&
			    (is_ptr(n->b->type) ||
			     (is_array(n->b->type) && n->b->type->len < 0)))
				error_at(c, n->span,
					 "cannot index a raw pointer; use T[N], T[..], or ranged(p, n)");
			n->type = ptr_base(n->b->type);
		} else {
			error_at(c, n->span, "subscripted value is not an array or pointer");
			return type_poison(c, n);
		}
		n->is_lvalue = 1;
		return n;
	case NdSubrange: {
		Type* elem;
		int64_t lo, hi;

		n->a = type_expr(c, n->a);
		if (n->b)
			n->b = type_expr(c, n->b);
		if (n->c)
			n->c = type_expr(c, n->c);
		if (is_error(n->a ? n->a->type : NULL) || is_error(n->b ? n->b->type : NULL) ||
		    is_error(n->c ? n->c->type : NULL))
			return type_poison(c, n);
		lt = n->a ? n->a->type : NULL;
		elem = NULL;
		if (!is_ranged(lt) && !(lt && is_array(lt) && lt->base)) {
			Type *ag, *rg;
			int er;

			ag = field_lhs(lt);
			er = ag ? anon_embed_unique_ranged(ag, &rg, NULL) : 0;
			if (er == 2) {
				error_at(c, n->span,
					 "ambiguous anonymous embed subrange");
				n->type = type_ranged(c, c->types.type_int);
				return n;
			}
			if (er == 1 && rg) {
				check_embed_ranged_null(c, n->span, n->a);
				n->a = apply_implicit_conversions(c, rg, n->a);
				lt = n->a ? n->a->type : NULL;
			}
		}
		if (is_ranged(lt) && lt->base)
			elem = lt->base;
		else if (is_array(lt) && lt->base)
			elem = lt->base;
		else if (n->a && n->a->kind == NdName && n->a->symbol &&
			 n->a->symbol->array_param && n->a->symbol->param_fixed_len >= 0 &&
			 is_ptr(lt) && lt->base)
			elem = lt->base;
		else {
			error_at(c, n->span, "subrange requires a fixed or ranged array");
			n->type = type_ranged(c, c->types.type_int);
			return n;
		}
		if (n->b && n->b->type && !is_int(n->b->type))
			error_at(c, n->b->span, "subrange bound must be an integer");
		if (n->c && n->c->type && !is_int(n->c->type))
			error_at(c, n->c->span, "subrange bound must be an integer");
		if (n->b && n->c && eval_const(c, n->b, &lo) && eval_const(c, n->c, &hi) && lo > hi)
			error_at(c, n->span, "subrange start greater than end");
		n->type = type_ranged_qual(c, elem, (is_ranged(lt) && (lt->is_readonly || lt->is_poly)) ||
							 (is_array(lt) && lt->is_readonly) ||
							 (is_ptr(lt) && lt->is_readonly));
		n->is_lvalue = 0;
		return n;
	}
	case NdDot:
	case NdArrow:
		return type_expr_field(c, n);
	case NdMethod:
		n->a = type_expr(c, n->a);
		return n;
	case NdTupleLit:
		for (i = 0; i < n->children_len; i++)
			n->children[i] = type_expr(c, n->children[i]);
		nk = 0;
		for (f = n->type ? n->type->fields : NULL; f; f = f->next)
			nk++;
		if (n->children_len != nk)
			error_at(c, n->span, "tuple arity mismatch");
		for (f = n->type ? n->type->fields : NULL, i = 0; f && i < n->children_len; f = f->next, i++) {
			if (n->children[i] && n->children[i]->type) {
				n->children[i] = apply_implicit_conversions(c, f->type, n->children[i]);
				check_implicit_conv(c, n->span, f->type, n->children[i]);
			}
		}
		return n;
	case NdInit:
		/* Typed and validated in parse_cast; compound literals are lvalues. */
		if (is_error(n->type))
			return type_poison(c, n);
		n->is_lvalue = 1;
		return n;
	case NdCall:
		return type_expr_call(c, n);
	case NdBin:
		return type_expr_bin(c, n);
	case NdAssign:
		return type_expr_assign(c, n);
	case NdCond:
		nk = n->type == NULL;
		n->a = type_expr(c, n->a);
		n->b = type_expr(c, n->b);
		n->c = type_expr(c, n->c);
		if (is_error(n->a ? n->a->type : NULL) || is_error(n->b ? n->b->type : NULL) ||
		    is_error(n->c ? n->c->type : NULL))
			return type_poison(c, n);
		if (nk && n->a && !is_scalar(decay(c, n->a->type)))
			error_at(c, n->a->span,
				 "conditional expression requires a scalar condition");
		/*
		 * Mix of string literal and const char[..]: unify to const char[..]
		 * (two bare literals still decay to const char* below so
		 * `const char *p = cond ? "a" : "b"` keeps working).
		 */
		{
			int b_str = n->b && n->b->kind == NdStr && n->b->type &&
				    n->b->type->base && is_char_elem(n->b->type->base);
			int c_str = n->c && n->c->kind == NdStr && n->c->type &&
				    n->c->type->base && is_char_elem(n->c->type->base);
			int b_sl = n->b && is_ranged(n->b->type) && n->b->type->base &&
				   is_char_elem(n->b->type->base) &&
				   (n->b->type->is_readonly || n->b->type->is_poly);
			int c_sl = n->c && is_ranged(n->c->type) && n->c->type->base &&
				   is_char_elem(n->c->type->base) &&
				   (n->c->type->is_readonly || n->c->type->is_poly);

			if ((b_str || b_sl) && (c_str || c_sl) && (b_sl || c_sl)) {
				Type* sl = type_ranged_qual(c, c->types.type_char, 1);

				n->b = maybe_ranged_conv(c, sl, n->b);
				n->c = maybe_ranged_conv(c, sl, n->c);
				n->type = sl;
				return n;
			}
		}
		lt = n->b ? decay(c, n->b->type) : NULL;
		rt = n->c ? decay(c, n->c->type) : NULL;
		if (is_tagged_enum(lt) || is_tagged_enum(rt)) {
			if (is_tagged_enum(lt) && is_tagged_enum(rt) && type_eq(lt, rt))
				n->type = lt;
			else {
				if (n->type == NULL && user_source(c, n->span))
					error_at(c, n->span,
						 "conditional enum arms require the same enum type; cast explicitly");
				n->type = usual_arith(c, lt, rt);
			}
		} else if (lt && rt && is_arith(lt) && is_arith(rt))
			n->type = usual_arith(c, lt, rt);
		else if (compatible_ptrs(lt, rt)) {
			if (lt->base && lt->base->kind == TyVoid)
				n->type = lt;
			else if (rt->base && rt->base->kind == TyVoid)
				n->type = rt;
			else
				n->type = lt;
		} else if (is_ptr(lt) && is_null_expr(n->c))
			n->type = lt;
		else if (is_ptr(rt) && is_null_expr(n->b))
			n->type = rt;
		else if (lt && rt && type_eq(lt, rt))
			n->type = lt;
		else {
			if (nk && user_source(c, n->span))
				error_at(c, n->span,
					 "conditional expression arms have incompatible types");
			n->type = lt ? lt : (rt ? rt : c->types.type_int);
		}
		type_reject_pending_overload(c, n->b);
		type_reject_pending_overload(c, n->c);
		return n;
	case NdComma:
		n->a = type_expr(c, n->a);
		n->b = type_expr(c, n->b);
		if (is_error(n->a ? n->a->type : NULL) || is_error(n->b ? n->b->type : NULL))
			return type_poison(c, n);
		type_reject_pending_overload(c, n->a);
		/* Result arm may still be resolved by an outer typed context. */
		n->type = n->b ? n->b->type : c->types.type_error;
		if (n->b)
			n->overload_pending = n->b->overload_pending;
		return n;
	default:
		return n;
	}
}


static void mark_symbol_used_init(Initializer* in);

// Mark every NdName symbol in the subtree as used.
void
mark_symbol_used(Node* n) {
	int i;

	if (n == NULL)
		return;
	if (n->kind == NdName && n->symbol)
		n->symbol->used = 1;
	mark_symbol_used(n->a);
	mark_symbol_used(n->b);
	mark_symbol_used(n->c);
	for (i = 0; i < n->children_len; i++)
		mark_symbol_used(n->children[i]);
	if (n->init)
		mark_symbol_used_init(n->init);
}

// Mark symbols referenced from an initializer tree as used.
static void
mark_symbol_used_init(Initializer* in) {
	int i;

	if (in == NULL)
		return;
	mark_symbol_used(in->expr);
	for (i = 0; i < in->items_len; i++)
		mark_symbol_used_init(&in->items[i]);
}
