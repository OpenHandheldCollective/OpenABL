#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026-present Open Handheld Collective
#   https://github.com/OpenHandheldCollective
"""Flattens an AArch64 PE image so it can run wherever it is copied.

OpenABL copies the image without applying relocations, so this fails if it
has any and says where, usually a pointer in initialised data. The output
is a VAR_RT_IMAGE_HEADER, as in VarRt/VarRtSetup.h, then the sections from
the first one. The loader zeroes the uninitialised tail.
"""
import struct
import sys

IMAGE_FILE_MACHINE_ARM64 = 0xAA64
PE32_PLUS = 0x20B
DIR_BASERELOC = 5


def fail(message):
    sys.exit(f'flatpe: {message}')


def main():
    if len(sys.argv) != 3:
        fail('usage: flatpe.py IN.efi OUT.bin')
    pe = open(sys.argv[1], 'rb').read()
    lfanew = struct.unpack_from('<I', pe, 0x3C)[0]
    if pe[lfanew:lfanew + 4] != b'PE\0\0':
        fail('not a PE image')
    machine, count = struct.unpack_from('<HH', pe, lfanew + 4)
    optional_size = struct.unpack_from('<H', pe, lfanew + 20)[0]
    if machine != IMAGE_FILE_MACHINE_ARM64:
        fail(f'machine {machine:#x}, not AArch64')
    opt = lfanew + 24
    if struct.unpack_from('<H', pe, opt)[0] != PE32_PLUS:
        fail('not PE32+')
    entry = struct.unpack_from('<I', pe, opt + 16)[0]
    image_size = struct.unpack_from('<I', pe, opt + 56)[0]
    dirs = struct.unpack_from('<I', pe, opt + 108)[0]
    reloc_rva, reloc_size = (struct.unpack_from('<II', pe, opt + 112 + 8 * DIR_BASERELOC)
                             if dirs > DIR_BASERELOC else (0, 0))

    sections = []
    for i in range(count):
        at = opt + optional_size + 40 * i
        name = pe[at:at + 8].rstrip(b'\0').decode('ascii', 'replace')
        vsize, va, raw_size, raw_at = struct.unpack_from('<IIII', pe, at + 8)
        sections.append((name, va, vsize, raw_size, raw_at))

    image = bytearray(image_size)
    for name, va, vsize, raw_size, raw_at in sections:
        n = min(vsize, raw_size)
        image[va:va + n] = pe[raw_at:raw_at + n]

    def section_of(rva):
        for name, va, vsize, _, _ in sections:
            if va <= rva < va + max(vsize, 1):
                return name
        return '?'

    needs = []
    at, end = reloc_rva, reloc_rva + reloc_size
    while at + 8 <= end:
        page, block = struct.unpack_from('<II', image, at)
        if block < 8:
            break
        for i in range((block - 8) // 2):
            item = struct.unpack_from('<H', image, at + 8 + 2 * i)[0]
            # Type 0 is padding.
            if item >> 12:
                needs.append(page + (item & 0xFFF))
        at += block
    if needs:
        where = ', '.join(f'{rva:#x} ({section_of(rva)})' for rva in needs[:16])
        fail(f'{len(needs)} base relocation(s), at {where}: the image must '
             'reach its globals relative to the code and keep no pointers in '
             'initialised data')

    kept = [s for s in sections if s[0] != '.reloc' and s[2]]
    if not kept:
        fail('no sections')
    first = min(va for _, va, _, _, _ in kept)
    data_end = max(va + min(vsize, raw_size) for _, va, vsize, raw_size, _ in kept)
    size_end = max(va + vsize for _, va, vsize, _, _ in kept)
    if not first <= entry < data_end:
        fail(f'entry point {entry:#x} outside the image')
    header = b'OABLVRT1' + struct.pack('<II', entry - first, size_end - first)
    with open(sys.argv[2], 'wb') as out:
        out.write(header + bytes(image[first:data_end]))


if __name__ == '__main__':
    main()
