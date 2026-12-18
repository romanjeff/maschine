#!/bin/sh
# Removes bridged from the Maschine+ (as root): stops and disables the service, removes its unit and the program.
# Keeps /ni/bridge/config.json and /ni/bridge/logs, unless --purge, which removes all of /ni/bridge.
# Safe to run again. POSIX sh only (busybox ash). DESTROOT and SYSTEMCTL as in install.sh.
set -eu

purge=no
for a in "$@"; do
    case $a in
        --purge) purge=yes ;;
        *) echo "usage: uninstall.sh [--purge]" >&2; exit 2 ;;
    esac
done

DESTROOT=${DESTROOT:-}
if [ -n "${SYSTEMCTL:-}" ]; then
    systemctl=$SYSTEMCTL
elif [ -n "$DESTROOT" ]; then
    systemctl=:
else
    systemctl=systemctl
fi
say() { echo "uninstall.sh: $*"; }

[ -n "$DESTROOT" ] || [ "$(id -u)" = 0 ] || { echo "uninstall.sh: run as root" >&2; exit 1; }

base=$DESTROOT/ni/bridge
unit=$DESTROOT/etc/systemd/system/bridged.service

if [ -e "$unit" ]; then
    $systemctl disable --now bridged.service || say "warning: systemctl disable failed"
    rm -f "$unit"
    $systemctl daemon-reload || true
    say "removed $unit"
fi
rm -f "$base/bin/bridged" "$base/bin/bridged.new"
[ -d "$base/bin" ] && rmdir "$base/bin" 2>/dev/null || true

if [ "$purge" = yes ]; then
    rm -rf "$base"
    say "removed $base"
else
    say "kept $base/config.json and $base/logs (--purge removes them)"
fi
