#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "http1_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __linux__
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef HTTP1_TLS
#include <openssl/err.h>
#include <openssl/ssl.h>
#endif

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

static const char *status_text(int status) {
    switch (status) {
    case 100: return "Continue";
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 416: return "Range Not Satisfiable";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "OK";
    }
}

const char *http_method_name(HttpMethod method) {
    switch (method) {
    case HTTP_GET: return "GET";
    case HTTP_POST: return "POST";
    case HTTP_PUT: return "PUT";
    case HTTP_DELETE: return "DELETE";
    case HTTP_PATCH: return "PATCH";
    case HTTP_HEAD: return "HEAD";
    case HTTP_OPTIONS: return "OPTIONS";
    default: return "UNKNOWN";
    }
}

static int streq_case_len(const char *a, size_t alen, const char *b) {
    size_t blen = strlen(b);
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    }
    return 1;
}

static int str_eq_case(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int str_contains_token_ci(const char *s, const char *token) {
    size_t tlen = strlen(token);
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',') s++;
        const char *start = s;
        while (*s && *s != ',') s++;
        const char *end = s;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if ((size_t)(end - start) == tlen && streq_case_len(start, tlen, token)) return 1;
    }
    return 0;
}

static char *xstrdup(const char *s) {
    size_t len = strlen(s);
    char *out = (char *)malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, s, len + 1);
    return out;
}

