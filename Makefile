CC      ?= gcc
CFLAGS  ?= -Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE
LDFLAGS ?= -lpthread
TLS_FLAGS = -DHTTP1_TLS -lssl -lcrypto
TLS_PQ_FLAGS = -DHTTP1_TLS -DHTTP1_TLS_PQ -lssl -lcrypto

.PHONY: all clean test test-tls sanitize valgrind bench tls

all: examples/hello examples/json_api examples/file_server

examples/hello: examples/hello.c http1.c http1.h http1_internal.h
	$(CC) $(CFLAGS) -I. examples/hello.c http1.c -o $@ $(LDFLAGS)

examples/json_api: examples/json_api.c http1.c http1.h http1_internal.h
	$(CC) $(CFLAGS) -I. examples/json_api.c http1.c -o $@ $(LDFLAGS)

examples/file_server: examples/file_server.c http1.c http1.h http1_internal.h
	$(CC) $(CFLAGS) -I. examples/file_server.c http1.c -o $@ $(LDFLAGS)

examples/tls_example: examples/tls_example.c http1.c http1.h http1_internal.h
	$(CC) $(CFLAGS) -I. examples/tls_example.c http1.c -o $@ $(LDFLAGS) $(TLS_FLAGS)

examples/tls_pq_example: examples/tls_example.c http1.c http1.h http1_internal.h
	$(CC) $(CFLAGS) -I. examples/tls_example.c http1.c -o $@ $(LDFLAGS) $(TLS_PQ_FLAGS)

tls: examples/tls_example

test:
	sh test/run_tests.sh

test-tls:
	sh test/run_tls_test.sh

sanitize:
	sh test/run_sanitize.sh

valgrind:
	sh test/run_valgrind.sh

bench:
	sh bench/bench.sh

debug: examples/hello.c http1.c http1.h http1_internal.h
	$(CC) -g -fsanitize=address,undefined $(CFLAGS) -I. examples/hello.c http1.c -o debug_hello $(LDFLAGS)

clean:
	rm -f examples/hello examples/json_api examples/file_server examples/tls_example examples/tls_pq_example \
	      debug_hello test_parser test_router test_response test_integration \
	      test_parser_asan test_router_asan test_response_asan test_integration_asan \
	      test_parser_vg test_router_vg test_response_vg test_integration_vg
