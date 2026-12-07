// Durable build cache: content-addressed foreign .o and per-package objects.
//
// Layout under .modc-cache/:
//   foreign/<hex>.o[+ .deps]
//   pkg/<id>/meta          (stamp + impl + last iface; id = basename-pathhash)
//   pkg/<id>-<hex>/pkg.o + export + needs + deps
//   prog/<hex>/linkmeta + stamp
//   linkmeta (stable; seeds partial rebuilds when ghex changes)
//
// Keys include QBE target and host OS; project-local paths are relative.
//
#include "ast.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include "host_os.h"

#include <stdio.h>
#include <string.h>

// 64-bit hex
enum { CacheHexLen = 16 };

// FNV-1a 64-bit hash of n bytes, continuing from seed h (0 picks the offset basis).
static uint64_t fnv1a64(const void* data, size_t n, uint64_t h) {
	const unsigned char* p = data;

	if (h == 0) {
		h = 14695981039346656037ull;
	}
	for (size_t i = 0; i < n; i++) {
		h ^= p[i];
		h *= 1099511628211ull;
	}
	return h;
}

// Hash an arbitrary byte buffer for cache keys.
static uint64_t cache_hash_bytes(const void* data, size_t n) {
	return fnv1a64(data, n, 0);
}

// Hash a C string (NULL treated as empty).
uint64_t cache_hash_str(const char* s) {
	if (s == NULL) {
		return cache_hash_bytes("", 0);
	}
	return cache_hash_bytes(s, strlen(s));
}

// Hash file contents; returns 0 if the file cannot be read.
uint64_t cache_hash_file(const char* path) {
	size_t n;
	char *text = read_file(path, &n);
	if (text == NULL) {
		return 0;
	}
	uint64_t h = cache_hash_bytes(text, n);
	free(text);
	return h;
}

// Mix file contents into h. Unreadable files get a path-tagged salt (never raw 0),
// so distinct missing paths do not collide and empty files stay distinct.
uint64_t cache_mix_file(uint64_t h, const char* path) {
	uint64_t fh;

	fh = cache_hash_file(path);
	if (fh == 0)
		return cache_hash_mix(cache_hash_mix(h, cache_hash_str(path ? path : "")),
				     cache_hash_str("!unreadable"));
	return cache_hash_mix(h, fh);
}

// Fingerprint a toolchain binary: path string + mtime/size when resolvable.
// In-place upgrades keep the same argv path but change the stamp.
uint64_t cache_hash_tool(const char* tool) {
	uint64_t h;
	char resolved[HOST_PATH_MAX];
	const char* path;
	long long mtime;
	unsigned long long size;

	if (tool == NULL || tool[0] == 0)
		return cache_hash_str("");
	h = cache_hash_str(tool);
	path = NULL;
	if (host_is_file(tool))
		path = tool;
	else if (host_resolve_on_path(tool, resolved, sizeof(resolved)) == 0)
		path = resolved;
	if (path && host_file_stamp(path, &mtime, &size) == 0) {
		if (path != tool)
			h = cache_hash_mix(h, cache_hash_str(path));
		h = cache_hash_mix(h, (uint64_t)mtime);
		h = cache_hash_mix(h, (uint64_t)size);
	}
	return h;
}

// Fold hash b into a (order-sensitive mix for composing keys).
uint64_t cache_hash_mix(uint64_t a, uint64_t b) {
	return fnv1a64(&b, sizeof(b), a ? a : 14695981039346656037ull);
}

// Format h as a fixed-width lowercase hex string for cache path segments.
void cache_hash_hex(uint64_t h, char* out, size_t out_len) {
	if (out_len < CacheHexLen + 1) {
		if (out_len) {
			out[0] = 0;
		}
		return;
	}
	snprintf(out, out_len, "%016" PRIx64, (uint64_t)h);
}

