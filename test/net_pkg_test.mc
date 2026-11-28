/* net package smoke: listen, dial, write/read roundtrip. */
#include <assert.h>

import "net";
import "fs";

#include <stddef.h>
#include <stdint.h>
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

int net_pkg_run() {
	assert(test_tcp_roundtrip() == 0);
	assert(test_reject_hostname() == 0);
	assert(test_bad_network() == 0);
	return 0;
}

int main() {
	return net_pkg_run();
}
