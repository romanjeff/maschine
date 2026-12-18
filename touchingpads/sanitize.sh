# Runs every test on the build PC itself with gcc's sanitizers; prints SANITIZERS OK last, only if all of them ran
# and nothing was reported. If a test could not run, the last line is INCOMPLETE with its name, and this fails too.
#   MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/<path to the repository>/touchingpads/sanitize.sh
# address: memory errors, leaks and undefined behaviour. thread: data races.
# Needs g++, cmake and libasound2-dev of the PC, and the VST3 SDK that build.sh uses. Not the Maschine+ SDK: this
# does not test the plug-in for the device. Goes on after a finding. Everything is in ~/maschine-sanitize.
set -u
unset LD_LIBRARY_PATH CC CXX CFLAGS CXXFLAGS CPPFLAGS LDFLAGS  # perhaps set for the Maschine+ SDK
HERE=$(cd "$(dirname "$0")" && pwd)
B=~/maschine-sanitize
S=$B/src
fail() { echo "FAILED: $1"; exit 1; }
mkdir -p $B/logs $S

rsync -rlD --checksum --delete "$HERE/" $S/ || fail "copying sources"  # see build.sh
VENDOR=$(cd "$HERE/../vendor/maschine-plus-sdk-examples" && pwd -P) || fail "no NI examples"
tests=$(sed -nE 's/^tp_add_test\(([a-z]+).*/\1_test/p' $S/CMakeLists.txt)
[ "$(echo "$tests" | wc -w)" = "$(ls $S/tests/*_test.cpp | wc -l)" ] || fail "not every tests/*_test.cpp has a tp_add_test line"

# These two unload the plug-in, and its Hub stays behind on purpose (see Hub.h). Nothing in memory leads to it then,
# so it would count as a leak. In hub_test and pluginmidi_test leaks of the Hub do count.
leaks_unchecked=" hook_test plugin_test "

bad="" skipped=""

# check <folder> <value of -fsanitize> <function that every checked file must call> [more compiler flags]
check() {
    local name=$1 kinds=$2 mark=$3 t rc log options
    local flags="-fsanitize=$kinds -fno-sanitize-recover=all -fno-omit-frame-pointer ${4:-}"
    local so=$B/$name/VST3/Release/TouchingPads.vst3/Contents/x86_64-linux/TouchingPads.so
    echo "===== $kinds"
    cmake -S $S -B $B/$name -DLAB_DIR="$VENDOR" -DLAB_RUN_TARGET_TOOLS=OFF -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags" \
        -DCMAKE_C_FLAGS_RELEASE="-O1 -g -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O1 -g -DNDEBUG" \
        -DFETCHCONTENT_SOURCE_DIR_VST3SDK=$HOME/maschine-build/examples/build/maschine-plus/_deps/vst3sdk-src \
        > $B/logs/$name-configure.log 2>&1 || { tail -30 $B/logs/$name-configure.log; fail "configure $name"; }
    rm -f $B/$name/bin/Release/*_test  # an old one must not run in place of one that was not built
    cmake --build $B/$name -j"$(nproc)" --target $tests > $B/logs/$name-build.log 2>&1 \
        || { grep -E -A8 'error|Error' $B/logs/$name-build.log | head -60; fail "build $name"; }
    for t in $tests; do
        log=$B/logs/$name-$t.log
        options=""
        case "$leaks_unchecked" in *" $t "*) options=":detect_leaks=0" ;; esac
        # Without this, a build that lost its flags would pass.
        nm -D $B/$name/bin/Release/$t | grep -q " $mark" && nm -D $so | grep -q " $mark" \
            || fail "$t or the plug-in: missing or without sanitizer ($name)"
        # Both sanitizers want fixed places in memory; the random ones of this WSL's kernel can be in their way.
        ASAN_OPTIONS=detect_leaks=1$options UBSAN_OPTIONS=print_stacktrace=1 TSAN_OPTIONS=exitcode=66 \
            timeout 600 setarch -R $B/$name/bin/Release/$t $so > $log 2>&1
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
echo "  address: leaks in${leaks_unchecked% }: the Hub stays behind on purpose when the plug-in is unloaded"
echo "  io/MidiLink.cpp beyond opening it: this PC has no ALSA sequencer"
[ -z "$bad" ] || fail "$bad"
[ -z "$skipped" ] || { echo "INCOMPLETE: not run:$skipped"; exit 1; }
echo "SANITIZERS OK"
