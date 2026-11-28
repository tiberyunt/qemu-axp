#!/usr/bin/env python3
"""Wrap a raw PAL payload in a canonical, unsigned PPI v1 KPAL image."""
import argparse
import hashlib
import struct
from pathlib import Path


def build(payload, *, flags=0x62, features=0, per_hart=65536):
    header = bytearray(192)
    load = (len(payload) + 65535) & ~65535
    if not payload or load > 4 * 1024 * 1024:
        raise ValueError('payload must occupy 1 byte through 4 MiB')
    struct.pack_into('<4sHHIIQIIQQQQIIII', header, 0,
                     b'KPAL', 1, 192, 0x80000000, 0x10000, 1, 0, flags,
                     features, load, per_hart, 65536, 192, len(payload), 1, 0)
    header[76:124] = hashlib.sha384(header + payload).digest()
    return bytes(header) + payload


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('payload', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--flags', type=lambda x: int(x, 0), default=0x62)
    parser.add_argument('--features', type=lambda x: int(x, 0), default=0)
    parser.add_argument('--data-per-hart', type=lambda x: int(x, 0), default=65536)
    args = parser.parse_args()
    args.output.write_bytes(build(args.payload.read_bytes(), flags=args.flags,
                                 features=args.features, per_hart=args.data_per_hart))
