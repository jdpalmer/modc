// fs — file handles. Not POSIX and not Win32.
//
// File owns a heap blob behind static native. NULL means closed. An open fd
// of 0 is stored inside the blob, never as the pointer itself. Do not copy
// File by value. Zero-init is closed. close is idempotent. file_from_fd /
// file_from_handle take ownership (close closes the host handle).
// file_from_fd_borrow / file_from_handle_borrow do not; close only frees the
// blob (for stdio and other borrowed descriptors).
//
// Closed receivers: native == NULL means closed; close is a no-op then.
// Null File* is still a caller bug (live-receiver / null trap), same as other
// handle methods.
//
// read:  (0, true) is EOF; (0, false) is error; short reads are success.
// write: (n, true) may be short; callers loop. (0, false) is error.
// OpenCreate implies write. OpenAppend seeks to end before each write.
// OpenTrunc truncates when opening for write.
//
// Writer / Reader buffer on File. writer_open / reader_open own the File;
// writer_from_file / reader_from_file borrow. Writer flush is UTF-8-safe
// (holds a 1–3 byte incomplete trail). close flush-all then, if owned,
// File.close. Do not mix raw File I/O while a Writer/Reader is live. Poll
// sees only the underlying File (buffered data is not visible). cap 0 uses
// DefaultBufCap; cap must be 0 or >= 4.
//
// fs_stat follows symlinks. Missing and dangling are !ok. KindOther is
// anything that exists and is neither a regular file nor a directory.
// Dir.next returns a view into the handle, valid until the next next or close.
// A non-empty view and true is an entry. Empty and true is the end.
// Empty and false is an error. "." and ".." are skipped.
#include <path>
#include <utf8>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// file_open flags (bitmask). OpenCreate implies write; OpenAppend seeks to end
// before each write; OpenTrunc truncates when opening for write.
enum : unsigned {
	OpenRead = 1,
	OpenWrite = 2,
	OpenCreate = 4,
	OpenAppend = 8,
	OpenTrunc = 16
};

// File.seek origins: start, current offset, end.
enum {
	SeekSet = 0,
	SeekCur = 1,
	SeekEnd = 2
};

static enum { FsPathMax = 4096 };

// Open file handle; zero-init is closed. Do not copy by value.
struct File {
	static void* native;
};

// FileInfo.kind values. KindOther is anything that is neither file nor directory.
enum {
	KindFile = 1,
	KindDir = 2,
	KindOther = 3
};

// Result of fs_stat; size is meaningful only for KindFile.
struct FileInfo {
	int kind;
	int64_t size;
	int64_t mtime_ns;
};

// Open directory handle; zero-init is closed. Do not copy by value.
struct Dir {
	static void* native;
};

// Buffer size used by Writer / Reader when cap is 0.
enum { DefaultBufCap = 4096 };

// Buffered writer over a File; do not copy by value.
struct Writer {
	static void* native;
};

// Buffered reader over a File; do not copy by value.
struct Reader {
	static void* native;
};

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>
#endif

// Host path in buf, NUL-terminated. Logical '/' paths become '\\' on Win32.
static int fs_syspath(const char[..] path, char* buf, size_t cap) {
	if (cap == 0 || (len(path) > 0 && (void*)path == NULL)) {
		return 0;
	}
	{
		auto (view, ok) = path_to_sys(ranged(buf, 0, cap), path);
		if (!ok || len(view) >= cap) {
			return 0;
		}
	}
	return 1;
}

#ifndef _WIN32
static struct FsFd {
	int fd;
	int owns;
};

static int fs_fd(File* f) {
	if (f == NULL || f.native == NULL) {
		return -1;
	}
	FsFd* blob = (FsFd*)f.native;
	return blob.fd;
}

static int fs_oflags(unsigned flags) {
	int rd = (flags & OpenRead) != 0;
	int wr = (flags & OpenWrite) != 0;
	if ((flags & OpenCreate) != 0) {
		wr = 1;
	}
	if (!rd && !wr) {
		return -1;
	}
	int acc = O_RDONLY;
	if (rd && wr) {
		acc = O_RDWR;
	} else if (wr) {
		acc = O_WRONLY;
	}
	if ((flags & OpenCreate) != 0) {
		acc |= O_CREAT;
	}
	if ((flags & OpenAppend) != 0) {
		acc |= O_APPEND;
	}
	if ((flags & OpenTrunc) != 0 && wr) {
		acc |= O_TRUNC;
	}
	return acc;
}
#endif

// Open path with OpenRead/OpenWrite/... flags; the caller closes the File.
[[provides]] (File, bool) file_open(const char[..] path, unsigned flags) {
	File f = { 0 };
#ifdef _WIN32
	char zbuf[FsPathMax] = { 0 };
	void* blob = NULL;
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return (f, false);
	}
	blob = fs_win_open(zbuf, flags);
	if (blob == NULL) {
		return (f, false);
	}
	f.native = blob;
	return (f, true);
#else
	char zbuf[FsPathMax] = { 0 };
	int ofl = fs_oflags(flags);
	if (ofl < 0 || !fs_syspath(path, zbuf, FsPathMax)) {
		return (f, false);
	}
	int fd = open(zbuf, ofl, 438);
	if (fd < 0) {
		return (f, false);
	}
	FsFd* blob = (FsFd*)malloc(sizeof(FsFd));
	if (blob == NULL) {
		close(fd);
		return (f, false);
	}
	blob.fd = fd;
	blob.owns = 1;
	f.native = blob;
	return (f, true);
