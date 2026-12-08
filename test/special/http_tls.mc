#include <stdio.h>
#include <http>
#include <net>
#include <str>

int main(const char[..][..] args) {
	if (len(args) == 2 && args[1].eq("address")) {
		auto (listener, ok) = net_listen("tcp", "127.0.0.1:0");
		if (!ok) {
			return 1;
		}
		defer listener.close();
		pool p {
			auto (address, found) = listener.addr(&p);
			if (!found) {
				return 1;
			}
			printf("%.*s\n", (int)len(address), ptr(address));
		}
		return 0;
	}
	if (len(args) != 3) {
		return 2;
	}
	pool p {
		auto (response, error) = http_get(&p, args[1]);
		if (args[2].eq("ok")) {
			return error.code == HttpOk && response.status == 200 ? 0 : 1;
		}
		if (args[2].eq("tls")) {
			return error.code == HttpTls ? 0 : 1;
		}
		if (args[2].eq("invalid")) {
			return error.code == HttpInvalid ? 0 : 1;
		}
	}
	return 2;
}
