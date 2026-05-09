#!/bin/sh
set -eu

cc=${CC:-gcc}
cflags="-Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE"

$cc $cflags -I. test/test_parser.c http1.c -o test_parser -lpthread
./test_parser

$cc $cflags -I. test/test_router.c http1.c -o test_router -lpthread
./test_router

$cc $cflags -I. test/test_response.c http1.c -o test_response -lpthread
./test_response

$cc $cflags -I. test/test_integration.c http1.c -o test_integration -lpthread
./test_integration

echo "All tests passed."
