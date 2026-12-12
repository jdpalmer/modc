// os — process environment, cwd, clock, exit, Cmd, Poll. Not POSIX and not Win32.
//
// os_env views the process environment until the next os_set_env of that key
// (on Win32, until the next os_env or os_set_env). Empty val unsets. NUL
// copies use a 4 KiB stack buffer. os_cwd / os_temp_dir / os_look_path mint a
// logical slash-path view into a caller Pool. Cmd spawns argv (no
// shell). Poll waits on File and Cmd. POSIX uses curated host/include stubs
// (unistd, time, …), not system headers.
#include <path>
#include <fs>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static enum { OsCap = 4096 };

// Cmd stdio stream selectors.
enum {
	StdIn = 0,
	StdOut = 1,
	StdErr = 2
};

// Cmd.stdio modes: inherit the parent's stream, or connect it to the null device.
enum {
	IoInherit = 0,
	IoNull = 1
};

// Poll event bits (add_file events and ready_file results).
enum : unsigned {
	PollIn = 1,
	PollOut = 2,
	PollHup = 4,
	PollErr = 8
};

// Child process (argv spawn, no shell); zero-init then init. Do not copy by value.
struct Cmd {
	static void* native;
};

// Readiness set over File and Cmd; do not copy by value.
struct Poll {
	static void* native;
};

static char[..] os_empty() {
	return ranged((char*)0, 0);
}

static int os_zcopy(const char[..] s, char* buf, size_t cap) {
	size_t n = len(s);
	if (buf == NULL || n + 1 > cap || (n > 0 && (void*)s == NULL)) {
		return 0;
	}
	if (n > 0) {
		memcpy(buf, ptr(s), n);
	}
	{
		char[..] room = ranged(buf, cap);
		room[n] = 0;
	}
	return 1;
}

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <pwd.h>
#include <fcntl.h>
#include <time.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/wait.h>
#include <poll.h>
#endif

// Look up key in the process environment. The value is a view into process
// storage: valid until the next os_set_env of that key (on Win32, until the
// next os_env or os_set_env). Missing key → (false, empty).
(bool, char[..]) os_env(const char[..] key) {
#ifdef _WIN32
	static char buf[OsCap] = { 0 };
	char zkey[OsCap] = { 0 };
	if (!os_zcopy(key, zkey, OsCap)) {
		return (false, os_empty());
	}
	unsigned n = GetEnvironmentVariableA(zkey, buf, OsCap);
	if (n == 0) {
		/* 203 = ERROR_ENVVAR_NOT_FOUND. 0 with no error is an empty value. */
		/* ERROR_ENVVAR_NOT_FOUND or other error → missing. 0 = empty value. */
		if (GetLastError() != 0) {
			return (false, os_empty());
		}
		return (true, ranged(buf, 0));
	}
	if (n >= OsCap) {
		return (false, os_empty());
	}
	return (true, ranged(buf, n));
#else
	char zkey[OsCap] = { 0 };
	if (!os_zcopy(key, zkey, OsCap)) {
		return (false, os_empty());
	}
	char* v = getenv(zkey);
	if (v == NULL) {
		return (false, os_empty());
	}
	return (true, ranged(v, strlen(v)));
#endif
}

// Set key to val; an empty val unsets it.
bool os_set_env(const char[..] key, const char[..] val) {
#ifdef _WIN32
	char zkey[OsCap] = { 0 };
	char zval[OsCap] = { 0 };
	int i = 0;
	if (!os_zcopy(key, zkey, OsCap) || zkey[0] == 0) {
		return false;
	}
	while (zkey[i] != 0) {
		if (zkey[i] == '=') {
			return false;
		}
		i++;
	}
	if (len(val) == 0) {
		return SetEnvironmentVariableA(zkey, NULL) != 0;
	}
	if (!os_zcopy(val, zval, OsCap)) {
		return false;
	}
	return SetEnvironmentVariableA(zkey, zval) != 0;
#else
	char zkey[OsCap] = { 0 };
	char zval[OsCap] = { 0 };
	if (!os_zcopy(key, zkey, OsCap)) {
		return false;
	}
	if (len(val) == 0) {
		return unsetenv(zkey) == 0;
	}
	if (!os_zcopy(val, zval, OsCap)) {
		return false;
	}
	return setenv(zkey, zval, 1) == 0;
#endif
}

