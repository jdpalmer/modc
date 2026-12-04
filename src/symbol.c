/*
 * Symbol table: define, lookup, overloads, methods, mangling.
 *
 * Compilation pipeline: lex → pp → parse → [type check] → emit → QBE
 * (symbols are defined during parse; resolved again in type_expr.)
 */
#include "ast.h"
#include <errno.h>
#include <stdlib.h>
#include "host_os.h"
#include <ctype.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdint.h>
#include <string.h>

// Rebuild the symbol hash table at capacity cap from the linked symbol list.
// symbols is newest-first; insert oldest→newest so buckets stay newest-first
// (shadowing relies on lookup seeing the innermost binding first).
static void
symbol_tab_rebuild(Compiler* c, int cap) {
	Symbol *s, **arr;
	unsigned i;
	int n, j;

	free(c->syms.symbol_tab);
	c->syms.symbol_tab = xmalloc((size_t)cap * sizeof(Symbol*));
	memset(c->syms.symbol_tab, 0, (size_t)cap * sizeof(Symbol*));
	c->syms.symbol_tab_cap = cap;
	n = 0;
	for (s = c->syms.symbols; s; s = s->next)
		n++;
	if (n == 0)
		return;
	arr = xmalloc((size_t)n * sizeof(Symbol*));
	j = 0;
	for (s = c->syms.symbols; s; s = s->next)
		arr[j++] = s;
	for (j = n - 1; j >= 0; j--) {
		s = arr[j];
		i = str_hash(s->name) & (unsigned)(cap - 1);
		s->hash_next = c->syms.symbol_tab[i];
		c->syms.symbol_tab[i] = s;
	}
	free(arr);
}

// Insert s into the symbol hash (s already linked on c->syms.symbols).
static void
symbol_tab_add(Compiler* c, Symbol* s) {
	unsigned i;

	if (s->block > 0 && s->kind != SkFunc) {
		s->scope_next = c->syms.block_symbols[s->block - 1];
		c->syms.block_symbols[s->block - 1] = s;
	}
	if (s->kind == SkVar && s->storage == StParam && s->owner) {
		s->param_next = s->owner->params;
		s->owner->params = s;
	}
	c->syms.symbols_len++;
	if (c->syms.symbol_tab_cap == 0 || c->syms.symbols_len * 2 >= c->syms.symbol_tab_cap) {
		symbol_tab_rebuild(c, c->syms.symbol_tab_cap ? c->syms.symbol_tab_cap * 2 : 1024);
		return;
	}
	i = str_hash(s->name) & (unsigned)(c->syms.symbol_tab_cap - 1);
	s->hash_next = c->syms.symbol_tab[i];
	c->syms.symbol_tab[i] = s;
}

static Symbol*
symbol_bucket(Compiler* c, const char* name) {
	unsigned i;

	if (name == NULL || c->syms.symbol_tab_cap == 0)
		return NULL;
	i = str_hash(name) & (unsigned)(c->syms.symbol_tab_cap - 1);
	return c->syms.symbol_tab[i];
}

// True if two .mc paths belong to the same package directory.
static int
symbol_same_package(const char* file_a, const char* file_b) {
	char ra[HOST_PATH_MAX], rb[HOST_PATH_MAX], aa[HOST_PATH_MAX], ab[HOST_PATH_MAX];

	if (file_a == NULL || file_b == NULL || file_a[0] == 0 || file_b[0] == 0)
		return 0;
	pkg_file_root(file_a, ra, sizeof(ra));
	pkg_file_root(file_b, rb, sizeof(rb));
	if (host_abspath(ra, aa, sizeof(aa)) != 0)
		snprintf(aa, sizeof(aa), "%s", ra);
	if (host_abspath(rb, ab, sizeof(ab)) != 0)
		snprintf(ab, sizeof(ab), "%s", rb);
	return strcmp(aa, ab) == 0;
}

// True if s is visible in the current block / including file.
// File-scope static is package-private: visible to .mc files in the same
// package directory, hidden from importers. Function-local static (block!=0)
// follows normal C visibility (block scope).
static int
symbol_visible(Compiler* c, Symbol* s) {
	if (s->block != 0) {
		if (s->dead)
			return 0;
		return s->block <= c->syms.block;
	}
	if (s->header) {
		if (c->paths.infile == NULL || s->home == NULL)
			return 0;
		return strcmp(c->paths.infile, s->home) == 0;
	}
	if (s->storage == StStatic && c->paths.infile != NULL && s->home != NULL) {
		if (!symbol_same_package(c->paths.infile, s->home))
			return 0;
	}
	return 1;
}

// Find the visible symbol by name in the current scope chain.
// Prefer the innermost binding (highest block) so file-scope names cannot
// beat parameters/locals after a hash-table rebuild reorders chains.
Symbol* symbol_lookup(Compiler* c, const char* name) {
	Symbol *s, *tag = NULL, *best = NULL;
	unsigned i;

	if (name == NULL || c->syms.symbol_tab_cap == 0)
		return NULL;
	i = str_hash(name) & (unsigned)(c->syms.symbol_tab_cap - 1);
	for (s = c->syms.symbol_tab[i]; s; s = s->hash_next) {
		if (s->hidden || s->dead || s->is_method || s->kind == SkLabel ||
		    strcmp(s->name, name) != 0)
			continue;
		if (!symbol_visible(c, s))
			continue;
		/* Header tag/func homonyms: ordinary lookup prefers the function/var. */
		if (s->kind == SkTag) {
			if (tag == NULL)
				tag = s;
			continue;
		}
		if (best == NULL || s->block > best->block)
			best = s;
	}
	return best ? best : tag;
}

// Find a visible struct/union/enum tag symbol.
Symbol* symbol_lookup_tag(Compiler* c, const char* name) {
	Symbol* s;
	unsigned i;

	if (name == NULL || c->syms.symbol_tab_cap == 0)
		return NULL;
	i = str_hash(name) & (unsigned)(c->syms.symbol_tab_cap - 1);
	for (s = c->syms.symbol_tab[i]; s; s = s->hash_next) {
		if (s->hidden || s->dead || s->kind != SkTag || strcmp(s->name, name) != 0)
			continue;
		if (symbol_visible(c, s))
			return s;
	}
	return NULL;
}