// Create parent directories for path (best-effort mkdir -p of dirname).
static int mkdir_parents(const char* path) {
	char buf[HOST_PATH_MAX];
	if (path == NULL || path[0] == 0) {
		return 1;
	}
	snprintf(buf, sizeof(buf), "%s", path);
	size_t n = strlen(buf);
	for (size_t i = 1; i < n; i++) {
		if (!host_path_is_sep((unsigned char)buf[i])) {
			continue;
		}
		buf[i] = 0;
		if (buf[0] && host_mkdir(buf) != 0 && !host_is_dir(buf)) {
			return 1;
		}
		buf[i] = '/';
	}
	return 0;
}

// Resolve .modc-cache path: walk up for modc.ini, else beside entry.
int cache_root_for(const char* entry, char* out, size_t out_len) {
	char abs[HOST_PATH_MAX];
	char parent[HOST_PATH_MAX];
	char probe[HOST_PATH_MAX];
	char cur[HOST_PATH_MAX];
	if (out == NULL || out_len == 0) {
		return 1;
	}
	if (entry == NULL || entry[0] == 0) {
		entry = ".";
	}
	if (host_abspath(entry, abs, sizeof(abs)) != 0) {
		snprintf(abs, sizeof(abs), "%s", entry);
	}
	if (host_is_file(abs)) {
		host_dirname(abs, parent, sizeof(parent));
	} else {
		snprintf(parent, sizeof(parent), "%s", abs);
	}

	snprintf(cur, sizeof(cur), "%s", parent);
	for (;;) {
		snprintf(probe, sizeof(probe), "%s/modc.ini", cur);
		if (host_is_file(probe)) {
			snprintf(out, out_len, "%s/.modc-cache", cur);
			return 0;
		}
		snprintf(probe, sizeof(probe), "%s", cur);
		host_dirname(probe, parent, sizeof(parent));
		if (strcmp(parent, cur) == 0)
			break;
		snprintf(cur, sizeof(cur), "%s", parent);
	}
	// Fall back to directory of the entry path.
	if (host_is_file(abs)) {
		host_dirname(abs, parent, sizeof(parent));
	} else {
		snprintf(parent, sizeof(parent), "%s", abs);
	}
	snprintf(out, out_len, "%s/.modc-cache", parent);
	return 0;
}

// Directory that owns .modc-cache (parent of cache_root_for); for relative keys.
int cache_project_root(const char* entry, char* out, size_t out_len) {
	char crooot[HOST_PATH_MAX];
	if (out == NULL || out_len == 0) {
		return 1;
	}
	if (cache_root_for(entry, crooot, sizeof(crooot)) != 0) {
		return 1;
	}
	host_dirname(crooot, out, out_len);
	return out[0] == 0;
}

/*
 * Cache path segment for a package: sanitized basename + "-" + path-key hash.
 * Basename alone collides when two packages share a directory name (e.g. two
 * util/ roots); the hash is over cache_path_key so in-tree ids stay stable.
 */
void cache_pkg_id(const char* pkg_dir, const char* projroot, char* out, size_t out_len) {
	char key[HOST_PATH_MAX], hex[24], base[96];
	const char* b;
	size_t i, j;
	uint64_t h;

	if (out == NULL || out_len == 0)
		return;
	out[0] = 0;
	b = pkg_dir && pkg_dir[0] ? host_path_basename(pkg_dir) : "";
	if (b == NULL || b[0] == 0)
		b = "pkg";
	for (i = 0, j = 0; b[i] && j + 1 < sizeof(base); i++) {
		char ch = b[i];
		if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
		    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')
			base[j++] = ch;
		else
			base[j++] = '_';
	}
	base[j] = 0;
	cache_path_key(pkg_dir, projroot, key, sizeof(key));
	h = cache_hash_str(key[0] ? key : (pkg_dir ? pkg_dir : ""));
	cache_hash_hex(h, hex, sizeof(hex));
	snprintf(out, out_len, "%s-%s", base, hex);
}