static int has_crlf(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\r' || s[i] == '\n') return 1;
    }
    return 0;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int url_decode_inplace_ex(char *s, int plus_as_space, int reject_nul) {
    char *r = s;
    char *w = s;
    while (*r) {
        if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) {
            int hi = hex_val(r[1]);
            int lo = hex_val(r[2]);
            char decoded = (char)((hi << 4) | lo);
            if (decoded == '\0' && reject_nul) return -1;
            *w++ = decoded;
            r += 3;
        } else if (*r == '+' && plus_as_space) {
            *w++ = ' ';
            r++;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
    return 0;
}

static void url_decode_inplace(char *s) {
    (void)url_decode_inplace_ex(s, 1, 0);
}

static void url_decode_copy(char *dst, size_t dst_len, const char *src, size_t src_len, int plus_as_space) {
    size_t w = 0;
    if (dst_len == 0) return;
    for (size_t r = 0; r < src_len && w + 1 < dst_len; r++) {
        if (src[r] == '%' && r + 2 < src_len &&
            isxdigit((unsigned char)src[r + 1]) && isxdigit((unsigned char)src[r + 2])) {
            int hi = hex_val(src[r + 1]);
            int lo = hex_val(src[r + 2]);
            char decoded = (char)((hi << 4) | lo);
            if (decoded == '\0') break;
            dst[w++] = decoded;
            r += 2;
        } else if (src[r] == '+' && plus_as_space) {
            dst[w++] = ' ';
        } else {
            dst[w++] = src[r];
        }
    }
    dst[w] = '\0';
}

static char *find_lf(char *buf, size_t len) {
    return (char *)memchr(buf, '\n', len);
}

static char *find_header_end(char *buf, size_t len) {
    for (size_t i = 0; i + 1 < len; i++) {
        if (buf[i] == '\n' && buf[i + 1] == '\n') return buf + i - (i > 0 && buf[i - 1] == '\r' ? 1 : 0);
        if (i + 3 < len && buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') return buf + i;
    }
    return NULL;
}

static void send_100_continue(Conn *c) {
#ifdef __linux__
    static const char msg[] = "HTTP/1.1 100 Continue\r\n\r\n";
    if (!c || c->fd < 0) return;
#ifdef HTTP1_TLS
    if (c->tls) {
        SSL_write((SSL *)c->tls, msg, (int)(sizeof(msg) - 1));
        return;
    }
#endif
    send(c->fd, msg, sizeof(msg) - 1, MSG_NOSIGNAL);
#else
    (void)c;
#endif
}

static void trim_line_end(char *line, size_t *len) {
    while (*len > 0 && (line[*len - 1] == '\r' || line[*len - 1] == '\n')) {
        line[--(*len)] = '\0';
    }
}

static void response_clear(Response *res) {
    for (int i = 0; i < res->header_count; i++) {
        free(res->headers[i].name);
        free(res->headers[i].value);
    }
    void *conn = res->_conn;
    memset(res, 0, sizeof(*res));
    res->_conn = conn;
    res->status = 200;
}

void http1_response_clear(Response *res) {
    response_clear(res);
}

static void request_clear_params(Request *req) {
    for (int i = 0; i < req->param_count; i++) {
        free(req->params[i]);
        req->params[i] = NULL;
        req->param_names[i] = NULL;
    }
    req->param_count = 0;
}

void http1_request_clear_params(Request *req) {
    request_clear_params(req);
}

void http1_conn_free_buffers(Conn *c) {
    free(c->body_buf);
    free(c->query_buf);
    free(c->cookie_buf);
    free(c->out_buf);
    if (c->file_fd >= 0) close(c->file_fd);
    c->body_buf = NULL;
    c->query_buf = NULL;
    c->cookie_buf = NULL;
    c->out_buf = NULL;
    c->body_capacity = 0;
    c->out_capacity = 0;
    c->out_len = 0;
    c->out_sent = 0;
    c->file_fd = -1;
    c->file_offset = 0;
    c->file_remaining = 0;
    c->file_is_tls = 0;
    c->query_count = 0;
    c->query_parsed = 0;
    c->cookie_count = 0;
    c->cookies_parsed = 0;
}

void http1_conn_init_bare(Conn *c) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->file_fd = -1;
    c->parse_state = PARSE_REQUEST_LINE;
    c->chunk_in_size = 1;
    c->keep_alive = 1;
    c->default_path[0] = '/';
    c->default_path[1] = '\0';
    c->req._conn = c;
    c->res._conn = c;
    c->res.status = 200;
}

static void conn_reset_request(Conn *c) {
    request_clear_params(&c->req);
    response_clear(&c->res);
    free(c->body_buf);
    free(c->query_buf);
    free(c->cookie_buf);
    c->body_buf = NULL;
    c->query_buf = NULL;
    c->cookie_buf = NULL;
    c->body_capacity = 0;
    c->body_received = 0;
    c->body_expected = 0;
    c->query_count = 0;
    c->query_parsed = 0;
    c->cookie_count = 0;
    c->cookies_parsed = 0;
    c->chunk_in_size = 1;
    c->chunk_remaining = 0;
    c->parse_state = PARSE_REQUEST_LINE;
    c->keep_alive = 1;
    c->close_after_write = 0;
    c->response_started = 0;

    memset(&c->req, 0, sizeof(c->req));
    c->req._conn = c;
    c->res._conn = c;
    c->res.status = 200;
}

static void body_append(Conn *c, const char *data, size_t len) {
    if (len == 0) return;
    if (c->body_received + len > HTTP1_MAX_BODY_SIZE) {
        c->parse_state = PARSE_ERROR;
        return;
    }
    if (c->body_received + len + 1 > c->body_capacity) {
        size_t cap = c->body_capacity ? c->body_capacity * 2 : 4096;
        while (cap < c->body_received + len + 1) cap *= 2;
        if (cap > HTTP1_MAX_BODY_SIZE + 1) cap = HTTP1_MAX_BODY_SIZE + 1;
        char *p = (char *)realloc(c->body_buf, cap);
        if (!p) {
            c->parse_state = PARSE_ERROR;
            return;
        }
        c->body_buf = p;
        c->body_capacity = cap;
    }
    memcpy(c->body_buf + c->body_received, data, len);
    c->body_received += len;
    c->body_buf[c->body_received] = '\0';
}

static HttpMethod parse_method(const char *s, size_t len) {
    if (streq_case_len(s, len, "GET")) return HTTP_GET;
    if (streq_case_len(s, len, "POST")) return HTTP_POST;
    if (streq_case_len(s, len, "PUT")) return HTTP_PUT;
    if (streq_case_len(s, len, "DELETE")) return HTTP_DELETE;
    if (streq_case_len(s, len, "PATCH")) return HTTP_PATCH;
    if (streq_case_len(s, len, "HEAD")) return HTTP_HEAD;
    if (streq_case_len(s, len, "OPTIONS")) return HTTP_OPTIONS;
    return HTTP_UNKNOWN;
}

static int parse_request_line(Conn *c, char *line, size_t len) {
    trim_line_end(line, &len);
    if (len == 0 || len > HTTP1_MAX_URL_LEN + 32) return -1;
    if (memchr(line, '\0', len)) return -1;

    char *sp1 = memchr(line, ' ', len);
    if (!sp1) return -1;
    c->req.method = parse_method(line, (size_t)(sp1 - line));
    if (c->req.method == HTTP_UNKNOWN) return -1;

    char *target = sp1 + 1;
    while (*target == ' ') target++;
    char *sp2 = strchr(target, ' ');
    if (!sp2) return -1;
    *sp2 = '\0';
    char *version = sp2 + 1;
    while (*version == ' ') version++;
    if (strcmp(version, "HTTP/1.1") != 0 && strcmp(version, "HTTP/1.0") != 0) return -1;
    c->req.version = version;

    if (strncmp(target, "http://", 7) == 0 || strncmp(target, "https://", 8) == 0) {
        char *after_scheme = strstr(target, "://") + 3;
        char *slash = strchr(after_scheme, '/');
        if (slash) {
            target = slash;
        } else {
            target = c->default_path;
        }
    }

    if (strlen(target) > HTTP1_MAX_URL_LEN) return -1;
    char *qmark = strchr(target, '?');
    if (qmark) {
        *qmark = '\0';
        c->req.query = qmark + 1;
    }
    c->req.path = target;
    if (c->req.path[0] == '\0') c->req.path = c->default_path;
    if (url_decode_inplace_ex(c->req.path, 0, 1) < 0) return -1;
    return 0;
}

static int parse_header_line(Conn *c, char *line, size_t len) {
    if (c->req.header_count >= HTTP1_MAX_HEADERS || len > HTTP1_MAX_HEADER_LEN) return -1;
    trim_line_end(line, &len);
    line[len] = '\0';
    char *colon = memchr(line, ':', len);
    if (!colon || colon == line) return -1;
    *colon = '\0';

    Header *h = &c->req.headers[c->req.header_count++];
    h->name = line;
    h->name_len = (size_t)(colon - line);

    char *value = colon + 1;
    while (*value == ' ' || *value == '\t') value++;
    size_t vlen = strlen(value);
    while (vlen > 0 && (value[vlen - 1] == ' ' || value[vlen - 1] == '\t')) value[--vlen] = '\0';
    h->value = value;
    h->value_len = vlen;
    return 0;
}

const char *req_header(Request *req, const char *name) {
    for (int i = req->header_count - 1; i >= 0; i--) {
        if (streq_case_len(req->headers[i].name, req->headers[i].name_len, name)) return req->headers[i].value;
    }
    return NULL;
}

static int content_length_is_unambiguous(Request *req) {
    const char *first = NULL;
    size_t first_len = 0;
    for (int i = 0; i < req->header_count; i++) {
        Header *h = &req->headers[i];
        if (!streq_case_len(h->name, h->name_len, "content-length")) continue;
        if (!first) {
            first = h->value;
            first_len = h->value_len;
            continue;
        }
        if (h->value_len != first_len || strncmp(h->value, first, first_len) != 0) return 0;
    }
    return 1;
}

static ParseState parse_chunked(Conn *c) {
    while (1) {
        if (c->chunk_in_size) {
            char *lf = find_lf(c->buf + c->buf_start, c->buf_end - c->buf_start);
            if (!lf) return c->parse_state;
            char *line = c->buf + c->buf_start;
            size_t len = (size_t)(lf - line + 1);
            trim_line_end(line, &len);
            char *semi = strchr(line, ';');
            if (semi) *semi = '\0';
            errno = 0;
            char *end = NULL;
            unsigned long n = strtoul(line, &end, 16);
            if (errno || end == line) return c->parse_state = PARSE_ERROR;
            c->chunk_remaining = (size_t)n;
            c->buf_start = (size_t)(lf + 1 - c->buf);
            c->chunk_in_size = 0;
            if (c->chunk_remaining == 0) {
                if (c->buf_end - c->buf_start >= 2 && c->buf[c->buf_start] == '\r' && c->buf[c->buf_start + 1] == '\n') c->buf_start += 2;
                else if (c->buf_end - c->buf_start >= 1 && c->buf[c->buf_start] == '\n') c->buf_start++;
                c->req.body = c->body_buf ? c->body_buf : (char *)"";
                c->req.body_len = c->body_received;
                return c->parse_state = PARSE_COMPLETE;
            }
        } else {
            size_t avail = c->buf_end - c->buf_start;
            if (avail < c->chunk_remaining + 1) return c->parse_state;
            body_append(c, c->buf + c->buf_start, c->chunk_remaining);
            if (c->parse_state == PARSE_ERROR) return PARSE_ERROR;
            c->buf_start += c->chunk_remaining;
            if (c->buf_start < c->buf_end && c->buf[c->buf_start] == '\r') c->buf_start++;
            if (c->buf_start < c->buf_end && c->buf[c->buf_start] == '\n') c->buf_start++;
            else return c->parse_state = PARSE_ERROR;
            c->chunk_remaining = 0;
            c->chunk_in_size = 1;
        }
    }
}

ParseState http1_feed(Conn *c, const char *buf, size_t len) {
    if (len > 0) {
        if (len > sizeof(c->buf) - c->buf_end) {
            if (c->buf_start > 0) {
                memmove(c->buf, c->buf + c->buf_start, c->buf_end - c->buf_start);
                c->buf_end -= c->buf_start;
                c->buf_start = 0;
            }
        }
        if (len > sizeof(c->buf) - c->buf_end) return c->parse_state = PARSE_ERROR;
        memcpy(c->buf + c->buf_end, buf, len);
        c->buf_end += len;
    }

    while (c->parse_state != PARSE_COMPLETE && c->parse_state != PARSE_ERROR) {
        if (c->parse_state == PARSE_REQUEST_LINE) {
            char *lf = find_lf(c->buf + c->buf_start, c->buf_end - c->buf_start);
            if (!lf) return c->parse_state;
            size_t len_line = (size_t)(lf - (c->buf + c->buf_start) + 1);
            if (parse_request_line(c, c->buf + c->buf_start, len_line) < 0) return c->parse_state = PARSE_ERROR;
            c->buf_start = (size_t)(lf + 1 - c->buf);
            c->parse_state = PARSE_HEADERS;
        } else if (c->parse_state == PARSE_HEADERS) {
            char *end = find_header_end(c->buf + c->buf_start, c->buf_end - c->buf_start);
            if (!end) return c->parse_state;
            char *body_start = end;
            while (body_start < c->buf + c->buf_end && (*body_start == '\r' || *body_start == '\n')) body_start++;
            char *line = c->buf + c->buf_start;
            while (line < end) {
                char *line_end = line;
                while (line_end < end && *line_end != '\n') line_end++;
                if (line_end == line || (line_end == line + 1 && line[0] == '\r')) break;
                if (parse_header_line(c, line, (size_t)(line_end - line)) < 0) return c->parse_state = PARSE_ERROR;
                line = line_end < end ? line_end + 1 : end;
            }
            c->buf_start = (size_t)(body_start - c->buf);

            const char *cl = req_header(&c->req, "content-length");
            const char *te = req_header(&c->req, "transfer-encoding");
            if (cl && te) return c->parse_state = PARSE_ERROR;
            if (cl && !content_length_is_unambiguous(&c->req)) return c->parse_state = PARSE_ERROR;
            const char *expect = req_header(&c->req, "expect");
            if (expect && str_eq_case(expect, "100-continue")) {
                send_100_continue(c);
            }
            if (te && str_contains_token_ci(te, "chunked")) {
                c->parse_state = PARSE_BODY_CHUNKED;
            } else if (te) {
                return c->parse_state = PARSE_ERROR;
            } else if (cl) {
                errno = 0;
                char *endp = NULL;
                unsigned long long body_len = strtoull(cl, &endp, 10);
                if (errno || endp == cl || *endp != '\0' || body_len > HTTP1_MAX_BODY_SIZE) return c->parse_state = PARSE_ERROR;
                c->body_expected = (size_t)body_len;
                c->parse_state = c->body_expected ? PARSE_BODY_CONTENT_LENGTH : PARSE_COMPLETE;
            } else {
                c->parse_state = PARSE_COMPLETE;
            }
        } else if (c->parse_state == PARSE_BODY_CONTENT_LENGTH) {
            size_t avail = c->buf_end - c->buf_start;
            size_t need = c->body_expected - c->body_received;
            size_t take = MIN(avail, need);
            body_append(c, c->buf + c->buf_start, take);
            if (c->parse_state == PARSE_ERROR) return PARSE_ERROR;
            c->buf_start += take;
            if (c->body_received == c->body_expected) {
                c->req.body = c->body_buf ? c->body_buf : (char *)"";
                c->req.body_len = c->body_received;
                c->parse_state = PARSE_COMPLETE;
            }
            return c->parse_state;
        } else if (c->parse_state == PARSE_BODY_CHUNKED) {
            return parse_chunked(c);
        }
    }
    return c->parse_state;
}

static uint64_t now_ms(void) {
#ifdef __linux__
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
#else
    return (uint64_t)time(NULL) * 1000;
#endif
}

static void format_http_date(char *buf, size_t len, time_t t) {
    struct tm tmv;
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    strftime(buf, len, "%a, %d %b %Y %H:%M:%S GMT", &tmv);
}

void res_set_header(Response *res, const char *name, const char *value) {
    if (!res || !name || !value) return;
    if (has_crlf(name, strlen(name)) || has_crlf(value, strlen(value))) return;
    if (!str_eq_case(name, "Set-Cookie")) {
        for (int i = 0; i < res->header_count; i++) {
            if (str_eq_case(res->headers[i].name, name)) {
                char *v = xstrdup(value);
                if (!v) return;
                free(res->headers[i].value);
                res->headers[i].value = v;
                res->headers[i].value_len = strlen(v);
                return;
            }
        }
    }
    if (res->header_count >= HTTP1_MAX_HEADERS) return;
    Header *h = &res->headers[res->header_count++];
    h->name = xstrdup(name);
    h->value = xstrdup(value);
    if (!h->name || !h->value) {
        free(h->name);
        free(h->value);
        res->header_count--;
        return;
    }
    h->name_len = strlen(h->name);
    h->value_len = strlen(h->value);
}

static ssize_t conn_write(Conn *c, const char *buf, size_t len) {
#ifdef HTTP1_TLS
    if (c->tls) {
        int n = SSL_write((SSL *)c->tls, buf, (int)len);
        if (n <= 0) {
            int err = SSL_get_error((SSL *)c->tls, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) errno = EAGAIN;
            else errno = EIO;
        }
        return n;
    }
#endif
#ifdef __linux__
    return send(c->fd, buf, len, MSG_NOSIGNAL);
#else
    (void)c; (void)buf; (void)len;
    return -1;
#endif
}

static int conn_queue_bytes(Conn *c, const char *buf, size_t len) {
    if (!c || len == 0) return 0;
    if (len > (size_t)-1 - c->out_len) return -1;
    size_t need = c->out_len + len;
    if (need > c->out_capacity) {
        size_t cap = c->out_capacity ? c->out_capacity * 2 : 4096;
        while (cap < need) {
            if (cap > (size_t)-1 / 2) return -1;
            cap *= 2;
        }
        char *p = (char *)realloc(c->out_buf, cap);
        if (!p) return -1;
        c->out_buf = p;
        c->out_capacity = cap;
    }
    memcpy(c->out_buf + c->out_len, buf, len);
    c->out_len += len;
    return 0;
}

static int conn_has_pending_output(Conn *c) {
    return c && (c->out_sent < c->out_len || c->file_fd >= 0);
}

static int conn_flush_output(Conn *c) {
    while (1) {
        while (c->out_sent < c->out_len) {
            ssize_t n = conn_write(c, c->out_buf + c->out_sent, c->out_len - c->out_sent);
            if (n > 0) {
                c->out_sent += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 1;
            return -1;
        }
        c->out_len = 0;
        c->out_sent = 0;

#ifdef __linux__
        if (c->file_fd >= 0 && c->file_remaining > 0) {
#ifdef HTTP1_TLS
            if (c->file_is_tls) {
                char buf[16384];
                ssize_t nr = read(c->file_fd, buf, (size_t)MIN((int64_t)sizeof(buf), c->file_remaining));
                if (nr > 0) {
                    c->file_remaining -= nr;
                    if (conn_queue_bytes(c, buf, (size_t)nr) < 0) return -1;
                    continue;
                }
                if (nr < 0 && errno == EINTR) continue;
                if (nr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 1;
                return -1;
            }
#endif
            off_t off = (off_t)c->file_offset;
            ssize_t n = sendfile(c->fd, c->file_fd, &off, (size_t)MIN((int64_t)(1 << 20), c->file_remaining));
            if (n > 0) {
                c->file_offset = (int64_t)off;
                c->file_remaining -= n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 1;
            return -1;
        }
#endif

        if (c->file_fd >= 0) {
            close(c->file_fd);
            c->file_fd = -1;
            c->file_offset = 0;
            c->file_remaining = 0;
            c->file_is_tls = 0;
        }
        return 0;
    }
}

static int response_has_header(Response *res, const char *name) {
    for (int i = 0; i < res->header_count; i++) {
        if (str_eq_case(res->headers[i].name, name)) return 1;
    }
    return 0;
}

static void send_response(Response *res, int status, const char *ct, const char *body, size_t len) {
    Conn *c = (Conn *)res->_conn;
    if (!c || c->response_started) return;
    c->response_started = 1;
    res->status = status;
    if (ct && !response_has_header(res, "Content-Type")) res_set_header(res, "Content-Type", ct);

    char date[64];
    format_http_date(date, sizeof(date), time(NULL));
    if (!response_has_header(res, "Date")) res_set_header(res, "Date", date);
    if (!response_has_header(res, "Server")) res_set_header(res, "Server", "http1.c");
    if (!response_has_header(res, "Connection")) res_set_header(res, "Connection", c->keep_alive ? "keep-alive" : "close");

    char clen[32];
    snprintf(clen, sizeof(clen), "%zu", len);
    if (!response_has_header(res, "Content-Length")) res_set_header(res, "Content-Length", clen);

    char head[8192];
    int n = snprintf(head, sizeof(head), "HTTP/1.1 %d %s\r\n", status, status_text(status));
    for (int i = 0; i < res->header_count && n > 0 && (size_t)n < sizeof(head); i++) {
        n += snprintf(head + n, sizeof(head) - (size_t)n, "%s: %s\r\n", res->headers[i].name, res->headers[i].value);
    }
    if (n > 0 && (size_t)n < sizeof(head)) n += snprintf(head + n, sizeof(head) - (size_t)n, "\r\n");
    if (n <= 0 || (size_t)n >= sizeof(head)) return;

    conn_queue_bytes(c, head, (size_t)n);
    if (c->req.method != HTTP_HEAD && body && len > 0) conn_queue_bytes(c, body, len);
    res->_headers_sent = 1;
}

void res_send(Response *res, int status, const char *ct, const char *body, size_t len) {
    if (!body) {
        body = "";
        len = 0;
    }
    res->body = (char *)body;
    res->body_len = len;
    send_response(res, status, ct, body, len);
}

void res_json(Response *res, int status, const char *json) {
    res_send(res, status, "application/json; charset=utf-8", json ? json : "null", json ? strlen(json) : 4);
}

void res_html(Response *res, int status, const char *html) {
    res_send(res, status, "text/html; charset=utf-8", html ? html : "", html ? strlen(html) : 0);
}

void res_printf(Response *res, int status, const char *ct, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list cp;
    va_copy(cp, ap);
    int n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0) {
        va_end(ap);
        res_send(res, 500, "text/plain; charset=utf-8", "format error", 12);
        return;
    }
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) {
        va_end(ap);
        res_send(res, 500, "text/plain; charset=utf-8", "out of memory", 13);
        return;
    }
    vsnprintf(buf, (size_t)n + 1, fmt, ap);
    va_end(ap);
    res_send(res, status, ct, buf, (size_t)n);
    res->body = NULL;
    res->body_len = 0;
    free(buf);
}

void res_no_content(Response *res) {
    res_send(res, 204, NULL, "", 0);
}

void res_redirect(Response *res, int status, const char *location) {
    if (status < 300 || status > 399) status = 302;
    res_set_header(res, "Location", location);
    res_send(res, status, "text/plain; charset=utf-8", "", 0);
}

void res_set_cookie(Response *res, const char *name, const char *value, int max_age, const char *path, int http_only, int secure) {
    if (!name || !value || has_crlf(name, strlen(name)) || has_crlf(value, strlen(value))) return;
    char buf[1024];
    int n = snprintf(buf, sizeof(buf), "%s=%s", name, value);
    if (max_age >= 0 && n > 0 && (size_t)n < sizeof(buf)) n += snprintf(buf + n, sizeof(buf) - (size_t)n, "; Max-Age=%d", max_age);
    if (path && n > 0 && (size_t)n < sizeof(buf)) n += snprintf(buf + n, sizeof(buf) - (size_t)n, "; Path=%s", path);
    if (http_only && n > 0 && (size_t)n < sizeof(buf)) n += snprintf(buf + n, sizeof(buf) - (size_t)n, "; HttpOnly");
    if (secure && n > 0 && (size_t)n < sizeof(buf)) n += snprintf(buf + n, sizeof(buf) - (size_t)n, "; Secure");
    if (n > 0 && (size_t)n < sizeof(buf)) res_set_header(res, "Set-Cookie", buf);
}

static const char *mime_type(const char *path) {
    const char *ext = strrchr(path, '.');
    if (!ext) return "application/octet-stream";
    if (str_eq_case(ext, ".html") || str_eq_case(ext, ".htm")) return "text/html; charset=utf-8";
    if (str_eq_case(ext, ".css")) return "text/css; charset=utf-8";
    if (str_eq_case(ext, ".js")) return "application/javascript; charset=utf-8";
    if (str_eq_case(ext, ".json")) return "application/json; charset=utf-8";
    if (str_eq_case(ext, ".png")) return "image/png";
    if (str_eq_case(ext, ".jpg") || str_eq_case(ext, ".jpeg")) return "image/jpeg";
    if (str_eq_case(ext, ".gif")) return "image/gif";
    if (str_eq_case(ext, ".svg")) return "image/svg+xml";
    if (str_eq_case(ext, ".txt")) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

void res_file(Response *res, const char *filepath) {
#ifdef __linux__
    Conn *c = (Conn *)res->_conn;
    if (!c || !filepath) {
        res_send(res, 403, "text/plain; charset=utf-8", "Forbidden", 9);
        return;
    }
    int fd = open(filepath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        res_send(res, 404, "text/plain; charset=utf-8", "Not Found", 9);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        res_send(res, 404, "text/plain; charset=utf-8", "Not Found", 9);
        return;
    }
    char lm[64], etag[96], clen[32];
    format_http_date(lm, sizeof(lm), st.st_mtime);
    snprintf(etag, sizeof(etag), "\"%llx-%llx\"", (unsigned long long)st.st_mtime, (unsigned long long)st.st_size);
    const char *inm = req_header(&c->req, "if-none-match");
    if (inm && strcmp(inm, etag) == 0) {
        close(fd);
        res_set_header(res, "ETag", etag);
        res_send(res, 304, NULL, "", 0);
        return;
    }
    off_t start = 0;
    off_t end = st.st_size > 0 ? st.st_size - 1 : 0;
    int partial = 0;
    const char *range = req_header(&c->req, "range");
    if (range && strncmp(range, "bytes=", 6) == 0) {
        const char *dash = strchr(range + 6, '-');
        if (dash) {
            if (dash == range + 6) {
                off_t suffix = (off_t)atoll(dash + 1);
                if (suffix > 0 && suffix <= st.st_size) {
                    start = st.st_size - suffix;
                    partial = 1;
                }
            } else {
                start = (off_t)atoll(range + 6);
                if (dash[1]) end = (off_t)atoll(dash + 1);
                if (start >= 0 && end >= start && start < st.st_size) {
                    if (end >= st.st_size) end = st.st_size - 1;
                    partial = 1;
                }
            }
        }
    }
    if (range && !partial) {
        char cr[128];
        close(fd);
        snprintf(cr, sizeof(cr), "bytes */%lld", (long long)st.st_size);
        res_set_header(res, "Content-Range", cr);
        res_send(res, 416, "text/plain; charset=utf-8", "Range Not Satisfiable", 21);
        return;
    }
    off_t length = partial ? end - start + 1 : st.st_size;
    snprintf(clen, sizeof(clen), "%lld", (long long)length);
    res_set_header(res, "Content-Type", mime_type(filepath));
    res_set_header(res, "Content-Length", clen);
    res_set_header(res, "Last-Modified", lm);
    res_set_header(res, "ETag", etag);
    res_set_header(res, "Accept-Ranges", "bytes");
    if (partial) {
        char cr[128];
        snprintf(cr, sizeof(cr), "bytes %lld-%lld/%lld", (long long)start, (long long)end, (long long)st.st_size);
        res_set_header(res, "Content-Range", cr);
    }
    send_response(res, partial ? 206 : 200, NULL, NULL, (size_t)length);
    if (c->req.method != HTTP_HEAD && length > 0) {
        c->file_fd = fd;
        c->file_offset = (int64_t)start;
        c->file_remaining = (int64_t)length;
#ifdef HTTP1_TLS
        c->file_is_tls = c->tls != NULL;
        if (c->file_is_tls && lseek(fd, start, SEEK_SET) < 0) {
            close(fd);
            c->file_fd = -1;
        }
#endif
    } else {
        close(fd);
    }
#else
    (void)filepath;
    res_send(res, 500, "text/plain; charset=utf-8", "res_file requires Linux/POSIX", 27);
#endif
}

void res_file_from(Response *res, const char *root, const char *url_path) {
#ifdef __linux__
    if (!root || !url_path) {
        res_send(res, 403, "text/plain; charset=utf-8", "Forbidden", 9);
        return;
    }

    char *root_real = realpath(root, NULL);
    if (!root_real) {
        res_send(res, 404, "text/plain; charset=utf-8", "Not Found", 9);
        return;
    }

    while (*url_path == '/') url_path++;
    size_t root_len = strlen(root);
    size_t path_len = strlen(url_path);
    char *joined = (char *)malloc(root_len + path_len + 2);
    if (!joined) {
        free(root_real);
        res_send(res, 500, "text/plain; charset=utf-8", "Internal Server Error", 21);
        return;
    }
    snprintf(joined, root_len + path_len + 2, "%s/%s", root, url_path);

    char *file_real = realpath(joined, NULL);
    free(joined);
    if (!file_real) {
        free(root_real);
        res_send(res, 404, "text/plain; charset=utf-8", "Not Found", 9);
        return;
    }

    size_t root_real_len = strlen(root_real);
    int inside = strncmp(file_real, root_real, root_real_len) == 0 &&
                 (file_real[root_real_len] == '\0' || file_real[root_real_len] == '/');
    if (!inside) {
        free(root_real);
        free(file_real);
        res_send(res, 403, "text/plain; charset=utf-8", "Forbidden", 9);
        return;
    }

    res_file(res, file_real);
    free(root_real);
    free(file_real);
#else
    (void)root;
    (void)url_path;
    res_send(res, 500, "text/plain; charset=utf-8", "res_file_from requires Linux/POSIX", 32);
#endif
}

void res_chunk_start(Response *res) {
    Conn *c = (Conn *)res->_conn;
    if (!c || c->response_started) return;
    c->response_started = 1;
    res_set_header(res, "Transfer-Encoding", "chunked");
    res_set_header(res, "Connection", c->keep_alive ? "keep-alive" : "close");
    char date[64];
    format_http_date(date, sizeof(date), time(NULL));
    res_set_header(res, "Date", date);
    res_set_header(res, "Server", "http1.c");
    char head[4096];
    int n = snprintf(head, sizeof(head), "HTTP/1.1 %d %s\r\n", res->status ? res->status : 200, status_text(res->status ? res->status : 200));
    for (int i = 0; i < res->header_count && n > 0 && (size_t)n < sizeof(head); i++) {
        n += snprintf(head + n, sizeof(head) - (size_t)n, "%s: %s\r\n", res->headers[i].name, res->headers[i].value);
    }
    if (n > 0 && (size_t)n < sizeof(head)) n += snprintf(head + n, sizeof(head) - (size_t)n, "\r\n");
    if (n > 0 && (size_t)n < sizeof(head)) conn_queue_bytes(c, head, (size_t)n);
    res->_headers_sent = 1;
}

void res_chunk_write(Response *res, const char *data, size_t len) {
    Conn *c = (Conn *)res->_conn;
    if (!c || !c->response_started) return;
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "%zx\r\n", len);
    conn_queue_bytes(c, hdr, (size_t)n);
    if (len > 0) conn_queue_bytes(c, data, len);
    conn_queue_bytes(c, "\r\n", 2);
}

void res_chunk_end(Response *res) {
    Conn *c = (Conn *)res->_conn;
    if (c) conn_queue_bytes(c, "0\r\n\r\n", 5);
}

void res_sse_start(Response *res) {
    res_set_header(res, "Content-Type", "text/event-stream");
    res_set_header(res, "Cache-Control", "no-cache");
    res_set_header(res, "X-Accel-Buffering", "no");
    res_chunk_start(res);
}

void res_sse_event(Response *res, const char *event, const char *data, const char *id) {
    char buf[4096];
    int n = 0;
    if (id) n += snprintf(buf + n, sizeof(buf) - (size_t)n, "id: %s\n", id);
    if (event) n += snprintf(buf + n, sizeof(buf) - (size_t)n, "event: %s\n", event);
    if (data) {
        const char *p = data;
        while (*p && n >= 0 && (size_t)n < sizeof(buf)) {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, "data: %.*s\n", (int)len, p);
            p = nl ? nl + 1 : p + len;
        }
    }
    if (n > 0 && (size_t)n < sizeof(buf)) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "\n");
        res_chunk_write(res, buf, (size_t)n);
    }
}

