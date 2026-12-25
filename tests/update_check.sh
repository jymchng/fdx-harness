#!/bin/sh
# update_check.sh: `fdx update` against a stand-in for GitHub. A fake `curl`
# serves the answers from a folder; nothing leaves the machine.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
FDX=${FDX:-$here/fdx}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/bin" "$work/site" "$work/pack" "$work/home"
fails=0

cat > "$work/bin/curl" <<'C'
#!/bin/sh
url= out=
while [ $# -gt 0 ]; do
    case "$1" in https://*) url=$1 ;; -o) out=$2; shift ;; esac
    shift
done
echo "$url" >> "$SITE/asked"
case "$url" in
    */releases/latest) f=latest.json ;;
    */releases/tags/*) f=${url##*/}.json ;;
    */releases\?per_page=*) f=list.json ;;
    */download/*) f=${url##*/download/}; f=$(echo "$f" | tr / -) ;;
    *) f=none ;;
esac
[ -f "$SITE/$f" ] || { echo "curl: (22) The requested URL returned error: 404" >&2; exit 22; }
if [ -n "$out" ]; then cp "$SITE/$f" "$out"; else cat "$SITE/$f"; fi
C
chmod +x "$work/bin/curl"

case $(uname -s) in Darwin) os=darwin ;; *) os=linux ;; esac
case $(uname -m) in x86_64|amd64) arch=x64 ;; *) arch=arm64 ;; esac
file=fdx-$os-$arch.tar.gz
base=https://github.com/jymchng/fdx-harness/releases/download
now=$("$FDX" --version | sed 's/^fdx //')

sha() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1"; else shasum -a 256 "$1"; fi; }
asset() { printf '{"name":"%s","state":"uploaded","browser_download_url":"%s/%s/%s"}' "$2" "$base" "$1" "$2"; }

# release TAG yes|no: its JSON, and with yes also the file for this platform
release() {
    printf '{"tag_name":"%s","draft":false,"prerelease":false,"assets":[' "$1"
    if [ "$2" = yes ]; then
        printf '#!/bin/sh\necho "fdx %s"\n' "${1#v}" > "$work/pack/fdx"
        cp "$work/pack/fdx" "$work/pack/fdx-session"
        tar -czf "$work/site/$1-$file" -C "$work/pack" fdx fdx-session
        echo "$(sha "$work/site/$1-$file" | cut -d' ' -f1)  $file" > "$work/site/$1-SHA256SUMS"
        asset "$1" "$file"; printf ,
    fi
    asset "$1" SHA256SUMS
    printf ']}'
}
clear_site() { rm -rf "$work/site"; mkdir "$work/site"; }

# try NAME CODE INSTALLED TEXT ARG...: run, compare the exit code and the
# version that is installed then ("" = none), look for TEXT
try() {
    name=$1 want=$2 version=$3 text=$4; shift 4
    rm -rf "$work/out"; mkdir "$work/out"
    code=0
    SITE="$work/site" HOME="$work/home" FDX_CONFIG=/dev/null FDX_INSTALL_DIR="$work/out" \
        PATH="$work/bin:$PATH" "$FDX" update "$@" > "$work/log" 2>&1 < /dev/null || code=$?
    got=
    if [ -f "$work/out/fdx" ]; then got=$("$work/out/fdx" | sed 's/^fdx //'); fi
    if [ "$code" != "$want" ] || [ "$got" != "$version" ] || ! grep -qF -- "$text" "$work/log"; then
        echo "FAIL $name: exit $code, installed '$got'; wanted $want, '$version' and: $text"
        sed 's/^/    /' "$work/log"
        fails=$((fails + 1))
    fi
}
none_from() { ! grep -q "$1" "$work/site/asked" || { echo "FAIL $2"; fails=$((fails + 1)); }; }

release v99.0.3 yes > "$work/site/latest.json"
try "latest has the file" 0 99.0.3 "Checksum OK" --yes
none_from "per_page" "the list was asked for without need"

