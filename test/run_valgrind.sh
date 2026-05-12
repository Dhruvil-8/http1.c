#!/bin/sh
set -eu

if ! command -v valgrind >/dev/null 2>&1; then
    echo "valgrind is required for this target" >&2
    exit 127
fi

cc=${CC:-gcc}
cflags="-g -O1 -std=c11 -D_GNU_SOURCE"
vg="valgrind --quiet --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=definite,indirect --error-exitcode=99"

$cc $cflags -I. test/test_parser.c http1.c -o test_parser_vg -lpthread
$vg ./test_parser_vg

$cc $cflags -I. test/test_router.c http1.c -o test_router_vg -lpthread
$vg ./test_router_vg

$cc $cflags -I. test/test_response.c http1.c -o test_response_vg -lpthread
$vg ./test_response_vg

$cc $cflags -I. test/test_integration.c http1.c -o test_integration_vg -lpthread
$vg ./test_integration_vg

echo "Valgrind tests passed."
