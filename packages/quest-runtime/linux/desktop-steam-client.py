#!/usr/bin/python3
"""Launch windowed Steam with a profile separate from the VR session."""
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


SOURCE = Path('/opt/steam')
PROFILE = Path('/home/stearlight/.local/share/stearlight-desktop/steam')
RUNTIME = 'steamrtarm64'
RESOURCES = (RUNTIME, 'steamui', 'clientui', 'public', 'resource', 'graphics', 'friends',
             'tenfoot', 'core', 'bin', 'legacycompat', 'controller_base', 'linux32', 'linux64',
             'linuxarm64', 'steam/games', 'steam.sh', 'steam_msg.sh', 'update_hosts_cached.vdf')
DATA = ('appcache', 'config', 'depotcache', 'logs', 'steamapps', 'userdata')
DIALOG = '/opt/quest/desktop-steam-dialog.sh'
PLAY_BRIDGE = Path('/opt/quest/desktop-steam-game.js')
DESKTOP_TOKEN = Path('/home/stearlight/.local/state/stearlight-desktop/api-token')


def installed_build():
    package = SOURCE / 'package'
    selector = package / 'stearlight-channel'
    choice = selector.read_text().strip() if selector.is_file() else ''
    feed = {'rel': 'steamdeck_stable', 'beta': 'publicbeta'}.get(choice, '')
    stem = f'steam_client_{feed}_linuxarm64' if feed else 'steam_client_linuxarm64'
    records = tuple(package / (stem + suffix) for suffix in ('.manifest', '.installed'))
    if not all(record.is_file() and record.stat().st_size for record in records):
        raise RuntimeError('Steam is preparing its client update. Open Steam from Desktop once Gaming Mode is ready.')
    binary = (SOURCE / RUNTIME / 'steam').stat()
    build = re.search(r'"version"\s+"(\d+)"', records[0].read_text())
    if not build:
        raise RuntimeError('Steam has no valid installed client version.')
    return feed, records, f'4:{feed}:{build[1]}:{binary.st_size}:{binary.st_mtime_ns}:{binary.st_ino}'


def prepare_game_buttons(client, token):
    native = b'SteamClient.Apps.RunGame('
    bridge = PLAY_BRIDGE.read_text().replace('__STEARLIGHT_DESKTOP_TOKEN__', json.dumps(token)).encode()
    for path in (client / 'steamui').glob('*.js'):
        data = path.read_bytes()
        if native in data:
            updated = bridge + b'\n' + data.replace(native, b'globalThis.__stearlightDesktopPlay(')
            temporary = path.with_suffix('.next')
            temporary.write_bytes(updated)
            temporary.replace(path)


def refresh_client(root, client):
    feed, records, build = installed_build()
    stamp = client / '.stearlight-version'
    if stamp.is_file() and stamp.read_text() == build:
        return feed
    with tempfile.TemporaryDirectory(prefix='refresh-', dir=root) as temporary:
        candidate = Path(temporary) / 'client'
        candidate.mkdir()
        for name in RESOURCES:
            asset = SOURCE / name
            target = candidate / name
            if asset.is_dir():
                shutil.copytree(asset, target, symlinks=True)
            elif asset.is_file():
                shutil.copy2(asset, target)
        prepare_game_buttons(candidate, DESKTOP_TOKEN.read_text().strip())
        package = candidate / 'package'
        package.mkdir()
        for record in records:
            shutil.copyfile(record, package / record.name)
        if feed:
            (package / 'beta').write_text(feed + '\n')
        if installed_build()[2] != build:
            raise RuntimeError('Steam updated during desktop setup. Open Steam again to use the new build.')
        for name in DATA:
            data = root / 'data' / name
            data.mkdir(parents=True, exist_ok=True)
            (candidate / name).symlink_to(data, target_is_directory=True)
        (candidate / stamp.name).write_text(build)
        previous = Path(temporary) / 'previous'
        if client.exists():
            client.rename(previous)
        try:
            candidate.rename(client)
        except OSError:
            if previous.exists():
                previous.rename(client)
            raise
    return feed


def active_client(home, binary):
    try:
        pid = int((home / '.steam/steam.pid').read_text())
        environment = Path(f'/proc/{pid}/environ').read_bytes().split(b'\0')
    except (OSError, ValueError):
        return False
    return pid > 0 and b'STEARLIGHT_STEAM_ROOT=' + os.fsencode(binary.parents[1]) in environment