#endif
}

// Take ownership of an existing fd. On success, File.close closes the fd. fd < 0 fails.
[[provides]] (File, bool) file_from_fd(int fd) {
	File f = { 0 };
#ifdef _WIN32
	(void)fd;
	return (f, false);
#else
	if (fd < 0) {
		return (f, false);
	}
	FsFd* blob = (FsFd*)malloc(sizeof(FsFd));
	if (blob == NULL) {
		return (f, false);
	}
	blob.fd = fd;
	blob.owns = 1;
	f.native = blob;
	return (f, true);
#endif
}

// Wrap an existing fd without taking ownership. File.close frees the blob only.
[[provides]] (File, bool) file_from_fd_borrow(int fd) {
	File f = { 0 };
#ifdef _WIN32
	(void)fd;
	return (f, false);
#else
	if (fd < 0) {
		return (f, false);
	}
	FsFd* blob = (FsFd*)malloc(sizeof(FsFd));
	if (blob == NULL) {
		return (f, false);
	}
	blob.fd = fd;
	blob.owns = 0;
	f.native = blob;
	return (f, true);
#endif
}

// Take ownership of a Win32 HANDLE. On success, File.close closes it.
[[provides]] (File, bool) file_from_handle(void* h) {
	File f = { 0 };
#ifdef _WIN32
	void* blob = NULL;
	if (h == NULL || h == (void*)(intptr_t)-1) {
		return (f, false);
	}
	blob = fs_win_from_handle(h, 1);
	if (blob == NULL) {
		return (f, false);
	}
	f.native = blob;
	return (f, true);
#else
	(void)h;
	return (f, false);
#endif
}

// Wrap a Win32 HANDLE without taking ownership. File.close frees the blob only.
[[provides]] (File, bool) file_from_handle_borrow(void* h) {
	File f = { 0 };
#ifdef _WIN32
	void* blob = NULL;
	if (h == NULL || h == (void*)(intptr_t)-1) {
		return (f, false);
	}
	blob = fs_win_from_handle(h, 0);
	if (blob == NULL) {
		return (f, false);
	}
	f.native = blob;
	return (f, true);
#else
	(void)h;
	return (f, false);
#endif
}

// Take ownership of a Winsock SOCKET (Win32). close uses closesocket; I/O uses recv/send.
[[provides]] (File, bool) file_from_winsock(void* s) {
	File f = { 0 };
#ifdef _WIN32
	void* blob = NULL;
	if (s == NULL || s == (void*)(intptr_t)-1) {
		return (f, false);
	}
	blob = fs_win_from_socket(s, 1);
	if (blob == NULL) {
		return (f, false);
	}
	f.native = blob;
	return (f, true);
#else
	(void)s;
	return (f, false);
#endif
}

// Underlying fd for poll/spawn helpers. -1 if closed or not a POSIX File.
int file_fd(File* f) {
#ifdef _WIN32
	(void)f;
	return -1;
#else
	return fs_fd(f);
#endif
}

// Underlying HANDLE for poll/spawn helpers. NULL if closed or not a Win32 File.
void* file_handle(File* f) {
#ifdef _WIN32
	if (f == NULL || f.native == NULL) {
		return NULL;
	}
	return fs_win_handle(f.native);
#else
	(void)f;
	return NULL;
#endif
}

// True if f is a Winsock SOCKET File (Win32 file_from_winsock). Always false on POSIX.
bool file_is_socket(File* f) {
#ifdef _WIN32
	if (f == NULL || f.native == NULL) {
		return false;
	}
	return fs_win_is_sock(f.native) != 0;
#else
	(void)f;
	return false;
#endif
}

// Read up to len(dst) bytes. (0, true) is EOF; (0, false) is an error.
(int64_t, bool) (File* f).read(char[..] dst) {
#ifdef _WIN32
	int64_t n = 0;
	if (f.native == NULL) {
		return (0, false);
	}
	if (cap(dst) == 0) {
		return (0, true);
	}
	if (!fs_win_read(f.native, (char*)(void*)dst, cap(dst), &n)) {
		return (0, false);
	}
	return (n, true);
#else
	int fd = fs_fd(f);
	if (fd < 0) {
		return (0, false);
	}
	if (cap(dst) == 0) {
		return (0, true);
	}
	ssize_t n = read(fd, (void*)dst, cap(dst));
	if (n < 0) {
		return (0, false);
	}
	return (n, true);
#endif
}

// Write src; may be short, so callers loop. (0, false) is an error.
(int64_t, bool) (File* f).write(const char[..] src) {
#ifdef _WIN32
	int64_t n = 0;
	if (f.native == NULL) {
		return (0, false);
	}
	if (len(src) == 0) {
		return (0, true);
	}
	if (!fs_win_write(f.native, (const char*)(void*)src, len(src), &n)) {
		return (0, false);
	}
	return (n, true);
#else
	int fd = fs_fd(f);
	if (fd < 0) {
		return (0, false);
	}
	if (len(src) == 0) {
		return (0, true);
	}
	ssize_t n = write(fd, (const void*)(void*)src, len(src));
	if (n < 0) {
		return (0, false);
	}
	return (n, true);
#endif
}

