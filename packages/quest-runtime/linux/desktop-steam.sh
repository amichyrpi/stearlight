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
 export LD_LIBRARY_PATH="$root/steamrtarm64/libs:$root/steamrtarm64"
 export LD_PRELOAD=/opt/quest/libquest_socket.so
 exec "$client" "$@"
)

# Steam itself dispatches URLs to the running client. Only selecting the
# desktop launcher should replace the VR UI with the windowed UI.
if [ ! -f "$state/desktop-mode.active" ] || [ -z "${DISPLAY:-}" ];then
 send "${args[@]}"
 exit
fi

exec 9>"$state/desktop-steam.lock"
flock -n 9 || exit 0
pid=$(cat "$HOME/.steam/steam.pid" 2>/dev/null || true)
if [[ "$pid" =~ ^[0-9]+$ ]] && mapfile -d '' -t command <"/proc/$pid/cmdline" 2>/dev/null &&
   [ "${command[0]:-}" = "$client" ];then
 if [[ " ${command[*]} " != *' -vrgamepadui '* ]];then
  send "${args[@]}"
  exit
 fi
 : >"$state/desktop-steam.active"
 send -shutdown
 for attempt in {1..100};do
  [ -d "/proc/$pid" ] || break
  sleep .1
 done
 if [ -d "/proc/$pid" ];then
  rm -f "$state/desktop-steam.active"
  exit 1
 fi
fi

: >"$state/desktop-steam.active"
export STEARLIGHT_STEAM_DESKTOP=1
export LD_PRELOAD=/opt/quest/libquest_socket.so
export VK_ICD_FILENAMES=/opt/quest/turnip_icd.json
export LIBGL_ALWAYS_SOFTWARE=1 LIBGL_DRIVERS_PATH=/usr/lib/aarch64-linux-gnu/dri
# Steam's classic client does not own the active SteamVR connection.
unset VR_OVERRIDE VR_CONFIG_PATH VR_LOG_PATH
export VR_PATHREG_OVERRIDE=/dev/null
exec /bin/bash "$root/RUNSTEAM.sh" "${args[@]}" 9>&-
