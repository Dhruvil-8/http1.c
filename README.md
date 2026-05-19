# http1.c

Single-file embeddable HTTP/1.1 server in C. Plain HTTP builds are dependency-free and use POSIX/Linux APIs (`epoll`, `sendfile`) for concurrency and file serving.

`http1.c` is designed for small services, appliances, developer tools, demos, and embedded applications that need a compact C HTTP server without a framework.

## Development

The project ideation and planning documented in `http1_project_plan.md` were done with Claude Sonnet 4.6. The full codebase was written by Codex 5.5.

## Quickstart

```sh
gcc -Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE -I. examples/hello.c http1.c -o hello -lpthread
./hello
curl http://localhost:8080/
```

Minimal application:

```c
#include "http1.h"

static void hello(Request *req, Response *res) {
    (void)req;
    res_send(res, 200, "text/plain; charset=utf-8", "hello", 5);
}

int main(void) {
    HttpServer *s = http_new(8080);
    http_route(s, HTTP_GET, "/", hello);
    int rc = http_serve(s);
    http_free(s);
    return rc;
}
```

## Build

```sh
make
make test
make sanitize
make test-tls
make bench
```

From Windows or any host with Docker, run the Linux test suite with:

```sh
docker run --rm -v ${PWD}:/src -w /src gcc:latest make clean all test sanitize test-tls
```

TLS builds are optional and require OpenSSL:

```sh
make tls
./examples/tls_example cert.pem key.pem
```

OpenSSL 3.5+ builds can enable hybrid post-quantum TLS key exchange:

```sh
make examples/tls_pq_example
./examples/tls_pq_example cert.pem key.pem
```

This uses OpenSSL's ML-KEM hybrid TLS groups when available. It improves key-exchange resistance against future quantum attacks, but it does not make certificates or every deployed client post-quantum by itself.

## API Surface

Server lifecycle:

```c
HttpServer *http_new(int port);
void http_free(HttpServer *s);
void http_tls(HttpServer *s, const char *cert, const char *key);
int  http_serve(HttpServer *s);
void http_stop(HttpServer *s);
```

Routing:

```c
void http_route(HttpServer *s, HttpMethod method, const char *pattern, Handler handler);
void http_use(HttpServer *s, Middleware mw);
void http_not_found(HttpServer *s, Handler h);
void http_method_not_allowed(HttpServer *s, Handler h);
```

Responses:

```c
void res_send(Response *res, int status, const char *ct, const char *body, size_t len);
void res_json(Response *res, int status, const char *json);
void res_html(Response *res, int status, const char *html);
void res_printf(Response *res, int status, const char *ct, const char *fmt, ...);
void res_file(Response *res, const char *filepath);
void res_redirect(Response *res, int status, const char *location);
void res_no_content(Response *res);
void res_set_header(Response *res, const char *name, const char *value);
```

Request helpers:

```c
const char *req_header(Request *req, const char *name);
const char *req_query(Request *req, const char *key);
const char *req_param(Request *req, const char *name);
const char *req_cookie(Request *req, const char *name);
int req_parse_form(Request *req);
const char *req_form_field(Request *req, const char *name);
```

## Implemented Features

- HTTP methods: GET, POST, PUT, DELETE, PATCH, HEAD, OPTIONS
- Incremental HTTP/1.1 parser with fragmented request support
- Content-Length and chunked request bodies
- `Expect: 100-continue`
- `epoll` event loop with connection pool
- Nonblocking queued response writes with `EPOLLOUT`
- Keep-alive, `Connection: close`, idle timeouts
- Static, `:param`, and wildcard routes
- Middleware, custom 404 and 405 handlers
- JSON, HTML, printf, redirect, no-content, cookie, chunked, and SSE responses
- Static file serving with MIME type detection, ETag, Last-Modified, and byte ranges
- CRLF header injection rejection and CL/TE smuggling rejection
- Optional OpenSSL TLS support
- Optional OpenSSL 3.5+ hybrid post-quantum TLS key exchange (`HTTP1_TLS_PQ`)

## Project Layout

```text
http1.h            public API
http1.c            implementation
http1_internal.h   internal test/support declarations
examples/          hello, JSON API, file server, TLS example
test/              parser, router, response, integration, TLS, sanitizer scripts
bench/             wrk benchmark script
docs/              architecture and hardening notes
```

## Scope

Plain HTTP is dependency-free. TLS is optional and requires OpenSSL. Response compression is intentionally not enabled by default because it would add a mandatory dependency and API policy surface; add it at the application layer or behind an optional build flag if needed.

## Configuration Macros

Define these before including `http1.h` or pass them through compiler flags:

- `HTTP1_MAX_BODY_SIZE`
- `HTTP1_MAX_CONNECTIONS`
- `HTTP1_KEEP_ALIVE_TIMEOUT_SEC`

## Notes

This project targets Linux. Parser and router tests are ordinary C unit tests; integration tests use real loopback sockets and `pthread`.

## License

MIT. See `LICENSE`.
