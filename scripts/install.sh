#!/bin/sh
# Install anoa from a GitHub release into ~/.local/bin (or $PREFIX/bin). No root needed.
#   curl -fsSL https://raw.githubusercontent.com/porcupine-md/anoa-browser/master/scripts/install.sh | sh
#   sh install.sh --version v0.2.0 --prefix /opt/anoa
# A private repository needs a token: GITHUB_TOKEN=... sh install.sh
set -eu

REPO="porcupine-md/anoa-browser"
VERSION="latest"
PREFIX="${HOME}/.local"
while [ $# -gt 0 ]; do
  case "$1" in
    --version) VERSION="$2"; shift 2 ;;
    --prefix) PREFIX="$2"; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

case "$(uname -s)-$(uname -m)" in
  Darwin-arm64) ASSET="anoa-macos-arm64" ;;
  Darwin-x86_64) ASSET="anoa-macos-x86_64" ;;
  Linux-x86_64) ASSET="anoa-linux-x86_64" ;;
  Linux-aarch64|Linux-arm64) ASSET="anoa-linux-aarch64" ;;
  *) echo "anoa: no build for $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac

if [ "$VERSION" = "latest" ]; then
  URL="https://github.com/${REPO}/releases/latest/download/${ASSET}"
else
  URL="https://github.com/${REPO}/releases/download/${VERSION}/${ASSET}"
fi

mkdir -p "${PREFIX}/bin"
TMP="$(mktemp)"
if [ -n "${GITHUB_TOKEN:-}" ]; then
  curl -fsSL -H "Authorization: Bearer ${GITHUB_TOKEN}" -H "Accept: application/octet-stream" "$URL" -o "$TMP"
else
  curl -fsSL "$URL" -o "$TMP"
fi
chmod +x "$TMP"
mv "$TMP" "${PREFIX}/bin/anoa"
echo "installed ${PREFIX}/bin/anoa ($("${PREFIX}/bin/anoa" --version))"

if [ "$(uname -s)" = "Linux" ]; then
  echo "runtime: sudo apt install libwebkit2gtk-4.1-0 xvfb   (xvfb is only needed for --headless without a display)"
fi
case ":${PATH}:" in *":${PREFIX}/bin:"*) ;; *) echo "add ${PREFIX}/bin to your PATH" ;; esac