/* Default directory for temporary files (TMPDIR / GetTempPath). Does not create. */
(char[..], bool) os_temp_dir(Pool* p) {
	if (p == NULL) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	{
		char host[OsCap] = { 0 };
		unsigned n = GetTempPathA(OsCap, host);
		char[..] dst = p.alloc(char, OsCap);
		size_t end = 0;
		if (n == 0 || n >= OsCap || cap(dst) == 0 || (void*)dst == NULL) {
			return (os_empty(), false);
		}
		{
			auto (view, ok) = path_from_sys(dst, ranged(host, n));
			if (!ok) {
				return (os_empty(), false);
			}
			end = len(view);
			while (end > 1 && view[end - 1] == '/') {
				end--;
			}
			return (ranged(dst, end, cap(dst)), true);
		}
	}
#else
	{
		const char* t = getenv("TMPDIR");
		char[..] out = { 0 };
		if (t == NULL || *t == 0) {
			t = "/tmp";
		}
		{
			size_t n = strlen(t);
			char[..] src = ranged((char*)(void*)t, n);
			size_t end = n;
			while (end > 1 && src[end - 1] == '/') {
				end--;
			}
			if (!p.copy(&out, ranged(ptr(src), end))) {
				return (os_empty(), false);
			}
			return (out, true);
		}
	}
#endif
}

// Current directory as a logical path minted into p.
(char[..], bool) os_cwd(Pool* p) {
	if (p == NULL) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	{
		char host[OsCap] = { 0 };
		unsigned n = GetCurrentDirectoryA(OsCap, host);
		char[..] dst = p.alloc(char, OsCap);
		if (n == 0 || n >= OsCap || cap(dst) == 0 || (void*)dst == NULL) {
			return (os_empty(), false);
		}
		return path_from_sys(dst, ranged(host, n));
	}
#else
	{
		char[..] dst = p.alloc(char, OsCap);
		if (cap(dst) == 0 || (void*)dst == NULL) {
			return (os_empty(), false);
		}
		if (getcwd((char*)(void*)dst, cap(dst)) == NULL) {
			return (os_empty(), false);
		}
		{
			size_t n = strlen((char*)(void*)dst);
			return (ranged(dst, n, cap(dst)), true);
		}
	}
#endif
}

/* Mint a host env path (logical form) into p. */
static(char[..], bool) os_env_dir(Pool* p, const char* key) {
	char host[OsCap] = { 0 };
	char logical[OsCap] = { 0 };
	char[..] out = { 0 };
	if (p == NULL || key == NULL || *key == 0) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	{
		DWORD n = GetEnvironmentVariableA(key, host, OsCap);
		if (n == 0 || n >= OsCap) {
			return (os_empty(), false);
		}
		{
			auto (view, ok) = path_from_sys(logical, ranged(host, n));
			if (!ok) {
				return (os_empty(), false);
			}
			{
				size_t end = len(view);
				while (end > 1 && view[end - 1] == '/') {
					end--;
				}
				if (!p.copy(&out, ranged(ptr(view), end))) {
					return (os_empty(), false);
				}
				return (out, true);
			}
		}
	}
#else
	{
		const char* v = getenv(key);
		if (v == NULL || *v == 0) {
			return (os_empty(), false);
		}
		{
			size_t n = strlen(v);
			if (n >= OsCap) {
				return (os_empty(), false);
			}
			memcpy(host, v, n);
			host[n] = 0;
			{
				auto (view, ok) = path_from_sys(logical, ranged(host, n));
				if (!ok) {
					return (os_empty(), false);
				}
				{
					size_t end = len(view);
					while (end > 1 && view[end - 1] == '/') {
						end--;
					}
					if (!p.copy(&out, ranged(ptr(view), end))) {
						return (os_empty(), false);
					}
					return (out, true);
				}
			}
		}
	}
#endif
}

