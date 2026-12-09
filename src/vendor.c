/*
 * Package vendoring: modc.ini → modc.lock → vendor/
 *
 * Resolves git dependencies, dedupes by package name, and materializes a flat
 * vendor/ tree for package include resolution.
 */
#include "ast.h"
#include "ini.h"
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "host_os.h"

enum { MaxLocked = 256, MaxQueue = 256 };

typedef struct {
	char* name;
	char* git;
	char* tag;
	char* rev;
	char* branch;
	char* subdir;
} DepSpec;

typedef struct {
	char* name;
	char* git;
	char* rev;
	char* subdir;
} LockedPkg;

typedef struct {
	char root[4096];   /* app root (absolute) */
	char vendor[4096]; /* current materialization root */
	char final_vendor[4096]; /* root/vendor */
	int verbose;
	int check_only;
} VendorCtx;

static int rm_rf(const char* path);
static int copy_tree(const char* src, const char* dst);
static int write_stamp(const char* pkgdir, const char* rev);
static int materialize_cloned(VendorCtx* ctx, LockedPkg* p, const char* srcdir);

// Dependency names become direct children of vendor/, so allow one portable component.
static int
valid_dep_name(const char* s) {
	const unsigned char* p;

	if (s == NULL || s[0] == 0 || strcmp(s, ".") == 0 || strcmp(s, "..") == 0)
		return 0;
	for (p = (const unsigned char*)s; *p; p++)
		if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '.')
			return 0;
	return 1;
}