// Seek to off relative to whence; returns the new offset (fails on pipes).
(int64_t, bool) (File* f).seek(int64_t off, int whence) {
#ifdef _WIN32
	int64_t got = 0;
	if (f.native == NULL) {
		return (0, false);
	}
	if (whence != SeekSet && whence != SeekCur && whence != SeekEnd) {
		return (0, false);
	}
	if (!fs_win_seek(f.native, off, whence, &got)) {
		return (0, false);
	}
	return (got, true);
#else
	int fd = fs_fd(f);
	int wh = 0;
	if (fd < 0) {
		return (0, false);
	}
	if (whence == SeekCur) {
		wh = SEEK_CUR;
	} else if (whence == SeekEnd) {
		wh = SEEK_END;
	} else if (whence == SeekSet) {
		wh = SEEK_SET;
	} else {
		return (0, false);
	}
	off_t got = lseek(fd, off, wh);
	if (got < 0) {
		return (0, false);
	}
	return (got, true);
#endif
}

// Close the file; idempotent on an already-closed handle (native == NULL).
void ([[releases]] File* f).close() {
#ifdef _WIN32
	if (f.native == NULL) {
		return;
	}
	fs_win_close(f.native);
	f.native = NULL;
#else
	if (f.native == NULL) {
		return;
	}
	FsFd* blob = (FsFd*)f.native;
	if (blob.owns && blob.fd >= 0) {
		close(blob.fd);
	}
	free(f.native);
	f.native = NULL;
#endif
}

static struct FsBufW {
	File owned;
	File* borrow;
	int owns;
	char* buf;
	size_t cap;
	size_t len;
};

static struct FsBufR {
	File owned;
	File* borrow;
	int owns;
	char* buf;
	size_t cap;
	size_t off;
	size_t end;
};

static size_t fs_buf_cap(size_t cap) {
	if (cap == 0) {
		return DefaultBufCap;
	}
	return cap;
}

static File* fs_bufw_file([[borrows]] FsBufW* b) {
	if (b.owns) {
		return &b.owned;
	}
	return b.borrow;
}

static File* fs_bufr_file([[borrows]] FsBufR* b) {
	if (b.owns) {
		return &b.owned;
	}
	return b.borrow;
}

static int fs_file_write_all(File* f, const char* p, size_t n) {
	size_t off = 0;
	if (f == NULL || (n > 0 && p == NULL)) {
		return 0;
	}
	while (off < n) {
		auto (wn, ok) = f.write(ranged(p + off, n - off));
		if (!ok || wn <= 0) {
			return 0;
		}
		off = off + (size_t)wn;
	}
	return 1;
}

static int fs_bufw_flush_safe(FsBufW* b) {
	if (b == NULL || b.buf == NULL) {
		return 0;
	}
	File* f = fs_bufw_file(b);
	if (f == NULL) {
		return 0;
	}
	size_t n = ranged(b.buf, b.len).complete_len();
	if (n == 0) {
		return 1;
	}
	if (!fs_file_write_all(f, b.buf, n)) {
		return 0;
	}
	if (n < b.len) {
		memmove(b.buf, b.buf + n, b.len - n);
	}
	b.len = b.len - n;
	return 1;
}

static int fs_bufw_flush_all(FsBufW* b) {
	if (b == NULL || b.buf == NULL) {
		return 0;
	}
	if (b.len == 0) {
		return 1;
	}
	File* f = fs_bufw_file(b);
	if (f == NULL) {
		return 0;
	}
	if (!fs_file_write_all(f, b.buf, b.len)) {
		return 0;
	}
	b.len = 0;
	return 1;
}

/* Owned: File by value (moves native). Borrow: stores File* ([[retains]]). */
static int fs_bufw_setup_owned(FsBufW* b, [[retains]] File f, size_t cap) {
	size_t c = fs_buf_cap(cap);
	if (b == NULL || f.native == NULL) {
		return 0;
	}
	if (cap != 0 && cap < 4) {
		return 0;
	}
	char* buf = (char*)malloc(c);
	if (buf == NULL) {
		return 0;
	}
	b.owned.native = f.native;
	b.borrow = NULL;
	b.owns = 1;
	b.buf = buf;
	b.cap = c;
	b.len = 0;
	return 1;
}

static int fs_bufw_setup_borrow(FsBufW* b, [[retains]] File* f, size_t cap) {
	size_t c = fs_buf_cap(cap);
	if (b == NULL || f == NULL || f.native == NULL) {
		return 0;
	}
	if (cap != 0 && cap < 4) {
		return 0;
	}
	char* buf = (char*)malloc(c);
	if (buf == NULL) {
		return 0;
	}
	b.owned.native = NULL;
	b.borrow = f;
	b.owns = 0;
	b.buf = buf;
	b.cap = c;
	b.len = 0;
	return 1;
}

