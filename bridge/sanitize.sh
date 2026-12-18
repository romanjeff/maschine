# Runs every test on the build PC itself with gcc's sanitizers; prints SANITIZERS OK last, only if all of them ran
# and nothing was reported. If a test could not run, the last line is INCOMPLETE with its name, and this fails too.
#   MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/<path to the repository>/bridge/sanitize.sh
# address: memory errors, leaks and undefined behaviour. thread: data races.
# Needs g++, cmake and ninja of the PC, and the third-party sources of build.sh (BRIDGE_VENDOR). Not the Maschine+ SDK.
# Goes on after a finding. Everything is in ~/maschine-sanitize-bridge.
set -u
unset LD_LIBRARY_PATH CC CXX CFLAGS CXXFLAGS CPPFLAGS LDFLAGS  # perhaps set for the Maschine+ SDK
HERE=$(cd "$(dirname "$0")" && pwd)
B=~/maschine-sanitize-bridge
S=$B/src
VENDOR=${BRIDGE_VENDOR:-/mnt/c/Users/rjrom/maschine/vendor}
VST3SDK=${VST3SDK:-$HOME/maschine-build/examples/build/maschine-plus/_deps/vst3sdk-src}   # as build.sh
fail() { echo "FAILED: $1"; exit 1; }
mkdir -p $B/logs $S

rsync -rlD --checksum --delete "$HERE/" $S/ || fail "copying sources"  # see build.sh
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
    rm -f $B/$name/*_test  # an old one must not run in place of one that was not built
    cmake --build $B/$name --target $tests > $B/logs/$name-build.log 2>&1 \
        || { grep -E -A8 'error|Error' $B/logs/$name-build.log | head -60; fail "build $name"; }
    for t in $tests; do
        log=$B/logs/$name-$t.log
        # Without this, a build that lost its flags would pass.
        nm -D $B/$name/$t | grep -q " $mark" || fail "$t: missing or without sanitizer ($name)"
        # receiver_test loads the plug-in: that must be the sanitized one too.
        [ $t != receiver_test ] || nm -D $B/$name/VST3/Release/Bridge.vst3/Contents/x86_64-linux/Bridge.so \
            | grep -q " $mark" || fail "the plug-in: missing or without sanitizer ($name)"
        # Both sanitizers want fixed places in memory; the random ones of this WSL's kernel can be in their way.
        ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 TSAN_OPTIONS=exitcode=66 \
            timeout 600 setarch -R $B/$name/$t > $log 2>&1
        rc=$?
        # The report counts even if the program ended well, and so does an end without the test's last line.
        if [ $rc -eq 0 ] && ! grep -qE 'Sanitizer|runtime error:' $log && grep -q "^$t: 0 failed" $log; then
            echo "$t: no reports"
        elif [ $rc -eq 0 ] && grep -q "^$t: SKIPPED" $log; then
            echo "##### $(grep "^$t: SKIPPED" $log)"
            skipped="$skipped $name/$t"
        else
            echo "##### $t: exit code $rc, $log"
            grep -nE -A25 'Sanitizer|runtime error:|CHECK\(' $log | head -60
            [ -s $log ] || echo "(no output)"
            bad="$bad $name/$t"
        fi
    done
}

check address address,undefined __asan_init -D_GLIBCXX_ASSERTIONS
check thread thread __tsan_init

echo "===== not checked"
echo "  bridged's main(), its libusb hotplug watcher (UsbWatcher.cpp) and the Overbridge libusb layer (ObUsbLibusb.cpp:"
echo "  overbridge_test runs the back end against a fake), and anything that needs a USB device or ALSA;"
echo "  hostclock (build.sh runs it briefly); the plug-in is checked through receiver_test;"
echo "  the supervisor and workers are checked through supervisor_test, which runs them as child processes"
[ -z "$bad" ] || fail "$bad"
[ -z "$skipped" ] || { echo "INCOMPLETE: not run:$skipped"; exit 1; }
echo "SANITIZERS OK"