// Record defining file; header symbols are scoped to their home file.
// Exception: headers included from bridge.mc are the package C surface (host
// ABI), so those decls are package-visible and link to the host object.
static void
symbol_set_home(Compiler* c, Symbol* s, Span sp) {
	const char* f;
	const char* home;
	const char* base;

	if (s->block == 0 && !user_source(c, sp)) {
		home = c->paths.infile ? c->paths.infile : "";
		base = host_path_basename(home);
		if (strcmp(base, "bridge.mc") == 0) {
			s->header = 0;
			s->home = xstrdup(home);
			return;
		}
		s->header = 1;
		s->home = xstrdup(home);
		return;
	}
	s->header = 0;
	f = sp.file ? sp.file : c->paths.infile;
	s->home = xstrdup(f ? f : "");
}

// Headers may use C's tag/ordinary homonyms (e.g. struct if_nameindex +
// if_nameindex(), struct stat + stat()). User .mc keeps a single unified
// namespace with no clash.
static int
header_tag_homonym_ok(Compiler* c, Symbol* old, Span sp) {
	if (old == NULL)
		return 0;
	if (!(old->kind == SkTag || old->kind == SkFunc || old->kind == SkVar))
		return 0;
	/*
	 * The declaration being added is in a header: allow pairing with a
	 * same-spelling tag/func/var. Trust the new span (include tokens) even
	 * when the earlier tag's span.file was attributed to the includer.
	 */
	if (!user_source(c, sp))
		return 1;
	/* Tag defined in a header beside an existing ordinary name. */
	if (!user_source(c, old->span))
		return 1;
	return 0;
}

// Insert or update a symbol, handling tags, labels, shadowing, and redefs.
Symbol* symbol_define(Compiler* c, const char* name, int kind, Type* t, int storage, Span sp) {
	Symbol *old, *s;

	if (kind == SkTag) {
		old = symbol_lookup_tag(c, name);
		if (old && old->block == c->syms.block) {
			if (old->type && t && old->type != t && old->type->complete && t->complete)
				error_at(c, sp, "redefinition of %s", name);
			if (t)
				old->type = t;
			return old;
		}
		old = symbol_lookup(c, name);
		if (old && old->block == c->syms.block && old->kind != SkTag) {
			if (!header_tag_homonym_ok(c, old, sp) ||
			    (old->kind != SkFunc && old->kind != SkVar))
				error_at(c, sp, "redefinition of %s", name);
			/* else: header tag alongside ordinary name (C/C++ hiding). */
		}
		s = xmalloc(sizeof(*s));
		memset(s, 0, sizeof(*s));
		s->param_fixed_len = -1;
		s->name = xstrdup(name);
		s->kind = kind;
		s->type = t;
		s->storage = storage;
		s->block = c->syms.block;
		s->span = sp;
		s->shadow = old;
		symbol_set_home(c, s, sp);
		s->next = c->syms.symbols;
		c->syms.symbols = s;
		symbol_tab_add(c, s);
		return s;
	}
	if (kind == SkLabel) {
		if (c->syms.symbol_tab_cap) {
			unsigned i = str_hash(name) & (unsigned)(c->syms.symbol_tab_cap - 1);
			for (s = c->syms.symbol_tab[i]; s; s = s->hash_next) {
				if (s->kind == SkLabel && s->owner == c->syms.current_fn &&
				    strcmp(s->name, name) == 0) {
					s->block = 0;
					return s;
				}
			}
		}
		s = xmalloc(sizeof(*s));
		memset(s, 0, sizeof(*s));
		s->param_fixed_len = -1;
		s->name = xstrdup(name);
		s->kind = kind;
		s->type = t;
		s->storage = storage;
		s->block = 0;
		s->owner = c->syms.current_fn;
		s->span = sp;
		s->shadow = symbol_lookup(c, name);
		symbol_set_home(c, s, sp);
		s->next = c->syms.symbols;
		c->syms.symbols = s;
		symbol_tab_add(c, s);
		return s;
	}
	old = symbol_lookup(c, name);
	if (old && old->block == c->syms.block) {
		if (old->kind == SkLabel && kind == SkLabel)
			return old;
		if (kind == SkTypedef && old->kind == SkTypedef && !user_source(c, sp))
			return old; /* headers: allow repeated typedefs (CRT/SDK) */
		if (kind == SkTypedef && old->kind == SkTypedef && old->type && !old->type->complete) {
			old->type = t;
			return old; /* package stub typedef → real type */
		}
		if (kind == SkTypedef && old->kind == SkTypedef && t && old->type == t)
			return old;
		if (kind == SkTypedef && old->kind == SkTag && t && old->type == t)
			return old;
		if (kind == SkFunc && old->kind == SkFunc) {
			old->type = t ? t : old->type;
			if (storage == StNone && old->storage == StExtern)
				old->storage = StNone;
			return old;
		}
		if (kind == SkVar && old->kind == SkVar && old->block == 0) {
			if (storage != StExtern)
				old->storage = storage;
			if (t)
				old->type = t;
			return old;
		}
		/* Headers: ordinary name may share a tag's spelling (POSIX pattern). */
		if (old->kind == SkTag && (kind == SkVar || kind == SkFunc) &&
		    header_tag_homonym_ok(c, old, sp))
			goto create;
		error_at(c, sp, "redefinition of %s", name);
		return old;
	}
create:
	s = xmalloc(sizeof(*s));
	memset(s, 0, sizeof(*s));
	s->param_fixed_len = -1;
	s->name = xstrdup(name);
	s->kind = kind;
	s->type = t;
	s->storage = storage;
	s->block = c->syms.block;
	s->span = sp;
	s->owner = (kind == SkVar) ? c->syms.current_fn : NULL;
	s->shadow = old;
	symbol_set_home(c, s, sp);
	s->next = c->syms.symbols;
	c->syms.symbols = s;
	symbol_tab_add(c, s);
	if (kind == SkVar && old && old->kind == SkVar && c->syms.current_fn && old->owner == c->syms.current_fn && user_source(c, sp))
		error_at(c, sp, "'%s' shadows a previous declaration", name);
	return s;
}