static int fs_bufr_setup_owned(FsBufR* b, [[retains]] File f, size_t cap) {
	size_t c = fs_buf_cap(cap);
	if (b == NULL || f.native == NULL) {
		return 0;
	}
	if (cap != 0 && cap < 4) {
		return 0;
	}
	char* buf = (char*)malloc(c);
	if (buf == NULL) {
		return 0;
	}
	b.owned.native = f.native;
	b.borrow = NULL;
	b.owns = 1;
	b.buf = buf;
	b.cap = c;
	b.off = 0;
	b.end = 0;
	return 1;
}

static int fs_bufr_setup_borrow(FsBufR* b, [[retains]] File* f, size_t cap) {
	size_t c = fs_buf_cap(cap);
	if (b == NULL || f == NULL || f.native == NULL) {
		return 0;
	}
	if (cap != 0 && cap < 4) {
		return 0;
	}
	char* buf = (char*)malloc(c);
	if (buf == NULL) {
		return 0;
	}
	b.owned.native = NULL;
	b.borrow = f;
	b.owns = 0;
	b.buf = buf;
	b.cap = c;
	b.off = 0;
	b.end = 0;
	return 1;
}

// Open path for buffered writing; the Writer owns the File. cap 0 uses DefaultBufCap.
[[provides]] (Writer, bool) writer_open(const char[..] path, unsigned flags, size_t cap) {
	Writer w = { 0 };
	auto (f, ok) = file_open(path, flags);
	if (!ok) {
		return (w, false);
	}
	FsBufW* blob = (FsBufW*)malloc(sizeof(FsBufW));
	if (blob == NULL) {
		f.close();
		return (w, false);
	}
	if (!fs_bufw_setup_owned(blob, f, cap)) {
		f.close();
		free(blob);
		return (w, false);
	}
	f.native = NULL;
	w.native = blob;
	return (w, true);
}

// Buffer writes to a borrowed File; close does not close it. cap 0 uses DefaultBufCap.
[[provides]] (Writer, bool) writer_from_file([[retains]] File* f, size_t cap) {
	Writer w = { 0 };
	if (f == NULL || f.native == NULL) {
		return (w, false);
	}
	FsBufW* blob = (FsBufW*)malloc(sizeof(FsBufW));
	if (blob == NULL) {
		return (w, false);
	}
	if (!fs_bufw_setup_borrow(blob, f, cap)) {
		free(blob);
		return (w, false);
	}
	w.native = blob;
	return (w, true);
}

// Buffer src for writing; (0, false) is an error.
(int64_t, bool) (Writer* w).write(const char[..] src) {
	size_t done = 0;
	if (w.native == NULL) {
		return (0, false);
	}
	FsBufW* b = (FsBufW*)w.native;
	File* f = fs_bufw_file(b);
	if (f == NULL || f.native == NULL || b.buf == NULL) {
		return (0, false);
	}
	size_t want = len(src);
	if (want == 0) {
		return (0, true);
	}
	const char* p = (const char*)(void*)src;
	if (p == NULL) {
		return (0, false);
	}
	while (done < want) {
		size_t rem = want - done;
		if (b.len < 4 && rem >= b.cap) {
			if (b.len > 0) {
				if (!fs_bufw_flush_safe(b)) {
					return ((int64_t)done, false);
				}
			}
			if (b.len > 0) {
				size_t room = b.cap - b.len;
				size_t take = rem < room ? rem : room;
				memcpy(b.buf + b.len, p + done, take);
				b.len = b.len + take;
				done = done + take;
				if (!fs_bufw_flush_safe(b)) {
					return ((int64_t)done, false);
				}
				continue;
			}
			{
				size_t emit = ranged(p + done, rem).complete_len();
				if (emit == 0) {
					memcpy(b.buf, p + done, rem);
					b.len = rem;
					done = want;
					break;
				}
				if (!fs_file_write_all(f, p + done, emit)) {
					return ((int64_t)done, false);
				}
				done = done + emit;
				rem = want - done;
				if (rem > 0 && rem < 4) {
					memcpy(b.buf, p + done, rem);
					b.len = rem;
					done = want;
				}
			}
			continue;
		}
		{
			size_t room = b.cap - b.len;
			if (room == 0) {
				if (!fs_bufw_flush_safe(b)) {
					return ((int64_t)done, false);
				}
				if (b.len >= b.cap) {
					return ((int64_t)done, false);
				}
				room = b.cap - b.len;
			}
			size_t take = rem < room ? rem : room;
			memcpy(b.buf + b.len, p + done, take);
			b.len = b.len + take;
			done = done + take;
			if (b.len == b.cap) {
				if (!fs_bufw_flush_safe(b)) {
					return ((int64_t)done, false);
				}
			}
		}
	}
	return ((int64_t)done, true);
}

// Write buffered data, holding back any incomplete UTF-8 tail.
bool (Writer* w).flush() {
	if (w.native == NULL) {
		return false;
	}
	FsBufW* b = (FsBufW*)w.native;
	return fs_bufw_flush_safe(b) != 0;
}

// Flush everything and release the buffer; closes the File if owned.
void ([[releases]] Writer* w).close() {
	if (w.native == NULL) {
		return;
	}
	FsBufW* b = (FsBufW*)w.native;
	(void)fs_bufw_flush_all(b);
	if (b.owns) {
		b.owned.close();
	}
	free(b.buf);
	free(b);
	w.native = NULL;
}

