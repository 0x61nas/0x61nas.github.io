{
  description = "anas's website - anashs server, tealstats, and opnshelfstats";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "x86_64-darwin"
        "aarch64-darwin"
      ];
      forAllSystems = nixpkgs.lib.genAttrs systems;

      mkAnashs =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.stdenv.mkDerivation {
          pname = "anashs";
          version = "1.0.0";
          src = ./anashs;
          buildPhase = ''
            runHook preBuild
            $CC -O2 -Wall -Wextra -pedantic -o anashs anashs.c
            runHook postBuild
          '';
          installPhase = ''
            runHook preInstall
            install -Dm755 anashs $out/bin/anashs
            runHook postInstall
          '';
          meta = with pkgs.lib; {
            description = "A not as stupid http server (anashs)";
            mainProgram = "anashs";
            platforms = platforms.unix;
          };
        };

      mkOpenshelfstats =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.buildGoModule {
          pname = "openshelfstats";
          version = "0.1.0";
          src = pkgs.lib.cleanSource ./opnshelfstats;
          vendorHash = null;
          ldflags = [
            "-s"
            "-w"
          ];
          meta = with pkgs.lib; {
            description = "Generate a static Opnshelf watch-stats page with cached posters and offline data";
            mainProgram = "openshelfstats";
            platforms = platforms.unix;
          };
        };

      mkTealstats =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.buildGoModule {
          pname = "tealstats";
          version = "0.3.0";
          src = pkgs.lib.cleanSource ./tealstats;
          vendorHash = null;
          ldflags = [
            "-s"
            "-w"
          ];
          meta = with pkgs.lib; {
            description = "Generate a static teal.fm listening stats page with cached artwork and offline data";
            mainProgram = "tealstats";
            platforms = platforms.unix;
          };
        };
    in
    {
      packages = forAllSystems (system: {
        anashs = mkAnashs system;
        openshelfstats = mkOpenshelfstats system;
        tealstats = mkTealstats system;
        default = self.packages.${system}.anashs;
      });

      apps = forAllSystems (system: {
        default = {
          type = "app";
          program = "${self.packages.${system}.anashs}/bin/anashs";
          meta = {
            description = "Serve the website with anashs";
          };
        };
        serve = {
          type = "app";
          program = "${self.packages.${system}.anashs}/bin/anashs";
          meta = {
            description = "Serve the website with anashs";
          };
        };
        openshelfstats = {
          type = "app";
          program = "${self.packages.${system}.openshelfstats}/bin/openshelfstats";
          meta = {
            description = "Generate the Opnshelf watch-stats page";
          };
        };
        tealstats = {
          type = "app";
          program = "${self.packages.${system}.tealstats}/bin/tealstats";
          meta = {
            description = "Generate the teal.fm listening stats page";
          };
        };
      });

      devShells = forAllSystems (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        {
          default = pkgs.mkShell {
            packages = with pkgs; [
              # Go (tealstats / opnshelfstats)
              go
              gopls
              gotools

              # C (anashs) + man pages
              gcc
              clang
              tinycc
              man-pages
              man-pages-posix
              glibc
              glibc.dev

              # Tools
              git
              onefetch
              nixfmt
            ];

            shellHook = ''
              export MANPATH="${pkgs.man-pages}/share/man:${pkgs.man-pages-posix}/share/man:$MANPATH"
              ${pkgs.git}/bin/git status .
              onefetch
            '';
          };
        }
      );

      formatter = forAllSystems (system: nixpkgs.legacyPackages.${system}.nixfmt);
    };
}
