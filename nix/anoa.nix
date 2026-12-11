{ lib
, stdenv
, cmake
, pkg-config
, zlib
  # Linux: WebKitGTK 4.1 (libsoup 3) + GTK 3, wrapped so GIO/TLS modules and schemas are found.
, webkitgtk_4_1
, gtk3
, glib-networking
, gsettings-desktop-schemas
, wrapGAppsHook3
, xorg
  # Top-level `xvfb` in newer nixpkgs, `xorg.xvfb` in older ones.
, xvfb ? xorg.xvfb
  # macOS: the system WebKit (WKWebView) and AppKit from the SDK. CMakeLists.txt targets 14.0.
, apple-sdk_15
, darwinMinVersionHook
, version ? "0.0.0-dev"
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "anoa";
  inherit version;

  # Only what the build reads: a rebuild after running the tests is not a source change.
  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [ ../CMakeLists.txt ../src ../third_party ];
  };

  nativeBuildInputs = [ cmake pkg-config ]
    ++ lib.optionals stdenv.hostPlatform.isLinux [ wrapGAppsHook3 ];

  buildInputs = [ zlib ]
    ++ lib.optionals stdenv.hostPlatform.isLinux [ webkitgtk_4_1 gtk3 glib-networking gsettings-desktop-schemas ]
    ++ lib.optionals stdenv.hostPlatform.isDarwin [ apple-sdk_15 (darwinMinVersionHook "14.0") ];

  cmakeFlags = [ (lib.cmakeFeature "CMAKE_BUILD_TYPE" "Release") ];

  # CMakeLists.txt has no install rule: the product is one binary.
  installPhase = ''
    runHook preInstall
    install -Dm755 anoa $out/bin/anoa
    runHook postInstall
  '';

  # `--headless` with no DISPLAY starts a private Xvfb, found on PATH.
  preFixup = lib.optionalString stdenv.hostPlatform.isLinux ''
    gappsWrapperArgs+=(--suffix PATH : ${lib.makeBinPath [ xvfb ]})
  '';

  # The version in the flake must be the one the binary reports (kAppVersion, src/common.hpp).
  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    got="$($out/bin/anoa --version)"
    if [ "$got" != "anoa ${finalAttrs.version}" ]; then
      echo "anoa --version says '$got', the flake says ${finalAttrs.version}" >&2
      exit 1
    fi
    runHook postInstallCheck
  '';

  meta = {
    description = "Browser driven from the command line: CDP, MCP, a live view and an agent CLI on one port";
    longDescription = ''
      anoa is a native-webview browser (WebKitGTK on Linux, WKWebView on macOS) in one binary,
      driven from a shell, an MCP client or any CDP client (Playwright and Puppeteer connect
      through its CDP emulation), with a live view at /view and `anoa terminal`, which renders
      the page in a terminal.
    '';
    homepage = "https://github.com/porcupine-md/anoa-browser";
    license = lib.licenses.mit;
    mainProgram = "anoa";
    platforms = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" "x86_64-darwin" ];
  };
})
