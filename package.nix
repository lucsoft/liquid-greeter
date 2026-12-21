{ cage
, callPackage
, imagemagick
, gettext
, lib
, stdenv
, pkg-config
, makeWrapper
, wrapGAppsHook4
, gtk4
, inter
, fontconfig
, libepoxy
, json-glib
, sdl3
, nixos-icons
, linux-pam
}:

let
  renderer = if stdenv.hostPlatform.isx86_64 then callPackage ./skwd-paper.nix { } else null;
in
stdenv.mkDerivation {
  pname = "liquid-greeter-native";
  version = "0.1.0";
  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [ ./assets ./native ./po ];
  };
  strictDeps = true;
  nativeBuildInputs = [ imagemagick gettext pkg-config makeWrapper wrapGAppsHook4 ];
  buildInputs = [
    gtk4 fontconfig libepoxy json-glib sdl3 linux-pam
  ];

  buildPhase = ''
    runHook preBuild
    magick -size 1600x900 radial-gradient:'#344652-#10161d' assets/fallback.png
    cp ${nixos-icons}/share/icons/hicolor/128x128/apps/nix-snowflake-white.png assets/nix-snowflake.png
    $CC -std=gnu11 -Wall -Wextra -O2 -DGREETER_DATA=\"$out/share/liquid-greeter\" \
      -DGREETER_FONTS=\"${inter}/share/fonts\" \
      -DGREETER_LOCALE=\"$out/share/locale\" \
      -DSKWD_PAPER=\"${lib.optionalString (renderer != null) "${renderer}/bin/skwd-paper-v2"}\" \
      $(pkg-config --cflags gtk4 fontconfig epoxy json-glib-1.0 sdl3) \
      native/main.c native/surface.c native/skwd.c native/auth.c -o liquid-greeter \
      $(pkg-config --libs gtk4 fontconfig epoxy json-glib-1.0 sdl3) -lm
    $CC -std=gnu11 -Wall -Wextra -O2 -shared -fPIC native/pam-method.c -o pam_liquid_method.so -lpam
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -Dm755 liquid-greeter "$out/bin/liquid-greeter"
    install -Dm755 pam_liquid_method.so "$out/lib/security/pam_liquid_method.so"
    mkdir -p "$out/share/locale/de/LC_MESSAGES"
    msgfmt --check -o "$out/share/locale/de/LC_MESSAGES/liquid-greeter.mo" po/de.po
    install -Dm644 -t "$out/share/liquid-greeter" \
      assets/*.png assets/glass.vert assets/glass.frag native/style.css
    cp -r assets/kenney "$out/share/liquid-greeter/"
    makeWrapper ${lib.getExe cage} "$out/bin/preview-liquid-greeter" \
      --set WLR_BACKENDS wayland \
      --add-flags "-s -- $out/bin/liquid-greeter --preview"
    runHook postInstall
  '';

  meta = {
    description = "Native Liquid Glass greeter for greetd";
    homepage = "https://github.com/lucsoft/liquid-greeter";
    mainProgram = "liquid-greeter";
    platforms = lib.platforms.linux;
  };
}