static char *next_segment(char **p) {
    while (**p == '/') (*p)++;
    if (**p == '\0') return NULL;
    char *s = *p;
    while (**p && **p != '/') (*p)++;
    if (**p == '/') *(*p)++ = '\0';
    return s;
}

void http1_prepare_route(Route *r, HttpMethod method, const char *pattern, Handler handler) {
    memset(r, 0, sizeof(*r));
    r->method = method;
    r->handler = handler;
    snprintf(r->pattern, sizeof(r->pattern), "%s", pattern ? pattern : "/");
    char *p = r->pattern;
    char *seg;
    while ((seg = next_segment(&p)) && r->segment_count < HTTP1_MAX_ROUTE_SEGMENTS) {
        r->segments[r->segment_count] = seg;
        r->is_param[r->segment_count] = seg[0] == ':';
        r->is_wildcard[r->segment_count] = strcmp(seg, "*") == 0;
        r->segment_count++;
    }
}

int http1_route_match(Route *r, Request *req) {
    request_clear_params(req);
    char tmp[HTTP1_MAX_URL_LEN + 1];
    snprintf(tmp, sizeof(tmp), "%s", req->path ? req->path : "/");
    char *segments[HTTP1_MAX_ROUTE_SEGMENTS];
    int count = 0;
    char *p = tmp;
    char *seg;
    while ((seg = next_segment(&p)) && count < HTTP1_MAX_ROUTE_SEGMENTS) segments[count++] = seg;
    if (r->segment_count == 0 && count == 0) return 1;
    for (int i = 0; i < r->segment_count; i++) {
        if (r->is_wildcard[i]) return 1;
        if (i >= count) return 0;
        if (r->is_param[i]) {
            if (req->param_count >= HTTP1_MAX_PARAMS) return 0;
            req->param_names[req->param_count] = r->segments[i] + 1;
            req->params[req->param_count] = xstrdup(segments[i]);
            if (!req->params[req->param_count]) return 0;
            req->param_count++;
        } else if (strcmp(r->segments[i], segments[i]) != 0) {
            request_clear_params(req);
            return 0;
        }
    }
    if (count != r->segment_count) {
        request_clear_params(req);
        return 0;
    }
    return 1;
}

