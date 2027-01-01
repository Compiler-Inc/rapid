# Security Policy

## Reporting a Vulnerability

If you find a security issue in `rapid` — for example in ad-hoc code signing, Mach-O linking, SDK image loading, or a miscompilation that breaks memory safety — **please do not open a public GitHub issue**.

Instead, report it privately through **GitHub Security Advisories** on the repository's **Security** tab ("Report a vulnerability").

Please include:

- Your `rapid --version` output and macOS / Xcode version
- A minimal Swift snippet, object file, or command that reproduces the issue
- What happens vs what you expected, and any security impact you see

Please hold off on publishing exploit details or public write-ups until a fix is out.

## Supported Versions

Only the latest `1.x` release and `main` receive security fixes.