// Append s to a mangled-name buffer, truncating if needed.
static void
mappend(char* buf, int* pos, int cap, const char* s) {
	int n;

	if (s == NULL || *pos >= cap - 1)
		return;
	n = (int)strlen(s);
	if (*pos + n >= cap)
		n = cap - 1 - *pos;
	memcpy(buf + *pos, s, n);
	*pos += n;
	buf[*pos] = 0;
}

// Encode a type as a short suffix for overload linker names.
// Must not use emit_id: set_func_linkname runs at define time, before emit.
static void
mangle_type(Type* t, char* buf, int* pos, int cap) {
	char tmp[40];
	const char* p;
	Field* f;

	if (t == NULL) {
		mappend(buf, pos, cap, "z");
		return;
	}
	/* T[..] — structural: element type + const/poly flags (not emit_id). */
	if (t->is_ranged) {
		mappend(buf, pos, cap, "R");
		if (t->is_readonly)
			mappend(buf, pos, cap, "K");
		if (t->is_poly)
			mappend(buf, pos, cap, "Y");
		mangle_type(t->base, buf, pos, cap);
		return;
	}
	switch (t->kind) {
	case TyVoid:
		mappend(buf, pos, cap, "v");
		break;
	case TyChar:
	case TyUChar:
		mappend(buf, pos, cap, "c");
		break;
	case TyShort:
		mappend(buf, pos, cap, "h");
		break;
	case TyUShort:
		mappend(buf, pos, cap, "H");
		break;
	case TyInt:
		mappend(buf, pos, cap, "i");
		break;
	case TyUInt:
		mappend(buf, pos, cap, "I");
		break;
	case TyLong:
		mappend(buf, pos, cap, "l");
		break;
	case TyULong:
		mappend(buf, pos, cap, "L");
		break;
	case TyLLong:
		mappend(buf, pos, cap, "q");
		break;
	case TyULLong:
		mappend(buf, pos, cap, "Q");
		break;
	case TyFloat:
		mappend(buf, pos, cap, "f");
		break;
	case TyDouble:
		mappend(buf, pos, cap, "d");
		break;
	case TyBool:
		mappend(buf, pos, cap, "b");
		break;
	case TyPtr:
		mappend(buf, pos, cap, "p");
		mangle_type(t->base, buf, pos, cap);
		break;
	case TyArray:
		/* Include length so T[N] and T[M] do not share a link suffix. */
		mappend(buf, pos, cap, "a");
		if (t->len >= 0)
			snprintf(tmp, sizeof(tmp), "%" PRId64, (int64_t)t->len);
		else
			snprintf(tmp, sizeof(tmp), "n");
		mappend(buf, pos, cap, tmp);
		mangle_type(t->base, buf, pos, cap);
		break;
	case TyStruct:
	case TyUnion:
		if (t->is_tuple) {
			mappend(buf, pos, cap, "T");
			for (f = t->fields; f; f = f->next)
				mangle_type(f->type, buf, pos, cap);
			break;
		}
		mappend(buf, pos, cap, t->kind == TyUnion ? "U" : "A");
		if (t->tag) {
			for (p = t->tag; *p; p++) {
				if (isalnum((unsigned char)*p)) {
					tmp[0] = *p;
					tmp[1] = 0;
					mappend(buf, pos, cap, tmp);
				}
			}
		} else {
			/* Anonymous: Type* distinguishes nominal aggregates (type_eq). */
			snprintf(tmp, sizeof(tmp), "x%lx",
				 (unsigned long)(uintptr_t)t);
			mappend(buf, pos, cap, tmp);
		}
		break;
	case TyEnum:
		mappend(buf, pos, cap, "e");
		if (t->tag) {
			for (p = t->tag; *p; p++) {
				if (isalnum((unsigned char)*p)) {
					tmp[0] = *p;
					tmp[1] = 0;
					mappend(buf, pos, cap, tmp);
				}
			}
		} else {
			snprintf(tmp, sizeof(tmp), "x%lx",
				 (unsigned long)(uintptr_t)t);
			mappend(buf, pos, cap, tmp);
		}
		break;
	case TyFunc:
		mappend(buf, pos, cap, "F");
		break;
	default:
		mappend(buf, pos, cap, "?");
		break;
	}
}

// Build name__mangled_param_types for overload discrimination at link time.
static void
mangle_func(const char* name, Type* fn, char* buf, int cap) {
	int i, pos;

	pos = 0;
	buf[0] = 0;
	mappend(buf, &pos, cap, name);
	mappend(buf, &pos, cap, "__");
	if (fn == NULL || !is_func(fn) || fn->params_len == 0)
		mappend(buf, &pos, cap, "v");
	else {
		for (i = 0; i < fn->params_len; i++) {
			if (i)
				mappend(buf, &pos, cap, "_");
			mangle_type(fn->params[i], buf, &pos, cap);
		}
	}
}

// Find an existing file-scope overload with the same name and signature.
static Symbol*
find_func_overload(Compiler* c, const char* name, Type* t) {
	Symbol* s;

	for (s = symbol_bucket(c, name); s; s = s->hash_next) {
		if (s->hidden || s->dead || s->is_method)
			continue;
		if (s->kind == SkFunc && s->block == 0 && s->is_overload && strcmp(s->name, name) == 0 &&
		    type_eq(s->type, t) && symbol_visible(c, s))
			return s;
	}
	return NULL;
}

/* Visible unmarked (C ABI) file-scope free function with this name, if any. */
static Symbol*
find_func_unmarked(Compiler* c, const char* name) {
	Symbol* s;

	for (s = symbol_bucket(c, name); s; s = s->hash_next) {
		if (s->hidden || s->dead || s->is_method)
			continue;
		if (s->kind == SkFunc && s->block == 0 && !s->is_overload && strcmp(s->name, name) == 0 &&
		    symbol_visible(c, s))
			return s;
	}
	return NULL;
}