/* User home directory as a logical path. */
(char[..], bool) os_home(Pool* p) {
#ifdef _WIN32
	return os_env_dir(p, "USERPROFILE");
#else
	return os_env_dir(p, "HOME");
#endif
}

/* User config directory (XDG_CONFIG_HOME or ~/.config; APPDATA on Win32). */
(char[..], bool) os_user_config_dir(Pool* p) {
	if (p == NULL) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	return os_env_dir(p, "APPDATA");
#else
	{
		auto (xdg, ok) = os_env_dir(p, "XDG_CONFIG_HOME");
		if (ok) {
			return (xdg, true);
		}
	}
	{
		auto (home, ok) = os_home(p);
		if (!ok) {
			return (os_empty(), false);
		}
		return path_join(p, home, ".config");
	}
#endif
}

/* User cache directory (XDG_CACHE_HOME or ~/.cache; LOCALAPPDATA on Win32). */
(char[..], bool) os_cache_dir(Pool* p) {
	if (p == NULL) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	return os_env_dir(p, "LOCALAPPDATA");
#else
	{
		auto (xdg, ok) = os_env_dir(p, "XDG_CACHE_HOME");
		if (ok) {
			return (xdg, true);
		}
	}
	{
		auto (home, ok) = os_home(p);
		if (!ok) {
			return (os_empty(), false);
		}
		return path_join(p, home, ".cache");
	}
#endif
}

/*
 * Per-user runtime directory for sockets / discovery files.
 * Prefer $XDG_RUNTIME_DIR when set and absolute; else platform fallback
 * (macOS: ~/Library/Caches; Win32: LOCALAPPDATA; else /tmp).
 */
(char[..], bool) os_runtime_dir(Pool* p) {
	if (p == NULL) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	return os_env_dir(p, "LOCALAPPDATA");
#else
	{
		auto (xdg, ok) = os_env_dir(p, "XDG_RUNTIME_DIR");
		if (ok && len(xdg) > 0 && xdg[0] == '/') {
			return (xdg, true);
		}
	}
#if defined(__APPLE__)
	{
		auto (home, ok) = os_home(p);
		if (!ok) {
			return (os_empty(), false);
		}
		return path_join(p, home, "Library/Caches");
	}
#else
	{
		char[..] out = { 0 };
		if (!p.copy(&out, "/tmp")) {
			return (os_empty(), false);
		}
		return (out, true);
	}
#endif
#endif
}

/* Host name minted into p. */
(char[..], bool) os_hostname(Pool* p) {
	char host[OsCap] = { 0 };
	char[..] out = { 0 };
	if (p == NULL) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	{
		DWORD n = OsCap;
		if (!GetComputerNameA(host, &n) || n == 0) {
			return (os_empty(), false);
		}
		if (!p.copy(&out, ranged(host, n))) {
			return (os_empty(), false);
		}
		return (out, true);
	}
#else
	if (gethostname(host, OsCap) != 0) {
		return (os_empty(), false);
	}
	host[OsCap - 1] = 0;
	{
		size_t n = strlen(host);
		if (!p.copy(&out, ranged(host, n))) {
			return (os_empty(), false);
		}
		return (out, true);
	}
#endif
}

