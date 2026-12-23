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

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT INT TERM HUP

say "Downloading $asset ..."
curl -fsSL "$base/$asset" -o "$tmp/$asset" ||
    die "download failed: $base/$asset (is there a release for $os-$arch?)"

if curl -fsSL "$base/SHA256SUMS" -o "$tmp/SHA256SUMS" 2>/dev/null; then
    line=$(grep " $asset\$" "$tmp/SHA256SUMS" || true)
    if [ -n "$line" ]; then
        if command -v sha256sum >/dev/null 2>&1; then
            (cd "$tmp" && printf '%s\n' "$line" | sha256sum -c -) || die "checksum mismatch"
        elif command -v shasum >/dev/null 2>&1; then
            (cd "$tmp" && printf '%s\n' "$line" | shasum -a 256 -c -) || die "checksum mismatch"
        fi
    fi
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