const char *req_param(Request *req, const char *name) {
    for (int i = 0; i < req->param_count; i++) {
        if (strcmp(req->param_names[i], name) == 0) return req->params[i];
    }
    return NULL;
}

static const char *kv_lookup_decoded(const char *s, const char *key, char sep, int plus_as_space,
                                     char *out, size_t out_len) {
    if (!s || !key || !out || out_len == 0) return NULL;
    size_t key_len = strlen(key);
    const char *p = s;
    while (*p) {
        while (*p == sep || *p == ' ' || *p == '\t') p++;
        const char *name = p;
        while (*p && *p != '=' && *p != sep) p++;
        if (*p != '=') {
            while (*p && *p != sep) p++;
            continue;
        }
        const char *eq = p++;
        const char *value = p;
        while (*p && *p != sep) p++;
        if ((size_t)(eq - name) == key_len && strncmp(name, key, key_len) == 0) {
            url_decode_copy(out, out_len, value, (size_t)(p - value), plus_as_space);
            return out;
        }
        if (*p == sep) p++;
    }
    return NULL;
}

static void parse_pairs_inplace(char *buf, char sep, int plus_as_space, HttpPair *pairs, int *count) {
    char *p = buf;
    *count = 0;
    while (p && *p && *count < HTTP1_MAX_FORM_FIELDS) {
        while (*p == sep || *p == ' ' || *p == '\t') p++;
        if (*p == '\0') break;

        char *name = p;
        while (*p && *p != '=' && *p != sep) p++;
        if (*p != '=') {
            if (*p == sep) *p++ = '\0';
            continue;
        }
        *p++ = '\0';

        char *value = p;
        while (*p && *p != sep) p++;
        if (*p == sep) *p++ = '\0';

        char *name_end = name + strlen(name);
        while (name_end > name && (name_end[-1] == ' ' || name_end[-1] == '\t')) *--name_end = '\0';
        while (*value == ' ' || *value == '\t') value++;

        (void)url_decode_inplace_ex(name, plus_as_space, 0);
        (void)url_decode_inplace_ex(value, plus_as_space, 0);
        pairs[*count].name = name;
        pairs[*count].value = value;
        (*count)++;
    }
}

