# Builds and tests both spikes in WSL: bash build-spikes.sh   (THROWAWAY)
set -e
unset LD_LIBRARY_PATH; . ~/maschine-plus-sdk/environment-setup-goldmont-64-poky-linux
R() { $SDKTARGETSYSROOT/lib/ld-linux-x86-64.so.2 --library-path "$X$SDKTARGETSYSROOT/lib:$SDKTARGETSYSROOT/usr/lib" "$@"; }
for n in "pad-tap PadTap taptest" "bus-probe BusProbe bustest"; do
  set -- $n; B=~/maschine-build/$1
  export PADTAP_LOG_DIR=/tmp/$1-log BUSPROBE_LOG_DIR=/tmp/$1-log; rm -rf /tmp/$1-log; mkdir -p /tmp/$1-log
  cmake -S /mnt/c/Users/rjrom/maschine/spikes/$1 -B $B -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$OECORE_NATIVE_SYSROOT/usr/share/cmake/OEToolchainConfig.cmake -DFETCHCONTENT_SOURCE_DIR_VST3SDK=$HOME/maschine-build/examples/build/maschine-plus/_deps/vst3sdk-src > /tmp/$1.cfg 2>&1 || { tail -30 /tmp/$1.cfg; exit 1; }
  cmake --build $B > /tmp/$1.build 2>&1 || { grep -iE -A6 'error|FAIL' /tmp/$1.build | head -60; tail -25 /tmp/$1.build; exit 1; }
  grep -E 'warning|Result:|tests (passed|failed)' /tmp/$1.build || true
  so=$B/VST3/Release/$2.vst3/Contents/x86_64-linux/$2.so
  objdump -T $so | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1; objdump -p $so | grep NEEDED
  t=$(find $B -name $3 -type f | head -1); f=$(find $B -name 'libusb-1.0.so.0' | head -1)
  [ -n "$f" ] && X="$(dirname $f):"
  rm -rf /tmp/$1-log/*; echo "##### $3"; R $t $so
  if [ $1 = pad-tap ]; then
    U=/root/maschine-img/rootfs/lib/libusb-1.0.so.0.2.0; sha256sum $U; mkdir -p /tmp/ulib; cp $U /tmp/ulib/libusb-1.0.so.0.2.0; cp -L /root/maschine-img/rootfs/lib/libudev.so.1 /tmp/ulib/
    echo "##### real libusb"; $SDKTARGETSYSROOT/lib/ld-linux-x86-64.so.2 --library-path /tmp/ulib:$SDKTARGETSYSROOT/lib:$SDKTARGETSYSROOT/usr/lib $(find $B -name realusb -type f | head -1) /tmp/ulib/libusb-1.0.so.0.2.0 $so 0x1bd08
  fi
  cat $(ls /tmp/$1-log/* | head -1) | head -50
done