/* Login name minted into p (getpwuid / GetUserNameA; env fallback). */
(char[..], bool) os_username(Pool* p) {
	char[..] out = { 0 };
	if (p == NULL) {
		return (os_empty(), false);
	}
#ifdef _WIN32
	{
		char name[OsCap] = { 0 };
		DWORD n = OsCap;
		if (GetUserNameA(name, &n) && n > 1) {
			/* n includes the trailing NUL. */
			if (!p.copy(&out, ranged(name, n - 1))) {
				return (os_empty(), false);
			}
			return (out, true);
		}
	}
	{
		auto (ok, v) = os_env("USERNAME");
		if (ok && len(v) > 0) {
			if (!p.copy(&out, v)) {
				return (os_empty(), false);
			}
			return (out, true);
		}
	}
#else
	{
		struct passwd* pw = getpwuid(getuid());
		if (pw != NULL && pw.pw_name != NULL && *pw.pw_name != 0) {
			size_t n = strlen(pw.pw_name);
			if (!p.copy(&out, ranged(pw.pw_name, n))) {
				return (os_empty(), false);
			}
			return (out, true);
		}
	}
	{
		auto (ok, v) = os_env("USER");
		if (ok && len(v) > 0) {
			if (!p.copy(&out, v)) {
				return (os_empty(), false);
			}
			return (out, true);
		}
	}
	{
		auto (ok, v) = os_env("LOGNAME");
		if (ok && len(v) > 0) {
			if (!p.copy(&out, v)) {
				return (os_empty(), false);
			}
			return (out, true);
		}
	}
#endif
	return (os_empty(), false);
}

// Change the current directory to a logical path.
bool os_chdir(const char[..] path) {
#ifdef _WIN32
	char host[OsCap] = { 0 };
	{
		auto (view, ok) = path_to_sys(ranged(host, 0, OsCap), path);
		if (!ok || len(view) >= OsCap) {
			return false;
		}
	}
	return SetCurrentDirectoryA(host) != 0;
#else
	char zbuf[OsCap] = { 0 };
	if (!os_zcopy(path, zbuf, OsCap)) {
		return false;
	}
	return chdir(zbuf) == 0;
#endif
}

// Sleep for ms milliseconds; negative is 0.
void os_sleep_ms(int64_t ms) {
#ifdef _WIN32
	unsigned u = 0;
	if (ms > 0) {
		if (ms > 1000000000) {
			u = 1000000000;
		} else {
			u = (unsigned)ms;
		}
	}
	Sleep(u);
#else
	if (ms < 0) {
		ms = 0;
	}
	struct timespec ts = {
		ms / 1000,
		(ms % 1000) * 1000000
	};
	nanosleep(&ts, 0);
#endif
}

// Monotonic nanoseconds from an arbitrary epoch; 0 if unavailable.
int64_t os_mono_ns() {
#ifdef _WIN32
	static int64_t freq = 0;
	int64_t now = 0;
	int64_t sec = 0;
	int64_t rem = 0;
	if (freq == 0) {
		if (!QueryPerformanceFrequency(&freq) || freq <= 0) {
			freq = 0;
			return 0;
		}
	}
	if (!QueryPerformanceCounter(&now)) {
		return 0;
	}
	sec = now / freq;
	rem = now % freq;
	return sec * 1000000000 + (rem * 1000000000) / freq;
#else
	struct timespec ts = { 0 };
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		return 0;
	}
	return ts.tv_sec * 1000000000L + ts.tv_nsec;
#endif
}

// Exit the process with code; does not return.
void os_exit(int code) {
	exit(code);
}

// Resolve name via PATH (or return it if it contains '/'), minted into p.
(char[..], bool) os_look_path(Pool* p, const char[..] name) {
	char host[OsPathMax] = { 0 };
	char[..] out = { 0 };
	if (p == NULL || len(name) == 0 || (void*)name == NULL) {
		return (os_empty(), false);
	}
	{
		char zname[OsPathMax] = { 0 };
		if (!os_zcopy(name, zname, OsPathMax)) {
			return (os_empty(), false);
		}
		if (!ocmd_resolve_path(zname, host, OsPathMax)) {
			return (os_empty(), false);
		}
	}
	{
		size_t n = strlen(host);
		if (!p.copy(&out, ranged(host, n))) {
			return (os_empty(), false);
		}
	}
	return (out, true);
}

