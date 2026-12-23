/*
 * Host OS helpers for the modc driver (paths, dirs, processes).
 */
#include "host_os.h"
#include "ast.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <dirent.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

struct HostDir {
#ifdef _WIN32
	HANDLE h;
	WIN32_FIND_DATAA fd;
	int first;
	char name[MAX_PATH];
#else
	DIR* d;
#endif
};

// True if c is a path separator (/ or \).
int
host_path_is_sep(int c) {
	return c == '/' || c == '\\';
}

// True if path is absolute on this host (drive letter or leading /).
int
host_path_is_abs(const char* path) {
	if (path == NULL || path[0] == 0)
		return 0;
#ifdef _WIN32
	if (host_path_is_sep((unsigned char)path[0]))
		return 1;
	if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
	    path[1] == ':')
		return 1;
	return 0;
#else
	return path[0] == '/';
#endif
}

// Pointer to the last path separator in path, or NULL.
const char*
host_path_last_sep(const char* path) {
	const char *p, *last;

	if (path == NULL)
		return NULL;
	last = NULL;
	for (p = path; *p; p++)
		if (host_path_is_sep((unsigned char)*p))
			last = p;
	return last;
}

// Basename of path (after last separator), or path itself.
const char*
host_path_basename(const char* path) {
	const char* sep;

	if (path == NULL || path[0] == 0)
		return path;
	sep = host_path_last_sep(path);
	return sep ? sep + 1 : path;
}

// True if path contains a / or \ separator.
int
host_path_has_sep(const char* path) {
	const char* p;

	if (path == NULL)
		return 0;
	for (p = path; *p; p++)
		if (host_path_is_sep((unsigned char)*p))
			return 1;
	return 0;
}

// Separator for PATH-like lists (MODC_PATH, INCLUDE).
char
host_path_list_sep(void) {
#ifdef _WIN32
	return ';';
#else
	return ':';
#endif
}

// Normalize backslashes to / in place for portable cache keys.
void
host_path_slashify(char* path) {
	char* p;

	if (path == NULL)
		return;
	for (p = path; *p; p++)
		if (*p == '\\')
			*p = '/';
}

// Write the parent directory of path into out ("." if none).
void
host_dirname(const char* path, char* out, size_t n) {
	const char* slash;
	size_t len;

	if (path == NULL || path[0] == 0) {
		snprintf(out, n, ".");
		return;
	}
	slash = host_path_last_sep(path);
	if (slash == NULL) {
		snprintf(out, n, ".");
		return;
	}
	if (slash == path) {
		snprintf(out, n, "%c", *slash == '\\' ? '\\' : '/');
		return;
	}
#ifdef _WIN32
	/* "C:/" → keep drive root */
	if (slash == path + 2 && path[1] == ':') {
		snprintf(out, n, "%c:/", path[0]);
		return;
	}
#endif
	len = (size_t)(slash - path);
	if (len == 0)
		len = 1;
	if (len >= n)
		len = n - 1;
	memcpy(out, path, len);
	out[len] = 0;
}

// Heap-join a/b; absolute b replaces a.
char*
host_join_path(const char* a, const char* b) {
	size_t na, nb;
	char* p;

	if (b && host_path_is_abs(b))
		return xstrdup(b);
	na = a ? strlen(a) : 0;
	nb = b ? strlen(b) : 0;
	p = xmalloc(na + nb + 2);
	if (na == 0 || (na == 1 && a[0] == '.')) {
		memcpy(p, b ? b : "", nb + 1);
		return p;
	}
	memcpy(p, a, na);
	if (!host_path_is_sep((unsigned char)a[na - 1])) {
		p[na] = '/';
		memcpy(p + na + 1, b ? b : "", nb + 1);
	} else
		memcpy(p + na, b ? b : "", nb + 1);
	return p;
}

// Resolve path to an absolute string in out; 0 on success.
int
host_abspath(const char* path, char* out, size_t n) {
	char cwd[HOST_PATH_MAX], resolved[HOST_PATH_MAX];

	if (path == NULL || out == NULL || n == 0)
		return -1;
	if (host_path_is_abs(path)) {
		if (host_realpath(path, resolved, sizeof(resolved)) == 0)
			return snprintf(out, n, "%s", resolved) >= (int)n ? -1 : 0;
		return snprintf(out, n, "%s", path) >= (int)n ? -1 : 0;
	}
	if (host_getcwd(cwd, sizeof(cwd)) != 0)
		return -1;
	if (snprintf(resolved, sizeof(resolved), "%s/%s", cwd, path) >= (int)sizeof(resolved))
		return -1;
	if (host_realpath(resolved, out, n) == 0)
		return 0;
	return snprintf(out, n, "%s", resolved) >= (int)n ? -1 : 0;
}

