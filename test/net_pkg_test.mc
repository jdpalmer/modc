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

int test_reject_listen_hostname() {
	auto (ln, ok) = net_listen("tcp", "localhost:0");
	defer ln.close();
	if (ok) {
		return 1;
	}
	return 0;
}

int test_dns_dial_localhost() {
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
		/* Rewrite 127.0.0.1:port → localhost:port */
		char hostbuf[64] = { 0 };
		size_t colon = 0;
		int found = 0;
		size_t i = 0;
		for (; i < len(addr); i++) {
			if (addr[i] == ':') {
				colon = i;
				found = 1;
				break;
			}
		}
		if (!found) {
			ln.close();
			return 3;
		}
		{
			const char[..] portpart = addr[colon ..];
			int n = snprintf(hostbuf, sizeof(hostbuf), "localhost%.*s",
				(int)len(portpart), ptr(portpart));
			if (n <= 0 || n >= (int)sizeof(hostbuf)) {
				ln.close();
				return 4;
			}
			auto (c, cok) = net_dial("tcp", ranged(hostbuf, (size_t)n));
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
			const char[..] msg = "dns";
			auto (nw, wok) = c.write(msg);
			if (!wok || nw != 3) {
				s.close();
				c.close();
				ln.close();
				return 7;
			}
			char buf[8] = { 0 };
			auto (nr, rok) = s.read(ranged(buf, sizeof(buf)));
			if (!rok || nr != 3 || memcmp(buf, "dns", 3) != 0) {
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
}

int test_bad_network() {
	auto (ln, ok) = net_listen("udp", "127.0.0.1:0");
	defer ln.close();
	if (ok) {
		return 1;
	}
	return 0;
}

/* Poll.add_file retains File*; keep static for the wait loop. */
static File poll_conn;

int test_accept_timeout_idle() {
	auto (ln, ok) = net_listen("tcp", "127.0.0.1:0");
	if (!ok) {
		return 1;
	}
	{
		auto (s, sok) = ln.accept_timeout(0);
		defer s.close();
		if (sok) {
			ln.close();
			return 2;
		}
	}
	{
		auto (s, sok) = ln.accept_timeout(30);
		defer s.close();
		if (sok) {
			ln.close();
			return 3;
		}
	}
	ln.close();
	return 0;
}

int test_dial_timeout_refused() {
	/* Closed port: should fail fast with a short timeout (not hang). */
	auto (c, cok) = net_dial_timeout("tcp", "127.0.0.1:1", 200);
	defer c.close();
	if (cok) {
		return 1;
	}
	return 0;
}

int test_tcp_poll_readable() {
	File zf = { 0 };
	poll_conn = zf;
	auto (ln, ok) = net_listen("tcp", "127.0.0.1:0");
	if (!ok) {
		return 1;
	}
	pool p {
		auto (addr, aok) = ln.addr(&p);
		if (!aok) {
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
		poll_conn = s;
		{
			Poll pl = { 0 };
			pl.init();
			if (!pl.add_file(&poll_conn, PollIn)) {
				c.close();
				poll_conn.close();
				ln.close();
				pl.close();
				return 5;
			}
			{
				auto (n0, wok0) = pl.wait(0);
				if (!wok0 || n0 != 0) {
					c.close();
					poll_conn.close();
					ln.close();
					pl.close();
					return 6;
				}
			}
			{
				const char[..] msg = "p";
				auto (nw, wok) = c.write(msg);
				if (!wok || nw != 1) {
					c.close();
					poll_conn.close();
					ln.close();
					pl.close();
					return 7;
				}
			}
			{
				int saw = 0;
				int i = 0;
				for (; i < 50; i++) {
					auto (n, wok) = pl.wait(50);
					if (!wok) {
						c.close();
						poll_conn.close();
						ln.close();
						pl.close();
						return 8;
					}
					if (n > 0) {
						auto (rf, ev) = pl.ready_file(0);
						if (rf == &poll_conn && (ev & PollIn) != 0) {
							saw = 1;
							break;
						}
					}
				}
				if (!saw) {
					c.close();
					poll_conn.close();
					ln.close();
					pl.close();
					return 9;
				}
			}
			pl.close();
		}
		c.close();
		poll_conn.close();
		ln.close();
		return 0;
	}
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
	assert(test_reject_listen_hostname() == 0);
	assert(test_dns_dial_localhost() == 0);
	assert(test_bad_network() == 0);
	assert(test_accept_timeout_idle() == 0);
	assert(test_dial_timeout_refused() == 0);
	assert(test_tcp_poll_readable() == 0);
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
