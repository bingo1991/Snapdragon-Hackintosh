#!/usr/bin/env python3
"""Host test for the KC native-segment allocation policy."""

from native_layout import native_segment_reservation


def main():
    # Small code/log edits in GopDisplay stay in the same code/text bins.
    assert native_segment_reservation("__TEXT_EXEC", 0x84440) == 0xC0000
    assert native_segment_reservation("__TEXT_EXEC", 0x84530) == 0xC0000
    assert native_segment_reservation("__TEXT_EXEC", 0xC0000) == 0x100000

    assert native_segment_reservation("__TEXT", 0xF3C0) == 0x14000
    assert native_segment_reservation("__TEXT", 0xF3E0) == 0x14000
    assert native_segment_reservation("__TEXT", 0x1C000) == 0x20000

    # Data remains live-sized so it continues to fit fragmented PRELINK holes.
    for segment in ("__DATA", "__DATA_CONST"):
        assert native_segment_reservation(segment, 0x1230) == 0x1230

    for segment in ("__TEXT_EXEC", "__TEXT"):
        for size in (1, 0x1000, 0x10000, 0x84440):
            reserved = native_segment_reservation(segment, size)
            assert reserved >= size
            unit = 0x40000 if segment == "__TEXT_EXEC" else 0x4000
            assert reserved % unit == 0

    print("test_native_layout: PASS")


if __name__ == "__main__":
    main()
