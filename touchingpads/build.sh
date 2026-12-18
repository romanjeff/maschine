# Builds TouchingPads and runs everything in WSL; prints ALL OK last, only if all passed.
#   MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/<path to the repository>/touchingpads/build.sh
# Stops at the first failure and shows the relevant log. Logs stay in $B/logs.
set -u
unset LD_LIBRARY_PATH
. ~/maschine-plus-sdk/environment-setup-goldmont-64-poky-linux
HERE=$(cd "$(dirname "$0")" && pwd)
B=~/maschine-build/touchingpads
S=~/maschine-build/touchingpads-src
mkdir -p $B/logs $S
fail() { echo "FAILED: $1"; exit 1; }
# Runs a program built for the device with the SDK's own loader and libraries.
R() { $SDKTARGETSYSROOT/lib/ld-linux-x86-64.so.2 --library-path "$SDKTARGETSYSROOT/lib:$SDKTARGETSYSROOT/usr/lib" "$@"; }

# Build from a WSL-side copy: file times on /mnt/c are unreliable, so ninja could miss an edit.
# Compare contents; do not keep times, so a changed file gets a new time and an unchanged one keeps its old one.
rsync -rlD --checksum --delete "$HERE/" $S/ || fail "copying sources"
VENDOR=$(cd "$HERE/../vendor/maschine-plus-sdk-examples" && pwd)

# For the log's first line: which commit this is, and whether the plug-in's files differ from it.
git=$(git -C "$HERE" rev-parse --short HEAD 2>/dev/null) || git="unknown commit"
[ -z "$(git -C "$HERE" -c core.autocrlf=true status --porcelain -- . 2>/dev/null)" ] || git="$git with changes"

cmake -S $S -B $B -DLAB_DIR=$VENDOR -DTP_GIT="$git" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=$OECORE_NATIVE_SYSROOT/usr/share/cmake/OEToolchainConfig.cmake \
    -DFETCHCONTENT_SOURCE_DIR_VST3SDK=$HOME/maschine-build/examples/build/maschine-plus/_deps/vst3sdk-src \
    > $B/logs/configure.log 2>&1 || { tail -30 $B/logs/configure.log; fail configure; }

# Our own sources build with -Werror (see CMakeLists.txt), so a warning fails the build every time.
# The validator also runs as the last step of building the plug-in; a failed test fails the build.
rm -f $B/bin/Release/*_test   # a test removed from CMake must not keep running
cmake --build $B > $B/logs/build.log 2>&1 || { grep -iE -B2 -A8 'error|FAILED' $B/logs/build.log | head -80; tail -25 $B/logs/build.log; fail build; }

so=$B/VST3/Release/TouchingPads.vst3/Contents/x86_64-linux/TouchingPads.so
[ -f "$so" ] || fail "no plug-in at $so"
# Run the validator again here: the build step runs it only when the plug-in was rebuilt.
R $B/bin/Release/validator $B/VST3/Release/TouchingPads.vst3 > $B/logs/validator.log 2>&1 \
    || { grep -iE -B3 -A3 'fail' $B/logs/validator.log | head -40; fail validator; }
grep -E 'tests (passed|failed)' $B/logs/validator.log
grep -q ' 0 tests failed' $B/logs/validator.log || fail "validator did not report 0 failed"
probe=$B/bin/Release/midilink_probe
[ -f "$probe" ] || fail "no midilink_probe at $probe"
# newest <file> <symbol prefix> <limit>: the device has no newer ones.
newest() {
    local found=$(objdump -T $1 | grep -o "$2_[0-9.]*" | sort -uV | tail -1)
    echo "$(basename $1): newest $2 symbol: $found (limit $2_$3)"
    [ "$(printf '%s\n%s\n' "$found" "$2_$3" | sort -V | tail -1)" = "$2_$3" ] || fail "$found is newer than $2_$3"
}
for file in $so $probe; do
    newest $file GLIBC 2.35
    newest $file GLIBCXX 3.4.29
done
# It must not send anything by mistake.
for wrong in "--send" "--send 0 17 1 1" "--send 0 1 1 128" "--send 0 1 1" "5 --send 0 1 1 1 1" "x" "5 6" "--sned 0 1 1 1"; do
    R $probe $wrong > /dev/null 2>&1
    [ $? = 2 ] || fail "midilink_probe accepts '$wrong'"
done
grep -q "TouchingPads %s (%s) started" $so && grep -qF "$git" $so || fail "the plug-in does not say which commit it is"

n=0
for t in $(find $B/bin/Release -name '*_test' -type f | sort); do
    echo "##### $(basename $t)"
    R $t $so > $B/logs/$(basename $t).log 2>&1; rc=$?
    cat $B/logs/$(basename $t).log
    [ $rc -eq 0 ] || fail "$(basename $t)"
    n=$((n + 1))
done
[ $n -gt 0 ] || fail "no tests found"
echo "ALL OK"
