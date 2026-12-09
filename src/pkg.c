/*
 * Packages: include discovery, search paths, host link hints.
 *
 * Compilation pipeline: lex → pp → parse → type check → emit → QBE
 * (feeds the driver before lex: which .mc files form the Compiler.)
 *
 * #pragma modc c_libs / frameworks / c_sources; pkg_discover walks a package root;
 * the driver stitches those TUs into one Compiler.
 */
#include "ast.h"
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host_os.h"
#include <ctype.h>

enum { MaxPkgFiles = 256,
       MaxImportDepth = 64 };

/* 0 ok; 1 on truncate/encoding error (clears buf when n > 0). */
static int
path_snprintf(char* buf, size_t n, const char* fmt, ...) {
	va_list ap;
	int r;

	if (buf == NULL || n == 0)
		return 1;
	va_start(ap, fmt);
	r = vsnprintf(buf, n, fmt, ap);
	va_end(ap);
	if (r < 0 || (size_t)r >= n) {
		buf[0] = 0;
		return 1;
	}
	return 0;
}

// Register a package search root.
void pkg_add_search_path(Compiler* c, const char* dir) {
	if (dir == NULL || dir[0] == 0)
		return;
	if (c->paths.pkgpaths_len % 8 == 0)
		c->paths.pkgpaths = xrealloc(c->paths.pkgpaths, (c->paths.pkgpaths_len + 8) * sizeof(char*));
	c->paths.pkgpaths[c->paths.pkgpaths_len++] = xstrdup(dir);
}

/*
 * Ordinary -l / -framework names from #pragma / linkmeta.
 */
static int
valid_link_lib(const char* s) {
	const unsigned char* p;

	if (s == NULL || s[0] == 0 || s[0] == '-' || s[0] == ':')
		return 0;
	for (p = (const unsigned char*)s; *p; p++)
		if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '+' && *p != '.')
			return 0;
	return 1;
}

/* Exact ELF SONAME, not a path or a linker option. */
static int
valid_exact_soname(const char* s) {
	const unsigned char* p;
	const char* version;
	int digit;

	if (s == NULL || strncmp(s, ":lib", 4) != 0 ||
	    strlen(s) >= HOST_PATH_MAX - 2)
		return 0;
	version = strstr(s + 4, ".so.");
	if (version == NULL || version == s + 4)
		return 0;
	for (p = (const unsigned char*)s + 4; p < (const unsigned char*)version; p++)
		if (!(*p >= 'a' && *p <= 'z') && !(*p >= 'A' && *p <= 'Z') &&
		    !(*p >= '0' && *p <= '9') && *p != '_' && *p != '-' && *p != '+')
			return 0;
	digit = 0;
	for (p = (const unsigned char*)version + 4; *p; p++) {
		if (*p >= '0' && *p <= '9')
			digit = 1;
		else if (*p == '.' && digit)
			digit = 0;
		else
			return 0;
	}
	return digit;
}

/* Relative path under a package/repo: no absolute, no empty/'.'/'..' components. */
static int
valid_relpath_components(const char* s) {
	const char *p, *start;
	size_t n;

	if (s == NULL || s[0] == 0)
		return 0;
	if (host_path_is_abs(s))
		return 0;
	start = s;
	for (p = s;; p++) {
		if (*p != '/' && *p != '\\' && *p != 0)
			continue;
		n = (size_t)(p - start);
		if (n == 0 || (n == 1 && start[0] == '.') ||
		    (n == 2 && start[0] == '.' && start[1] == '.'))
			return 0;
		if (*p == 0)
			break;
		start = p + 1;
	}
	return 1;
}

/* Relative c_sources path: no absolute, no empty/'.'/'..' components. */
static int
valid_csource_relpath(const char* s) {
	return valid_relpath_components(s);
}

/* True when path resolves under root (after realpath). */
static int path_under_root(const char* root, const char* path);

/* Trim leading/trailing ASCII space in place; returns pointer into s. */
static char*
pkg_trim(char* s) {
	char* e;

	if (s == NULL)
		return s;
	while (*s == ' ' || *s == '\t' || *s == '\r')
		s++;
	e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
		*--e = 0;
	return s;
}

/*
 * Read optional [package] keys from dir/modc.ini.
 * root_out/name_out may be NULL; empty string means unset.
 * Returns 1 if modc.ini exists and a [package] section was seen.
 */
static int
pkg_ini_package_fields(const char* dir, char* root_out, size_t root_n, char* name_out,
		       size_t name_n) {
	char path[HOST_PATH_MAX];
	char *text, *p, *line, *eq, *sect, *key, *val;
	int in_package, seen;

	if (root_out && root_n)
		root_out[0] = 0;
	if (name_out && name_n)
		name_out[0] = 0;
	snprintf(path, sizeof(path), "%s/modc.ini", dir);
	text = read_file(path, NULL);
	if (text == NULL)
		return 0;
	in_package = 0;
	seen = 0;
	for (p = text; *p;) {
		line = p;
		p = strchr(p, '\n');
		if (p) {
			*p = 0;
			p++;
		}
		line = pkg_trim(line);
		if (line[0] == 0 || line[0] == '#' || line[0] == ';')
			continue;
		if (line[0] == '[') {
			eq = strchr(line, ']');
			if (eq == NULL)
				break;
			*eq = 0;
			sect = pkg_trim(line + 1);
			in_package = strcmp(sect, "package") == 0;
			if (in_package)
				seen = 1;
			continue;
		}
		if (!in_package)
			continue;
		eq = strchr(line, '=');
		if (eq == NULL)
			continue;
		*eq = 0;
		key = pkg_trim(line);
		val = pkg_trim(eq + 1);
		if (strcmp(key, "root") == 0 && root_out && root_n)
			snprintf(root_out, root_n, "%s", val);
		else if (strcmp(key, "name") == 0 && name_out && name_n)
			snprintf(name_out, name_n, "%s", val);
	}
	free(text);
	return seen;
}

