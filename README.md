# Essora Audio 0.3.2
<p align="center">
  <img src="screenshot/essora-audio-gui.png" alt="Essora Audio GUI" width="900">
</p>
Essora Audio is a lightweight C/GTK3 audio control for PipeWire and WirePlumber. It combines the full Essora control window and the system-tray volume icon in a single process, designed for Essora, EssoraPup and Puppy Linux with XLibre or X11.

## Main features

- Native C and GTK3 interface.
- Uses the active GTK3 system theme instead of forcing Essora colours.
- Reads `~/.config/gtk-3.0/settings.ini` (or `$XDG_CONFIG_HOME/gtk-3.0/settings.ini`) and follows theme changes while running.
- One executable for both the tray icon and the full control window.
- Uses WirePlumber's official `wpctl` utility; no PulseAudio or `libpulse` dependency.
- Lists PipeWire outputs and inputs.
- Per-device volume from 0% to 150%.
- Mute, unmute and default-device selection.
- Essora tray icons for disconnected, muted, low, medium and high volume.
- Left click on the tray icon opens a compact volume popup with a visible slider.
- Mouse wheel over the tray icon changes the default output volume by 5% and briefly shows the slider.
- Middle click toggles mute on the default output.
- Right-click menu provides Open, Mute/Unmute, Test sound and Quit.
- Closing the main window hides it instead of stopping the tray icon.
- Automatic startup through `/etc/xdg/autostart/essora-audio.desktop`.
- Single-instance behavior: launching Essora Audio again opens the existing window.
- Automatic refresh and integrated diagnostic report.
- Detects `/run/user/UID`, `XDG_RUNTIME_DIR`, `PIPEWIRE_RUNTIME_DIR` and Puppy root runtime directories.
- Languages: English, Spanish, Catalan, German, French, Italian, Portuguese, Hungarian, Russian, Japanese, Chinese and Arabic.
- No systemd commands, sudo, pkexec or gksu.

## Tray operation

<p align="center">
  <img src="screenshot/essora-audio-tray.png" alt="Essora Audio Tray" width="900">
</p>

```text
Left click     Open or hide the compact volume slider
Mouse wheel    Raise or lower volume and briefly show the slider
Middle click   Mute or unmute the default output
Right click    Essora Audio menu and full control window
```

The autostart entry runs:

```sh
essora-audio --tray
```

This creates the tray icon without showing the large window. A left click opens a compact popup containing the system-themed volume slider, percentage, mute button and an **Open Essora Audio** button. Opening the application from the desktop menu brings the already running full window to the front.

## GTK3 theme integration

Essora Audio does not install or load an application colour stylesheet. GTK widgets, text, disabled states, menus, dialogs, the sidebar and the tray popup all use the current GTK3 theme. At startup it reads the user's `gtk-3.0/settings.ini` explicitly, which is useful in lightweight Puppy and Essora sessions where an XSettings daemon may not be running. The settings directory is watched, so changing `gtk-theme-name`, `gtk-icon-theme-name` or `gtk-font-name` updates the running program without restarting the tray applet.

## Runtime requirements

- GTK3
- PipeWire
- WirePlumber with `wpctl`

Optional:

- `pw-play` for the sound-test button
- `aplay` as the sound-test fallback

## Build requirements

On Debian or Devuan:

```sh
apt install build-essential pkg-config libgtk-3-dev
```

Compile:

```sh
./compile.sh
```

Run with the window visible:

```sh
./essora-audio
```

Run only in the tray:

```sh
./essora-audio --tray
```

Install as root:

```sh
make install
```

Create a Debian package without sudo:

```sh
./build-deb.sh
```

The package is written to `dist/`.

## PipeWire session detection

Essora Audio first uses the existing `PIPEWIRE_RUNTIME_DIR` or `XDG_RUNTIME_DIR`. If the PipeWire socket is not found there, it checks `/run/user/UID`, `/tmp/runtime-UID` and `/tmp/runtime-root` for Puppy sessions running as root. It only changes the environment passed to PipeWire commands and does not modify the user's session.

## pa-applet reference

The tray interaction was designed after reviewing pa-applet's practical desktop behavior. Essora Audio remains an independent implementation using PipeWire/WirePlumber rather than its PulseAudio backend.

## License

GNU General Public License version 3 or later.