def attach_game_library(client):
    # Keep Steam's desktop library registry private. Both clients read the
    # installed manifests and game files from the same registered folder.
    registry = client / 'steamapps/libraryfolders.vdf'
    config = client / 'config/libraryfolders.vdf'
    existing = registry if registry.is_file() else config
    listing = existing.read_text() if existing.is_file() else '"libraryfolders"\n{\n}\n'
    path = SOURCE.as_posix()
    if not re.search(r'^\s*"path"\s+"' + re.escape(path) + r'"', listing, re.MULTILINE):
        end = listing.rfind('}')
        if end == -1:
            raise RuntimeError('Steam could not read its desktop library folders.')
        slots = [int(slot) for slot in re.findall(r'^\s*"(\d+)"\s*\{', listing, re.MULTILINE)]
        slot = max(slots, default=0) + 1
        entry = f'\t"{slot}"\n\t{{\n\t\t"path"\t\t"{path}"\n\t\t"apps"\n\t\t{{\n\t\t}}\n\t}}\n'
        listing = listing[:end] + entry + listing[end:]
    elif existing == registry:
        return
    # Steam keeps a second copy for clients using the config-folder layout.
    for destination in (config, registry):
        temporary = destination.with_suffix('.next')
        temporary.write_text(listing)
        temporary.replace(destination)



def launch(args):
    root = PROFILE
    root.mkdir(parents=True, exist_ok=True, mode=0o700)
    home = root / 'home'
    client = root / 'client'
    binary = client / RUNTIME / 'steam'
    with (root / 'launch.lock').open('w') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        running = active_client(home, binary)
        if not running:
            if args == ['-shutdown']:
                return
            feed = refresh_client(root, client)
            attach_game_library(client)
            for path in (home / '.steam', home / '.local/share', home / '.config', home / '.cache', root / 'tmp'):
                path.mkdir(parents=True, exist_ok=True)
            for path in (home / '.steam/steam', home / '.steam/root', home / '.local/share/Steam'):
                path.unlink(missing_ok=True)
                path.symlink_to(client, target_is_directory=True)
            sdk = home / '.steam/sdkarm64'
            sdk.unlink(missing_ok=True)
            sdk.symlink_to(client / 'linuxarm64', target_is_directory=True)

        env = os.environ.copy()
        # KDE's nested X11 display uses software GLX. Gaming Mode's Zink
        # override tries to find a CPU Vulkan device and leaves it without visuals.
        for key in ('VR_OVERRIDE', 'VR_CONFIG_PATH', 'VR_LOG_PATH', 'GALLIUM_DRIVER', 'MESA_LOADER_DRIVER_OVERRIDE',
                    'LIBGL_KOPPER_DISABLE', 'LIBGL_KOPPER_DRI2', 'EGL_PLATFORM'):
            env.pop(key, None)
        preload = '/opt/quest/libquest_socket.so'
        if env.get('STEARLIGHT_CHROOT_NO_SYSV_SHM') == '1':
            preload += ':/opt/quest/libquest_native_semaphore.so'
        env.update(HOME=str(home), XDG_DATA_HOME=str(home / '.local/share'),
                   XDG_CONFIG_HOME=str(home / '.config'), XDG_CACHE_HOME=str(home / '.cache'),
                   TMPDIR=str(root / 'tmp'), STEARLIGHT_STEAM_ROOT=str(client), VR_PATHREG_OVERRIDE='/dev/null',
                   STEAM_ZENITY=DIALOG, SYSTEM_ZENITY='',
                   steam_master_ipc_name_override='127.0.0.1:27772', QUEST_DESKTOP_STEAM='1',
                   LD_LIBRARY_PATH=f'{client / RUNTIME / "libs"}:{client / RUNTIME}',
                   LD_PRELOAD=preload, VK_ICD_FILENAMES='/opt/quest/turnip_icd.json',
                   LIBGL_ALWAYS_SOFTWARE='1', LIBGL_DRIVERS_PATH='/usr/lib/aarch64-linux-gnu/dri')
        command = [str(binary)]
        if not running:
            # Start on the build and update feed already installed by Gaming
            # Mode so the desktop copy can open without reinstalling Steam.
            # Advertise a separate private address for Steam logon so signing
            # in here does not replace Gaming Mode's server session.
            command += ['-nobootstrapperupdate', '-noverifyfiles', '-nobigpicture', '-noshaders',
                        '-skipsystemcheck', '-cef-disable-gpu', '-private_ip_override', '127.0.0.1']
            if feed:
                command += ['-clientbeta', feed]
            log = os.open(client / 'logs/windowed.log', os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            os.dup2(log, 1)
            os.dup2(log, 2)
            os.close(log)
        os.chdir(client)
        os.execve(binary, command + args, env)


if __name__ == '__main__':
    try:
        launch(sys.argv[1:])
    except (OSError, RuntimeError) as error:
        print(f'Desktop Steam: {error}', file=sys.stderr)
        if os.environ.get('DISPLAY'):
            subprocess.run([DIALOG, '--error', '--text=' + str(error)], check=False)
        sys.exit(1)