// A monorepo subdirectory may be nested, but must remain relative and traversal-free.
static int
valid_subdir(const char* s) {
	const char *p, *start;
	size_t n;

	if (s == NULL || s[0] == 0)
		return 1;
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

/*
 * Git remote URL for clone/ls-remote. Rejects leading '-' (option injection)
 * and requires a recognizable URL shape (not a free-form argv token).
 */
static int
valid_git_url(const char* s) {
	const unsigned char* p;
	const char* colon;
	int at;

	if (s == NULL || s[0] == 0 || s[0] == '-')
		return 0;
	for (p = (const unsigned char*)s; *p; p++)
		if (*p < 0x20 || *p == 0x7f)
			return 0;
	if (strncmp(s, "https://", 8) == 0)
		return s[8] != 0;
	if (strncmp(s, "http://", 7) == 0)
		return s[7] != 0;
	if (strncmp(s, "ssh://", 6) == 0)
		return s[6] != 0;
	if (strncmp(s, "git://", 6) == 0)
		return s[6] != 0;
	if (strncmp(s, "file://", 7) == 0)
		return s[7] != 0;
	/* scp-like: [user@]host:path (not a scheme URL). */
	at = 0;
	for (p = (const unsigned char*)s; *p && *p != ':'; p++) {
		if (*p == '@') {
			if (at || p == (const unsigned char*)s)
				return 0;
			at = 1;
			continue;
		}
		if (!isalnum(*p) && *p != '.' && *p != '-' && *p != '_')
			return 0;
	}
	colon = (const char*)p;
	if (*colon != ':' || colon[1] == 0)
		return 0;
	/* host part before ':' must be non-empty (and not only "user@"). */
	if (colon == s || colon[-1] == '@')
		return 0;
	return 1;
}

/* tag / branch / rev passed to git: no leading '-', no metacharacters. */
static int
valid_git_ref(const char* s) {
	const unsigned char* p;

	if (s == NULL || s[0] == 0 || s[0] == '-')
		return 0;
	for (p = (const unsigned char*)s; *p; p++) {
		if (isalnum(*p) || *p == '/' || *p == '_' || *p == '.' || *p == '-' ||
		    *p == '+')
			continue;
		return 0;
	}
	if (strstr(s, "..") != NULL)
		return 0;
	return 1;
}

// Verify an existing selected subdirectory still resolves beneath its clone.
static int
path_within(const char* root, const char* path) {
	char rroot[HOST_PATH_MAX], rpath[HOST_PATH_MAX];
	size_t n;

	if (host_realpath(root, rroot, sizeof(rroot)) != 0 ||
	    host_realpath(path, rpath, sizeof(rpath)) != 0)
		return 0;
	n = strlen(rroot);
	return strncmp(rroot, rpath, n) == 0 &&
	       (rpath[n] == 0 || host_path_is_sep((unsigned char)rpath[n]));
}

// True when path exists and is a directory.
static int
is_dir_path(const char* path) {
	return host_is_dir(path);
}

// Run an argv command and return its exit status, or -1 on spawn/wait failure.
static int
run_status(const char* const argv[]) {
	return host_spawn_wait(argv);
}

// Run a command and capture its first stdout token (used for git hashes).
static int
run_capture(char* out, size_t out_len, const char* const argv[]) {
	return host_spawn_capture(argv, out, out_len);
}

// Fill a dependency spec from a [deps.NAME] section; requires git and exactly one pin.
static int
dep_from_sect(DepSpec* d, IniSect* s) {
	const char *git, *tag, *rev, *branch, *subdir;
	int npin;

	git = ini_get(s, "git");
	if (git == NULL || git[0] == 0)
		return 1;
	d->git = xstrdup(git);
	tag = ini_get(s, "tag");
	rev = ini_get(s, "rev");
	branch = ini_get(s, "branch");
	subdir = ini_get(s, "subdir");
	npin = (tag && tag[0]) + (rev && rev[0]) + (branch && branch[0]);
	if (npin != 1)
		return 2;
	if (tag && tag[0])
		d->tag = xstrdup(tag);
	if (rev && rev[0])
		d->rev = xstrdup(rev);
	if (branch && branch[0])
		d->branch = xstrdup(branch);
	if (subdir && subdir[0])
		d->subdir = xstrdup(subdir);
	return 0;
}

// Free all strings owned by a dependency spec and zero the struct.
static void
dep_free(DepSpec* d) {
	free(d->name);
	free(d->git);
	free(d->tag);
	free(d->rev);
	free(d->branch);
	free(d->subdir);
	memset(d, 0, sizeof(*d));
}

// Deep-copy a dependency spec for queueing without aliasing mutable strings.
static void
dep_dup(DepSpec* dst, DepSpec* src) {
	memset(dst, 0, sizeof(*dst));
	dst->name = xstrdup(src->name);
	dst->git = xstrdup(src->git);
	if (src->tag)
		dst->tag = xstrdup(src->tag);
	if (src->rev)
		dst->rev = xstrdup(src->rev);
	if (src->branch)
		dst->branch = xstrdup(src->branch);
	if (src->subdir)
		dst->subdir = xstrdup(src->subdir);
}

// Pin a dependency to a concrete commit: use rev as-is or resolve tag/branch via git.
static int
resolve_git_rev(DepSpec* d, char* revout, size_t nrev, VendorCtx* ctx) {
	const char* argv[8];
	char ref[1024], got[128];

	if (d->rev) {
		snprintf(revout, nrev, "%s", d->rev);
		return 0;
	}
	if (d->tag) {
		if (snprintf(ref, sizeof(ref), "refs/tags/%s", d->tag) >=
		    (int)sizeof(ref))
			return 1;
		argv[0] = "git";
		argv[1] = "ls-remote";
		argv[2] = "--refs";
		argv[3] = "--";
		argv[4] = d->git;
		argv[5] = ref;
		argv[6] = NULL;
		if (run_capture(got, sizeof(got), argv) || !valid_git_ref(got)) {
			fprintf(stderr, "modc vendor: cannot resolve tag \"%s\" for %s\n",
				d->tag, d->git);
			return 1;
		}
		snprintf(revout, nrev, "%s", got);
		if (ctx->verbose)
			fprintf(stderr, "vendor: %s tag %s -> %s\n", d->name, d->tag, revout);
		return 0;
	}
	if (d->branch) {
		if (snprintf(ref, sizeof(ref), "refs/heads/%s", d->branch) >=
		    (int)sizeof(ref))
			return 1;
		argv[0] = "git";
		argv[1] = "ls-remote";
		argv[2] = "--refs";
		argv[3] = "--";
		argv[4] = d->git;
		argv[5] = ref;
		argv[6] = NULL;
		if (run_capture(got, sizeof(got), argv) || !valid_git_ref(got)) {
			fprintf(stderr, "modc vendor: cannot resolve branch \"%s\" for %s\n",
				d->branch, d->git);
			return 1;
		}
		snprintf(revout, nrev, "%s", got);
		if (ctx->verbose)
			fprintf(stderr, "vendor: %s branch %s -> %s\n", d->name, d->branch, revout);
		return 0;
	}
	fprintf(stderr, "modc vendor: missing tag, rev, or branch for \"%s\"\n",
		d->name ? d->name : d->git);
	return 1;
}

// Compare two git remote URLs for exact equality.
static int
same_git_url(const char* a, const char* b) {
	return a && b && strcmp(a, b) == 0;
}

// Index of a locked package by package name, or -1 when not yet resolved.
static int
locked_find(LockedPkg* pkgs, int n, const char* name) {
	int i;

	for (i = 0; i < n; i++)
		if (strcmp(pkgs[i].name, name) == 0)
			return i;
	return -1;
}

// Record a resolved package; exact duplicates are not added a second time.
static int
locked_add(LockedPkg* pkgs, int* np, DepSpec* d, const char* rev, int* added) {
	LockedPkg* p;
	const char *asub, *bsub;
	int i;

	*added = 0;
	i = locked_find(pkgs, *np, d->name);
	if (i >= 0) {
		p = &pkgs[i];
		if (!same_git_url(p->git, d->git)) {
			fprintf(stderr,
				"modc vendor: dependency conflict for \"%s\":\n"
				"  %s\n"
				"  %s\n",
				d->name, p->git, d->git);
			return 1;
		}
		if (strcmp(p->rev, rev) != 0) {
			fprintf(stderr,
				"modc vendor: version conflict for \"%s\" (%s vs %s)\n",
				d->name, p->rev, rev);
			return 1;
		}
		asub = p->subdir ? p->subdir : "";
		bsub = d->subdir ? d->subdir : "";
		if (strcmp(asub, bsub) != 0) {
			fprintf(stderr,
				"modc vendor: subdirectory conflict for \"%s\" (%s vs %s)\n",
				d->name, asub, bsub);
			return 1;
		}
		return 0;
	}
	if (*np >= MaxLocked) {
		fprintf(stderr, "modc vendor: too many packages (max %d)\n", MaxLocked);
		return 1;
	}
	p = &pkgs[*np];
	p->name = xstrdup(d->name);
	p->git = xstrdup(d->git);
	p->rev = xstrdup(rev);
	p->subdir = d->subdir ? xstrdup(d->subdir) : xstrdup("");
	(*np)++;
	*added = 1;
	return 0;
}

// Free every locked-package entry in a resolved graph.
static void
locked_free_all(LockedPkg* pkgs, int n) {
	int i;

	for (i = 0; i < n; i++) {
		free(pkgs[i].name);
		free(pkgs[i].git);
		free(pkgs[i].rev);
		free(pkgs[i].subdir);
	}
}

// Collect all [prefix.NAME] sections into a DepSpec array (e.g. deps.foo → name "foo").
static int
parse_deps_ini(IniFile* ini, const char* prefix, DepSpec** out, int* out_len) {
	int i, n, plen, err;
	DepSpec* list;
	IniSect* s;
	const char* p;

	plen = (int)strlen(prefix);
	n = 0;
	for (i = 0; i < ini->nsect; i++) {
		if (strncmp(ini->sect[i].name, prefix, plen) == 0 && ini->sect[i].name[plen] == '.' && ini->sect[i].name[plen + 1])
			n++;
	}
	if (n == 0) {
		*out = NULL;
		*out_len = 0;
		return 0;
	}
	list = xmalloc(n * sizeof(DepSpec));
	n = 0;
	for (i = 0; i < ini->nsect; i++) {
		s = &ini->sect[i];
		if (strncmp(s->name, prefix, plen) != 0 || s->name[plen] != '.')
			continue;
		p = s->name + plen + 1;
		if (p[0] == 0)
			continue;
		memset(&list[n], 0, sizeof(list[n]));
		list[n].name = xstrdup(p);
		if (!valid_dep_name(list[n].name)) {
			fprintf(stderr,
				"modc vendor: dependency name \"%s\" must be one portable path component\n",
				list[n].name);
			goto fail_current;
		}
		err = dep_from_sect(&list[n], s);
		if (err == 1) {
			fprintf(stderr, "modc vendor: [%s] requires git = URL\n", s->name);
			goto fail_current;
		}
		if (err == 2) {
			fprintf(stderr,
				"modc vendor: [%s] requires exactly one of tag, rev, branch\n",
				s->name);
			goto fail_current;
		}
		if (!valid_git_url(list[n].git)) {
			fprintf(stderr,
				"modc vendor: [%s] git URL is missing, looks like a flag, or is not https/http/ssh/git/file/scp-like\n",
				s->name);
			goto fail_current;
		}
		if (list[n].tag && !valid_git_ref(list[n].tag)) {
			fprintf(stderr, "modc vendor: [%s] invalid tag\n", s->name);
			goto fail_current;
		}
		if (list[n].rev && !valid_git_ref(list[n].rev)) {
			fprintf(stderr, "modc vendor: [%s] invalid rev\n", s->name);
			goto fail_current;
		}
		if (list[n].branch && !valid_git_ref(list[n].branch)) {
			fprintf(stderr, "modc vendor: [%s] invalid branch\n", s->name);
			goto fail_current;
		}
		if (!valid_subdir(list[n].subdir)) {
			fprintf(stderr,
				"modc vendor: [%s] subdir must be a relative path without traversal\n",
				s->name);
			goto fail_current;
		}
		n++;
	}
	*out = list;
	*out_len = n;
	return 0;

fail_current:
	dep_free(&list[n]);
fail:
	while (n > 0)
		dep_free(&list[--n]);
	free(list);
	return 1;
}

// Free an array of dependency specs allocated by parse_deps_ini.
static void
deps_free(DepSpec* deps, int n) {
	int i;

	for (i = 0; i < n; i++)
		dep_free(&deps[i]);
	free(deps);
}

// Clone a git repo into a fresh temp dir and check out the pinned revision.
static int
clone_to_temp(DepSpec* d, const char* rev, char* tmpdir, size_t ntmp, VendorCtx* ctx) {
	const char* argv[10];

	if (host_mkdtemp(tmpdir, ntmp, "modc-vendor") != 0) {
		fprintf(stderr, "modc vendor: cannot create temp dir: %s\n", strerror(errno));
		return 1;
	}
	if (ctx->verbose)
		fprintf(stderr, "vendor: git clone %s\n", d->git);
	argv[0] = "git";
	argv[1] = "clone";
	argv[2] = "--quiet";
	argv[3] = "--";
	argv[4] = d->git;
	argv[5] = tmpdir;
	argv[6] = NULL;
	if (run_status(argv)) {
		fprintf(stderr, "modc vendor: git clone failed for \"%s\"\n", d->git);
		rm_rf(tmpdir);
		return 1;
	}
	/* No "--" before rev: checkout treats post--" args as pathspecs.
	 * valid_git_ref already rejected leading '-'. */
	argv[0] = "git";
	argv[1] = "-C";
	argv[2] = tmpdir;
	argv[3] = "checkout";
	argv[4] = "--quiet";
	argv[5] = "--detach";
	argv[6] = rev;
	argv[7] = NULL;
	if (run_status(argv)) {
		fprintf(stderr, "modc vendor: git checkout %s failed for \"%s\"\n", rev, d->git);
		rm_rf(tmpdir);
		return 1;
	}
	return 0;
}

// Load transitive [deps.*] from a vendored tree's modc.ini, if present.
static int
read_transitive(const char* srcdir, DepSpec** out, int* out_len) {
	char path[1024];
	IniFile ini;

	if (snprintf(path, sizeof(path), "%s/modc.ini", srcdir) >= (int)sizeof(path)) {
		fprintf(stderr, "modc vendor: path is too long\n");
		return 1;
	}
	if (host_access_read(path) != 0) {
		*out = NULL;
		*out_len = 0;
		return 0;
	}
	if (ini_load(&ini, path)) {
		fprintf(stderr, "modc vendor: cannot read %s\n", path);
		return 1;
	}
	if (parse_deps_ini(&ini, "deps", out, out_len)) {
		ini_free(&ini);
		return 1;
	}
	ini_free(&ini);
	return 0;
}

// Breadth-first resolve of the full dependency graph, deduping by package name.
static int
resolve_graph(VendorCtx* ctx, DepSpec* roots, int nroots, LockedPkg* out, int* out_len) {
	DepSpec queue[MaxQueue];
	int qhead, qtail, nq, i, ti, added;
	LockedPkg pkgs[MaxLocked];
	int npkgs;
	char rev[128], tmpdir[HOST_PATH_MAX];
	char srcdir[HOST_PATH_MAX], effdir[HOST_PATH_MAX];
	DepSpec* trans;
	int ntrans;

	memset(pkgs, 0, sizeof(pkgs));
	npkgs = 0;
	nq = 0;
	for (i = 0; i < nroots; i++) {
		if (nq >= MaxQueue) {
			fprintf(stderr, "modc vendor: dependency queue overflow (max %d)\n",
				MaxQueue);
			while (nq > 0)
				dep_free(&queue[--nq]);
			*out_len = 0;
			return 1;
		}
		dep_dup(&queue[nq], &roots[i]);
		nq++;
	}
	qhead = 0;
	qtail = nq;
	while (qhead < qtail) {
		DepSpec cur;

		cur = queue[qhead];
		qhead++;
		if (resolve_git_rev(&cur, rev, sizeof(rev), ctx)) {
			dep_free(&cur);
			goto qfail;
		}
		if (locked_add(pkgs, &npkgs, &cur, rev, &added)) {
			dep_free(&cur);
			goto qfail;
		}
		if (!added) {
			dep_free(&cur);
			continue;
		}
		if (clone_to_temp(&cur, rev, tmpdir, sizeof(tmpdir), ctx)) {
			dep_free(&cur);
			goto qfail;
		}
		if (cur.subdir && cur.subdir[0]) {
			if (snprintf(srcdir, sizeof(srcdir), "%s/%s", tmpdir, cur.subdir) >=
			    (int)sizeof(srcdir)) {
				fprintf(stderr, "modc vendor: subdir path is too long\n");
				rm_rf(tmpdir);
				dep_free(&cur);
				goto qfail;
			}
		} else if (snprintf(srcdir, sizeof(srcdir), "%s", tmpdir) >=
			   (int)sizeof(srcdir)) {
			rm_rf(tmpdir);
			dep_free(&cur);
			goto qfail;
		}
		if (!is_dir_path(srcdir) || !path_within(tmpdir, srcdir)) {
			fprintf(stderr, "modc vendor: subdir \"%s\" not found in %s\n",
				cur.subdir ? cur.subdir : "", cur.git);
			rm_rf(tmpdir);
			dep_free(&cur);
			goto qfail;
		}
		/*
		 * Copy first: copy_tree rejects every symlink before we inspect a
		 * dependency-owned modc.ini, so manifest reads cannot escape the clone.
		 * [package] root selects the .mc tree to materialize; transitive deps
		 * still come from the manifest directory (srcdir), not the copy.
		 */
		if (pkg_effective_dir(srcdir, effdir, sizeof(effdir))) {
			rm_rf(tmpdir);
			dep_free(&cur);
			goto qfail;
		}
		if (!path_within(srcdir, effdir)) {
			fprintf(stderr, "modc vendor: [package] root escapes %s\n", srcdir);
			rm_rf(tmpdir);
			dep_free(&cur);
			goto qfail;
		}
		if (materialize_cloned(ctx, &pkgs[npkgs - 1], effdir)) {
			rm_rf(tmpdir);
			dep_free(&cur);
			goto qfail;
		}
		if (read_transitive(srcdir, &trans, &ntrans)) {
			rm_rf(tmpdir);
			dep_free(&cur);
			goto qfail;
		}
		for (ti = 0; ti < ntrans; ti++) {
			if (qtail >= MaxQueue) {
				fprintf(stderr,
					"modc vendor: dependency queue overflow (max %d)\n",
					MaxQueue);
				deps_free(trans, ntrans);
				rm_rf(tmpdir);
				dep_free(&cur);
				goto qfail;
			}
			dep_dup(&queue[qtail], &trans[ti]);
			qtail++;
		}
		deps_free(trans, ntrans);
		rm_rf(tmpdir);
		dep_free(&cur);
	}
	for (i = qhead; i < qtail; i++)
		dep_free(&queue[i]);
	for (i = 0; i < npkgs; i++)
		out[i] = pkgs[i];
	*out_len = npkgs;
	return 0;

qfail:
	for (i = qhead; i < qtail; i++)
		dep_free(&queue[i]);
	locked_free_all(pkgs, npkgs);
	*out_len = 0;
	return 1;
}

// Write modc.lock with pinned git URLs, revisions, and optional subdirs.
static int
write_lock(const char* path, LockedPkg* pkgs, int n) {
	FILE* f;
	int i, err;

	f = fopen(path, "wb");
	if (f == NULL) {
		fprintf(stderr, "modc vendor: cannot write %s: %s\n", path, strerror(errno));
		return 1;
	}
	fprintf(f, "# modc lockfile v1\n\n");
	for (i = 0; i < n; i++) {
		fprintf(f, "[pkg.%s]\n", pkgs[i].name);
		fprintf(f, "git = %s\n", pkgs[i].git);
		fprintf(f, "rev = %s\n", pkgs[i].rev);
		if (pkgs[i].subdir && pkgs[i].subdir[0])
			fprintf(f, "subdir = %s\n", pkgs[i].subdir);
		fprintf(f, "\n");
	}
	err = ferror(f);
	if (fclose(f) != 0)
		err = 1;
	if (err)
		(void)host_unlink(path);
	return err;
}

// Read modc.lock into a LockedPkg array for check or materialize passes.
static int
load_lock(VendorCtx* ctx, LockedPkg* pkgs, int* out_len) {
	char path[1024];
	IniFile ini;
	int i, n;

	if (snprintf(path, sizeof(path), "%s/modc.lock", ctx->root) >= (int)sizeof(path)) {
		fprintf(stderr, "modc vendor: path is too long\n");
		return 1;
	}
	if (ini_load(&ini, path)) {
		fprintf(stderr, "modc vendor: cannot read %s\n", path);
		return 1;
	}
	n = 0;
	for (i = 0; i < ini.nsect; i++) {
		const char *name, *git, *rev, *subdir;

		if (strncmp(ini.sect[i].name, "pkg.", 4) != 0)
			continue;
		if (n >= MaxLocked) {
			fprintf(stderr, "modc vendor: modc.lock has too many packages (max %d)\n",
				MaxLocked);
			locked_free_all(pkgs, n);
			ini_free(&ini);
			return 1;
		}
		git = ini_get(&ini.sect[i], "git");
		rev = ini_get(&ini.sect[i], "rev");
		name = ini.sect[i].name + 4;
		subdir = ini_get(&ini.sect[i], "subdir");
		if (git == NULL || rev == NULL) {
			fprintf(stderr, "modc vendor: [%s] requires git and rev\n",
				ini.sect[i].name);
			locked_free_all(pkgs, n);
			ini_free(&ini);
			return 1;
		}
		if (!valid_dep_name(name) || !valid_subdir(subdir)) {
			fprintf(stderr, "modc vendor: unsafe package path in [%s]\n",
				ini.sect[i].name);
			locked_free_all(pkgs, n);
			ini_free(&ini);
			return 1;
		}
		if (!valid_git_url(git) || !valid_git_ref(rev)) {
			fprintf(stderr, "modc vendor: unsafe git or rev in [%s]\n",
				ini.sect[i].name);
			locked_free_all(pkgs, n);
			ini_free(&ini);
			return 1;
		}
		pkgs[n].name = xstrdup(name);
		pkgs[n].git = xstrdup(git);
		pkgs[n].rev = xstrdup(rev);
		pkgs[n].subdir = xstrdup(subdir ? subdir : "");
		n++;
	}
	ini_free(&ini);
	*out_len = n;
	return 0;
}

// Recursively delete a path (temp clones and stale vendor trees).
static int
rm_rf(const char* path) {
	return host_rmtree(path);
}

/* Copy one file via a full in-memory buffer (source packages, not huge assets). */
static int
copy_file(const char* src, const char* dst) {
	char* text;
	size_t n;
	FILE* f;
	int err;

	text = read_file(src, &n);
	if (text == NULL)
		return 1;
	f = fopen(dst, "wb");
	if (f == NULL) {
		free(text);
		return 1;
	}
	err = n && fwrite(text, 1, n, f) != n;
	if (fclose(f) != 0)
		err = 1;
	free(text);
	if (err)
		(void)host_unlink(dst);
	return err;
}

// Recursively copy a directory tree (or a lone file) into vendor/.
static int
copy_tree(const char* src, const char* dst) {
	HostDir* d;
	const char* name;
	char spath[1024], dpath[1024];

	if (host_is_symlink(src)) {
		char shown[HOST_PATH_MAX];

		snprintf(shown, sizeof(shown), "%s", src);
		host_path_slashify(shown);
		fprintf(stderr, "modc vendor: refusing to follow symlink %s\n", shown);
		return 1;
	}
	if (host_is_file(src))
		return copy_file(src, dst);
	if (!host_is_dir(src))
		return 1;
	if (host_mkdir(dst) != 0)
		return 1;
	d = host_opendir(src);
	if (d == NULL)
		return 1;
	while ((name = host_readdir(d)) != NULL) {
		if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))
			continue;
		if (snprintf(spath, sizeof(spath), "%s/%s", src, name) >=
		    (int)sizeof(spath) ||
		    snprintf(dpath, sizeof(dpath), "%s/%s", dst, name) >=
		    (int)sizeof(dpath)) {
			host_closedir(d);
			return 1;
		}
		if (host_is_symlink(spath)) {
			char shown[HOST_PATH_MAX];

			snprintf(shown, sizeof(shown), "%s", spath);
			host_path_slashify(shown);
			fprintf(stderr, "modc vendor: refusing to follow symlink %s\n",
				shown);
			host_closedir(d);
			return 1;
		}
		if (host_is_dir(spath)) {
			if (copy_tree(spath, dpath)) {
				host_closedir(d);
				return 1;
			}
		} else if (host_is_file(spath)) {
			if (copy_file(spath, dpath)) {
				host_closedir(d);
				return 1;
			}
		} else {
			fprintf(stderr, "modc vendor: unsupported file type %s\n", spath);
			host_closedir(d);
			return 1;
		}
	}
	host_closedir(d);
	return 0;
}

