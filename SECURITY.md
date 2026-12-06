# Security Policy

## Supported Versions

Security fixes are applied to the `main` branch and the latest tagged release.

## Reporting a Vulnerability

If you discover a security issue (for example, a memory-safety bug in the binary parsers, lifter, or runtime shims when processing untrusted executables), please report it privately via [GitHub Security Advisories](https://github.com/Zertrox123/x64-mac-recomp/security/advisories/new) instead of opening a public issue.

Please include:
- A minimal reproducer (input binary or test case) and the exact command used
- Expected vs. actual behavior (including UBSan or crash logs if available)

## Security Model Note

`x64-mac-recomp` statically recompiles input executables into native macOS ARM64 binaries that execute with the privileges of the current user. Only recompile and run executables from sources you trust.
