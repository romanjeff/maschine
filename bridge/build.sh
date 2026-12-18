# Builds the bridge and runs everything in WSL; prints ALL OK last, only if all passed.
#   MSYS_NO_PATHCONV=1 wsl.exe -d Ubuntu -u root -e bash /mnt/c/<path to the repository>/bridge/build.sh
# Always -e and this file: never paste its lines into wsl ... bash -c (the login shell would expand them again).
# BRIDGE_DRY_RUN=1 prints the folders and what the copy would delete, and changes nothing.
# Stops at the first failure and shows the relevant log. Logs stay in $B/logs.
# Third-party sources come from BRIDGE_VENDOR (default: /mnt/c/Users/rjrom/maschine/vendor, git-ignored).
set -euo pipefail
# A command that ends the script under -e (also inside the sourced SDK script) still leaves a FAILED line.
trap 'echo "FAILED: ${0##*/} line $LINENO (exit $?)"' ERR
unset LD_LIBRARY_PATH
set +u  # the SDK script reads unset variables
. ~/maschine-plus-sdk/environment-setup-goldmont-64-poky-linux
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
B=~/maschine-build/bridge
S=~/maschine-build/bridge-src
VENDOR=${BRIDGE_VENDOR:-/mnt/c/Users/rjrom/maschine/vendor}
# Writes and deletes only in our own build folders under $HOME (CLAUDE.md WSL rules): refuses an empty variable,
# '/', a top-level folder, '..' and anything outside $HOME/maschine-*.
[ "${HOME:?}" != / ] || { echo "FAILED: HOME is /"; exit 1; }
safe_dir() {
    case "${1:?}" in *..*) echo "FAILED: refusing folder with '..': $1"; exit 1 ;; esac
    case "$1" in "$HOME"/maschine-?*) ;; *) echo "FAILED: refusing folder outside $HOME/maschine-*: $1"; exit 1 ;; esac
    # Also where it really leads: a symlinked ~/maschine-* (or a link inside it) must not take rsync --delete
    # somewhere else, least of all into /mnt.
    local real home
    real=$(realpath -m -- "$1") || { echo "FAILED: cannot resolve $1"; exit 1; }
    home=$(realpath -m -- "$HOME") || { echo "FAILED: cannot resolve HOME"; exit 1; }
    case "${real:?}" in /mnt/*|/mnt) echo "FAILED: $1 resolves into /mnt: $real"; exit 1 ;; esac
    case "$real" in "${home:?}"/maschine-?*) ;; *) echo "FAILED: $1 resolves outside $home/maschine-*: $real"; exit 1 ;; esac
}
[ -f "${HERE:?}/CMakeLists.txt" ] && [ -f "$HERE/build.sh" ] || { echo "FAILED: HERE is not the bridge folder: $HERE"; exit 1; }
safe_dir "$B"; safe_dir "$S"
# BRIDGE_DRY_RUN=1: print the folders and what the copy would delete, change nothing, stop.
if [ "${BRIDGE_DRY_RUN:-0}" = 1 ]; then
    echo "HERE=$HERE"; echo "B=$B"; echo "S=$S"
    rsync -rlDx --checksum --delete -n -i "${HERE:?}/" "${S:?}/" | grep '^\*deleting' || echo "(nothing would be deleted)"
    echo "DRY RUN OK"; exit 0
fi
mkdir -p "$B/logs" "$S"
fail() { echo "FAILED: $1"; exit 1; }
# Runs a program built for the device with the SDK's own loader and libraries.
R() { $SDKTARGETSYSROOT/lib/ld-linux-x86-64.so.2 --library-path "$SDKTARGETSYSROOT/lib:$SDKTARGETSYSROOT/usr/lib" "$@"; }

# Build from a WSL-side copy: file times on /mnt/c are unreliable, so ninja could miss an edit.
rsync -rlDx --checksum --delete "${HERE:?}/" "${S:?}/" || fail "copying sources"
[ -f "$VENDOR/libsamplerate/libsamplerate-0.2.2/src/samplerate.c" ] || fail "no libsamplerate in $VENDOR"

# The VST3 SDK: the checkout that NI's examples fetched (as touchingpads/build.sh), so no network is needed.
VST3SDK=${VST3SDK:-$HOME/maschine-build/examples/build/maschine-plus/_deps/vst3sdk-src}
[ -f "$VST3SDK/CMakeLists.txt" ] || fail "no VST3 SDK at $VST3SDK (build NI's examples once, or set VST3SDK)"

cmake -S $S -B $B -DBRIDGE_VENDOR="$VENDOR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=$OECORE_NATIVE_SYSROOT/usr/share/cmake/OEToolchainConfig.cmake \
    -DFETCHCONTENT_SOURCE_DIR_VST3SDK=$VST3SDK \
    > $B/logs/configure.log 2>&1 || { tail -30 $B/logs/configure.log; fail configure; }

rm -f "${B:?}"/*_test   # a test removed from CMake must not keep running
cmake --build $B > $B/logs/build.log 2>&1 || { grep -iE -B2 -A8 'error|FAILED' $B/logs/build.log | head -80 || true; tail -25 $B/logs/build.log; fail build; }

# newest <file> <symbol prefix> <limit> [required]: the device has no newer ones. With "required", a file that has
# no symbol of that kind fails: a C++ program without any GLIBCXX symbol means the check read the wrong thing.
newest() {
    local found=$(objdump -T $1 | grep -o "$2_[0-9.]*" | sort -uV | tail -1)
    echo "$(basename $1): newest $2 symbol: $found (limit $2_$3)"
    if [ -z "$found" ]; then
        [ "${4:-}" != required ] || fail "$(basename $1) has no $2 symbol at all"
        return 0
    fi
    [ "$(printf '%s\n%s\n' "$found" "$2_$3" | sort -V | tail -1)" = "$2_$3" ] || fail "$found is newer than $2_$3"
}
bridged=$B/bridged
[ -f "$bridged" ] || fail "no bridged at $bridged"
newest $bridged GLIBC 2.35 required
newest $bridged GLIBCXX 3.4.29 required

# The plug-ins (one library, Bridge.vst3) and the PC host.
vst3=$B/VST3/Release/Bridge.vst3
so=$vst3/Contents/x86_64-linux/Bridge.so
[ -f "$so" ] || fail "no plug-in at $so"
for file in $so $B/hostclock; do
    newest $file GLIBC 2.35 required
    newest $file GLIBCXX 3.4.29 required
done
# Global constraint and ruling 6: no libusb, no ALSA, no libsamplerate, nothing of bridged in a plug-in.
objdump -p $so | grep -E 'NEEDED.*(usb|asound|samplerate)' && fail "the plug-in needs libusb, ALSA or libsamplerate"
# The plug-in is stripped, so its symbols cannot tell: its link command does (and must name bridge_shm, or this
# check read the wrong line).
link=$(ninja -C $B -t commands Bridge | grep -- "-o VST3/Release/Bridge.vst3/Contents/x86_64-linux/Bridge.so" || true)
# grep >/dev/null, not grep -q: with pipefail, -q stops reading early and the SIGPIPE of the writer fails the pipe.
echo "$link" | grep libbridge_shm.a >/dev/null || fail "no link command of the plug-in found"
echo "$link" | grep -oE 'lib(samplerate_static|bridge_dsp|bridge_engine|bridge_daemon|bridge_sim|bridge_ob|bridge_alsa)\.a|-l(usb|asound)[^ ]*' \
    && fail "the plug-in links resampler, USB, ALSA or bridged code"
# A "unique" (STB_GNU_UNIQUE) symbol pins a library in memory for good: a host that unloads and loads the plug-in
# again would keep the old copy (and its counter). None may be left.
readelf -W --dyn-syms $so | grep " UNIQUE " >/dev/null && fail "the plug-in has STB_GNU_UNIQUE symbols: it can never be unloaded"
# Run the validator again here: the build step runs it only when the plug-in was rebuilt.
R $B/bin/Release/validator $vst3 > $B/logs/validator.log 2>&1 \
    || { grep -iE -B3 -A3 'fail' $B/logs/validator.log | head -40 || true; fail validator; }
grep -E 'tests (passed|failed)' $B/logs/validator.log | tail -1 || true
grep ' 0 tests failed' $B/logs/validator.log >/dev/null || fail "validator did not report 0 failed"
# hostclock, briefly, with no bridge on this PC: it loads the plug-in twice, paces in real time, writes the WAV.
hc=$(BRIDGE_SHM_DIR=$B/logs BRIDGE_DIR=/nonexistent R $B/hostclock $vst3 0.5 $B/logs/hostclock.wav --rate 48000 2>&1) \
    || { echo "$hc"; fail hostclock; }
echo "$hc"
echo "$hc" | grep "status 'not installed'" >/dev/null && echo "$hc" | grep "max difference between the instances: 0$" >/dev/null \
    || fail "hostclock did not report 'not installed' and no difference"
[ "$(stat -c %s $B/logs/hostclock.wav)" = $((44 + 188 * 128 * 16)) ] || fail "hostclock.wav has the wrong size"
out=$(R $bridged --version) || fail "bridged does not run"
echo "$out"
case "$out" in "bridged "*) ;; *) fail "bridged does not print its version" ;; esac

n=0
for t in $(find $B -maxdepth 1 -name '*_test' -type f | sort); do
    echo "##### $(basename $t)"
    R $t > $B/logs/$(basename $t).log 2>&1 && rc=0 || rc=$?
    cat $B/logs/$(basename $t).log
    [ $rc -eq 0 ] || fail "$(basename $t)"
    n=$((n + 1))
done
[ $n -gt 0 ] || fail "no tests found"
echo "ALL OK"