/* Content fingerprint of vendor/NAME (excludes .modc-vendor-rev and .git). */
static int
cmp_cstr(const void* a, const void* b) {
	return strcmp(*(const char* const*)a, *(const char* const*)b);
}

/* 0 ok; 1 on path overflow / depth cap (fail closed — do not omit entries). */
static int
hash_vendor_tree(const char* dir, const char* rel, uint64_t* hout, int depth) {
	HostDir* d;
	const char* name;
	char path[HOST_PATH_MAX], child_rel[HOST_PATH_MAX];
	char** names;
	int i, n, cap;
	uint64_t h;

	h = *hout;
	if (dir == NULL)
		return 0;
	if (depth > 32)
		return 1;
	d = host_opendir(dir);
	if (d == NULL) {
		*hout = cache_hash_mix(h, cache_hash_str("!opendir"));
		return 0;
	}
	names = NULL;
	n = 0;
	cap = 0;
	while ((name = host_readdir(d)) != NULL) {
		/* Build products land beside vendored packages; they are not vendored content. */
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
		    strcmp(name, ".git") == 0 || strcmp(name, ".modc-vendor-rev") == 0 ||
		    is_pkg_artifact_name(name))
			continue;
		if (n == cap) {
			cap = cap ? cap * 2 : 16;
			names = xrealloc(names, (size_t)cap * sizeof(*names));
		}
		names[n++] = xstrdup(name);
	}
	host_closedir(d);
	if (n > 1)
		qsort(names, (size_t)n, sizeof(names[0]), cmp_cstr);
	for (i = 0; i < n; i++) {
		if (snprintf(path, sizeof(path), "%s/%s", dir, names[i]) >= (int)sizeof(path) ||
		    (rel && rel[0]
			     ? snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, names[i])
			     : snprintf(child_rel, sizeof(child_rel), "%s", names[i])) >=
			(int)sizeof(child_rel)) {
			for (; i < n; i++)
				free(names[i]);
			free(names);
			return 1;
		}
		if (host_is_symlink(path)) {
			h = cache_hash_mix(h, cache_hash_str(child_rel));
			h = cache_hash_mix(h, cache_hash_str("!symlink"));
		} else if (host_is_dir(path)) {
			*hout = h;
			if (hash_vendor_tree(path, child_rel, hout, depth + 1)) {
				for (; i < n; i++)
					free(names[i]);
				free(names);
				return 1;
			}
			h = *hout;
		} else if (host_is_file(path)) {
			h = cache_hash_mix(h, cache_hash_str(child_rel));
			h = cache_mix_file(h, path);
		}
		free(names[i]);
	}
	free(names);
	*hout = h;
	return 0;
}