/* Read optional [package] root=; returns 1 if the key was present. */
static int
pkg_ini_package_root(const char* dir, char* root_out, size_t root_n) {
	char root[HOST_PATH_MAX];

	if (root_out == NULL || root_n == 0)
		return 0;
	root_out[0] = 0;
	if (!pkg_ini_package_fields(dir, root, sizeof(root), NULL, 0) || root[0] == 0)
		return 0;
	snprintf(root_out, root_n, "%s", root);
	return 1;
}

/*
 * If srcdir is a [package] root under an identity directory, write that
 * identity path to out. Prefer [package] name into name_out when set.
 * Returns 1 when an identity mapping was found.
 */
static int
pkg_identity_for_srcdir(const char* srcdir, char* out, size_t out_len, char* name_out,
			size_t name_n) {
	char cur[HOST_PATH_MAX], parent[HOST_PATH_MAX], root[HOST_PATH_MAX];
	char name[HOST_PATH_MAX], eff[HOST_PATH_MAX], abs_src[HOST_PATH_MAX];
	char abs_eff[HOST_PATH_MAX];

	if (out && out_len)
		out[0] = 0;
	if (name_out && name_n)
		name_out[0] = 0;
	if (srcdir == NULL || srcdir[0] == 0 || !host_is_dir(srcdir))
		return 0;
	if (host_realpath(srcdir, abs_src, sizeof(abs_src)) != 0)
		snprintf(abs_src, sizeof(abs_src), "%s", srcdir);
	snprintf(cur, sizeof(cur), "%s", abs_src);
	for (;;) {
		host_dirname(cur, parent, sizeof(parent));
		if (strcmp(parent, cur) == 0)
			break;
		root[0] = 0;
		name[0] = 0;
		if (pkg_ini_package_fields(parent, root, sizeof(root), name, sizeof(name)) &&
		    root[0]) {
			if (pkg_effective_dir(parent, eff, sizeof(eff)) == 0) {
				if (host_realpath(eff, abs_eff, sizeof(abs_eff)) != 0)
					snprintf(abs_eff, sizeof(abs_eff), "%s", eff);
				if (strcmp(abs_eff, abs_src) == 0) {
					if (out && out_len)
						snprintf(out, out_len, "%s", parent);
					if (name_out && name_n && name[0])
						snprintf(name_out, name_n, "%s", name);
					return 1;
				}
			}
		}
		snprintf(cur, sizeof(cur), "%s", parent);
	}
	return 0;
}

/*
 * Map package identity directory → .mc directory via optional [package] root.
 * 0 ok (out written); 1 config error (message on stderr).
 */
int
pkg_effective_dir(const char* dir, char* out, size_t out_len) {
	char root[HOST_PATH_MAX], path[HOST_PATH_MAX], abs[HOST_PATH_MAX];

	if (out == NULL || out_len == 0)
		return 1;
	out[0] = 0;
	if (dir == NULL || dir[0] == 0 || !host_is_dir(dir))
		return 1;
	if (!pkg_ini_package_root(dir, root, sizeof(root)) || root[0] == 0) {
		snprintf(out, out_len, "%s", dir);
		return 0;
	}
	if (!valid_relpath_components(root)) {
		fprintf(stderr,
			"modc: [package] root in %s/modc.ini must be a relative path without '.' or '..'\n",
			dir);
		return 1;
	}
	if (path_snprintf(path, sizeof(path), "%s/%s", dir, root)) {
		fprintf(stderr, "modc: path too long under %s\n", dir);
		return 1;
	}
	host_path_slashify(path);
	if (!host_is_dir(path)) {
		fprintf(stderr, "modc: [package] root \"%s\" not found under %s\n", root, dir);
		return 1;
	}
	if (host_realpath(dir, abs, sizeof(abs)) == 0) {
		char rpath[HOST_PATH_MAX];

		if (host_realpath(path, rpath, sizeof(rpath)) != 0 ||
		    !path_under_root(abs, rpath)) {
			fprintf(stderr, "modc: [package] root \"%s\" escapes %s\n", root, dir);
			return 1;
		}
		if (path_snprintf(out, out_len, "%s", rpath)) {
			fprintf(stderr, "modc: path too long: %s\n", rpath);
			return 1;
		}
		return 0;
	}
	if (path_snprintf(out, out_len, "%s", path)) {
		fprintf(stderr, "modc: path too long: %s\n", path);
		return 1;
	}
	return 0;
}

/* True when path resolves under root (after realpath). */
static int
path_under_root(const char* root, const char* path) {
	char rroot[HOST_PATH_MAX], rpath[HOST_PATH_MAX];
	size_t n;

	if (root == NULL || root[0] == 0 || path == NULL || path[0] == 0)
		return 0;
	if (host_realpath(root, rroot, sizeof(rroot)) != 0 ||
	    host_realpath(path, rpath, sizeof(rpath)) != 0)
		return 0;
	n = strlen(rroot);
	return strncmp(rroot, rpath, n) == 0 &&
	       (rpath[n] == 0 || host_path_is_sep((unsigned char)rpath[n]));
}

// Record a -l library name for the final host link line (deduped).
int
pkg_add_clib(Compiler* c, const char* lib) {
	int i;

	if (!valid_link_lib(lib) && !valid_exact_soname(lib))
		return 1;
	for (i = 0; i < c->paths.c_libs_len; i++)
		if (strcmp(c->paths.c_libs[i], lib) == 0)
			return 0;
	if (c->paths.c_libs_len % 8 == 0)
		c->paths.c_libs = xrealloc(c->paths.c_libs, (c->paths.c_libs_len + 8) * sizeof(char*));
	c->paths.c_libs[c->paths.c_libs_len++] = xstrdup(lib);
	return 0;
}

// Record a macOS framework for the final host link line (deduped).
int
pkg_add_framework(Compiler* c, const char* name) {
	int i;

	if (!valid_link_lib(name))
		return 1;
	for (i = 0; i < c->paths.frameworks_len; i++)
		if (strcmp(c->paths.frameworks[i], name) == 0)
			return 0;
	if (c->paths.frameworks_len % 8 == 0)
		c->paths.frameworks = xrealloc(c->paths.frameworks,
					 (c->paths.frameworks_len + 8) * sizeof(char*));
	c->paths.frameworks[c->paths.frameworks_len++] = xstrdup(name);
	return 0;
}