// Open path for buffered reading; the Reader owns the File. cap 0 uses DefaultBufCap.
[[provides]] (Reader, bool) reader_open(const char[..] path, unsigned flags, size_t cap) {
	Reader r = { 0 };
	auto (f, ok) = file_open(path, flags);
	if (!ok) {
		return (r, false);
	}
	FsBufR* blob = (FsBufR*)malloc(sizeof(FsBufR));
	if (blob == NULL) {
		f.close();
		return (r, false);
	}
	if (!fs_bufr_setup_owned(blob, f, cap)) {
		f.close();
		free(blob);
		return (r, false);
	}
	f.native = NULL;
	r.native = blob;
	return (r, true);
}

// Buffer reads from a borrowed File; close does not close it. cap 0 uses DefaultBufCap.
[[provides]] (Reader, bool) reader_from_file([[retains]] File* f, size_t cap) {
	Reader r = { 0 };
	if (f == NULL || f.native == NULL) {
		return (r, false);
	}
	FsBufR* blob = (FsBufR*)malloc(sizeof(FsBufR));
	if (blob == NULL) {
		return (r, false);
	}
	if (!fs_bufr_setup_borrow(blob, f, cap)) {
		free(blob);
		return (r, false);
	}
	r.native = blob;
	return (r, true);
}

// Read up to len(dst) bytes. (0, true) is EOF; (0, false) is an error.
(int64_t, bool) (Reader* r).read(char[..] dst) {
	size_t got = 0;
	if (r.native == NULL) {
		return (0, false);
	}
	FsBufR* b = (FsBufR*)r.native;
	File* f = fs_bufr_file(b);
	if (f == NULL || f.native == NULL || b.buf == NULL) {
		return (0, false);
	}
	size_t want = cap(dst);
	if (want == 0) {
		return (0, true);
	}
	char* out = (char*)(void*)dst;
	if (out == NULL) {
		return (0, false);
	}
	while (got < want) {
		if (b.off >= b.end) {
			auto (n, ok) = f.read(ranged(b.buf, 0, b.cap));
			if (!ok) {
				if (got > 0) {
					return ((int64_t)got, true);
				}
				return (0, false);
			}
			if (n == 0) {
				return ((int64_t)got, true);
			}
			if (n < 0) {
				return (0, false);
			}
			b.off = 0;
			b.end = (size_t)n;
		}
		size_t avail = b.end - b.off;
		size_t take = avail < (want - got) ? avail : (want - got);
		memcpy(out + got, b.buf + b.off, take);
		b.off = b.off + take;
		got = got + take;
	}
	return ((int64_t)got, true);
}

// Release the buffer; closes the File if owned.
void ([[releases]] Reader* r).close() {
	if (r.native == NULL) {
		return;
	}
	FsBufR* b = (FsBufR*)r.native;
	if (b.owns) {
		b.owned.close();
	}
	free(b.buf);
	free(b);
	r.native = NULL;
}

// Remove a file or empty directory.
bool fs_remove(const char[..] path) {
#ifdef _WIN32
	char zbuf[FsPathMax] = { 0 };
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return false;
	}
	return fs_win_remove(zbuf) != 0;
#else
	char zbuf[FsPathMax] = { 0 };
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return false;
	}
	if (unlink(zbuf) == 0) {
		return true;
	}
	/* Darwin unlink(dir) is EPERM, not EISDIR. Empty directories use rmdir. */
	if (rmdir(zbuf) == 0) {
		return true;
	}
	return false;
#endif
}

// Rename or move from to to.
bool fs_rename(const char[..] from, const char[..] to) {
#ifdef _WIN32
	char zfrom[FsPathMax] = { 0 };
	char zto[FsPathMax] = { 0 };
	if (!fs_syspath(from, zfrom, FsPathMax) || !fs_syspath(to, zto, FsPathMax)) {
		return false;
	}
	return fs_win_rename(zfrom, zto) != 0;
#else
	char zfrom[FsPathMax] = { 0 };
	char zto[FsPathMax] = { 0 };
	if (!fs_syspath(from, zfrom, FsPathMax) || !fs_syspath(to, zto, FsPathMax)) {
		return false;
	}
	return rename(zfrom, zto) == 0;
#endif
}

// Create one directory level (no mkdir -p).
bool fs_mkdir(const char[..] path) {
#ifdef _WIN32
	char zbuf[FsPathMax] = { 0 };
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return false;
	}
	return fs_win_mkdir(zbuf) != 0;
#else
	char zbuf[FsPathMax] = { 0 };
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return false;
	}
	return mkdir(zbuf, 511) == 0;
#endif
}

static char[..] fs_empty() {
	return ranged((char*)0, 0);
}