/* Parameter lists match (arity, varargs, param types); return type ignored. */
static int
func_params_eq(Type* a, Type* b) {
	int i;

	if (a == NULL || b == NULL || !is_func(a) || !is_func(b))
		return 0;
	if (a->params_len != b->params_len || a->is_varargs != b->is_varargs)
		return 0;
	for (i = 0; i < a->params_len; i++)
		if (!type_eq(a->params[i], b->params[i]))
			return 0;
	return 1;
}

/* True if any visible overload of name shares this parameter list. */
static int
overload_params_taken(Compiler* c, const char* name, Type* t) {
	Symbol* s;

	for (s = symbol_bucket(c, name); s; s = s->hash_next) {
		if (s->hidden || s->dead || s->is_method)
			continue;
		if (s->kind != SkFunc || s->block != 0 || !s->is_overload || strcmp(s->name, name) != 0)
			continue;
		if (!symbol_visible(c, s))
			continue;
		if (func_params_eq(s->type, t))
			return 1;
	}
	return 0;
}

// True if linkname is already used by another visible symbol.
static int
linkname_taken(Compiler* c, const char* linkname) {
	Symbol* s;

	for (s = c->syms.symbols; s; s = s->next)
		if (!s->hidden && s->linkname && strcmp(s->linkname, linkname) == 0)
			return 1;
	return 0;
}

// Assign a unique mangled linkname to an overload entry.
static void
set_func_linkname(Compiler* c, Symbol* s, Span sp) {
	char buf[256];

	mangle_func(s->name, s->type, buf, sizeof(buf));
	if (linkname_taken(c, buf))
		error_at(c, sp, "linker name collision for overload %s", s->name);
	s->linkname = xstrdup(buf);
}

static int foreign_type_eq(Type* a, Type* b);

// Define or extend a function symbol; overloads get mangled linknames.
// At most one unmarked (C ABI) free function per name; further decls must be
// overload and must not reuse that parameter list.
Symbol* symbol_define_func(Compiler* c, const char* name, Type* t, int storage, Span sp, int isoverload) {
	Symbol *old, *s, *unmarked;

	if (isoverload && c->syms.block != 0) {
		error_at(c, sp, "overload functions must have file scope");
		isoverload = 0;
	}
	old = symbol_lookup(c, name);
	unmarked = (c->syms.block == 0) ? find_func_unmarked(c, name) : NULL;
	if (isoverload && c->syms.block == 0) {
		Symbol* ov;

		if (unmarked && func_params_eq(unmarked->type, t)) {
			error_at(c, sp,
				 "overload of %s collides with the unmarked C ABI declaration",
				 name);
			return unmarked;
		}
		ov = find_func_overload(c, name, t);
		if (ov) {
			ov->type = t ? t : ov->type;
			if (storage == StNone && ov->storage == StExtern)
				ov->storage = StNone;
			return ov;
		}
		goto create;
	}
	if (!isoverload && c->syms.block == 0 && unmarked) {
		/* Redeclaration of the C ABI entry. */
		if (unmarked->foreign_decl) {
			if (!foreign_type_eq(unmarked->type, t))
				error_at(c, sp, "conflicting foreign declaration of %s", name);
			return unmarked;
		}
		unmarked->type = t ? t : unmarked->type;
		if (storage == StNone && unmarked->storage == StExtern)
			unmarked->storage = StNone;
		return unmarked;
	}
	if (!isoverload && c->syms.block == 0 && overload_params_taken(c, name, t)) {
		error_at(c, sp,
			 "unmarked %s collides with an existing overload; keep one C ABI entry or use overload",
			 name);
		/* Still create so later lookups see something. */
		goto create;
	}
	if (old && old->block == c->syms.block) {
		if (old->kind == SkFunc) {
			/* Lookup may return an overload; unmarked creation is above. */
			if (old->is_overload)
				goto create;
			old->type = t ? t : old->type;
			if (storage == StNone && old->storage == StExtern)
				old->storage = StNone;
			return old;
		}
		if (old->kind == SkTag && header_tag_homonym_ok(c, old, sp))
			goto create;
		error_at(c, sp, "redefinition of %s", name);
		return old;
	}
create:
	s = xmalloc(sizeof(*s));
	memset(s, 0, sizeof(*s));
	s->param_fixed_len = -1;
	s->name = xstrdup(name);
	s->kind = SkFunc;
	s->type = t;
	s->storage = storage;
	s->block = c->syms.block;
	s->span = sp;
	s->is_overload = isoverload;
	s->shadow = old;
	symbol_set_home(c, s, sp);
	s->next = c->syms.symbols;
	c->syms.symbols = s;
	symbol_tab_add(c, s);
	if (isoverload)
		set_func_linkname(c, s, sp);
	return s;
}

static int
foreign_type_eq(Type* a, Type* b) {
	int i;

	if (!type_eq_qual(a, b))
		return 0;
	for (i = 0; i < a->params_len; i++) {
		if ((a->param_retains ? a->param_retains[i] : 0) !=
		    (b->param_retains ? b->param_retains[i] : 0) ||
		    (a->param_releases ? a->param_releases[i] : 0) !=
		    (b->param_releases ? b->param_releases[i] : 0) ||
		    (a->param_borrows ? a->param_borrows[i] : 0) !=
		    (b->param_borrows ? b->param_borrows[i] : 0) ||
		    (a->param_region ? a->param_region[i] : 0) !=
		    (b->param_region ? b->param_region[i] : 0))
			return 0;
	}
	return 1;
}

