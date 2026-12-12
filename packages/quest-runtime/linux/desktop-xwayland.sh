#!/bin/sh
set -eu
# Gamescope uses glibc Turnip. Its musl Xwayland child needs Mesa's
# software driver and must never load the parent's Vulkan ICD.
unset GALLIUM_DRIVER MESA_LOADER_DRIVER_OVERRIDE LIBGL_KOPPER_DISABLE LIBGL_KOPPER_DRI2 VK_ADD_DRIVER_FILES
export LIBGL_ALWAYS_SOFTWARE=1
export VK_DRIVER_FILES=/dev/null VK_ICD_FILENAMES=/dev/null
# Plasma and its bundled desktop apps use Qt's software X11 path. Skip
# GLX provider setup, which can crash the nested X server on Horizon.
if [ "${STEARLIGHT_DESKTOP_GAMESCOPE:-0}" = 1 ] || [ "${STEARLIGHT_RENPY_SOFTWARE:-0}" = 1 ]; then
    export XWAYLAND_NO_GLAMOR=1
    set -- -extension GLX "$@"
fi
# The readiness query can disconnect before KWin has joined the display.
if [ "${STEARLIGHT_DESKTOP_GAMESCOPE:-0}" = 1 ]; then
    set -- "$@" -noreset
fi
exec /usr/bin/Xwayland -shm "$@"
