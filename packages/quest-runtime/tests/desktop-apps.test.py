import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


def load(name):
    path = Path(__file__).resolve().parents[1] / 'linux' / (name + '.py')
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


launcher = load('flatpak-launcher')
defaults = load('desktop-defaults')
desktop_steam = load('desktop-steam-client')


class DesktopAppsTests(unittest.TestCase):
    def test_device_power_actions_use_login1_only_in_chroot(self):
        manager_type = load('desktop-manager').Manager
        manager = manager_type.__new__(manager_type)
        for operation, method in (('restart-device', 'Reboot'), ('power-off', 'PowerOff')):
            with self.subTest(operation=operation), mock.patch('subprocess.run') as run:
                with mock.patch.dict(os.environ, {'STEARLIGHT_LINUX_BACKEND': 'proot'}):
                    with self.assertRaises(ValueError):
                        manager.call(operation, {})
                run.assert_not_called()
                with mock.patch.dict(os.environ, {'STEARLIGHT_LINUX_BACKEND': 'chroot'}):
                    manager.call(operation, {})
                run.assert_called_once()
                self.assertEqual(run.call_args.args[0][-2:],
                                 ['org.freedesktop.login1.Manager.' + method, 'boolean:true'])

    def test_file_forwarding_and_runtime_selection(self):
        app, command, args = launcher.run_arguments([
            '--branch=stable', '--command=calculator', '--file-forwarding',
            'org.gnome.Calculator', '@@u', 'file:///home/stearlight/test', '@@'])
        self.assertEqual(app, 'org.gnome.Calculator/aarch64/stable')
        self.assertEqual(command, 'calculator')
        self.assertEqual(args, ['file:///home/stearlight/test'])
        for args in [['../../bad'], ['--arch=x86_64', 'org.gnome.Calculator'],
                     ['--branch=../../bad', 'org.gnome.Calculator']]:
            with self.assertRaises(ValueError):
                launcher.run_arguments(args)

    def test_reject_install_outside_flatpak_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'outside/files').mkdir(parents=True)
            with mock.patch.object(launcher, 'HOME', root), mock.patch.object(
                    launcher.subprocess, 'check_output', return_value=str(root / 'outside')):
                with self.assertRaises(ValueError):
                    launcher.location('org.gnome.Calculator')

    def test_runtime_configuration_preserves_symlinks_without_following_them(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, target = root / 'runtime', root / 'private'
            source.mkdir()
            (source / 'text').write_text('runtime data')
            (source / 'guest-link').symlink_to('/usr/share/example')
            target.mkdir()
            outside = root / 'outside'
            outside.write_text('keep')
            (target / 'text').symlink_to(outside)
            launcher.copy_configuration(source, target)
            self.assertEqual((target / 'text').read_text(), 'runtime data')
            self.assertEqual(outside.read_text(), 'keep')
            self.assertEqual(str((target / 'guest-link').readlink()), '/usr/share/example')

    def test_defaults_are_repeatable_and_preserve_custom_profiles(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            settings = home / '.config'
            settings.mkdir()
            panel = settings / 'plasma-org.kde.plasma.desktop-appletsrc'
            panel.write_text('[Containments][2][General]\nAppletOrder=3;4;5\n')
            defaults.configure(home, settings)
            first = panel.read_text()
            defaults.configure(home, settings)
            self.assertEqual(panel.read_text(), first)
            self.assertIn('org.kde.plasma.systemtray', first)
            dolphin = settings / 'dolphinrc'
            self.assertIn('MenuBar=Enabled', dolphin.read_text())
            dolphin.write_text(dolphin.read_text().replace('MenuBar=Enabled', 'MenuBar=Disabled'))
            profile = settings / 'konsolerc'
            profile.write_text('[Desktop Entry]\nDefaultProfile=Personal.profile\n')
            defaults.configure(home, settings)
            self.assertIn('Personal.profile', profile.read_text())
            self.assertIn('MenuBar=Disabled', dolphin.read_text())

    def test_valve_appearance_replaces_generic_defaults_and_keeps_custom_icons(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            settings = home / '.config'
            settings.mkdir()
            panel = settings / 'plasma-org.kde.plasma.desktop-appletsrc'
            panel.write_text('[Containments][2][Applets][3]\nplugin=org.kde.plasma.kickoff\n'
                             '[Containments][2][Applets][4]\nplugin=org.kde.plasma.kickoff\n'
                             '[Containments][2][Applets][4][Configuration][General]\nicon=custom\n')
            settings.joinpath('ksplashrc').write_text('[KSplash]\nTheme=org.kde.breeze.desktop\n')
            source = home / 'frame/etc/skel/Desktop/Return.desktop'
            source.parent.mkdir(parents=True)
            source.write_text('[Desktop Entry]\nName=Return to Gaming Mode\nIcon=gaming-return\n'
                              'Exec=steamosctl switch-to-game-mode\n')
            defaults.configure(home, settings, home / 'frame')
            self.assertIn('Theme=' + defaults.VALVE_THEME, settings.joinpath('ksplashrc').read_text())
            self.assertIn('icon=' + defaults.VALVE_LAUNCHER_ICON, panel.read_text())
            self.assertIn('icon=custom', panel.read_text())
            shortcut = home.joinpath('Desktop/Return.desktop').read_text()
            self.assertIn('Icon=gaming-return', shortcut)
            self.assertIn('Exec=/usr/local/bin/stearlight-desktop stop', shortcut)

    def test_locale_uses_kde_choice_and_rejects_shell_text(self):
        with tempfile.TemporaryDirectory() as directory:
            settings = Path(directory)
            path = settings / 'plasma-localerc'
            path.write_text('[Formats]\nLANG=fr_FR.UTF-8\n[Translations]\nLANGUAGE=fr:en_US\n')
            self.assertEqual(defaults.locale(settings)['LANG'], 'fr_FR.UTF-8')
            path.write_text('[Formats]\nLANG=$(bad)\n')
            self.assertEqual(defaults.locale(settings)['LANG'], 'C.UTF-8')

    def test_installed_game_shortcuts_preserve_user_entries(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            steam = home / 'steam'
            desktop = home / 'Desktop'
            desktop.mkdir()
            manifests = steam / 'steamapps'
            manifests.mkdir(parents=True)
            for appid, state in [('504230', 4), ('1070560', 4), ('698780', 2)]:
                manifests.joinpath('appmanifest_' + appid + '.acf').write_text(
                    f'"AppState"\n{{\n "name" "Game {appid}"\n "StateFlags" "{state}"\n}}\n')
                if appid != '1070560':
                    art = steam / 'appcache/librarycache' / appid
                    art.mkdir(parents=True)
                    art.joinpath('library_600x900.jpg').write_bytes(b'art')
            defaults.install_game_shortcuts(home, steam)
            shortcut = desktop / 'Steam-504230.desktop'
            self.assertIn('Exec=/usr/bin/steam steam://rungameid/504230', shortcut.read_text())
            self.assertEqual(list(desktop.iterdir()), [shortcut])
            shortcut.write_text('custom')
            defaults.install_game_shortcuts(home, steam)
            self.assertEqual(shortcut.read_text(), 'custom')

    def test_file_places_keep_custom_bookmarks_and_add_system_files(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            settings = home / '.config'
            settings.mkdir()
            library = home / 'steam/steamapps/common'
            library.mkdir(parents=True)
            bookmarks = home / '.local/share/user-places.xbel'
            bookmarks.parent.mkdir(parents=True)
            bookmarks.write_text('<xbel><bookmark href="sftp://host"><title>Custom</title></bookmark></xbel>')
            defaults.configure_file_places(home, settings, home / 'steam')
            first = bookmarks.read_bytes()
            self.assertIn(b'<title>Custom</title>', first)
            self.assertIn(b'href="file:///"', first)
            self.assertIn(b'<title>Steam Library</title>', first)
            self.assertIn(b'<title>Downloads</title>', first)
            defaults.configure_file_places(home, settings, home / 'steam')
            self.assertEqual(first, bookmarks.read_bytes())

    def test_windowed_steam_refresh_keeps_its_own_settings(self):
        with tempfile.TemporaryDirectory() as directory:
            parent = Path(directory)
            primary = parent / 'primary'
            binary = primary / 'steamrtarm64/steam'
            binary.parent.mkdir(parents=True)
            binary.write_bytes(b'First build')
            package = primary / 'package'
            package.mkdir()
            (package / 'stearlight-channel').write_text('beta\n')
            (package / 'beta').write_text('old_recovery_feed\n')
            manifest = package / 'steam_client_publicbeta_linuxarm64.manifest'
            record = package / 'steam_client_publicbeta_linuxarm64.installed'
            manifest.write_text('"version" "1"\n')
            record.write_text('installed files\n')
            modules = primary / 'steam/games/PlatformMenu.vdf'
            modules.parent.mkdir(parents=True)
            modules.write_text('Desktop platform modules\n')
            (primary / 'config').mkdir()
            (primary / 'config/private.vdf').write_text('Gaming Mode')
            root = parent / 'desktop'
            root.mkdir()
            client = root / 'client'
            token = parent / 'token'
            token.write_text('test-token')
            bundle = primary / 'steamui/chunk.js'
            bundle.parent.mkdir()
            bundle.write_text('SteamClient.Apps.RunGame(id)')
            bridge = Path(__file__).resolve().parents[1] / 'linux/desktop-steam-game.js'
            with mock.patch.object(desktop_steam, 'SOURCE', primary), \
                    mock.patch.object(desktop_steam, 'PLAY_BRIDGE', bridge), \
                    mock.patch.object(desktop_steam, 'DESKTOP_TOKEN', token):
                self.assertEqual(desktop_steam.refresh_client(root, client), 'publicbeta')
                self.assertFalse((client / 'config/private.vdf').exists())
                (client / 'config/private.vdf').write_text('Desktop Mode')
                (client / 'package/wrong-feed-download').write_text('stale')
                binary.write_bytes(b'Second build')
                manifest.write_text('"version" "2"\n')
                desktop_steam.refresh_client(root, client)
            self.assertEqual((client / 'steamrtarm64/steam').read_bytes(), b'Second build')
            self.assertEqual((client / 'config/private.vdf').read_text(), 'Desktop Mode')
            self.assertEqual((primary / 'config/private.vdf').read_text(), 'Gaming Mode')
            self.assertEqual((client / 'package/beta').read_text(), 'publicbeta\n')
            self.assertEqual((client / 'package' / manifest.name).read_text(), '"version" "2"\n')
            self.assertEqual((client / 'package' / record.name).read_text(), 'installed files\n')
            self.assertFalse((client / 'package/wrong-feed-download').exists())
            self.assertEqual((client / 'steam/games/PlatformMenu.vdf').read_text(), modules.read_text())
            self.assertIn('globalThis.__stearlightDesktopPlay(id)', (client / 'steamui/chunk.js').read_text())
            self.assertEqual(bundle.read_text(), 'SteamClient.Apps.RunGame(id)')

    def test_windowed_steam_retains_chroot_semaphore_support(self):
        with tempfile.TemporaryDirectory() as directory:
            for native, libraries in (
                ('0', ['/opt/quest/libquest_socket.so']),
                ('1', ['/opt/quest/libquest_socket.so', '/opt/quest/libquest_native_semaphore.so']),
            ):
                with self.subTest(native=native), mock.patch.object(desktop_steam, 'PROFILE', Path(directory)), \
                        mock.patch.dict(os.environ, {'STEARLIGHT_CHROOT_NO_SYSV_SHM': native,
                                                     'GALLIUM_DRIVER': 'zink', 'MESA_LOADER_DRIVER_OVERRIDE': 'zink'}), \
                        mock.patch.object(desktop_steam, 'active_client', return_value=True), \
                        mock.patch.object(desktop_steam.os, 'chdir'), mock.patch.object(desktop_steam.os, 'execve') as execute:
                    desktop_steam.launch(['steam://open/games'])
                environment = execute.call_args.args[2]
                self.assertEqual(environment['LD_PRELOAD'].split(':'), libraries)
                self.assertEqual(environment['QUEST_DESKTOP_STEAM'], '1')
                self.assertNotIn('GALLIUM_DRIVER', environment)
                self.assertNotIn('MESA_LOADER_DRIVER_OVERRIDE', environment)

    def test_windowed_steam_uses_separate_ipc_shared_memory(self):
        source = Path(__file__).resolve().parents[1] / 'linux/socket-report.c'
        with tempfile.TemporaryDirectory() as directory:
            library = Path(directory) / 'socket.so'
            subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                            str(source), '-ldl', '-o', str(library)], check=True)
            subprocess.run([sys.executable, '-c', '''
import ctypes
import os

libc = ctypes.CDLL(None)
steam = f'/u{os.getpid()}-ValveIPCSharedObj-Steam'.encode()
steamvr = steam + b'VR'
descriptors = []

def create(name):
    fd = libc.shm_open(name, os.O_CREAT | os.O_EXCL | os.O_RDWR, 0o600)
    assert fd >= 0
    descriptors.append(fd)
    return os.fstat(fd).st_ino

try:
    gaming = create(steam)
    vr = create(steamvr)
    os.environ['QUEST_DESKTOP_STEAM'] = '1'
    assert create(steam) != gaming
    vr_fd = libc.shm_open(steamvr, os.O_RDONLY, 0)
    assert vr_fd >= 0
    descriptors.append(vr_fd)
    assert os.fstat(vr_fd).st_ino == vr
    assert libc.shm_unlink(steam) == 0
    assert os.stat(b'/dev/shm' + steam).st_ino == gaming
finally:
    for fd in descriptors:
        os.close(fd)
    os.environ.pop('QUEST_DESKTOP_STEAM', None)
    for name in (steam, steam + b'-Desktop', steamvr):
        libc.shm_unlink(name)
'''], env={**os.environ, 'LD_PRELOAD': str(library), 'QUEST_DESKTOP_STEAM': '0'}, check=True)

    def test_windowed_steam_registers_shared_library_without_replacing_private_folders(self):
        with tempfile.TemporaryDirectory() as directory:
            client = Path(directory) / 'desktop'
            primary = Path(directory) / 'primary'
            for root in (primary, client):
                (root / 'steamapps').mkdir(parents=True)
            (client / 'config').mkdir()
            game = primary / 'steamapps/appmanifest_504230.acf'
            game.write_text('installed game')
            private_config = client / 'config/libraryfolders.vdf'
            private_config.write_text('"libraryfolders"\n{\n\t"4"\n\t{\n\t\t"path" "/existing"\n\t}\n}\n')
            with mock.patch.object(desktop_steam, 'SOURCE', primary):
                desktop_steam.attach_game_library(client)
                registry = client / 'steamapps/libraryfolders.vdf'
                registered = registry.read_text()
                desktop_steam.attach_game_library(client)
            self.assertEqual(registry.read_text(), registered)
            self.assertEqual(private_config.read_text(), registered)
            self.assertIn('"/existing"', registered)
            self.assertIn('"5"', registered)
            self.assertEqual(registered.count(f'"{primary.as_posix()}"'), 1)
            self.assertEqual(sorted((primary / 'steamapps').iterdir()), [game])

if __name__ == '__main__':
    unittest.main()