// Canonicalize path for hashing: project-relative with / if under projroot.
void cache_path_key(const char* path, const char* projroot, char* out, size_t out_len) {
	char ap[HOST_PATH_MAX], ar[HOST_PATH_MAX];
	if (out == NULL || out_len == 0) {
		return;
	}
	out[0] = 0;
	if (path == NULL || path[0] == 0) {
		return;
	}
	if (host_abspath(path, ap, sizeof(ap)) != 0) {
		snprintf(ap, sizeof(ap), "%s", path);
	}
	if (projroot && projroot[0] && host_abspath(projroot, ar, sizeof(ar)) == 0) {
		size_t rn = strlen(ar);
		while (rn > 1 && host_path_is_sep((unsigned char)ar[rn - 1])) {
			ar[--rn] = 0;
		}
		if (rn > 0 && strncmp(ap, ar, rn) == 0 &&
		    (ap[rn] == 0 || host_path_is_sep((unsigned char)ap[rn]))) {
			const char* rel = ap + rn;
			while (*rel && host_path_is_sep((unsigned char)*rel)) {
				rel++;
			}
			snprintf(out, out_len, "%s", rel[0] ? rel : ".");
			host_path_slashify(out);
			return;
		}
	}
	snprintf(out, out_len, "%s", ap);
	host_path_slashify(out);
}

// Print "modc cache hit|miss …" when -v is set.
void cache_log(int verbose, const char* hitmiss, const char* what) {
	char msg[HOST_PATH_MAX + 32]; /* what can be a full path ("foreign <path>") */

	if (!verbose)
		return;
	snprintf(msg, sizeof(msg), "cache %s %s", hitmiss, what ? what : "");
	if (out_format() == FmtJson)
		out_record("info", NULL, 0, 0, msg);
	else
		fprintf(stderr, "modc %s\n", msg); /* "modc cache hit …" */
}

// Copy src to dst, creating parent dirs; used to materialize cache hits.
int cache_copy_file(const char* src, const char* dst) {
	size_t n;
	char* text;
	int r;

	if (mkdir_parents(dst) != 0)
		return 1;
	text = read_file(src, &n);
	if (text == NULL)
		return 1;
	r = host_write_atomic(dst, text, n);
	free(text);
	return r != 0;
}

// Write n bytes to path (creates parents); for iface/needs/stamp blobs.
int cache_write_bytes(const char* path, const void* data, size_t n) {
	if (mkdir_parents(path) != 0)
		return 1;
	if (data == NULL) {
		if (n != 0)
			return 1;
		data = "";
	}
	return host_write_atomic(path, data, n) != 0;
}

// Write a NUL-terminated string to path (NULL becomes empty).
int cache_write_str(const char* path, const char* s) {
	if (s == NULL) {
		s = "";
	}
	return cache_write_bytes(path, s, strlen(s));
}

// Read a small text cache file into out, trimming trailing newlines.
int cache_read_str(const char* path, char* out, size_t out_len) {
	if (out == NULL || out_len == 0) {
		return 1;
	}
	out[0] = 0;
	size_t n;
	char *text = read_file(path, &n);
	if (text == NULL) {
		return 1;
	}
	if (n >= out_len) {
		n = out_len - 1;
	}
	memcpy(out, text, n);
	out[n] = 0;
	// trim trailing newlines
	while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) {
		out[--n] = 0;
	}
	free(text);
	return 0;
}

// Persist dependency paths with their current content hashes.
int cache_write_deps(const char* path, char** files, int nfiles) {
	char *buf, line[32];
	uint64_t h;

	size_t len = 0;
	size_t cap = 256;
	buf = xmalloc(cap);
	int i;
	int j;
	for (i = 0; i < nfiles; i++) {
		if (files[i] == NULL || files[i][0] == 0) {
			continue;
		}
		if (strchr(files[i], '\n') || strchr(files[i], '\r') || strchr(files[i], '\t')) {
			free(buf);
			return 1;
		}
		for (j = 0; j < i; j++) {
			if (files[j] && strcmp(files[j], files[i]) == 0) {
				break;
			}
		}
		if (j < i) {
			continue;
		}
		h = cache_hash_file(files[i]);
		if (h == 0) {
			free(buf);
			return 1;
		}
		snprintf(line, sizeof(line), "%016" PRIx64 "\t", h);
		size_t n = strlen(line) + strlen(files[i]) + 1;
		while (len + n > cap) {
			cap *= 2;
			buf = xrealloc(buf, cap);
		}
		memcpy(buf + len, line, strlen(line));
		len += strlen(line);
		memcpy(buf + len, files[i], strlen(files[i]));
		len += strlen(files[i]);
		buf[len++] = '\n';
	}
	i = cache_write_bytes(path, buf, len);
	free(buf);
	return i;
}