Symbol*
symbol_declare_foreign_func(Compiler* c, const char* name, Type* t, Span sp) {
	Symbol *s, *same_file;

	same_file = NULL;
	for (s = symbol_bucket(c, name); s; s = s->hash_next) {
		if (s->hidden || s->dead || s->kind != SkFunc || s->block != 0 ||
		    s->is_method || strcmp(s->name, name) != 0)
			continue;
		if (!s->header) {
			error_at(c, sp, "foreign declaration of %s conflicts with a package function", name);
			return s;
		}
		if ((s->foreign_decl || symbol_visible(c, s)) && !foreign_type_eq(s->type, t)) {
			error_at(c, sp, "conflicting foreign declaration of %s", name);
			return s;
		}
		if (symbol_visible(c, s))
			same_file = s;
	}
	if (same_file) {
		if (same_file->defined || same_file->storage == StStatic) {
			error_at(c, sp, "foreign declaration of %s conflicts with a function definition", name);
			return same_file;
		}
		same_file->foreign_decl = 1;
		return same_file;
	}
	s = symbol_define_func(c, name, t, StExtern, sp, 0);
	s->header = 1;
	s->foreign_decl = 1;
	return s;
}

void
symbol_check_foreign_definition(Compiler* c, const char* name, Span sp) {
	Symbol* s;

	for (s = symbol_bucket(c, name); s; s = s->hash_next)
		if (!s->hidden && !s->dead && s->foreign_decl && s->kind == SkFunc &&
		    strcmp(s->name, name) == 0) {
			error_at(c, sp, "package function %s conflicts with a foreign declaration", name);
			return;
		}
}

static int overload_score(Compiler* c, Type* fn, Node** args, int args_len);

// Append alphanumeric characters of s as lowercase (for method mangling).
static void
mangle_lower(const char* s, char* buf, int* pos, int cap) {
	const char* p;
	char ch[2];

	for (p = s; p && *p; p++) {
		if (!isalnum((unsigned char)*p))
			continue;
		ch[0] = (char)tolower((unsigned char)*p);
		ch[1] = 0;
		mappend(buf, pos, cap, ch);
	}
}

/* Named-struct path: pkg_tag_method__params. Ranged: pkg_{mangle_type(recv)}_method__params. */
static void
mangle_method(const char* pkg, Type* recv, const char* tag, const char* method, Type* fn, char* buf, int cap) {
	int pos, i;
	int ranged;

	pos = 0;
	buf[0] = 0;
	ranged = recv && (is_ranged(recv) || (is_ptr(recv) && recv->base && is_ranged(recv->base)));
	if (pkg && pkg[0])
		mappend(buf, &pos, cap, pkg);
	if (ranged) {
		if (pos > 0)
			mappend(buf, &pos, cap, "_");
		mangle_type(recv, buf, &pos, cap);
	} else if (tag && tag[0]) {
		if (pos > 0)
			mappend(buf, &pos, cap, "_");
		mangle_lower(tag, buf, &pos, cap);
	}
	if (method && method[0]) {
		if (pos > 0)
			mappend(buf, &pos, cap, "_");
		mappend(buf, &pos, cap, method);
	}
	mappend(buf, &pos, cap, "__");
	/* Receiver is in the prefix; mangle only the remaining parameters. */
	if (fn == NULL || !is_func(fn) || fn->params_len <= 1)
		mappend(buf, &pos, cap, "v");
	else {
		for (i = 1; i < fn->params_len; i++) {
			if (i > 1)
				mappend(buf, &pos, cap, "_");
			mangle_type(fn->params[i], buf, &pos, cap);
		}
	}
}

static int
method_recv_match(Symbol* s, Type* recv, const char* recv_tag) {
	if (s == NULL)
		return 0;
	if (recv_tag && recv_tag[0] && s->recv_tag && s->recv_tag[0])
		return strcmp(s->recv_tag, recv_tag) == 0;
	if (recv && s->recv_type)
		return type_eq(s->recv_type, recv);
	return 0;
}

// Find a file-scope method with matching receiver and exact signature.
Symbol* symbol_find_method(Compiler* c, Type* recv, const char* recv_tag, const char* name, Type* t) {
	Symbol* s;

	if (name == NULL)
		return NULL;
	for (s = c->syms.symbols; s; s = s->next) {
		if (s->hidden || s->dead || !s->is_method || s->block != 0)
			continue;
		if (!method_recv_match(s, recv, recv_tag))
			continue;
		if (strcmp(s->name, name) != 0)
			continue;
		if (t && s->type && !type_eq(s->type, t))
			continue;
		if (symbol_visible(c, s))
			return s;
	}
	return NULL;
}

// Score methods on recv_tag named method; set any_out if the name exists.
static Symbol*
resolve_methods_on_tag(Compiler* c, const char* recv_tag, const char* method,
		       Node** args, int args_len, Span sp, int* any_out) {
	Symbol *s, *best;
	int score, bestscore, any;

	best = NULL;
	bestscore = -1;
	any = 0;
	for (s = c->syms.symbols; s; s = s->next) {
		if (s->hidden || s->dead || !s->is_method || s->block != 0)
			continue;
		if (s->recv_tag == NULL || strcmp(s->recv_tag, recv_tag) != 0)
			continue;
		if (strcmp(s->name, method) != 0)
			continue;
		if (!symbol_visible(c, s))
			continue;
		any = 1;
		score = overload_score(c, s->type, args, args_len);
		if (score < 0)
			continue;
		if (score > bestscore) {
			best = s;
			bestscore = score;
		} else if (score == bestscore && best) {
			error_at(c, sp, "ambiguous call to method %s", method);
			if (any_out)
				*any_out = any;
			return NULL;
		}
	}
	if (any_out)
		*any_out = any;
	return best;
}

