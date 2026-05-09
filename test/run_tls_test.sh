#!/bin/sh
set -eu

cc=${CC:-gcc}
cflags="-Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE -DHTTP1_TLS"
tmpdir=$(mktemp -d)
pid=""

cleanup() {
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    rm -rf "$tmpdir"
}
trap cleanup EXIT INT TERM

openssl req -x509 -newkey rsa:2048 -nodes \
    -keyout "$tmpdir/key.pem" \
    -out "$tmpdir/cert.pem" \
    -sha256 -days 1 -subj "/CN=localhost" >/dev/null 2>&1

$cc $cflags -I. examples/tls_example.c http1.c -o "$tmpdir/tls_example" -lpthread -lssl -lcrypto
"$tmpdir/tls_example" "$tmpdir/cert.pem" "$tmpdir/key.pem" >/dev/null 2>&1 &
pid=$!

for _ in 1 2 3 4 5 6 7 8 9 10; do
    if curl -kfsS --max-time 2 https://127.0.0.1:8443/ 2>/dev/null | grep -q '{"ok":true}'; then
        echo "test_tls: ok"
        exit 0
    fi
    sleep 0.2
done

echo "TLS test failed" >&2
exit 1