int
pkg_add_owned_link(Compiler* c, const char* name, const char* from_file, int framework) {
	char owner[HOST_PATH_MAX], abs[HOST_PATH_MAX];
	int i;

	if (framework ? pkg_add_framework(c, name) : pkg_add_clib(c, name))
		return 1;
	pkg_file_root(from_file, owner, sizeof(owner));
	if (host_abspath(owner, abs, sizeof(abs)) == 0)
		snprintf(owner, sizeof(owner), "%s", abs);
	for (i = 0; i < c->paths.link_owners_len; i++)
		if (c->paths.link_is_framework[i] == framework &&
		    strcmp(c->paths.link_pkgs[i], owner) == 0 &&
		    strcmp(c->paths.link_names[i], name) == 0)
			return 0;
	i = c->paths.link_owners_len++;
	if (i % 8 == 0) {
		c->paths.link_names = xrealloc(c->paths.link_names, (i + 8) * sizeof(char*));
		c->paths.link_pkgs = xrealloc(c->paths.link_pkgs, (i + 8) * sizeof(char*));
		c->paths.link_is_framework = xrealloc(c->paths.link_is_framework, (i + 8) * sizeof(int));
	}
	c->paths.link_names[i] = xstrdup(name);
	c->paths.link_pkgs[i] = xstrdup(owner);
	c->paths.link_is_framework[i] = framework;
	return 0;
}

void
pkg_clear_link_owners(Compiler* c) {
	int i;

	for (i = 0; i < c->paths.link_owners_len; i++) {
		free(c->paths.link_names[i]);
		free(c->paths.link_pkgs[i]);
	}
	c->paths.link_owners_len = 0;
}

// True for C/C++/ObjC source extensions accepted by c_sources pragmas.
static int
has_csource_ext(const char* path) {
	size_t n;

	if (path == NULL)
		return 0;
	n = strlen(path);
	if (n >= 2 && strcmp(path + n - 2, ".c") == 0)
		return 1;
	if (n >= 2 && strcmp(path + n - 2, ".m") == 0)
		return 1;
	if (n >= 4 && strcmp(path + n - 4, ".cpp") == 0)
		return 1;
	if (n >= 4 && strcmp(path + n - 4, ".cxx") == 0)
		return 1;
	if (n >= 3 && strcmp(path + n - 3, ".mm") == 0)
		return 1;
	return 0;
}

// Register a directory searched for #include <Framework/...> on macOS.
void comp_add_framework_path(Compiler* c, const char* dir) {
	int i;

	if (dir == NULL || dir[0] == 0)
		return;
	for (i = 0; i < c->paths.framework_paths_len; i++)
		if (strcmp(c->paths.framework_paths[i], dir) == 0)
			return;
	if (c->paths.framework_paths_len % 8 == 0)
		c->paths.framework_paths = xrealloc(c->paths.framework_paths, (c->paths.framework_paths_len + 8) * sizeof(char*));
	c->paths.framework_paths[c->paths.framework_paths_len++] = xstrdup(dir);
}

// True when path exists and is a directory.
static int
is_dir(const char* path) {
	return host_is_dir(path);
}

// True when path exists and is a regular file.
static int
is_file(const char* path) {
	return host_is_file(path);
}

// Copy the parent directory of a file path into out.
static void
dirname_copy(const char* path, char* out, size_t n) {
	host_dirname(path, out, n);
}

// Resolve and record an extra C/C++ TU from a #pragma modc c_sources path.
int
pkg_add_csource(Compiler* c, const char* from_file, const char* relpath) {
	char pkgdir[HOST_PATH_MAX], path[HOST_PATH_MAX], abs[HOST_PATH_MAX];
	char* joined;
	int i;

	if (relpath == NULL || relpath[0] == 0 || from_file == NULL)
		return 1;
	if (!has_csource_ext(relpath) || !valid_csource_relpath(relpath))
		return 1;
	dirname_copy(from_file, pkgdir, sizeof(pkgdir));
	joined = host_join_path(pkgdir, relpath);
	snprintf(path, sizeof(path), "%s", joined);
	free(joined);
	/*
	 * Confine to the package directory. Prefer realpath when the file
	 * exists (catches symlink escape); otherwise keep abspath after the
	 * relative-path checks above.
	 */
	if (host_realpath(path, abs, sizeof(abs)) == 0) {
		if (!path_under_root(pkgdir, abs))
			return 1;
		snprintf(path, sizeof(path), "%s", abs);
	} else if (host_abspath(path, abs, sizeof(abs)) == 0) {
		snprintf(path, sizeof(path), "%s", abs);
	}
	for (i = 0; i < c->paths.csources_len; i++)
		if (strcmp(c->paths.csources[i], path) == 0)
			return 0;
	if (c->paths.csources_len % 8 == 0) {
		c->paths.csources =
			xrealloc(c->paths.csources, (c->paths.csources_len + 8) * sizeof(char*));
		c->paths.csource_pkgs = xrealloc(c->paths.csource_pkgs,
						 (c->paths.csources_len + 8) * sizeof(char*));
	}
	{
		char owner[HOST_PATH_MAX], oabs[HOST_PATH_MAX];

		pkg_file_root(from_file, owner, sizeof(owner));
		if (host_abspath(owner, oabs, sizeof(oabs)) == 0)
			snprintf(owner, sizeof(owner), "%s", oabs);
		c->paths.csource_pkgs[c->paths.csources_len] = xstrdup(owner);
	}
	c->paths.csources[c->paths.csources_len++] = xstrdup(path);
	return 0;
}

// True when a filename ends in .mc.
static int
has_src_ext(const char* name) {
	size_t n;

	if (name == NULL)
		return 0;
	n = strlen(name);
	return n > 3 && strcmp(name + n - 3, ".mc") == 0;
}