/* Score ranged (T[..] / T[..]*) methods by overload; set any_out if name exists. */
static Symbol*
resolve_methods_ranged(Compiler* c, const char* method, Node** args, int args_len, Span sp, int* any_out) {
	Symbol *s, *best;
	Type* rt;
	int score, bestscore, any;

	best = NULL;
	bestscore = -1;
	any = 0;
	for (s = c->syms.symbols; s; s = s->next) {
		if (s->hidden || s->dead || !s->is_method || s->block != 0)
			continue;
		if (strcmp(s->name, method) != 0)
			continue;
		rt = s->recv_type;
		if (rt == NULL)
			continue;
		if (!(is_ranged(rt) || (is_ptr(rt) && rt->base && is_ranged(rt->base))))
			continue;
		if (!symbol_visible(c, s))
			continue;
		any = 1;
		score = overload_score(c, s->type, args, args_len);
		if (score < 0)
			continue;
		if (score > bestscore) {
			best = s;
			bestscore = score;
		} else if (score == bestscore && best) {
			error_at(c, sp, "ambiguous call to method %s", method);
			if (any_out)
				*any_out = any;
			return NULL;
		}
	}
	if (any_out)
		*any_out = any;
	return best;
}

// Resolve a method call on recv_ty, including anonymous-embed upcast.
Symbol* symbol_resolve_method_call(Compiler* c, Type* recv_ty, const char* method,
				   Node** args, int args_len, Span sp) {
	Type* ag;
	Symbol *best, *ts, *tagsym;
	const char* hit_tag;
	int any;

	if (method == NULL)
		return NULL;
	ag = recv_ty;
	if (is_ptr(ag))
		ag = ag->base;
	if (ag == NULL) {
		error_at(c, sp, "method call requires a struct pointer or T[..] receiver");
		return NULL;
	}
	if (is_ranged(ag) || is_ranged(recv_ty)) {
		best = resolve_methods_ranged(c, method, args, args_len, sp, &any);
		if (any) {
			if (best == NULL)
				error_at(c, sp, "no matching overload for method %s", method);
			return best;
		}
		error_at(c, sp, "no method named %s for receiver type", method);
		return NULL;
	}
	if (!is_aggr(ag) || ag->tag == NULL) {
		error_at(c, sp, "method call requires a struct pointer or T[..] receiver");
		return NULL;
	}
	best = resolve_methods_on_tag(c, ag->tag, method, args, args_len, sp, &any);
	if (any) {
		if (best == NULL)
			error_at(c, sp, "no matching overload for method %s", method);
		return best;
	}
	hit_tag = NULL;
	for (ts = c->syms.symbols; ts; ts = ts->next) {
		if (ts->hidden || ts->dead || !ts->is_method || ts->block != 0)
			continue;
		if (strcmp(ts->name, method) != 0 || ts->recv_tag == NULL)
			continue;
		if (!symbol_visible(c, ts))
			continue;
		tagsym = symbol_lookup_tag(c, ts->recv_tag);
		if (tagsym == NULL || tagsym->type == NULL || tagsym->type->kind != ag->kind)
			continue;
		if (anon_embed_offset(ag, tagsym->type, NULL) != 1)
			continue;
		if (hit_tag && strcmp(hit_tag, ts->recv_tag) != 0) {
			error_at(c, sp, "ambiguous method %s for receiver", method);
			return NULL;
		}
		hit_tag = ts->recv_tag;
	}
	if (hit_tag == NULL) {
		error_at(c, sp, "no method named %s for receiver type", method);
		return NULL;
	}
	best = resolve_methods_on_tag(c, hit_tag, method, args, args_len, sp, &any);
	if (best == NULL)
		error_at(c, sp, any ? "no matching overload for method %s" : "no method named %s for receiver type",
			 method);
	return best;
}

// Define a method; linkname is pkg_typename_method__params (always-suffixed).
Symbol* symbol_define_method(Compiler* c, const char* name, Type* recv, const char* recv_tag, Type* t, int storage, Span sp) {
	Symbol *old, *s;
	char pkg[128], buf[256];
	Type* rt;
	int ranged;

	if (c->syms.block != 0) {
		error_at(c, sp, "methods must have file scope");
		return NULL;
	}
	ranged = recv && (is_ranged(recv) || (is_ptr(recv) && recv->base && is_ranged(recv->base)));
	if (recv == NULL ||
	    (!ranged && (recv_tag == NULL || !is_ptr(recv) || recv->base == NULL || !is_aggr(recv->base) || is_ranged(recv->base)))) {
		error_at(c, sp, "method receiver must be T*, T[..], or T[..]*");
		help_topic(c, "methods");
		return NULL;
	}
	rt = is_ptr(recv) ? recv->base : recv;
	if (rt && rt->pkg_private)
		storage = StStatic;
	if (rt && find_field(rt, name, NULL)) {
		if (recv_tag && recv_tag[0])
			error_at(c, sp, "method name %s conflicts with field on %s", name, recv_tag);
		else
			error_at(c, sp, "method name %s conflicts with field on T[..]", name);
	}
	old = symbol_find_method(c, recv, recv_tag, name, t);
	if (old && t && old->type && type_eq(old->type, t)) {
		old->type = t;
		if (storage == StNone && old->storage == StExtern)
			old->storage = StNone;
		return old;
	}
	pkg[0] = 0;
	/* Named types: origin package of T. Ranged: defining package. */
	if (!ranged && rt && rt->pkg_root && rt->pkg_root[0])
		pkg_mangle_from_root(rt->pkg_root, pkg, sizeof(pkg));
	if (pkg[0] == 0)
		pkg_mangle_from_file(c->paths.infile ? c->paths.infile : sp.file, pkg, sizeof(pkg));
	if (pkg[0] == 0)
		snprintf(pkg, sizeof(pkg), "main");
	mangle_method(pkg, recv, recv_tag, name, t, buf, sizeof(buf));
	if (linkname_taken(c, buf))
		error_at(c, sp, "linker name collision for method %s", name);
	s = xmalloc(sizeof(*s));
	memset(s, 0, sizeof(*s));
	s->param_fixed_len = -1;
	s->name = xstrdup(name);
	s->kind = SkFunc;
	s->type = t;
	s->storage = storage;
	s->block = 0;
	s->span = sp;
	s->is_method = 1;
	s->recv_type = recv;
	s->recv_tag = recv_tag && recv_tag[0] ? xstrdup(recv_tag) : NULL;
	s->linkname = xstrdup(buf);
	s->shadow = symbol_lookup(c, name);
	symbol_set_home(c, s, sp);
	s->next = c->syms.symbols;
	c->syms.symbols = s;
	symbol_tab_add(c, s);
	return s;
}

