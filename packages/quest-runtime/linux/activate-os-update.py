#!/usr/bin/python3
"""Switch staged runtime directories only before the Linux VR session starts."""
from pathlib import Path
import shutil
from steam_os_update_catalog import approved_pending

def activate(cache, runtime, pending, previous):
    activated = cache / 'activated.json'
    if activated.exists():
        # A previous launch failed before dashboard textures appeared. Recover
        # the last working runtime rather than entering a permanent boot loop.
        if previous.exists():
            if runtime.exists():
                shutil.rmtree(runtime)
            previous.rename(runtime)
        activated.unlink()
        (cache / 'pending.json').unlink(missing_ok=True)
        print('Recovered the previous SteamVR runtime after an incomplete startup')
    pending_marker = cache / 'pending.json'
    if pending_marker.exists() and not approved_pending(cache):
        if pending.is_dir() and not pending.is_symlink():
            shutil.rmtree(pending)
        else:
            pending.unlink(missing_ok=True)
        pending_marker.unlink()
        (cache / 'progress.json').unlink(missing_ok=True)
        print('Ignored a staged SteamOS runtime outside the approved update catalog')
    if pending.exists() and pending_marker.exists():
        if previous.exists():
            shutil.rmtree(previous)
        pending_marker.rename(activated)
        runtime.rename(previous)
        pending.rename(runtime)
        print('Activated staged SteamOS runtime; validating SteamVR startup')


if __name__ == '__main__':
    activate(Path('/home/stearlight/.cache/stearlight/os-update'),
             *map(Path, ('/opt/steamvr', '/opt/steamvr.next', '/opt/steamvr.previous')))