/* Generated package iface: ".pkg.mc" or "stem.pkg.mc" — not a source. */
int
pkg_is_iface_src(const char* path) {
	const char* base;
	size_t n;

	if (path == NULL)
		return 0;
	base = host_path_basename(path);
	n = strlen(base);
	if (n == 6 && strcmp(base, ".pkg.mc") == 0)
		return 1;
	return n >= 7 && strcmp(base + n - 7, ".pkg.mc") == 0;
}

// True for *_test.mc files excluded from normal package discovery.
int pkg_is_test_src(const char* path) {
	const char* base;
	size_t n;

	if (path == NULL)
		return 0;
	base = host_path_basename(path);
	n = strlen(base);
	/* at least "x_test.mc" */
	return n >= 9 && strcmp(base + n - 8, "_test.mc") == 0;
}

int
pkg_artifact_paths(const char* pkg_root, char* mc_out, size_t mc_n, char* o_out,
		   size_t o_n, char* meta_out, size_t meta_n) {
	char abs[HOST_PATH_MAX], dir[HOST_PATH_MAX], stem[HOST_PATH_MAX];
	const char* base;
	char* dot;

	if (pkg_root == NULL || pkg_root[0] == 0)
		return 1;
	if (host_abspath(pkg_root, abs, sizeof(abs)) != 0) {
		if (path_snprintf(abs, sizeof(abs), "%s", pkg_root)) {
			fprintf(stderr, "modc: path too long: %s\n", pkg_root);
			return 1;
		}
	}
	if (host_is_file(abs)) {
		host_dirname(abs, dir, sizeof(dir));
		base = host_path_basename(abs);
		if (path_snprintf(stem, sizeof(stem), "%s", base)) {
			fprintf(stderr, "modc: path too long: %s\n", abs);
			return 1;
		}
		dot = strrchr(stem, '.');
		if (dot && strcmp(dot, ".mc") == 0)
			*dot = 0;
		if (mc_out && mc_n && path_snprintf(mc_out, mc_n, "%s/%s.pkg.mc", dir, stem)) {
			fprintf(stderr, "modc: path too long under %s\n", dir);
			return 1;
		}
		if (o_out && o_n && path_snprintf(o_out, o_n, "%s/%s.pkg.o", dir, stem)) {
			fprintf(stderr, "modc: path too long under %s\n", dir);
			return 1;
		}
		if (meta_out && meta_n &&
		    path_snprintf(meta_out, meta_n, "%s/%s.pkg.meta", dir, stem)) {
			fprintf(stderr, "modc: path too long under %s\n", dir);
			return 1;
		}
		return 0;
	}
	if (mc_out && mc_n && path_snprintf(mc_out, mc_n, "%s/.pkg.mc", abs)) {
		fprintf(stderr, "modc: path too long under %s\n", abs);
		return 1;
	}
	if (o_out && o_n && path_snprintf(o_out, o_n, "%s/.pkg.o", abs)) {
		fprintf(stderr, "modc: path too long under %s\n", abs);
		return 1;
	}
	if (meta_out && meta_n && path_snprintf(meta_out, meta_n, "%s/.pkg.meta", abs)) {
		fprintf(stderr, "modc: path too long under %s\n", abs);
		return 1;
	}
	return 0;
}

// True if dir has an immediate subdirectory that itself contains .mc sources
// (a nested package). Mixed trees like test/ use this to avoid treating the
// parent as one giant package.
static int
dir_has_pkg_subdir(const char* dir) {
	HostDir* d;
	const char* name;
	char path[HOST_PATH_MAX], child[HOST_PATH_MAX];
	HostDir* sub;
	const char* sn;
	size_t n;

	d = host_opendir(dir);
	if (d == NULL)
		return 0;
	while ((name = host_readdir(d)) != NULL) {
		if (name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, name);
		if (!host_is_dir(path))
			continue;
		sub = host_opendir(path);
		if (sub == NULL)
			continue;
		while ((sn = host_readdir(sub)) != NULL) {
			if (sn[0] == '.')
				continue;
			n = strlen(sn);
			if (n >= 3 && strcmp(sn + n - 3, ".mc") == 0 &&
			    !pkg_is_iface_src(sn)) {
				snprintf(child, sizeof(child), "%s/%s", path, sn);
				if (host_is_file(child)) {
					host_closedir(sub);
					host_closedir(d);
					return 1;
				}
			}
		}
		host_closedir(sub);
	}
	host_closedir(d);
	return 0;
}

// Package root for a .mc file.
// Directory packages (mod.mc present, or multi-file dir without nested pkg
// subdirs) use the directory. Single-file packages living beside other packages
// (e.g. test/pkg_log.mc next to test/pkg_math/) use the file path itself so
// package-private static does not leak across unrelated .mc files.
void pkg_file_root(const char* mcfile, char* out, size_t out_len) {
	char dir[HOST_PATH_MAX], mod[HOST_PATH_MAX], stem[HOST_PATH_MAX];
	HostDir* d;
	const char* name;
	const char* base;
	int nmc;
	size_t n;

	if (out_len == 0)
		return;
	out[0] = 0;
	if (mcfile == NULL || mcfile[0] == 0)
		return;
	dirname_copy(mcfile, dir, sizeof(dir));
	/* Generated iface files belong to the package they describe. */
	if (pkg_is_iface_src(mcfile)) {
		base = host_path_basename(mcfile);
		n = strlen(base);
		if (strcmp(base, ".pkg.mc") == 0) {
			snprintf(out, out_len, "%s", dir);
			return;
		}
		if (n > 7 && strcmp(base + n - 7, ".pkg.mc") == 0) {
			snprintf(stem, sizeof(stem), "%.*s", (int)(n - 7), base);
			snprintf(mod, sizeof(mod), "%s/%s.mc", dir, stem);
			if (host_is_file(mod)) {
				snprintf(out, out_len, "%s", mod);
				return;
			}
		}
		snprintf(out, out_len, "%s", dir);
		return;
	}
	snprintf(mod, sizeof(mod), "%s/mod.mc", dir);
	if (host_is_file(mod)) {
		snprintf(out, out_len, "%s", dir);
		return;
	}
	nmc = 0;
	d = host_opendir(dir);
	if (d) {
		while ((name = host_readdir(d)) != NULL) {
			if (name[0] == '.')
				continue;
			n = strlen(name);
			if (n < 3 || strcmp(name + n - 3, ".mc") != 0)
				continue;
			if (pkg_is_iface_src(name))
				continue;
			nmc++;
			if (nmc > 1)
				break;
		}
		host_closedir(d);
	}
	if (nmc > 1 && dir_has_pkg_subdir(dir)) {
		snprintf(out, out_len, "%s", mcfile);
		return;
	}
	if (nmc == 1 && dir_has_pkg_subdir(dir)) {
		snprintf(out, out_len, "%s", mcfile);
		return;
	}
	snprintf(out, out_len, "%s", dir);
}

