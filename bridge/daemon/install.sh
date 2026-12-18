#!/bin/sh
# Installs bridged on the Maschine+ (as root). Safe to run again, and meant to be run again after every NI update
# (an update may replace /etc, never /ni):
#   - /ni/bridge/bin/bridged from $BRIDGED (default: bridged next to this script), replaced by a rename, so a
#     running bridged keeps its old file until the restart below;
#   - /ni/bridge/config.json only if there is none (the user's config is never touched), /ni/bridge/logs;
#   - /etc/systemd/system/bridged.service, then daemon-reload, enable, restart, and a check that it runs.
# POSIX sh only (busybox ash): no bash-isms.
# Tests: DESTROOT=<dir> puts every path below <dir>; SYSTEMCTL=<program> replaces systemctl. With DESTROOT and no
# SYSTEMCTL, systemctl is not called at all.
set -eu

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

say() { echo "install.sh: $*"; }
die() { echo "install.sh: $*" >&2; exit 1; }

[ -f "$BRIDGED" ] || die "no bridged at $BRIDGED"
[ -n "$DESTROOT" ] || [ "$(id -u)" = 0 ] || die "run as root"

base=$DESTROOT/ni/bridge
unitdir=$DESTROOT/etc/systemd/system
unit=$unitdir/bridged.service

mkdir -p "$base/bin" "$base/logs" "$unitdir"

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

# The unit: written to a temporary file and moved into place only if it differs.
cat > "$unit.new" <<'UNIT'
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
if cmp -s "$unit.new" "$unit" 2>/dev/null; then
    rm -f "$unit.new"
else
    mv -f "$unit.new" "$unit"
    say "wrote $unit"
fi
chmod 0644 "$unit"

$systemctl daemon-reload
$systemctl enable bridged.service
$systemctl restart bridged.service
if [ "$systemctl" = : ]; then
    say "DESTROOT without SYSTEMCTL: systemctl not called"
elif $systemctl is-active --quiet bridged.service; then
    say "bridged is running"
else
    die "bridged did not start: see journalctl -u bridged and $base/logs"
fi