// True if name has at least one file-scope overload entry.
int symbol_has_overload(Compiler* c, const char* name) {
	Symbol* s;

	for (s = symbol_bucket(c, name); s; s = s->hash_next)
		if (!s->hidden && !s->dead && s->kind == SkFunc && s->block == 0 && s->is_overload && strcmp(s->name, name) == 0)
			return 1;
	return 0;
}

// Rank how well an argument matches a ranged parameter (exact > array/string).
static int
overload_ranged_score(Type* param, Type* argty, Node* expr) {
	if (param == NULL)
		return 0;
	if (argty == NULL) {
		if (is_ranged(param) && expr && expr->kind == NdStr && param->base &&
		    (param->base->kind == TyChar || param->base->kind == TyUChar)) {
			if (!param->is_readonly && !param->is_poly)
				return 0;
			return 1;
		}
		return 0;
	}
	if (is_ranged(param) && is_ranged(argty) && param->base && argty->base &&
	    type_eq(param->base, argty->base)) {
		/* const? accepts const or mutable; plain const rejects mutable→const only the other way */
		if (param->is_poly)
			return 2;
		if (argty->is_readonly && !param->is_readonly)
			return 0;
		return 2;
	}
	if (is_ranged(param) && is_array(argty) && argty->len >= 0 && param->base && type_eq(param->base, argty->base)) {
		if (argty->is_readonly && !param->is_readonly && !param->is_poly)
			return 0;
		return 1;
	}
	if (is_ranged(param) && expr && expr->kind == NdStr && param->base && (param->base->kind == TyChar || param->base->kind == TyUChar)) {
		if (!param->is_readonly && !param->is_poly)
			return 0;
		return 1;
	}
	return 0;
}

// Per-argument match quality for overload resolution (0 means no match).
static int
overload_arg_score(Compiler* c, Type* param, Type* argty, Node* expr) {
	Type *p, *a;
	int rs;

	if (param == NULL)
		return 0;
	p = decay(c, param);
	if (is_ptr(p) && is_null_expr(expr))
		return 1;
	if (argty == NULL) {
		rs = overload_ranged_score(param, argty, expr);
		return rs;
	}
	if (type_eq(param, argty))
		return 2;
	rs = overload_ranged_score(param, argty, expr);
	if (rs != 0)
		return rs;
	if (is_aggr(param) && is_aggr(argty) && !type_eq(param, argty) && anon_embed_offset(argty, param, NULL) == 1)
		return 1;
	a = decay(c, argty);
	p = decay(c, param);
	if (type_eq(p, a))
		return 2;
	if (a->kind == TyFloat && p->kind == TyDouble)
		return 1;
	if (is_int(a) && is_int(p)) {
		Type* ip;

		ip = promote(c, a);
		if (type_eq(p, ip))
			return 1;
		if (p->kind == TyLong && (ip->kind == TyInt || ip->kind == TyUInt))
			return 1;
		if (p->kind == TyULong && (ip->kind == TyInt || ip->kind == TyUInt))
			return 1;
		if (p->kind == TyLLong && (ip->kind == TyInt || ip->kind == TyUInt))
			return 1;
		if (p->kind == TyULLong && (ip->kind == TyInt || ip->kind == TyUInt))
			return 1;
		if (p->kind == TyUInt && ip->kind == TyInt)
			return 1;
	}
	if (is_ptr(p) && is_ptr(a) && type_eq(p->base, a->base))
		return 2;
	if (is_ptr(p) && is_ptr(a) && is_aggr(a->base) && is_aggr(p->base) && anon_embed_offset(a->base, p->base, NULL) == 1)
		return 1;
	if (is_ptr(p) && argty->kind == TyArray && type_eq(p->base, argty->base))
		return 1;
	return 0;
}

// Sum of per-arg scores; -1 if arity or any argument fails to match.
static int
overload_score(Compiler* c, Type* fn, Node** args, int args_len) {
	int i, score, need;

	if (fn == NULL || !is_func(fn))
		return -1;
	if (fn->is_varargs) {
		if (args_len < fn->params_len)
			return -1;
		need = fn->params_len;
	} else if (args_len != fn->params_len)
		return -1;
	else
		need = fn->params_len;
	score = 0;
	for (i = 0; i < need; i++) {
		Type* argty;
		int as;

		argty = args[i] ? args[i]->type : NULL;
		as = overload_arg_score(c, fn->params[i], argty, args[i]);
		if (as == 0)
			return -1;
		score += as;
	}
	return score;
}

// Pick the best overload by score; error on ambiguity or no match.
// Candidates are all file-scope free functions of this name: unmarked C ABI
// entry (if any) plus every overload.
Symbol* symbol_resolve_overload(Compiler* c, const char* name, Node** args, int args_len, Span sp) {
	Symbol *s, *best;
	Symbol* unmarked;
	int score, bestscore;

	unmarked = find_func_unmarked(c, name);
	best = NULL;
	bestscore = -1;
	for (s = symbol_bucket(c, name); s; s = s->hash_next) {
		if (s->kind != SkFunc || s->block != 0 || s->is_method || s->hidden || s->dead ||
		    strcmp(s->name, name) != 0)
			continue;
		if (!symbol_visible(c, s))
			continue;
		if (!s->is_overload && unmarked != s)
			continue;
		score = overload_score(c, s->type, args, args_len);
		if (score < 0)
			continue;
		if (score > bestscore) {
			best = s;
			bestscore = score;
		} else if (score == bestscore && best) {
			error_at(c, sp, "ambiguous call to overloaded %s", name);
			return NULL;
		}
	}
	if (best == NULL)
		error_at(c, sp, "no matching overload for %s", name);
	return best;
}