// Package prefix for method linker names from a pkg_file_root path
// (basename of pkg dir, lowercased). Prefer [package] name, then identity
// dir when [package] root remaps sources.
void pkg_mangle_from_root(const char* root, char* out, size_t out_len) {
	char id[HOST_PATH_MAX], pkgname[HOST_PATH_MAX];
	const char *base, *dot;
	size_t i, n;

	out[0] = 0;
	if (root == NULL || root[0] == 0 || out_len == 0)
		return;
	pkgname[0] = 0;
	id[0] = 0;
	if (pkg_identity_for_srcdir(root, id, sizeof(id), pkgname, sizeof(pkgname)) &&
	    pkgname[0]) {
		base = pkgname;
	} else if (id[0]) {
		base = host_path_basename(id);
	} else {
		base = host_path_basename(root);
	}
	if (base[0] == 0 || strcmp(base, ".") == 0)
		base = host_path_basename(root);
	if (base[0] == 0 || strcmp(base, ".") == 0)
		return;
	dot = strrchr(base, '.');
	if (dot && strcmp(dot, ".mc") == 0)
		n = (size_t)(dot - base);
	else
		n = strlen(base);
	if (n >= out_len)
		n = out_len - 1;
	for (i = 0; i < n; i++)
		out[i] = (char)tolower((unsigned char)base[i]);
	out[i] = 0;
}

// Package prefix for method linker names from a .mc file's package root.
void pkg_mangle_from_file(const char* mcfile, char* out, size_t out_len) {
	char root[HOST_PATH_MAX];
	const char *base, *dot;
	size_t i, n;

	out[0] = 0;
	if (mcfile == NULL || out_len == 0)
		return;
	pkg_file_root(mcfile, root, sizeof(root));
	pkg_mangle_from_root(root, out, out_len);
	if (out[0])
		return;
	base = host_path_basename(mcfile);
	if (base[0] == 0)
		return;
	dot = strrchr(base, '.');
	if (dot && strcmp(dot, ".mc") == 0)
		n = (size_t)(dot - base);
	else
		n = strlen(base);
	if (n >= out_len)
		n = out_len - 1;
	for (i = 0; i < n; i++)
		out[i] = (char)tolower((unsigned char)base[i]);
	out[i] = 0;
}

/*
 * Try spec as a package dir or as spec.mc under base.
 * Returns 1 found, 0 miss, -1 [package] root config error.
 */
static int
try_pkg_at(const char* base, const char* spec, char* out, size_t out_len) {
	char path[HOST_PATH_MAX], eff[HOST_PATH_MAX];

	if (path_snprintf(path, sizeof(path), "%s/%s", base, spec)) {
		fprintf(stderr, "modc: path too long under %s\n", base);
		return -1;
	}
	if (is_dir(path)) {
		if (pkg_effective_dir(path, eff, sizeof(eff)))
			return -1;
		if (path_snprintf(out, out_len, "%s", eff)) {
			fprintf(stderr, "modc: path too long: %s\n", eff);
			return -1;
		}
		return 1;
	}
	if (path_snprintf(path, sizeof(path), "%s/%s.mc", base, spec)) {
		fprintf(stderr, "modc: path too long under %s\n", base);
		return -1;
	}
	if (is_file(path)) {
		if (path_snprintf(out, out_len, "%s", path)) {
			fprintf(stderr, "modc: path too long: %s\n", path);
			return -1;
		}
		return 1;
	}
	return 0;
}

/* Apply try_pkg_at; 0 found, 1 miss, -1 config error. */
static int
try_pkg_hit(const char* base, const char* spec, char* out, size_t out_len) {
	int r;

	r = try_pkg_at(base, spec, out, out_len);
	if (r < 0)
		return -1;
	return r ? 0 : 1;
}

// Search -M paths, MODC_PATH, then modc_pkg for spec.
// Returns 1 found, 0 miss, -1 config error.
static int
try_pkg_search(Compiler* c, const char* spec, char* out, size_t out_len) {
	const char *env, *p, *q;
	char* pathdup;
	char sep;
	int i, r;

	for (i = 0; i < c->paths.pkgpaths_len; i++) {
		r = try_pkg_at(c->paths.pkgpaths[i], spec, out, out_len);
		if (r < 0)
			return -1;
		if (r)
			return 1;
	}
	env = getenv("MODC_PATH");
	if (env && env[0]) {
		sep = host_path_list_sep();
		pathdup = xstrdup(env);
		for (p = pathdup; *p;) {
			q = strchr(p, sep);
			if (q)
				*(char*)q = 0;
			if (p[0]) {
				r = try_pkg_at(p, spec, out, out_len);
				if (r < 0) {
					free(pathdup);
					return -1;
				}
				if (r) {
					free(pathdup);
					return 1;
				}
			}
			if (q == NULL)
				break;
			p = q + 1;
		}
		free(pathdup);
	}
	if (c->paths.modc_pkg) {
		r = try_pkg_at(c->paths.modc_pkg, spec, out, out_len);
		if (r < 0)
			return -1;
		if (r)
			return 1;
	}
	return 0;
}

