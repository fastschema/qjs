# The JavaScript engine

This is [QuickJS](https://github.com/bellard/quickjs) at commit `3d5e064` with the register
machine and the other changes of [beastjs](https://github.com/liustack/beastjs) v0.36.6. Changes
for this package are marked with `qjs:`.

| Files | Source | License |
|---|---|---|
| `heap.c`, `ext.c`, `ext.h`, `builtins/others.js` | Written for this package | [MIT](../../LICENSE) |
| `builtins/` without `others.js` | quickjs-ng v0.19.0 | [MIT](../std/LICENSE) |
| Other files | QuickJS and beastjs | [MIT](LICENSE) |

`ext.c` adds what the rest of this package needs and what quickjs-ng has but QuickJS does not.
`../std` holds the library `quickjs-libc.c` of quickjs-ng v0.19.0. `../libc` is the small part of the
C library that the engine needs. It was written for this package, only `../libc/math` is from
[musl](https://musl.libc.org) ([MIT](../libc/math/LICENSE)). `../image` has the entry and the layout
of the machine code, and `../state.h` describes the memory of a runtime.