// Validate every dependency recorded by cache_write_deps.
int cache_deps_valid(const char* path) {
	char *text = read_file(path, NULL);
	if (text == NULL) {
		return 0;
	}
	for (char *p = text; *p;) {
		char *line = p;
		p = strchr(p, '\n');
		if (p) {
			*p++ = 0;
		} else {
			p = line + strlen(line);
		}
		if (strlen(line) < 18 || line[16] != '\t') {
			free(text);
			return 0;
		}
		char hex[17];
		memcpy(hex, line, 16);
		hex[16] = 0;
		errno = 0;
		char *end;
		uint64_t want = strtoull(hex, &end, 16);
		/* 0 is cache_hash_file's unreadable result; cache_write_deps never records it. */
		if (errno || *end || want == 0 || cache_hash_file(line + 17) != want) {
			free(text);
			return 0;
		}
	}
	free(text);
	return 1;
}

static void
deps_push(char*** files, int* n, int* cap, char* s) {
	if (*n >= *cap) {
		*cap *= 2;
		*files = xrealloc(*files, (size_t)*cap * sizeof(char*));
	}
	(*files)[(*n)++] = s;
}

// Add the prerequisites of a make-style depfile (-MMD -MF) to the deps file at
// path, which must already exist; every entry is rehashed. Only the first rule
// counts: -MP appends phony "header:" rules after it.
int cache_deps_add_depfile(const char* path, const char* depfile) {
	size_t n;
	char *old, *text, *buf, *p, *q, *tok, *line;
	char** files;
	int nfiles, cap, r;

	old = read_file(path, NULL);
	if (old == NULL)
		return 1;
	text = read_file(depfile, &n);
	if (text == NULL) {
		free(old);
		return 1;
	}
	nfiles = 0;
	cap = 16;
	files = xmalloc((size_t)cap * sizeof(char*));
	buf = NULL;
	r = 1;
	for (p = old; *p;) {
		line = p;
		p = strchr(p, '\n');
		if (p)
			*p++ = 0;
		else
			p = line + strlen(line);
		if (strlen(line) < 18 || line[16] != '\t')
			goto out;
		deps_push(&files, &nfiles, &cap, line + 17);
	}
	p = text;
	while (*p && !(*p == ':' && (p[1] == 0 || isspace((unsigned char)p[1]))))
		p++;
	if (*p == 0)
		goto out;
	p++;
	/* Unescaping only shrinks tokens, so all of them fit in n + 1 bytes. */
	buf = xmalloc(n + 1);
	q = buf;
	for (;;) {
		while (*p == ' ' || *p == '\t' || *p == '\r' ||
		       (*p == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))))
			p += *p != '\\' ? 1 : p[1] == '\r' ? 3 : 2;
		if (*p == 0 || *p == '\n')
			break;
		tok = q;
		while (*p && !isspace((unsigned char)*p)) {
			if (*p == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n')))
				break;
			/* Makefile escapes: \ , \#, \\, $$. Otherwise keep '\'
			 * so Windows drive paths (C:\…) survive. */
			if ((*p == '\\' && (p[1] == ' ' || p[1] == '#' || p[1] == '\\')) ||
			    (*p == '$' && p[1] == '$'))
				p++;
			*q++ = *p++;
		}
		*q++ = 0;
		deps_push(&files, &nfiles, &cap, tok);
	}
	r = cache_write_deps(path, files, nfiles);
out:
	free(files);
	free(buf);
	free(text);
	free(old);
	return r;
}