/*
 * Quiet package lookup (no diagnostic). 0 found, 1 miss, -1 config error.
 * Quoted includes prefer nearby packages; angled includes use package roots.
 */
static int
try_resolve_include(Compiler* c, const char* spec, const char* from_file, int angled,
		    char* out, size_t out_len) {
	char basedir[1024], cur[1024], vendor[1024];
	int r;

	if (spec == NULL || spec[0] == 0)
		return 1;
	dirname_copy(from_file, basedir, sizeof(basedir));
	if (!angled) {
		r = try_pkg_hit(basedir, spec, out, out_len);
		if (r <= 0)
			return r;
	}
	if (!angled && c->paths.project_root[0]) {
		r = try_pkg_hit(c->paths.project_root, spec, out, out_len);
		if (r <= 0)
			return r;
	}

	snprintf(cur, sizeof(cur), "%s", basedir);
	for (;;) {
		snprintf(vendor, sizeof(vendor), "%s/vendor", cur);
		if (is_dir(vendor)) {
			r = try_pkg_hit(vendor, spec, out, out_len);
			if (r <= 0)
				return r;
		}
		if (strcmp(cur, "/") == 0 || strcmp(cur, ".") == 0)
			break;
		dirname_copy(cur, vendor, sizeof(vendor));
		if (strcmp(vendor, cur) == 0)
			break;
		snprintf(cur, sizeof(cur), "%s", vendor);
	}

	r = try_pkg_search(c, spec, out, out_len);
	if (r < 0)
		return -1;
	return r ? 0 : 1;
}

/* Resolve a package-shaped #include. 0 found, 1 miss, -1 path/config error. */
int
pkg_resolve_include(Compiler* c, const char* spec, const char* from_file, int angled,
		    char* out, size_t out_len) {
	return try_resolve_include(c, spec, from_file, angled, out, out_len);
}

// Sort package sources with mod.mc first, then alphabetically by basename.
static int
cmp_src(const void* a, const void* b) {
	const char* sa = *(const char* const*)a;
	const char* sb = *(const char* const*)b;
	const char *na, *nb;
	int moda, modb;

	na = host_path_basename(sa);
	nb = host_path_basename(sb);
	moda = strcmp(na, "mod.mc") == 0;
	modb = strcmp(nb, "mod.mc") == 0;
	if (moda != modb)
		return moda ? -1 : 1;
	return strcmp(na, nb);
}

// List .mc files in a package directory; want() filters basenames (NULL = all .mc).
// Single-file roots: accepted when want is NULL or want(root) is true.
// empty_ok: directory with zero matches returns success (for pkg_list_tests).
static int
list_mc_files(const char* root, int (*want)(const char*), int empty_ok, char*** out, int* out_len) {
	HostDir* d;
	const char* name;
	char path[1024];
	char** files;
	int n, cap;

	*out = NULL;
	*out_len = 0;
	if (is_file(root)) {
		if (want && !want(root))
			return 1;
		*out = xmalloc(sizeof(char*));
		(*out)[0] = xstrdup(root);
		*out_len = 1;
		return 0;
	}
	if (!is_dir(root))
		return 1;
	d = host_opendir(root);
	if (d == NULL)
		return 1;
	files = NULL;
	n = 0;
	cap = 0;
	while ((name = host_readdir(d)) != NULL) {
		if (name[0] == '.')
			continue;
		if (!has_src_ext(name))
			continue;
		if (want && !want(name))
			continue;
		snprintf(path, sizeof(path), "%s/%s", root, name);
		if (!is_file(path))
			continue;
		if (n >= cap) {
			cap = cap ? cap * 2 : 8;
			files = xrealloc(files, cap * sizeof(char*));
		}
		files[n++] = xstrdup(path);
	}
	host_closedir(d);
	if (n > 1)
		qsort(files, (size_t)n, sizeof(char*), cmp_src);
	*out = files;
	*out_len = n;
	return (n == 0 && !empty_ok) ? 1 : 0;
}

// Non-test, non-iface sources.
static int
want_pkg_src(const char* name) {
	return !pkg_is_test_src(name) && !pkg_is_iface_src(name);
}

// List non-test .mc sources in a package directory (or return a single file).
static int
list_sources(const char* root, char*** out, int* out_len) {
	/* Single-file roots are accepted as-is (including *_test.mc). */
	if (is_file(root))
		return list_mc_files(root, NULL, 0, out, out_len);
	return list_mc_files(root, want_pkg_src, 0, out, out_len);
}

/* Drop discovery lex state and restore the caller's Compiler lex/infile. */
static void
scan_imports_restore(Compiler* c, Tok* save_toks, int save_ntok, int save_tokcap,
		     int save_pos, int save_nerror, char* save_infile) {
	free(c->lex.tokens);
	free(c->paths.infile);
	c->lex.tokens = save_toks;
	c->lex.tokens_len = save_ntok;
	c->lex.tokens_cap = save_tokcap;
	c->lex.pos = save_pos;
	c->diag.error_count = save_nerror;
	c->paths.infile = save_infile;
}

typedef struct {
	char* name;
	int angled;
} PkgInclude;