static int
vendor_tree_digest(const char* pkgdir, uint64_t* hout) {
	*hout = cache_hash_str("vendor-content");
	return hash_vendor_tree(pkgdir, "", hout, 0);
}

// Record pinned revision + tree digest in vendor/NAME/.modc-vendor-rev.
static int
write_stamp(const char* pkgdir, const char* rev) {
	char path[1024], hex[24];
	FILE* f;
	int err;
	uint64_t content;

	if (vendor_tree_digest(pkgdir, &content))
		return 1;
	cache_hash_hex(content, hex, sizeof(hex));
	if (snprintf(path, sizeof(path), "%s/.modc-vendor-rev", pkgdir) >= (int)sizeof(path))
		return 1;
	f = fopen(path, "w");
	if (f == NULL)
		return 1;
	err = fprintf(f, "%s\ncontent %s\n", rev, hex) < 0 || ferror(f);
	if (fclose(f) != 0)
		err = 1;
	if (err)
		(void)host_unlink(path);
	return err;
}

// Read the revision stamp written at materialize time; fails when missing or empty.
static int
read_stamp(const char* pkgdir, char* rev, size_t nrev) {
	char path[1024];
	FILE* f;

	if (snprintf(path, sizeof(path), "%s/.modc-vendor-rev", pkgdir) >= (int)sizeof(path))
		return 1;
	f = fopen(path, "r");
	if (f == NULL)
		return 1;
	if (fgets(rev, (int)nrev, f) == NULL) {
		fclose(f);
		return 1;
	}
	fclose(f);
	rev[strcspn(rev, "\r\n")] = 0;
	return rev[0] == 0;
}