clear_site
release v99.0.3 no > "$work/site/latest.json"
{ echo '['; cat "$work/site/latest.json"; echo ','; release v99.0.1 yes; echo ','; release v99.0.2 yes; echo ']'; } > "$work/list"
mv "$work/list" "$work/site/list.json"
try "latest lacks the file" 0 99.0.2 "v99.0.3 has no file for $os-$arch yet; the newest that has one is v99.0.2" --yes
try "check says what can be had" 1 "" "available: 99.0.2" --check
try "check --json" 1 "" '"available":"99.0.2","update_available":true' --check --json
try "nobody answers the question" 0 "" "Update fdx $now → 99.0.2?"

echo "0000000000000000000000000000000000000000000000000000000000000000  $file" > "$work/site/v99.0.2-SHA256SUMS"
try "wrong checksum" 1 "" "checksum mismatch" --yes
echo "" > "$work/site/v99.0.2-SHA256SUMS"
try "no checksum for the file" 1 "" "SHA256SUMS has no entry" --yes

clear_site
release v99.0.3 no > "$work/site/latest.json"
cp "$work/site/latest.json" "$work/site/v99.0.3.json"
{ echo '['; release v0.0.2 yes; echo ']'; } > "$work/site/list.json"
try "only older ones have it" 0 "" "fdx $now is up to date" --yes
try "only older ones have it, --force" 0 "" "fdx $now is up to date" --yes --force
none_from "download" "an older release was downloaded"
try "a version named without the file" 1 "" "v99.0.3 has no $file" --yes --version v99.0.3

release v0.0.2 yes > "$work/site/v0.0.2.json"
try "an older version by name" 1 "" "pass --force to downgrade" --yes --version v0.0.2
try "an older version by name, --force" 0 0.0.2 "Checksum OK" --yes --force --version v0.0.2
try "its own help" 0 "" "usage: fdx update" --help

echo '[]' > "$work/site/list.json"
try "no release has it" 1 "" "no recent release has a file for $os-$arch" --yes
rm "$work/site/list.json"
try "the list cannot be read" 1 "" "the list of releases could not be read" --yes
rm "$work/site/latest.json"
try "GitHub cannot be reached" 1 "" "could not reach GitHub" --yes

clear_site
release "v$now" no > "$work/site/latest.json"
try "already the latest, file or not" 0 "" "fdx $now is up to date" --yes

# On a Mac: uname() says so, where a library can be put before the C library
cat > "$work/mac.c" <<'C'
#include <string.h>
#include <sys/utsname.h>
int uname(struct utsname *u) {
    memset(u, 0, sizeof *u);
    strcpy(u->sysname, "Darwin");
    strcpy(u->machine, "arm64");
    return 0;
}
C
if [ "$os" = linux ] && ${CC:-cc} -shared -fPIC -o "$work/mac.so" "$work/mac.c" 2>/dev/null; then
    export LD_PRELOAD="$work/mac.so"
    no_mac="no ready-made files for Macs any more. Build fdx there: git clone https://github.com/jymchng/fdx-harness && make -C fdx-harness"
    clear_site
    try "a Mac" 1 "" "$no_mac" --yes
    try "a Mac, --check" 1 "" "$no_mac" --check
    [ ! -f "$work/site/asked" ] || { echo "FAIL a Mac: GitHub was asked"; fails=$((fails + 1)); }
    release v99.0.3 no > "$work/site/v99.0.3.json"
    try "a Mac, a version without files" 1 "" "$no_mac" --yes --version v99.0.3
    file=fdx-darwin-arm64.tar.gz
    release v99.0.1 yes > "$work/site/v99.0.1.json"
    try "a Mac, a version that has files" 0 99.0.1 "Checksum OK" --yes --version v99.0.1
    unset LD_PRELOAD
fi

[ "$fails" = 0 ] || { echo "update_check: $fails FAILURES"; exit 1; }
echo "update_check: ALL PASSED"
