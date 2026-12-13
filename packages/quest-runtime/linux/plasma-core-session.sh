#!/bin/bash
set -eu
desktop=/opt/stearlight-desktop
if [ "${1:-}" = remote ];then
 "$desktop/usr/bin/kwin_x11" --replace &
fi
if [ "${XDG_SESSION_TYPE:-}" = wayland ];then
export WAYLAND_DISPLAY=wayland-0 QT_QPA_PLATFORM=wayland
# A killed KWin can leave its socket file behind. Wait for a listener.
/usr/bin/python3 - "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" <<'PY'
import socket
import sys
import time

deadline = time.monotonic() + 10
while time.monotonic() < deadline:
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(0.1)
        try:
            connection.connect(sys.argv[1])
        except OSError:
            time.sleep(0.1)
        else:
            break
else:
    sys.exit('KWin did not accept connections on its Wayland socket')
PY
 /usr/bin/dbus-update-activation-environment WAYLAND_DISPLAY DISPLAY
fi
# Use KDE's shipped splash and real startup stages. The desktop stage comes
# from plasmashell once its workspace is ready; no replacement animation.
"$desktop/usr/bin/ksplashqml" org.kde.breeze.desktop --nofork &
splash=$!
cleanup() {
 kill "$splash" "${shell:-}" 2>/dev/null || true
 wait "$splash" 2>/dev/null || true
}
trap cleanup EXIT
stage_splash() {
 /usr/bin/dbus-send --session --print-reply --reply-timeout=200 --dest=org.kde.KSplash /KSplash \
  org.kde.KSplash.setStage "string:$1" >/dev/null 2>&1
}
for attempt in {1..12};do
 stage_splash startPlasma && break
 sleep 0.1
done
stage_splash kcminit || true
"$desktop/usr/bin/kbuildsycoca6" --noincremental
for stage in ksmserver wm;do
 stage_splash "$stage" || true
done
# The workspace, window manager and activity service supply the desktop.
# Full login-session autostart exceeds Quest's Android child-process limit.
/usr/bin/python3 - <<'PY'
import os, shlex
from pathlib import Path
path = Path('/run/stearlight/quest/desktop-shell.env')
keys = ['DISPLAY', 'WAYLAND_DISPLAY', 'XDG_RUNTIME_DIR', 'XDG_SESSION_TYPE', 'STEARLIGHT_DESKTOP_INSTANCE',
        'DBUS_SESSION_BUS_ADDRESS', 'PULSE_SERVER', 'XDG_CONFIG_HOME',
        'XDG_DATA_DIRS', 'QT_PLUGIN_PATH', 'QML_IMPORT_PATH', 'QML2_IMPORT_PATH',
        'QT_QPA_PLATFORM', 'QT_QUICK_BACKEND', 'FONTCONFIG_PATH', 'FONTCONFIG_FILE',
        'LANG', 'LC_ALL', 'LANGUAGE', 'SPA_PLUGIN_DIR']
temporary = path.with_suffix('.next')
temporary.write_text(''.join('export ' + key + '=' + shlex.quote(os.environ[key]) + '\n'
                             for key in keys if key in os.environ))
temporary.chmod(0o600)
temporary.replace(path)
PY
"$desktop/usr/bin/plasmashell" &
shell=$!
# Finish the startup stages when the actual shell accepts requests. Sending
# every stage before launching it interrupts Breeze's logo fade-in.
for attempt in {1..100};do
 if /usr/bin/dbus-send --session --print-reply --dest=org.kde.plasmashell /PlasmaShell \
  org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1;then
  stage_splash ready || true
  break
 fi
 kill -0 "$shell" 2>/dev/null || break
 sleep 0.1
done
wait "$shell"