/* Keep in sync with os_temp_dir (fs cannot import os). */
static(char[..], bool) fs_default_temp_dir([[borrows]] char[..] dst) {
#ifdef _WIN32
	char host[FsPathMax] = { 0 };
	unsigned n = 0;
	size_t end = 0;
	if (cap(dst) == 0 || (void*)dst == NULL) {
		return (fs_empty(), false);
	}
	n = GetTempPathA(FsPathMax, host);
	if (n == 0 || n >= FsPathMax) {
		if (cap(dst) > 0) {
			char[..] room = ranged(dst, cap(dst));
			room[0] = 0;
		}
		return (fs_empty(), false);
	}
	{
		auto (view, ok) = path_from_sys(dst, ranged(host, n));
		if (!ok) {
			return (view, false);
		}
		end = len(view);
		while (end > 1 && view[end - 1] == '/') {
			end--;
		}
		if (cap(dst) > end) {
			char[..] room = ranged(dst, cap(dst));
			room[end] = 0;
		}
		return (ranged(dst, end, cap(dst)), true);
	}
#else
	if (cap(dst) == 0 || (void*)dst == NULL) {
		return (fs_empty(), false);
	}
	{
		const char* t = getenv("TMPDIR");
		if (t == NULL || *t == 0) {
			t = "/tmp";
		}
		{
			size_t n = strlen(t);
			char[..] room = ranged(dst, cap(dst));
			if (n > cap(dst)) {
				room[0] = 0;
				return (fs_empty(), false);
			}
			memcpy(ptr(dst), t, n);
			{
				size_t end = n;
				while (end > 1 && room[end - 1] == '/') {
					end--;
				}
				if (cap(dst) > end) {
					room[end] = 0;
				}
				return (ranged(dst, end, cap(dst)), true);
			}
		}
	}
#endif
}

static uint64_t fs_temp_seq;

static uint64_t fs_temp_seed() {
#ifdef _WIN32
	uint64_t x = GetTickCount64();
	x ^= (uint64_t)(size_t)&fs_temp_seq << 17;
	return x;
#else
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	{
		uint64_t x = ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec;
		x ^= (uint64_t)getpid() << 16;
		return x;
	}
#endif
}

static void fs_temp_rand_hex(char[..] out) {
	char hex[17] = {
		'0',
		'1',
		'2',
		'3',
		'4',
		'5',
		'6',
		'7',
		'8',
		'9',
		'a',
		'b',
		'c',
		'd',
		'e',
		'f',
		0
	};
	if (cap(out) < 17) {
		return;
	}
	{
		uint64_t x = fs_temp_seed();
		size_t i = 0;
		fs_temp_seq++;
		x ^= fs_temp_seq * 0x9e3779b97f4a7c15UL;
		for (; i < 16; i++) {
			out[15 - i] = hex[x & 15];
			x >>= 4;
		}
		out[16] = 0;
	}
}

/* Build leaf name from pattern (Go-like: replace last '*', else append).
 * Returns leaf length, or 0 on failure.
 */
static size_t fs_temp_leaf(const char[..] pattern, char[..] leaf) {
	char rnd[20] = { 0 };
	size_t pn = len(pattern);
	size_t star = pn;
	char[..] rndv = ranged(rnd, 20);
	if (cap(leaf) == 0) {
		return 0;
	}
	fs_temp_rand_hex(rndv);
	if (pn > 0 && (void*)pattern != NULL) {
		size_t i = pn;
		while (i > 0) {
			i--;
			if (pattern[i] == '*') {
				star = i;
				break;
			}
		}
	}
	if (star < pn) {
		size_t need = star + 16 + (pn - star - 1);
		if (need + 1 > cap(leaf)) {
			return 0;
		}
		if (star > 0) {
			memcpy(ptr(leaf), ptr(pattern), star);
		}
		memcpy(ptr(leaf)+star, ptr(rndv), 16);
		if (pn > star + 1) {
			memcpy(ptr(leaf)+star + 16, ptr(pattern)+star + 1, pn - star - 1);
		}
		leaf[need] = 0;
		return need;
	}
	{
		size_t need = pn + 16;
		if (need + 1 > cap(leaf)) {
			return 0;
		}
		if (pn > 0) {
			memcpy(ptr(leaf), ptr(pattern), pn);
		}
		memcpy(ptr(leaf)+pn, ptr(rndv), 16);
		leaf[need] = 0;
		return need;
	}
}

/* Copy dir into rootbuf, or resolve the default temp root. */
static(char[..], bool) fs_temp_base([[borrows]] char[..] rootbuf, const char[..] dir) {
	if (len(dir) == 0) {
		return fs_default_temp_dir(rootbuf);
	}
	{
		size_t n = len(dir);
		if (cap(rootbuf) == 0 || n >= cap(rootbuf)) {
			if (cap(rootbuf) > 0) {
				char[..] room = ranged(rootbuf, cap(rootbuf));
				room[0] = 0;
			}
			return (fs_empty(), false);
		}
		{
			char[..] room = ranged(rootbuf, cap(rootbuf));
			if (n > 0) {
				memcpy(ptr(room), ptr(dir), n);
			}
			room[n] = 0;
			return (ranged(rootbuf, n, cap(rootbuf)), true);
		}
	}
}

/*
 * Create a unique directory under dir (empty dir → default temp root).
 * pattern is a name prefix; a final '*' is replaced by random hex (Go-like).
 * Path view is minted into p. Caller removes with fs_remove when empty.
 */
