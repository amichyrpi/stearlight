#!/bin/bash
# Launch Valve's Plasma workspace on the display provided by Gamescope/XRDP.
set -eu
desktop=/opt/stearlight-desktop
unset LD_LIBRARY_PATH LD_PRELOAD EGL_PLATFORM XDG_DESKTOP_PORTAL_DIR
export PATH="$desktop/usr/bin:/usr/local/bin:/usr/bin:/bin"
export XDG_DATA_DIRS="$HOME/.local/share/flatpak/exports/share:$HOME/.local/share:/opt/stearlight-browser/usr/share:$desktop/usr/share:/usr/share"
export XDG_MENU_PREFIX=plasma-
export XDG_CONFIG_DIRS="$desktop/etc/xdg:/etc/xdg"
export XDG_CONFIG_HOME="$HOME/.config/stearlight-plasma"
export QT_PLUGIN_PATH="$desktop/usr/lib/qt6/plugins:$desktop/usr/lib/qt/plugins"
export QML_IMPORT_PATH="$desktop/usr/lib/qt6/qml"
export QML2_IMPORT_PATH="$QML_IMPORT_PATH"
export QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=software
export QT_XCB_GL_INTEGRATION=none
# Qt's private Frame libc cannot share SysV image buffers with the guest X
# server through PRoot. Send the software backing store over X11 instead.
export QT_XCB_NO_MITSHM=1
export QT_FORCE_STDERR_LOGGING=1
export FONTCONFIG_PATH="$desktop/etc/fonts"
export FONTCONFIG_FILE=/opt/quest/desktop-fonts.conf
export LOCPATH="$desktop/usr/lib/locale"
eval "$(/usr/bin/python3 /opt/quest/desktop-defaults.py locale)"
export XCURSOR_PATH="$desktop/usr/share/icons:/usr/share/icons"
export XCURSOR_THEME=breeze_cursors
export GSETTINGS_SCHEMA_DIR="$desktop/usr/share/glib-2.0/schemas"
export VLC_PLUGIN_PATH="$desktop/usr/lib/vlc/plugins"
export SPA_PLUGIN_DIR="$desktop/usr/lib/spa-0.2"
export KDE_FULL_SESSION=true KDE_SESSION_VERSION=6
export XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=KDE XDG_SESSION_TYPE=x11
export KDE_SKIP_SYSTEMD_BOOT=1
export GLIBC_TUNABLES=glibc.pthread.rseq=0
mkdir -p "$XDG_CONFIG_HOME" "$HOME/Desktop" "$HOME/.local/share/applications"
printf '[General]\nsystemdBoot=false\n' >"$XDG_CONFIG_HOME/startkderc"
printf '[Basic Settings]\nIndexing-Enabled=false\n' >"$XDG_CONFIG_HOME/baloofilerc"
if [ ! -f "$XDG_CONFIG_HOME/kdeglobals" ];then
 printf '[KDE]\nwidgetStyle=Breeze\n[General]\nColorScheme=Vapor\n[Icons]\nTheme=breeze-dark\n' >"$XDG_CONFIG_HOME/kdeglobals"
fi
if ! grep -qF '[Colors:View]' "$XDG_CONFIG_HOME/kdeglobals";then
 cat "$desktop/usr/share/color-schemes/Vapor.colors" >>"$XDG_CONFIG_HOME/kdeglobals"
fi
if [ ! -f "$XDG_CONFIG_HOME/plasmarc" ];then
 printf '[Theme]\nname=Vapor\n' >"$XDG_CONFIG_HOME/plasmarc"
fi
if [ ! -f "$XDG_CONFIG_HOME/kwinrc" ];then
 printf '[Compositing]\nEnabled=false\n' >"$XDG_CONFIG_HOME/kwinrc"
fi
if [ ! -f "$XDG_CONFIG_HOME/kscreenlockerrc" ];then
 printf '[Daemon]\nAutolock=false\nLockOnResume=false\n' >"$XDG_CONFIG_HOME/kscreenlockerrc"
fi
# Let Plasma build its panel from the shipped look-and-feel and layout.
configuration="$XDG_CONFIG_HOME/plasma-org.kde.plasma.desktop-appletsrc"
# Plasma assigns desktop containment IDs when it creates the first activity.
# Apply defaults to real folder views rather than assuming containment 1.
if [ -f "$configuration" ];then
/usr/bin/python3 - "$configuration" <<'PY'
import configparser, re, sys
from pathlib import Path
path = Path(sys.argv[1])
config = configparser.RawConfigParser(strict=False)
config.optionxform = str
config.read(path)
folders = [section for section in config.sections()
           if re.fullmatch(r'Containments\]\[\d+', section)
           and config.get(section, 'plugin', fallback='') == 'org.kde.plasma.folder']