static const char *pair_lookup(HttpPair *pairs, int count, const char *key) {
    for (int i = 0; i < count; i++) {
        if (strcmp(pairs[i].name, key) == 0) return pairs[i].value;
    }
    return NULL;
}

const char *req_query(Request *req, const char *key) {
    Conn *c = (Conn *)req->_conn;
    if (!c) {
        static __thread char out[1024];
        return kv_lookup_decoded(req->query, key, '&', 1, out, sizeof(out));
    }
    if (!c->query_parsed) {
        c->query_parsed = 1;
        free(c->query_buf);
        c->query_buf = req->query ? xstrdup(req->query) : NULL;
        c->query_count = 0;
        if (c->query_buf) parse_pairs_inplace(c->query_buf, '&', 1, c->query_params, &c->query_count);
    }
    return pair_lookup(c->query_params, c->query_count, key);
}

const char *req_cookie(Request *req, const char *name) {
    Conn *c = (Conn *)req->_conn;
    const char *cookie = req_header(req, "cookie");
    if (!c) {
        static __thread char out[1024];
        return kv_lookup_decoded(cookie, name, ';', 0, out, sizeof(out));
    }
    if (!c->cookies_parsed) {
        c->cookies_parsed = 1;
        free(c->cookie_buf);
        c->cookie_buf = cookie ? xstrdup(cookie) : NULL;
        c->cookie_count = 0;
        if (c->cookie_buf) parse_pairs_inplace(c->cookie_buf, ';', 0, c->cookies, &c->cookie_count);
    }
    return pair_lookup(c->cookies, c->cookie_count, name);
}