/* 0 when stamp content line matches the current vendor tree digest. */
static int
stamp_content_matches(const char* pkgdir) {
	char path[1024], line[256], hex[24], want[24];
	FILE* f;
	uint64_t content;

	if (snprintf(path, sizeof(path), "%s/.modc-vendor-rev", pkgdir) >= (int)sizeof(path))
		return 1;
	f = fopen(path, "r");
	if (f == NULL)
		return 1;
	if (fgets(line, sizeof(line), f) == NULL) {
		fclose(f);
		return 1;
	}
	if (fgets(line, sizeof(line), f) == NULL) {
		fclose(f);
		return 1;
	}
	fclose(f);
	line[strcspn(line, "\r\n")] = 0;
	if (strncmp(line, "content ", 8) != 0)
		return 1;
	snprintf(want, sizeof(want), "%s", line + 8);
	if (strlen(want) != 16)
		return 1;
	if (vendor_tree_digest(pkgdir, &content))
		return 1;
	cache_hash_hex(content, hex, sizeof(hex));
	return strcmp(want, hex) == 0 ? 0 : 1;
}

// Copy a cloned (sub)tree into vendor/NAME and stamp the pinned revision.
static int
materialize_cloned(VendorCtx* ctx, LockedPkg* p, const char* srcdir) {
	char dstdir[1024];

	if (snprintf(dstdir, sizeof(dstdir), "%s/%s", ctx->vendor, p->name) >=
	    (int)sizeof(dstdir)) {
		fprintf(stderr, "modc vendor: path is too long\n");
		return 1;
	}
	if (is_dir_path(dstdir))
		rm_rf(dstdir);
	if (copy_tree(srcdir, dstdir)) {
		fprintf(stderr, "modc vendor: cannot copy %s into vendor/%s\n",
			p->git, p->name);
		return 1;
	}
	if (write_stamp(dstdir, p->rev))
		return 1;
	if (ctx->verbose)
		fprintf(stderr, "vendor: materialized %s (%s)\n", p->name, p->rev);
	return 0;
}

