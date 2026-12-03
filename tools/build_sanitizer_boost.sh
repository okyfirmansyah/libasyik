#!/bin/sh
# Builds the Boost libraries libasyik needs for AddressSanitizer or
# ThreadSanitizer: Boost.Context must use ucontext and tell the sanitizer about
# every stack switch, which the normal build does not do.
#
#   tools/build_sanitizer_boost.sh address|thread PREFIX [BOOST_SOURCE_DIR]
#
# Then: cmake -DLIBASYIK_SANITIZER=address -DCMAKE_PREFIX_PATH=PREFIX ...
# Run the tests with ASLR off, or old sanitizers fail at random on new kernels:
#   ASAN_OPTIONS=detect_leaks=0 setarch x86_64 -R tests/libasyik_test
#   tools/test_each.sh tests/libasyik_test          # TSan, sets the options
#
# ThreadSanitizer needs GCC 10+ or Clang 9+ (fiber API): TOOLSET=gcc-10, and
# CMAKE_CXX_COMPILER=g++-10 for libasyik. JOBS sets the number of build jobs.
set -eu
BOOST_VERSION=1.92.0
san=${1:?address or thread}; prefix=${2:?install prefix}; src=${3:-}
case $san in
  address) def=BOOST_USE_ASAN ;;
  thread) def=BOOST_USE_TSAN ;;
  *) echo "unknown sanitizer: $san" >&2; exit 2 ;;
esac
extra=
if [ "$san" = thread ]; then
  extra=" --include=$(cd "$(dirname "$0")" && pwd)/tsan_gcc10.hpp"
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
if [ -z "$src" ]; then
  u=$(echo $BOOST_VERSION | tr . _)
  wget -q -O "$tmp/boost.tgz" "https://archives.boost.io/release/$BOOST_VERSION/source/boost_$u.tar.gz"
  tar -xzf "$tmp/boost.tgz" -C "$tmp"
  src=$tmp/boost_$u
fi
cd "$src"
[ -x ./b2 ] || ./bootstrap.sh >/dev/null
./b2 -j"${JOBS:-4}" -d0 --build-dir="$tmp/build" --prefix="$prefix" \
  variant=debug link=static context-impl=ucontext toolset="${TOOLSET:-gcc}" \
  define=BOOST_USE_UCONTEXT define=$def \
  cxxflags="-std=c++11 -fsanitize=$san -fno-omit-frame-pointer -g -O1$extra" \
  linkflags="-fsanitize=$san" \
  --with-fiber --with-context --with-atomic --with-date_time \
  --with-filesystem --with-url install
