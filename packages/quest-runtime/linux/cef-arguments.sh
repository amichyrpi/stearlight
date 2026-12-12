# Sourced by the two Quest CEF launchers; retain Valve's existing features.
if [ "${STEARLIGHT_CHROOT_NO_SYSV_SHM:-0}" = 1 ];then
 export LD_PRELOAD="${LD_PRELOAD:+$LD_PRELOAD:}/opt/quest/libquest_native_semaphore.so"
fi
quest_cef_args=()
quest_cef_disable=0
for argument in "$@"; do
 case "$argument" in
  --disable-features=*) argument="$argument,AudioServiceOutOfProcess,SpareRendererForSitePerProcess";quest_cef_disable=1 ;;
 esac
 quest_cef_args+=("$argument")
done
if [ "$quest_cef_disable" = 0 ]; then quest_cef_args+=(--disable-features=AudioServiceOutOfProcess,SpareRendererForSitePerProcess);fi
