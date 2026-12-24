#!/bin/sh
# cc-once.sh: a compiler driver that compiles each source file once.
#
# The test rules hand the compiler whole lists of .c files, so a file of the
# core is compiled again for each suite. That is too slow with sanitizers.
# This wrapper turns every "x.c" argument into an object in $CC_ONCE_DIR and
# links those. The directory must be emptied when sources or flags change:
# nothing here looks at time stamps (`make asan` empties it at the start).
set -eu
cc=${CC_ONCE_CC:-cc}
dir=${CC_ONCE_DIR:?set CC_ONCE_DIR to an object directory}
mkdir -p "$dir"

flags='' srcs='' libs='' out='' compile=0 want_out=0
for a in "$@"; do
    if [ $want_out = 1 ]; then out=$a; want_out=0; continue; fi
    case $a in
        -o) want_out=1 ;;
        -c) compile=1 ;;
        -l*) libs="$libs $a" ;;
        *.c|*.o) srcs="$srcs $a" ;;
        # keep the quotes of -DFDX_VERSION="1.2"
        *) flags="$flags '$a'" ;;
    esac
done

one() { # one SOURCE: print the object, compiling it when it is not there yet
    case $1 in *.o) echo "$1"; return ;; esac
    obj=$dir/$(echo "$1" | tr '/' '_').o
    if [ ! -f "$obj" ]; then
        # two suites may need the same file at once: rename when complete
        eval "$cc $flags -MF '$obj.d' -c -o '$obj.$$' '$1'"
        mv "$obj.$$" "$obj"
    fi
    echo "$obj"
}

objs=''
for s in $srcs; do
    o=$(one "$s")
    objs="$objs $o"
done
if [ $compile = 1 ]; then
    cp $objs "$out"
else
    eval "$cc $flags -o '$out' $objs $libs"
fi
