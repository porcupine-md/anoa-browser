#!/bin/sh
# Install anoa from a GitHub release into ~/.local/bin (or <prefix>/bin). No root needed.
#
#   curl -fsSL https://raw.githubusercontent.com/porcupine-md/anoa-browser/master/scripts/install.sh | sh
#   curl -fsSL .../install.sh | sh -s -- --version v2.0.0 --prefix /opt/anoa
#
# Downloads the release tarball for this machine (anoa-macos-universal.tar.gz,
# anoa-linux-x86_64.tar.gz or anoa-linux-aarch64.tar.gz), checks it against the release's
# SHA256SUMS and puts the single `anoa` binary in <prefix>/bin. On Linux anoa uses the
# system WebKitGTK: the script says which package to install when it is missing.
#
# Test-only: ANOA_INSTALL_BASE_URL=<url> fetches <url>/<asset> and <url>/SHA256SUMS
# instead of the GitHub release (test/install_test.sh serves a fake release this way).
set -eu

REPO="porcupine-md/anoa-browser"
VERSION="latest"
PREFIX="${HOME}/.local"
UNINSTALL=0
ME="${ANOA_INSTALLER_NAME:-install.sh}"

usage() {
  cat <<EOF
Usage: ${ME} [options]

  --version <vX.Y.Z>  install this release (default: the latest)
  --prefix <dir>      install into <dir>/bin (default: \$HOME/.local)
  --uninstall         remove <prefix>/bin/anoa (and a v1 bundle in <prefix>/lib/anoa)
  -h, --help          show this help
EOF
}

say() { printf '%s\n' "$*"; }
warn() { printf '%s\n' "$*" >&2; }
die() { printf '%s: %s\n' "$ME" "$*" >&2; exit 1; }

while [ $# -gt 0 ]; do
  case "$1" in
    --version) [ $# -ge 2 ] || die "--version needs a value"; VERSION="$2"; shift 2 ;;
    --version=*) VERSION="${1#*=}"; shift ;;
    --prefix) [ $# -ge 2 ] || die "--prefix needs a value"; PREFIX="$2"; shift 2 ;;
    --prefix=*) PREFIX="${1#*=}"; shift ;;
    --uninstall) UNINSTALL=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) warn "${ME}: unknown option: $1"; usage >&2; exit 2 ;;
  esac
done

BIN_DIR="${PREFIX}/bin"
TARGET="${BIN_DIR}/anoa"
V1_BUNDLE="${PREFIX}/lib/anoa"   # where v1's install-linux.sh unpacked its Qt bundle

if [ "$UNINSTALL" -eq 1 ]; then
  removed=0
  if [ -f "$TARGET" ] || [ -L "$TARGET" ]; then rm -f "$TARGET"; say "removed ${TARGET}"; removed=1; fi
  if [ -d "$V1_BUNDLE" ] && [ -f "${V1_BUNDLE}/anoa.sh" ]; then rm -rf "$V1_BUNDLE"; say "removed ${V1_BUNDLE} (v1 bundle)"; removed=1; fi
  [ "$removed" -eq 1 ] || say "nothing to remove"
  exit 0
fi

OS="$(uname -s)"
case "${OS}-$(uname -m)" in
  Darwin-*) ASSET="anoa-macos-universal.tar.gz" ;;
  Linux-x86_64|Linux-amd64) ASSET="anoa-linux-x86_64.tar.gz" ;;
  Linux-aarch64|Linux-arm64) ASSET="anoa-linux-aarch64.tar.gz" ;;
  *) die "no prebuilt anoa for $(uname -s) $(uname -m); build from source: https://github.com/${REPO}" ;;
esac

if command -v curl >/dev/null 2>&1; then
  fetch() { curl -fsSL --retry 3 -o "$2" "$1"; }
elif command -v wget >/dev/null 2>&1; then
  fetch() { wget -q -O "$2" "$1"; }
else
  die "needs curl or wget"
fi
command -v tar >/dev/null 2>&1 || die "needs tar"
if command -v sha256sum >/dev/null 2>&1; then
  sha256() { sha256sum "$1" | awk '{print $1}'; }
elif command -v shasum >/dev/null 2>&1; then
  sha256() { shasum -a 256 "$1" | awk '{print $1}'; }
else
  die "needs sha256sum or shasum to verify the download"
fi

if [ -n "${ANOA_INSTALL_BASE_URL:-}" ]; then
  BASE="${ANOA_INSTALL_BASE_URL%/}"
elif [ "$VERSION" = "latest" ]; then
  BASE="https://github.com/${REPO}/releases/latest/download"
else
  case "$VERSION" in v*) ;; *) VERSION="v${VERSION}" ;; esac
  BASE="https://github.com/${REPO}/releases/download/${VERSION}"
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM

say "Downloading ${ASSET} (${VERSION})..."
fetch "${BASE}/${ASSET}" "${TMP}/${ASSET}" || die "download failed: ${BASE}/${ASSET}"
fetch "${BASE}/SHA256SUMS" "${TMP}/SHA256SUMS" || die "download failed: ${BASE}/SHA256SUMS"