(char[..], bool) fs_mkdir_temp([[region]] Pool* p, const char[..] dir, const char[..] pattern) {
	char rootbuf[FsPathMax] = { 0 };
	char leaf[256] = { 0 };
	if (p == NULL) {
		return (fs_empty(), false);
	}
	{
		auto (base, rok) = fs_temp_base(rootbuf, dir);
		int tries = 0;
		if (!rok) {
			return (fs_empty(), false);
		}
		for (; tries < 10000; tries++) {
			size_t ln = fs_temp_leaf(pattern, leaf);
			char[..] out = { 0 };
			int got = 0;
			int stop = 0;
			if (ln == 0) {
				break;
			}
			{
				char[..] leafv = ranged(leaf, ln);
				pool once {
					auto (joined, jok) = path_join(&once, base, leafv);
					if (!jok) {
						stop = 1;
					} else if (fs_mkdir(joined)) {
						if (!p.copy(&out, joined)) {
							fs_remove(joined);
							stop = 1;
						} else {
							got = 1;
						}
					}
#ifdef _WIN32
					else if (GetLastError() != ERROR_ALREADY_EXISTS) {
						stop = 1;
					}
#else
					else if (errno != EEXIST) {
						stop = 1;
					}
#endif
				}
			}
			if (got) {
				return (out, true);
			}
			if (stop) {
				break;
			}
		}
	}
	return (fs_empty(), false);
}

/*
 * Create and open a unique file under dir (empty dir → default temp root).
 * Path view is minted into p. Caller closes and fs_remove's.
 */
[[provides]] (File, char[..], bool) fs_create_temp([[region]] Pool* p, const char[..] dir, const char[..] pattern) {
	File f = { 0 };
	if (p == NULL) {
		return (f, fs_empty(), false);
	}
	{
		char rootbuf[FsPathMax] = { 0 };
		char leaf[256] = { 0 };
		auto (base, rok) = fs_temp_base(rootbuf, dir);
		int tries = 0;
		if (!rok) {
			return (f, fs_empty(), false);
		}
		for (; tries < 10000; tries++) {
			size_t ln = fs_temp_leaf(pattern, leaf);
			char[..] out = { 0 };
			void* keep = NULL;
			int got = 0;
			int stop = 0;
			if (ln == 0) {
				break;
			}
			{
				char[..] leafv = ranged(leaf, ln);
				pool once {
					auto (joined, jok) = path_join(&once, base, leafv);
					if (!jok) {
						stop = 1;
					} else {
#ifdef _WIN32
						char zbuf[FsPathMax] = { 0 };
						if (!fs_syspath(joined, zbuf, FsPathMax)) {
							stop = 1;
						} else {
							HANDLE h = CreateFileA(zbuf, GENERIC_READ | GENERIC_WRITE, FsWinShare, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
							if (fs_win_bad(h)) {
								if (GetLastError() != ERROR_FILE_EXISTS) {
									stop = 1;
								}
							} else {
								void* blob = fs_win_from_handle(h, 1);
								if (blob == NULL) {
									CloseHandle(h);
									stop = 1;
								} else if (!p.copy(&out, joined)) {
									fs_win_close(blob);
									return (f, fs_empty(), false);
								} else {
									keep = blob;
									got = 1;
								}
							}
						}
#else
						char zbuf[FsPathMax] = { 0 };
						if (!fs_syspath(joined, zbuf, FsPathMax)) {
							stop = 1;
						} else {
							int fd = open(zbuf, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 384);
							/* 0600 */
							if (fd < 0) {
								if (errno != EEXIST) {
									stop = 1;
								}
							} else {
								FsFd* blob = (FsFd*)malloc(sizeof(FsFd));
								if (blob == NULL) {
									close(fd);
									unlink(zbuf);
									stop = 1;
								} else if (!p.copy(&out, joined)) {
									close(fd);
									free(blob);
									unlink(zbuf);
									return (f, fs_empty(), false);
								} else {
									blob.fd = fd;
									blob.owns = 1;
									keep = blob;
									got = 1;
								}
							}
						}
#endif
					}
				}
			}
			if (got) {
				f.native = keep;
				return (f, out, true);
			}
			if (stop) {
				break;
			}
		}
	}
	return (f, fs_empty(), false);
}

/* Absolute logical path for path (follows symlinks). Minted into p. */
(char[..], bool) fs_realpath([[region]] Pool* p, const char[..] path) {
	char zbuf[FsPathMax] = { 0 };
	char host[FsPathMax] = { 0 };
	char logical[FsPathMax] = { 0 };
	char[..] out = { 0 };
	if (p == NULL || !fs_syspath(path, zbuf, FsPathMax)) {
		return (fs_empty(), false);
	}
#ifdef _WIN32
	{
		DWORD n = GetFullPathNameA(zbuf, FsPathMax, host, 0);
		if (n == 0 || n >= FsPathMax) {
			return (fs_empty(), false);
		}
		{
			auto (view, ok) = path_from_sys(logical, ranged(host, n));
			if (!ok) {
				return (fs_empty(), false);
			}
			if (!p.copy(&out, view)) {
				return (fs_empty(), false);
			}
			return (out, true);
		}
	}
#else
	if (realpath(zbuf, host) == NULL) {
		return (fs_empty(), false);
	}
	{
		size_t n = strlen(host);
		auto (view, ok) = path_from_sys(logical, ranged(host, n));
		if (!ok) {
			return (fs_empty(), false);
		}
		if (!p.copy(&out, view)) {
			return (fs_empty(), false);
		}
		return (out, true);
	}
#endif
}

/* Symlink target as a logical path. Minted into p. */
(char[..], bool) fs_readlink([[region]] Pool* p, const char[..] path) {
	char zbuf[FsPathMax] = { 0 };
	char host[FsPathMax] = { 0 };
	char logical[FsPathMax] = { 0 };
	char[..] out = { 0 };
	if (p == NULL || !fs_syspath(path, zbuf, FsPathMax)) {
		return (fs_empty(), false);
	}
#ifdef _WIN32
	(void)host;
	(void)logical;
	(void)out;
	return (fs_empty(), false);
#else
	{
		ssize_t n = readlink(zbuf, host, FsPathMax - 1);
		if (n < 0) {
			return (fs_empty(), false);
		}
		host[n] = 0;
		{
			auto (view, ok) = path_from_sys(logical, ranged(host, (size_t)n));
			if (!ok) {
				return (fs_empty(), false);
			}
			if (!p.copy(&out, view)) {
				return (fs_empty(), false);
			}
			return (out, true);
		}
	}
#endif
}

#ifndef _WIN32
static enum { DirNameMax = 1024 };

static struct FsDir {
	void* dp;
	size_t nlen;
	char name[1024];
};

static int fs_dotname(char* name, size_t n) {
	if (name == NULL || n == 0) {
		return 0;
	}
	const char[..] s = ranged(name, n);
	if (n == 1 && s[0] == '.') {
		return 1;
	}
	if (n == 2 && s[0] == '.' && s[1] == '.') {
		return 1;
	}
	return 0;
}
#endif

// Stat path, following symlinks; missing or dangling paths are !ok.
(FileInfo, bool) fs_stat(const char[..] path) {
	FileInfo info = { 0 };
#ifdef _WIN32
	char zbuf[FsPathMax] = { 0 };
	int kind = 0;
	int64_t size = 0;
	int64_t mtime = 0;
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return (info, false);
	}
	if (!fs_win_stat(zbuf, &kind, &size, &mtime)) {
		return (info, false);
	}
	info.kind = kind;
	info.mtime_ns = mtime;
	if (kind == KindFile) {
		info.size = size;
	}
	return (info, true);
#else
	char zbuf[FsPathMax] = { 0 };
	int kind = 0;
	int64_t size = 0;
	int64_t mtime = 0;
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return (info, false);
	}
	if (!fs_sys_stat(zbuf, &kind, &size, &mtime)) {
		return (info, false);
	}
	info.kind = kind;
	info.mtime_ns = mtime;
	if (kind == KindFile) {
		info.size = size;
	}
	return (info, true);
