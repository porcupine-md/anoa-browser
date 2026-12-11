#!/usr/bin/env bash
# The container image, end to end: it starts with its default command, the CDP endpoint answers
# from outside through the published port (token required), the agent CLI drives a page both
# inside the container and from a second container through the published port, text renders
# with real fonts, and the browser is not root.
#
#   test/container_e2e.sh [image]        (default anoa:test)
#   CONTAINER_ENGINE="sudo -n docker" test/container_e2e.sh anoa:test
#
# Needs curl on the host. Self-contained pages (data: URLs): no internet needed.
# shellcheck disable=SC2319  # `[ test ]; check name "$?"` hands the test result on, on purpose
set -u

IMAGE="${1:-anoa:test}"
read -r -a ENGINE <<< "${CONTAINER_ENGINE:-docker}"
NAME="anoa-e2e-$$"
PORT="${ANOA_CONTAINER_PORT:-$((30000 + $$ % 20000))}"
passed=0; failed=0

check() {
  if [ "$2" = 0 ]; then passed=$((passed + 1)); printf '  PASS  %s\n' "$1"
  else failed=$((failed + 1)); printf '  FAIL  %s%s\n' "$1" "${3:+: $3}"; fi
}
finish() {
  if [ "$failed" != 0 ]; then echo "--- container log ---"; "${ENGINE[@]}" logs "$NAME" 2>&1 | tail -30; fi
  echo; echo "Container E2E: $passed passed, $failed failed"
  [ "$failed" = 0 ]; exit
}
# shellcheck disable=SC2317  # reached through the trap
# shellcheck disable=SC2329  # invoked by the trap below
cleanup() { "${ENGINE[@]}" rm -f "$NAME" >/dev/null 2>&1 || true; }
trap cleanup EXIT INT TERM

echo "Container E2E: image=$IMAGE engine=${ENGINE[*]} port=$PORT"

"${ENGINE[@]}" run -d --name "$NAME" -p "127.0.0.1:${PORT}:9222" "$IMAGE" >/dev/null
check "container starts with the default command" "$?"
[ "$passed" = 1 ] || finish

# `--auth-token auto`: the token exists only in the log, so the log is the documented way in.
tok=""; ready=1
for _ in $(seq 1 60); do
  [ -n "$tok" ] || tok="$("${ENGINE[@]}" logs "$NAME" 2>&1 | sed -n 's/^ *token  *\([0-9A-Za-z_-]*\).*/\1/p' | head -n1)"
  if [ -n "$tok" ] && curl -fsS -H "Authorization: Bearer $tok" "http://127.0.0.1:${PORT}/json/version" >/dev/null 2>&1; then
    ready=0; break
  fi
  sleep 1
done
[ -n "$tok" ]; check "the log carries a generated token" "$?"
check "/json/version answers through the published port" "$ready"
[ "$ready" = 0 ] || finish

ver="$(curl -fsS -H "Authorization: Bearer $tok" "http://127.0.0.1:${PORT}/json/version")"
echo "$ver" | grep -q '"webSocketDebuggerUrl"'; check "/json/version is a CDP discovery answer" "$?" "$ver"
want="$("${ENGINE[@]}" run --rm "$IMAGE" --version 2>/dev/null | awk '{print $2}')"
[ -n "$want" ] && echo "$ver" | grep -q "/${want}\""; check "it reports the binary's version ($want)" "$?" "$ver"

code="$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:${PORT}/json/version")"
[ "$code" = 401 ]; check "refuses a request without the token" "$?" "got $code"

code="$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:${PORT}/view?token=${tok}")"
[ "$code" = 200 ]; check "/view is served with the token" "$?" "got $code"

mcp="$(curl -fsS "http://127.0.0.1:${PORT}/mcp" -H "Authorization: Bearer ${tok}" -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}' 2>&1)"
echo "$mcp" | grep -q '"browser_'; check "MCP lists browser_* tools" "$?" "$(echo "$mcp" | head -c 200)"

# The agent CLI inside the container, against the browser in the same container.
inside() { "${ENGINE[@]}" exec "$NAME" anoa "$@" --token "$tok" 2>/dev/null | tr -d '\r'; }
inside open 'data:text/html,<title>anoa-inside</title><h1>Example Domain</h1>' >/dev/null
t="$(inside get title)"
[ "$t" = "anoa-inside" ]; check "CLI open + get title inside the container" "$?" "got '$t'"

# The agent CLI from a second container, through the published port: what a client on the
# host does. Host networking reaches 127.0.0.1:$PORT (Linux engines).
if [ "${ANOA_E2E_NO_HOST_NET:-0}" != 1 ]; then
  outside() { "${ENGINE[@]}" run --rm --network host "$IMAGE" "$@" --host 127.0.0.1 --port "$PORT" --token "$tok" 2>/dev/null | tr -d '\r'; }
  outside open 'data:text/html,<title>anoa-outside</title><p>hello</p>' >/dev/null
  t="$(outside get title)"
  [ "$t" = "anoa-outside" ]; check "CLI open + get title through the published port" "$?" "got '$t'"
  t="$("${ENGINE[@]}" run --rm --network host "$IMAGE" get title --host 127.0.0.1 --port "$PORT" 2>&1 | tr -d '\r')"
  [ "$t" != "anoa-outside" ]; check "CLI without the token is refused" "$?" "got '$t'"
fi

# Fonts: without one, text measures zero width (screenshots show boxes).
probe='(()=>{const s=document.createElement("span");s.textContent="Example Domain";s.style.font="32px sans-serif";document.body.appendChild(s);const w=s.getBoundingClientRect().width;s.remove();return w})()'
w="$(inside eval "$probe")"
awk -v w="$w" 'BEGIN { exit !(w + 0 > 50) }'; check "text has real width (fonts present)" "$?" "width=$w"

"${ENGINE[@]}" exec "$NAME" anoa screenshot /tmp/shot.png --token "$tok" >/dev/null 2>&1
"${ENGINE[@]}" exec "$NAME" sh -c 'test -s /tmp/shot.png && head -c4 /tmp/shot.png | od -An -tx1 | tr -d " \n" | grep -q 89504e47'
check "screenshot is a real PNG" "$?"

who="$("${ENGINE[@]}" exec "$NAME" id -un 2>&1 | tr -d '\r')"
[ "$who" != root ]; check "the browser does not run as root" "$?" "running as $who"

finish