int req_parse_form(Request *req) {
    req->form_count = 0;
    const char *ct = req_header(req, "content-type");
    if (!ct || !strstr(ct, "application/x-www-form-urlencoded") || !req->body) return -1;
    char *p = req->body;
    while (*p && req->form_count < HTTP1_MAX_FORM_FIELDS) {
        char *name = p;
        while (*p && *p != '=' && *p != '&') p++;
        if (*p != '=') break;
        *p++ = '\0';
        char *value = p;
        while (*p && *p != '&') p++;
        if (*p == '&') *p++ = '\0';
        url_decode_inplace(name);
        url_decode_inplace(value);
        req->form[req->form_count].name = name;
        req->form[req->form_count].value = value;
        req->form_count++;
    }
    return 0;
}

const char *req_form_field(Request *req, const char *name) {
    for (int i = 0; i < req->form_count; i++) {
        if (strcmp(req->form[i].name, name) == 0) return req->form[i].value;
    }
    return NULL;
}

static void default_404(Request *req, Response *res) {
    (void)req;
    res_send(res, 404, "text/plain; charset=utf-8", "Not Found", 9);
}

static void default_405(Request *req, Response *res) {
    (void)req;
    res_send(res, 405, "text/plain; charset=utf-8", "Method Not Allowed", 18);
}

