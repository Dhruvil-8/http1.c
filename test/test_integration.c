#include "../http1.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>

static HttpServer *server;
static char static_path[256];

static void hello(Request *req, Response *res) {
    (void)req;
    res_send(res, 200, "text/plain; charset=utf-8", "hello", 5);
}

static void echo(Request *req, Response *res) {
    res_send(res, 200, "application/octet-stream", req->body, req->body_len);
}

static void file_handler(Request *req, Response *res) {
    (void)req;
    res_file(res, static_path);
}

static void *serve_thread(void *arg) {
    (void)arg;
    http_serve(server);
    return NULL;
}

static int connect_local(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    return fd;
}

static ssize_t read_response(int fd, char *buf, size_t cap) {
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t n = read(fd, buf + used, cap - used - 1);
        if (n < 0) return n;
        if (n == 0) break;
        used += (size_t)n;
        buf[used] = '\0';
    }
    buf[used] = '\0';
    return (ssize_t)used;
}

static void write_all(int fd, const char *s) {
    size_t len = strlen(s);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, s + off, len - off);
        assert(n > 0);
        off += (size_t)n;
    }
}

static int count_substr(const char *s, const char *needle) {
    int count = 0;
    const char *p = s;
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += strlen(needle);
    }
    return count;
}

int main(void) {
    snprintf(static_path, sizeof(static_path), "/tmp/http1-test-%ld.txt", (long)getpid());
    FILE *fp = fopen(static_path, "wb");
    assert(fp);
    assert(fwrite("0123456789abcdef", 1, 16, fp) == 16);
    fclose(fp);

    int port = 18081;
    server = http_new(port);
    assert(server);
    http_route(server, HTTP_GET, "/", hello);
    http_route(server, HTTP_HEAD, "/", hello);
    http_route(server, HTTP_POST, "/echo", echo);
    http_route(server, HTTP_GET, "/file", file_handler);
    http_route(server, HTTP_HEAD, "/file", file_handler);

    pthread_t th;
    assert(pthread_create(&th, NULL, serve_thread, NULL) == 0);
    usleep(200000);

    int fd = connect_local(port);
    const char *req = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, req);
    char buf[8192];
    ssize_t n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "\r\n\r\nhello"));
    close(fd);

    fd = connect_local(port);
    const char *post = "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc";
    write_all(fd, post);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "\r\n\r\nabc"));
    close(fd);

    fd = connect_local(port);
    const char *head = "HEAD / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, head);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "Content-Length: 5"));
    assert(!strstr(buf, "\r\n\r\nhello"));
    close(fd);

    fd = connect_local(port);
    const char *pipeline =
        "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, pipeline);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(count_substr(buf, "HTTP/1.1 200 OK") == 2);
    assert(count_substr(buf, "hello") == 2);
    close(fd);

    fd = connect_local(port);
    const char *close_wins =
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive, close\r\n\r\n"
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, close_wins);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(count_substr(buf, "HTTP/1.1 200 OK") == 1);
    assert(count_substr(buf, "hello") == 1);
    close(fd);

    fd = connect_local(port);
    const char *range = "GET /file HTTP/1.1\r\nHost: localhost\r\nRange: bytes=4-7\r\nConnection: close\r\n\r\n";
    write_all(fd, range);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 206 Partial Content"));
    assert(strstr(buf, "Content-Range: bytes 4-7/16"));
    assert(strstr(buf, "\r\n\r\n4567"));
    close(fd);

    fd = connect_local(port);
    const char *bad_range = "GET /file HTTP/1.1\r\nHost: localhost\r\nRange: bytes=99-100\r\nConnection: close\r\n\r\n";
    write_all(fd, bad_range);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 416 Range Not Satisfiable"));
    close(fd);

    fd = connect_local(port);
    const char *expect_headers =
        "POST /echo HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Expect: 100-continue\r\n"
        "Content-Length: 3\r\n"
        "Connection: close\r\n"
        "\r\n";
    write_all(fd, expect_headers);
    n = read(fd, buf, sizeof(buf) - 1);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "HTTP/1.1 100 Continue"));
    write_all(fd, "xyz");
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "\r\n\r\nxyz"));
    close(fd);

    http_stop(server);
    pthread_join(th, NULL);
    http_free(server);
    unlink(static_path);
    puts("test_integration: ok");
    return 0;
}
