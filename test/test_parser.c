#include "../http1_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_basic_get(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw = "GET /hello?name=ada HTTP/1.1\r\nHost: localhost\r\n\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(c.req.method == HTTP_GET);
    assert(strcmp(c.req.path, "/hello") == 0);
    assert(strcmp(c.req.query, "name=ada") == 0);
    assert(strcmp(req_header(&c.req, "host"), "localhost") == 0);
    http1_conn_free_buffers(&c);
}

static void test_fragmented_request(void) {
    Conn c;
    http1_conn_init_bare(&c);
    assert(http1_feed(&c, "GET /pa", 7) == PARSE_REQUEST_LINE);
    assert(http1_feed(&c, "th HTTP/1.1\r\nHo", 16) == PARSE_HEADERS);
    assert(http1_feed(&c, "st: x\r\n\r\n", 9) == PARSE_COMPLETE);
    assert(strcmp(c.req.path, "/path") == 0);
    http1_conn_free_buffers(&c);
}

static void test_post_body(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw =
        "POST /submit HTTP/1.1\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 7\r\n"
        "\r\n"
        "{\"x\":1}";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(c.req.body_len == 7);
    assert(memcmp(c.req.body, "{\"x\":1}", 7) == 0);
    http1_conn_free_buffers(&c);
}

static void test_chunked_body(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw =
        "POST /chunk HTTP/1.1\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(c.req.body_len == 11);
    assert(memcmp(c.req.body, "hello world", 11) == 0);
    http1_conn_free_buffers(&c);
}

static void test_malformed(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw = "NOPE\r\n\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_ERROR);
    http1_conn_free_buffers(&c);
}

static void test_smuggling_rejected(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw =
        "POST / HTTP/1.1\r\n"
        "Content-Length: 5\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_ERROR);
    http1_conn_free_buffers(&c);
}

static void test_conflicting_content_length_rejected(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw =
        "POST / HTTP/1.1\r\n"
        "Content-Length: 3\r\n"
        "Content-Length: 4\r\n"
        "\r\n"
        "abcd";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_ERROR);
    http1_conn_free_buffers(&c);
}

static void test_same_content_length_allowed(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw =
        "POST / HTTP/1.1\r\n"
        "Content-Length: 3\r\n"
        "Content-Length: 3\r\n"
        "\r\n"
        "abc";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(c.req.body_len == 3);
    assert(memcmp(c.req.body, "abc", 3) == 0);
    http1_conn_free_buffers(&c);
}

static void test_unsupported_transfer_encoding_rejected(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw =
        "POST / HTTP/1.1\r\n"
        "Transfer-Encoding: gzip\r\n"
        "\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_ERROR);
    http1_conn_free_buffers(&c);
}

static void test_absolute_url_without_path(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw = "GET http://example.com HTTP/1.1\r\nHost: example.com\r\n\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(strcmp(c.req.path, "/") == 0);
    assert(strcmp(c.req.version, "HTTP/1.1") == 0);
    http1_conn_free_buffers(&c);
}

static void test_path_plus_is_literal(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw = "GET /docs/C++?name=Ada+Lovelace&lang=C%2B%2B HTTP/1.1\r\nHost: x\r\n\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(strcmp(c.req.path, "/docs/C++") == 0);
    const char *name = req_query(&c.req, "name");
    const char *lang = req_query(&c.req, "lang");
    assert(strcmp(name, "Ada Lovelace") == 0);
    assert(strcmp(lang, "C++") == 0);
    assert(strcmp(name, "Ada Lovelace") == 0);
    assert(strcmp(c.req.query, "name=Ada+Lovelace&lang=C%2B%2B") == 0);
    http1_conn_free_buffers(&c);
}

static void test_path_nul_rejected(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw = "GET /admin%00/hidden HTTP/1.1\r\nHost: x\r\n\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_ERROR);
    http1_conn_free_buffers(&c);
}

static void test_lf_only_request(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw = "GET /lf HTTP/1.1\nHost: x\n\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(strcmp(c.req.path, "/lf") == 0);
    assert(strcmp(req_header(&c.req, "host"), "x") == 0);
    http1_conn_free_buffers(&c);
}

static void test_zero_content_length(void) {
    Conn c;
    http1_conn_init_bare(&c);
    const char *raw = "POST /empty HTTP/1.1\r\nContent-Length: 0\r\n\r\n";
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_COMPLETE);
    assert(c.req.body_len == 0);
    http1_conn_free_buffers(&c);
}

static void test_oversized_header_rejected(void) {
    Conn c;
    http1_conn_init_bare(&c);
    char raw[HTTP1_MAX_HEADER_LEN + 128];
    int n = snprintf(raw, sizeof(raw), "GET / HTTP/1.1\r\nX-Long: ");
    memset(raw + n, 'a', HTTP1_MAX_HEADER_LEN + 1);
    n += HTTP1_MAX_HEADER_LEN + 1;
    snprintf(raw + n, sizeof(raw) - (size_t)n, "\r\n\r\n");
    assert(http1_feed(&c, raw, strlen(raw)) == PARSE_ERROR);
    http1_conn_free_buffers(&c);
}

int main(void) {
    test_basic_get();
    test_fragmented_request();
    test_post_body();
    test_chunked_body();
    test_malformed();
    test_smuggling_rejected();
    test_conflicting_content_length_rejected();
    test_same_content_length_allowed();
    test_unsupported_transfer_encoding_rejected();
    test_absolute_url_without_path();
    test_path_plus_is_literal();
    test_path_nul_rejected();
    test_lf_only_request();
    test_zero_content_length();
    test_oversized_header_rejected();
    puts("test_parser: ok");
    return 0;
}
