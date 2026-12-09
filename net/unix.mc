// POSIX TCP + Unix-domain listen / accept / dial.
#ifndef _WIN32
#include <fs>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

static struct NetListen {
	int fd;
	int kind;
	char path[NetHostCap];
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

static uint16_t net_b16(unsigned port) {
	uint16_t p = (uint16_t)port;
	return (uint16_t)(((p & 0xff) << 8) | ((p >> 8) & 0xff));
}

static uint16_t net_n16(uint16_t be) {
	return net_b16(be);
}

static bool net_bind_tcp(int fd, const NetParsed* a) {
	if (a.v6) {
		struct sockaddr_in6 sa = { 0 };
		sa.sin6_family = AF_INET6;
		sa.sin6_port = net_b16((unsigned)a.port);
		if (a.host[0] == 0) {
			sa.sin6_addr = in6addr_any;
		} else if (inet_pton(AF_INET6, a.host, &sa.sin6_addr) != 1) {
			return false;
		}
		return bind(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0;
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
		return bind(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0;
	}
}

static bool net_connect_tcp(int fd, const NetParsed* a) {
	if (a.v6) {
		struct sockaddr_in6 sa = { 0 };
		sa.sin6_family = AF_INET6;
		sa.sin6_port = net_b16((unsigned)a.port);
		if (a.host[0] == 0) {
			sa.sin6_addr = in6addr_loopback;
		} else if (inet_pton(AF_INET6, a.host, &sa.sin6_addr) != 1) {
			return false;
		}
		return connect(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0;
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
		return connect(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0;
	}
}

static bool net_set_nonblock(int fd, int on) {
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl < 0) {
		return false;
	}
	if (on) {
		fl |= O_NONBLOCK;
	} else {
		fl &= ~O_NONBLOCK;
	}
	return fcntl(fd, F_SETFL, fl) == 0;
}

/* timeout_ms < 0 blocks; 0 polls. events: POLLIN / POLLOUT. */
static bool net_wait_fd(int fd, short events, int64_t timeout_ms) {
	struct pollfd pfd = { 0 };
	int t = -1;
	pfd.fd = fd;
	pfd.events = events;
	if (timeout_ms == 0) {
		t = 0;
	} else if (timeout_ms > 0) {
		if (timeout_ms > 86400000) {
			t = 86400000;
		} else {
			t = (int)timeout_ms;
		}
	}
	for (;;) {
		int r = poll(&pfd, 1, t);
		if (r > 0) {
			return (pfd.revents & (events | POLLHUP | POLLERR)) != 0;
		}
		if (r == 0) {
			return false;
		}
		if (errno != EINTR) {
			return false;
		}
	}
}

static bool net_connect_wait(int fd, const struct sockaddr* sa, socklen_t slen, int64_t timeout_ms) {
	if (timeout_ms < 0) {
		return connect(fd, sa, slen) == 0;
	}
	if (!net_set_nonblock(fd, 1)) {
		return false;
	}
	if (connect(fd, sa, slen) == 0) {
		(void)net_set_nonblock(fd, 0);
		return true;
	}
	if (errno != EINPROGRESS) {
		(void)net_set_nonblock(fd, 0);
		return false;
	}
	if (!net_wait_fd(fd, POLLOUT, timeout_ms)) {
		(void)net_set_nonblock(fd, 0);
		return false;
	}
	{
		int err = 0;
		socklen_t elen = sizeof(err);
		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
			(void)net_set_nonblock(fd, 0);
			return false;
		}
	}
	(void)net_set_nonblock(fd, 0);
	return true;
}

static bool net_sun_fill(struct sockaddr_un* sun, const char* path) {
	if (sun == NULL || path == NULL) {
		return false;
	}
	{
		size_t n = strlen(path);
		if (n == 0 || n >= sizeof(sun.sun_path)) {
			return false;
		}
		memset(sun, 0, sizeof(*sun));
		sun.sun_family = AF_UNIX;
		memcpy(sun.sun_path, path, n + 1);
		return true;
	}
}

([[provides]] Listener, bool) net_listen(const char[..] network, const char[..] address) {
	NetParsed a = { 0 };
	if (!net_parse(network, address, &a)) {
		return (net_listener0(), false);
	}
	if (a.kind == NetKindPipe) {
		return (net_listener0(), false);
	}
	if (a.kind == NetKindUnix) {
		struct sockaddr_un sun = { 0 };
		if (!net_sun_fill(&sun, a.host)) {
			return (net_listener0(), false);
		}
		unlink(a.host);
		{
			int fd = socket(AF_UNIX, SOCK_STREAM, 0);
			if (fd < 0) {
				return (net_listener0(), false);
			}
			if (bind(fd, (struct sockaddr*)&sun, sizeof(sun)) != 0 || listen(fd, 128) != 0) {
				close(fd);
				return (net_listener0(), false);
			}
			{
				NetListen* blob = (NetListen*)malloc(sizeof(NetListen));
				if (blob == NULL) {
					close(fd);
					unlink(a.host);
					return (net_listener0(), false);
				}
				memset(blob, 0, sizeof(*blob));
				blob.fd = fd;
				blob.kind = NetKindUnix;
				memcpy(blob.path, a.host, strlen(a.host)+1);
				{
					Listener ln = { .native = blob };
					return (ln, true);
				}
			}
		}
	}
	if (!a.numeric) {
		/* Listen on DNS names deferred to item 4; reject for now in item 1. */
		return (net_listener0(), false);
	}
	{
		int domain = a.v6 ? AF_INET6 : AF_INET;
		int fd = socket(domain, SOCK_STREAM, 0);
		if (fd < 0) {
			return (net_listener0(), false);
		}
		(void)net_set_reuse(fd);
		if (!net_bind_tcp(fd, &a) || listen(fd, 128) != 0) {
			close(fd);
			return (net_listener0(), false);
		}
		{
			NetListen* blob = (NetListen*)malloc(sizeof(NetListen));
			if (blob == NULL) {
				close(fd);
				return (net_listener0(), false);
			}
			memset(blob, 0, sizeof(*blob));
			blob.fd = fd;
			blob.kind = NetKindTcp;
			{
				Listener ln = { .native = blob };
				return (ln, true);
			}
		}
	}
}

// Bound address string (host:port, unix path, …). Minted into p; dies with the pool.
(char[..], bool) (Listener* ln).addr(Pool* p) {
	char buf[NetAddrCap] = { 0 };
	char host[NetHostCap] = { 0 };
	struct sockaddr_storage ss = { 0 };
	socklen_t slen = sizeof(ss);
	char[..] out = { 0 };
	int n = 0;
	if (p == NULL || ln.native == NULL) {
		return (net_empty(), false);
	}
	{
		NetListen* blob = (NetListen*)ln.native;
		if (blob.kind == NetKindUnix) {
			n = (int)strlen(blob.path);
			if (n <= 0 || !p.copy(&out, ranged(blob.path, (size_t)n))) {
				return (net_empty(), false);
			}
			return (out, true);
		}
		if (getsockname(blob.fd, (struct sockaddr*)&ss, &slen) != 0) {
			return (net_empty(), false);
		}
	}
	if (ss.ss_family == AF_INET6) {
		struct sockaddr_in6* sa = (struct sockaddr_in6*)&ss;
		if (inet_ntop(AF_INET6, &sa.sin6_addr, host, sizeof(host)) == NULL) {
			return (net_empty(), false);
		}
		n = snprintf(buf, sizeof(buf), "[%s]:%u", host, (unsigned)net_n16(sa.sin6_port));
	} else if (ss.ss_family == AF_INET) {
		struct sockaddr_in* sa = (struct sockaddr_in*)&ss;
		if (inet_ntop(AF_INET, &sa.sin_addr, host, sizeof(host)) == NULL) {
			return (net_empty(), false);
		}
		n = snprintf(buf, sizeof(buf), "%s:%u", host, (unsigned)net_n16(sa.sin_port));
	} else if (ss.ss_family == AF_UNIX) {
		struct sockaddr_un* sun = (struct sockaddr_un*)&ss;
		{
			size_t i = 0;
			while (i < sizeof(sun.sun_path) && sun.sun_path[i] != 0) {
				i++;
			}
			n = (int)i;
		}
		if (n <= 0 || !p.copy(&out, ranged(sun.sun_path, (size_t)n))) {
			return (net_empty(), false);
		}
		return (out, true);
	} else {
		return (net_empty(), false);
	}
	if (n <= 0 || n >= (int)sizeof(buf)) {
		return (net_empty(), false);
	}
	if (!p.copy(&out, ranged(buf, (size_t)n))) {
		return (net_empty(), false);
	}
	return (out, true);
}

([[provides]] File, bool) (Listener* ln).accept_timeout(int64_t timeout_ms) {
	if (ln.native == NULL) {
		return (net_file0(), false);
	}
	{
		NetListen* blob = (NetListen*)ln.native;
		if (timeout_ms >= 0) {
			if (!net_wait_fd(blob.fd, POLLIN, timeout_ms)) {
				return (net_file0(), false);
			}
			if (!net_set_nonblock(blob.fd, 1)) {
				return (net_file0(), false);
			}
			{
				int cfd = accept(blob.fd, NULL, NULL);
				(void)net_set_nonblock(blob.fd, 0);
				if (cfd < 0) {
					return (net_file0(), false);
				}
				(void)net_set_nonblock(cfd, 0);
				return file_from_fd(cfd);
			}
		}
		{
			int cfd = accept(blob.fd, NULL, NULL);
			if (cfd < 0) {
				return (net_file0(), false);
			}
			return file_from_fd(cfd);
		}
	}
}

([[provides]] File, bool) (Listener* ln).accept() {
	return ln.accept_timeout(-1);
}

void ([[releases]] Listener* ln).close() {
	if (ln.native == NULL) {
		return;
	}
	{
		NetListen* blob = (NetListen*)ln.native;
		if (blob.fd >= 0) {
			close(blob.fd);
			blob.fd = -1;
		}
		if (blob.kind == NetKindUnix && blob.path[0] != 0) {
			unlink(blob.path);
		}
		free(ln.native);
		ln.native = NULL;
	}
}

([[provides]] File, bool) net_dial_timeout(const char[..] network, const char[..] address, int64_t timeout_ms) {
	NetParsed a = { 0 };
	if (!net_parse(network, address, &a)) {
		return (net_file0(), false);
	}
	if (a.kind == NetKindPipe) {
		return (net_file0(), false);
	}
	if (a.kind == NetKindUnix) {
		struct sockaddr_un sun = { 0 };
		if (!net_sun_fill(&sun, a.host)) {
			return (net_file0(), false);
		}
		{
			int fd = socket(AF_UNIX, SOCK_STREAM, 0);
			if (fd < 0) {
				return (net_file0(), false);
			}
			if (!net_connect_wait(fd, (struct sockaddr*)&sun, sizeof(sun), timeout_ms)) {
				close(fd);
				return (net_file0(), false);
			}
			return file_from_fd(fd);
		}
	}
	if (!a.numeric) {
		char portbuf[16] = { 0 };
		struct addrinfo hints = { 0 };
		struct addrinfo* res = NULL;
		snprintf(portbuf, sizeof(portbuf), "%d", a.port);
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;
		if (a.v6 < 0) {
			hints.ai_family = AF_UNSPEC;
		} else if (a.v6) {
			hints.ai_family = AF_INET6;
		} else {
			hints.ai_family = AF_INET;
		}
		{
			int gai = getaddrinfo(a.host, portbuf, &hints, &res);
			if (gai != 0 || res == NULL) {
				return (net_file0(), false);
			}
		}
		{
			struct addrinfo* rp = res;
			for (; rp != NULL; rp = rp.ai_next) {
				int fd = socket(rp.ai_family, rp.ai_socktype, rp.ai_protocol);
				if (fd < 0) {
					continue;
				}
				if (net_connect_wait(fd, rp.ai_addr, rp.ai_addrlen, timeout_ms)) {
					freeaddrinfo(res);
					return file_from_fd(fd);
				}
				close(fd);
				if (timeout_ms == 0) {
					break;
				}
			}
		}
		freeaddrinfo(res);
		return (net_file0(), false);
	}
	{
		int domain = a.v6 ? AF_INET6 : AF_INET;
		int fd = socket(domain, SOCK_STREAM, 0);
		struct sockaddr_storage ss = { 0 };
		if (fd < 0) {
			return (net_file0(), false);
		}
		if (a.v6) {
			struct sockaddr_in6* sa = (struct sockaddr_in6*)&ss;
			sa.sin6_family = AF_INET6;
			sa.sin6_port = net_b16((unsigned)a.port);
			if (a.host[0] == 0) {
				sa.sin6_addr = in6addr_loopback;
			} else if (inet_pton(AF_INET6, a.host, &sa.sin6_addr) != 1) {
				close(fd);
				return (net_file0(), false);
			}
			if (!net_connect_wait(fd, (struct sockaddr*)&ss, sizeof(*sa), timeout_ms)) {
				close(fd);
				return (net_file0(), false);
			}
		} else {
			struct sockaddr_in* sa = (struct sockaddr_in*)&ss;
			sa.sin_family = AF_INET;
			sa.sin_port = net_b16((unsigned)a.port);
			if (a.host[0] == 0) {
				if (inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr) != 1) {
					close(fd);
					return (net_file0(), false);
				}
			} else if (inet_pton(AF_INET, a.host, &sa.sin_addr) != 1) {
				close(fd);
				return (net_file0(), false);
			}
			if (!net_connect_wait(fd, (struct sockaddr*)&ss, sizeof(*sa), timeout_ms)) {
				close(fd);
				return (net_file0(), false);
			}
		}
		return file_from_fd(fd);
	}
}

([[provides]] File, bool) net_dial(const char[..] network, const char[..] address) {
	return net_dial_timeout(network, address, -1);
}
#endif