int
symbol_overload_candidates(Compiler* c, const char* name) {
	Symbol* s;
	Symbol* unmarked;
	int n;

	unmarked = find_func_unmarked(c, name);
	n = 0;
	for (s = symbol_bucket(c, name); s; s = s->hash_next) {
		if (s->kind != SkFunc || s->block != 0 || s->is_method || s->hidden || s->dead ||
		    strcmp(s->name, name) != 0)
			continue;
		if (!symbol_visible(c, s))
			continue;
		if (!s->is_overload && unmarked != s)
			continue;
		n++;
	}
	return n;
}

/*
 * Address-of / function-pointer decay for an overloaded name (C++ [over.over]
 * style): exact function-type match against the target. target may be a
 * function type or pointer-to-function. No target (or a non-fnptr target)
 * with more than one candidate is an error.
 */
Symbol*
symbol_resolve_overload_addr(Compiler* c, const char* name, Type* target, Span sp) {
	Symbol *s, *best, *only;
	Symbol* unmarked;
	Type* ft;
	int n;

	unmarked = find_func_unmarked(c, name);
	ft = target;
	if (ft && is_ptr(ft) && ft->base && is_func(ft->base))
		ft = ft->base;
	if (ft == NULL || !is_func(ft)) {
		n = symbol_overload_candidates(c, name);
		if (n > 1) {
			error_at(c, sp,
				 "address of overloaded function %s requires a function pointer type",
				 name);
			return NULL;
		}
		only = NULL;
		for (s = symbol_bucket(c, name); s; s = s->hash_next) {
			if (s->kind != SkFunc || s->block != 0 || s->is_method || s->hidden ||
			    s->dead || strcmp(s->name, name) != 0)
				continue;
			if (!symbol_visible(c, s))
				continue;
			if (!s->is_overload && unmarked != s)
				continue;
			only = s;
			break;
		}
		return only;
	}
	best = NULL;
	for (s = symbol_bucket(c, name); s; s = s->hash_next) {
		if (s->kind != SkFunc || s->block != 0 || s->is_method || s->hidden || s->dead ||
		    strcmp(s->name, name) != 0)
			continue;
		if (!symbol_visible(c, s))
			continue;
		if (!s->is_overload && unmarked != s)
			continue;
		if (!type_eq_qual(s->type, ft))
			continue;
		if (best) {
			error_at(c, sp, "ambiguous address of overloaded function %s", name);
			return NULL;
		}
		best = s;
	}
	if (best == NULL)
		error_at(c, sp, "no overload of %s matches the target function type", name);
	return best;
}

// Resolve range_count overload for R; set *elem_out to the element type.
Symbol* symbol_resolve_range_count(Compiler* c, Type* range_ty, Type** elem_out, Span sp) {
	Symbol *s, *best;
	int bestscore;
	Type* elem;

	best = NULL;
	bestscore = -1;
	elem = NULL;
	if (elem_out)
		*elem_out = NULL;
	if (range_ty == NULL)
		return NULL;
	for (s = c->syms.symbols; s; s = s->next) {
		Type *fn, *p0, *p1, *el;
		int sc;

		if (s->kind != SkFunc || s->block != 0 || !s->is_overload || strcmp(s->name, "range_count") != 0)
			continue;
		fn = s->type;
		if (fn == NULL || !is_func(fn) || fn->params_len != 2)
			continue;
		p0 = fn->params[0];
		p1 = fn->params[1];
		if (p1 == NULL || !is_ptr(p1) || p1->base == NULL || !is_ptr(p1->base) || p1->base->base == NULL)
			continue;
		el = p1->base->base;
		sc = overload_arg_score(c, p0, range_ty, NULL);
		if (sc <= 0)
			continue;
		if (!is_int(fn->base))
			continue;
		if (sc > bestscore) {
			best = s;
			bestscore = sc;
			elem = el;
		} else if (sc == bestscore && best) {
			error_at(c, sp, "ambiguous call to overloaded range_count");
			if (elem_out)
				*elem_out = NULL;
			return NULL;
		}
	}
	if (best == NULL)
		return NULL;
	if (elem_out)
		*elem_out = elem;
	return best;
}

// Best range_at(R, index) overload, or NULL if none (no error).
Symbol* symbol_resolve_range_at(Compiler* c, Type* range_ty, Type* elem, Span sp) {
	Symbol *s, *best;
	int bestscore;

	best = NULL;
	bestscore = -1;
	if (range_ty == NULL)
		return NULL;
	for (s = c->syms.symbols; s; s = s->next) {
		Type *fn, *p0, *p1;
		int sc;

		if (s->kind != SkFunc || s->block != 0 || !s->is_overload || strcmp(s->name, "range_at") != 0)
			continue;
		fn = s->type;
		if (fn == NULL || !is_func(fn) || fn->params_len != 2)
			continue;
		p0 = fn->params[0];
		p1 = fn->params[1];
		if (p1 == NULL || !is_int(p1))
			continue;
		sc = overload_arg_score(c, p0, range_ty, NULL);
		if (sc <= 0)
			continue;
		if (elem && fn->base && !type_eq(fn->base, elem) && !conv_implicit_ok(c, elem, fn->base, NULL))
			continue;
		if (sc > bestscore) {
			best = s;
			bestscore = sc;
		} else if (sc == bestscore && best) {
			error_at(c, sp, "ambiguous call to overloaded range_at");
			return NULL;
		}
	}
	return best;
}

// Enter a nested scope (increment block counter).
void symbol_push_block(Compiler* c) {
	if (c->syms.block == c->syms.block_symbols_cap) {
		c->syms.block_symbols_cap = c->syms.block_symbols_cap ? c->syms.block_symbols_cap * 2 : 16;
		c->syms.block_symbols = xrealloc(c->syms.block_symbols,
						  (size_t)c->syms.block_symbols_cap * sizeof(*c->syms.block_symbols));
	}
	c->syms.block_symbols[c->syms.block] = NULL;
	c->syms.block++;
}

// Leave a scope; mark block locals dead but keep them for later analysis.
void symbol_pop_block(Compiler* c) {
	Symbol* s;

	for (s = c->syms.block_symbols[c->syms.block - 1]; s; s = s->scope_next)
		s->dead = 1;
	c->syms.block--;
}

