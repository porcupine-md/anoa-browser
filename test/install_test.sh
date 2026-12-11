#!/usr/bin/env bash
# shellcheck disable=SC2319  # `[ test ]; check name "$?"` hands the test result on, on purpose
# scripts/install.sh and scripts/install-linux.sh against a fake release served locally.
#
#   test/install_test.sh [anoa-binary]
#
# With a binary, its tarball is what gets installed (and `--version` must run); without one a
# stub script stands in. Needs python3 (http.server) and curl. Runs in CI's packaging job.
# No -e: each check reports its own failure; the setup below stops on its own errors.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${1:-}"
WORK="$(mktemp -d)"
PORT="${ANOA_INSTALL_TEST_PORT:-$((20000 + $$ % 20000))}"
server=""
cleanup() { [ -n "$server" ] && kill "$server" 2>/dev/null; rm -rf "$WORK"; }
trap cleanup EXIT

passed=0; failed=0
check() {
  if [ "$2" = 0 ]; then passed=$((passed + 1)); echo "  PASS  $1"
  else failed=$((failed + 1)); echo "  FAIL  $1${3:+: $3}"; fi
}

# ── A fake release: every asset name the installer may pick, plus SHA256SUMS ──
mkdir -p "$WORK/stage" "$WORK/rel" "$WORK/bad"
if [ -n "$BIN" ]; then
  cp "$BIN" "$WORK/stage/anoa"
else
  printf '#!/bin/sh\necho "anoa 9.9.9-stub"\n' > "$WORK/stage/anoa"
fi
chmod 755 "$WORK/stage/anoa"
cp "$ROOT/LICENSE" "$ROOT/README.md" "$WORK/stage/"
for a in anoa-linux-x86_64.tar.gz anoa-linux-aarch64.tar.gz anoa-macos-universal.tar.gz; do
  tar -czf "$WORK/rel/$a" -C "$WORK/stage" anoa LICENSE README.md
done
(cd "$WORK/rel" && sha256sum ./*.tar.gz | sed 's#  \./#  #' > SHA256SUMS) || exit 1
cp "$ROOT/scripts/install.sh" "$WORK/rel/install.sh"
# A release whose SHA256SUMS does not match its tarballs.
cp "$WORK/rel/"*.tar.gz "$WORK/bad/"
sed 's/^[0-9a-f]\{8\}/00000000/' "$WORK/rel/SHA256SUMS" > "$WORK/bad/SHA256SUMS"

(cd "$WORK" && exec python3 -m http.server "$PORT" --bind 127.0.0.1) >/dev/null 2>&1 &
server=$!
for _ in $(seq 1 50); do curl -fsS "http://127.0.0.1:$PORT/rel/SHA256SUMS" >/dev/null 2>&1 && break; sleep 0.1; done
URL="http://127.0.0.1:$PORT"

echo "install.sh / install-linux.sh against $URL"
expect_version() { if [ -n "$BIN" ]; then "$BIN" --version; else echo "anoa 9.9.9-stub"; fi; }
want="$(expect_version 2>/dev/null || true)"

# 1. Fresh install into a prefix.
P="$WORK/p1"
out="$(ANOA_INSTALL_BASE_URL="$URL/rel" sh "$ROOT/scripts/install.sh" --prefix "$P" 2>&1)"; rc=$?
check "install.sh exits 0" "$rc" "$out"
[ -x "$P/bin/anoa" ] && [ ! -L "$P/bin/anoa" ]; check "anoa installed as a plain executable" "$?"
echo "$out" | grep -q "Checksum OK"; check "checksum verified" "$?"
if [ -n "$want" ]; then
  [ "$("$P/bin/anoa" --version 2>/dev/null)" = "$want" ]; check "installed binary runs (--version)" "$?"
fi

# 2. A checksum mismatch installs nothing.
P="$WORK/p2"
out="$(ANOA_INSTALL_BASE_URL="$URL/bad" sh "$ROOT/scripts/install.sh" --prefix "$P" 2>&1)"; rc=$?
[ "$rc" != 0 ] && echo "$out" | grep -q "checksum mismatch"; check "checksum mismatch is refused" "$?" "$out"
[ ! -e "$P/bin/anoa" ]; check "nothing installed on mismatch" "$?"

# 3. Upgrading a v1 install: its symlink is replaced, not written through.
P="$WORK/p3"; mkdir -p "$P/lib/anoa" "$P/bin"
printf '#!/bin/sh\necho v1\n' > "$P/lib/anoa/anoa.sh"; chmod 755 "$P/lib/anoa/anoa.sh"
ln -s ../lib/anoa/anoa.sh "$P/bin/anoa"
out="$(ANOA_INSTALL_BASE_URL="$URL/rel" sh "$ROOT/scripts/install.sh" --prefix="$P" 2>&1)"; rc=$?
check "install over a v1 install exits 0" "$rc" "$out"
[ ! -L "$P/bin/anoa" ] && grep -q '^echo v1$' "$P/lib/anoa/anoa.sh"; check "v1 symlink replaced, v1 bundle untouched" "$?"
echo "$out" | grep -q "v1 (Qt) bundle"; check "points at the leftover v1 bundle" "$?"

# 4. install-linux.sh from a checkout uses the install.sh beside it.
P="$WORK/p4"
out="$(ANOA_INSTALL_BASE_URL="$URL/rel" sh "$ROOT/scripts/install-linux.sh" --prefix "$P" 2>&1)"; rc=$?
check "install-linux.sh (checkout) exits 0" "$rc" "$out"
[ -x "$P/bin/anoa" ]; check "install-linux.sh (checkout) installs" "$?"

# 5. install-linux.sh piped into a shell (v1's one-liner) fetches install.sh.
P="$WORK/p5"
out="$(cd "$WORK" && ANOA_INSTALL_SCRIPT_URL="$URL/rel/install.sh" ANOA_INSTALL_BASE_URL="$URL/rel" \
       bash -s -- --prefix "$P" < "$ROOT/scripts/install-linux.sh" 2>&1)"; rc=$?
check "curl | bash install-linux.sh exits 0" "$rc" "$out"
[ -x "$P/bin/anoa" ]; check "curl | bash install-linux.sh installs" "$?"

# 6. Options.
sh "$ROOT/scripts/install.sh" --bogus >/dev/null 2>&1; rc=$?
[ "$rc" = 2 ]; check "unknown option exits 2" "$?" "rc=$rc"
out="$(sh "$ROOT/scripts/install.sh" --uninstall --prefix "$WORK/p3" 2>&1)"
[ ! -e "$WORK/p3/bin/anoa" ] && [ ! -e "$WORK/p3/lib/anoa" ]; check "--uninstall removes binary and v1 bundle" "$?" "$out"

echo
echo "install tests: $passed passed, $failed failed"
[ "$failed" = 0 ]