static void dispatch_request(HttpServer *s, Conn *c) {
    const char *conn = req_header(&c->req, "connection");
    c->keep_alive = strcmp(c->req.version, "HTTP/1.1") == 0;
    if (conn && str_contains_token_ci(conn, "keep-alive")) c->keep_alive = 1;
    if (conn && str_contains_token_ci(conn, "close")) c->keep_alive = 0;

    for (int i = 0; i < s->middleware_count; i++) {
        if (s->middlewares[i](&c->req, &c->res)) return;
    }

    int method_seen = 0;
    for (int i = 0; i < s->route_count; i++) {
        Route *r = &s->routes[i];
        if (http1_route_match(r, &c->req)) {
            if (r->method == c->req.method) {
                r->handler(&c->req, &c->res);
                return;
            }
            method_seen = 1;
        }
    }
    if (method_seen) {
        (s->method_not_allowed_handler ? s->method_not_allowed_handler : default_405)(&c->req, &c->res);
    } else {
        (s->not_found_handler ? s->not_found_handler : default_404)(&c->req, &c->res);
    }
}

HttpServer *http_new(int port) {
    HttpServer *s = (HttpServer *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->fd = -1;
    s->epoll_fd = -1;
    s->port = port;
    s->keep_alive_timeout_sec = HTTP1_KEEP_ALIVE_TIMEOUT_SEC;
    for (int i = 0; i < HTTP1_MAX_CONNECTIONS; i++) {
        http1_conn_init_bare(&s->conn_pool[i]);
        s->conn_pool[i].next_free = s->free_list;
        s->free_list = &s->conn_pool[i];
    }
#ifdef __linux__
    signal(SIGPIPE, SIG_IGN);
#endif
    return s;
}

void http_free(HttpServer *s) {
    if (!s) return;
#ifdef __linux__
    if (s->fd >= 0) close(s->fd);
    if (s->epoll_fd >= 0) close(s->epoll_fd);
#endif
#ifdef HTTP1_TLS
    if (s->ssl_ctx) SSL_CTX_free((SSL_CTX *)s->ssl_ctx);
#endif
    for (int i = 0; i < HTTP1_MAX_CONNECTIONS; i++) {
        request_clear_params(&s->conn_pool[i].req);
        response_clear(&s->conn_pool[i].res);
        http1_conn_free_buffers(&s->conn_pool[i]);
    }
    free(s);
}

void http_route(HttpServer *s, HttpMethod method, const char *pattern, Handler handler) {
    if (!s || !handler || s->route_count >= HTTP1_MAX_ROUTES) return;
    http1_prepare_route(&s->routes[s->route_count++], method, pattern, handler);
}

void http_use(HttpServer *s, Middleware mw) {
    if (!s || !mw || s->middleware_count >= HTTP1_MAX_MIDDLEWARE) return;
    s->middlewares[s->middleware_count++] = mw;
}

void http_not_found(HttpServer *s, Handler h) {
    if (s) s->not_found_handler = h;
}

void http_method_not_allowed(HttpServer *s, Handler h) {
    if (s) s->method_not_allowed_handler = h;
}

void http_tls(HttpServer *s, const char *cert, const char *key) {
    if (!s) return;
#ifdef HTTP1_TLS
    SSL_library_init();
    SSL_load_error_strings();
    const SSL_METHOD *method = TLS_server_method();
    SSL_CTX *ctx = SSL_CTX_new(method);
    if (!ctx) return;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_COMPRESSION);
    SSL_CTX_set_cipher_list(ctx, "ECDHE+AESGCM:ECDHE+CHACHA20:!aNULL:!MD5:!DSS");
#ifdef TLS1_3_VERSION
    SSL_CTX_set_ciphersuites(ctx, "TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256");
#endif
#if defined(HTTP1_TLS_PQ)
#if OPENSSL_VERSION_NUMBER >= 0x30500000L
    if (SSL_CTX_set1_groups_list(ctx,
            "X25519MLKEM768:SecP256r1MLKEM768:SecP384r1MLKEM1024:X25519:secp256r1:secp384r1") != 1) {
        SSL_CTX_free(ctx);
        return;
    }
#else
#error "HTTP1_TLS_PQ requires OpenSSL 3.5.0 or newer"
#endif
#endif
    if (SSL_CTX_use_certificate_file(ctx, cert, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key, SSL_FILETYPE_PEM) != 1) {
        SSL_CTX_free(ctx);
        return;
    }
    s->ssl_ctx = ctx;
    s->tls_enabled = 1;
#else
    (void)cert; (void)key;
#endif
}

#ifdef __linux__
static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static Conn *conn_alloc(HttpServer *s, int fd) {
    Conn *c = s->free_list;
    if (!c) return NULL;
    s->free_list = c->next_free;
    http1_conn_init_bare(c);
    c->fd = fd;
    c->last_active_ms = now_ms();
    return c;
}

static void conn_close(HttpServer *s, Conn *c) {
    if (!c || c->fd < 0) return;
    epoll_ctl(s->epoll_fd, EPOLL_CTL_DEL, c->fd, NULL);
#ifdef HTTP1_TLS
    if (c->tls) {
        SSL_shutdown((SSL *)c->tls);
        SSL_free((SSL *)c->tls);
        c->tls = NULL;
    }
#endif
    close(c->fd);
    c->fd = -1;
    request_clear_params(&c->req);
    response_clear(&c->res);
    http1_conn_free_buffers(c);
    c->next_free = s->free_list;
    s->free_list = c;
}

static int setup_listener(int port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, SOMAXCONN) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static ssize_t conn_read(Conn *c, char *buf, size_t len) {
#ifdef HTTP1_TLS
    if (c->tls) {
        int n = SSL_read((SSL *)c->tls, buf, (int)len);
        if (n <= 0) {
            int err = SSL_get_error((SSL *)c->tls, n);
            if (err == SSL_ERROR_ZERO_RETURN) return 0;
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) errno = EAGAIN;
            else errno = EIO;
        }
        return n;
    }
#endif
    return recv(c->fd, buf, len, 0);
}

