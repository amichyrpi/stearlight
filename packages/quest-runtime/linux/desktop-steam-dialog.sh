#!/bin/bash
# Valve's steam_msg.sh passes Zenity options. Use Plasma's dialog on the
# headset's nested X11 desktop.
set -eu
title=Steam
dialog=--error
message=
for argument in "$@"; do
 case "$argument" in
  --title=*) title=${argument#*=} ;;
  --warning) dialog=--sorry ;;
  --text=*) message=${argument#*=} ;;
 esac
done

# The nested X server uses software rendering and desktop CEF is started
# with GPU rendering disabled. Keep this expected GLX warning in Steam's log.
case "$message" in
 *'OpenGL GLX context is not using direct rendering'*) exit 0 ;;
esac
if [ -z "$message" ]; then exit 0; fi
unset LD_LIBRARY_PATH LD_PRELOAD
exec /opt/stearlight-desktop/usr/bin/kdialog --title "$title" "$dialog" "$message"