#ifdef _WIN32

// Canonicalize existing path (realpath / GetFullPathName); 0 on success.
int
host_realpath(const char* path, char* out, size_t n) {
	char buf[HOST_PATH_MAX];
	DWORD r;

	if (path == NULL || out == NULL || n == 0)
		return -1;
	r = GetFullPathNameA(path, (DWORD)sizeof(buf), buf, NULL);
	if (r == 0 || r >= sizeof(buf))
		return -1;
	host_path_slashify(buf);
	if (strlen(buf) >= n)
		return -1;
	memcpy(out, buf, strlen(buf) + 1);
	return 0;
}

// Absolute path of the running modc binary into out.
int
host_exe_path(char* out, size_t n, const char* argv0) {
	char buf[HOST_PATH_MAX];
	DWORD r;

	(void)argv0;
	r = GetModuleFileNameA(NULL, buf, (DWORD)sizeof(buf));
	if (r == 0 || r >= sizeof(buf))
		return -1;
	host_path_slashify(buf);
	if (strlen(buf) >= n)
		return -1;
	memcpy(out, buf, strlen(buf) + 1);
	return 0;
}

// Current working directory into out; 0 on success.
int
host_getcwd(char* out, size_t n) {
	if (_getcwd(out, (int)n) == NULL)
		return -1;
	host_path_slashify(out);
	return 0;
}

// True if path names an existing directory.
int
host_is_dir(const char* path) {
	DWORD a;

	if (path == NULL || path[0] == 0)
		return 0;
	a = GetFileAttributesA(path);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// True if path names an existing regular file.
int
host_is_file(const char* path) {
	DWORD a;

	if (path == NULL || path[0] == 0)
		return 0;
	a = GetFileAttributesA(path);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// mtime (unix nanoseconds since epoch) + size for cache keys; 0 on success.
int
host_file_stamp(const char* path, long long* mtime_nsec, unsigned long long* size) {
	WIN32_FILE_ATTRIBUTE_DATA fad;
	ULARGE_INTEGER u;

	if (path == NULL || path[0] == 0 || mtime_nsec == NULL || size == NULL)
		return -1;
	if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad))
		return -1;
	if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		return -1;
	u.LowPart = fad.ftLastWriteTime.dwLowDateTime;
	u.HighPart = fad.ftLastWriteTime.dwHighDateTime;
	/* FILETIME (100ns since 1601) → unix nanoseconds. */
	*mtime_nsec = (long long)((u.QuadPart - 116444736000000000ULL) * 100ULL);
	u.LowPart = fad.nFileSizeLow;
	u.HighPart = fad.nFileSizeHigh;
	*size = u.QuadPart;
	return 0;
}

// Resolve bare name on PATH (PATHEXT-aware); 0 on success.
int
host_resolve_on_path(const char* name, char* out, size_t n) {
	char* path;
	char* buf;
	char* p;
	char piece[HOST_PATH_MAX];
	char cand[HOST_PATH_MAX];
	static const char* exts[] = { "", ".exe", ".bat", ".cmd", NULL };
	size_t len;
	int i;

	if (name == NULL || name[0] == 0 || out == NULL || n == 0)
		return -1;
	out[0] = 0;
	if (host_path_has_sep(name)) {
		if (host_is_file(name)) {
			snprintf(out, n, "%s", name);
			return 0;
		}
		return -1;
	}
	path = getenv("PATH");
	if (path == NULL || path[0] == 0)
		return -1;
	buf = xstrdup(path);
	for (p = buf; *p;) {
		char* end = strchr(p, ';');
		len = end ? (size_t)(end - p) : strlen(p);
		if (len > 0 && len < sizeof(piece)) {
			memcpy(piece, p, len);
			piece[len] = 0;
			for (i = 0; exts[i]; i++) {
				snprintf(cand, sizeof(cand), "%s\\%s%s", piece, name, exts[i]);
				if (host_is_file(cand)) {
					snprintf(out, n, "%s", cand);
					free(buf);
					return 0;
				}
			}
		}
		if (end == NULL)
			break;
		p = end + 1;
	}
	free(buf);
	return -1;
}