#ifdef HTTP1_TLS
static int tls_handshake_step(HttpServer *s, Conn *c) {
    int rc = SSL_accept((SSL *)c->tls);
    if (rc == 1) {
        c->tls_handshake_done = 1;
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN | EPOLLET | EPOLLRDHUP;
        ev.data.ptr = c;
        if (epoll_ctl(s->epoll_fd, EPOLL_CTL_MOD, c->fd, &ev) < 0) return -1;
        return 1;
    }
    int err = SSL_get_error((SSL *)c->tls, rc);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) return 0;
    return -1;
}
#endif

static int conn_update_events(HttpServer *s, Conn *c) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET | EPOLLRDHUP;
    if (conn_has_pending_output(c)) ev.events |= EPOLLOUT;
#ifdef HTTP1_TLS
    if (c->tls && !c->tls_handshake_done) ev.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP;
#endif
    ev.data.ptr = c;
    return epoll_ctl(s->epoll_fd, EPOLL_CTL_MOD, c->fd, &ev);
}

static void send_error_and_close(Conn *c, int status, const char *msg) {
    c->keep_alive = 0;
    res_send(&c->res, status, "text/plain; charset=utf-8", msg, strlen(msg));
}

static void prepare_next_message(Conn *c) {
    size_t left = c->buf_end - c->buf_start;
    if (left > 0) memmove(c->buf, c->buf + c->buf_start, left);
    conn_reset_request(c);
    c->buf_start = 0;
    c->buf_end = left;
}

static void process_completed_requests(HttpServer *s, Conn *c, ParseState st) {
    while (st == PARSE_COMPLETE) {
        dispatch_request(s, c);
        if (!c->response_started) res_send(&c->res, 204, NULL, "", 0);
        if (!c->keep_alive) {
            c->close_after_write = 1;
            return;
        }
        prepare_next_message(c);
        if (c->file_fd >= 0 || c->buf_end == 0) return;
        st = http1_feed(c, NULL, 0);
    }
    if (st == PARSE_ERROR) {
        send_error_and_close(c, 400, "Bad Request");
        c->close_after_write = 1;
    }
}

static void handle_readable(HttpServer *s, Conn *c) {
    char tmp[16384];
    while (1) {
        ssize_t n = conn_read(c, tmp, sizeof(tmp));
        if (n > 0) {
            c->last_active_ms = now_ms();
            ParseState st = http1_feed(c, tmp, (size_t)n);
            process_completed_requests(s, c, st);
            if (c->close_after_write || c->file_fd >= 0) return;
            continue;
        }
        if (n == 0) {
            c->close_after_write = 1;
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        c->close_after_write = 1;
        return;
    }
}

static void accept_ready(HttpServer *s) {
    while (1) {
        struct sockaddr_in addr;
        socklen_t len = sizeof(addr);
        int fd = accept4(s->fd, (struct sockaddr *)&addr, &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            return;
        }
        int nodelay = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        Conn *c = conn_alloc(s, fd);
        if (!c) {
            const char *busy = "HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nContent-Length: 4\r\n\r\nbusy";
            send(fd, busy, strlen(busy), MSG_NOSIGNAL);
            close(fd);
            continue;
        }
#ifdef HTTP1_TLS
        if (s->tls_enabled) {
            SSL *ssl = SSL_new((SSL_CTX *)s->ssl_ctx);
            if (!ssl) {
                conn_close(s, c);
                continue;
            }
            SSL_set_fd(ssl, fd);
            SSL_set_accept_state(ssl);
            c->tls = ssl;
            c->tls_handshake_done = 0;
        } else {
            c->tls_handshake_done = 1;
        }
#else
        c->tls_handshake_done = 1;
#endif
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN | EPOLLET | EPOLLRDHUP;
#ifdef HTTP1_TLS
        if (s->tls_enabled) ev.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP;
#endif
        ev.data.ptr = c;
        if (epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, fd, &ev) < 0) conn_close(s, c);
    }
}

static void close_idle(HttpServer *s) {
    uint64_t now = now_ms();
    uint64_t timeout = (uint64_t)s->keep_alive_timeout_sec * 1000;
    for (int i = 0; i < HTTP1_MAX_CONNECTIONS; i++) {
        Conn *c = &s->conn_pool[i];
        if (c->fd >= 0 && now - c->last_active_ms > timeout) {
            send_error_and_close(c, 408, "Request Timeout");
            c->close_after_write = 1;
            conn_flush_output(c);
            if (!conn_has_pending_output(c)) conn_close(s, c);
            else conn_update_events(s, c);
        }
    }
}
#endif

int http_serve(HttpServer *s) {
    if (!s) return -1;
#ifndef __linux__
    fprintf(stderr, "http1.c server requires Linux/POSIX sockets\n");
    return -1;
#else
    s->fd = setup_listener(s->port);
    if (s->fd < 0) {
        perror("listen");
        return -1;
    }
    set_nonblocking(s->fd);
    s->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    if (s->epoll_fd < 0) {
        perror("epoll_create1");
        return -1;
    }
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.ptr = NULL;
    if (epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, s->fd, &ev) < 0) {
        perror("epoll_ctl");
        return -1;
    }
    s->running = 1;
    struct epoll_event events[128];
    while (s->running) {
        int n = epoll_wait(s->epoll_fd, events, 128, 1000);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            break;
        }
        for (int i = 0; i < n; i++) {
            if (events[i].data.ptr == NULL) {
                accept_ready(s);
            } else {
                Conn *c = (Conn *)events[i].data.ptr;
                if (events[i].events & (EPOLLERR | EPOLLHUP | EPOLLRDHUP)) {
                    conn_close(s, c);
                    continue;
                }
#ifdef HTTP1_TLS
                if (c->tls && !c->tls_handshake_done) {
                    int hs = tls_handshake_step(s, c);
                    if (hs < 0) conn_close(s, c);
                    continue;
                }
#endif
                if (events[i].events & EPOLLOUT) {
                    if (conn_flush_output(c) < 0) {
                        conn_close(s, c);
                        continue;
                    }
                }
                if (events[i].events & EPOLLIN) handle_readable(s, c);
                if (conn_has_pending_output(c)) {
                    if (conn_flush_output(c) < 0) {
                        conn_close(s, c);
                        continue;
                    }
                }
                if (!conn_has_pending_output(c) && !c->close_after_write && c->buf_end > c->buf_start) {
                    ParseState st = http1_feed(c, NULL, 0);
                    process_completed_requests(s, c, st);
                    if (conn_has_pending_output(c) && conn_flush_output(c) < 0) {
                        conn_close(s, c);
                        continue;
                    }
                }
                if (c->close_after_write && !conn_has_pending_output(c)) conn_close(s, c);
                else if (c->fd >= 0) conn_update_events(s, c);
            }
        }
        close_idle(s);
    }
    return 0;
#endif
}

void http_stop(HttpServer *s) {
    if (s) s->running = 0;
}
