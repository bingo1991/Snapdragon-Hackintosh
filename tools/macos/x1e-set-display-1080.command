#!/bin/zsh
# List all built-in display modes and select 1920x1080@120 HiDPI.

set +e

report="$HOME/Desktop/x1e-display-modes-$(date +%Y%m%d-%H%M%S).txt"
tool="/usr/local/libexec/x1e-builtin-display"

{
    echo "=== current and available modes ==="
    "$tool" --list
    echo
    echo "=== setting 1920x1080@120 2x ==="
    "$tool" --set 1920 1080 120
    echo "set_exit=$?"
    echo
    echo "=== current mode after change ==="
    "$tool" --list | /usr/bin/sed -n '1p;/^current /p'
} > "$report" 2>&1

/usr/bin/open "$report"
