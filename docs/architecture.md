# Architecture

`http1.c` is structured around a small number of fixed-size server resources:

- `HttpServer` owns the listener, routes, middleware, and a preallocated connection pool.
- `Conn` owns parser state, request/response objects, read buffer, body buffer, and TLS state.
- `Request` header and path pointers point into the connection read buffer and are valid only during the handler call.
- `Response` headers are copied because user code sets them with ordinary strings.

## Event Loop

The Linux server uses `epoll` with nonblocking accepted sockets. Each readable connection is drained until `EAGAIN`, then parsed incrementally. Completed requests are dispatched immediately.

Responses are copied into a per-connection output queue and flushed on `EPOLLOUT`. Plain HTTP file responses keep the file descriptor open and use `sendfile()` during output readiness; TLS file responses use a bounded read/write loop because `sendfile()` cannot write through TLS.

HTTP/1.1 keep-alive is enabled by default. HTTP/1.0 closes by default. `Connection: close` wins. Idle connections are closed by the server timeout.

## Parser

The parser is a state machine:

- request line
- headers
- fixed `Content-Length` body
- chunked body
- complete
- error

The parser accepts fragmented TCP delivery and pipelined requests. It rejects ambiguous `Content-Length` plus `Transfer-Encoding` requests.

## Routing

Routes are matched in registration order. Patterns support:

- static segments: `/users`
- params: `/users/:id`
- wildcard suffixes: `/assets/*`

Middleware runs before route dispatch and can stop the chain by returning `1`.

## File Serving

`res_file()` uses `sendfile()` for plain HTTP and a read/write loop for TLS. It supports:

- MIME detection from extension
- `ETag`
- `Last-Modified`
- `Range: bytes=...`
- `HEAD`

The application is responsible for mapping URL paths to allowed filesystem roots before calling `res_file()`.
