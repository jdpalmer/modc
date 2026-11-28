// POSIX TCP listen / accept / dial.
#ifndef _WIN32
import "fs";
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static struct NetListen {
	int fd;
};

static Listener net_listener0() {
	Listener z = { 0 };
	return z;
}

static File net_file0() {
	File z = { 0 };
	return z;
}

static char[..] net_empty() {
	return ranged((char*)0, 0);
}

static bool net_set_reuse(int fd) {
	int on = 1;
	return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) == 0;
}

/* Avoid Darwin htons macros that emit OSSwap link deps via the QBE path. */
static uint16_t net_b16(unsigned port) {
	uint16_t p = (uint16_t)port;
	return (uint16_t)(((p & 0xff) << 8) | ((p >> 8)& 0xff));
}

static uint16_t net_n16(uint16_t be) {
	return net_b16(be);
}

static bool net_bind_fd(int fd, const NetParsed* a) {
	if (a.v6) {
		struct sockaddr_in6 sa = { 0 };
		sa.sin6_family = AF_INET6;
		sa.sin6_port = net_b16((unsigned)a.port);
		if (a.host[0] == 0) {
			sa.sin6_addr = in6addr_any;
		} else if (inet_pton(AF_INET6, a.host, &sa.sin6_addr) != 1) {
			return false;
		}
		return bind(fd, (struct sockaddr *)& sa, sizeof(sa)) == 0;
	}
	{
		struct sockaddr_in sa = { 0 };
		sa.sin_family = AF_INET;
		sa.sin_port = net_b16((unsigned)a.port);
		if (a.host[0] == 0) {
			sa.sin_addr.s_addr = 0;
		} else if (inet_pton(AF_INET, a.host, &sa.sin_addr) != 1) {
			return false;
		}
		return bind(fd, (struct sockaddr *)& sa, sizeof(sa)) == 0;
	}
}

static bool net_connect_fd(int fd, const NetParsed* a) {
	if (a.v6) {
		struct sockaddr_in6 sa = { 0 };
		sa.sin6_family = AF_INET6;
		sa.sin6_port = net_b16((unsigned)a.port);
		if (a.host[0] == 0) {
			sa.sin6_addr = in6addr_loopback;
		} else if (inet_pton(AF_INET6, a.host, &sa.sin6_addr) != 1) {
			return false;
		}
		return connect(fd, (struct sockaddr *)& sa, sizeof(sa)) == 0;
	}
	{
		struct sockaddr_in sa = { 0 };
		sa.sin_family = AF_INET;
		sa.sin_port = net_b16((unsigned)a.port);
		if (a.host[0] == 0) {
			if (inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr) != 1) {
				return false;
			}
		} else if (inet_pton(AF_INET, a.host, &sa.sin_addr) != 1) {
			return false;
		}
		return connect(fd, (struct sockaddr *)& sa, sizeof(sa)) == 0;
	}
}

// Listen on network/address. Caller closes the Listener.
[[provides]](Listener, bool) net_listen(const char[..] network, const char[..] address) {
	NetParsed a = { 0 };
	if (!net_parse(network, address, &a)) {
		return (net_listener0(), false);
	}
	int domain = a.v6 ? AF_INET6: AF_INET;
	int fd = socket(domain, SOCK_STREAM, 0);
	if (fd < 0) {
		return (net_listener0(), false);
	}
	(void)net_set_reuse(fd);
	if (!net_bind_fd(fd, &a) || listen(fd, 128) != 0) {
		close(fd);
		return (net_listener0(), false);
	}
	NetListen* blob = (NetListen *)malloc(sizeof(NetListen));
	if (blob == NULL) {
		close(fd);
		return (net_listener0(), false);
	}
	blob.fd = fd;
	Listener ln = {.native = blob };
	return (ln, true);
}

// Bound "host:port" (numeric) minted into p.
(char[..], bool) (Listener* ln).addr([[region]] Pool * p) {
	char buf[NetAddrCap] = { 0 };
	char host[NetHostCap] = { 0 };
	struct sockaddr_storage ss = { 0 };
	socklen_t slen = sizeof(ss);
	char[..] out = { 0 };
	int n = 0;
	if (p == NULL || ln.native == NULL) {
		return (net_empty(), false);
	}
	NetListen* blob = (NetListen *)ln.native;
	if (getsockname(blob.fd, (struct sockaddr *)& ss, &slen) != 0) {
		return (net_empty(), false);
	}
	if (ss.ss_family == AF_INET6) {
		struct sockaddr_in6* sa = (struct sockaddr_in6 *)& ss;
		if (inet_ntop(AF_INET6, &sa.sin6_addr, host, sizeof(host)) == NULL) {
			return (net_empty(), false);
		}
		n = snprintf(buf, sizeof(buf), "[%s]:%u", host, (unsigned)net_n16(sa.sin6_port));
	} else if (ss.ss_family == AF_INET) {
		struct sockaddr_in* sa = (struct sockaddr_in *)& ss;
		if (inet_ntop(AF_INET, &sa.sin_addr, host, sizeof(host)) == NULL) {
			return (net_empty(), false);
		}
		n = snprintf(buf, sizeof(buf), "%s:%u", host, (unsigned)net_n16(sa.sin_port));
	} else {
		return (net_empty(), false);
	}
	if (n <= 0 || n >= (int) sizeof(buf)) {
		return (net_empty(), false);
	}
	if (!p.copy(&out, ranged(buf, (size_t)n))) {
		return (net_empty(), false);
	}
	return (out, true);
}

// Accept one connection as an owned File (close closes the socket).
[[provides]](File, bool) (Listener* ln).accept() {
	if (ln.native == NULL) {
		return (net_file0(), false);
	}
	NetListen* blob = (NetListen *)ln.native;
	int cfd = accept(blob.fd, NULL, NULL);
	if (cfd < 0) {
		return (net_file0(), false);
	}
	return file_from_fd(cfd);
}

// Close the listening socket; idempotent on already-closed.
void([[releases]] Listener * ln).close() {
	if (ln.native == NULL) {
		return;
	}
	NetListen* blob = (NetListen *)ln.native;
	if (blob.fd >= 0) {
		close(blob.fd);
		blob.fd = -1;
	}
	free(ln.native);
	ln.native = NULL;
}

// Dial network/address; returns an owned File.
[[provides]](File, bool) net_dial(const char[..] network, const char[..] address) {
	NetParsed a = { 0 };
	if (!net_parse(network, address, &a)) {
		return (net_file0(), false);
	}
	/* Dial with empty host → loopback (not "any"). */
	int domain = a.v6 ? AF_INET6: AF_INET;
	int fd = socket(domain, SOCK_STREAM, 0);
	if (fd < 0) {
		return (net_file0(), false);
	}
	if (!net_connect_fd(fd, &a)) {
		close(fd);
		return (net_file0(), false);
	}
	return file_from_fd(fd);
}
#endif
