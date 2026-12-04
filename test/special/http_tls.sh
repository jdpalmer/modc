#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$root"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/modc-http-tls.XXXXXXXX")
server_pid=
cleanup() {
	if [ -n "$server_pid" ] && kill -0 "$server_pid" 2>/dev/null; then
		kill "$server_pid"
		wait "$server_pid" 2>/dev/null || true
	fi
	rm -f "$tmp/client" "$tmp/cert.pem" "$tmp/key.pem" "$tmp/server.log" "$tmp/trust.so" "$tmp/ok" "$tmp/redirect"
	rmdir "$tmp"
}
trap cleanup EXIT HUP INT TERM

./modc build test/special/http_tls.mc -o "$tmp/client"
case $(uname -s) in
	Darwin)
		cc -dynamiclib -Wall -Wextra -Werror test/special/http_test_ca.c -lcurl -o "$tmp/trust.so"
		;;
	Linux)
		cc -shared -fPIC -Wall -Wextra -Werror test/special/http_test_ca.c -ldl -o "$tmp/trust.so"
		;;
	*) echo "unsupported TLS test platform" >&2; exit 1 ;;
esac
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$tmp/key.pem" -out "$tmp/cert.pem" \
	-subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 -days 1 > /dev/null 2>&1
address=$("$tmp/client" address)
port=${address##*:}
printf 'HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok' > "$tmp/ok"
printf 'HTTP/1.1 302 Found\r\nLocation: http://%s/ok\r\nContent-Length: 0\r\nConnection: close\r\n\r\n' \
	"$address" > "$tmp/redirect"
(cd "$tmp" && exec openssl s_server -accept "$address" -cert "$tmp/cert.pem" -key "$tmp/key.pem" \
	-naccept 4 -HTTP) > "$tmp/server.log" 2>&1 &
server_pid=$!
ready=0
for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	if grep -q '^ACCEPT' "$tmp/server.log"; then
		ready=1
		break
	fi
	if ! kill -0 "$server_pid" 2>/dev/null; then
		break
	fi
	sleep 0.1
done
if [ "$ready" != 1 ]; then
	cat "$tmp/server.log" >&2
	exit 1
fi

"$tmp/client" "https://$address/ok" tls
case $(uname -s) in
	Darwin)
		MODC_HTTP_TEST_CA="$tmp/cert.pem" DYLD_INSERT_LIBRARIES="$tmp/trust.so" \
			"$tmp/client" "https://$address/ok" ok
		MODC_HTTP_TEST_CA="$tmp/cert.pem" DYLD_INSERT_LIBRARIES="$tmp/trust.so" \
			"$tmp/client" "https://localhost:$port/ok" tls
		MODC_HTTP_TEST_CA="$tmp/cert.pem" DYLD_INSERT_LIBRARIES="$tmp/trust.so" \
			"$tmp/client" "https://$address/redirect" invalid
		;;
	Linux)
		MODC_HTTP_TEST_CA="$tmp/cert.pem" LD_PRELOAD="$tmp/trust.so" \
			"$tmp/client" "https://$address/ok" ok
		MODC_HTTP_TEST_CA="$tmp/cert.pem" LD_PRELOAD="$tmp/trust.so" \
			"$tmp/client" "https://localhost:$port/ok" tls
		MODC_HTTP_TEST_CA="$tmp/cert.pem" LD_PRELOAD="$tmp/trust.so" \
			"$tmp/client" "https://$address/redirect" invalid
		;;
esac
wait "$server_pid"
server_pid=
echo "HTTP TLS verification passed"
