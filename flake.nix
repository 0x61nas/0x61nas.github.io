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
            $CC -O2 -Wall -Wextra -o tt templates_builder/tt.c
            ./tt opnshelfstats/template.html.tt > opnshelfstats_page.h
            ./tt opnshelfstats/review_template.html.tt > ops_review_page.h
            $CC -O2 -Wall -Wextra -Itemplates_builder -I. -o opnshelfstats-bin \
              templates_builder/ops_main.c templates_builder/ops_util.c templates_builder/ops_json.c templates_builder/ops_cache.c \
              templates_builder/ops_net.c templates_builder/ops_stats.c templates_builder/ops_image.c templates_builder/ops_render.c \
              templates_builder/atproto.c templates_builder/teal_http.c templates_builder/teal_util.c -lm -pthread
            runHook postBuild
          '';

          installPhase = ''
            runHook preInstall
            install -Dm755 opnshelfstats-bin $out/libexec/opnshelfstats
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

      mkTealstats =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.stdenv.mkDerivation {
          pname = "tealstats";
          inherit version;
          src = pkgs.lib.cleanSource ./.;

          buildPhase = ''
            runHook preBuild
            $CC -O2 -Wall -Wextra -o tt templates_builder/tt.c
            ./tt tealstats/template.html.tt > tealstats_page.h
            ./tt tealstats/playlist_template.html.tt > playlist_page.h
            ./tt tealstats/review_template.html.tt > teal_review_page.h
            $CC -O2 -Wall -Wextra -I. -Itemplates_builder -o tealstats-bin \
              templates_builder/teal_main.c templates_builder/atproto.c templates_builder/teal_util.c templates_builder/teal_cache.c templates_builder/teal_net.c \
              templates_builder/teal_http.c templates_builder/teal_media.c templates_builder/teal_stats.c templates_builder/teal_playlist.c templates_builder/teal_render.c \
              templates_builder/ops_util.c templates_builder/ops_json.c templates_builder/ops_image.c -lm -pthread
            runHook postBuild
          '';

          installPhase = ''
            runHook preInstall
            install -Dm755 tealstats-bin $out/libexec/tealstats
            mkdir -p $out/bin
            cat > $out/bin/tealstats <<EOF
            #!/bin/sh
            export PATH="${pkgs.curl}/bin:\$PATH"
            exec $out/libexec/tealstats "\$@"
            EOF
            chmod +x $out/bin/tealstats
            runHook postInstall
          '';

          meta = with pkgs.lib; {
            description = "Generate a static teal.fm listening stats page with cached artwork and offline data";
            mainProgram = "tealstats";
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
            $CC -O2 -Wall -Wextra -o tt templates_builder/tt.c
            ./tt manuals/index.html.tt > manuals_page.h
            ./tt resume/archive/index.html.tt > archive_page.h
            ./tt patches/index.html.tt > patches_page.h
            ./tt WMP/index.html.tt > wmp_page.h
            ./tt articles/index.html.tt > articles_page.h
            ./tt screanshots/index.html.tt > screenshots_page.h
            ./tt tree/index.html.tt > tree_page.h
            ./tt rss.xml.tt > rss_page.h
            ./tt linux/syscall-table/index.html.tt > syscalls_page.h
            ./tt resources/freebsd/syscall-table/index.html.tt > freebsd_syscalls_page.h
            ./tt resources/openbsd/syscall-table/index.html.tt > openbsd_page.h
            ./tt opnshelfstats/template.html.tt > opnshelfstats_page.h
            ./tt opnshelfstats/review_template.html.tt > ops_review_page.h
            $CC -O2 -Wall -Wextra -I. -o manuals-gen templates_builder/manuals.c
            $CC -O2 -Wall -Wextra -I. \
              '-DPAGE_HEADER="archive_page.h"' \
              '-DDEFAULT_DIR="resume/archive"' \
              -o resume-archive-gen templates_builder/manuals.c
            $CC -O2 -Wall -Wextra -I. \
              '-DPAGE_HEADER="patches_page.h"' \
              '-DDEFAULT_DIR="patches"' \
              -o patches-gen templates_builder/manuals.c
            $CC -O2 -Wall -Wextra -I. \
              '-DPAGE_HEADER="wmp_page.h"' \
              '-DDEFAULT_DIR="WMP"' \
              -o wmp-gen templates_builder/manuals.c
            $CC -O2 -Wall -Wextra -I. \
              '-DPAGE_HEADER="articles_page.h"' \
              '-DDEFAULT_DIR="articles"' \
              -DLIST_DIRS \
              -o articles-gen templates_builder/manuals.c
            $CC -O2 -Wall -Wextra -I. \
              '-DPAGE_HEADER="screenshots_page.h"' \
              '-DDEFAULT_DIR="screanshots"' \
              -o screenshots-gen templates_builder/manuals.c
            $CC -O2 -Wall -Wextra -I. -o tree-gen templates_builder/tree.c
            $CC -O2 -Wall -Wextra -I. -o rss-gen templates_builder/rss.c
            $CC -O2 -Wall -Wextra -I. -o syscall-table-gen templates_builder/syscall_table.c
            $CC -O2 -Wall -Wextra -I. -o freebsd-syscalls-gen templates_builder/freebsd_syscalls.c
            $CC -O2 -Wall -Wextra -I. -o openbsd-syscalls-gen templates_builder/openbsd_syscalls.c
            $CC -O2 -Wall -Wextra -Itemplates_builder -I. -o opnshelfstats-gen \
              templates_builder/ops_main.c templates_builder/ops_util.c templates_builder/ops_json.c templates_builder/ops_cache.c \
              templates_builder/ops_net.c templates_builder/ops_stats.c templates_builder/ops_image.c templates_builder/ops_render.c \
              templates_builder/atproto.c templates_builder/teal_http.c templates_builder/teal_util.c -lm -pthread
            runHook postBuild
          '';

          installPhase = ''
            runHook preInstall
            install -Dm755 manuals-gen $out/bin/manuals-gen
            install -Dm755 resume-archive-gen $out/bin/resume-archive-gen
            install -Dm755 patches-gen $out/bin/patches-gen
            install -Dm755 wmp-gen $out/bin/wmp-gen
            install -Dm755 articles-gen $out/bin/articles-gen
            install -Dm755 screenshots-gen $out/bin/screenshots-gen
            install -Dm755 tree-gen $out/bin/tree-gen
            install -Dm755 rss-gen $out/bin/rss-gen
            install -Dm755 syscall-table-gen $out/bin/syscall-table-gen
            install -Dm755 freebsd-syscalls-gen $out/bin/freebsd-syscalls-gen
            install -Dm755 openbsd-syscalls-gen $out/bin/openbsd-syscalls-gen
            install -Dm755 opnshelfstats-gen $out/bin/opnshelfstats-gen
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
        tealstats = mkTealstats system;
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
        tealstats = {
          type = "app";
          program = "${self.packages.${system}.tealstats}/bin/tealstats";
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