// Lex one file (no PP) and collect package includes at any directive position.
static int
scan_imports(Compiler* c, const char* path, PkgInclude** imps, int* nimps) {
	char* text;
	Tok* save_toks;
	int save_ntok, save_tokcap, save_pos, save_nerror;
	char* save_infile;
	int i, n, cap;
	PkgInclude* list;
	char root[HOST_PATH_MAX];

	*imps = NULL;
	*nimps = 0;
	text = read_file(path, NULL);
	if (text == NULL) {
		fprintf(stderr, "modc: cannot read %s\n", path);
		return 1;
	}
	/* Fast path: no #include → no package imports (avoid full lex). */
	if (strstr(text, "#") == NULL) {
		free(text);
		return 0;
	}
	save_toks = c->lex.tokens;
	save_ntok = c->lex.tokens_len;
	save_tokcap = c->lex.tokens_cap;
	save_pos = c->lex.pos;
	save_nerror = c->diag.error_count;
	save_infile = c->paths.infile;
	c->lex.tokens = NULL;
	c->lex.tokens_len = 0;
	c->lex.tokens_cap = 0;
	c->lex.pos = 0;
	c->paths.infile = xstrdup(path);
	/* Lex only — do not preprocess (avoids pulling header trees for discovery). */
	lex_file(c, c->paths.infile, text, 1);
	free(text);
	if (c->diag.error_count) {
		scan_imports_restore(c, save_toks, save_ntok, save_tokcap, save_pos,
				    save_nerror, save_infile);
		return 1;
	}
	list = NULL;
	n = 0;
	cap = 0;
	for (i = 0; i < c->lex.tokens_len; i++) {
		Tok* t = &c->lex.tokens[i];
		char* name;
		int j, angled, r;

		if (!(t->kind == TkPunct && t->punct == PnHash))
			continue;
		if (i + 1 >= c->lex.tokens_len)
			continue;
		if (!((c->lex.tokens[i + 1].kind == TkIdent || c->lex.tokens[i + 1].kind == TkKw) &&
		      c->lex.tokens[i + 1].s && strcmp(c->lex.tokens[i + 1].s, "include") == 0))
			continue;
		j = i + 2;
		name = pp_header_name(c->lex.tokens, c->lex.tokens_len, &j, &angled);
		i = j - 1; /* for-loop will i++ */
		if (name == NULL)
			continue;
		/* Only package-shaped includes become graph edges. */
		r = try_resolve_include(c, name, path, angled, root, sizeof(root));
		if (r < 0) {
			int eline = t->span.line, ecol = t->span.col;
			free(name);
			for (j = 0; j < n; j++)
				free(list[j].name);
			free(list);
			scan_imports_restore(c, save_toks, save_ntok, save_tokcap, save_pos,
					    save_nerror, save_infile);
			error_at(c, (Span){path, eline, ecol, ecol + 1},
				 "cannot resolve #include (path too long or package config error)");
			return 1;
		}
		if (r == 0) {
			if (n >= cap) {
				cap = cap ? cap * 2 : 4;
				list = xrealloc(list, (size_t)cap * sizeof(PkgInclude));
			}
			list[n].name = name;
			list[n++].angled = angled;
		} else
			free(name);
	}
	scan_imports_restore(c, save_toks, save_ntok, save_tokcap, save_pos, save_nerror,
			     save_infile);
	*imps = list;
	*nimps = n;
	return 0;
}

// Resolve top-level package includes in path to unique absolute package roots.
int
pkg_import_roots(Compiler* c, const char* path, char*** out_roots, int* out_n) {
	PkgInclude* imps;
	char** roots;
	char root[HOST_PATH_MAX], abs[HOST_PATH_MAX];
	int nimps, nroots, i, j;

	*out_roots = NULL;
	*out_n = 0;
	imps = NULL;
	nimps = 0;
	if (scan_imports(c, path, &imps, &nimps))
		return 1;
	roots = NULL;
	nroots = 0;
	for (i = 0; i < nimps; i++) {
		if (pkg_resolve_include(c, imps[i].name, path, imps[i].angled,
					root, sizeof(root)) != 0) {
			for (j = 0; j < nimps; j++)
				free(imps[j].name);
			free(imps);
			for (j = 0; j < nroots; j++)
				free(roots[j]);
			free(roots);
			return 1;
		}
		if (host_abspath(root, abs, sizeof(abs)) == 0)
			snprintf(root, sizeof(root), "%s", abs);
		for (j = 0; j < nroots; j++)
			if (strcmp(roots[j], root) == 0)
				break;
		if (j < nroots)
			continue;
		roots = xrealloc(roots, (size_t)(nroots + 1) * sizeof(char*));
		roots[nroots++] = xstrdup(root);
	}
	for (i = 0; i < nimps; i++)
		free(imps[i].name);
	free(imps);
	*out_roots = roots;
	*out_n = nroots;
	return 0;
}

typedef struct {
	char* files[MaxPkgFiles];
	int files_len;
	char* stack[MaxImportDepth];
	int stack_len;
} Disc;

// True when a source path is already in the discovery closure.
static int
disc_has(Disc* d, const char* path) {
	int i;

	for (i = 0; i < d->files_len; i++)
		if (strcmp(d->files[i], path) == 0)
			return 1;
	return 0;
}

// True when path is on the active package stack (cycle detection).
static int
disc_on_stack(Disc* d, const char* path) {
	int i;

	for (i = 0; i < d->stack_len; i++)
		if (strcmp(d->stack[i], path) == 0)
			return 1;
	return 0;
}