for section in list(config.sections()):
    match = re.fullmatch(r'(Containments\]\[\d+)\]\[(Configuration\]\[General|Wallpaper\]\[org.kde.image\]\[General)', section)
    if match and not config.has_section(match[1]):
        config.remove_section(section)
for folder in folders:
    for section, key, value in [
        (folder + '][Configuration][General', 'url', 'file:///home/stearlight/Desktop'),
        (folder + '][Wallpaper][org.kde.image][General', 'Image',
         'file:///opt/stearlight-desktop/usr/share/wallpapers/Steam Deck Logo Default.jpg')]:
        if not config.has_section(section):
            config.add_section(section)
        if not config.has_option(section, key):
            config.set(section, key, value)
with path.open('w') as stream:
    config.write(stream, space_around_delimiters=False)
PY
fi
/usr/bin/python3 /opt/quest/desktop-defaults.py
# The minimal session does not run the full login autostart that normally
# initializes KDE's application database.
if [ "${1:-remote}" = headset ];then
 parent_runtime="$XDG_RUNTIME_DIR"
 export XDG_RUNTIME_DIR="$parent_runtime/stearlight-plasma"
 mkdir -p "$XDG_RUNTIME_DIR/pulse"
 chmod 700 "$XDG_RUNTIME_DIR"
 ln -sf "$parent_runtime/pulse/native" "$XDG_RUNTIME_DIR/pulse/native"
 export WAYLAND_DISPLAY=wayland-0 XDG_SESSION_TYPE=wayland QT_QPA_PLATFORM=xcb
 export KWIN_COMPOSE=Q QT_QPA_OFFSCREEN_NO_GLX=1
 # Plasma uses nested Wayland; KWin's outer window uses the shared Xwayland
 # so Gamescope can give Desktop its own app identity and input focus.
 # Legacy X11 clients also share that server, avoiding a second Xwayland.
 # The APK already owns a private bus. Reuse it rather than adding another
 # permanent child just for the headset workspace. KDE's activation services
 # inherit the nested display and the relocated Frame libraries.
 export DBUS_SESSION_BUS_ADDRESS=unix:path="$parent_runtime/bus"
 for service in "$desktop/usr/share/dbus-1/services/"*.service;do
  ln -sf "$service" "/run/stearlight/quest/desktop-services/${service##*/}"
 done
 /usr/bin/dbus-update-activation-environment DBUS_SESSION_BUS_ADDRESS PATH XDG_DATA_DIRS XDG_CONFIG_DIRS \
  XDG_CONFIG_HOME XDG_RUNTIME_DIR WAYLAND_DISPLAY XDG_SESSION_TYPE \
  XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP QT_QPA_PLATFORM QT_PLUGIN_PATH \
  QML_IMPORT_PATH QML2_IMPORT_PATH QT_QUICK_BACKEND QT_XCB_NO_MITSHM \
  FONTCONFIG_PATH FONTCONFIG_FILE LANG LC_ALL LANGUAGE VLC_PLUGIN_PATH SPA_PLUGIN_DIR STEARLIGHT_DESKTOP_INSTANCE
 # KDE's Xwayland gives Steam a GLX-capable X11 window inside the workspace.
 # The outer Gamescope display stays on its existing software path.
 XWAYLAND_NO_GLAMOR=1 LIBGL_ALWAYS_SOFTWARE=1 env -u GALLIUM_DRIVER -u MESA_LOADER_DRIVER_OVERRIDE \
  -u LIBGL_KOPPER_DISABLE -u LIBGL_KOPPER_DRI2 "$desktop/usr/bin/kwin_wayland" --xwayland --socket wayland-0 \
  --x11-display "$DISPLAY" --width 1280 --height 800 --no-lockscreen \
  -qwindowicon /opt/quest/desktop-icons/desktop.png --exit-with-session /opt/quest/plasma-core-session.sh &
 kwin=$!
 trap 'kill "$kwin" 2>/dev/null || true' EXIT
 trap 'exit 143' TERM
 trap 'exit 130' INT
 wait "$kwin"
 exit 0
fi
export DBUS_SESSION_BUS_ADDRESS=$("$desktop/usr/bin/dbus-daemon" --session --fork --print-address)
exec /opt/quest/plasma-core-session.sh remote