#endif
}

// Open a directory for iteration; fails if path is not a directory.
[[provides]] (Dir, bool) dir_open(const char[..] path) {
	Dir d = { 0 };
#ifdef _WIN32
	char zbuf[FsPathMax] = { 0 };
	void* blob = NULL;
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return (d, false);
	}
	blob = fs_win_diropen(zbuf);
	if (blob == NULL) {
		return (d, false);
	}
	d.native = blob;
	return (d, true);
#else
	char zbuf[FsPathMax] = { 0 };
	if (!fs_syspath(path, zbuf, FsPathMax)) {
		return (d, false);
	}
	void* dp = fs_sys_opendir(zbuf);
	if (dp == NULL) {
		return (d, false);
	}
	FsDir* blob = (FsDir*)malloc(sizeof(FsDir));
	if (blob == NULL) {
		fs_sys_closedir(dp);
		return (d, false);
	}
	blob.dp = dp;
	blob.nlen = 0;
	blob.name[0] = 0;
	d.native = blob;
	return (d, true);
#endif
}

// Next entry name, skipping . and ..; empty with true is the end, with false an error.
(char[..], bool) ([[borrows]] Dir* d).next() {
#ifdef _WIN32
	char* name = NULL;
	size_t n = 0;
	int rc = 0;
	if (d.native == NULL) {
		return (fs_empty(), false);
	}
	rc = fs_win_next(d.native, &name, &n);
	if (rc == 0) {
		return (fs_empty(), true);
	}
	if (rc < 0 || name == NULL) {
		return (fs_empty(), false);
	}
	return (ranged(name, n), true);
#else
	size_t n = 0;
	if (d.native == NULL) {
		return (fs_empty(), false);
	}
	FsDir* blob = (FsDir*)d.native;
	if (blob.dp == NULL) {
		return (fs_empty(), false);
	}
	for (;;) {
		int rc = fs_sys_readdir(blob.dp, blob.name, DirNameMax, &n);
		if (rc == 0) {
			return (fs_empty(), true);
		}
		if (rc < 0) {
			return (fs_empty(), false);
		}
		if (fs_dotname(blob.name, n)) {
			continue;
		}
		blob.nlen = n;
		return (ranged(blob.name, n), true);
	}
#endif
}

// Close the directory; idempotent.
void ([[releases]] Dir* d).close() {
#ifdef _WIN32
	if (d.native == NULL) {
		return;
	}
	fs_win_dirclose(d.native);
	d.native = NULL;
#else
	if (d.native == NULL) {
		return;
	}
	FsDir* blob = (FsDir*)d.native;
	if (blob.dp != NULL) {
		fs_sys_closedir(blob.dp);
	}
	free(blob);
	d.native = NULL;
#endif
}