// Set the program and its remaining argv; bare names are resolved via PATH on start.
void (Cmd* c).init(const char[..] path, const char[..]* args, size_t nargs) {
	if (c.native != NULL) {
		ocmd_free((OsCmd*)c.native);
		c.native = NULL;
	}
	if (len(path) == 0 || (void*)path == NULL) {
		return;
	}
	if (nargs > 0 && args == NULL) {
		return;
	}
	OsCmd* blob = ocmd_new();
	if (blob == NULL) {
		return;
	}
	if (!ocmd_init(blob, (const char*)(void*)path, len(path))) {
		ocmd_free(blob);
		return;
	}
	const char[..][..] as = ranged(args, nargs);
	size_t i = 0;
	for (; i < nargs; i++) {
		const char[..] a = as[i];
		if (!ocmd_add_arg(blob, (const char*)(void*)a, len(a))) {
			ocmd_free(blob);
			return;
		}
	}
	c.native = blob;
}

// Set the child's working directory; empty restores the default.
bool (Cmd* c).dir(const char[..] d) {
	if (c.native == NULL) {
		return false;
	}
	OsCmd* blob = (OsCmd*)c.native;
	if (len(d) == 0) {
		return ocmd_set_dir(blob, NULL, 0) != 0;
	}
	return ocmd_set_dir(blob, (const char*)(void*)d, len(d)) != 0;
}

// Set an environment variable for the child.
bool (Cmd* c).env(const char[..] key, const char[..] val) {
	if (c.native == NULL || len(key) == 0) {
		return false;
	}
	OsCmd* blob = (OsCmd*)c.native;
	return ocmd_set_env(blob, (const char*)(void*)key, len(key), (const char*)(void*)val, len(val)) != 0;
}

// Set which (StdIn/StdOut/StdErr) to IoInherit or IoNull.
bool (Cmd* c).stdio(int which, int mode) {
	if (c.native == NULL) {
		return false;
	}
	OsCmd* blob = (OsCmd*)c.native;
	return ocmd_stdio(blob, which, mode) != 0;
}

// Connect which to a pipe and return the parent's end; the caller closes it.
([[provides]] File, bool) (Cmd* c).pipe(int which) {
	File f = { 0 };
	if (c.native == NULL) {
		return (f, false);
	}
	OsCmd* blob = (OsCmd*)c.native;
#ifdef _WIN32
	{
		HANDLE parent = 0;
		if (!ocmd_pipe(blob, which, &parent)) {
			return (f, false);
		}
		{
			auto (pf, ok) = file_from_handle((void*)parent);
			if (!ok) {
				CloseHandle(parent);
				return (f, false);
			}
			return (pf, true);
		}
	}
#else
	{
		int parent = -1;
		if (!ocmd_pipe(blob, which, &parent)) {
			return (f, false);
		}
		{
			auto (pf, ok) = file_from_fd(parent);
			if (!ok) {
				close(parent);
				return (f, false);
			}
			return (pf, true);
		}
	}
#endif
}

// Spawn the child.
bool (Cmd* c).start() {
	if (c.native == NULL) {
		return false;
	}
	OsCmd* blob = (OsCmd*)c.native;
	return ocmd_start(blob) != 0;
}

// Block until the child exits and return its exit code.
(int, bool) (Cmd* c).wait() {
	int code = 0;
	if (c.native == NULL) {
		return (0, false);
	}
	OsCmd* blob = (OsCmd*)c.native;
	if (!ocmd_wait(blob, &code)) {
		return (0, false);
	}
	return (code, true);
}

// Kill and reap the child if still running, then release the handle.
void ([[releases]] Cmd* c).close() {
	if (c.native == NULL) {
		return;
	}
	ocmd_close((OsCmd*)c.native);
	ocmd_free((OsCmd*)c.native);
	c.native = NULL;
}

// Prepare an empty Poll; discards any previous state.
void (Poll* p).init() {
	if (p.native != NULL) {
		free(p.native);
		p.native = NULL;
	}
	OsPoll* blob = (OsPoll*)malloc(sizeof(OsPoll));
	if (blob == NULL) {
		return;
	}
	opoll_init(blob);
	p.native = blob;
}

