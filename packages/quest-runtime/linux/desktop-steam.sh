#!/bin/bash
set -eu
root=/opt/steam
client="$root/steamrtarm64/steam"
state=/run/stearlight/quest
args=("$@")
if [ "${#args[@]}" = 0 ];then args=(steam://open/games);fi

# Local games use the Gaming Mode runtime and its SteamVR presentation.
if [[ "${args[0]}" =~ ^steam://rungameid/([0-9]{1,10})$ ]] &&
   [ "$(cat "$state/desktop-mode.active" 2>/dev/null || true)" = desktop ];then
 request=$(mktemp "$state/desktop-game.XXXXXX")
 printf '%s\n' "${BASH_REMATCH[1]}" >"$request"
 mv -f "$request" "$state/desktop-game.request"
 exec /usr/local/bin/stearlight-desktop stop
fi

send() (
 cd "$root"
 export HOME=/home/stearlight
 unset XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME steam_master_ipc_name_override
 export LD_LIBRARY_PATH="$root/steamrtarm64/libs:$root/steamrtarm64"
 export LD_PRELOAD=/opt/quest/libquest_socket.so
 if [ "${STEARLIGHT_CHROOT_NO_SYSV_SHM:-0}" = 1 ];then
  export LD_PRELOAD="$LD_PRELOAD:/opt/quest/libquest_native_semaphore.so"
 fi
 exec "$client" "$@"
)

# Gaming Mode uses its existing client. The KDE launcher gets an independent
# windowed client and cannot take over the SteamVR dashboard.
if [[ "${args[0]}" == steam://addnonsteamgame/* ]] ||
   [ ! -f "$state/desktop-mode.active" ] || [ -z "${DISPLAY:-}" ];then
 send "${args[@]}"
 exit
fi
exec /usr/bin/python3 /opt/quest/desktop-steam-client.py "${args[@]}"
