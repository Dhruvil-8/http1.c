# Security Policy

## Supported Versions

Security fixes are accepted on `main` until formal versioned releases exist.

## Reporting a Vulnerability

Please do not open a public issue for a suspected security vulnerability.

Use GitHub's private vulnerability reporting if it is enabled for the repository. If it is not enabled yet, email the maintainer listed in the repository profile or open a minimal issue asking for a private contact without technical exploit details.

Useful reports include:

- affected commit or release
- minimal reproduction
- expected impact
- whether the issue is remotely triggerable
- sanitizer, valgrind, or packet captures if available

## Security Scope

High priority areas:

- HTTP parser correctness
- request smuggling and ambiguous framing
- path traversal and static file serving
- TLS configuration and handshake behavior
- memory safety under malformed input
