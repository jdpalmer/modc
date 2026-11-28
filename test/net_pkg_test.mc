/* net package smoke: TCP + unix/pipe listen, dial, write/read roundtrip. */
#include <assert.h>

import "net";
import "fs";
import "os";

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int test_tcp_roundtrip() {
	auto (ln, ok) = net_listen("tcp", "127.0.0.1:0");
	if (!ok) {
		return 1;
	}
	pool p {
		auto (addr, aok) = ln.addr(&p);
		if (!aok || len(addr) < 9) {
			ln.close();
			return 2;
		}
		auto (c, cok) = net_dial("tcp", addr);
		if (!cok) {
			ln.close();
			return 3;
		}
		auto (s, sok) = ln.accept();
		if (!sok) {
			c.close();
			ln.close();
			return 4;
		}
		const char[..] msg = "ping";
		auto (nw, wok) = c.write(msg);
		if (!wok || nw != (int64_t)len(msg)) {
			s.close();
			c.close();
			ln.close();
			return 5;
		}
		char buf[16] = { 0 };
		auto (nr, rok) = s.read(ranged(buf, sizeof(buf)));
		if (!rok || nr != 4 || memcmp(buf, "ping", 4) != 0) {
			s.close();
			c.close();
			ln.close();
			return 6;
		}
		s.close();
		c.close();
		ln.close();
		return 0;
	}
}

int test_reject_hostname() {
	{
		auto (ln, ok) = net_listen("tcp", "localhost:0");
		defer ln.close();
		if (ok) {
			return 1;
		}
	}
	{
		auto (c, cok) = net_dial("tcp", "localhost:9");
		defer c.close();
		if (cok) {
			return 2;
		}
	}
	return 0;
}

int test_bad_network() {
	auto (ln, ok) = net_listen("udp", "127.0.0.1:0");
	defer ln.close();
	if (ok) {
		return 1;
	}
	return 0;
}

#ifndef _WIN32
int test_unix_roundtrip() {
	pool p {
		auto (dir, dok) = os_runtime_dir(&p);
		if (!dok || len(dir) == 0) {
			return 1;
		}
		char pathbuf[256] = { 0 };
		int n = snprintf(pathbuf, sizeof(pathbuf), "%.*s/modc-net-test.sock",
			(int)len(dir), ptr(dir));
		if (n <= 0 || n >= (int)sizeof(pathbuf)) {
			return 2;
		}
		const char[..] path = ranged(pathbuf, (size_t)n);
		auto (ln, ok) = net_listen("unix", path);
		if (!ok) {
			return 3;
		}
		auto (addr, aok) = ln.addr(&p);
		if (!aok || len(addr) != len(path) ||
			memcmp(ptr(addr), ptr(path), len(path)) != 0) {
			ln.close();
			return 4;
		}
		auto (c, cok) = net_dial("unix", path);
		if (!cok) {
			ln.close();
			return 5;
		}
		auto (s, sok) = ln.accept();
		if (!sok) {
			c.close();
			ln.close();
			return 6;
		}
		const char[..] msg = "unix";
		auto (nw, wok) = c.write(msg);
		if (!wok || nw != (int64_t)len(msg)) {
			s.close();
			c.close();
			ln.close();
			return 7;
		}
		char buf[16] = { 0 };
		auto (nr, rok) = s.read(ranged(buf, sizeof(buf)));
		if (!rok || nr != 4 || memcmp(buf, "unix", 4) != 0) {
			s.close();
			c.close();
			ln.close();
			return 8;
		}
		s.close();
		c.close();
		ln.close();
		return 0;
	}
}

int test_reject_pipe_on_posix() {
	auto (ln, ok) = net_listen("pipe", "modc-net-test");
	defer ln.close();
	if (ok) {
		return 1;
	}
	return 0;
}
#else
int test_pipe_roundtrip() {
	auto (ln, ok) = net_listen("pipe", "modc-net-test");
	if (!ok) {
		return 1;
	}
	pool p {
		auto (addr, aok) = ln.addr(&p);
		if (!aok || len(addr) < 10) {
			ln.close();
			return 2;
		}
		auto (c, cok) = net_dial("pipe", "modc-net-test");
		if (!cok) {
			ln.close();
			return 3;
		}
		auto (s, sok) = ln.accept();
		if (!sok) {
			c.close();
			ln.close();
			return 4;
		}
		const char[..] msg = "pipe";
		auto (nw, wok) = c.write(msg);
		if (!wok || nw != (int64_t)len(msg)) {
			s.close();
			c.close();
			ln.close();
			return 5;
		}
		char buf[16] = { 0 };
		auto (nr, rok) = s.read(ranged(buf, sizeof(buf)));
		if (!rok || nr != 4 || memcmp(buf, "pipe", 4) != 0) {
			s.close();
			c.close();
			ln.close();
			return 6;
		}
		s.close();
		c.close();
		ln.close();
		return 0;
	}
}

int test_reject_unix_on_win32() {
	auto (ln, ok) = net_listen("unix", "C:\\modc-net-test.sock");
	defer ln.close();
	if (ok) {
		return 1;
	}
	return 0;
}
#endif

int net_pkg_run() {
	assert(test_tcp_roundtrip() == 0);
	assert(test_reject_hostname() == 0);
	assert(test_bad_network() == 0);
#ifndef _WIN32
	assert(test_unix_roundtrip() == 0);
	assert(test_reject_pipe_on_posix() == 0);
#else
	assert(test_pipe_roundtrip() == 0);
	assert(test_reject_unix_on_win32() == 0);
#endif
	return 0;
}

int main() {
	return net_pkg_run();
}
