#!/bin/sh
set -eu

if ! command -v wrk >/dev/null 2>&1; then
    echo "wrk is required for benchmarks" >&2
    exit 1
fi

cc=${CC:-gcc}
$cc -Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE -I. examples/hello.c http1.c -o examples/hello -lpthread
./examples/hello &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
sleep 1
wrk -t4 -c100 -d10s http://localhost:8080/
