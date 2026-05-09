#!/bin/sh
set -eu

cc=${CC:-gcc}
cflags="-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=c11 -D_GNU_SOURCE"

$cc $cflags -I. test/test_parser.c http1.c -o test_parser_asan -lpthread
./test_parser_asan

$cc $cflags -I. test/test_router.c http1.c -o test_router_asan -lpthread
./test_router_asan

$cc $cflags -I. test/test_response.c http1.c -o test_response_asan -lpthread
./test_response_asan

$cc $cflags -I. test/test_integration.c http1.c -o test_integration_asan -lpthread
./test_integration_asan

echo "Sanitizer tests passed."
