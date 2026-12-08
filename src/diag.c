/*
 * Diagnostics and small AST helpers.
 *
 * Compilation pipeline: lex → pp → parse → type check → emit → QBE
 * (cross-cutting: used by every stage; not a pipeline step.)
 *
 * error_at / error_tok print caret spans; after MaxErr errors we stop.
 * node / node1 / node2 / node_add build the tree used by parse and type.
 * xmalloc always zero-fills.
 */
#include "ast.h"
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- conservative ANSI color (tty + NO_COLOR / --color) ---- */

static int g_color_mode = ColorAuto; /* ColorAuto / Always / Never */
static int g_out_format = FmtText;   /* FmtText / FmtJson */

void
color_set_mode(int mode) {
	if (mode != ColorAuto && mode != ColorAlways && mode != ColorNever)
		mode = ColorAuto;
	g_color_mode = mode;
}

int
color_mode(void) {
	return g_color_mode;
}

void
out_set_format(int fmt) {
	if (fmt != FmtText && fmt != FmtJson)
		fmt = FmtText;
	g_out_format = fmt;
	/* JSON is for machines — never mix ANSI into the stream. */
	if (fmt == FmtJson)
		g_color_mode = ColorNever;
}

int
out_format(void) {
	return g_out_format;
}

/* Append JSON string contents (no surrounding quotes) into dst. */
static void
json_escape_to(char* dst, size_t dstn, const char* s) {
	size_t o = 0;

	if (dstn == 0)
		return;
	if (s == NULL)
		s = "";
	while (*s && o + 1 < dstn) {
		unsigned char c = (unsigned char)*s++;

		if (c == '"' || c == '\\') {
			if (o + 2 >= dstn)
				break;
			dst[o++] = '\\';
			dst[o++] = (char)c;
		} else if (c < 0x20) {
			if (o + 6 >= dstn)
				break;
			snprintf(dst + o, dstn - o, "\\u%04x", c);
			o += 6;
		} else
			dst[o++] = (char)c;
	}
	dst[o] = 0;
}

void
out_record(const char* type, const char* file, int line, int col, const char* message) {
	char esc[1024];
	char escfile[512];

	if (type == NULL || type[0] == 0)
		type = "info";
	if (message == NULL)
		message = "";
	progress_interrupt();
	if (g_out_format != FmtJson) {
		/* Text path is handled by callers (error_at keeps caret UI). */
		return;
	}
	json_escape_to(esc, sizeof(esc), message);
	if (file && file[0]) {
		json_escape_to(escfile, sizeof(escfile), file);
		fprintf(stderr,
			"{\"type\":\"%s\",\"file\":\"%s\",\"line\":%d,\"col\":%d,\"message\":\"%s\"}\n",
			type, escfile, line > 0 ? line : 0, col > 0 ? col : 0, esc);
	} else
		fprintf(stderr, "{\"type\":\"%s\",\"message\":\"%s\"}\n", type, esc);
}

void
out_modc(const char* type, const char* fmt, ...) {
	va_list ap;
	char msg[1024];

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (g_out_format == FmtJson) {
		out_record(type ? type : "info", NULL, 0, 0, msg);
		return;
	}
	progress_interrupt();
	fprintf(stderr, "modc: %s\n", msg);
}

int
color_enabled(FILE* f) {
	const char* env;

	if (f == NULL)
		return 0;
	if (g_color_mode == ColorNever)
		return 0;
	env = getenv("NO_COLOR");
	if (env != NULL && env[0] != 0 && g_color_mode != ColorAlways)
		return 0;
	if (g_color_mode == ColorAlways) {
		host_tty_color_prep(f);
		return 1;
	}
	/* ColorAuto */
	if (f == stderr) {
		if (!host_stderr_tty())
			return 0;
	} else if (f == stdout) {
		if (!host_stdout_tty())
			return 0;
	} else
		return 0;
	host_tty_color_prep(f);
	return 1;
}

void
color_span(FILE* f, const char* sgr, const char* text) {
	if (f == NULL || text == NULL)
		return;
	if (color_enabled(f) && sgr && sgr[0]) {
		fputs(sgr, f);
		fputs(text, f);
		fputs(COL_RESET, f);
	} else
		fputs(text, f);
}

void
color_sev(FILE* f, const char* kind) {
	const char* sgr;

	if (kind == NULL)
		kind = "error";
	if (strcmp(kind, "warning") == 0)
		sgr = COL_BOLD COL_YELLOW;
	else if (strcmp(kind, "note") == 0)
		sgr = COL_BOLD COL_CYAN;
	else
		sgr = COL_BOLD COL_RED;
	if (color_enabled(f)) {
		fputs(sgr, f);
		fputs(kind, f);
		fputs(":", f);
		fputs(COL_RESET, f);
		fputc(' ', f);
	} else {
		fputs(kind, f);
		fputs(": ", f);
	}
}

