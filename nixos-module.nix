{ config, lib, pkgs, ... }:

let
  cfg = config.services.liquidGreeter;
  greeter = cfg.package;
  pam = "${pkgs.linux-pam}/lib/security";
  pinDirectory = "/var/lib/liquid-greeter/pin";
  tallyDirectory = "${pinDirectory}/failures";
  workshopDirectory = "/var/lib/liquid-greeter/workshop";
  faillock = "dir=${tallyDirectory} deny=5 fail_interval=900 unlock_time=900";
  setPin = pkgs.writeShellApplication {
    name = "liquid-greeter-set-pin";
    runtimeInputs = [ pkgs.coreutils pkgs.db4 pkgs.mkpasswd ];
    text = ''
      if (( EUID != 0 )); then
        echo "Run liquid-greeter-set-pin as root." >&2
        exit 1
      fi
      if (( $# != 0 )); then
        echo "Enter the PIN interactively." >&2
        exit 1
      fi
      read -rsp 'New six-digit PIN: ' pin
      printf '\n'
      read -rsp 'Repeat PIN: ' confirmation
      printf '\n'
      if [[ ! "$pin" =~ ^[0-9]{6}$ || "$pin" != "$confirmation" ]]; then
        echo "The PIN must contain six digits and match the confirmation." >&2
        exit 1
      fi
      umask 077
      install -d -m 0700 ${pinDirectory} ${tallyDirectory}
      tmp=$(mktemp -d ${pinDirectory}/.new.XXXXXXXX)
      trap 'rm -rf -- "$tmp"' EXIT
      hash=$(printf '%s\n' "$pin" | mkpasswd --stdin --method=yescrypt)
      unset pin confirmation
      printf '%s\n%s\n' ${lib.escapeShellArg cfg.user} "$hash" | db_load -T -t hash "$tmp/pin.db"
      chmod 0600 "$tmp/pin.db"
      mv -fT "$tmp/pin.db" ${pinDirectory}/pin.db
    '';
  };
  gnomeSession = pkgs.writeShellScript "liquid-gnome-session" ''
    export XDG_SESSION_TYPE=wayland
    export XDG_SESSION_DESKTOP=gnome
    export XDG_CURRENT_DESKTOP=GNOME
    export GDMSESSION=gnome
    export DBUS_SESSION_BUS_ADDRESS="unix:path=$XDG_RUNTIME_DIR/bus"
    exec ${lib.getExe' pkgs.bash "bash"} -l -c 'exec "${lib.getExe' pkgs.gnome-session "gnome-session"}"'
  '';
  launcher = pkgs.writeShellScript "launch-liquid-greeter" ''
    export XDG_CACHE_HOME=/var/cache/liquid-greeter
    export LIQUID_GREETER_WALLPAPER=${lib.escapeShellArg cfg.wallpaper}
    ${lib.optionalString (cfg.renderer != null) ''
      export LIQUID_GREETER_RENDERER=${lib.escapeShellArg "${cfg.renderer}/bin/skwd-paper-v2"}
    ''}
    ${lib.optionalString (cfg.sceneAssets != null) ''
      export SKWD_WE_ASSETS=${lib.escapeShellArg cfg.sceneAssets}
    ''}
    ${lib.optionalString cfg.allowWallpaperSelection ''
      if [ -f ${workshopDirectory}/wallpaper.webm ] && [ -r ${workshopDirectory}/wallpaper.webm ]; then
        export LIQUID_GREETER_WALLPAPER=${workshopDirectory}/wallpaper.webm
      fi
    ''}
    ${lib.optionalString cfg.controllerPin.enable "export LIQUID_GREETER_PIN=1"}
    exec ${lib.getExe pkgs.cage} -s -- ${lib.getExe greeter} ${lib.escapeShellArg cfg.user} ${lib.escapeShellArg (toString cfg.sessionCommand)}
  '';
in
{
  options.services.liquidGreeter = {
    enable = lib.mkEnableOption "the native Liquid Glass greeter";
    package = lib.mkOption {
      type = lib.types.package;
      default = pkgs.callPackage ./package.nix { };
      defaultText = lib.literalExpression "pkgs.callPackage ./package.nix { }";
      description = "Liquid Greeter package to use.";
    };
    user = lib.mkOption {
      type = lib.types.str;
      description = "NixOS account offered by the greeter.";
    };
    wallpaper = lib.mkOption {
      type = lib.types.str;
      default = "/var/lib/liquid-greeter/wallpaper.webm";
      description = "Absolute path to a wallpaper video or an installed Wallpaper Engine scene directory readable by the greeter.";
    };
    renderer = lib.mkOption {
      type = lib.types.nullOr lib.types.package;
      default = null;
      description = "Optional skwd-paper package to use instead of the renderer bundled with Liquid Greeter.";
    };
    sceneAssets = lib.mkOption {
      type = lib.types.nullOr lib.types.str;
      default = null;
      description = "Absolute path to the Wallpaper Engine assets directory for scene rendering.";
    };
    sessionCommand = lib.mkOption {
      type = lib.types.path;
      default = gnomeSession;
      defaultText = lib.literalExpression "a launcher for the GNOME Wayland session";
      description = "Absolute path to the executable started after authentication.";
    };
    controllerPin.enable = lib.mkEnableOption "a separate six-digit controller PIN for greetd";
    allowWallpaperSelection = lib.mkEnableOption "wallpaper selection by the configured user";
  };

  config = lib.mkIf cfg.enable {
    assertions = [
      {
        assertion = cfg.sessionCommand != gnomeSession || config.services.desktopManager.gnome.enable;
        message = "The default Liquid Greeter session requires GNOME. Set sessionCommand for another Wayland session.";
      }
      {
        assertion = !config.services.displayManager.gdm.enable;
        message = "Liquid Greeter requires GDM disabled.";
      }
      {
        assertion = config.users.users.${cfg.user}.isNormalUser or false;
        message = "services.liquidGreeter.user must be a normal NixOS user.";
      }
      {
        assertion = !cfg.controllerPin.enable || config.security.shadow.enable;
        message = "Liquid Greeter controller PIN requires the standard NixOS login PAM stack.";
      }
    ];

    services.greetd = {
      enable = true;
      settings.default_session.command = toString launcher;
    };
    systemd.services.greetd.environment.XDG_SESSION_TYPE = "wayland";

    security.pam.services = lib.mkIf cfg.controllerPin.enable {
      greetd.rules.auth = lib.mkForce {
        nologin = {
          order = 100;
          control = "requisite";
          modulePath = "${pam}/pam_nologin.so";
        };
        # PIN falls through to the PIN substack. Password jumps over it.
        selectMethod = {
          order = 200;
          control = "[success=ignore ignore=2 default=die]";
          modulePath = "${greeter}/lib/security/pam_liquid_method.so";
        };
        pin = {
          order = 300;
          control = "substack";
          modulePath = "liquid-greeter-pin";
        };
        finishPin = {
          order = 400;
          control = "[success=1 default=die]";
          modulePath = "${pam}/pam_permit.so";
        };
        password = {
          order = 500;
          control = "substack";
          modulePath = "login";
        };
      };
      liquid-greeter-pin.text = ''
        auth requisite ${pam}/pam_faillock.so preauth silent ${faillock}
        auth [success=1 default=bad] ${pam}/pam_userdb.so db=${pinDirectory}/pin crypt=crypt
        auth [default=die] ${pam}/pam_faillock.so authfail ${faillock}
        auth required ${pam}/pam_faillock.so authsucc ${faillock}
      '';
    };
    environment.systemPackages = lib.optionals cfg.controllerPin.enable [ setPin ];

    systemd.tmpfiles.rules = [
      "d /var/cache/liquid-greeter 0750 greeter greeter -"
      "d /var/lib/liquid-greeter 0755 root root -"
    ] ++ lib.optionals cfg.controllerPin.enable [
      "d ${pinDirectory} 0700 root root -"
      "d ${tallyDirectory} 0700 root root -"
    ] ++ lib.optionals cfg.allowWallpaperSelection [
      "d ${workshopDirectory} 2750 ${cfg.user} greeter -"
    ];
  };
}