static int
path_present(const char* path) {
	return host_exists(path) || host_is_symlink(path);
}

// Replace vendor/ only after the complete staged tree and lockfile are ready.
static int
commit_vendor(VendorCtx* ctx, const char* staged_lock) {
	char backup[HOST_PATH_MAX], lockpath[HOST_PATH_MAX];
	char* locktext;
	size_t locklen;
	int had_vendor;

	if (snprintf(backup, sizeof(backup), "%s/.modc-vendor-old", ctx->root) >=
	    (int)sizeof(backup) ||
	    snprintf(lockpath, sizeof(lockpath), "%s/modc.lock", ctx->root) >=
	    (int)sizeof(lockpath))
		return 1;
	if (path_present(backup) && rm_rf(backup) != 0) {
		fprintf(stderr, "modc vendor: cannot remove stale vendor backup\n");
		return 1;
	}
	locktext = read_file(staged_lock, &locklen);
	if (locktext == NULL)
		return 1;
	had_vendor = path_present(ctx->final_vendor);
	if (had_vendor && host_rename(ctx->final_vendor, backup) != 0) {
		fprintf(stderr, "modc vendor: cannot preserve existing vendor/: %s\n",
			strerror(errno));
		free(locktext);
		return 1;
	}
	if (host_rename(ctx->vendor, ctx->final_vendor) != 0) {
		fprintf(stderr, "modc vendor: cannot install staged vendor/: %s\n",
			strerror(errno));
		if (had_vendor)
			(void)host_rename(backup, ctx->final_vendor);
		free(locktext);
		return 1;
	}
	if (host_write_atomic(lockpath, locktext, locklen) != 0) {
		fprintf(stderr, "modc vendor: cannot install modc.lock: %s\n",
			strerror(errno));
		(void)rm_rf(ctx->final_vendor);
		if (had_vendor && host_rename(backup, ctx->final_vendor) != 0)
			fprintf(stderr, "modc vendor: cannot restore previous vendor/\n");
		free(locktext);
		return 1;
	}
	free(locktext);
	if (had_vendor && rm_rf(backup) != 0)
		fprintf(stderr, "modc vendor: warning: cannot remove old vendor backup\n");
	return 0;
}

