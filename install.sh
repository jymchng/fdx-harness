#!/bin/sh
# fdx installer
#   curl -fsSL fdx.uvwx.ai/install.sh | sh
#
# Environment:
#   FDX_INSTALL_DIR  install directory (default: ~/.local/bin)
#   FDX_VERSION      release tag, e.g. v4.0.4 (default: latest)
set -eu

REPO="jymchng/fdx-harness"
BIN_DIR="${FDX_INSTALL_DIR:-$HOME/.local/bin}"
VERSION="${FDX_VERSION:-latest}"

say() { printf '%s\n' "$*"; }
die() { printf 'fdx: %s\n' "$*" >&2; exit 1; }

# Older releases have files for Macs; they are taken only when FDX_VERSION names one.
no_mac="there are no ready-made files for Macs any more. Build fdx there: git clone https://github.com/$REPO && make -C ${REPO#*/}"

for t in curl tar uname; do
    command -v "$t" >/dev/null 2>&1 || die "$t is required"
done

os=$(uname -s)
case "$os" in
    Linux)  os=linux ;;
    Darwin) os=darwin ;;
    *) die "unsupported OS: $os (Linux and macOS are supported)" ;;
esac

arch=$(uname -m)
case "$arch" in
    x86_64|amd64)  arch=x64 ;;
    aarch64|arm64) arch=arm64 ;;
    *) die "unsupported architecture: $arch" ;;
esac

asset="fdx-${os}-${arch}.tar.gz"
if [ "$VERSION" = latest ]; then
    base="https://github.com/$REPO/releases/latest/download"
else
    base="https://github.com/$REPO/releases/download/$VERSION"
fi

[ "$os" != darwin ] || [ "$VERSION" != latest ] || die "$no_mac"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT INT TERM HUP

say "Downloading $asset ..."
if ! curl -fsSL "$base/$asset" -o "$tmp/$asset"; then
    [ "$os" != darwin ] || die "$no_mac"
    [ "$VERSION" = latest ] || die "download failed: $base/$asset (does $VERSION have a file for $os-$arch?)"
    # The build for this platform may have failed in the latest release:
    # take the newest one that has it, and say so.
    url=$(curl -fsSL "https://api.github.com/repos/$REPO/releases?per_page=50" 2>/dev/null |
        grep -o "https://github.com/$REPO/releases/download/[^/\"]*/$asset" | head -n 1 || true)
    [ -n "$url" ] || die "no recent release has a file for $os-$arch, or GitHub cannot be reached. Build it from source: https://github.com/$REPO"
    base=${url%/*}
    say "The latest release has no $asset; taking ${base##*/} instead"
    curl -fsSL "$url" -o "$tmp/$asset" || die "download failed: $url"
fi

# A checksum that is wrong stops here. One that cannot be checked is said:
# the download itself came over https, so the person decides.
unchecked=""
if ! curl -fsSL "$base/SHA256SUMS" -o "$tmp/SHA256SUMS" 2>/dev/null; then
    unchecked="this release has no SHA256SUMS, or it could not be downloaded"
else
    sum=$(awk -v f="$asset" '$2 == f || $2 == "*" f { print $1; exit }' "$tmp/SHA256SUMS")
    if [ -z "$sum" ]; then
        unchecked="SHA256SUMS has no entry for $asset"
    elif command -v sha256sum >/dev/null 2>&1; then
        got=$(sha256sum < "$tmp/$asset")
    elif command -v shasum >/dev/null 2>&1; then
        got=$(shasum -a 256 < "$tmp/$asset")
    else
        unchecked="neither sha256sum nor shasum is installed"
    fi
fi
if [ -n "$unchecked" ]; then
    printf 'fdx: warning: the download was NOT checked: %s\n' "$unchecked" >&2
elif [ "${got%% *}" = "$sum" ]; then
    say "Checksum OK"
else
    die "checksum mismatch for $asset: nothing was installed"
fi

tar -xzf "$tmp/$asset" -C "$tmp"
mkdir -p "$BIN_DIR"
install -m 0755 "$tmp/fdx" "$BIN_DIR/fdx"
[ -f "$tmp/fdx-session" ] && install -m 0755 "$tmp/fdx-session" "$BIN_DIR/fdx-session"

say "fdx installed to $BIN_DIR"
installed_version=$("$BIN_DIR/fdx" --version 2>/dev/null || true)
if [ -n "$installed_version" ]; then
    say "Version: $installed_version"
elif [ "$VERSION" != latest ]; then
    say "Version: $VERSION"
fi
case ":$PATH:" in
    *":$BIN_DIR:"*) ;;
    *) say "Add it to PATH:  export PATH=\"$BIN_DIR:\$PATH\"" ;;
esac
say "Run:  fdx"
