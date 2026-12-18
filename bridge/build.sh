# Builds the bridge and runs everything in WSL; prints ALL OK last, only if all passed.
#   MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/<path to the repository>/bridge/build.sh
# Stops at the first failure and shows the relevant log. Logs stay in $B/logs.
# Third-party sources come from BRIDGE_VENDOR (default: /mnt/c/Users/rjrom/maschine/vendor, git-ignored).
set -u
unset LD_LIBRARY_PATH
. ~/maschine-plus-sdk/environment-setup-goldmont-64-poky-linux
HERE=$(cd "$(dirname "$0")" && pwd)
B=~/maschine-build/bridge
S=~/maschine-build/bridge-src
VENDOR=${BRIDGE_VENDOR:-/mnt/c/Users/rjrom/maschine/vendor}
mkdir -p $B/logs $S
fail() { echo "FAILED: $1"; exit 1; }
# Runs a program built for the device with the SDK's own loader and libraries.
R() { $SDKTARGETSYSROOT/lib/ld-linux-x86-64.so.2 --library-path "$SDKTARGETSYSROOT/lib:$SDKTARGETSYSROOT/usr/lib" "$@"; }

# Build from a WSL-side copy: file times on /mnt/c are unreliable, so ninja could miss an edit.
rsync -rlD --checksum --delete "$HERE/" $S/ || fail "copying sources"
[ -f "$VENDOR/libsamplerate/libsamplerate-0.2.2/src/samplerate.c" ] || fail "no libsamplerate in $VENDOR"

cmake -S $S -B $B -DBRIDGE_VENDOR="$VENDOR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=$OECORE_NATIVE_SYSROOT/usr/share/cmake/OEToolchainConfig.cmake \
    > $B/logs/configure.log 2>&1 || { tail -30 $B/logs/configure.log; fail configure; }

rm -f $B/*_test   # a test removed from CMake must not keep running
cmake --build $B > $B/logs/build.log 2>&1 || { grep -iE -B2 -A8 'error|FAILED' $B/logs/build.log | head -80; tail -25 $B/logs/build.log; fail build; }

# newest <file> <symbol prefix> <limit>: the device has no newer ones.
newest() {
    local found=$(objdump -T $1 | grep -o "$2_[0-9.]*" | sort -uV | tail -1)
    echo "$(basename $1): newest $2 symbol: $found (limit $2_$3)"
    [ -n "$found" ] || return 0   # a program may use no symbol of that kind
    [ "$(printf '%s\n%s\n' "$found" "$2_$3" | sort -V | tail -1)" = "$2_$3" ] || fail "$found is newer than $2_$3"
}
bridged=$B/bridged
[ -f "$bridged" ] || fail "no bridged at $bridged"
newest $bridged GLIBC 2.35
newest $bridged GLIBCXX 3.4.29
out=$(R $bridged --version) || fail "bridged does not run"
echo "$out"
case "$out" in "bridged "*) ;; *) fail "bridged does not print its version" ;; esac

n=0
for t in $(find $B -maxdepth 1 -name '*_test' -type f | sort); do
    echo "##### $(basename $t)"
    R $t > $B/logs/$(basename $t).log 2>&1; rc=$?
    cat $B/logs/$(basename $t).log
    [ $rc -eq 0 ] || fail "$(basename $t)"
    n=$((n + 1))
done
[ $n -gt 0 ] || fail "no tests found"
echo "ALL OK"
