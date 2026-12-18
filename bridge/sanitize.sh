# Runs every test on the build PC itself with gcc's sanitizers; prints SANITIZERS OK last, only if all of them ran
# and nothing was reported. If a test could not run, the last line is INCOMPLETE with its name, and this fails too.
#   MSYS_NO_PATHCONV=1 wsl.exe -d Ubuntu -u root -e bash /mnt/c/<path to the repository>/bridge/sanitize.sh
# Always -e and this file: never paste its lines into wsl ... bash -c (the login shell would expand them again).
# BRIDGE_DRY_RUN=1 prints the folders and what the copy would delete, and changes nothing.
# address: memory errors, leaks and undefined behaviour. thread: data races.
# Needs g++, cmake and ninja of the PC, and the third-party sources of build.sh (BRIDGE_VENDOR). Not the Maschine+ SDK.
# Goes on after a finding. Everything is in ~/maschine-sanitize-bridge.
set -euo pipefail
# A command that ends the script under -e still leaves a FAILED line.
trap 'echo "FAILED: ${0##*/} line $LINENO (exit $?)"' ERR
unset LD_LIBRARY_PATH CC CXX CFLAGS CXXFLAGS CPPFLAGS LDFLAGS  # perhaps set for the Maschine+ SDK
HERE=$(cd "$(dirname "$0")" && pwd)
B=~/maschine-sanitize-bridge
S=$B/src
VENDOR=${BRIDGE_VENDOR:-/mnt/c/Users/rjrom/maschine/vendor}
VST3SDK=${VST3SDK:-$HOME/maschine-build/examples/build/maschine-plus/_deps/vst3sdk-src}   # as build.sh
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
fail() { echo "FAILED: $1"; exit 1; }
mkdir -p "$B/logs" "$S"

rsync -rlDx --checksum --delete "${HERE:?}/" "${S:?}/" || fail "copying sources"  # see build.sh
tests=$(sed -nE 's/^bridge_add_test\(([a-z_]+).*/\1_test/p' $S/CMakeLists.txt)
[ "$(echo "$tests" | wc -w)" = "$(ls $S/tests/*_test.cpp | wc -l)" ] || fail "not every tests/*_test.cpp has a bridge_add_test line"

bad="" skipped=""

# check <folder> <value of -fsanitize> <function that every checked file must call> [more compiler flags]
check() {
    local name=$1 kinds=$2 mark=$3 t rc log
    local flags="-fsanitize=$kinds -fno-sanitize-recover=all -fno-omit-frame-pointer ${4:-}"
    echo "===== $kinds"
    # LAB_RUN_TARGET_TOOLS=OFF: the validator would run, sanitized, as a build step (build.sh runs it).
    cmake -S $S -B $B/$name -G Ninja -DBRIDGE_VENDOR="$VENDOR" -DCMAKE_BUILD_TYPE=Release \
        -DFETCHCONTENT_SOURCE_DIR_VST3SDK=$VST3SDK -DLAB_RUN_TARGET_TOOLS=OFF \
        -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags" \
        -DCMAKE_C_FLAGS_RELEASE="-O1 -g -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O1 -g -DNDEBUG" \
        > $B/logs/$name-configure.log 2>&1 || { tail -30 $B/logs/$name-configure.log; fail "configure $name"; }
    rm -f "${B:?}/${name:?}"/*_test  # an old one must not run in place of one that was not built
    cmake --build $B/$name --target $tests > $B/logs/$name-build.log 2>&1 \
        || { grep -E -A8 'error|Error' $B/logs/$name-build.log | head -60 || true; fail "build $name"; }
    for t in $tests; do
        log=$B/logs/$name-$t.log
        # Without this, a build that lost its flags would pass.
        nm -D $B/$name/$t | grep " $mark" >/dev/null || fail "$t: missing or without sanitizer ($name)"
        # receiver_test loads the plug-in: that must be the sanitized one too.
        [ $t != receiver_test ] || nm -D $B/$name/VST3/Release/Bridge.vst3/Contents/x86_64-linux/Bridge.so \
            | grep " $mark" >/dev/null || fail "the plug-in: missing or without sanitizer ($name)"
        # Both sanitizers want fixed places in memory; the random ones of this WSL's kernel can be in their way.
        ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 TSAN_OPTIONS=exitcode=66 \
            timeout 600 setarch -R $B/$name/$t > $log 2>&1 && rc=0 || rc=$?
        # The report counts even if the program ended well, and so does an end without the test's last line.
        if [ $rc -eq 0 ] && ! grep -qE 'Sanitizer|runtime error:' $log && grep -q "^$t: 0 failed" $log; then
            echo "$t: no reports"
        elif [ $rc -eq 0 ] && grep -q "^$t: SKIPPED" $log; then
            echo "##### $(grep "^$t: SKIPPED" $log)"
            skipped="$skipped $name/$t"
        else
            echo "##### $t: exit code $rc, $log"
            grep -nE -A25 'Sanitizer|runtime error:|CHECK\(' $log | head -60 || true
            [ -s $log ] || echo "(no output)"
            bad="$bad $name/$t"
        fi
    done
}

check address address,undefined __asan_init -D_GLIBCXX_ASSERTIONS
check thread thread __tsan_init

echo "===== not checked"
echo "  bridged's main(), its libusb hotplug watcher (UsbWatcher.cpp) and the Overbridge libusb layer (ObUsbLibusb.cpp:"
echo "  overbridge_test runs the back end against a fake), and anything that needs a USB device or a sound card:"
echo "  alsa_test runs the ALSA back end and alsa-lib's AlsaPcm against ALSA's null and file PCMs and a fake, and the"
echo "  sysfs card mapping on a fake tree, but never hw:<card>, the real /sys, or the matcher's make();"
echo "  hostclock (build.sh runs it briefly); the plug-in is checked through receiver_test;"
echo "  the supervisor and workers are checked through supervisor_test, which runs them as child processes"
[ -z "$bad" ] || fail "$bad"
[ -z "$skipped" ] || { echo "INCOMPLETE: not run:$skipped"; exit 1; }
echo "SANITIZERS OK"
