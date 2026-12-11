# Rendered by scripts/update-homebrew-tap.sh into Casks/anoa.rb of porcupine-md/homebrew-tap.
# The cask token must equal the file base name (anoa): one mismatch makes the whole tap
# un-tappable. scripts/validate_homebrew_templates.sh checks it before every push.
cask "anoa" do
  version "{{VERSION}}"
  sha256 "{{MACOS_SHA256}}"

  # One universal (x86_64 + arm64) binary, Developer ID signed and notarized. A bare
  # executable cannot carry a stapled ticket: Gatekeeper looks it up online on first run.
  url "https://github.com/porcupine-md/anoa-browser/releases/download/v#{version}/anoa-macos-universal.tar.gz"
  name "anoa"
  desc "Command-line browser with CDP, MCP and a live view"
  homepage "https://github.com/porcupine-md/anoa-browser"

  # CMAKE_OSX_DEPLOYMENT_TARGET is 14.0.
  depends_on macos: ">= :sonoma"

  # v2 is a single binary on the system WebKit: no anoa.app any more. Upgrading from a v1
  # cask removes the old app and links this binary in its place.
  binary "anoa"

  # Only what WKWebView writes for a binary named anoa: v1 (Qt) kept its data in
  # ~/Library/Application Support/anoa, which is the user's to delete.
  zap trash: [
    "~/Library/WebKit/anoa",
    "~/Library/Caches/anoa/WebKit",
    "~/Library/HTTPStorages/anoa",
  ]

  caveats <<~EOS
    anoa #{version} is v2: it drives the system WebKit (WKWebView) instead of the
    bundled Chromium (Qt WebEngine) of v1.

    v1 profiles are not migrated: v2 keeps its data in WebKit's own store
    (~/Library/WebKit/anoa) and leaves v1's data where it was. To bring your
    sessions over: anoa cookies import chrome (or safari, firefox, ...).
  EOS
end
