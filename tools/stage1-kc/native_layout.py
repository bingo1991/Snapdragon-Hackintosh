"""Deterministic allocation policy for source-linked native kext segments."""


def native_segment_reservation(segment, size):
    """Return the allocation span used for a native segment.

    Code and header segments use coarse deterministic bins so ordinary source
    changes do not move later kexts.  Data segments retain their live size:
    they do not determine fileset entry addresses, and page-aligning every data
    allocation fragments the small holes left by dropped Apple kexts.
    """
    if segment == "__TEXT_EXEC":
        unit, minimum, headroom = 0x40000, 0x40000, 0x4000
    elif segment == "__TEXT":
        unit, minimum, headroom = 0x4000, 0x4000, 0x1000
    else:
        return size
    wanted = max(minimum, size + headroom)
    return (wanted + unit - 1) // unit * unit