// DFS a file and its imports, building the transitive source closure.
// Paths are stored as absolute so the same .mc reached via different include
// spellings (./base/mod.mc vs /abs/.../base/mod.mc) is not typechecked twice.
static int
visit_file(Compiler* c, Disc* d, const char* path) {
	PkgInclude *imps;
	char **srcs;
	int nimps, nsrcs, i, j;
	char root[1024], canon[HOST_PATH_MAX];
	char* p;

	if (path == NULL || path[0] == 0)
		return 1;
	if (host_abspath(path, canon, sizeof(canon)) == 0)
		p = xstrdup(canon);
	else
		p = xstrdup(path);
	if (disc_has(d, p)) {
		free(p);
		return 0;
	}
	if (disc_on_stack(d, p)) {
		error_at(c, (Span){p, 1, 1, 1}, "package cycle involving %s", p);
		free(p);
		return 1;
	}
	if (d->stack_len >= MaxImportDepth) {
		error_at(c, (Span){p, 1, 1, 1}, "package nesting too deep");
		free(p);
		return 1;
	}
	d->stack[d->stack_len++] = p;
	imps = NULL;
	nimps = 0;
	if (scan_imports(c, p, &imps, &nimps)) {
		d->stack_len--;
		free(p);
		return 1;
	}
	for (i = 0; i < nimps; i++) {
		if (pkg_resolve_include(c, imps[i].name, p, imps[i].angled,
					root, sizeof(root)) != 0) {
			for (j = 0; j < nimps; j++)
				free(imps[j].name);
			free(imps);
			d->stack_len--;
			free(p);
			return 1;
		}
		srcs = NULL;
		nsrcs = 0;
		if (list_sources(root, &srcs, &nsrcs)) {
			error_at(c, (Span){p, 1, 1, 1},
				 "package \"%s\" has no .mc sources", imps[i].name);
			for (j = 0; j < nimps; j++)
				free(imps[j].name);
			free(imps);
			d->stack_len--;
			free(p);
			return 1;
		}
		for (j = 0; j < nsrcs; j++) {
			if (visit_file(c, d, srcs[j])) {
				int k;
				for (k = 0; k < nsrcs; k++)
					free(srcs[k]);
				free(srcs);
				for (k = 0; k < nimps; k++)
					free(imps[k].name);
				free(imps);
				d->stack_len--;
				free(p);
				return 1;
			}
		}
		for (j = 0; j < nsrcs; j++)
			free(srcs[j]);
		free(srcs);
		free(imps[i].name);
		imps[i].name = NULL;
	}
	free(imps);
	d->stack_len--;
	if (d->files_len >= MaxPkgFiles) {
		error_at(c, (Span){p, 1, 1, 1}, "too many package source files");
		free(p);
		return 1;
	}
	if (!disc_has(d, p))
		d->files[d->files_len++] = p;
	else
		free(p);
	return 0;
}

// Resolve a package spec from cwd, -M, MODC_PATH, then modc_pkg (no importer context).
int pkg_resolve_spec(Compiler* c, const char* spec, char* out, size_t out_len) {
	int r;

	if (spec == NULL || spec[0] == 0)
		return 1;
	r = try_pkg_at(".", spec, out, out_len);
	if (r < 0)
		return 1;
	if (r)
		return 0;
	r = try_pkg_search(c, spec, out, out_len);
	if (r < 0)
		return 1;
	return r ? 0 : 1;
}

// Append sources for a stdlib package spec when not already in the graph.
int pkg_ensure(Compiler* c, const char* spec, char*** files, int* nfiles) {
	char root[HOST_PATH_MAX], abs[HOST_PATH_MAX];
	char** srcs;
	int nsrcs, i, j;

	if (spec == NULL || spec[0] == 0 || files == NULL || nfiles == NULL)
		return 1;
	if (pkg_resolve_spec(c, spec, root, sizeof(root))) {
		error_at(c, (Span){c->paths.infile ? c->paths.infile : spec, 1, 1, 1},
			 "cannot find package \"%s\"", spec);
		return 1;
	}
	if (host_abspath(root, abs, sizeof(abs)) == 0)
		snprintf(root, sizeof(root), "%s", abs);
	srcs = NULL;
	nsrcs = 0;
	if (list_sources(root, &srcs, &nsrcs)) {
		error_at(c, (Span){root, 1, 1, 1},
			 "package \"%s\" has no .mc sources", spec);
		return 1;
	}
	for (i = 0; i < nsrcs; i++) {
		char srcabs[HOST_PATH_MAX], fileabs[HOST_PATH_MAX];

		if (host_abspath(srcs[i], srcabs, sizeof(srcabs)) != 0)
			snprintf(srcabs, sizeof(srcabs), "%s", srcs[i]);
		for (j = 0; j < *nfiles; j++) {
			if (host_abspath((*files)[j], fileabs, sizeof(fileabs)) != 0)
				snprintf(fileabs, sizeof(fileabs), "%s", (*files)[j]);
			if (strcmp(fileabs, srcabs) == 0)
				break;
		}
		if (j < *nfiles)
			continue;
		*files = xrealloc(*files, (size_t)(*nfiles + 1) * sizeof(char*));
		(*files)[(*nfiles)++] = xstrdup(srcabs);
	}
	for (i = 0; i < nsrcs; i++)
		free(srcs[i]);
	free(srcs);
	return 0;
}

// Discover all .mc sources reachable from a package root via imports.
int pkg_discover(Compiler* c, const char* root, char*** out_files, int* out_n) {
	Disc d;
	char** srcs;
	char pkgdir[HOST_PATH_MAX];
	const char* srcroot;
	int nsrcs, i;

	memset(&d, 0, sizeof(d));
	c->paths.project_root[0] = 0;
	cache_project_root(root, c->paths.project_root, sizeof(c->paths.project_root));
	srcroot = root;
	if (is_dir(root)) {
		if (pkg_effective_dir(root, pkgdir, sizeof(pkgdir)))
			return 1;
		srcroot = pkgdir;
	}
	srcs = NULL;
	nsrcs = 0;
	if (list_sources(srcroot, &srcs, &nsrcs)) {
		error_at(c, (Span){root, 1, 1, 1},
			 "no .mc sources at \"%s\"", root);
		return 1;
	}
	for (i = 0; i < nsrcs; i++) {
		if (visit_file(c, &d, srcs[i])) {
			int j;
			for (j = 0; j < nsrcs; j++)
				free(srcs[j]);
			free(srcs);
			for (j = 0; j < d.files_len; j++)
				free(d.files[j]);
			return 1;
		}
	}
	for (i = 0; i < nsrcs; i++)
		free(srcs[i]);
	free(srcs);
	*out_files = xmalloc((size_t)d.files_len * sizeof(char*));
	for (i = 0; i < d.files_len; i++)
		(*out_files)[i] = d.files[i];
	*out_n = d.files_len;
	return 0;
}

// List *_test.mc files in a package directory for test driver use.
int pkg_list_tests(const char* root, char*** out, int* out_len) {
	char pkgdir[HOST_PATH_MAX];
	const char* srcroot;

	srcroot = root;
	if (root != NULL && is_dir(root)) {
		if (pkg_effective_dir(root, pkgdir, sizeof(pkgdir)))
			return 1;
		srcroot = pkgdir;
	}
	return list_mc_files(srcroot, pkg_is_test_src, 1, out, out_len);
}
