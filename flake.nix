{
  description = "anoa: a browser driven from the command line (CDP, MCP, live view, agent CLI)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    # nixpkgs dropped x86_64-darwin in 26.11; Intel Macs build from the last release that has it.
    # (The Homebrew cask is a universal binary and the simpler way onto an Intel Mac.)
    nixpkgs-x86_64-darwin.url = "github:NixOS/nixpkgs/nixpkgs-26.05-darwin";
  };

  outputs = { self, nixpkgs, nixpkgs-x86_64-darwin }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" "x86_64-darwin" ];
      pkgsFor = system:
        (if system == "x86_64-darwin" then nixpkgs-x86_64-darwin else nixpkgs).legacyPackages.${system};
      forEach = f: nixpkgs.lib.genAttrs systems (system: f (pkgsFor system));

      # Keep in step with kAppVersion in src/common.hpp; the package's install check fails
      # when `anoa --version` disagrees.
      version = "2.0.0";
    in
    {
      packages = forEach (pkgs: rec {
        anoa = pkgs.callPackage ./nix/anoa.nix { inherit version; };
        default = anoa;
      });

      # nix run github:porcupine-md/anoa-browser -- --headless --port 9222
      apps = forEach (pkgs:
        let anoa = self.packages.${pkgs.stdenv.hostPlatform.system}.anoa; in rec {
          anoa-app = {
            type = "app";
            program = "${anoa}/bin/anoa";
            meta.description = anoa.meta.description;
          };
          default = anoa-app;
        });

      # The build inputs plus what the test suites want (node for test/*.mjs).
      devShells = forEach (pkgs: {
        default = pkgs.mkShell {
          inputsFrom = [ self.packages.${pkgs.stdenv.hostPlatform.system}.anoa ];
          packages = [ pkgs.nodejs ];
        };
      });

      formatter = forEach (pkgs: pkgs.nixpkgs-fmt);
    };
}
