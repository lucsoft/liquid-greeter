{ lib
, stdenvNoCC
, stdenv
, fetchurl
, autoPatchelfHook
, alsa-lib
, dav1d
, libdrm
, libglvnd
, libpulseaudio
, libva-minimal
, libxkbcommon
, libyuv
, shaderc
, vulkan-loader
, wayland
, zlib
, version ? "1.0.0-beta.29"
}:

# Use the release from wpebg, patched against the active nixpkgs.
let
  runtime = [ libglvnd libxkbcommon vulkan-loader wayland ];
in

stdenvNoCC.mkDerivation {
  pname = "skwd-paper";
  inherit version;

  src = fetchurl {
    url = "https://github.com/liixini/skwd-wall/releases/download/v${version}/skwd-paper-nixos-x86_64-${version}.tar.gz";
    hash = "sha256-FOwK6x+BkfPu5MYcULaUnJY2k6mF3K+6wPPPpJjfd+w=";
  };

  nativeBuildInputs = [ autoPatchelfHook ];

  buildInputs = [
    alsa-lib
    dav1d
    libdrm
    libpulseaudio
    libva-minimal
    libyuv
    shaderc
    stdenv.cc.cc.lib
    zlib
  ] ++ runtime;

  # dlopened, so autoPatchelf cannot see them.
  runtimeDependencies = runtime;

  unpackPhase = ''
    mkdir package
    tar -xf "$src" -C package
  '';

  installPhase = ''
    mkdir -p "$out"
    cp -a package/usr/. "$out/"
    chmod -R u+w "$out"
  '';

  # Upstream's rpaths point at its own nixpkgs.
  preFixup = ''
    while IFS= read -r -d "" file; do
      if isELF "$file"; then
        patchelf --remove-rpath "$file"
      fi
    done < <(find "$out" -type f -print0)
  '';

  dontConfigure = true;
  dontBuild = true;
  dontStrip = true;

  doInstallCheck = true;
  installCheckPhase = ''
    "$out/bin/skwd-paper-v2" --version
  '';

  meta = {
    description = "Vulkan renderer for videos and Wallpaper Engine scenes";
    homepage = "https://github.com/liixini/skwd-paper";
    license = lib.licenses.mit;
    platforms = [ "x86_64-linux" ];
    sourceProvenance = [ lib.sourceTypes.binaryNativeCode ];
  };
}
