#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <http>
#include <net>
#include <fs>
#include <os>
#include <str>

static File server_output;

static bool send_all(File* file, const char[..] data) {
	size_t off = 0;
	while (off < len(data)) {
		auto (n, ok) = file.write(data[off ..]);
		if (!ok || n <= 0) {
			return false;
		}
		off += (size_t)n;
	}
	return true;
}

static int serve() {
	auto (listener, ok) = net_listen("tcp", "127.0.0.1:0");
	if (!ok) {
		return 1;
	}
	defer listener.close();
	auto (other, other_ok) = net_listen("tcp", "127.0.0.1:0");
	if (!other_ok) {
		return 6;
	}
	defer other.close();
	pool p {
		auto (addr, addr_ok) = listener.addr(&p);
		auto (other_addr, other_addr_ok) = other.addr(&p);
		if (!addr_ok || !other_addr_ok) {
			return 2;
		}
		printf("%s\n", addr);
		fflush(stdout);
		bool use_other = false;
		for (;;) {
			Listener* active = &listener;
			if (use_other) {
				active = &other;
				use_other = false;
			}
			auto (conn, accepted) = active.accept_timeout(5000);
			if (!accepted) {
				return 3;
			}
			char buf[8192] = { 0 };
			size_t used = 0;
			size_t end = 0;
			while (used < sizeof(buf) && end == 0) {
				auto (n, read_ok) = conn.read(ranged(buf + used, sizeof(buf)-used));
				if (!read_ok || n <= 0) {
					conn.close();
					return 4;
				}
				used += (size_t)n;
				for (size_t j = 0; j + 3 < used; j++) {
					if (buf[j] == '\r' && buf[j + 1] == '\n' && buf[j + 2] == '\r' && buf[j + 3] == '\n') {
						end = j + 4;
						break;
					}
				}
			}
			bool sent = false;
			bool stop = false;
			if (used >= 11 && memcmp(buf, "GET /start ", 11) == 0) {
				sent = send_all(&conn, "HTTP/1.1 302 Found\r\nLocation: /final\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
			} else if (used >= 11 && memcmp(buf, "GET /final ", 11) == 0) {
				const char[..] response = "HTTP/1.1 404 Not Found\r\nX-Repeat: first\r\nX-Repeat: second\r\nContent-Length: 3\r\nConnection: close\r\n\r\na\0b";
				sent = send_all(&conn, response);
			} else if (used >= 11 && memcmp(buf, "GET /large ", 11) == 0) {
				sent = send_all(&conn, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nabcd");
			} else if ((used >= 11 && memcmp(buf, "POST /post ", 11) == 0) || (used >= 9 && memcmp(buf, "PUT /put ", 9) == 0)) {
				const char[..] incoming = ranged(buf, end);
				auto (has_type, type_text) = incoming.ifind("Content-Type:");
				(void)type_text;
				while (end != 0 && used - end < 3 && used < sizeof(buf)) {
					auto (n, read_ok) = conn.read(ranged(buf + used, sizeof(buf)-used));
					if (!read_ok || n <= 0) {
						break;
					}
					used += (size_t)n;
				}
				if (!has_type && end != 0 && used - end == 3 && buf[end] == 'x' && buf[end + 1] == 0 && buf[end + 2] == 'y') {
					sent = send_all(&conn, "HTTP/1.1 201 Created\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
				}
			} else if (used >= 11 && memcmp(buf, "GET /cross ", 11) == 0) {
				const char[..] incoming = ranged(buf, used);
				auto (has_auth, auth_text) = incoming.ifind("Authorization: secret");
				(void)auth_text;
				if (has_auth) {
					char response[512] = { 0 };
					int length = snprintf(response, sizeof(response), "HTTP/1.1 302 Found\r\nLocation: http://%.*s/check\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", (int)len(other_addr), ptr(other_addr));
					if (length > 0 && length < (int)sizeof(response)) {
						sent = send_all(&conn, ranged(response, (size_t)length));
						use_other = sent;
					}
				}
			} else if (used >= 11 && memcmp(buf, "GET /check ", 11) == 0) {
				const char[..] incoming = ranged(buf, used);
				auto (has_auth, auth_text) = incoming.ifind("Authorization:");
				auto (has_custom, custom_text) = incoming.ifind("X-Private:");
				(void)auth_text;
				(void)custom_text;
				if (!has_auth && !has_custom) {
					sent = send_all(&conn, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
				}
			} else if (used >= 13 && memcmp(buf, "GET /interim ", 13) == 0) {
				sent = send_all(&conn, "HTTP/1.1 100 Continue\r\nX-Interim: yes\r\n\r\nHTTP/1.1 103 Early Hints\r\nLocation: /wrong\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
			} else if ((used >= 14 && memcmp(buf, "POST /rewrite ", 14) == 0) || (used >= 17 && memcmp(buf, "POST /rewrite301 ", 17) == 0) || (used >= 17 && memcmp(buf, "POST /rewrite302 ", 17) == 0) || (used >= 15 && memcmp(buf, "POST /preserve ", 15) == 0) || (used >= 18 && memcmp(buf, "POST /preserve308 ", 18) == 0) || (used >= 16 && memcmp(buf, "POST /preserved ", 16) == 0)) {
				while (end != 0 && used - end < 3 && used < sizeof(buf)) {
					auto (n, read_ok) = conn.read(ranged(buf + used, sizeof(buf)-used));
					if (!read_ok || n <= 0) {
						break;
					}
					used += (size_t)n;
				}
				const char[..] incoming = ranged(buf, end);
				auto (has_type, type_text) = incoming.ifind("Content-Type: application/octet-stream");
				(void)type_text;
				if (has_type && end != 0 && used - end == 3 && buf[end] == 'x' && buf[end + 1] == 0 && buf[end + 2] == 'y') {
					if (memcmp(buf, "POST /rewrite ", 14) == 0) {
						sent = send_all(&conn, "HTTP/1.1 303 See Other\r\nLocation: /rewritten\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
					} else if (memcmp(buf, "POST /rewrite301 ", 17) == 0) {
						sent = send_all(&conn, "HTTP/1.1 301 Moved\r\nLocation: /rewritten\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
					} else if (memcmp(buf, "POST /rewrite302 ", 17) == 0) {
						sent = send_all(&conn, "HTTP/1.1 302 Found\r\nLocation: /rewritten\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
					} else if (memcmp(buf, "POST /preserve ", 15) == 0) {
						sent = send_all(&conn, "HTTP/1.1 307 Temporary Redirect\r\nLocation: /preserved\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
					} else if (memcmp(buf, "POST /preserve308 ", 18) == 0) {
						sent = send_all(&conn, "HTTP/1.1 308 Permanent Redirect\r\nLocation: /preserved\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
					} else {
						sent = send_all(&conn, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
					}
				}
			} else if (used >= 15 && memcmp(buf, "GET /rewritten ", 15) == 0) {
				const char[..] incoming = ranged(buf, end);
				auto (has_type, type_text) = incoming.ifind("Content-Type:");
				(void)type_text;
				if (!has_type) {
					sent = send_all(&conn, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
				}
			} else if (used >= 10 && memcmp(buf, "GET /slow ", 10) == 0) {
				os_sleep_ms(2500);
				sent = true;
			} else if (used >= 9 && memcmp(buf, "GET /dup ", 9) == 0) {
				sent = send_all(&conn, "HTTP/1.1 302 Found\r\nLocation: /one\r\nLocation: /two\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
			} else if (used >= 10 && memcmp(buf, "GET /loop ", 10) == 0) {
				sent = send_all(&conn, "HTTP/1.1 302 Found\r\nLocation: /loop\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
			} else if (used >= 11 && memcmp(buf, "GET /noloc ", 11) == 0) {
				sent = send_all(&conn, "HTTP/1.1 302 Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
			} else if (used >= 11 && memcmp(buf, "HEAD /head ", 11) == 0) {
				sent = send_all(&conn, "HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: close\r\n\r\n");
			} else if (used >= 14 && memcmp(buf, "GET /emptyloc ", 14) == 0) {
				sent = send_all(&conn, "HTTP/1.1 302 Found\r\nLocation: \r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
			} else if (used >= 12 && memcmp(buf, "GET /dup-ok ", 12) == 0) {
				sent = send_all(&conn, "HTTP/1.1 200 OK\r\nLocation: /one\r\nLocation: /two\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
			} else if (used >= 13 && memcmp(buf, "GET /trailer ", 13) == 0) {
				sent = send_all(&conn, "HTTP/1.1 302 Found\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n0\r\nLocation: /wrong\r\n\r\n");
			} else if (used >= 10 && memcmp(buf, "GET /stop ", 10) == 0) {
				sent = send_all(&conn, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
				stop = true;
			}
			conn.close();
			if (!sent) {
				return 5;
			}
			if (stop) {
				break;
			}
		}
	}
	return 0;
}

static int exercise(const char[..] executable) {
	Cmd server = { 0 };
	const char[..] args[1] = { "serve" };
	server.init(executable, args, 1);
	defer server.close();
	auto (out, piped) = server.pipe(StdOut);
	if (!piped) {
		return 10;
	}
	server_output = out;
	defer server_output.close();
	if (!server.start()) {
		return 11;
	}
	Poll ready = { 0 };
	ready.init();
	defer ready.close();
	if (!ready.add_file(&server_output, PollIn)) {
		return 12;
	}
	char addr[128] = { 0 };
	size_t n = 0;
	int64_t started = os_mono_ns();
	if (started == 0) {
		return 13;
	}
	while (n < sizeof(addr) && (n == 0 || addr[n - 1] != '\n')) {
		int64_t now = os_mono_ns();
		if (now == 0 || now < started || now - started >= 5000000000l) {
			return 13;
		}
		int64_t remaining = 5000 - (now - started) / 1000000;
		auto (events, ready_ok) = ready.wait(remaining);
		if (!ready_ok || events == 0) {
			return 13;
		}
		auto (read_count, read_ok) = server_output.read(ranged(addr + n, sizeof(addr)-n));
		if (!read_ok || read_count <= 0) {
			return 14;
		}
		n += (size_t)read_count;
	}
	if (n <= 1 || addr[n - 1] != '\n') {
		return 14;
	}
	pool p {
		char[..] base = { 0 };
		if (!p.copy(&base, "http://") || !p.append(&base, ranged(addr, n - 1))) {
			return 15;
		}
		char[..] start = { 0 };
		if (!p.copy(&start, base) || !p.append(&start, "/start")) {
			return 16;
		}
		if (!os_set_env("http_proxy", "http://127.0.0.1:1") || !os_set_env("HTTP_PROXY", "http://127.0.0.1:1") || !os_set_env("NO_PROXY", "") || !os_set_env("no_proxy", "")) {
			return 17;
		}
		auto (client, open_error) = http_client_open(http_options());
		if (open_error.code != HttpOk) {
			return 18;
		}
		defer client.close();
		HttpRequest request = { 0 };
		request.method = "GET";
		request.url = start;
		auto (response, error) = client.request(&p, request);
		if (error.code != HttpOk || response.status != 404 || len(response.body) != 3 || response.body[0] != 'a' || response.body[1] != 0 || response.body[2] != 'b') {
			return 19;
		}
		auto (first, found) = response.header("x-repeat");
		if (!found || !first.eq("first") || len(response.headers) != 4) {
			return 20;
		}
		char[..] large = { 0 };
		if (!p.copy(&large, base) || !p.append(&large, "/large")) {
			return 21;
		}
		HttpOptions limited = http_options();
		limited.max_body = 2;
		auto (small_client, small_error) = http_client_open(limited);
		if (small_error.code != HttpOk) {
			return 22;
		}
		defer small_client.close();
		request.url = large;
		auto (ignored, limit_error) = small_client.request(&p, request);
		if (limit_error.code != HttpLimit || len(ignored.body) != 0) {
			return 23;
		}
		char[..] post = { 0 };
		if (!p.copy(&post, base) || !p.append(&post, "/post")) {
			return 24;
		}
		uint8_t payload[3] = {
			'x',
			0,
			'y'
		};
		request.method = "POST";
		request.url = post;
		request.body = ranged(payload, 3);
		auto (posted, post_error) = client.request(&p, request);
		if (post_error.code != HttpOk || posted.status != 201) {
			return 25;
		}
		char[..] cross = { 0 };
		if (!p.copy(&cross, base) || !p.append(&cross, "/cross")) {
			return 27;
		}
		HttpHeader private_headers[2] = {
			{
				"Authorization",
				"secret"
			},
			{
				"X-Private",
				"sensitive"
			}
		};
		request.method = "GET";
		request.url = cross;
		request.body = ranged((const uint8_t*)0, 0);
		request.headers = ranged(private_headers, 2);
		auto (cross_response, cross_error) = client.request(&p, request);
		if (cross_error.code != HttpOk || cross_response.status != 200) {
			return 28;
		}
		char[..] interim = { 0 };
		if (!p.copy(&interim, base) || !p.append(&interim, "/interim")) {
			return 29;
		}
		request.url = interim;
		request.headers = ranged((const HttpHeader*)0, 0);
		auto (interim_response, interim_error) = client.request(&p, request);
		if (interim_error.code != HttpOk || interim_response.status != 200 || len(interim_response.headers) != 2) {
			return 30;
		}
		limited.max_body = 1024;
		limited.max_headers = 38;
		auto (header_client, header_open_error) = http_client_open(limited);
		if (header_open_error.code != HttpOk) {
			return 31;
		}
		defer header_client.close();
		auto (header_response, header_error) = header_client.request(&p, request);
		if (header_error.code != HttpOk || len(header_response.headers) != 2) {
			return 32;
		}
		limited.max_headers = 37;
		auto (small_header_client, small_header_open_error) = http_client_open(limited);
		if (small_header_open_error.code != HttpOk) {
			return 58;
		}
		defer small_header_client.close();
		auto (small_header_response, small_header_error) = small_header_client.request(&p, request);
		if (small_header_error.code != HttpLimit || len(small_header_response.headers) != 0) {
			return 59;
		}
		HttpHeader content_header[1] = { {
				"Content-Type",
				"application/octet-stream"
			} };
		char[..] rewrite = { 0 };
		char[..] preserve = { 0 };
		if (!p.copy(&rewrite, base) || !p.append(&rewrite, "/rewrite") || !p.copy(&preserve, base) || !p.append(&preserve, "/preserve")) {
			return 33;
		}
		request.method = "POST";
		request.headers = ranged(content_header, 1);
		request.body = ranged(payload, 3);
		request.url = rewrite;
		auto (rewritten, rewrite_error) = client.request(&p, request);
		if (rewrite_error.code != HttpOk || rewritten.status != 200) {
			return 34;
		}
		request.url = preserve;
		auto (preserved, preserve_error) = client.request(&p, request);
		if (preserve_error.code != HttpOk || preserved.status != 200) {
			return 35;
		}
		char[..] rewrite301 = { 0 };
		char[..] rewrite302 = { 0 };
		char[..] preserve308 = { 0 };
		if (!p.copy(&rewrite301, base) || !p.append(&rewrite301, "/rewrite301") || !p.copy(&rewrite302, base) || !p.append(&rewrite302, "/rewrite302") || !p.copy(&preserve308, base) || !p.append(&preserve308, "/preserve308")) {
			return 43;
		}
		request.url = rewrite301;
		auto (response301, error301) = client.request(&p, request);
		if (error301.code != HttpOk || response301.status != 200) {
			return 44;
		}
		request.url = rewrite302;
		auto (response302, error302) = client.request(&p, request);
		if (error302.code != HttpOk || response302.status != 200) {
			return 45;
		}
		request.url = preserve308;
		auto (response308, error308) = client.request(&p, request);
		if (error308.code != HttpOk || response308.status != 200) {
			return 46;
		}
		char[..] slow = { 0 };
		char[..] duplicate = { 0 };
		char[..] loop = { 0 };
		char[..] no_location = { 0 };
		if (!p.copy(&slow, base) || !p.append(&slow, "/slow") || !p.copy(&duplicate, base) || !p.append(&duplicate, "/dup") || !p.copy(&loop, base) || !p.append(&loop, "/loop") || !p.copy(&no_location, base) || !p.append(&no_location, "/noloc")) {
			return 36;
		}
		request.method = "GET";
		request.headers = ranged((const HttpHeader*)0, 0);
		request.body = ranged((const uint8_t*)0, 0);
		HttpOptions timeout_options = http_options();
		timeout_options.io_timeout_ms = 1000;
		auto (timeout_client, timeout_open_error) = http_client_open(timeout_options);
		if (timeout_open_error.code != HttpOk) {
			return 37;
		}
		defer timeout_client.close();
		request.url = slow;
		auto (unused_timeout, timeout_error) = timeout_client.request(&p, request);
		if (timeout_error.code != HttpTimeout || timeout_error.native_code == 0 || len(timeout_error.message) == 0 || len(unused_timeout.body) != 0) {
			return 38;
		}
		request.url = duplicate;
		auto (unused_duplicate, duplicate_error) = client.request(&p, request);
		if (duplicate_error.code != HttpTransport || len(unused_duplicate.body) != 0) {
			return 39;
		}
		HttpOptions redirect_options = http_options();
		redirect_options.max_redirects = 1;
		auto (redirect_client, redirect_open_error) = http_client_open(redirect_options);
		if (redirect_open_error.code != HttpOk) {
			return 40;
		}
		defer redirect_client.close();
		request.url = loop;
		auto (loop_response, loop_error) = redirect_client.request(&p, request);
		auto (loop_location, has_loop_location) = loop_response.header("Location");
		if (loop_error.code != HttpOk || loop_response.status != 302 || !has_loop_location ||
		    !loop_location.eq("/loop")) {
			return 41;
		}
		request.url = no_location;
		auto (plain_redirect, no_location_error) = client.request(&p, request);
		if (no_location_error.code != HttpOk || plain_redirect.status != 302) {
			return 42;
		}
		HttpOptions cumulative_options = http_options();
		cumulative_options.max_headers = 128;
		auto (cumulative_client, cumulative_open_error) = http_client_open(cumulative_options);
		if (cumulative_open_error.code != HttpOk) {
			return 47;
		}
		defer cumulative_client.close();
		request.url = start;
		auto (unused_cumulative, cumulative_error) = cumulative_client.request(&p, request);
		if (cumulative_error.code != HttpLimit || len(unused_cumulative.headers) != 0) {
			return 48;
		}
		char[..] put = { 0 };
		char[..] head = { 0 };
		if (!p.copy(&put, base) || !p.append(&put, "/put") || !p.copy(&head, base) || !p.append(&head, "/head")) {
			return 49;
		}
		request.url = put;
		request.method = "PUT";
		request.body = ranged(payload, 3);
		auto (put_response, put_error) = client.request(&p, request);
		if (put_error.code != HttpOk || put_response.status != 201) {
			return 50;
		}
		request.url = head;
		request.method = "HEAD";
		request.body = ranged((const uint8_t*)0, 0);
		auto (head_response, head_error) = client.request(&p, request);
		if (head_error.code != HttpOk || head_response.status != 200 || len(head_response.body) != 0) {
			return 51;
		}
		char[..] empty_location = { 0 };
		char[..] duplicate_ok = { 0 };
		if (!p.copy(&empty_location, base) || !p.append(&empty_location, "/emptyloc") || !p.copy(&duplicate_ok, base) || !p.append(&duplicate_ok, "/dup-ok")) {
			return 52;
		}
		HttpOptions no_redirect_options = http_options();
		no_redirect_options.max_redirects = 0;
		auto (no_redirect_client, no_redirect_open_error) = http_client_open(no_redirect_options);
		if (no_redirect_open_error.code != HttpOk) {
			return 53;
		}
		defer no_redirect_client.close();
		request.url = empty_location;
		request.method = "GET";
		auto (empty_response, empty_error) = no_redirect_client.request(&p, request);
		auto (empty_loc, has_empty_loc) = empty_response.header("Location");
		if (empty_error.code != HttpOk || empty_response.status != 302 || !has_empty_loc ||
		    len(empty_loc) != 0) {
			return 54;
		}
		request.url = duplicate_ok;
		auto (duplicate_response, duplicate_ok_error) = client.request(&p, request);
		if (duplicate_ok_error.code != HttpOk || duplicate_response.status != 200) {
			return 55;
		}
		char[..] trailer = { 0 };
		if (!p.copy(&trailer, base) || !p.append(&trailer, "/trailer")) {
			return 56;
		}
		request.url = trailer;
		auto (trailer_response, trailer_error) = client.request(&p, request);
		auto (trailer_location, has_trailer_location) = trailer_response.header("Location");
		(void)trailer_location;
		if (trailer_error.code != HttpOk || trailer_response.status != 302 || has_trailer_location) {
			return 57;
		}
		char[..] stop = { 0 };
		if (!p.copy(&stop, base) || !p.append(&stop, "/stop")) {
			return 60;
		}
		request.url = stop;
		auto (stopped, stop_error) = client.request(&p, request);
		if (stop_error.code != HttpOk || stopped.status != 200) {
			return 61;
		}
		auto (code, waited) = server.wait();
		if (!waited || code != 0) {
			return 26;
		}
	}
	return 0;
}

int main(const char[..][..] args) {
	if (len(args) > 1 && args[1].eq("serve")) {
		return serve();
	}
	return exercise(args[0]);
}
