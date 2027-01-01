{
  description = "anas's website - anashs server, musicStats, and opnshelfstats";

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

      version =
        if (self ? dirtyShortRev) then
          self.dirtyShortRev
        else if (self ? shortRev) then
          self.shortRev
        else
          "dev";

      mkAnashs =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.stdenv.mkDerivation {
          pname = "anashs";
          inherit version;
          src = builtins.path {
            path = ./anashs;
            name = "anashs-src";
          };

          buildPhase = ''
            runHook preBuild
            $CC -O3 -Wall -Wextra -pedantic -o anashs anashs.c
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

      mkHomepage =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          anashs = mkAnashs system;
        in
        pkgs.stdenv.mkDerivation {
          pname = "anas-homepage";
          inherit version;
          src = pkgs.lib.cleanSource ./.;
          dontBuild = true;

          installPhase = ''
            runHook preInstall

            mkdir -p $out/share/anas-homepage/site
            cp -a ./. $out/share/anas-homepage/site/

            mkdir -p $out/bin
            cat > $out/bin/serve-homepage <<EOF
            #!/bin/sh
            set -eu
            exec ${anashs}/bin/anashs "\$@" "$out/share/anas-homepage/site"
            EOF
            chmod +x $out/bin/serve-homepage

            ln -s $out/bin/serve-homepage $out/bin/anashs

            runHook postInstall
          '';

          meta = with pkgs.lib; {
            description = "Anas's Homepage";
            mainProgram = "serve-homepage";
            platforms = platforms.unix;
          };
        };

      mkopnshelfstats =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.stdenv.mkDerivation {
          pname = "opnshelfstats";
          inherit version;
          src = pkgs.lib.cleanSource ./.;

          buildPhase = ''
            runHook preBuild
            sh templates_builder/build_generators.sh "$PWD/build" opnshelfstats
            runHook postBuild
          '';

          installPhase = ''
            runHook preInstall
            install -Dm755 build/opnshelfstats $out/libexec/opnshelfstats
            mkdir -p $out/bin
            cat > $out/bin/opnshelfstats <<EOF
            #!/bin/sh
            export PATH="${pkgs.curl}/bin:\$PATH"
            exec $out/libexec/opnshelfstats "\$@"
            EOF
            chmod +x $out/bin/opnshelfstats
            runHook postInstall
          '';

          meta = with pkgs.lib; {
            description = "Generate a static Opnshelf watch-stats page with cached posters and offline data";
            mainProgram = "opnshelfstats";
            platforms = platforms.unix;
          };
        };

      mkMusicStats =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.stdenv.mkDerivation {
          pname = "musicStats";
          inherit version;
          src = pkgs.lib.cleanSource ./.;

          buildPhase = ''
            runHook preBuild
            sh templates_builder/build_generators.sh "$PWD/build" musicStats
            runHook postBuild
          '';

          installPhase = ''
            runHook preInstall
            install -Dm755 build/musicStats $out/libexec/musicStats
            mkdir -p $out/bin
            cat > $out/bin/musicStats <<EOF
            #!/bin/sh
            export PATH="${pkgs.curl}/bin:\$PATH"
            exec $out/libexec/musicStats "\$@"
            EOF
            chmod +x $out/bin/musicStats
            runHook postInstall
          '';

          meta = with pkgs.lib; {
            description = "Generate a static teal.fm listening stats page with cached artwork and offline data";
            mainProgram = "musicStats";
            platforms = platforms.unix;
          };
        };

      mkManuals =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.stdenv.mkDerivation {
          pname = "manuals-gen";
          inherit version;
          src = pkgs.lib.cleanSource ./.;

          buildPhase = ''
            runHook preBuild
            sh templates_builder/build_generators.sh "$PWD/build" manuals
            runHook postBuild
          '';

          installPhase = ''
            runHook preInstall
            install -Dm755 build/manuals $out/bin/manuals-gen
            install -Dm755 build/archive $out/bin/resume-archive-gen
            install -Dm755 build/patches $out/bin/patches-gen
            install -Dm755 build/wmp $out/bin/wmp-gen
            install -Dm755 build/articles $out/bin/articles-gen
            install -Dm755 build/screenshots $out/bin/screenshots-gen
            install -Dm755 build/tree $out/bin/tree-gen
            install -Dm755 build/rss $out/bin/rss-gen
            install -Dm755 build/syscall-table $out/bin/syscall-table-gen
            install -Dm755 build/freebsd-syscalls $out/bin/freebsd-syscalls-gen
            install -Dm755 build/openbsd-syscalls $out/bin/openbsd-syscalls-gen
            install -Dm755 build/opnshelfstats $out/bin/opnshelfstats-gen
            runHook postInstall
          '';

          meta = with pkgs.lib; {
            description = "Generate the static manuals index page";
            mainProgram = "manuals-gen";
            platforms = platforms.unix;
          };
        };
    in
    {
      packages = forAllSystems (system: {
        homepage = mkHomepage system;
        anashs = mkAnashs system;
        opnshelfstats = mkopnshelfstats system;
        musicStats = mkMusicStats system;
        manuals = mkManuals system;
        default = self.packages.${system}.homepage;
      });

      apps = forAllSystems (system: {
        default = {
          type = "app";
          program = "${self.packages.${system}.homepage}/bin/serve-homepage";
          meta = {
            description = "Serve Anas's Homepage";
          };
        };
        serve = {
          type = "app";
          program = "${self.packages.${system}.homepage}/bin/serve-homepage";
          meta = {
            description = "Serve Anas's Homepage";
          };
        };
        homepage = {
          type = "app";
          program = "${self.packages.${system}.homepage}/bin/serve-homepage";
          meta = {
            description = "Serve Anas's Homepage";
          };
        };
        anashs = {
          type = "app";
          program = "${self.packages.${system}.anashs}/bin/anashs";
          meta = {
            description = "Run the anashs web server";
          };
        };
        opnshelfstats = {
          type = "app";
          program = "${self.packages.${system}.opnshelfstats}/bin/opnshelfstats";
          meta = {
            description = "Generate the Opnshelf watch-stats page";
          };
        };
        musicStats = {
          type = "app";
          program = "${self.packages.${system}.musicStats}/bin/musicStats";
          meta = {
            description = "Generate the teal.fm listening stats page";
          };
        };
        manuals = {
          type = "app";
          program = "${self.packages.${system}.manuals}/bin/manuals-gen";
          meta = {
            description = "Generate the manuals index page";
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
              curl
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
