#!/bin/sh
# Kept so v1's published one-liner still works:
#   curl -fsSL https://raw.githubusercontent.com/porcupine-md/anoa-browser/master/scripts/install-linux.sh | bash
# It runs scripts/install.sh (Linux and macOS) with the same options. Use install.sh going forward.
#
# Test-only: ANOA_INSTALL_SCRIPT_URL overrides where install.sh is fetched from.
set -eu

ANOA_INSTALLER_NAME="install-linux.sh"
export ANOA_INSTALLER_NAME

# Run from a checkout: use the install.sh next to this file. Piped into a shell, $0 is the
# shell's name, so this never picks up an unrelated install.sh from the current directory.
case "$0" in
  */install-linux.sh)
    here="$(dirname "$0")"
    if [ -f "${here}/install.sh" ]; then exec sh "${here}/install.sh" "$@"; fi
    ;;
esac

url="${ANOA_INSTALL_SCRIPT_URL:-https://raw.githubusercontent.com/porcupine-md/anoa-browser/master/scripts/install.sh}"
tmp="$(mktemp)"
trap 'rm -f "$tmp"' EXIT INT TERM
if command -v curl >/dev/null 2>&1; then
  curl -fsSL --retry 3 -o "$tmp" "$url"
elif command -v wget >/dev/null 2>&1; then
  wget -q -O "$tmp" "$url"
else
  echo "install-linux.sh: needs curl or wget" >&2; exit 1
fi
sh "$tmp" "$@"