// Allocate n bytes zero-filled; n==0 is bumped to 1 so we never hand back a zero-size block.
void* xmalloc(size_t n) {
	void* p;

	if (n == 0)
		n = 1;
	p = calloc(1, n);
	if (p == NULL)
		die("out of memory");
	return p;
}

// Allocate n bytes uninitialized (faster for large Tok buffers).
void*
xmalloc_raw(size_t n) {
	void* p;

	if (n == 0)
		n = 1;
	p = malloc(n);
	if (p == NULL)
		die("out of memory");
	return p;
}

// Resize an existing block; OOM is fatal because the compiler has no recovery path.
void* xrealloc(void* p, size_t n) {
	void* q;

	q = realloc(p, n);
	if (q == NULL)
		die("out of memory");
	return q;
}

// Heap-copy a C string; NULL in yields NULL out.
char* xstrdup(const char* s) {
	size_t n;
	char* p;

	if (s == NULL)
		return NULL;
	n = strlen(s);
	p = xmalloc(n + 1);
	memcpy(p, s, n + 1);
	return p;
}

// FNV-1a 32-bit hash of a NUL-terminated string (0 if s is NULL).
unsigned
str_hash(const char* s) {
	unsigned h = 2166136261u;

	if (s == NULL)
		return 0;
	for (; *s; s++) {
		h ^= (unsigned char)*s;
		h *= 16777619u;
	}
	return h;
}

// FNV-1a 32-bit hash of exactly n bytes (for interning slices without a trailing NUL).
static unsigned
str_hash_n(const char* s, size_t n) {
	unsigned h = 2166136261u;
	size_t i;

	for (i = 0; i < n; i++) {
		h ^= (unsigned char)s[i];
		h *= 16777619u;
	}
	return h;
}

struct Intern {
	char* s;
	size_t len;
	unsigned hash;
	struct Intern* hash_next;
};

// Double the intern hash table when load grows; keeps string identity lookups O(1).
static void
intern_grow(Compiler* c) {
	struct Intern **old, *p, *n;
	int j, oldn, cap;
	unsigned i;

	cap = c->pp.intern_tab_cap ? c->pp.intern_tab_cap * 2 : 1024;
	old = c->pp.intern_tab;
	oldn = c->pp.intern_tab_cap;
	c->pp.intern_tab = xmalloc((size_t)cap * sizeof(struct Intern*));
	c->pp.intern_tab_cap = cap;
	if (old) {
		for (j = 0; j < oldn; j++) {
			for (p = old[j]; p; p = n) {
				n = p->hash_next;
				i = p->hash & (unsigned)(cap - 1);
				p->hash_next = c->pp.intern_tab[i];
				c->pp.intern_tab[i] = p;
			}
		}
		free(old);
	}
}

// Intern a length-bounded slice (does not require s[n] == 0).
char*
str_intern_n(Compiler* c, const char* s, size_t n) {
	struct Intern* e;
	unsigned i, h;

	if (s == NULL)
		return NULL;
	if (c->pp.intern_tab_cap == 0 || c->pp.interns_len * 2 >= c->pp.intern_tab_cap)
		intern_grow(c);
	h = str_hash_n(s, n);
	i = h & (unsigned)(c->pp.intern_tab_cap - 1);
	for (e = c->pp.intern_tab[i]; e; e = e->hash_next)
		if (e->hash == h && e->len == n && memcmp(e->s, s, n) == 0)
			return e->s;
	e = xmalloc(sizeof(*e));
	e->s = xmalloc(n + 1);
	memcpy(e->s, s, n);
	e->s[n] = 0;
	e->len = n;
	e->hash = h;
	e->hash_next = c->pp.intern_tab[i];
	c->pp.intern_tab[i] = e;
	c->pp.interns_len++;
	return e->s;
}

// Intern a string for the Compiler lifetime; equal spellings share one pointer.
char*
str_intern(Compiler* c, const char* s) {
	if (s == NULL)
		return NULL;
	return str_intern_n(c, s, strlen(s));
}

// Copy at most n bytes from s and NUL-terminate; does not require s to be longer than n.
char* xstrndup(const char* s, size_t n) {
	char* p;

	p = xmalloc(n + 1);
	memcpy(p, s, n);
	p[n] = 0;
	return p;
}