// True if path is a symbolic link, junction, or other reparse point.
int
host_is_symlink(const char* path) {
	DWORD a;

	if (path == NULL || path[0] == 0)
		return 0;
	a = GetFileAttributesA(path);
	return a != INVALID_FILE_ATTRIBUTES &&
	       (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

// True if path exists (file or directory).
int
host_exists(const char* path) {
	DWORD a;

	if (path == NULL || path[0] == 0)
		return 0;
	a = GetFileAttributesA(path);
	return a != INVALID_FILE_ATTRIBUTES;
}

// 0 if path is readable; -1 otherwise.
int
host_access_read(const char* path) {
	return _access(path, 4) == 0 ? 0 : -1;
}

/* 0 if path is writable; -1 otherwise. */
int
host_access_write(const char* path) {
	return _access(path, 2) == 0 ? 0 : -1;
}

// Create one directory (not parents); 0 if created or already exists.
int
host_mkdir(const char* path) {
	if (_mkdir(path) == 0)
		return 0;
	if (errno == EEXIST)
		return 0;
	return -1;
}

// Remove an empty directory; 0 on success.
int
host_rmdir(const char* path) {
	return _rmdir(path) == 0 ? 0 : -1;
}

// Delete a file; 0 on success.
int
host_unlink(const char* path) {
	return _unlink(path) == 0 ? 0 : -1;
}

// Rename without replacing an existing destination.
int
host_rename(const char* from, const char* to) {
	return MoveFileExA(from, to, MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}

// Write through a same-directory temporary file, then atomically replace path.
int
host_write_atomic(const char* path, const void* data, size_t len) {
	char dir[HOST_PATH_MAX], tmp[HOST_PATH_MAX];
	const unsigned char* p;
	HANDLE h;
	DWORD attrs, wrote, chunk, err;
	unsigned i;
	size_t off;

	if (path == NULL || data == NULL) {
		errno = EINVAL;
		return -1;
	}
	host_dirname(path, dir, sizeof(dir));
	h = INVALID_HANDLE_VALUE;
	tmp[0] = 0;
	for (i = 0; i < 10000; i++) {
		if (snprintf(tmp, sizeof(tmp), "%s/.modc-format-%lu-%lu.tmp", dir,
			     (unsigned long)GetCurrentProcessId(),
			     (unsigned long)(GetTickCount() + i)) >= (int)sizeof(tmp)) {
			errno = ENAMETOOLONG;
			return -1;
		}
		h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW,
				FILE_ATTRIBUTE_NORMAL, NULL);
		if (h != INVALID_HANDLE_VALUE)
			break;
		err = GetLastError();
		if (err != ERROR_FILE_EXISTS && err != ERROR_ALREADY_EXISTS) {
			errno = EIO;
			return -1;
		}
	}
	if (h == INVALID_HANDLE_VALUE) {
		errno = EEXIST;
		return -1;
	}
	p = data;
	off = 0;
	while (off < len) {
		chunk = len - off > 0x7fffffffU ? 0x7fffffffU : (DWORD)(len - off);
		if (!WriteFile(h, p + off, chunk, &wrote, NULL) || wrote == 0)
			goto fail;
		off += wrote;
	}
	if (!FlushFileBuffers(h))
		goto fail;
	if (!CloseHandle(h)) {
		h = INVALID_HANDLE_VALUE;
		goto fail;
	}
	h = INVALID_HANDLE_VALUE;
	attrs = GetFileAttributesA(path);
	if (attrs != INVALID_FILE_ATTRIBUTES && !SetFileAttributesA(tmp, attrs))
		goto fail;
	if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		goto fail;
	return 0;

fail:
	if (h != INVALID_HANDLE_VALUE)
		CloseHandle(h);
	SetFileAttributesA(tmp, FILE_ATTRIBUTE_NORMAL);
	DeleteFileA(tmp);
	errno = EIO;
	return -1;
}

// Replace to with existing file from (from is removed / renamed onto to).
int
host_publish_file(const char* from, const char* to) {
	if (from == NULL || to == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (!MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileA(from);
		errno = EIO;
		return -1;
	}
	return 0;
}

// Create a unique temp directory named with prefix; path in out.
int
host_mkdtemp(char* out, size_t n, const char* prefix) {
	char tmp[MAX_PATH], path[MAX_PATH];
	unsigned i;
	DWORD tick;

	if (GetTempPathA((DWORD)sizeof(tmp), tmp) == 0)
		return -1;
	tick = GetTickCount();
	for (i = 0; i < 10000; i++) {
		snprintf(path, sizeof(path), "%s%s-%u", tmp, prefix ? prefix : "modc",
			 (unsigned)(tick + i));
		if (_mkdir(path) == 0) {
			host_path_slashify(path);
			if (strlen(path) >= n)
				return -1;
			memcpy(out, path, strlen(path) + 1);
			return 0;
		}
	}
	return -1;
}

// Open a directory for iteration, or NULL on failure.
HostDir*
host_opendir(const char* path) {
	HostDir* d;
	char pat[HOST_PATH_MAX];
	size_t n;

	if (path == NULL || path[0] == 0)
		path = ".";
	n = strlen(path);
	if (n + 3 >= sizeof(pat))
		return NULL;
	memcpy(pat, path, n + 1);
	if (n > 0 && !host_path_is_sep((unsigned char)pat[n - 1])) {
		pat[n] = '\\';
		pat[n + 1] = 0;
		n++;
	}
	memcpy(pat + n, "*", 2);
	d = xmalloc(sizeof(*d));
	d->h = FindFirstFileA(pat, &d->fd);
	if (d->h == INVALID_HANDLE_VALUE) {
		free(d);
		return NULL;
	}
	d->first = 1;
	return d;
}

// Next entry name in d, or NULL when exhausted.
const char*
host_readdir(HostDir* d) {
	if (d == NULL)
		return NULL;
	for (;;) {
		if (!d->first) {
			if (!FindNextFileA(d->h, &d->fd))
				return NULL;
		}
		d->first = 0;
		snprintf(d->name, sizeof(d->name), "%s", d->fd.cFileName);
		return d->name;
	}
}

// Close and free a HostDir from host_opendir.
void
host_closedir(HostDir* d) {
	if (d == NULL)
		return;
	if (d->h != INVALID_HANDLE_VALUE)
		FindClose(d->h);
	free(d);
}

/*
 * Recursively delete a file or directory tree; 0 on success.
 *
 * Opens each path with FILE_FLAG_OPEN_REPARSE_POINT so junctions/symlinks are
 * never followed (delete the reparse node only). For real directories, pins the
 * opened object via GetFinalPathNameByHandle and enumerates that path while
 * holding the handle — a path→junction swap cannot divert the walk (mirrors
 * Unix O_NOFOLLOW + openat).
 */
static int
rmtree_one(const char* path) {
	HANDLE h, find;
	BY_HANDLE_FILE_INFORMATION info;
	WIN32_FIND_DATAA fd;
	char real[HOST_PATH_MAX], pat[HOST_PATH_MAX], child[HOST_PATH_MAX];
	DWORD attrs, n;

	if (path == NULL || path[0] == 0)
		return -1;

	h = CreateFileA(path, GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
			OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		h = CreateFileA(path, GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
				OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
		if (h == INVALID_HANDLE_VALUE) {
			attrs = GetFileAttributesA(path);
			if (attrs == INVALID_FILE_ATTRIBUTES)
				return -1;
			/* Reparse node we could not open: remove the node only. */
			if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
				if (attrs & FILE_ATTRIBUTE_DIRECTORY)
					return host_rmdir(path);
				return host_unlink(path);
			}
			if (attrs & FILE_ATTRIBUTE_DIRECTORY)
				return -1;
			return host_unlink(path);
		}
	}

	if (!GetFileInformationByHandle(h, &info)) {
		CloseHandle(h);
		return -1;
	}
	attrs = info.dwFileAttributes;
	if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
		CloseHandle(h);
		if (attrs & FILE_ATTRIBUTE_DIRECTORY)
			return host_rmdir(path);
		return host_unlink(path);
	}
	if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
		CloseHandle(h);
		return host_unlink(path);
	}

	n = GetFinalPathNameByHandleA(h, real, (DWORD)sizeof(real), FILE_NAME_NORMALIZED);
	if (n == 0 || n >= sizeof(real)) {
		CloseHandle(h);
		return -1;
	}
	if (snprintf(pat, sizeof(pat), "%s\\*", real) >= (int)sizeof(pat)) {
		CloseHandle(h);
		return -1;
	}

	find = FindFirstFileA(pat, &fd);
	if (find == INVALID_HANDLE_VALUE) {
		CloseHandle(h);
		if (host_rmdir(real) == 0) {
			(void)host_rmdir(path);
			return 0;
		}
		return host_rmdir(path);
	}
	do {
		if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
			continue;
		if (snprintf(child, sizeof(child), "%s\\%s", real, fd.cFileName) >=
		    (int)sizeof(child)) {
			FindClose(find);
			CloseHandle(h);
			return -1;
		}
		if (rmtree_one(child) != 0) {
			FindClose(find);
			CloseHandle(h);
			return -1;
		}
	} while (FindNextFileA(find, &fd));
	FindClose(find);
	CloseHandle(h);

	/* Remove the emptied directory (real); then any junction left at path. */
	if (host_rmdir(real) == 0) {
		(void)host_rmdir(path);
		return 0;
	}
	return host_rmdir(path);
}

// Remove path recursively (file or directory tree).
int
host_rmtree(const char* path) {
	return rmtree_one(path);
}

// Spawn argv[0] with argv and wait; returns child exit status.
int
host_spawn_wait(const char* const argv[]) {
	intptr_t r;

	if (argv == NULL || argv[0] == NULL)
		return -1;
	r = _spawnvp(_P_WAIT, argv[0], argv);
	if (r < 0)
		return -1;
	return (int)r;
}

// Spawn argv, suppress stderr, and capture the first stdout token.
int
host_spawn_capture(const char* const argv[], char* out, size_t out_len) {
	char buf[512];
	int pipefd[2], saveout, saveerr, nullfd, st, n, got;
	intptr_t proc;
	size_t used, i;

	if (argv == NULL || argv[0] == NULL || out == NULL || out_len == 0)
		return 1;
	out[0] = 0;
	if (_pipe(pipefd, 4096, _O_BINARY) != 0)
		return 1;
	saveout = _dup(1);
	saveerr = _dup(2);
	nullfd = _open("nul", _O_WRONLY);
	if (saveout < 0 || saveerr < 0 || nullfd < 0) {
		if (saveout >= 0)
			_close(saveout);
		if (saveerr >= 0)
			_close(saveerr);
		if (nullfd >= 0)
			_close(nullfd);
		_close(pipefd[0]);
		_close(pipefd[1]);
		return 1;
	}
	fflush(stdout);
	fflush(stderr);
	_dup2(pipefd[1], 1);
	_dup2(nullfd, 2);
	proc = _spawnvp(_P_NOWAIT, argv[0], argv);
	_dup2(saveout, 1);
	_dup2(saveerr, 2);
	_close(saveout);
	_close(saveerr);
	_close(nullfd);
	_close(pipefd[1]);
	if (proc < 0) {
		_close(pipefd[0]);
		return 1;
	}
	used = 0;
	got = 0;
	while ((n = _read(pipefd[0], buf, sizeof(buf))) > 0) {
		for (i = 0; i < (size_t)n; i++) {
			if (isspace((unsigned char)buf[i])) {
				if (used)
					got = 1;
			} else if (!got && used + 1 < out_len)
				out[used++] = buf[i];
		}
	}
	_close(pipefd[0]);
	out[used] = 0;
	if (_cwait(&st, proc, 0) < 0)
		return 1;
	return st != 0 || out[0] == 0;
}

// Start argv without waiting (Windows process handle as HostPid).
HostPid
host_spawn_async(const char* const argv[]) {
	intptr_t proc;

	if (argv == NULL || argv[0] == NULL)
		return (HostPid)-1;
	proc = _spawnvp(_P_NOWAIT, argv[0], (char* const*)argv);
	if (proc < 0)
		return (HostPid)-1;
	return (HostPid)proc;
}

// Wait for host_spawn_async; returns exit status or -1.
int
host_wait_pid(HostPid pid) {
	int st;

	if (pid < 0)
		return -1;
	if (_cwait(&st, (intptr_t)pid, 0) < 0)
		return -1;
	return st;
}

// Logical CPU count for parallel job pools.
int
host_ncpu(void) {
	SYSTEM_INFO si;
	int n;

	GetSystemInfo(&si);
	n = (int)si.dwNumberOfProcessors;
	return n > 0 ? n : 1;
}

// True when stderr is a TTY (user-facing progress).
int
host_stderr_tty(void) {
	return _isatty(_fileno(stderr));
}

int
host_stdout_tty(void) {
	return _isatty(_fileno(stdout));
}

void
host_tty_color_prep(FILE* f) {
	HANDLE h;
	DWORD mode;

	if (f == NULL || !_isatty(_fileno(f)))
		return;
	h = (HANDLE)_get_osfhandle(_fileno(f));
	if (h == INVALID_HANDLE_VALUE)
		return;
	if (!GetConsoleMode(h, &mode))
		return;
	mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
	SetConsoleMode(h, mode);
}

// Monotonic milliseconds for progress durations.
long long
host_mono_ms(void) {
	return (long long)GetTickCount64();
}

#else /* POSIX */

int
host_realpath(const char* path, char* out, size_t n) {
	char buf[HOST_PATH_MAX];

	if (path == NULL || out == NULL || n == 0)
		return -1;
	if (realpath(path, buf) == NULL)
		return -1;
	if (strlen(buf) >= n)
		return -1;
	memcpy(out, buf, strlen(buf) + 1);
	return 0;
}

// Absolute path of the running modc binary into out.
int
host_exe_path(char* out, size_t n, const char* argv0) {
	char buf[HOST_PATH_MAX], resolved[HOST_PATH_MAX];
#ifdef __APPLE__
	uint32_t sz;
#endif
	ssize_t r;

#ifdef __linux__
	r = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	if (r > 0) {
		buf[r] = 0;
		if (realpath(buf, resolved) != NULL) {
			snprintf(out, n, "%s", resolved);
			return 0;
		}
		snprintf(out, n, "%s", buf);
		return 0;
	}
#endif
#ifdef __APPLE__
	sz = (uint32_t)sizeof(buf);
	if (_NSGetExecutablePath(buf, &sz) == 0) {
		if (realpath(buf, resolved) != NULL) {
			snprintf(out, n, "%s", resolved);
			return 0;
		}
		snprintf(out, n, "%s", buf);
		return 0;
	}
#endif
	(void)r;
	if (argv0 == NULL || argv0[0] == 0)
		return -1;
	if (strchr(argv0, '/') != NULL) {
		if (realpath(argv0, resolved) != NULL) {
			snprintf(out, n, "%s", resolved);
			return 0;
		}
		snprintf(out, n, "%s", argv0);
		return 0;
	}
	return -1;
}

// Current working directory into out; 0 on success.
int
host_getcwd(char* out, size_t n) {
	return getcwd(out, n) == NULL ? -1 : 0;
}

// True if path names an existing directory.
int
host_is_dir(const char* path) {
	struct stat st;

	if (path == NULL || path[0] == 0)
		return 0;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// True if path names an existing regular file.
int
host_is_file(const char* path) {
	struct stat st;

	if (path == NULL || path[0] == 0)
		return 0;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// mtime (unix nanoseconds since epoch) + size for cache keys; 0 on success.
int
host_file_stamp(const char* path, long long* mtime_nsec, unsigned long long* size) {
	struct stat st;

	if (path == NULL || path[0] == 0 || mtime_nsec == NULL || size == NULL)
		return -1;
	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
		return -1;
#if defined(__APPLE__)
	*mtime_nsec = (long long)st.st_mtimespec.tv_sec * 1000000000LL +
		      (long long)st.st_mtimespec.tv_nsec;
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
	defined(__NetBSD__) || defined(__sun)
	*mtime_nsec = (long long)st.st_mtim.tv_sec * 1000000000LL + (long long)st.st_mtim.tv_nsec;
#else
	*mtime_nsec = (long long)st.st_mtime * 1000000000LL;
#endif
	*size = (unsigned long long)st.st_size;
	return 0;
}

// Resolve bare name on PATH; 0 on success.
int
host_resolve_on_path(const char* name, char* out, size_t n) {
	const char* path;
	char piece[HOST_PATH_MAX];
	char cand[HOST_PATH_MAX];
	size_t len;

	if (name == NULL || name[0] == 0 || out == NULL || n == 0)
		return -1;
	out[0] = 0;
	if (host_path_has_sep(name)) {
		if (host_is_file(name)) {
			snprintf(out, n, "%s", name);
			return 0;
		}
		return -1;
	}
	path = getenv("PATH");
	if (path == NULL)
		return -1;
	for (;;) {
		len = 0;
		while (path[len] && path[len] != ':')
			len++;
		if (len > 0 && len < sizeof(piece)) {
			memcpy(piece, path, len);
			piece[len] = 0;
			snprintf(cand, sizeof(cand), "%s/%s", piece, name);
			if (host_is_file(cand)) {
				snprintf(out, n, "%s", cand);
				return 0;
			}
		}
		if (path[len] == 0)
			break;
		path += len + 1;
	}
	return -1;
}

// True if path itself is a symbolic link (do not follow it).
int
host_is_symlink(const char* path) {
	struct stat st;

	return path && path[0] && lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

// True if path exists (file or directory).
int
host_exists(const char* path) {
	struct stat st;

	return path && path[0] && stat(path, &st) == 0;
}

// 0 if path is readable; -1 otherwise.
int
host_access_read(const char* path) {
	return access(path, R_OK) == 0 ? 0 : -1;
}

/* 0 if path is writable; -1 otherwise. */
int
host_access_write(const char* path) {
	char tmp[HOST_PATH_MAX];
	int fd;

	if (access(path, W_OK) != 0)
		return -1;
	/* access() ignores sandbox denials (e.g. Homebrew builds); probe for real. */
	if (snprintf(tmp, sizeof(tmp), "%s/.modc-probe-XXXXXX", path) >= (int)sizeof(tmp))
		return -1;
	fd = mkstemp(tmp);
	if (fd < 0)
		return -1;
	close(fd);
	unlink(tmp);
	return 0;
}

// Create one directory (not parents); 0 if created or already exists.
int
host_mkdir(const char* path) {
	if (mkdir(path, 0755) == 0)
		return 0;
	if (errno == EEXIST)
		return 0;
	return -1;
}

// Remove an empty directory; 0 on success.
int
host_rmdir(const char* path) {
	return rmdir(path) == 0 ? 0 : -1;
}

// Delete a file; 0 on success.
int
host_unlink(const char* path) {
	return unlink(path) == 0 ? 0 : -1;
}

// Rename without replacing an existing destination.
int
host_rename(const char* from, const char* to) {
	if (host_exists(to) || host_is_symlink(to)) {
		errno = EEXIST;
		return -1;
	}
	return rename(from, to) == 0 ? 0 : -1;
}

// Write through a same-directory temporary file, then atomically replace path.
int
host_write_atomic(const char* path, const void* data, size_t len) {
	char dir[HOST_PATH_MAX], tmp[HOST_PATH_MAX];
	const unsigned char* p;
	struct stat st;
	ssize_t n;
	size_t off;
	int fd, saved;

	if (path == NULL || data == NULL) {
		errno = EINVAL;
		return -1;
	}
	host_dirname(path, dir, sizeof(dir));
	if (snprintf(tmp, sizeof(tmp), "%s/.modc-format-XXXXXX", dir) >=
	    (int)sizeof(tmp)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	fd = mkstemp(tmp);
	if (fd < 0)
		return -1;
	if (stat(path, &st) == 0 && fchmod(fd, st.st_mode & 07777) != 0)
		goto fail;
	p = data;
	off = 0;
	while (off < len) {
		n = write(fd, p + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			goto fail;
		}
		if (n == 0) {
			errno = EIO;
			goto fail;
		}
		off += (size_t)n;
	}
	while (fsync(fd) != 0) {
		if (errno != EINTR)
			goto fail;
	}
	if (close(fd) != 0) {
		fd = -1;
		goto fail;
	}
	fd = -1;
	if (rename(tmp, path) != 0)
		goto fail;
	return 0;

fail:
	saved = errno;
	if (fd >= 0)
		close(fd);
	unlink(tmp);
	errno = saved;
	return -1;
}

// Replace to with existing file from (from is removed / renamed onto to).
int
host_publish_file(const char* from, const char* to) {
	if (from == NULL || to == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (rename(from, to) != 0) {
		int saved = errno;
		unlink(from);
		errno = saved;
		return -1;
	}
	return 0;
}

// Create a unique temp directory named with prefix; path in out.
int
host_mkdtemp(char* out, size_t n, const char* prefix) {
	char tmpl[256];

	snprintf(tmpl, sizeof(tmpl), "/tmp/%s-XXXXXX", prefix ? prefix : "modc");
	if (mkdtemp(tmpl) == NULL)
		return -1;
	if (strlen(tmpl) >= n)
		return -1;
	memcpy(out, tmpl, strlen(tmpl) + 1);
	return 0;
}

// Open a directory for iteration, or NULL on failure.
HostDir*
host_opendir(const char* path) {
	HostDir* d;
	DIR* dir;

	dir = opendir(path ? path : ".");
	if (dir == NULL)
		return NULL;
	d = xmalloc(sizeof(*d));
	d->d = dir;
	return d;
}

// Next entry name in d, or NULL when exhausted.
const char*
host_readdir(HostDir* d) {
	struct dirent* e;

	if (d == NULL || d->d == NULL)
		return NULL;
	e = readdir(d->d);
	return e ? e->d_name : NULL;
}

// Close and free a HostDir from host_opendir.
void
host_closedir(HostDir* d) {
	if (d == NULL)
		return;
	if (d->d)
		closedir(d->d);
	free(d);
}

/*
 * Recursively delete under parentfd/name (parentfd < 0 ⇒ name is absolute/relative).
 * Uses O_NOFOLLOW + openat/unlinkat so a dir→symlink race cannot escape the tree.
 */
static int
rmtree_at(int parentfd, const char* name) {
	struct stat st;
	int fd;
	DIR* d;
	struct dirent* e;

	if (name == NULL || name[0] == 0)
		return -1;
	if (parentfd >= 0) {
		if (fstatat(parentfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
			return -1;
	} else if (lstat(name, &st) != 0)
		return -1;
	if (!S_ISDIR(st.st_mode)) {
		if (parentfd >= 0)
			return unlinkat(parentfd, name, 0) == 0 ? 0 : -1;
		return host_unlink(name);
	}
	if (parentfd >= 0)
		fd = openat(parentfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	else
		fd = open(name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (fd < 0) {
		/* Race: became a non-dir/symlink — unlink the path, not follow it. */
		if (parentfd >= 0) {
			if (fstatat(parentfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
			    !S_ISDIR(st.st_mode))
				return unlinkat(parentfd, name, 0) == 0 ? 0 : -1;
			return -1;
		}
		if (lstat(name, &st) == 0 && !S_ISDIR(st.st_mode))
			return host_unlink(name);
		return -1;
	}
	d = fdopendir(fd);
	if (d == NULL) {
		close(fd);
		return -1;
	}
	while ((e = readdir(d)) != NULL) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;
		if (rmtree_at(fd, e->d_name) != 0) {
			closedir(d);
			return -1;
		}
	}
	closedir(d); /* closes fd */
	if (parentfd >= 0)
		return unlinkat(parentfd, name, AT_REMOVEDIR) == 0 ? 0 : -1;
	return host_rmdir(name);
}

// Remove path recursively (file or directory tree).
int
host_rmtree(const char* path) {
	return rmtree_at(-1, path);
}

// Spawn argv[0] with argv and wait; returns child exit status.
int
host_spawn_wait(const char* const argv[]) {
	pid_t pid;
	int st;

	if (argv == NULL || argv[0] == NULL)
		return -1;
	pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		execvp(argv[0], (char* const*)argv);
		_exit(127);
	}
	if (waitpid(pid, &st, 0) < 0)
		return -1;
	if (WIFEXITED(st))
		return WEXITSTATUS(st);
	return -1;
}

// Spawn argv, suppress stderr, and capture the first stdout token.
int
host_spawn_capture(const char* const argv[], char* out, size_t out_len) {
	char buf[512];
	int pipefd[2], nullfd, st, n, got;
	pid_t pid;
	size_t used, i;

	if (argv == NULL || argv[0] == NULL || out == NULL || out_len == 0)
		return 1;
	out[0] = 0;
	if (pipe(pipefd) != 0)
		return 1;
	pid = fork();
	if (pid < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return 1;
	}
	if (pid == 0) {
		close(pipefd[0]);
		if (dup2(pipefd[1], STDOUT_FILENO) < 0)
			_exit(127);
		close(pipefd[1]);
		nullfd = open("/dev/null", O_WRONLY);
		if (nullfd >= 0) {
			(void)dup2(nullfd, STDERR_FILENO);
			close(nullfd);
		}
		execvp(argv[0], (char* const*)argv);
		_exit(127);
	}
	close(pipefd[1]);
	used = 0;
	got = 0;
	while ((n = (int)read(pipefd[0], buf, sizeof(buf))) > 0) {
		for (i = 0; i < (size_t)n; i++) {
			if (isspace((unsigned char)buf[i])) {
				if (used)
					got = 1;
			} else if (!got && used + 1 < out_len)
				out[used++] = buf[i];
		}
	}
	close(pipefd[0]);
	out[used] = 0;
	if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st))
		return 1;
	return WEXITSTATUS(st) != 0 || out[0] == 0;
}

// Start argv without waiting (POSIX pid as HostPid).
HostPid
host_spawn_async(const char* const argv[]) {
	pid_t pid;

	if (argv == NULL || argv[0] == NULL)
		return (HostPid)-1;
	pid = fork();
	if (pid < 0)
		return (HostPid)-1;
	if (pid == 0) {
		execvp(argv[0], (char* const*)argv);
		_exit(127);
	}
	return (HostPid)pid;
}

// Wait for host_spawn_async; returns exit status or -1.
int
host_wait_pid(HostPid pid) {
	int st;

	if (pid < 0)
		return -1;
	if (waitpid((pid_t)pid, &st, 0) < 0)
		return -1;
	if (WIFEXITED(st))
		return WEXITSTATUS(st);
	return -1;
}

// Logical CPU count for parallel job pools.
int
host_ncpu(void) {
	long n;

	n = sysconf(_SC_NPROCESSORS_ONLN);
	if (n < 1)
		n = 1;
	return (int)n;
}

// True when stderr is a TTY (user-facing progress).
int
host_stderr_tty(void) {
	return isatty(fileno(stderr));
}

int
host_stdout_tty(void) {
	return isatty(fileno(stdout));
}

void
host_tty_color_prep(FILE* f) {
	(void)f;
}

// Monotonic milliseconds for progress durations.
long long
host_mono_ms(void) {
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (long long)ts.tv_sec * 1000 + (long long)ts.tv_nsec / 1000000;
}

#endif
