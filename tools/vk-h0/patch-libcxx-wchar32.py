#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""libc++ in the PS4 sysroot: no wide-character libc calls behind std::find.

clang's x86_64-pc-freebsd12-elf target has a 32-bit wchar_t, and libc++
(setup-libcxx.sh) is built for it. The OpenOrbis SDK's libc.a, which every
OrbisDesk ELF links, has a 16-bit wide-character family: its wmemchr
compares 16-bit units (cmp %si,(%rax); add $2,%rax), and wmemcmp, wcslen,
wmemset, wmemcpy and wmemmove work on 2-byte units too.

libc++ lowers std::find over any trivially comparable 4-byte type
(uint32_t, int, float bit patterns...) to __builtin_wmemchr, so on the
console it scans half of the range and matches 16-bit halves: a value that
is not in the first half is "missing", and 0 is "found" inside the high
half of the first element. std::remove, std::lexicographical_compare and
char_traits<wchar_t> go through the same helpers.

ACO (Mesa's AMD shader compiler) stores block edges in small_vec<uint32_t>
and looks them up with std::find in live-variable analysis, branch
lowering, waitcnt insertion and the validator. On the console a loop
header's back edge (preds {0, 4}) or a branch's second successor ({2, 3})
is not found, so liveness and branch lowering work on a wrong CFG: VF3's
D3D12 tiles (OrbisDesk 05.15/05.16 on GFX7) lost the code of whole blocks,
and ACO_DEBUG=validateir,validatera reported "Block is missing in
linear_preds: BB4->BB1" for OrbisDesk's own first pixel shader. The host
compiles the same shader correctly with glibc's 32-bit wmemchr, and gives
the console's ISA (same 1450 normalized blocks) with a 16-bit wmemchr
preloaded.

The fix keeps the libc unchanged (its own wcs* functions call each other
with 16-bit units) and makes libc++'s __constexpr_wcslen, __constexpr_wmemcmp
and __constexpr_wmemchr use the generic loops already in the header, for
both the C++ and the C++03 header trees. Idempotent; fails if a pattern
is missing.

Usage: patch-libcxx-wchar32.py <sysroot>/include/c++/v1
"""
import pathlib
import re
import sys

MARK = 'ORBISDESK_WCHAR32'
root = pathlib.Path(sys.argv[1])
files = [root / 'cwchar', root / '__cxx03' / 'cwchar']

for path in files:
    if not path.exists():
        if path.parent == root:
            sys.exit(f'{path}: missing')
        continue
    text = path.read_text()
    if MARK in text:
        for name in ('wcslen', 'wmemcmp', 'wmemchr'):
            if re.search(rf'^#[ \t]*if __has_builtin\(__builtin_{name}\)', text, re.M) \
                    or f'return std::{name}(' in text:
                sys.exit(f'{path}: marked but still calls the libc {name}')
        print(f'{path}: already patched')
        continue
    for name in ('wcslen', 'wmemcmp', 'wmemchr'):
        text, n = re.subn(rf'^(#[ \t]*if )__has_builtin\(__builtin_{name}\)',
                          rf'\g<1>0 /* {MARK}: the SDK libc {name} uses 16-bit units */', text,
                          flags=re.M)
        if n != 1:
            sys.exit(f'{path}: #if __has_builtin(__builtin_{name}) found {n} times, expected 1')
    # the #else branches call the libc at run time; keep only their loops
    for name, args in (('wcslen', '__str'), ('wmemcmp', '__lhs, __rhs, __count')):
        text, n = re.subn(rf'\n[ \t]*if \(!__libcpp_is_constant_evaluated\(\)\)\n[ \t]*return std::{name}\({re.escape(args)}\);\n',
                          '\n', text)
        if n != 1:
            sys.exit(f'{path}: run-time std::{name} call found {n} times, expected 1')
    tmp = path.with_name(path.name + '.orbisdesk-tmp')
    tmp.write_text(text)
    tmp.replace(path)
    print(f'{path}: patched')
