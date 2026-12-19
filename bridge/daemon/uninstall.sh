#!/bin/sh
# Removes bridged from the Maschine+ (as root): stops the service, removes its units and the program.
#   - a test install's unit in /run/systemd/system: stopped and removed (no remount);
#   - a persistent install's unit in /etc/systemd/system: / is remounted read-write, the service disabled and
#     stopped, the unit removed, and / always remounted read-only afterwards (trap); if / cannot be remounted
#     read-write the unit stays and uninstall.sh fails.
# Keeps /ni/bridge/config.json and /ni/bridge/logs, unless --purge, which removes all of /ni/bridge.
# Safe to run again. POSIX sh only (busybox ash). DESTROOT, SYSTEMCTL and MOUNT as in install.sh.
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
if [ -n "${MOUNT:-}" ]; then
    mount=$MOUNT
elif [ -n "$DESTROOT" ]; then
    mount=:
else
    mount=mount
fi
say() { echo "uninstall.sh: $*"; }
die() { echo "uninstall.sh: $*" >&2; exit 1; }

[ -n "$DESTROOT" ] || [ "$(id -u)" = 0 ] || die "run as root"

base=$DESTROOT/ni/bridge
rununit=$DESTROOT/run/systemd/system/bridged.service
etcunit=$DESTROOT/etc/systemd/system/bridged.service

rw=no   # as in install.sh: "no", "trying" or "yes"
readonly_again() {
    [ "$rw" != no ] || return 0
    if $mount -o remount,ro /; then
        rw=no
        say "/ is read-only again"
        return 0
    fi
    echo "uninstall.sh: could not remount / read-only; do it by hand (mount -o remount,ro /) or reboot" >&2
    return 1
}
on_exit() {
    rc=$?
    trap - EXIT
    readonly_again || [ "$rc" -ne 0 ] || rc=1
    exit "$rc"
}

removed=no
if [ -e "$etcunit" ]; then
    trap on_exit EXIT
    trap 'exit 130' HUP INT TERM
    rw=trying
    if ! $mount -o remount,rw /; then
        rw=no
        die "could not remount / read-write: $etcunit stays"
    fi
    rw=yes
    $systemctl disable --now bridged.service || say "warning: systemctl disable failed"
    rm -f "$etcunit"
    readonly_again || exit 1
    say "removed $etcunit"
    removed=yes
fi
if [ -e "$rununit" ]; then
    $systemctl stop bridged.service || say "warning: systemctl stop failed"
    rm -f "$rununit"
    say "removed $rununit"
    removed=yes
fi
[ "$removed" = no ] || $systemctl daemon-reload || true
rm -f "$base/bin/bridged" "$base/bin/bridged.new"
[ -d "$base/bin" ] && rmdir "$base/bin" 2>/dev/null || true

if [ "$purge" = yes ]; then
    rm -rf "$base"
    say "removed $base"
else
    say "kept $base/config.json and $base/logs (--purge removes them)"
fi
