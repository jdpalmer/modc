// Win32 TCP + named-pipe listen / accept / dial.
#ifdef _WIN32
#pragma modc c_libs(ws2_32)
import "fs";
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
	return CreateNamedPipeA(path,
		PIPE_ACCESS_DUPLEX,
		PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
		PIPE_UNLIMITED_INSTANCES,
		4096, 4096, 0, NULL);
}

[[provides]]
(Listener, bool) net_listen(const char[..] network, const char[..] address) {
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
			memcpy(blob.path, path, strlen(path) + 1);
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

(char[..], bool) (Listener* ln).addr([[region]] Pool* p) {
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

[[provides]]
(File, bool) (Listener* ln).accept() {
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
			SOCKET cfd = accept(blob.fd, NULL, NULL);
			if (cfd == INVALID_SOCKET) {
				return (net_file0(), false);
			}
			return file_from_winsock((void*)(uintptr_t)cfd);
		}
	}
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

[[provides]]
(File, bool) net_dial(const char[..] network, const char[..] address) {
	NetParsed a = { 0 };

	if (!net_parse(network, address, &a)) {
		return (net_file0(), false);
	}
	if (a.kind == NetKindUnix) {
		return (net_file0(), false);
	}
	if (a.kind == NetKindPipe) {
		char path[NetHostCap] = { 0 };
		HANDLE h;
		int tries;
		if (!net_pipe_fullname(a.host, path, sizeof(path))) {
			return (net_file0(), false);
		}
		for (tries = 0; tries < 50; tries++) {
			h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
			if (h != INVALID_HANDLE_VALUE) {
				return file_from_handle(h);
			}
			if (GetLastError() != ERROR_PIPE_BUSY) {
				return (net_file0(), false);
			}
			if (!WaitNamedPipeA(path, 200)) {
				return (net_file0(), false);
			}
		}
		return (net_file0(), false);
	}
	if (!a.numeric || !net_wsa_init()) {
		return (net_file0(), false);
	}
	{
		int domain = a.v6 ? AF_INET6 : AF_INET;
		SOCKET fd = socket(domain, SOCK_STREAM, IPPROTO_TCP);
		if (fd == INVALID_SOCKET) {
			return (net_file0(), false);
		}
		if (!net_connect_tcp(fd, &a)) {
			closesocket(fd);
			return (net_file0(), false);
		}
		return file_from_winsock((void*)(uintptr_t)fd);
	}
}
#endif
