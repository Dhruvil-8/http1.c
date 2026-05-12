# http1.c — Full Project Plan
> Single-file embeddable HTTP/1.1 server in C. Zero dependencies. Production-grade.

---

## Table of Contents

1. [Project Philosophy](#1-project-philosophy)
2. [File Structure](#2-file-structure)
3. [Feature Scope — Full v1](#3-feature-scope)
4. [Data Structures](#4-data-structures)
5. [Phase 1 — TCP Foundation](#5-phase-1--tcp-foundation)
6. [Phase 2 — HTTP/1.1 Parser](#6-phase-2--http11-parser)
7. [Phase 3 — epoll + Multi-Connection](#7-phase-3--epoll--multi-connection)
8. [Phase 4 — Router](#8-phase-4--router)
9. [Phase 5 — Response Helpers](#9-phase-5--response-helpers)
10. [Phase 6 — Keep-Alive + Timeouts](#10-phase-6--keep-alive--timeouts)
11. [Phase 7 — Chunked Transfer-Encoding](#11-phase-7--chunked-transfer-encoding)
12. [Phase 8 — File Serving](#12-phase-8--file-serving)
13. [Phase 9 — TLS via OpenSSL](#13-phase-9--tls-via-openssl)
14. [Phase 10 — Test Suite](#14-phase-10--test-suite)
15. [Phase 11 — Benchmarking](#15-phase-11--benchmarking)
16. [Error Handling Strategy](#16-error-handling-strategy)
17. [Memory Management Rules](#17-memory-management-rules)
18. [Security Hardening](#18-security-hardening)
19. [The Public API — Final Form](#19-the-public-api--final-form)
20. [Build System](#20-build-system)
21. [Known Edge Cases to Handle](#21-known-edge-cases-to-handle)
22. [Milestone Checklist](#22-milestone-checklist)

---

## 1. Project Philosophy

### The SQLite Rule
SQLite proved that a single `.c` amalgamation file, zero dependencies, POSIX-only, can become the most embedded database in history. `http1.c` applies the same principle to HTTP servers.

### What "fully functional" means here
- Passes real-world HTTP clients: `curl`, `wget`, browsers, Postman
- Handles concurrent connections without dropping or corrupting requests
- Never leaks file descriptors or memory
- Survives malformed input without crashing
- Handles all valid HTTP/1.1 methods and headers correctly
- Serves files correctly including large files (> 2GB via `sendfile`)
- TLS support so it can run on the open internet

### What it is NOT
- Not a framework (no middleware stack, no ORM, no template engine)
- Not a reverse proxy
- Not an HTTP/2 server (that's a separate spec)

### Constraint that defines everything
```
gcc myapp.c http1.c -o app -lpthread
```
That's the only compile command a user should ever need (non-TLS build).
For TLS:
```
gcc myapp.c http1.c -o app -lpthread -lssl -lcrypto
```

---

## 2. File Structure

```
http1/
├── http1.h          ← public API header (user includes this)
├── http1.c          ← full implementation (~1800 lines)
├── http1_internal.h ← internal structs/macros (not exposed)
├── test/
│   ├── test_parser.c
│   ├── test_router.c
│   ├── test_response.c
│   ├── test_integration.c
│   └── run_tests.sh
├── examples/
│   ├── hello.c          ← minimal hello world
│   ├── json_api.c       ← REST API example
│   ├── file_server.c    ← static file serving
│   └── tls_example.c    ← HTTPS example
├── bench/
│   └── bench.sh         ← wrk benchmark script
├── Makefile
└── README.md
```

### What goes in `http1.h` (public only)
Only types and functions the user calls directly. Nothing internal. Every internal struct, macro, and function lives in `http1.c` or `http1_internal.h`.

---

## 3. Feature Scope

### HTTP Methods
| Method   | Supported |
|----------|-----------|
| GET      | ✅ |
| POST     | ✅ |
| PUT      | ✅ |
| DELETE   | ✅ |
| PATCH    | ✅ |
| HEAD     | ✅ |
| OPTIONS  | ✅ |

### HTTP/1.1 Features
| Feature                        | Supported |
|-------------------------------|-----------|
| Persistent connections         | ✅ |
| Content-Length body            | ✅ |
| Chunked Transfer-Encoding      | ✅ |
| 100 Continue                  | ✅ |
| Keep-Alive timeout             | ✅ |
| Connection: close              | ✅ |
| Range requests (partial content)| ✅ |
| Gzip/deflate (response)        | ✅ via zlib |
| Multipart form data            | ✅ |
| URL-encoded form data          | ✅ |
| Query string parsing           | ✅ |
| Cookie parsing (read)          | ✅ |
| Set-Cookie (write)             | ✅ |
| ETag / Last-Modified           | ✅ |
| CORS headers                   | ✅ |
| TLS (HTTPS)                    | ✅ via OpenSSL |

### Router
| Feature                  | Supported |
|--------------------------|-----------|
| Static routes            | ✅ |
| `:param` dynamic routes  | ✅ |
| `*` wildcard routes      | ✅ |
| Middleware               | ✅ |
| 404 / 405 handlers       | ✅ |

---

## 4. Data Structures

These are the core types. Defined in `http1_internal.h`, exposed minimally through `http1.h`.

### Method enum
```c
typedef enum {
    HTTP_GET     = 0,
    HTTP_POST    = 1,
    HTTP_PUT     = 2,
    HTTP_DELETE  = 3,
    HTTP_PATCH   = 4,
    HTTP_HEAD    = 5,
    HTTP_OPTIONS = 6,
    HTTP_UNKNOWN = 7
} HttpMethod;
```

### Header (key-value pair)
```c
#define MAX_HEADERS 64

typedef struct {
    char *name;    // points into raw buffer, NOT null-terminated by default
    size_t name_len;
    char *value;
    size_t value_len;
} Header;
```

### Request
```c
typedef struct {
    HttpMethod  method;
    char       *path;          // URL path, null-terminated, no query string
    char       *query;         // raw query string after ?, may be NULL
    char       *version;       // "HTTP/1.1" or "HTTP/1.0"
    Header      headers[MAX_HEADERS];
    int         header_count;
    char       *body;          // raw body bytes, may be NULL
    size_t      body_len;

    // Parsed route params — set by router
    char       *params[16];    // values
    char       *param_names[16];
    int         param_count;

    // Internal — do not touch
    void       *_conn;         // backpointer to Conn
} Request;
```

### Response
```c
typedef struct {
    int     status;
    Header  headers[MAX_HEADERS];
    int     header_count;
    char   *body;
    size_t  body_len;
    int     _headers_sent;    // internal flag
    void   *_conn;            // backpointer to Conn
} Response;
```

### Parse state machine
```c
typedef enum {
    PARSE_REQUEST_LINE,
    PARSE_HEADERS,
    PARSE_BODY_CONTENT_LENGTH,
    PARSE_BODY_CHUNKED,
    PARSE_COMPLETE,
    PARSE_ERROR
} ParseState;
```

### Connection
```c
#define CONN_BUF_SIZE  16384   // 16KB read buffer per connection
#define CONN_MAX       4096    // max simultaneous connections

typedef struct {
    int         fd;
    ParseState  parse_state;

    char        buf[CONN_BUF_SIZE];
    size_t      buf_start;     // start of unconsumed data
    size_t      buf_end;       // end of buffered data

    Request     req;
    Response    res;

    // Body accumulation
    char       *body_buf;
    size_t      body_capacity;
    size_t      body_received;
    size_t      body_expected;  // from Content-Length

    // Chunked state
    int         chunk_in_size;  // parsing chunk size line
    size_t      chunk_remaining;

    // Keep-alive
    uint64_t    last_active_ms;
    int         keep_alive;     // 1 = keep alive, 0 = close after response

    // TLS (NULL if plain HTTP)
    void       *tls;            // SSL* when TLS enabled

    // Linked list for free pool
    struct Conn *next_free;
} Conn;
```

### Route
```c
typedef void (*Handler)(Request *req, Response *res);

typedef struct {
    HttpMethod  method;
    char        pattern[256];       // e.g. "/users/:id/profile"
    char       *segments[32];       // split on /
    int         segment_count;
    int         is_param[32];       // 1 if segment starts with :
    Handler     handler;
} Route;
```

### Middleware
```c
typedef int (*Middleware)(Request *req, Response *res);
// return 0 = continue chain, 1 = stop (response already sent)
```

### Server
```c
typedef struct {
    int        fd;              // listening socket fd
    int        epoll_fd;
    int        port;
    Route      routes[256];
    int        route_count;
    Middleware middlewares[16];
    int        middleware_count;
    Handler    not_found_handler;
    Handler    method_not_allowed_handler;
    int        keep_alive_timeout_sec;
    int        tls_enabled;
    void      *ssl_ctx;         // SSL_CTX* when TLS enabled
    Conn       conn_pool[CONN_MAX];
    Conn      *free_list;
    int        running;
} HttpServer;
```

---

## 5. Phase 1 — TCP Foundation

**Goal:** Accept one connection, send a hardcoded response, close. Simplest possible working server. Validate the TCP layer before touching HTTP.

### Steps

**Step 1.1 — Create and bind socket**
```c
int fd = socket(AF_INET, SOCK_STREAM, 0);

// Critical: allow immediate reuse of port after restart
int opt = 1;
setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));

struct sockaddr_in addr = {
    .sin_family      = AF_INET,
    .sin_port        = htons(port),
    .sin_addr.s_addr = INADDR_ANY
};
bind(fd, (struct sockaddr *)&addr, sizeof(addr));
listen(fd, SOMAXCONN);
```

**Step 1.2 — Accept loop (blocking, single connection)**
```c
while (1) {
    struct sockaddr_in client_addr;
    socklen_t client_len = sizeof(client_addr);
    int client_fd = accept(fd, (struct sockaddr *)&client_addr, &client_len);
    if (client_fd < 0) {
        if (errno == EINTR) continue;   // signal interrupted accept, retry
        perror("accept");
        continue;
    }
    handle_connection(client_fd);
    close(client_fd);
}
```

**Step 1.3 — Set socket to non-blocking**
```c
static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
```
Call this on `client_fd` immediately after `accept`. This is required before adding to epoll.

**Step 1.4 — TCP_NODELAY**
```c
int nodelay = 1;
setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
```
Disables Nagle's algorithm. Critical for low-latency response sending.

**Step 1.5 — Validate**
At this point, a hardcoded handler that writes `HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello` should work when hit with `curl http://localhost:8080`. Test this before proceeding.

---

## 6. Phase 2 — HTTP/1.1 Parser

This is the most critical phase. Everything else depends on it being correct.

### Why a state machine is mandatory

TCP is a stream protocol. `recv()` can return:
- The entire HTTP request in one call (common in testing)
- The first line and nothing else
- Half a header line
- Multiple pipelined requests in one buffer

The parser must handle all of these without bugs. A state machine is the only way to do this correctly.

### Parser state machine

```
PARSE_REQUEST_LINE
    → read bytes until \r\n
    → extract METHOD, path+query, version
    → transition to PARSE_HEADERS

PARSE_HEADERS
    → read bytes until \r\n\r\n
    → for each \r\n: extract one header (key: value)
    → on \r\n\r\n (empty line): end of headers
    → check Content-Length header
    → check Transfer-Encoding: chunked
    → if body expected → PARSE_BODY_CONTENT_LENGTH or PARSE_BODY_CHUNKED
    → else → PARSE_COMPLETE

PARSE_BODY_CONTENT_LENGTH
    → read exactly Content-Length bytes
    → transition to PARSE_COMPLETE

PARSE_BODY_CHUNKED
    → read chunk size (hex) + \r\n
    → read chunk data
    → repeat until 0-size terminal chunk
    → transition to PARSE_COMPLETE

PARSE_COMPLETE
    → dispatch to router

PARSE_ERROR
    → send 400 Bad Request, close connection
```

### Request line parsing

```c
// Input: "GET /path?query=1 HTTP/1.1\r\n"
// Must handle: any method, any path, version check

static int parse_request_line(Conn *c, char *line, size_t len) {
    // Find first space → method
    char *p = memchr(line, ' ', len);
    if (!p) return -1;

    // Parse method
    size_t method_len = p - line;
    if (strncmp(line, "GET",     method_len) == 0) c->req.method = HTTP_GET;
    else if (strncmp(line, "POST",   method_len) == 0) c->req.method = HTTP_POST;
    else if (strncmp(line, "PUT",    method_len) == 0) c->req.method = HTTP_PUT;
    else if (strncmp(line, "DELETE", method_len) == 0) c->req.method = HTTP_DELETE;
    else if (strncmp(line, "PATCH",  method_len) == 0) c->req.method = HTTP_PATCH;
    else if (strncmp(line, "HEAD",   method_len) == 0) c->req.method = HTTP_HEAD;
    else if (strncmp(line, "OPTIONS",method_len) == 0) c->req.method = HTTP_OPTIONS;
    else c->req.method = HTTP_UNKNOWN;

    p++; // skip space

    // Find second space → path
    char *path_start = p;
    char *q = memchr(p, ' ', len - (p - line));
    if (!q) return -1;

    // Split path and query on '?'
    char *qmark = memchr(path_start, '?', q - path_start);
    if (qmark) {
        *qmark = '\0';
        c->req.path  = path_start;
        c->req.query = qmark + 1;
        *q = '\0';
    } else {
        *q = '\0';
        c->req.path  = path_start;
        c->req.query = NULL;
    }

    // Version
    q++;
    // Strip trailing \r\n
    size_t vlen = len - (q - line);
    while (vlen > 0 && (q[vlen-1] == '\r' || q[vlen-1] == '\n')) vlen--;
    q[vlen] = '\0';
    c->req.version = q;

    return 0;
}
```

### Header parsing

```c
// Input: "Content-Type: application/json\r\n"
// Rules:
//   - header name is case-insensitive
//   - optional whitespace after colon
//   - trailing whitespace in value must be stripped

static int parse_header_line(Conn *c, char *line, size_t len) {
    if (c->req.header_count >= MAX_HEADERS) return -1;

    char *colon = memchr(line, ':', len);
    if (!colon) return -1;

    Header *h = &c->req.headers[c->req.header_count++];

    h->name     = line;
    h->name_len = colon - line;

    // skip colon and optional whitespace
    char *val = colon + 1;
    while (*val == ' ' || *val == '\t') val++;

    // strip trailing \r\n and whitespace
    size_t vlen = len - (val - line);
    while (vlen > 0 && (val[vlen-1] == '\r' || val[vlen-1] == '\n'
                     || val[vlen-1] == ' '  || val[vlen-1] == '\t')) vlen--;

    h->value     = val;
    h->value_len = vlen;

    return 0;
}
```

### The main feed function — core of the parser

```c
// Called every time new bytes arrive on a connection.
// buf: newly received bytes
// len: how many bytes
// Returns: PARSE_COMPLETE, PARSE_ERROR, or current state (more data needed)

ParseState http_feed(Conn *c, const char *buf, size_t len) {
    // Append to connection's internal buffer
    // (handle buffer overflow → 413 Request Too Large)

    while (c->parse_state != PARSE_COMPLETE &&
           c->parse_state != PARSE_ERROR) {

        switch (c->parse_state) {
        case PARSE_REQUEST_LINE: {
            char *crlf = find_crlf(c->buf + c->buf_start,
                                   c->buf_end - c->buf_start);
            if (!crlf) return c->parse_state; // need more data
            if (parse_request_line(c, c->buf + c->buf_start,
                                   crlf - (c->buf + c->buf_start)) < 0) {
                c->parse_state = PARSE_ERROR;
                break;
            }
            c->buf_start = (crlf + 2) - c->buf;
            c->parse_state = PARSE_HEADERS;
            break;
        }

        case PARSE_HEADERS: {
            // Look for \r\n\r\n (end of headers)
            char *end = find_header_end(c->buf + c->buf_start,
                                        c->buf_end - c->buf_start);
            if (!end) return c->parse_state; // need more data

            // Parse line by line up to end
            char *line = c->buf + c->buf_start;
            while (line < end) {
                char *crlf = find_crlf(line, end - line);
                if (!crlf) break;
                if (crlf == line) break; // empty line = end of headers
                parse_header_line(c, line, crlf - line);
                line = crlf + 2;
            }

            // Determine body expectation
            const char *cl = req_header(&c->req, "content-length");
            const char *te = req_header(&c->req, "transfer-encoding");

            c->buf_start = (end + 4) - c->buf; // skip past \r\n\r\n

            if (te && strcasestr(te, "chunked")) {
                c->parse_state = PARSE_BODY_CHUNKED;
            } else if (cl) {
                c->body_expected = (size_t)atoll(cl);
                if (c->body_expected == 0) {
                    c->parse_state = PARSE_COMPLETE;
                } else {
                    c->parse_state = PARSE_BODY_CONTENT_LENGTH;
                }
            } else {
                c->parse_state = PARSE_COMPLETE;
            }
            break;
        }

        case PARSE_BODY_CONTENT_LENGTH: {
            size_t available = c->buf_end - c->buf_start;
            size_t needed    = c->body_expected - c->body_received;
            size_t to_copy   = available < needed ? available : needed;

            body_append(c, c->buf + c->buf_start, to_copy);
            c->buf_start    += to_copy;
            c->body_received += to_copy;

            if (c->body_received >= c->body_expected) {
                c->req.body     = c->body_buf;
                c->req.body_len = c->body_received;
                c->parse_state  = PARSE_COMPLETE;
            }
            return c->parse_state;
        }

        case PARSE_BODY_CHUNKED:
            return parse_chunked(c);

        default:
            return c->parse_state;
        }
    }
    return c->parse_state;
}
```

### Helper: find \r\n\r\n

```c
static char *find_header_end(const char *buf, size_t len) {
    // Search for \r\n\r\n
    for (size_t i = 0; i + 3 < len; i++) {
        if (buf[i]   == '\r' && buf[i+1] == '\n' &&
            buf[i+2] == '\r' && buf[i+3] == '\n') {
            return (char *)buf + i;
        }
    }
    return NULL;
}
```

### Chunked body parsing

```c
// Chunk format:
//   <hex-size>\r\n
//   <data>\r\n
//   ...
//   0\r\n
//   \r\n   (terminal)

static ParseState parse_chunked(Conn *c) {
    while (1) {
        if (c->chunk_in_size) {
            // Reading chunk size line
            char *crlf = find_crlf(c->buf + c->buf_start,
                                   c->buf_end - c->buf_start);
            if (!crlf) return PARSE_BODY_CHUNKED;

            char size_str[32] = {0};
            size_t size_len = crlf - (c->buf + c->buf_start);
            if (size_len >= sizeof(size_str)) return PARSE_ERROR;
            memcpy(size_str, c->buf + c->buf_start, size_len);

            c->chunk_remaining = (size_t)strtoul(size_str, NULL, 16);
            c->buf_start = (crlf + 2) - c->buf;
            c->chunk_in_size = 0;

            if (c->chunk_remaining == 0) {
                // Terminal chunk
                c->req.body     = c->body_buf;
                c->req.body_len = c->body_received;
                return (c->parse_state = PARSE_COMPLETE);
            }
        } else {
            // Reading chunk data
            size_t available = c->buf_end - c->buf_start;
            if (available == 0) return PARSE_BODY_CHUNKED;

            size_t to_copy = available < c->chunk_remaining
                           ? available : c->chunk_remaining;
            body_append(c, c->buf + c->buf_start, to_copy);
            c->buf_start       += to_copy;
            c->chunk_remaining -= to_copy;

            if (c->chunk_remaining == 0) {
                // Skip trailing \r\n after chunk data
                if (c->buf_end - c->buf_start >= 2) {
                    c->buf_start += 2;
                }
                c->chunk_in_size = 1; // expect next chunk size
            }
        }
    }
}
```

---

## 7. Phase 3 — epoll + Multi-Connection

**Goal:** Handle many concurrent connections without threads. One thread, non-blocking I/O, epoll event loop.

### Why epoll over select/poll
- `select` has a hard FD_SETSIZE limit (1024 on most systems)
- `poll` is O(n) in number of fds
- `epoll` is O(1) for event dispatch, scales to tens of thousands of connections

### epoll setup

```c
int epoll_fd = epoll_create1(EPOLL_CLOEXEC);

// Add listening socket to epoll
struct epoll_event ev = {
    .events  = EPOLLIN,
    .data.fd = server_fd
};
epoll_ctl(epoll_fd, EPOLL_CTL_ADD, server_fd, &ev);
```

### Main event loop

```c
#define MAX_EVENTS 256

void event_loop(HttpServer *s) {
    struct epoll_event events[MAX_EVENTS];

    while (s->running) {
        int timeout_ms = 1000; // wake up every 1s to check keep-alive timeouts
        int n = epoll_wait(s->epoll_fd, events, MAX_EVENTS, timeout_ms);

        if (n < 0) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            break;
        }

        // Check keep-alive timeouts on every wakeup
        check_timeouts(s);

        for (int i = 0; i < n; i++) {
            if (events[i].data.fd == s->fd) {
                // New connection(s) on listening socket
                accept_connections(s);
            } else {
                Conn *c = events[i].data.ptr;
                if (events[i].events & (EPOLLERR | EPOLLHUP)) {
                    close_conn(s, c);
                    continue;
                }
                if (events[i].events & EPOLLIN) {
                    on_readable(s, c);
                }
                if (events[i].events & EPOLLOUT) {
                    on_writable(s, c);
                }
            }
        }
    }
}
```

### Accepting new connections (drain the accept queue)

```c
static void accept_connections(HttpServer *s) {
    // In a loop — there may be multiple pending connections
    while (1) {
        struct sockaddr_in addr;
        socklen_t addr_len = sizeof(addr);
        int fd = accept4(s->fd, (struct sockaddr *)&addr, &addr_len,
                         SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break; // no more
            if (errno == EINTR) continue;
            perror("accept4");
            break;
        }

        // Set TCP_NODELAY
        int nodelay = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        Conn *c = conn_alloc(s);
        if (!c) {
            // Connection pool exhausted — reject gracefully
            const char *msg = "HTTP/1.1 503 Service Unavailable\r\n"
                              "Content-Length: 0\r\n\r\n";
            write(fd, msg, strlen(msg));
            close(fd);
            continue;
        }

        conn_init(c, fd);

        struct epoll_event ev = {
            .events   = EPOLLIN | EPOLLET, // edge-triggered
            .data.ptr = c
        };
        epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, fd, &ev);
    }
}
```

### Edge-triggered vs Level-triggered
Use `EPOLLET` (edge-triggered). This means epoll only notifies when state *changes* (new data arrives), not repeatedly while data is available. This forces correct code: you must `recv()` in a loop until `EAGAIN`, not just once per event.

### on_readable — core read loop

```c
static void on_readable(HttpServer *s, Conn *c) {
    while (1) {
        // How much space is left in the buffer?
        size_t space = CONN_BUF_SIZE - c->buf_end;
        if (space == 0) {
            // Buffer full — request too large
            send_error(c, 413, "Request Entity Too Large");
            close_conn(s, c);
            return;
        }

        ssize_t n = recv(c->fd, c->buf + c->buf_end, space, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break; // read all available
            close_conn(s, c);
            return;
        }
        if (n == 0) {
            // Client closed connection
            close_conn(s, c);
            return;
        }

        c->buf_end       += n;
        c->last_active_ms = now_ms();

        ParseState state = http_feed(c, NULL, 0); // feed from internal buffer

        if (state == PARSE_COMPLETE) {
            dispatch(s, c);
            // After response: either reset for keep-alive or close
            if (c->keep_alive) {
                conn_reset(c);  // clear request state, keep fd open
            } else {
                close_conn(s, c);
                return;
            }
        } else if (state == PARSE_ERROR) {
            send_error(c, 400, "Bad Request");
            close_conn(s, c);
            return;
        }
    }
}
```

### Connection pool (avoid malloc per connection)

Pre-allocate all `Conn` structs at server startup. Use a free list.

```c
static void init_conn_pool(HttpServer *s) {
    s->free_list = &s->conn_pool[0];
    for (int i = 0; i < CONN_MAX - 1; i++) {
        s->conn_pool[i].next_free = (struct Conn *)&s->conn_pool[i+1];
    }
    s->conn_pool[CONN_MAX-1].next_free = NULL;
}

static Conn *conn_alloc(HttpServer *s) {
    if (!s->free_list) return NULL;
    Conn *c = s->free_list;
    s->free_list = (Conn *)c->next_free;
    memset(c, 0, sizeof(Conn));
    return c;
}

static void conn_free(HttpServer *s, Conn *c) {
    c->next_free = (struct Conn *)s->free_list;
    s->free_list = c;
}
```

---

## 8. Phase 4 — Router

### Route registration

```c
void http_route(HttpServer *s, HttpMethod method,
                const char *pattern, Handler handler) {
    assert(s->route_count < 256);
    Route *r = &s->routes[s->route_count++];
    r->method  = method;
    r->handler = handler;
    strncpy(r->pattern, pattern, sizeof(r->pattern) - 1);

    // Pre-split pattern into segments
    // "/users/:id/posts" → ["users", ":id", "posts"]
    route_compile(r);
}
```

### Route compilation

```c
static void route_compile(Route *r) {
    char tmp[256];
    strncpy(tmp, r->pattern, sizeof(tmp) - 1);
    char *seg = strtok(tmp, "/");
    while (seg && r->segment_count < 32) {
        r->segments[r->segment_count]  = strdup(seg);
        r->is_param[r->segment_count]  = (seg[0] == ':');
        r->segment_count++;
        seg = strtok(NULL, "/");
    }
}
```

### Route matching

```c
static Route *route_match(HttpServer *s, Request *req) {
    // Split request path into segments
    char path_copy[256];
    strncpy(path_copy, req->path, sizeof(path_copy) - 1);

    char *req_segs[32];
    int   req_seg_count = 0;
    char *seg = strtok(path_copy, "/");
    while (seg && req_seg_count < 32) {
        req_segs[req_seg_count++] = seg;
        seg = strtok(NULL, "/");
    }

    for (int i = 0; i < s->route_count; i++) {
        Route *r = &s->routes[i];
        if (r->method != req->method) continue;
        if (r->segment_count != req_seg_count) {
            // Check wildcard
            if (r->segment_count > 0 &&
                strcmp(r->segments[r->segment_count-1], "*") == 0) {
                if (req_seg_count < r->segment_count - 1) continue;
            } else {
                continue;
            }
        }

        int match = 1;
        req->param_count = 0;

        for (int j = 0; j < r->segment_count; j++) {
            if (strcmp(r->segments[j], "*") == 0) break;
            if (r->is_param[j]) {
                // Capture param
                req->param_names[req->param_count] = r->segments[j] + 1; // skip :
                req->params[req->param_count]       = req_segs[j];
                req->param_count++;
            } else {
                if (strcmp(r->segments[j], req_segs[j]) != 0) {
                    match = 0;
                    break;
                }
            }
        }
        if (match) return r;
    }
    return NULL;
}
```

### Dispatch

```c
static void dispatch(HttpServer *s, Conn *c) {
    Request  *req = &c->req;
    Response *res = &c->res;

    // Run middleware chain
    for (int i = 0; i < s->middleware_count; i++) {
        if (s->middlewares[i](req, res) != 0) return;
    }

    // Find matching route
    Route *r = route_match(s, req);
    if (!r) {
        // Check if path exists with different method → 405
        if (path_exists_other_method(s, req)) {
            if (s->method_not_allowed_handler) {
                s->method_not_allowed_handler(req, res);
            } else {
                send_error(c, 405, "Method Not Allowed");
            }
        } else {
            if (s->not_found_handler) {
                s->not_found_handler(req, res);
            } else {
                send_error(c, 404, "Not Found");
            }
        }
        return;
    }

    r->handler(req, res);
}
```

---

## 9. Phase 5 — Response Helpers

### Writing response to fd

```c
// Build HTTP response and write to connection fd
static void send_response(Conn *c, Response *res) {
    char header_buf[8192];
    int  hlen = 0;

    // Status line
    hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen,
                     "HTTP/1.1 %d %s\r\n",
                     res->status, status_text(res->status));

    // Date header (required by HTTP/1.1 spec)
    char date_str[64];
    http_date(date_str, sizeof(date_str));
    hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen,
                     "Date: %s\r\n", date_str);

    // Server header
    hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen,
                     "Server: http1.c\r\n");

    // Content-Length (if body present and not streaming)
    if (res->body && res->body_len > 0) {
        hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen,
                         "Content-Length: %zu\r\n", res->body_len);
    }

    // Keep-Alive or Connection: close
    if (c->keep_alive) {
        hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen,
                         "Connection: keep-alive\r\n");
    } else {
        hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen,
                         "Connection: close\r\n");
    }

    // User-set headers
    for (int i = 0; i < res->header_count; i++) {
        hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen,
                         "%.*s: %.*s\r\n",
                         (int)res->headers[i].name_len,  res->headers[i].name,
                         (int)res->headers[i].value_len, res->headers[i].value);
    }

    // End of headers
    hlen += snprintf(header_buf + hlen, sizeof(header_buf) - hlen, "\r\n");

    // Write headers
    write_all(c->fd, header_buf, hlen);

    // Write body (skip for HEAD requests)
    if (res->body && res->body_len > 0 && c->req.method != HTTP_HEAD) {
        write_all(c->fd, res->body, res->body_len);
    }
}
```

### write_all — handle partial writes

```c
// write() can write fewer bytes than requested. Loop until done.
static int write_all(int fd, const char *buf, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, buf + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        written += n;
    }
    return 0;
}
```

### Public response API

```c
// Send raw body with content type
void res_send(Response *res, int status, const char *content_type,
              const char *body, size_t len);

// Send JSON string
void res_json(Response *res, int status, const char *json);

// Send formatted string (like printf)
void res_printf(Response *res, int status, const char *content_type,
                const char *fmt, ...);

// Send a file (uses sendfile() on Linux)
void res_file(Response *res, const char *filepath);

// Send HTML string
void res_html(Response *res, int status, const char *html);

// Set a response header
void res_set_header(Response *res, const char *name, const char *value);

// Set a cookie
void res_set_cookie(Response *res, const char *name, const char *value,
                    int max_age, const char *path, int http_only, int secure);

// Redirect
void res_redirect(Response *res, int status, const char *location);

// 204 No Content
void res_no_content(Response *res);
```

### Request query/header access API

```c
// Get query parameter value or NULL
const char *req_query(Request *req, const char *key);

// Get header value (case-insensitive) or NULL
const char *req_header(Request *req, const char *name);

// Get route parameter (e.g. :id) or NULL
const char *req_param(Request *req, const char *name);

// Get cookie value or NULL
const char *req_cookie(Request *req, const char *name);

// Parse body as URL-encoded form → access via req_form_field()
int req_parse_form(Request *req);
const char *req_form_field(Request *req, const char *name);

// Parse body as JSON — returns raw JSON string (user parses)
const char *req_body_json(Request *req);
```

---

## 10. Phase 6 — Keep-Alive + Timeouts

### Determining keep-alive

HTTP/1.1 defaults to keep-alive. HTTP/1.0 defaults to close.

```c
static void set_keep_alive(Conn *c) {
    const char *conn = req_header(&c->req, "connection");
    if (conn) {
        if (strcasestr(conn, "close"))      { c->keep_alive = 0; return; }
        if (strcasestr(conn, "keep-alive")) { c->keep_alive = 1; return; }
    }
    // HTTP/1.1 default: keep-alive
    c->keep_alive = (strncmp(c->req.version, "HTTP/1.1", 8) == 0);
}
```

### Timeout check (called every 1 second from event loop)

```c
#define KEEP_ALIVE_TIMEOUT_MS 30000  // 30 seconds default

static void check_timeouts(HttpServer *s) {
    uint64_t now = now_ms();
    for (int i = 0; i < CONN_MAX; i++) {
        Conn *c = &s->conn_pool[i];
        if (c->fd <= 0) continue;
        if (now - c->last_active_ms > s->keep_alive_timeout_ms) {
            close_conn(s, c);
        }
    }
}
```

### Timestamp helper

```c
static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
```

### conn_reset — reuse connection for next request

```c
static void conn_reset(Conn *c) {
    // Free body buffer if dynamically allocated
    if (c->body_buf) {
        free(c->body_buf);
        c->body_buf = NULL;
    }

    // Reset parse state
    c->parse_state   = PARSE_REQUEST_LINE;
    c->buf_start     = 0;
    c->buf_end       = 0;
    c->body_received = 0;
    c->body_expected = 0;
    c->chunk_in_size = 1;

    // Reset request/response structs
    memset(&c->req, 0, sizeof(Request));
    memset(&c->res, 0, sizeof(Response));
    c->req._conn = c;
    c->res._conn = c;

    // Update last active time
    c->last_active_ms = now_ms();
}
```

---

## 11. Phase 7 — Chunked Transfer-Encoding

### Sending chunked responses (for streaming)

When response size is unknown in advance (e.g. streaming, SSE), use chunked encoding.

```c
void res_chunk_start(Response *res) {
    res_set_header(res, "Transfer-Encoding", "chunked");
    // Send headers immediately, no Content-Length
    send_headers_only(res);
}

void res_chunk_write(Response *res, const char *data, size_t len) {
    Conn *c = (Conn *)res->_conn;
    // Write chunk size in hex + \r\n
    char size_line[32];
    int slen = snprintf(size_line, sizeof(size_line), "%zx\r\n", len);
    write_all(c->fd, size_line, slen);
    write_all(c->fd, data, len);
    write_all(c->fd, "\r\n", 2);
}

void res_chunk_end(Response *res) {
    Conn *c = (Conn *)res->_conn;
    write_all(c->fd, "0\r\n\r\n", 5); // terminal chunk
}
```

### Server-Sent Events (SSE)

SSE is chunked responses with a specific content-type. Easy to add on top:

```c
void res_sse_start(Response *res) {
    res_set_header(res, "Content-Type", "text/event-stream");
    res_set_header(res, "Cache-Control", "no-cache");
    res_set_header(res, "X-Accel-Buffering", "no");
    res_chunk_start(res);
}

void res_sse_event(Response *res, const char *event,
                   const char *data, const char *id) {
    char buf[4096];
    int  len = 0;
    if (id)    len += snprintf(buf+len, sizeof(buf)-len, "id: %s\n", id);
    if (event) len += snprintf(buf+len, sizeof(buf)-len, "event: %s\n", event);
    len += snprintf(buf+len, sizeof(buf)-len, "data: %s\n\n", data);
    res_chunk_write(res, buf, len);
}
```

---

## 12. Phase 8 — File Serving

### res_file implementation

```c
void res_file(Response *res, const char *filepath) {
    Conn *c = (Conn *)res->_conn;

    int file_fd = open(filepath, O_RDONLY);
    if (file_fd < 0) {
        send_error(c, 404, "Not Found");
        return;
    }

    struct stat st;
    fstat(file_fd, &st);

    // Security: reject if not a regular file
    if (!S_ISREG(st.st_mode)) {
        close(file_fd);
        send_error(c, 403, "Forbidden");
        return;
    }

    off_t file_size = st.st_size;
    const char *mime = mime_type(filepath);

    // ETag (hash of mtime + size)
    char etag[64];
    snprintf(etag, sizeof(etag), "\"%lx-%lx\"",
             (unsigned long)st.st_mtime, (unsigned long)file_size);

    // Check If-None-Match
    const char *inm = req_header(&c->req, "if-none-match");
    if (inm && strcmp(inm, etag) == 0) {
        send_not_modified(c);
        close(file_fd);
        return;
    }

    // Range request support
    const char *range_hdr = req_header(&c->req, "range");
    off_t range_start = 0, range_end = file_size - 1;
    int is_range = 0;

    if (range_hdr && strncmp(range_hdr, "bytes=", 6) == 0) {
        parse_range(range_hdr + 6, file_size, &range_start, &range_end);
        is_range = 1;
    }

    off_t send_len = range_end - range_start + 1;

    // Build and send headers
    char headers[2048];
    int  hlen = 0;
    hlen += snprintf(headers+hlen, sizeof(headers)-hlen,
                     "HTTP/1.1 %d %s\r\n",
                     is_range ? 206 : 200,
                     is_range ? "Partial Content" : "OK");
    hlen += snprintf(headers+hlen, sizeof(headers)-hlen,
                     "Content-Type: %s\r\n", mime);
    hlen += snprintf(headers+hlen, sizeof(headers)-hlen,
                     "Content-Length: %lld\r\n", (long long)send_len);
    hlen += snprintf(headers+hlen, sizeof(headers)-hlen,
                     "ETag: %s\r\n", etag);
    if (is_range) {
        hlen += snprintf(headers+hlen, sizeof(headers)-hlen,
                         "Content-Range: bytes %lld-%lld/%lld\r\n",
                         (long long)range_start, (long long)range_end,
                         (long long)file_size);
    }
    hlen += snprintf(headers+hlen, sizeof(headers)-hlen,
                     "Accept-Ranges: bytes\r\n\r\n");
    write_all(c->fd, headers, hlen);

    // Send file body using sendfile (zero-copy, Linux)
    if (c->req.method != HTTP_HEAD) {
        off_t offset = range_start;
        sendfile(c->fd, file_fd, &offset, send_len);
    }

    close(file_fd);
}
```

### MIME type table

```c
static const char *mime_type(const char *path) {
    const char *ext = strrchr(path, '.');
    if (!ext) return "application/octet-stream";
    ext++;
    if (strcasecmp(ext, "html") == 0 || strcasecmp(ext, "htm") == 0)
        return "text/html; charset=utf-8";
    if (strcasecmp(ext, "css")  == 0) return "text/css";
    if (strcasecmp(ext, "js")   == 0) return "application/javascript";
    if (strcasecmp(ext, "json") == 0) return "application/json";
    if (strcasecmp(ext, "png")  == 0) return "image/png";
    if (strcasecmp(ext, "jpg")  == 0 || strcasecmp(ext, "jpeg") == 0)
        return "image/jpeg";
    if (strcasecmp(ext, "gif")  == 0) return "image/gif";
    if (strcasecmp(ext, "svg")  == 0) return "image/svg+xml";
    if (strcasecmp(ext, "ico")  == 0) return "image/x-icon";
    if (strcasecmp(ext, "pdf")  == 0) return "application/pdf";
    if (strcasecmp(ext, "txt")  == 0) return "text/plain; charset=utf-8";
    if (strcasecmp(ext, "xml")  == 0) return "application/xml";
    if (strcasecmp(ext, "wasm") == 0) return "application/wasm";
    if (strcasecmp(ext, "mp4")  == 0) return "video/mp4";
    if (strcasecmp(ext, "webm") == 0) return "video/webm";
    if (strcasecmp(ext, "mp3")  == 0) return "audio/mpeg";
    return "application/octet-stream";
}
```

### Path traversal prevention (critical security)

```c
static int is_safe_path(const char *root, const char *requested) {
    char resolved[PATH_MAX];
    char full[PATH_MAX];

    snprintf(full, sizeof(full), "%s/%s", root, requested);

    // realpath resolves .., symlinks, etc.
    if (!realpath(full, resolved)) return 0;

    // Ensure resolved path starts with root
    size_t root_len = strlen(root);
    return strncmp(resolved, root, root_len) == 0;
}
```

---

## 13. Phase 9 — TLS via OpenSSL

### Why OpenSSL and not custom TLS
TLS is a 400-page spec with dozens of cipher suites, certificate chain validation, and SNI. OpenSSL is the right choice. Adding a thin wrapper keeps `http1.c` practical without being reckless.

### Compile-time opt-in

```c
#ifdef HTTP1_TLS
#include <openssl/ssl.h>
#include <openssl/err.h>
#endif
```

### TLS setup

```c
#ifdef HTTP1_TLS
void http_tls(HttpServer *s, const char *cert_file, const char *key_file) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());

    // Require TLS 1.2 minimum
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);

    // Load certificate and private key
    if (SSL_CTX_use_certificate_chain_file(ctx, cert_file) != 1) {
        ERR_print_errors_fp(stderr);
        exit(1);
    }
    if (SSL_CTX_use_PrivateKey_file(ctx, key_file, SSL_FILETYPE_PEM) != 1) {
        ERR_print_errors_fp(stderr);
        exit(1);
    }

    // Prefer server cipher order
    SSL_CTX_set_options(ctx, SSL_OP_CIPHER_SERVER_PREFERENCE);

    // Set strong cipher list
    SSL_CTX_set_cipher_list(ctx,
        "ECDHE-ECDSA-AES128-GCM-SHA256:"
        "ECDHE-RSA-AES128-GCM-SHA256:"
        "ECDHE-ECDSA-AES256-GCM-SHA384:"
        "ECDHE-RSA-AES256-GCM-SHA384");

    s->ssl_ctx    = ctx;
    s->tls_enabled = 1;
}
#endif
```

### TLS handshake on new connection

```c
#ifdef HTTP1_TLS
static int tls_accept(HttpServer *s, Conn *c) {
    SSL *ssl = SSL_new((SSL_CTX *)s->ssl_ctx);
    SSL_set_fd(ssl, c->fd);
    SSL_set_accept_state(ssl);
    c->tls = ssl;

    int ret = SSL_accept(ssl);
    if (ret != 1) {
        int err = SSL_get_error(ssl, ret);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            return 0; // non-blocking, try again later
        }
        return -1; // fatal
    }
    return 1; // success
}
#endif
```

### TLS read/write wrappers

```c
static ssize_t conn_read(Conn *c, char *buf, size_t len) {
#ifdef HTTP1_TLS
    if (c->tls) return SSL_read((SSL *)c->tls, buf, len);
#endif
    return recv(c->fd, buf, len, 0);
}

static ssize_t conn_write(Conn *c, const char *buf, size_t len) {
#ifdef HTTP1_TLS
    if (c->tls) return SSL_write((SSL *)c->tls, buf, len);
#endif
    return write(c->fd, buf, len);
}
```

These wrappers replace direct `recv()`/`write()` calls throughout the implementation. TLS is transparent to all other code.

---

## 14. Phase 10 — Test Suite

Every phase needs tests before moving to the next.

### test_parser.c — unit tests for the HTTP parser

```c
// Test 1: Basic GET
void test_basic_get() {
    Conn c = {0};
    conn_init_bare(&c);
    const char *req = "GET /hello HTTP/1.1\r\nHost: localhost\r\n\r\n";
    ParseState s = http_feed_raw(&c, req, strlen(req));
    assert(s == PARSE_COMPLETE);
    assert(c.req.method == HTTP_GET);
    assert(strcmp(c.req.path, "/hello") == 0);
    assert(c.req.query == NULL);
    printf("PASS: test_basic_get\n");
}

// Test 2: POST with body
void test_post_with_body() {
    Conn c = {0};
    conn_init_bare(&c);
    const char *req =
        "POST /submit HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 15\r\n"
        "\r\n"
        "{\"key\":\"value\"}";
    ParseState s = http_feed_raw(&c, req, strlen(req));
    assert(s == PARSE_COMPLETE);
    assert(c.req.method == HTTP_POST);
    assert(c.req.body_len == 15);
    assert(strncmp(c.req.body, "{\"key\":\"value\"}", 15) == 0);
    printf("PASS: test_post_with_body\n");
}

// Test 3: Fragmented delivery (TCP split)
void test_fragmented_request() {
    Conn c = {0};
    conn_init_bare(&c);

    const char *part1 = "GET /path";
    const char *part2 = " HTTP/1.1\r\nHost:";
    const char *part3 = " localhost\r\n\r\n";

    ParseState s;
    s = http_feed_raw(&c, part1, strlen(part1));
    assert(s == PARSE_REQUEST_LINE); // incomplete

    s = http_feed_raw(&c, part2, strlen(part2));
    assert(s == PARSE_HEADERS); // request line done, headers in progress

    s = http_feed_raw(&c, part3, strlen(part3));
    assert(s == PARSE_COMPLETE);
    assert(strcmp(c.req.path, "/path") == 0);
    printf("PASS: test_fragmented_request\n");
}

// Test 4: Chunked body
void test_chunked_body() { ... }

// Test 5: Query string parsing
void test_query_string() { ... }

// Test 6: Malformed request → PARSE_ERROR
void test_malformed() { ... }

// Test 7: Header case insensitivity
void test_header_case() { ... }

// Test 8: Max headers exceeded
void test_max_headers() { ... }

// Test 9: Empty body with Content-Length: 0
void test_zero_content_length() { ... }

// Test 10: Pipelined requests (two requests in one buffer)
void test_pipelined() { ... }
```

### test_router.c

```c
void test_static_route() { ... }
void test_param_route() { ... }
void test_wildcard_route() { ... }
void test_404() { ... }
void test_405() { ... }
void test_method_priority() { ... }
```

### test_integration.c — real socket tests

```c
// Spin up server on random port, send real HTTP requests, validate responses

void test_hello_world() {
    // Start server in thread
    // curl GET /
    // Assert 200, body == "hello"
}

void test_post_echo() {
    // POST /echo with JSON body
    // Assert response echoes body
}

void test_concurrent_connections() {
    // Open 100 connections simultaneously
    // Send requests on all
    // Assert all get correct responses
}

void test_keep_alive_reuse() {
    // Send 10 requests on same connection
    // Assert all succeed
}

void test_large_body() {
    // POST 1MB body
    // Assert received correctly
}
```

### run_tests.sh

```bash
#!/bin/bash
set -e

gcc -o test_parser  test/test_parser.c  http1.c -lpthread && ./test_parser
gcc -o test_router  test/test_router.c  http1.c -lpthread && ./test_router
gcc -o test_response test/test_response.c http1.c -lpthread && ./test_response
gcc -o test_integration test/test_integration.c http1.c -lpthread && ./test_integration

echo "All tests passed."
```

---

## 15. Phase 11 — Benchmarking

### Tool: `wrk`

```bash
# Install wrk
apt install wrk

# Basic throughput test
wrk -t4 -c100 -d10s http://localhost:8080/

# Comparison baseline
python3 -m http.server 8080 &
wrk -t4 -c100 -d10s http://localhost:8080/
```

### Targets

| Metric | Target |
|--------|--------|
| Requests/sec (GET /)          | > 50,000 |
| Latency p99 (GET /)           | < 5ms |
| Max concurrent connections    | 4,096 |
| Memory per idle connection    | < 20KB |
| Zero memory leaks under load  | Valgrind clean |

### Profiling

```bash
# Compile with profiling
gcc -pg -O2 http1.c examples/hello.c -o hello_prof -lpthread

# Run under load
wrk -t4 -c100 -d10s http://localhost:8080/ &
./hello_prof

# Analyze
gprof hello_prof gmon.out | head -40
```

### Memory leak check

```bash
gcc -g -fsanitize=address http1.c examples/hello.c -o hello_asan -lpthread
./hello_asan &
wrk -t2 -c20 -d5s http://localhost:8080/
# ASAN will report leaks on exit
```

---

## 16. Error Handling Strategy

### Golden rules

1. **Every syscall is checked.** `socket()`, `bind()`, `epoll_ctl()`, `recv()`, `write()` — every one. No silent failures.
2. **errno is logged with context**, not just the number.
3. **Partial writes are retried** via `write_all()`.
4. **A bad client never crashes the server.** Malformed input → 400, close connection, continue.
5. **Resource exhaustion is handled gracefully.** Connection pool full → 503, not crash.
6. **No unbounded allocations.** Every buffer has a maximum size. Requests exceeding it → 413.

### Error responses

```c
static const struct { int code; const char *text; } STATUS_TEXTS[] = {
    {200, "OK"}, {201, "Created"}, {204, "No Content"},
    {206, "Partial Content"}, {304, "Not Modified"},
    {400, "Bad Request"}, {401, "Unauthorized"}, {403, "Forbidden"},
    {404, "Not Found"}, {405, "Method Not Allowed"}, {408, "Request Timeout"},
    {413, "Request Entity Too Large"}, {500, "Internal Server Error"},
    {503, "Service Unavailable"}, {0, NULL}
};

static void send_error(Conn *c, int status, const char *message) {
    char buf[512];
    int len = snprintf(buf, sizeof(buf),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%s", status, status_text(status), strlen(message), message);
    write_all(c->fd, buf, len);
    c->keep_alive = 0;
}
```

---

## 17. Memory Management Rules

### Allocations in http1.c

| What | How |
|------|-----|
| Connection structs | Pre-allocated pool, zero malloc at runtime |
| Request/response headers | Point into the connection's read buffer (zero copy) |
| Request body (small, < 16KB) | Also in connection's read buffer |
| Request body (large, > 16KB) | Single `malloc`, freed on conn_reset |
| Response body (from user) | User-owned, not freed by http1.c |
| Route structs | Allocated at startup, never freed (server lifetime) |
| Middleware array | Static, server lifetime |

### Zero-copy header parsing
Headers point directly into `c->buf`. No strdup, no memcpy. Null terminators are placed inline by the parser where needed. This means headers are only valid for the lifetime of the request — the user must not hold pointers past the handler function.

### Body allocation

```c
static void body_append(Conn *c, const char *data, size_t len) {
    if (c->body_received + len > c->body_capacity) {
        size_t new_cap = (c->body_capacity == 0) ? 4096 : c->body_capacity * 2;
        while (new_cap < c->body_received + len) new_cap *= 2;

        // Enforce max body size
        if (new_cap > HTTP1_MAX_BODY_SIZE) {
            // Will trigger 413 in caller
            return;
        }

        c->body_buf = realloc(c->body_buf, new_cap);
        c->body_capacity = new_cap;
    }
    memcpy(c->body_buf + c->body_received, data, len);
}
```

---

## 18. Security Hardening

### Input validation

| Attack | Defense |
|--------|---------|
| Path traversal (`../../../etc/passwd`) | `realpath()` + root prefix check |
| Slowloris (slow headers) | Keep-alive timeout |
| Large body DoS | `HTTP1_MAX_BODY_SIZE` limit → 413 |
| Header injection (CRLF in header values) | Strip `\r\n` from all header values |
| Request smuggling (CL vs TE conflict) | Reject requests with both headers |
| Buffer overflow in URL | Max URL length enforced |
| Null bytes in path | Reject paths containing `\0` |
| HTTP method overflow | Only accept known methods |

### CRLF injection prevention

```c
static int has_crlf(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\r' || s[i] == '\n') return 1;
    }
    return 0;
}

// Called before writing any user-supplied header value
void res_set_header(Response *res, const char *name, const char *value) {
    if (has_crlf(name, strlen(name)) || has_crlf(value, strlen(value))) {
        return; // silently drop invalid header
    }
    // ... add header
}
```

### Request smuggling defense

```c
// Reject if both Content-Length and Transfer-Encoding are present
const char *cl = req_header(&c->req, "content-length");
const char *te = req_header(&c->req, "transfer-encoding");
if (cl && te) {
    send_error(c, 400, "Ambiguous Content-Length and Transfer-Encoding");
    return PARSE_ERROR;
}
```

### Configurable limits

```c
#define HTTP1_MAX_URL_LEN       8192
#define HTTP1_MAX_HEADER_LEN    8192
#define HTTP1_MAX_HEADERS       64
#define HTTP1_MAX_BODY_SIZE     (16 * 1024 * 1024)   // 16MB default
#define HTTP1_MAX_CONNECTIONS   4096
#define HTTP1_KEEP_ALIVE_TIMEOUT_SEC  30
```

All overridable via `#define` before including `http1.h`.

---

## 19. The Public API — Final Form

```c
// ─── Server lifecycle ────────────────────────────────────────────────

HttpServer *http_new(int port);
void        http_tls(HttpServer *s, const char *cert, const char *key);
void        http_serve(HttpServer *s);         // blocks
void        http_stop(HttpServer *s);          // call from signal handler

// ─── Routing ─────────────────────────────────────────────────────────

void http_route(HttpServer *s, HttpMethod method,
                const char *pattern, Handler handler);
void http_use(HttpServer *s, Middleware mw);
void http_not_found(HttpServer *s, Handler h);
void http_method_not_allowed(HttpServer *s, Handler h);

// ─── Request accessors ───────────────────────────────────────────────

const char *req_header(Request *req, const char *name);
const char *req_query(Request *req, const char *key);
const char *req_param(Request *req, const char *name);
const char *req_cookie(Request *req, const char *name);
int         req_parse_form(Request *req);
const char *req_form_field(Request *req, const char *name);

// ─── Response writers ────────────────────────────────────────────────

void res_send(Response *res, int status, const char *ct,
              const char *body, size_t len);
void res_json(Response *res, int status, const char *json);
void res_html(Response *res, int status, const char *html);
void res_printf(Response *res, int status, const char *ct,
                const char *fmt, ...);
void res_file(Response *res, const char *filepath);
void res_redirect(Response *res, int status, const char *location);
void res_no_content(Response *res);
void res_set_header(Response *res, const char *name, const char *value);
void res_set_cookie(Response *res, const char *name, const char *value,
                    int max_age, const char *path,
                    int http_only, int secure);

// ─── Streaming ───────────────────────────────────────────────────────

void res_chunk_start(Response *res);
void res_chunk_write(Response *res, const char *data, size_t len);
void res_chunk_end(Response *res);
void res_sse_start(Response *res);
void res_sse_event(Response *res, const char *event,
                   const char *data, const char *id);
```

---

## 20. Build System

### Makefile

```makefile
CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE
LDFLAGS = -lpthread

# Optional TLS build
TLS_FLAGS = -DHTTP1_TLS -lssl -lcrypto

.PHONY: all clean test bench

all: examples/hello examples/json_api examples/file_server

examples/hello: examples/hello.c http1.c http1.h
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

examples/json_api: examples/json_api.c http1.c http1.h
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

examples/file_server: examples/file_server.c http1.c http1.h
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

examples/tls_example: examples/tls_example.c http1.c http1.h
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(TLS_FLAGS)

test:
	bash test/run_tests.sh

bench:
	bash bench/bench.sh

# Debug build with AddressSanitizer
debug: examples/hello.c http1.c http1.h
	$(CC) -g -fsanitize=address,undefined $(CFLAGS) $^ -o debug_hello $(LDFLAGS)

clean:
	rm -f examples/hello examples/json_api examples/file_server \
	      examples/tls_example debug_hello \
	      test_parser test_router test_response test_integration
```

### Compile flags explained

| Flag | Why |
|------|-----|
| `-Wall -Wextra` | Catch everything |
| `-O2` | Production optimization |
| `-std=c11` | Modern C, `_Generic`, `_Atomic` available |
| `-D_GNU_SOURCE` | Enables `epoll`, `sendfile`, `accept4` |
| `-lpthread` | For the optional threaded mode |
| `-fsanitize=address` | Debug: catch buffer overflows, use-after-free |
| `-fsanitize=undefined` | Debug: catch UB (signed overflow, null deref, etc.) |

---

## 21. Known Edge Cases to Handle

These will bite if you don't explicitly handle them.

| Edge Case | Where It Bites | Fix |
|-----------|----------------|-----|
| `\n` only line endings (no `\r`) | Parser | Accept `\n` alone as line ending |
| Header value with leading whitespace | Header parser | `while (*val == ' ')` skip |
| Absolute URL in request line (`GET http://host/path`) | Request line parser | Strip scheme+host |
| `100 Continue` expect header | Body | Send `100 Continue` before reading body |
| Zero-length chunks before terminal | Chunked parser | Handle gracefully |
| URL percent-encoding (`%20`) | Path/query parsing | Decode before routing |
| Multiple values for same header (`Cookie`) | Header parser | Join with `, ` or store multiple |
| Request with both `GET` and a body | Body handling | Accept but treat body as present |
| `Connection: keep-alive, close` (both) | Keep-alive | `close` wins |
| Very long URL (> 8KB) | Request line | 414 URI Too Long |
| NULL bytes in request | Parser | Reject with 400 |
| Request after timeout | Keep-alive | Parser reset handles this |
| Client sends `\r\n\r\n` with no request line | Parser | 400 |
| SIGPIPE on write to closed socket | All writes | `signal(SIGPIPE, SIG_IGN)` at startup |

### SIGPIPE — easy to miss, devastating

```c
// In http_new() or main():
signal(SIGPIPE, SIG_IGN);
// Without this, writing to a closed connection kills the entire process.
```

---

## 22. Milestone Checklist

Work through these in order. Do not proceed to the next until the current one is solid.

### Milestone 1 — TCP + Hardcoded Response
- [x] Socket creation, bind, listen
- [x] `SO_REUSEADDR` + `SO_REUSEPORT`
- [ ] Single blocking accept loop
- [ ] Send hardcoded HTTP response
- [x] `curl http://localhost:8080/` returns `hello`

### Milestone 2 — Parser (Blocking, Single Connection)
- [x] Request line parsing (method, path, query, version)
- [x] Header parsing (all headers, case-insensitive lookup)
- [x] Content-Length body
- [x] Chunked body
- [x] Fragmented delivery tests pass
- [x] `curl -d '{"x":1}' http://localhost:8080/` shows body received

### Milestone 3 — epoll + Multi-Connection
- [x] epoll setup, edge-triggered
- [x] Connection pool (pre-allocated)
- [x] Non-blocking accept loop
- [x] on_readable with EAGAIN loop
- [x] 100 concurrent connections work
- [x] No fd leaks under connection churn

### Milestone 4 — Router
- [x] Static routes
- [x] `:param` dynamic routes
- [x] Wildcard `*` routes
- [x] 404 on no match
- [x] 405 on method mismatch
- [x] Middleware chain

### Milestone 5 — Response Helpers
- [x] `res_json`, `res_html`, `res_send`, `res_printf`
- [x] `res_set_header` with CRLF injection prevention
- [x] `res_redirect`
- [x] `res_set_cookie`
- [x] `res_no_content`
- [x] Date header in all responses
- [x] HEAD method (headers only, no body)

### Milestone 6 — Keep-Alive
- [x] HTTP/1.1 defaults to keep-alive
- [x] HTTP/1.0 defaults to close
- [x] `Connection: close` header honored
- [x] `conn_reset()` clears state cleanly
- [x] Timeout closes idle connections
- [x] 10 sequential requests on one connection work

### Milestone 7 — Chunked Responses + SSE
- [x] `res_chunk_start/write/end`
- [x] SSE helpers
- [ ] Browser can consume SSE stream

### Milestone 8 — File Serving
- [x] `res_file()` serves static files
- [x] MIME type detection
- [x] ETag + 304 Not Modified
- [x] Range requests + 206 Partial Content
- [x] Path traversal rejected
- [x] `sendfile()` used for zero-copy

### Milestone 9 — TLS
- [x] OpenSSL setup with modern cipher suites
- [x] TLS 1.2 minimum enforced
- [x] Certificate + key loading
- [x] Non-blocking SSL handshake
- [x] `conn_read/conn_write` wrappers
- [x] `curl https://localhost:8443/` works

### Milestone 10 — Tests + Hardening
- [x] All parser unit tests pass
- [x] All router tests pass
- [x] Integration tests pass (real sockets)
- [x] AddressSanitizer: zero errors under load
- [x] UBSanitizer: zero errors
- [x] Valgrind: zero leaks
- [x] SIGPIPE handled
- [ ] All edge cases from section 21 tested
- [ ] wrk benchmark: > 50k req/s on GET /

### Milestone 11 — Examples + README
- [x] `hello.c` compiles and runs in one command
- [x] `json_api.c` shows real REST API pattern
- [x] `file_server.c` serves a directory
- [x] `tls_example.c` shows HTTPS
- [x] README has quickstart, API reference, build instructions

---

*http1.c — start with Phase 1, ship Phase 10.*
