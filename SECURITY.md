# Security Policy

## Supported Versions

Security fixes are released for the latest version only.

## Scripts Must Be Trusted

QJS is made for scripts that you have written or reviewed. It is not a sandbox for code of
strangers: QuickJS runs as machine code in the process of the Go program, so a bug in the engine
can crash the process or give a script access to its memory. The limits for memory, time and
files protect against mistakes in scripts. On amd64, and on arm64 with Linux, the just-in-time
compiler uses memory that can be written and executed; the option `DisableJIT` switches it off.
Run code that you do not trust in another process with the protection of the operating system.

## Reporting a Vulnerability

Please do not open a public issue. Report it privately with
[GitHub private vulnerability reporting](https://github.com/fastschema/qjs/security/advisories/new).

Include the affected version, the impact and the steps to reproduce the problem.
This includes problems in the JavaScript engine, which is a changed version of QuickJS, for
example a script that crashes the process or leaves the directory of `CWD`.
