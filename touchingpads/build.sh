# Builds TouchingPads and runs everything in WSL; prints ALL OK last, only if all passed.
#   MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/Users/rjrom/maschine/touchingpads/build.sh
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

cmake -S $S -B $B -DLAB_DIR=$VENDOR -G Ninja -DCMAKE_BUILD_TYPE=Release \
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
glibc=$(objdump -T $so | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)
echo "newest glibc symbol: $glibc (limit GLIBC_2.35)"
[ "$(printf '%s\nGLIBC_2.35\n' "$glibc" | sort -V | tail -1)" = GLIBC_2.35 ] || fail "glibc newer than 2.35"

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