// Watch f for events (PollIn/PollOut/...). Duplicates fail; capacity is 16.
bool (Poll* p).add_file([[retains]] File* f, unsigned events) {
	if (p.native == NULL || f == NULL) {
		return false;
	}
#ifdef _WIN32
	if (file_handle(f) == NULL) {
		return false;
	}
#else
	if (file_fd(f) < 0) {
		return false;
	}
#endif
	OsPoll* blob = (OsPoll*)p.native;
	return opoll_add_file(blob, f, events) != 0;
}

// Watch c for exit. Duplicates fail; capacity is 16.
bool (Poll* p).add_cmd([[retains]] Cmd* c) {
	if (p.native == NULL || c == NULL || c.native == NULL) {
		return false;
	}
	OsPoll* blob = (OsPoll*)p.native;
	return opoll_add_cmd(blob, c, c.native) != 0;
}

// Wait up to timeout_ms (negative blocks, 0 polls); returns the ready count.
(int, bool) (Poll* p).wait(int64_t timeout_ms) {
	if (p.native == NULL) {
		return (0, false);
	}
	OsPoll* blob = (OsPoll*)p.native;
	int t = (int)timeout_ms;
	if (timeout_ms < 0) {
		t = -1;
	} else if (timeout_ms > 86400000) {
		t = 86400000;
	}
#ifdef _WIN32
	HANDLE hs[OsPollMax] = { 0 };
	int sock_mask[OsPollMax] = { 0 };
	int i = 0;
	for (; i < OsPollMax; i++) {
		hs[i] = 0;
		sock_mask[i] = 0;
	}
	for (i = 0; i < blob.n; i++) {
		if (!blob.slot[i].is_cmd && blob.slot[i].file != NULL) {
			File* ff = (File*)blob.slot[i].file;
			hs[i] = (HANDLE)file_handle(ff);
			sock_mask[i] = file_is_socket(ff) ? 1 : 0;
		}
	}
	int n = opoll_wait(blob, hs, sock_mask, t);
#else
	int fds[OsPollMax] = { 0 };
	int i = 0;
	for (; i < OsPollMax; i++) {
		fds[i] = -1;
	}
	for (i = 0; i < blob.n; i++) {
		if (!blob.slot[i].is_cmd && blob.slot[i].file != NULL) {
			fds[i] = file_fd((File*)blob.slot[i].file);
		}
	}
	int n = opoll_wait(blob, fds, t);
#endif
	if (n < 0) {
		return (0, false);
	}
	return (n, true);
}

// Number of ready entries from the last wait.
int (Poll* p).ready_count() {
	if (p.native == NULL) {
		return 0;
	}
	OsPoll* blob = (OsPoll*)p.native;
	return blob.nready;
}

// Ready entry i as (File, revents); (NULL, 0) if that entry is not a file.
(File*, unsigned) (Poll* p).ready_file(int i) {
	if (p.native == NULL || i < 0) {
		return ((File*)0, 0);
	}
	OsPoll* blob = (OsPoll*)p.native;
	if (i >= blob.nready) {
		return ((File*)0, 0);
	}
	int si = blob.ready_idx[i];
	if (blob.slot[si].is_cmd) {
		return ((File*)0, 0);
	}
	return ((File*)blob.slot[si].file, blob.slot[si].revents);
}

// Ready entry i as a Cmd, or NULL if that entry is not a command.
Cmd* (Poll* p).ready_cmd(int i) {
	if (p.native == NULL || i < 0) {
		return NULL;
	}
	OsPoll* blob = (OsPoll*)p.native;
	if (i >= blob.nready) {
		return NULL;
	}
	int si = blob.ready_idx[i];
	if (!blob.slot[si].is_cmd) {
		return NULL;
	}
	return (Cmd*)blob.slot[si].cmd;
}

// Drop all registrations.
void (Poll* p).reset() {
	if (p.native == NULL) {
		return;
	}
	OsPoll* blob = (OsPoll*)p.native;
	opoll_reset(blob);
}

// Release the handle.
void ([[releases]] Poll* p).close() {
	if (p.native == NULL) {
		return;
	}
	free(p.native);
	p.native = NULL;
}
