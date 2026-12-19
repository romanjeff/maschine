#!/bin/sh
# Installs bridged on the Maschine+ (as root). Safe to run again, and meant to be run again after every NI update.
#
# The release image's root filesystem (/, /etc included) is mounted read-only; only /ni (kept across NI updates) and
# /run (RAM) are writable. Hence two kinds of install:
#   install.sh                a test install (the default): the unit in /run/systemd/system, loaded by daemon-reload
#                             and started now; nothing on / changes, and the unit is gone at the next boot.
#   install.sh --persistent   the unit in /etc/systemd/system, enabled (bridged starts at every boot). / is remounted
#                             read-write for that and always remounted read-only afterwards, also when a step fails
#                             or the script is interrupted (trap); refused, with nothing changed, if / cannot be
#                             remounted read-write. A test install's unit in /run is removed (it would hide this one).
#                             An NI update may replace / and lose the unit: run it again then.
# Both:
#   - /ni/bridge/bin/bridged from $BRIDGED (default: bridged next to this script), replaced by a rename, so a
#     running bridged keeps its old file until the restart below;
#   - /ni/bridge/config.json only if there is none (the user's config is never touched), /ni/bridge/logs;
#   - daemon-reload, restart, and a check that it runs. bridged reads config.json only when it starts: after editing
#     it, systemctl restart bridged.
# POSIX sh only (busybox ash): no bash-isms, no GNU-only options.
# Tests: DESTROOT=<dir> puts every path below <dir>; SYSTEMCTL=<program> replaces systemctl, MOUNT=<program> replaces
# mount. With DESTROOT, an unset SYSTEMCTL or MOUNT is not called at all.
set -eu

persistent=no
for a in "$@"; do
    case $a in
        --persistent) persistent=yes ;;
        *) echo "usage: install.sh [--persistent]" >&2; exit 2 ;;
    esac
done

here=$(dirname "$0")
BRIDGED=${BRIDGED:-$here/bridged}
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

say() { echo "install.sh: $*"; }
die() { echo "install.sh: $*" >&2; exit 1; }

[ -f "$BRIDGED" ] || die "no bridged at $BRIDGED"
[ -n "$DESTROOT" ] || [ "$(id -u)" = 0 ] || die "run as root"

base=$DESTROOT/ni/bridge
rununit=$DESTROOT/run/systemd/system/bridged.service
etcunit=$DESTROOT/etc/systemd/system/bridged.service

# / read-write only for --persistent, and never left so: rw is "no", "trying" (the remount may have happened) or "yes".
rw=no
readonly_again() {
    [ "$rw" != no ] || return 0
    if $mount -o remount,ro /; then
        rw=no
        say "/ is read-only again"
        return 0
    fi
    echo "install.sh: could not remount / read-only; do it by hand (mount -o remount,ro /) or reboot" >&2
    return 1
}
on_exit() {
    rc=$?
    trap - EXIT
    readonly_again || [ "$rc" -ne 0 ] || rc=1
    exit "$rc"
}
if [ "$persistent" = yes ]; then
    trap on_exit EXIT
    trap 'exit 130' HUP INT TERM   # exit runs on_exit
    rw=trying
    if ! $mount -o remount,rw /; then
        rw=no
        die "could not remount / read-write; nothing installed (a test install needs no remount: install.sh)"
    fi
    rw=yes
fi

mkdir -p "$base/bin" "$base/logs"

# The program: copied next to its place, then renamed over it (atomic; a running one is not disturbed).
if ! cmp -s "$BRIDGED" "$base/bin/bridged" 2>/dev/null; then
    cp "$BRIDGED" "$base/bin/bridged.new"
    chmod 0755 "$base/bin/bridged.new"
    mv -f "$base/bin/bridged.new" "$base/bin/bridged"
    say "installed $base/bin/bridged"
fi
chmod 0755 "$base/bin/bridged"

# The config: the user's own is kept. Group audio may read and write it (the Setup plug-in).
if [ ! -e "$base/config.json" ]; then
    printf '{ "devices": [] }\n' > "$base/config.json"
    say "wrote an empty $base/config.json"
fi
chmod 0664 "$base/config.json"
chgrp audio "$base/config.json" 2>/dev/null || say "warning: no group audio for $base/config.json"

# The unit at $1: written to a temporary file and moved into place only if it differs.
write_unit() {
    mkdir -p "$(dirname "$1")"
    cat > "$1.new" <<'UNIT'
# Written by /ni/bridge install.sh; run it again after an NI update.
[Unit]
Description=bridged: USB audio devices in Maschine
After=sound.target
# Never give up restarting: at boot the clock segment may fail until /dev/shm and group audio are there.
StartLimitIntervalSec=0

[Service]
Type=simple
ExecStart=/ni/bridge/bin/bridged
Restart=always
RestartSec=2
KillMode=control-group
TimeoutStopSec=5

[Install]
WantedBy=multi-user.target
UNIT
    if cmp -s "$1.new" "$1" 2>/dev/null; then
        rm -f "$1.new"
    else
        mv -f "$1.new" "$1"
        say "wrote $1"
    fi
    chmod 0644 "$1"
}

if [ "$persistent" = yes ]; then
    write_unit "$etcunit"
    if [ -e "$rununit" ]; then
        rm -f "$rununit"
        say "removed the test install's $rununit (it would hide $etcunit until the next boot)"
    fi
    $systemctl daemon-reload
    $systemctl enable bridged.service
    readonly_again || exit 1
else
    write_unit "$rununit"
    $systemctl daemon-reload
fi
$systemctl restart bridged.service
if [ "$systemctl" = : ]; then
    say "DESTROOT without SYSTEMCTL: systemctl not called"
elif $systemctl is-active --quiet bridged.service; then
    say "bridged is running"
else
    die "bridged did not start: see journalctl -u bridged and $base/logs"
fi
if [ "$persistent" = no ]; then
    say "test install: $rununit is gone at the next boot; install.sh --persistent makes bridged start at every boot"
    [ ! -e "$etcunit" ] || say "note: $etcunit (a persistent install) is hidden by $rununit until the next boot"
fi