// Verify vendor/ exists for every lock entry and matches the stamped revision.
static int
vendor_check(VendorCtx* ctx) {
	LockedPkg pkgs[MaxLocked];
	int i, n;
	char path[1024], rev[128];

	if (load_lock(ctx, pkgs, &n))
		return 1;
	for (i = 0; i < n; i++) {
		if (snprintf(path, sizeof(path), "%s/%s", ctx->vendor, pkgs[i].name) >=
		    (int)sizeof(path)) {
			fprintf(stderr, "modc vendor: path is too long\n");
			locked_free_all(pkgs, n);
			return 1;
		}
		if (!is_dir_path(path)) {
			fprintf(stderr, "modc vendor --check: missing vendor/%s\n",
				pkgs[i].name);
			locked_free_all(pkgs, n);
			return 1;
		}
		if (read_stamp(path, rev, sizeof(rev)) || strcmp(rev, pkgs[i].rev) != 0 ||
		    stamp_content_matches(path) != 0) {
			fprintf(stderr,
				"modc vendor --check: vendor/%s is stale (run modc vendor)\n",
				pkgs[i].name);
			locked_free_all(pkgs, n);
			return 1;
		}
	}
	locked_free_all(pkgs, n);
	return 0;
}

/*
 * True (0) when pkg_dir's .modc-vendor-rev matches its [pkg.NAME] rev in
 * projroot/modc.lock and the stamped tree digest still matches on disk.
 * Used by the build cache to refuse a lock-only freeze when vendor/ is missing,
 * out of sync, or hand-edited (same idea as `modc vendor --check`).
 */
int
vendor_pkg_rev_matches(const char* projroot, const char* pkg_dir) {
	VendorCtx ctx;
	LockedPkg pkgs[MaxLocked];
	char rev[128], lockpath[1024];
	const char* name;
	int n, i, found;

	if (projroot == NULL || projroot[0] == 0 || pkg_dir == NULL || pkg_dir[0] == 0)
		return 1;
	if (snprintf(lockpath, sizeof(lockpath), "%s/modc.lock", projroot) >=
	    (int)sizeof(lockpath))
		return 1;
	if (!host_is_file(lockpath))
		return 1;
	if (read_stamp(pkg_dir, rev, sizeof(rev)) != 0)
		return 1;
	if (stamp_content_matches(pkg_dir) != 0)
		return 1;
	name = host_path_basename(pkg_dir);
	if (name == NULL || name[0] == 0)
		return 1;
	memset(&ctx, 0, sizeof(ctx));
	if (snprintf(ctx.root, sizeof(ctx.root), "%s", projroot) >= (int)sizeof(ctx.root) ||
	    snprintf(ctx.vendor, sizeof(ctx.vendor), "%s/vendor", projroot) >=
		    (int)sizeof(ctx.vendor))
		return 1;
	memset(pkgs, 0, sizeof(pkgs));
	if (load_lock(&ctx, pkgs, &n) != 0)
		return 1;
	found = 0;
	for (i = 0; i < n; i++) {
		if (strcmp(pkgs[i].name, name) != 0)
			continue;
		found = strcmp(pkgs[i].rev, rev) == 0;
		break;
	}
	locked_free_all(pkgs, n);
	return found ? 0 : 1;
}

