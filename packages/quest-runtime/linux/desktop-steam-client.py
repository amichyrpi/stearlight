#!/usr/bin/python3
"""Launch windowed Steam with a profile separate from the VR session."""
import fcntl
import os
from pathlib import Path
import shutil
import sys
import tempfile


SOURCE = Path('/opt/steam')
PROFILE = Path('/home/stearlight/.local/share/stearlight-desktop/steam')
RUNTIME = 'steamrtarm64'
RESOURCES = (RUNTIME, 'steamui', 'clientui', 'public', 'resource', 'graphics', 'friends',
             'tenfoot', 'core', 'bin', 'legacycompat', 'controller_base', 'linux32', 'linux64',
             'linuxarm64', 'steam.sh', 'steam_msg.sh', 'update_hosts_cached.vdf')
DATA = ('appcache', 'config', 'depotcache', 'logs', 'package', 'steamapps', 'userdata')


def version():
    binary = (SOURCE / RUNTIME / 'steam').stat()
    return f'{binary.st_size}:{binary.st_mtime_ns}:{binary.st_ino}'


def refresh_client(root, client):
    build = version()
    stamp = client / '.stearlight-version'
    if stamp.is_file() and stamp.read_text() == build:
        return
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
        if version() != build:
            raise RuntimeError('Steam updated during desktop setup. Open Steam again to use the new build.')
        for name in DATA:
            data = root / 'data' / name
            data.mkdir(parents=True, exist_ok=True)
            (candidate / name).symlink_to(data, target_is_directory=True)
        for pattern in ('*.installed', '*.manifest'):
            for record in (SOURCE / 'package').glob(pattern):
                shutil.copyfile(record, root / 'data/package' / record.name)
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


def active_client(home, binary):
    try:
        pid = int((home / '.steam/steam.pid').read_text())
        environment = Path(f'/proc/{pid}/environ').read_bytes().split(b'\0')
    except (OSError, ValueError):
        return False
    return pid > 0 and b'STEARLIGHT_STEAM_ROOT=' + os.fsencode(binary.parents[1]) in environment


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
            refresh_client(root, client)
            for path in (home / '.steam', home / '.local/share', home / '.config', home / '.cache', root / 'tmp'):
                path.mkdir(parents=True, exist_ok=True)
            for path in (home / '.steam/steam', home / '.steam/root', home / '.local/share/Steam'):
                path.unlink(missing_ok=True)
                path.symlink_to(client, target_is_directory=True)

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
                   steam_master_ipc_name_override='127.0.0.1:27772',
                   LD_LIBRARY_PATH=f'{client / RUNTIME / "libs"}:{client / RUNTIME}',
                   LD_PRELOAD=preload, VK_ICD_FILENAMES='/opt/quest/turnip_icd.json',
                   LIBGL_ALWAYS_SOFTWARE='1', LIBGL_DRIVERS_PATH='/usr/lib/aarch64-linux-gnu/dri')
        command = [str(binary)]
        if not running:
            # The headset's client owns updates. This copy tracks its build
            # without a second updater or a shared Steam configuration.
            command += ['-skipinitialbootstrap', '-nobootstrapperupdate', '-noverifyfiles', '-nobigpicture',
                        '-skipsystemcheck', '-cef-disable-gpu']
            log = os.open(client / 'logs/windowed.log', os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            os.dup2(log, 1)
            os.dup2(log, 2)
            os.close(log)
        os.chdir(client)
        os.execve(binary, command + args, env)


if __name__ == '__main__':
    launch(sys.argv[1:])
