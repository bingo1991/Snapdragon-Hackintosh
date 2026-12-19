#!/bin/sh
# Enable macOS Remote Login for read-only LAN diagnostics and log collection.
# The same diagnostic commands can also be run from Terminal on this machine.
set -eu

if [ "$(id -u)" != 0 ]; then
    echo "run with sudo" >&2
    exit 1
fi

/usr/sbin/systemsetup -setremotelogin on
/bin/launchctl enable system/com.openssh.sshd 2>/dev/null || true
/bin/launchctl kickstart -k system/com.openssh.sshd 2>/dev/null || true
echo "Remote Login enabled."
/sbin/ifconfig | /usr/bin/awk '/^[a-z0-9]+:/{if=$1} /inet /{print if, $2}'
