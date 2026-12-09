// Win32 TCP + named-pipe listen / accept / dial.
#ifdef _WIN32
#pragma modc c_libs(ws2_32)
#include <fs>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static struct NetListen {
	SOCKET fd;
	int kind;
	HANDLE pipe;
	char path[NetHostCap];
};

static int net_wsa_ok = 0;

static bool net_wsa_init() {
	WSADATA wsa = { 0 };
	if (net_wsa_ok) {
		return true;
	}
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		return false;
	}
	net_wsa_ok = 1;
	return true;
}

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

static bool net_set_reuse(SOCKET fd) {
	BOOL on = TRUE;
	return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(on)) == 0;
}

static uint16_t net_b16(unsigned port) {
	uint16_t p = (uint16_t)port;
	return (uint16_t)(((p & 0xff) << 8) | ((p >> 8) & 0xff));
}

static uint16_t net_n16(uint16_t be) {
	return net_b16(be);
}

static bool net_set_nonblock(SOCKET fd, int on) {
	u_long mode = on ? 1ul : 0ul;
	return ioctlsocket(fd, FIONBIO, &mode) == 0;
}

/* timeout_ms < 0 blocks; 0 polls. want_read=1 → read set, else write set. */
static bool net_wait_sock(SOCKET fd, int want_read, int64_t timeout_ms) {
	fd_set fds;
	fd_set efds;
	struct timeval tv;
	struct timeval* ptv = NULL;
	int n = 0;
	FD_ZERO(&fds);
	FD_ZERO(&efds);
	FD_SET(fd, &fds);
	FD_SET(fd, &efds);
	if (timeout_ms >= 0) {
		int64_t ms = timeout_ms;
		if (ms > 86400000) {
			ms = 86400000;
		}
		tv.tv_sec = (long)(ms / 1000);
		tv.tv_usec = (long)((ms % 1000) * 1000);
		ptv = &tv;
	}
	if (want_read) {
		n = select(0, &fds, NULL, &efds, ptv);
	} else {
		n = select(0, NULL, &fds, &efds, ptv);
	}
	if (n <= 0) {
		return false;
	}
	return FD_ISSET(fd, &fds) || FD_ISSET(fd, &efds);
}

static bool net_connect_wait(SOCKET fd, const struct sockaddr* sa, int slen, int64_t timeout_ms) {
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
	if (WSAGetLastError() != WSAEWOULDBLOCK) {
		(void)net_set_nonblock(fd, 0);
		return false;
	}
	if (!net_wait_sock(fd, 0, timeout_ms)) {
		(void)net_set_nonblock(fd, 0);
		return false;
	}
	{
		int err = 0;
		int elen = sizeof(err);
		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&err, &elen) != 0 || err != 0) {
			(void)net_set_nonblock(fd, 0);
			return false;
		}
	}
	(void)net_set_nonblock(fd, 0);
	return true;
}

