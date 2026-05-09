# Contributing

Thanks for working on `http1.c`.

## Development Setup

This project targets Linux. On Linux:

```sh
make clean all
make test
make sanitize
make test-tls
```

From Windows or macOS with Docker:

```sh
docker run --rm -v ${PWD}:/src -w /src gcc:latest make clean all test sanitize test-tls
```

## Patch Expectations

- Keep the public API in `http1.h` small and stable.
- Keep plain HTTP builds dependency-free.
- Add tests for parser, router, response, or integration behavior touched by the change.
- Do not introduce allocations in hot paths unless there is a concrete reason.
- Treat malformed client input as a recoverable request error, never a process crash.

## Style

- C11, `-Wall -Wextra`.
- Prefer simple functions and explicit error handling.
- Use `clang-format` compatible formatting; keep indentation at 4 spaces.
- Keep comments focused on non-obvious protocol or resource-management details.

## Security-Sensitive Changes

For parser, TLS, file serving, or request-smuggling changes, include a regression test and mention the threat model in the pull request.
