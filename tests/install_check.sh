#!/bin/sh
# install_check.sh: install.sh against a stand-in for the release page. A fake
# `curl` serves files from a folder, a fake `uname` names the platform.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/bin" "$work/site" "$work/pack"
fails=0
want=latest               # the version asked for
path="$work/bin:$PATH"    # where install.sh finds its tools

cat > "$work/bin/curl" <<'C'
#!/bin/sh
# curl -fsSL URL -o FILE
case "$2" in
    *api.github.com*) f="$SITE/releases.json" ;;
    */releases/download/v9.9.8/*) f="$SITE/older-${2##*/}" ;;
    *) f="$SITE/${2##*/}" ;;
esac
[ -f "$f" ] || { echo "curl: (22) The requested URL returned error: 404" >&2; exit 22; }
if [ "${3:-}" = -o ]; then cp "$f" "$4"; else cat "$f"; fi
C
cat > "$work/bin/uname" <<'C'
#!/bin/sh
case "$1" in -s) echo "$FAKE_OS" ;; -m) echo "$FAKE_ARCH" ;; esac
C
printf '#!/bin/sh\necho "fdx 9.9.9"\n' > "$work/pack/fdx"
cp "$work/pack/fdx" "$work/pack/fdx-session"
chmod +x "$work/bin/curl" "$work/bin/uname" "$work/pack/fdx" "$work/pack/fdx-session"

sha() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1"; else shasum -a 256 "$1"; fi; }

# site ASSET...: a release with these files and their SHA256SUMS
site() {
    rm -f "$work/site"/*
    for a in "$@"; do tar -czf "$work/site/$a" -C "$work/pack" fdx fdx-session; done
    (cd "$work/site" && for a in "$@"; do sha "$a"; done) > "$work/SUMS"
    mv "$work/SUMS" "$work/site/SHA256SUMS"
}

# try NAME OS ARCH installed|refused TEXT: run install.sh, look for TEXT
try() {
    rm -rf "$work/out"
    code=0
    SITE="$work/site" FDX_VERSION="$want" FAKE_OS="$2" FAKE_ARCH="$3" HOME="$work" FDX_INSTALL_DIR="$work/out" \
        PATH="$path" /bin/sh "$here/install.sh" > "$work/log" 2>&1 || code=$?
    got=refused
    [ -x "$work/out/fdx" ] && got=installed
    if [ "$got" != "$4" ] || { [ "$got" = refused ] && [ "$code" = 0 ]; } ||
       { [ "$got" = installed ] && [ "$code" != 0 ]; } || ! grep -qF -- "$5" "$work/log"; then
        echo "FAIL $1: $got, exit $code, wanted $4 and: $5"; sed 's/^/    /' "$work/log"
        fails=$((fails + 1))
    fi
}

L=fdx-linux-x64.tar.gz
M=fdx-darwin-arm64.tar.gz
site "$L" "$M"
try "linux" Linux x86_64 installed "Checksum OK"
try "macOS" Darwin arm64 installed "Checksum OK"
try "unknown system" Plan9 x86_64 refused "unsupported OS: Plan9"
try "unknown processor" Linux riscv64 refused "unsupported architecture: riscv64"
site "$L"
try "file missing" Darwin arm64 refused "no recent release has a file for darwin-arm64"
want=v9.9.9; try "file missing, version named" Darwin arm64 refused "does v9.9.9 have a file for darwin-arm64?"; want=latest
dl=https://github.com/jymchng/fdx-harness/releases/download
printf '[{"assets":[{"browser_download_url":"%s"}]},\n{"assets":[{"browser_download_url":"%s"},{"browser_download_url":"%s"}]}]\n' \
    "$dl/v9.9.9/$L" "$dl/v9.9.8/$L" "$dl/v9.9.8/$M" > "$work/site/releases.json"
cp "$work/site/$L" "$work/site/older-$M"
(cd "$work/site" && sha "older-$M" | sed 's/older-//') > "$work/site/older-SHA256SUMS"
try "file missing, an older release has it" Darwin arm64 installed "taking v9.9.8 instead"
grep -q "Checksum OK" "$work/log" || { echo "FAIL older release: not checked"; fails=$((fails + 1)); }
cp "$work/site/$L" "$work/site/$M"
try "no entry for the file" Darwin arm64 installed "NOT checked: SHA256SUMS has no entry for $M"
echo "x" >> "$work/site/$L"
try "wrong checksum" Linux x86_64 refused "checksum mismatch"
site "$L"
rm "$work/site/SHA256SUMS"
try "no SHA256SUMS" Linux x86_64 installed "NOT checked: this release has no SHA256SUMS"
site "$L"
mkdir "$work/few"
for t in tar gzip mktemp rm cat awk mkdir install cp; do ln -s "$(command -v $t)" "$work/few/$t"; done
ln -s "$work/bin/curl" "$work/few/curl"; ln -s "$work/bin/uname" "$work/few/uname"
path="$work/few"; try "no checksum tool" Linux x86_64 installed "neither sha256sum nor shasum"

[ "$fails" = 0 ] || { echo "install_check: $fails FAILURES"; exit 1; }
echo "install_check: ALL PASSED"
