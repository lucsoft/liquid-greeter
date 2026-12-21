{
  description = "Native Liquid Glass greeter for greetd";

  inputs.nixpkgs.url =
    "tarball+https://releases.nixos.org/nixos/26.11/nixos-26.11.3145.278fc0985ac9/nixexprs.tar.xz";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forSystems = nixpkgs.lib.genAttrs systems;
    in
    {
      packages = forSystems (system: {
        default = nixpkgs.legacyPackages.${system}.callPackage ./package.nix { };
        liquid-greeter = self.packages.${system}.default;
      });

      apps = forSystems (system: {
        default = {
          type = "app";
          program = "${self.packages.${system}.default}/bin/preview-liquid-greeter";
          meta.description = "Preview Liquid Greeter in a nested Wayland compositor";
        };
      });

      nixosModules.default = import ./nixos-module.nix;
    };
}