want="$(awk -v f="$ASSET" '$2 == f || $2 == "*" f {print $1; exit}' "${TMP}/SHA256SUMS")"
[ -n "$want" ] || die "SHA256SUMS has no entry for ${ASSET}"
got="$(sha256 "${TMP}/${ASSET}")"
[ "$want" = "$got" ] || die "checksum mismatch for ${ASSET}: expected ${want}, got ${got}"
say "Checksum OK."

mkdir -p "${TMP}/x"
tar -xzf "${TMP}/${ASSET}" -C "${TMP}/x" anoa 2>/dev/null || tar -xzf "${TMP}/${ASSET}" -C "${TMP}/x"
[ -f "${TMP}/x/anoa" ] || die "archive layout unexpected: no anoa at its top level"
chmod 755 "${TMP}/x/anoa"

mkdir -p "$BIN_DIR"
# Copy next to the target, then rename over it: atomic, and it replaces v1's symlink
# (~/.local/bin/anoa -> ../lib/anoa/anoa.sh) instead of writing through it.
cp "${TMP}/x/anoa" "${TARGET}.new.$$"
mv -f "${TARGET}.new.$$" "$TARGET"
say "Installed ${TARGET}"

# ── Linux runtime libraries ────────────────────────────────────────────────
deps_ok=1
if [ "$OS" = "Linux" ]; then
  missing=""
  if command -v ldd >/dev/null 2>&1; then
    lddout="$(ldd "$TARGET" 2>&1 || true)"
    missing="$(printf '%s\n' "$lddout" | awk '/=> not found/ {print $1}' | tr '\n' ' ')"
    oldglibc="$(printf '%s\n' "$lddout" | grep -o 'GLIBC_[0-9.]*. not found' | head -n1 | cut -d"'" -f1 | tr -d '`')"
    if [ -n "$oldglibc" ]; then
      deps_ok=0
      warn ""
      warn "this system's C library is older than anoa's build needs (${oldglibc}): Debian 12, Ubuntu 22.04 or newer."
    fi
  else
    ldconfig_bin="$(command -v ldconfig 2>/dev/null || echo /sbin/ldconfig)"
    "$ldconfig_bin" -p 2>/dev/null | grep -q 'libwebkit2gtk-4\.1\.so\.0' || missing="libwebkit2gtk-4.1.so.0"
  fi
  need_xvfb=0
  command -v Xvfb >/dev/null 2>&1 || need_xvfb=1
  if [ -n "$missing" ] || [ "$need_xvfb" -eq 1 ]; then
    if [ -n "$missing" ]; then
      deps_ok=0
      warn ""
      warn "anoa needs WebKitGTK 4.1 and GTK 3; missing: ${missing}"
    fi
    if command -v apt-get >/dev/null 2>&1; then pkgs="libwebkit2gtk-4.1-0 libgtk-3-0"; x="xvfb"; inst="sudo apt-get install -y"
    elif command -v dnf >/dev/null 2>&1; then pkgs="webkit2gtk4.1 gtk3"; x="xorg-x11-server-Xvfb"; inst="sudo dnf install -y"
    elif command -v pacman >/dev/null 2>&1; then pkgs="webkit2gtk-4.1 gtk3"; x="xorg-server-xvfb"; inst="sudo pacman -S --needed"
    elif command -v zypper >/dev/null 2>&1; then pkgs="libwebkit2gtk-4_1-0 libgtk-3-0"; x="xorg-x11-server-Xvfb"; inst="sudo zypper install"
    else pkgs="WebKitGTK 4.1 (webkit2gtk-4.1) and GTK 3"; x="Xvfb"; inst="install"
    fi
    if [ -n "$missing" ]; then warn "  ${inst} ${pkgs}"; fi
    if [ "$need_xvfb" -eq 1 ]; then
      warn ""
      warn "--headless without a display also needs Xvfb (anoa starts its own):"
      warn "  ${inst} ${x}"
    fi
  fi
fi

if [ "$deps_ok" -eq 1 ]; then
  v="$("$TARGET" --version 2>/dev/null || true)"
  if [ -n "$v" ]; then say "$v"; fi
fi

if [ -d "$V1_BUNDLE" ] && [ -f "${V1_BUNDLE}/anoa.sh" ]; then
  say ""
  say "A v1 (Qt) bundle is still in ${V1_BUNDLE}; v2 does not use it. Remove it with:"
  say "  rm -rf '${V1_BUNDLE}'"
fi

on_path=0
old_ifs="$IFS"; IFS=':'
for d in $PATH; do [ "$d" = "$BIN_DIR" ] && on_path=1 && break; done
IFS="$old_ifs"
if [ "$on_path" -eq 0 ]; then
  warn ""
  warn "${BIN_DIR} is not on your PATH. Add it, e.g.:"
  warn "  echo 'export PATH=\"${BIN_DIR}:\$PATH\"' >> ~/.profile"
else
  winner="$(command -v anoa 2>/dev/null || true)"
  if [ -n "$winner" ] && [ "$winner" != "$TARGET" ]; then
    warn ""
    warn "Another anoa comes first on your PATH and will run instead: ${winner}"
    warn "Remove it, or put ${BIN_DIR} ahead of it."
  fi
fi
