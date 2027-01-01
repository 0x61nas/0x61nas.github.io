# Anas's Homepage

Source for [thatsillyman.win](https://thatsillyman.win). The main product is the website itself; `anashs` is the small C HTTP server used to serve it.

## Nix flake

The root `flake.nix` packages the homepage (website content + `anashs`), and also exposes the `musicStats`/`openshelfstats` generators.

```sh
# serve the packaged homepage (builds, then serves the installed site)
nix run .

# or explicitly
nix run .#serve

# build the homepage package (installs site content + serve wrapper)
nix build .
# result -> ./result (serves with ./result/bin/serve-homepage)

# build/run the server binary only
nix build .#anashs
nix run .#anashs -- -p 8080 .

# dev shell (go, gcc/clang/tinycc, man pages, onefetch, ...)
nix develop
```


## NixOS service

The flake packages the site; you can run it as a plain systemd service that serves the packaged content:

```nix
# flake.nix (NixOS host)
{
  inputs.homepage.url = "github:0x61nas/0x61nas.github.io"; # or a local path

  outputs = { nixpkgs, homepage, ... }: {
    nixosConfigurations.myhost = nixpkgs.lib.nixosSystem {
      system = "x86_64-linux";
      modules = [
        ({ pkgs, ... }: {
          users.users.homepage = { isSystemUser = true; group = "homepage"; };
          users.groups.homepage = { };

          systemd.services.anas-homepage = {
            description = "Anas's Homepage";
            wantedBy = [ "multi-user.target" ];
            after = [ "network.target" ];
            serviceConfig = {
              ExecStart = "${homepage.packages.${pkgs.system}.default}/bin/serve-homepage -p 8080";
              User = "homepage";
              Group = "homepage";
              Restart = "on-failure";
              DynamicUser = true; # or keep the static user above
            };
          };

          networking.firewall.allowedTCPPorts = [ 8080 ];
        })
      ];
    };
  };
}
```

`serve-homepage` serves the site content installed in the package (`$out/share/anas-homepage/site`), so no working directory or extra files are needed. Put it behind a reverse proxy (nginx/caddy) for TLS/ports 80/443 as usual.