// Internal fatal error (OOM, impossible state): print and exit; not counted in Compiler.error_count.
void die(const char* fmt, ...) {
	va_list ap;
	char msg[1024];

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (out_format() == FmtJson)
		out_record("fatal", NULL, 0, 0, msg);
	else {
		progress_interrupt();
		fprintf(stderr, "modc: %s\n", msg);
	}
	exit(1);
}

static int
caret_prefix_len(const char* line, int len, int target) {
	int i, col;

	col = 1;
	for (i = 0; i < len && col < target; i++) {
		if (line[i] == '\t')
			col = (col + 7) / 8 * 8 + 1;
		else
			col++;
	}
	return i;
}

// User-facing error at a source span: message, caret underline, and fatal after MaxErr.
void error_at(Compiler* c, Span sp, const char* fmt, ...) {
	va_list ap;
	int i, col, len;
	const char *text, *p, *line;
	int lineno;
	char msg[512];
	char head[1100];
	size_t need;
	int json;

	c->diag.error_count++;
	if (c->diag.quiet_pp)
		return;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	json = (out_format() == FmtJson);
	/* Plain head for diag_log / needles; color only on live stderr. */
	if (sp.file)
		snprintf(head, sizeof(head), "%s:%d:%d: error: ", sp.file, sp.line,
			sp.col > 0 ? sp.col : 1);
	else
		snprintf(head, sizeof(head), "error: ");
	if (!c->diag.quiet_diag) {
		if (json)
			out_record("error", sp.file, sp.line, sp.col > 0 ? sp.col : 1, msg);
		else {
			char loc[1024];

			progress_interrupt();
			if (sp.file) {
				snprintf(loc, sizeof(loc), "%s:%d:%d:", sp.file, sp.line,
					 sp.col > 0 ? sp.col : 1);
				color_span(stderr, COL_BOLD, loc);
				fputc(' ', stderr);
			}
			color_sev(stderr, "error");
			fputs(msg, stderr);
			fputc('\n', stderr);
		}
	}
	if (c->diag.diag_log != NULL || c->diag.quiet_diag) {
		need = strlen(head) + strlen(msg) + 2;
		if (c->diag.diag_log_len + need + 1 > c->diag.diag_log_cap) {
			size_t cap = c->diag.diag_log_cap ? c->diag.diag_log_cap : 4096;
			while (cap < c->diag.diag_log_len + need + 1)
				cap *= 2;
			c->diag.diag_log = xrealloc(c->diag.diag_log, cap);
			c->diag.diag_log_cap = cap;
		}
		if (c->diag.diag_log) {
			memcpy(c->diag.diag_log + c->diag.diag_log_len, head, strlen(head));
			c->diag.diag_log_len += strlen(head);
			memcpy(c->diag.diag_log + c->diag.diag_log_len, msg, strlen(msg));
			c->diag.diag_log_len += strlen(msg);
			c->diag.diag_log[c->diag.diag_log_len++] = '\n';
			c->diag.diag_log[c->diag.diag_log_len] = 0;
		}
	}

	/* Caret underline is text-only; JSON records carry file/line/col. */
	if (json) {
		if (c->diag.error_count >= MaxErr)
			c->diag.fatal = 1;
		return;
	}

	text = NULL;
	for (i = 0; i < c->unit.src_files_len; i++) {
		if (c->unit.src_files[i] && sp.file && strcmp(c->unit.src_files[i], sp.file) == 0) {
			text = c->unit.src_text[i];
			break;
		}
	}
	if (text && sp.line > 0) {
		p = text;
		lineno = 1;
		while (lineno < sp.line && *p) {
			if (*p == '\n')
				lineno++;
			p++;
		}
		line = p;
		while (*p && *p != '\n')
			p++;
		len = (int)(p - line);
		if (!c->diag.quiet_diag) {
			fprintf(stderr, "  %.*s\n  ", len, line);
			col = sp.col > 0 ? sp.col : 1;
			col = caret_prefix_len(line, len, col);
			for (i = 0; i < col; i++)
				fputc(line[i] == '\t' ? '\t' : ' ', stderr);
			if (color_enabled(stderr)) {
				fputs(COL_BOLD COL_GREEN, stderr);
				fputc('^', stderr);
				fputs(COL_RESET, stderr);
			} else
				fputc('^', stderr);
			fputc('\n', stderr);
		}
		/* Capture caret block for needle matching (optional). */
		if (c->diag.diag_log) {
			char caret[1024];
			int n;

			n = snprintf(caret, sizeof(caret), "  %.*s\n  ", len, line);
			if (n > 0 && (size_t)n < sizeof(caret)) {
				col = sp.col > 0 ? sp.col : 1;
				col = caret_prefix_len(line, len, col);
				for (i = 0; i < col && n + 1 < (int)sizeof(caret); i++)
					caret[n++] = line[i] == '\t' ? '\t' : ' ';
				if (n + 2 < (int)sizeof(caret)) {
					caret[n++] = '^';
					caret[n++] = '\n';
					caret[n] = 0;
				}
				need = (size_t)n;
				if (c->diag.diag_log_len + need + 1 > c->diag.diag_log_cap) {
					size_t cap = c->diag.diag_log_cap ? c->diag.diag_log_cap : 4096;
					while (cap < c->diag.diag_log_len + need + 1)
						cap *= 2;
					c->diag.diag_log = xrealloc(c->diag.diag_log, cap);
					c->diag.diag_log_cap = cap;
				}
				memcpy(c->diag.diag_log + c->diag.diag_log_len, caret, need);
				c->diag.diag_log_len += need;
				c->diag.diag_log[c->diag.diag_log_len] = 0;
			}
		}
	}
	if (c->diag.error_count >= MaxErr)
		c->diag.fatal = 1;
}