// modc vendor entry: resolve modc.ini deps, write modc.lock, and populate vendor/.
int vendor_cmd(int argc, char** argv) {
	VendorCtx ctx;
	char inipath[1024], root[4096], stage[4096], staged_lock[4096];
	IniFile ini;
	DepSpec* roots;
	int nroots, i, err;
	LockedPkg pkgs[MaxLocked];
	int npkgs;

	memset(&ctx, 0, sizeof(ctx));
	ctx.verbose = 0;
	ctx.check_only = 0;
	root[0] = 0;
	for (i = 2; i < argc; i++) {
		if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			fprintf(stderr,
				"usage: modc vendor [options]\n"
				"\n"
				"Resolve modc.ini dependencies and populate vendor/.\n"
				"Writes modc.lock with pinned git revisions.\n"
				"\n"
				"Options:\n"
				"  -C DIR           project root (default: current directory)\n"
				"      --check      verify vendor/ matches modc.lock\n"
				"  -v, --verbose    print git operations\n"
				"  -h, --help       show help\n"
				"\n"
				"Requires git. Run from an app root with modc.ini.\n");
			return 0;
		}
		if (strcmp(argv[i], "-C") == 0) {
			if (i + 1 >= argc) {
				fprintf(stderr, "modc vendor: -C requires a directory\n");
				return 1;
			}
			if (host_abspath(argv[++i], root, sizeof(root)) != 0)
				return 1;
			continue;
		}
		if (strcmp(argv[i], "--check") == 0) {
			ctx.check_only = 1;
			continue;
		}
		if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
			ctx.verbose = 1;
			continue;
		}
		fprintf(stderr, "modc vendor: unknown option %s\n", argv[i]);
		return 1;
	}
	if (root[0] == 0) {
		if (host_getcwd(root, sizeof(root)) != 0) {
			fprintf(stderr, "modc vendor: getcwd: %s\n", strerror(errno));
			return 1;
		}
	}
	if (snprintf(ctx.root, sizeof(ctx.root), "%s", root) >= (int)sizeof(ctx.root) ||
	    snprintf(ctx.vendor, sizeof(ctx.vendor), "%s/vendor", ctx.root) >=
		    (int)sizeof(ctx.vendor) ||
	    snprintf(ctx.final_vendor, sizeof(ctx.final_vendor), "%s", ctx.vendor) >=
		    (int)sizeof(ctx.final_vendor) ||
	    snprintf(inipath, sizeof(inipath), "%s/modc.ini", ctx.root) >=
		    (int)sizeof(inipath)) {
		fprintf(stderr, "modc vendor: path is too long\n");
		return 1;
	}
	if (ctx.check_only)
		return vendor_check(&ctx);
	if (ini_load(&ini, inipath)) {
		fprintf(stderr, "modc vendor: cannot read %s\n", inipath);
		return 1;
	}
	if (parse_deps_ini(&ini, "deps", &roots, &nroots)) {
		ini_free(&ini);
		return 1;
	}
	ini_free(&ini);
	if (nroots == 0) {
		fprintf(stderr, "modc vendor: no [deps.NAME] sections in modc.ini\n");
		deps_free(roots, nroots);
		return 1;
	}
	npkgs = 0;
	if (snprintf(stage, sizeof(stage), "%s/.modc-vendor-new", ctx.root) >=
	    (int)sizeof(stage) ||
	    snprintf(staged_lock, sizeof(staged_lock), "%s/.modc-lock-new",
		     ctx.root) >= (int)sizeof(staged_lock)) {
		deps_free(roots, nroots);
		return 1;
	}
	if (path_present(stage) && rm_rf(stage) != 0) {
		fprintf(stderr, "modc vendor: cannot remove stale staging tree\n");
		deps_free(roots, nroots);
		return 1;
	}
	if (path_present(staged_lock))
		(void)host_unlink(staged_lock);
	snprintf(ctx.vendor, sizeof(ctx.vendor), "%s", stage);
	if (host_mkdir(ctx.vendor) != 0) {
		fprintf(stderr, "modc vendor: cannot create staging tree: %s\n",
			strerror(errno));
		deps_free(roots, nroots);
		return 1;
	}
	err = resolve_graph(&ctx, roots, nroots, pkgs, &npkgs);
	deps_free(roots, nroots);
	if (err) {
		(void)rm_rf(ctx.vendor);
		locked_free_all(pkgs, npkgs);
		return 1;
	}
	if (write_lock(staged_lock, pkgs, npkgs)) {
		(void)rm_rf(ctx.vendor);
		locked_free_all(pkgs, npkgs);
		return 1;
	}
	if (commit_vendor(&ctx, staged_lock)) {
		if (path_present(ctx.vendor))
			(void)rm_rf(ctx.vendor);
		(void)host_unlink(staged_lock);
		locked_free_all(pkgs, npkgs);
		return 1;
	}
	(void)host_unlink(staged_lock);
	locked_free_all(pkgs, npkgs);
	return 0;
}
