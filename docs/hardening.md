# Hardening Notes

The server handles malformed input defensively, but applications still need to apply normal HTTP service controls.

## Built In

- parser state machine for fragmented TCP input
- maximum header count
- maximum URL length
- maximum body size
- CRLF rejection for response headers
- `Content-Length` plus `Transfer-Encoding` rejection
- `SIGPIPE` ignored on Linux
- per-connection idle timeout
- fixed connection pool
- queued nonblocking response writes via `EPOLLOUT`
- `HEAD` responses omit bodies
- range validation with `416 Range Not Satisfiable`

## Application Responsibilities

- authenticate and authorize protected routes
- validate request bodies
- map static file URLs to a trusted root
- avoid reflecting untrusted input into headers
- terminate TLS with certificates appropriate for production
- run behind a reverse proxy if you need HTTP/2, compression policy, WAF rules, or advanced observability

## Recommended Release Checks

```sh
make clean all
make test
make sanitize
make test-tls
```

For load testing:

```sh
make bench
```