static bool net_bind_tcp(SOCKET fd, const NetParsed* a) {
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

static bool net_connect_tcp(SOCKET fd, const NetParsed* a) {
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

static bool net_pipe_fullname(const char* in, char* out, size_t cap) {
	const char* prefix = "\\\\.\\pipe\\";
	size_t plen = 9;
	size_t n;
	if (in == NULL || out == NULL || cap < 16) {
		return false;
	}
	n = strlen(in);
	if (n >= 9 && memcmp(in, prefix, plen) == 0) {
		if (n + 1 > cap) {
			return false;
		}
		memcpy(out, in, n + 1);
		return true;
	}
	if (plen + n + 1 > cap) {
		return false;
	}
	memcpy(out, prefix, plen);
	memcpy(out + plen, in, n + 1);
	return true;
}

static HANDLE net_pipe_create(const char* path) {
	return CreateNamedPipeA(path, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, NULL);
}

([[provides]] Listener, bool) net_listen(const char[..] network, const char[..] address) {
	NetParsed a = { 0 };
	if (!net_parse(network, address, &a)) {
		return (net_listener0(), false);
	}
	if (a.kind == NetKindUnix) {
		return (net_listener0(), false);
	}
	if (a.kind == NetKindPipe) {
		char path[NetHostCap] = { 0 };
		HANDLE h;
		if (!net_pipe_fullname(a.host, path, sizeof(path))) {
			return (net_listener0(), false);
		}
		h = net_pipe_create(path);
		if (h == INVALID_HANDLE_VALUE) {
			return (net_listener0(), false);
		}
		{
			NetListen* blob = (NetListen*)malloc(sizeof(NetListen));
			if (blob == NULL) {
				CloseHandle(h);
				return (net_listener0(), false);
			}
			memset(blob, 0, sizeof(*blob));
			blob.fd = INVALID_SOCKET;
			blob.kind = NetKindPipe;
			blob.pipe = h;
			memcpy(blob.path, path, strlen(path)+1);
			{
				Listener ln = { .native = blob };
				return (ln, true);
			}
		}
	}
	if (!a.numeric || !net_wsa_init()) {
		return (net_listener0(), false);
	}
	{
		int domain = a.v6 ? AF_INET6 : AF_INET;
		SOCKET fd = socket(domain, SOCK_STREAM, IPPROTO_TCP);
		if (fd == INVALID_SOCKET) {
			return (net_listener0(), false);
		}
		(void)net_set_reuse(fd);
		if (!net_bind_tcp(fd, &a) || listen(fd, SOMAXCONN) != 0) {
			closesocket(fd);
			return (net_listener0(), false);
		}
		{
			NetListen* blob = (NetListen*)malloc(sizeof(NetListen));
			if (blob == NULL) {
				closesocket(fd);
				return (net_listener0(), false);
			}
			memset(blob, 0, sizeof(*blob));
			blob.fd = fd;
			blob.kind = NetKindTcp;
			blob.pipe = INVALID_HANDLE_VALUE;
			{
				Listener ln = { .native = blob };
				return (ln, true);
			}
		}
	}
}

// Bound address string (host:port, pipe path, …). Minted into p; dies with the pool.
(char[..], bool) (Listener* ln).addr(Pool* p) {
	char buf[NetAddrCap] = { 0 };
	char host[NetHostCap] = { 0 };
	struct sockaddr_storage ss = { 0 };
	int slen = sizeof(ss);
	char[..] out = { 0 };
	int n = 0;
	if (p == NULL || ln.native == NULL) {
		return (net_empty(), false);
	}
	{
		NetListen* blob = (NetListen*)ln.native;
		if (blob.kind == NetKindPipe) {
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
		if (blob.kind == NetKindPipe) {
			HANDLE connected = blob.pipe;
			HANDLE next = INVALID_HANDLE_VALUE;
			if (connected == INVALID_HANDLE_VALUE) {
				return (net_file0(), false);
			}
			if (timeout_ms < 0) {
				if (!ConnectNamedPipe(connected, NULL)) {
					DWORD err = GetLastError();
					if (err != ERROR_PIPE_CONNECTED) {
						return (net_file0(), false);
					}
				}
				next = net_pipe_create(blob.path);
				blob.pipe = next;
				return file_from_handle(connected);
			}
			{
				DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
				int64_t elapsed = 0;
				if (!SetNamedPipeHandleState(connected, &mode, NULL, NULL)) {
					return (net_file0(), false);
				}
				for (;;) {
					if (ConnectNamedPipe(connected, NULL)) {
						break;
					}
					{
						DWORD err = GetLastError();
						if (err == ERROR_PIPE_CONNECTED) {
							break;
						}
						if (err != ERROR_PIPE_LISTENING && err != ERROR_NO_DATA) {
							mode = PIPE_READMODE_BYTE | PIPE_WAIT;
							(void)SetNamedPipeHandleState(connected, &mode, NULL, NULL);
							return (net_file0(), false);
						}
					}
					if (timeout_ms == 0 || (timeout_ms > 0 && elapsed >= timeout_ms)) {
						mode = PIPE_READMODE_BYTE | PIPE_WAIT;
						(void)SetNamedPipeHandleState(connected, &mode, NULL, NULL);
						return (net_file0(), false);
					}
					Sleep(10);
					elapsed += 10;
				}
				mode = PIPE_READMODE_BYTE | PIPE_WAIT;
				(void)SetNamedPipeHandleState(connected, &mode, NULL, NULL);
				next = net_pipe_create(blob.path);
				blob.pipe = next;
				return file_from_handle(connected);
			}
		}
		if (timeout_ms >= 0) {
			if (!net_wait_sock(blob.fd, 1, timeout_ms)) {
				return (net_file0(), false);
			}
			if (!net_set_nonblock(blob.fd, 1)) {
				return (net_file0(), false);
			}
			{
				SOCKET cfd = accept(blob.fd, NULL, NULL);
				(void)net_set_nonblock(blob.fd, 0);
				if (cfd == INVALID_SOCKET) {
					return (net_file0(), false);
				}
				(void)net_set_nonblock(cfd, 0);
				return file_from_winsock((void*)(uintptr_t)cfd);
			}
		}
		{
			SOCKET cfd = accept(blob.fd, NULL, NULL);
			if (cfd == INVALID_SOCKET) {
				return (net_file0(), false);
			}
			return file_from_winsock((void*)(uintptr_t)cfd);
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
		if (blob.kind == NetKindPipe) {
			if (blob.pipe != INVALID_HANDLE_VALUE) {
				CloseHandle(blob.pipe);
				blob.pipe = INVALID_HANDLE_VALUE;
			}
		} else if (blob.fd != INVALID_SOCKET) {
			closesocket(blob.fd);
			blob.fd = INVALID_SOCKET;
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
	if (a.kind == NetKindUnix) {
		return (net_file0(), false);
	}
	if (a.kind == NetKindPipe) {
		char path[NetHostCap] = { 0 };
		int64_t elapsed = 0;
		DWORD wait_ms = 200;
		if (!net_pipe_fullname(a.host, path, sizeof(path))) {
			return (net_file0(), false);
		}
		for (;;) {
			HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
			if (h != INVALID_HANDLE_VALUE) {
				return file_from_handle(h);
			}
			if (GetLastError() != ERROR_PIPE_BUSY) {
				return (net_file0(), false);
			}
			if (timeout_ms == 0) {
				return (net_file0(), false);
			}
			if (timeout_ms > 0) {
				int64_t left = timeout_ms - elapsed;
				if (left <= 0) {
					return (net_file0(), false);
				}
				if (left < (int64_t)wait_ms) {
					wait_ms = (DWORD)left;
				}
			}
			if (!WaitNamedPipeA(path, wait_ms)) {
				if (timeout_ms < 0) {
					elapsed += wait_ms;
					continue;
				}
				return (net_file0(), false);
			}
			if (timeout_ms > 0) {
				elapsed += wait_ms;
			}
		}
	}
	if (!net_wsa_init()) {
		return (net_file0(), false);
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
				SOCKET fd = socket(rp.ai_family, rp.ai_socktype, rp.ai_protocol);
				if (fd == INVALID_SOCKET) {
					continue;
				}
				if (net_connect_wait(fd, rp.ai_addr, (int)rp.ai_addrlen, timeout_ms)) {
					freeaddrinfo(res);
					return file_from_winsock((void*)(uintptr_t)fd);
				}
				closesocket(fd);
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
		SOCKET fd = socket(domain, SOCK_STREAM, IPPROTO_TCP);
		struct sockaddr_storage ss = { 0 };
		if (fd == INVALID_SOCKET) {
			return (net_file0(), false);
		}
		if (a.v6) {
			struct sockaddr_in6* sa = (struct sockaddr_in6*)&ss;
			sa.sin6_family = AF_INET6;
			sa.sin6_port = net_b16((unsigned)a.port);
			if (a.host[0] == 0) {
				sa.sin6_addr = in6addr_loopback;
			} else if (inet_pton(AF_INET6, a.host, &sa.sin6_addr) != 1) {
				closesocket(fd);
				return (net_file0(), false);
			}
			if (!net_connect_wait(fd, (struct sockaddr*)&ss, sizeof(*sa), timeout_ms)) {
				closesocket(fd);
				return (net_file0(), false);
			}
		} else {
			struct sockaddr_in* sa = (struct sockaddr_in*)&ss;
			sa.sin_family = AF_INET;
			sa.sin_port = net_b16((unsigned)a.port);
			if (a.host[0] == 0) {
				if (inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr) != 1) {
					closesocket(fd);
					return (net_file0(), false);
				}
			} else if (inet_pton(AF_INET, a.host, &sa.sin_addr) != 1) {
				closesocket(fd);
				return (net_file0(), false);
			}
			if (!net_connect_wait(fd, (struct sockaddr*)&ss, sizeof(*sa), timeout_ms)) {
				closesocket(fd);
				return (net_file0(), false);
			}
		}
		return file_from_winsock((void*)(uintptr_t)fd);
	}
}

([[provides]] File, bool) net_dial(const char[..] network, const char[..] address) {
	return net_dial_timeout(network, address, -1);
}
#endif
