// net — TCP listen / accept / dial (Go net-shaped). Conn streams are fs.File.
//
// v1 networks: "tcp", "tcp4", "tcp6". Address like "127.0.0.1:0", ":8080",
// "[::1]:0". Port 0 is ephemeral; use Listener.addr for the bound host:port.
// No DNS: host must be empty (bind-all) or a numeric IP. Bodies in unix.mc /
// win32.mc.
import "fs";

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

// Listening TCP socket; zero-init is closed. Do not copy by value.
struct Listener {
	static void* native;
};

static enum {
	NetHostCap = 64,
	NetAddrCap = 128
};

static struct NetParsed {
	int v6;
	/* 0 = IPv4, 1 = IPv6 */
	int port;
	char host[NetHostCap];
	/* empty = any; else numeric */
};

static bool net_eq_network(const char[..] network, const char[..] want) {
	return len(network) == len(want) && memcmp(ptr(network), ptr(want), len(want)) == 0;
}

static bool net_parse_port(const char[..] s, int* port_out) {
	size_t i = 0;
	int v = 0;
	if (len(s) == 0 || port_out == NULL) {
		return false;
	}
	for (; i < len(s); i++) {
		char c = s[i];
		if (c < '0' || c > '9') {
			return false;
		}
		v = v * 10 + (c - '0');
		if (v > 65535) {
			return false;
		}
	}
	*port_out = v;
	return true;
}

/* True if s looks like a dotted IPv4 (digits and dots only, at least one dot). */
static bool net_looks_ipv4(const char[..] s) {
	size_t i = 0;
	int dots = 0;
	if (len(s) == 0) {
		return false;
	}
	for (; i < len(s); i++) {
		char c = s[i];
		if (c == '.') {
			dots++;
		} else if (c < '0' || c > '9') {
			return false;
		}
	}
	return dots >= 1;
}

/* True if s is hex/colon IPv6 form (no brackets). */
static bool net_looks_ipv6(const char[..] s) {
	size_t i = 0;
	int colons = 0;
	if (len(s) == 0) {
		return false;
	}
	for (; i < len(s); i++) {
		char c = s[i];
		if (c == ':') {
			colons++;
		} else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '.')) {
			return false;
		}
	}
	return colons >= 2;
}

/*
 * Parse network + address into *out.
 * network: tcp | tcp4 | tcp6
 * address: host:port | :port | [v6]:port
 */
static bool net_copy_host(const char[..] host, NetParsed* out) {
	if (len(host) >= (size_t)NetHostCap) {
		return false;
	}
	if (len(host) > 0) {
		memcpy(out.host, ptr(host), len(host));
		out.host[len(host)] = 0;
	}
	return true;
}

static bool net_parse(const char[..] network, const char[..] address, NetParsed* out) {
	int want_v6 = -1;
	/* -1 auto, 0 v4, 1 v6 */
	int port = 0;
	if (out == NULL) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	if (net_eq_network(network, "tcp4")) {
		want_v6 = 0;
	} else if (net_eq_network(network, "tcp6")) {
		want_v6 = 1;
	} else if (net_eq_network(network, "tcp")) {
		want_v6 = -1;
	} else {
		return false;
	}
	if (len(address) == 0) {
		return false;
	}
	if (address[0] == '[') {
		size_t i = 1;
		while (i < len(address) && address[i] != ']') {
			i++;
		}
		if (i >= len(address) || i + 1 >= len(address) || address[i + 1] != ':') {
			return false;
		}
		if (want_v6 == 0) {
			return false;
		}
		want_v6 = 1;
		if (!net_parse_port(address[i + 2 ..], &port) || !net_copy_host(address[1 .. i], out)) {
			return false;
		}
	} else {
		size_t colon = 0;
		int found = 0;
		size_t i = 0;
		for (; i < len(address); i++) {
			if (address[i] == ':') {
				colon = i;
				found = 1;
			}
		}
		if (!found) {
			return false;
		}
		{
			const char[..] host = address[0 .. colon];
			if (len(host) > 0 && net_looks_ipv6(host)) {
				if (want_v6 == 0) {
					return false;
				}
				want_v6 = 1;
			} else if (len(host) > 0 && net_looks_ipv4(host)) {
				if (want_v6 == 1) {
					return false;
				}
				want_v6 = 0;
			} else if (len(host) > 0) {
				/* Hostname — no DNS in v1. */
				return false;
			}
			if (!net_parse_port(address[colon + 1 ..], &port) || !net_copy_host(host, out)) {
				return false;
			}
		}
	}
	if (want_v6 < 0) {
		want_v6 = 0;
		/* bare :port → IPv4 any */
	}
	out.v6 = want_v6;
	out.port = port;
	return true;
}
