#!/bin/bash
# Build tmux 3.5a in userspace (no root): ncurses6 -> libevent -> tmux
set -e
PREFIX=/home/z/.local
BUILD=/home/z/build
mkdir -p "$PREFIX"
cd "$BUILD"

echo "=== 1/3 ncurses 6.5 ==="
[ -d ncurses-6.5 ] || tar xzf ncurses.tar.gz
cd ncurses-6.5
if [ ! -f .built ]; then
  ./configure --prefix="$PREFIX" --with-shared --enable-widec \
    --without-tests --without-debug --without-ada --disable-stripping >/dev/null
  make -j"$(nproc)" >/dev/null 2>&1
  make install >/dev/null
  touch .built
fi
cd "$BUILD"

echo "=== 2/3 libevent 2.1.12 ==="
[ -d libevent-2.1.12-stable ] || tar xzf libevent.tar.gz
cd libevent-2.1.12-stable
if [ ! -f .built ]; then
  ./configure --prefix="$PREFIX" --disable-openssl --disable-libevent-regress >/dev/null
  make -j"$(nproc)" >/dev/null 2>&1
  make install >/dev/null
  touch .built
fi
cd "$BUILD"

echo "=== 3/3 tmux 3.5a ==="
[ -d tmux-3.5a ] || tar xzf tmux.tar.gz
cd tmux-3.5a
if [ ! -f tmux ]; then
  export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig:$PKG_CONFIG_PATH"
  export CPPFLAGS="-I$PREFIX/include -I$PREFIX/include/ncursesw"
  export LDFLAGS="-L$PREFIX/lib -Wl,-rpath,$PREFIX/lib"
  ./configure --prefix="$PREFIX" >/dev/null
  make -j"$(nproc)" >/dev/null 2>&1
  make install >/dev/null
fi
"$PREFIX/bin/tmux" -V && echo BUILD_OK