/* Append a plain note line to diag_log (and stderr when not coloring). */
static void
diag_note_log(Compiler* c, const char* line) {
	size_t need;

	if (c == NULL || line == NULL)
		return;
	if (c->diag.diag_log == NULL && !c->diag.quiet_diag)
		return; /* no capture sink */
	need = strlen(line) + 2;
	if (c->diag.diag_log_len + need + 1 > c->diag.diag_log_cap) {
		size_t cap = c->diag.diag_log_cap ? c->diag.diag_log_cap : 4096;
		while (cap < c->diag.diag_log_len + need + 1)
			cap *= 2;
		c->diag.diag_log = xrealloc(c->diag.diag_log, cap);
		c->diag.diag_log_cap = cap;
	}
	if (c->diag.diag_log) {
		memcpy(c->diag.diag_log + c->diag.diag_log_len, line, strlen(line));
		c->diag.diag_log_len += strlen(line);
		c->diag.diag_log[c->diag.diag_log_len++] = '\n';
		c->diag.diag_log[c->diag.diag_log_len] = 0;
	}
}

// Emit `note: modc doc <topic>` once per topic for this Compiler session.
void
help_topic(Compiler* c, const char* topic) {
	const char* name;
	char line[128];
	int i;

	if (c == NULL || topic == NULL || topic[0] == 0)
		return;
	if (!langdoc_is_topic(topic))
		return;
	name = str_intern(c, topic);
	for (i = 0; i < c->diag.help_topics_len; i++) {
		if (c->diag.help_topics[i] == name)
			return;
	}
	if (c->diag.help_topics_len < (int)(sizeof(c->diag.help_topics) / sizeof(c->diag.help_topics[0])))
		c->diag.help_topics[c->diag.help_topics_len++] = name;
	snprintf(line, sizeof(line), "note: modc doc %s", name);
	if (!c->diag.quiet_diag) {
		if (out_format() == FmtJson)
			out_record("note", NULL, 0, 0, line + 6); /* drop "note: " */
		else {
			progress_interrupt();
			color_sev(stderr, "note");
			fprintf(stderr, "modc doc %s\n", name);
		}
	}
	diag_note_log(c, line);
}

// error_at with the span taken from a token (or a dummy location when t is NULL).
void error_tok(Compiler* c, Tok* t, const char* fmt, ...) {
	va_list ap;
	char buf[256];

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (t)
		error_at(c, t->span, "%s", buf);
	else
		error_at(c, (Span){c->paths.infile, 1, 1, 1}, "%s", buf);
}

// Allocate a fresh AST node with kind and source span; children are added via node_add.
Node* node(int kind, Span sp) {
	Node* n;

	n = xmalloc(sizeof(*n));
	n->kind = kind;
	n->span = sp;
	return n;
}

// node with one child pointer stored in ->a.
Node* node1(int kind, Span sp, Node* a) {
	Node* n;

	n = node(kind, sp);
	n->a = a;
	return n;
}

// node with two children in ->a and ->b.
Node* node2(int kind, Span sp, Node* a, Node* b) {
	Node* n;

	n = node(kind, sp);
	n->a = a;
	n->b = b;
	return n;
}

// Append a child to n->children; grows the children array in steps of eight.
void node_add(Node* n, Node* k) {
	if (k == NULL)
		return;
	if (n->children_len >= 0 && n->children_len % 8 == 0)
		n->children = xrealloc(n->children, (n->children_len + 8) * sizeof(Node*));
	n->children[n->children_len++] = k;
}
