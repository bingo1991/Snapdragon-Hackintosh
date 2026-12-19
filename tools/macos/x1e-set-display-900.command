#!/bin/zsh
# List all built-in display modes and select 1600x900 HiDPI.
# The ASUS driver presents this scaled mode with a 60 fps VBL cadence.

set +e

report="$HOME/Desktop/x1e-display-modes-$(date +%Y%m%d-%H%M%S).txt"
tool="/usr/local/libexec/x1e-builtin-display"

{
    echo "=== current and available modes ==="
    "$tool" --list
    echo
    echo "=== setting 1600x900 2x (60 fps scaled cadence) ==="
    "$tool" --set 1600 900
    echo "set_exit=$?"
    echo
    echo "=== current mode after change ==="
    "$tool" --list | /usr/bin/sed -n '1p;/^current /p'
} > "$report" 2>&1

/usr/bin/open "$report"
