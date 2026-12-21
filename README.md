# Liquid Greeter

A native GTK 4 greeter for greetd. OpenGL shaders refract the wallpaper
through the clock and login controls. The login controls soften the refracted
wallpaper inside their glass while keeping their edges sharp. skwd-paper renders
the wallpaper, and SDL 3 detects gamepads and maps prompts for Steam Deck,
Xbox and PlayStation.

![Password sign-in at 2560×1440](docs/password.webp)

The password screenshot uses the animated menu background from *The Last of Us Part II*.
[Steam Workshop wallpaper](https://steamcommunity.com/sharedfiles/filedetails/?id=2134446083)

![Controller PIN sign-in at 2560×1440 with the Minecraft Butterfly House wallpaper](docs/controller.webp)

The controller screenshot uses the animated *Minecraft Butterfly House* wallpaper.
[Steam Workshop wallpaper](https://steamcommunity.com/sharedfiles/filedetails/?id=3262132143)

![Idle greeter with the live Koi Pond Wallpaper Engine scene](docs/koi-pond.webp)

*Koi Pond* runs as a live Wallpaper Engine scene through skwd-paper.
[Steam Workshop scene](https://steamcommunity.com/sharedfiles/filedetails/?id=2967545956)

## Preview

Run this from a Wayland session with Nix flakes enabled.

```sh
nix run github:lucsoft/liquid-greeter
```

Set `LIQUID_GREETER_WALLPAPER` to an absolute path to a WebM video to try it in
the preview. The preview runs inside a nested Cage compositor and uses
`123456` as a demo credential.

Liquid Greeter uses [skwd-paper](https://github.com/liixini/skwd-wall) for
local videos and Wallpaper Engine scenes. The renderer shares GPU frames
with the Glass shader through its `present-plasma` interface. Video and scene
rendering require OpenGL external memory and semaphore support. The flake
includes the pinned x86-64 renderer. Set `LIQUID_GREETER_RENDERER` to an
absolute path to a compatible `skwd-paper-v2` binary to override it.

## NixOS

Add `inputs.liquid-greeter.url = "github:lucsoft/liquid-greeter";` to your
flake. Add `inputs.liquid-greeter.nixosModules.default` to the machine's
modules and configure it as follows.

```nix
{
  services.desktopManager.gnome.enable = true;
  services.displayManager.gdm.enable = false;
  services.liquidGreeter = {
    enable = true;
    user = "your-user";
    controllerPin.enable = true;
  };
}
```

The default session is GNOME Wayland. Set `services.liquidGreeter.sessionCommand`
to an executable to start a different Wayland session. GNOME disables its
screen lock under greetd. Use a GDM boot entry when you need GNOME's screen
lock. [NixOS manual](https://nixos.org/manual/nixos/stable/)

Install a local WebM wallpaper at `/var/lib/liquid-greeter/wallpaper.webm`
with mode `0644`. Set `services.liquidGreeter.wallpaper` to change the path.
For a scene, set that path to its project directory and set
`services.liquidGreeter.sceneAssets` to the Wallpaper Engine assets
directory. Both paths must be readable by the greeter before login.
With `services.liquidGreeter.allowWallpaperSelection = true`, the configured
user can select a different video by installing it as
`/var/lib/liquid-greeter/workshop/wallpaper.webm` with mode `0640`. The
directory passes its `greeter` group to new files. The selection applies the
next time greetd launches the greeter.

### Controller PIN

After activating the generation, run `sudo liquid-greeter-set-pin` to enroll
a six-digit PIN. This command reads it interactively and writes a root-only
yescrypt hash outside the Nix store. PAM pauses PIN attempts for 15 minutes
after five consecutive failures within 15 minutes. The account password
remains available in keyboard mode with the normal PAM policy. A PIN login
may leave GNOME Keyring locked.

Press B or Circle with the PIN field empty, or press Escape, to switch to
the password field. Controller activity brings the PIN view back.

### Artwork

Controller icons are from [Kenney Input Prompts 1.5A](https://kenney.nl/assets/input-prompts)
by Kenney and are available under [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/).
The repository includes the original vectors, including the outline D-pad variants.

The NixOS Snowflake from [NixOS branding](https://github.com/NixOS/branding)
is by Simon Frankau, Tim Cuthbertson and Daniel Baker and is available under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
