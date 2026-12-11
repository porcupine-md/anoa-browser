#!/usr/bin/env bash
# Update the Homebrew tap (porcupine-md/homebrew-tap) to a release: render
# .github/homebrew/anoa.rb.tpl into Casks/anoa.rb, validate the whole tap, commit, push.
# Shared by .github/workflows/release.yml (after publishing) and
# .github/workflows/update-homebrew-tap.yml (manual resync of an existing release).
#
#   scripts/update-homebrew-tap.sh <tag> <anoa-macos-universal.tar.gz> [--tap-dir <dir>] [--push]
#       Without --tap-dir the tap is cloned with $HOMEBREW_TAP_TOKEN into a temp dir.
#       Without --push nothing leaves this machine: the rendered tap is validated and its
#       diff printed (a dry run).
#   scripts/update-homebrew-tap.sh --render <template> <version> <sha256>
#       Print one rendered template (what scripts/validate_homebrew_templates.sh uses).
#
# v2 ships only the cask. The Linux formula of v1 (Formula/anoa-linux.rb) is LEFT in the
# tap, pinned at its last v1 release, with a warning: deleting it would make `brew upgrade`
# report "No available formula" to everyone who installed it, and break the
# formula_renames.json chain (anoa-browser-linux -> anoa-linux) that still points at it.
# Its v1 assets stay downloadable, so it keeps working; remove it by hand when the owner
# decides to retire it (and drop the formula_renames.json entry in the same commit).
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT="$SCRIPT_DIR/.."
TAP_REPO="${HOMEBREW_TAP_REPO:-porcupine-md/homebrew-tap}"

die() { echo "update-homebrew-tap: $*" >&2; exit 1; }
warn() {
  if [ -n "${GITHUB_ACTIONS:-}" ]; then echo "::warning::$*"; else echo "warning: $*" >&2; fi
}

render() { # <template> <version> <sha256>
  [[ "$2" =~ ^[0-9]+\.[0-9]+\.[0-9]+([.-][0-9A-Za-z.-]+)?$ ]] || die "bad version: $2"
  [[ "$3" =~ ^[0-9a-f]{64}$ ]] || die "bad sha256: $3"
  sed -e "s/[{][{]VERSION[}][}]/$2/g" -e "s/[{][{]MACOS_SHA256[}][}]/$3/g" "$1"
}

if [ "${1:-}" = "--render" ]; then
  [ $# -eq 4 ] || die "usage: $0 --render <template> <version> <sha256>"
  render "$2" "$3" "$4"
  exit 0
fi

[ $# -ge 2 ] || die "usage: $0 <tag> <anoa-macos-universal.tar.gz> [--tap-dir <dir>] [--push]"
TAG="$1"; TARBALL="$2"; shift 2
TAP_DIR=""; PUSH=0
while [ $# -gt 0 ]; do
  case "$1" in
    --tap-dir) TAP_DIR="${2:?--tap-dir needs a directory}"; shift 2 ;;
    --push) PUSH=1; shift ;;
    *) die "unknown option: $1" ;;
  esac
done

[[ "$TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "tag must look like vX.Y.Z, got: $TAG"
VERSION="${TAG#v}"
[ -f "$TARBALL" ] || die "no such file: $TARBALL"
SHA256=$(sha256sum "$TARBALL" | awk '{print $1}')

if [ -z "$TAP_DIR" ]; then
  [ -n "${HOMEBREW_TAP_TOKEN:-}" ] || die "HOMEBREW_TAP_TOKEN is not set (or pass --tap-dir)"
  TAP_DIR=$(mktemp -d)
  trap 'rm -rf "$TAP_DIR"' EXIT
  git clone --quiet --depth=1 "https://x-access-token:${HOMEBREW_TAP_TOKEN}@github.com/${TAP_REPO}.git" "$TAP_DIR"
fi

cd "$TAP_DIR"
mkdir -p Casks
render "$ROOT/.github/homebrew/anoa.rb.tpl" "$VERSION" "$SHA256" > Casks/anoa.rb

# v1 renamed the cask anoa-browser -> anoa; keep carrying those users forward.
printf '{\n  "anoa-browser": "anoa"\n}\n' > cask_renames.json
rm -f Casks/anoa-browser.rb

if [ -f Formula/anoa-linux.rb ]; then
  warn "Formula/anoa-linux.rb (v1, Qt) is left in the tap unchanged: v2 has no Linux formula. Linux users of it stay on v1 until they switch to scripts/install.sh; delete it from the tap by hand to retire it."
fi

# One invalid file makes the whole tap un-tappable: validate what is about to be pushed.
"$SCRIPT_DIR/validate_homebrew_templates.sh" "$TAP_DIR"

echo "Casks/anoa.rb -> ${VERSION} (sha256 ${SHA256})"
if [ ! -d .git ]; then
  exit 0
fi
git add -A
if git diff --cached --quiet; then
  echo "Tap already up to date with ${TAG}: nothing to commit."
  exit 0
fi
git diff --cached --stat
if [ "$PUSH" -eq 0 ]; then
  git diff --cached
  echo "Dry run (no --push): not committed."
  exit 0
fi
git -c user.name="github-actions" -c user.email="github-actions@github.com" commit --quiet -m "anoa ${VERSION}"
git push --quiet
echo "Pushed anoa ${VERSION} to ${TAP_REPO}."
