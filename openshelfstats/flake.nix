{
  description = "Generate a static OpenShelf watch-stats page from AT Protocol collections, with TMDB metadata, cached posters, and an offline JSON cache";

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

      mkPackage =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        pkgs.buildGoModule {
          pname = "openshelfstats";
          version = "0.1.0";
          src = pkgs.lib.cleanSource ./.;
          vendorHash = null;
          ldflags = [
            "-s"
            "-w"
          ];
          meta = with pkgs.lib; {
            description = "Generate a static OpenShelf watch-stats page with cached posters and offline data";
            mainProgram = "openshelfstats";
            platforms = platforms.unix;
          };
        };
    in
    {
      packages = forAllSystems (system: {
        default = mkPackage system;
      });

      apps = forAllSystems (system: {
        default = {
          type = "app";
          program = "${self.packages.${system}.default}/bin/openshelfstats";
          meta = {
            description = "Generate the OpenShelf watch-stats page";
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
              go
              gopls
              gotools
              nixfmt
            ];
          };
        }
      );

      formatter = forAllSystems (system: nixpkgs.legacyPackages.${system}.nixfmt);
    };
}
