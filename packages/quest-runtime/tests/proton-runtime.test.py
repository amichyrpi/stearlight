import gzip
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

LINUX = Path(__file__).resolve().parents[1] / "linux"
spec = importlib.util.spec_from_file_location("proton_launcher", LINUX / "proton-game-launcher.py")
launcher = importlib.util.module_from_spec(spec)
spec.loader.exec_module(launcher)


class ProtonRuntimeTest(unittest.TestCase):
    def test_original_backups_replace_partial_files_but_preserve_valid_ones(self):
        with tempfile.TemporaryDirectory() as folder:
            backup = Path(folder) / 'graphics.quest-original'
            original = b'{"textureQuality":0,"gammaValue":0.6}'
            backup.write_bytes(original[:12])
            launcher.backup_original(backup, original, launcher.graphics_settings_valid)
            self.assertEqual(backup.read_bytes(), original)
            launcher.backup_original(backup, b'{"textureQuality":1}', launcher.graphics_settings_valid)
            self.assertEqual(backup.read_bytes(), original)
            # Binary assets must match the known original, not just its size.
            valid_asset = lambda value: value == b'complete original asset'
            backup.write_bytes(b'partial asset')
            launcher.backup_original(backup, b'complete original asset', valid_asset)
            self.assertEqual(backup.read_bytes(), b'complete original asset')

    def test_backup_write_failure_leaves_original_and_existing_backup_untouched(self):
        with tempfile.TemporaryDirectory() as folder:
            backup = Path(folder) / 'graphics.quest-original'
            backup.write_bytes(b'partial legacy backup')
            original = b'{"gammaValue":0.6}'
            with patch.object(launcher.os, 'fsync', side_effect=OSError('disk full')):
                with self.assertRaises(OSError):
                    launcher.backup_original(backup, original, launcher.graphics_settings_valid)
            self.assertEqual(backup.read_bytes(), b'partial legacy backup')
            self.assertEqual(list(Path(folder).iterdir()), [backup])

    def test_outerwilds_replaces_truncated_settings_backup_before_applying_profile(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            profile = compat / 'pfx/drive_c/users/steamuser/AppData/LocalLow/Mobius Digital/Outer Wilds/SteamSaves/Player'
            profile.mkdir(parents=True)
            (profile / 'player.owsett').touch()
            settings = profile / 'graphics.owsett'
            original = b'{"gammaValue":0.6,"textureQuality":0}'
            settings.write_bytes(original)
            backup = settings.with_name(settings.name + '.quest-original')
            backup.write_bytes(original[:10])
            launcher.prepare_outerwilds_settings(compat)
            self.assertEqual(backup.read_bytes(), original)
            self.assertEqual(json.loads(settings.read_bytes())['textureQuality'], 2)

    def test_failed_settings_backup_does_not_modify_game_settings(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            profile = compat / 'pfx/drive_c/users/steamuser/AppData/LocalLow/Mobius Digital/Outer Wilds/SteamSaves/Player'
            profile.mkdir(parents=True)
            (profile / 'player.owsett').touch()
            settings = profile / 'graphics.owsett'
            original = b'{"gammaValue":0.6,"textureQuality":0}'
            settings.write_bytes(original)
            with patch.object(launcher.os, 'fsync', side_effect=OSError('disk full')):
                with self.assertRaises(OSError):
                    launcher.prepare_outerwilds_settings(compat)
            self.assertEqual(settings.read_bytes(), original)
            self.assertEqual(sorted(p.name for p in profile.iterdir()), ['graphics.owsett', 'player.owsett'])

    def test_outerwilds_profile_preserves_saves_and_subsequent_choices(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            profile = compat / 'pfx/drive_c/users/steamuser/AppData/LocalLow/Mobius Digital/Outer Wilds/SteamSaves/Player'
            profile.mkdir(parents=True)
            (profile / 'player.owsett').write_text('{"language":3}')
            (profile / 'data.owsave').write_bytes(b'user progress')
            settings = profile / 'graphics.owsett'
            original = '{"gammaValue":0.6,"fieldOfView":75,"shadowQuality":3,"textureQuality":0}'
            settings.write_text(original)
            launcher.prepare_outerwilds_settings(compat)
            actual = json.loads(settings.read_text())
            self.assertEqual((actual['textureQuality'], actual['shadowQuality'], actual['refreshRate']), (2, 0, 30))
            self.assertEqual((actual['gammaValue'], actual['fieldOfView']), (0.6, 75))
            self.assertEqual(settings.with_name('graphics.owsett.quest-original').read_text(), original)
            self.assertEqual((profile / 'data.owsave').read_bytes(), b'user progress')
            self.assertEqual((profile / 'player.owsett').read_text(), '{"language":3}')
            actual['textureQuality'] = 1
            settings.write_text(json.dumps(actual))
            launcher.prepare_outerwilds_settings(compat)
            self.assertEqual(json.loads(settings.read_text())['textureQuality'], 1)

    def test_outerwilds_unknown_settings_are_not_overwritten(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            profile = compat / 'pfx/drive_c/users/steamuser/AppData/LocalLow/Mobius Digital/Outer Wilds/SteamSaves/Player'
            profile.mkdir(parents=True)
            (profile / 'player.owsett').touch()
            settings = profile / 'graphics.owsett'
            settings.write_bytes(b'unknown future settings format')
            launcher.prepare_outerwilds_settings(compat)
            self.assertEqual(settings.read_bytes(), b'unknown future settings format')
            self.assertFalse(settings.with_name('graphics.owsett.quest-profile').exists())

    def test_outerwilds_profile_migration_supplies_unity_camera_defaults(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            profile = compat / 'pfx/drive_c/users/steamuser/AppData/LocalLow/Mobius Digital/Outer Wilds/SteamSaves/Player'
            profile.mkdir(parents=True)
            (profile / 'player.owsett').touch()
            settings = profile / 'graphics.owsett'
            settings.write_text('{"textureQuality":1,"gammaValue":0.6}')
            settings.with_name('graphics.owsett.quest-profile').write_text('1\n')
            launcher.prepare_outerwilds_settings(compat)
            actual = json.loads(settings.read_text())
            self.assertEqual((actual['gammaValue'], actual['fieldOfView'], actual['aspectRatio']), (0.6, 70.0, 4))
            self.assertEqual(actual['textureQuality'], 1)
            self.assertEqual(settings.with_name('graphics.owsett.quest-profile').read_text(), '2\n')

    def test_garden_boot_preserves_other_settings_and_original(self):
        with tempfile.TemporaryDirectory() as folder:
            game = Path(folder)
            boot = game / "Garden of Witches_Data/boot.config"
            boot.parent.mkdir()
            original = "gfx-enable-gfx-jobs=1\ngfx-enable-native-gfx-jobs=1\nbuild-guid=keep\n"
            boot.write_text(original)
            launcher.prepare_flat_unity_boot(game, "Garden of Witches_Data")
            self.assertEqual(boot.read_text(), original.replace("jobs=1", "jobs=0"))
            self.assertEqual(boot.with_name("boot.config.quest-original").read_text(), original)
            launcher.prepare_flat_unity_boot(game, "Garden of Witches_Data")
            self.assertEqual(boot.with_name("boot.config.quest-original").read_text(), original)

    def test_garden_prefix_retains_hid_drivers_and_rpc(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            registry = compat / "pfx/system.reg"
            registry.parent.mkdir()
            original = ''.join(
                '[System\\\\ControlSet001\\\\Services\\\\' + name + '] 0\n' + value + '\n\n'
                for name, value in [
                    ("PlugPlay", '"Start"=dword:00000002'),
                    ("Eventlog", '"Start"=dword:00000002'),
                    ("RpcSs", '"Start"=dword:00000002'),
                    ("winebus", '"Group"="WinePlugPlay"\n"Start"=dword:00000003'),
                    ("winehid", '"Group"="WinePlugPlay"\n"Start"=dword:00000003'),
                ])
            registry.write_text(original)
            launcher.prepare_flat_prefix(compat)
            updated = registry.read_text()
            self.assertIn('PlugPlay] 0\n"Start"=dword:00000004', updated)
            self.assertIn('Eventlog] 0\n"Start"=dword:00000004', updated)
            self.assertIn('RpcSs] 0\n"Start"=dword:00000002', updated)
            self.assertEqual(updated.count('"Group"="System Bus Extender"\n"Start"=dword:00000003'), 2)
            launcher.prepare_flat_prefix(compat)
            self.assertEqual(registry.with_name("system.reg.quest-flat-original").read_text(), original)

    def test_proton_exec_keeps_prefix_setup_imports_arguments_and_log(self):
        class Executed(Exception):
            pass
        with tempfile.TemporaryDirectory() as folder:
            tool = Path(folder)
            (tool / "quest_test_dependency.py").write_text("value = 42\n")
            proton = tool / "proton"
            proton.write_text('''import os, subprocess, sys
import quest_test_dependency
assert quest_test_dependency.value == 42
assert subprocess.call(["wineserver", "-w"], env=dict(os.environ)) == 0
with open(sys.argv[2], "w") as log:
    subprocess.call(["/runtime/wine", r"c:\\windows\\system32\\steam.exe", sys.argv[3]],
                    env=dict(os.environ), stdout=log, stderr=log)
''')
            environment = {"SteamAppId": "2530470", "PULSE_SERVER": "unix:/pulse"}
            with patch.dict(os.environ, clear=True), patch.object(sys, "argv", []), \
                 patch.object(sys, "path", list(sys.path)), \
                 patch.object(launcher, "prepare_flat_prefix") as prepare, \
                 patch.object(launcher.subprocess, "call", return_value=0) as call, \
                 patch.object(launcher.os, "dup2") as duplicate, \
                 patch.object(launcher.os, "execvpe", side_effect=Executed) as execute:
                with self.assertRaises(Executed):
                    launcher.exec_proton([str(proton), "waitforexitandrun", str(tool / "log"), "/game/two words.exe"], environment, tool)
                self.assertIs(launcher.subprocess.call, call)
                self.assertEqual(call.call_args.args[0], ["wineserver", "-w"])
                prepare.assert_called_once_with(tool)
                self.assertEqual(execute.call_args.args, ("/runtime/wine", ["/runtime/wine", r"c:\windows\system32\steam.exe", "/game/two words.exe"], environment))
                self.assertEqual([c.args[1] for c in duplicate.call_args_list], [1, 2])
            sys.modules.pop("quest_test_dependency", None)

    def test_standable_windows_driver_registration_and_repeated_setup(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            paths = compat / "pfx/drive_c/users/steamuser/AppData/Local/openvr/openvrpaths.vrpath"
            paths.parent.mkdir(parents=True)
            registry = compat / "pfx/system.reg"
            registry.write_text("WINE REGISTRY Version 2\n")
            original = {"runtime": [r"C:\vrclient"], "config": [r"\??\unix/steam/config"],
                        "external_drivers": ["/opt/steam/Standable Full Body Estimation", r"Z:\existing"],
                        "version": 1}
            paths.write_text(json.dumps(original))
            launcher.prepare_standable_prefix(compat)
            updated = json.loads(paths.read_text())
            self.assertEqual(updated["external_drivers"],
                             [r"Z:\opt\steam\Standable Full Body Estimation", r"Z:\existing"])
            for name in ("runtime", "config", "version"):
                self.assertEqual(updated[name], original[name])
            stamp = paths.stat().st_mtime_ns
            launcher.prepare_standable_prefix(compat)
            self.assertEqual(paths.stat().st_mtime_ns, stamp)

    def test_standable_uses_protons_steam_drive_and_real_runtime_settings(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            steam = root / "steam"
            compat = steam / "steamapps/compatdata/2370570"
            drives = compat / "pfx/dosdevices"
            drives.mkdir(parents=True)
            (drives / "s:").symlink_to(steam)
            (compat / "pfx/system.reg").write_text("WINE REGISTRY Version 2\n")
            settings = steam / "config/steamvr.vrsettings"
            settings.parent.mkdir(parents=True)
            settings.write_text('{"real":true}')
            windows_settings = compat / "pfx/drive_c/Program Files (x86)/Steam/config/steamvr.vrsettings"
            windows_settings.parent.mkdir(parents=True)
            windows_settings.write_text('{"old":true}')
            paths = compat / "pfx/drive_c/users/steamuser/AppData/Local/openvr/openvrpaths.vrpath"
            paths.parent.mkdir(parents=True)
            paths.write_text(json.dumps({"runtime": [r"C:\vrclient"], "external_drivers": [
                str(steam / "steamapps/common/Standable Full Body Estimation"), "/opt/quest/driver"]}))
            launcher.prepare_standable_prefix(compat)
            value = json.loads(paths.read_text())
            self.assertEqual(value["runtime"], [r"C:\vrclient"])
            self.assertEqual(value["external_drivers"], [r"S:\steamapps\common\Standable Full Body Estimation", r"Z:\opt\quest\driver"])
            self.assertTrue(windows_settings.samefile(settings))
            self.assertEqual(windows_settings.with_name("steamvr.vrsettings.quest-original").read_text(), '{"old":true}')
            launcher.prepare_standable_prefix(compat)
            self.assertTrue(windows_settings.samefile(settings))

    def test_standable_service_reduction_preserves_networking_and_backup(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            registry = compat / "pfx/system.reg"
            registry.parent.mkdir()
            original = "WINE REGISTRY Version 2\n\n" + "\n".join(
                '[System\\\\ControlSet001\\\\Services\\\\' + name + '] 0\n"Start"=dword:00000002\n'
                for name in ("MountMgr", "RpcSs", "NDIS", "nsiproxy", "Dnscache"))
            registry.write_text(original)
            launcher.prepare_standable_prefix(compat)
            updated = registry.read_text()
            for name in ("MountMgr", "RpcSs", "NDIS", "nsiproxy"):
                self.assertIn(name + '] 0\n"Start"=dword:00000004', updated)
            self.assertIn('Dnscache] 0\n"Start"=dword:00000002', updated)
            backup = registry.with_name("system.reg.quest-standable-original")
            self.assertEqual(backup.read_text(), original)
            launcher.prepare_standable_prefix(compat)
            self.assertEqual(registry.read_text(), updated)
            self.assertEqual(backup.read_text(), original)

    def test_standable_launchers_exec_without_resident_waiters(self):
        class Executed(Exception):
            pass
        for direct in (False, True):
            with self.subTest(driver_host=direct):
                environment = {"SteamAppId": "2370570", "PULSE_SERVER": "unix:/pulse"}
                target = "/game/driver host.exe" if direct else "/game/Standable.exe"
                command = ["/runtime/wine", target] if direct else ["/runtime/wine", r"c:\windows\system32\steam.exe", target]
                def proton(*args, **kwargs):
                    launcher.subprocess.call(command, env=dict(os.environ))
                with patch.dict(os.environ, clear=True), patch.object(sys, "argv", []), \
                     patch.object(sys, "path", list(sys.path)), \
                     patch.object(launcher.runpy, "run_path", side_effect=proton), \
                     patch.object(launcher, "prepare_standable_prefix") as prepare, \
                     patch.object(launcher.os, "execvpe", side_effect=Executed) as execute:
                    with self.assertRaises(Executed):
                        launcher.exec_proton(["/tool/proton", "runinprefix" if direct else "run", target],
                                             environment, Path("/prefix"), direct=direct)
                    self.assertEqual(execute.call_args.args,
                                     ("/runtime/wine", ["/runtime/wine", target], environment))
                    if direct:
                        prepare.assert_not_called()
                    else:
                        prepare.assert_called_once_with(Path("/prefix"))

    def test_flat_panel_separates_wine_libraries_and_preserves_arguments(self):
        environment = {"PATH": "/usr/bin", "LD_PRELOAD": "/wine-only.so", "LD_LIBRARY_PATH": "/wine",
                       "MESA_VK_WSI_DEBUG": "sw", "PULSE_SERVER": "unix:/pulse", "SteamAppId": "2530470"}
        with patch.object(launcher.os, "getpgrp", return_value=10), \
             patch.object(launcher.os, "getpid", return_value=20), \
             patch.object(launcher.os, "setsid") as isolate, \
             patch.object(launcher.os, "execve") as execute:
            arguments = ["--verb=waitforexitandrun", "--", "/Proton/proton", "waitforexitandrun", "/game/two words.exe"]
            launcher.launch_flat_panel(Path("/runtime/entry"), arguments, environment, "2530470")
        _, command, actual = execute.call_args.args
        isolate.assert_called_once()
        self.assertEqual(command[-len(arguments):], arguments)
        self.assertIn("valve.steam.desktopgame.2530470", command)
        self.assertNotIn("LD_PRELOAD", actual)
        self.assertNotIn("LD_LIBRARY_PATH", actual)
        self.assertNotIn("MESA_VK_WSI_DEBUG", actual)
        self.assertEqual(actual["PULSE_SERVER"], environment["PULSE_SERVER"])
        self.assertEqual(actual["STEARLIGHT_PROTON_DIRECT"], "1")

    def test_native_gamepad_adapter_is_scoped_to_wine_and_can_be_disabled(self):
        with patch.object(Path, "is_file", return_value=True):
            environment = launcher.launch_environment(Path("/runtime"), {"SteamAppId": "123"})
            self.assertIn("/opt/quest/libquest_gamepad_aarch64.so", environment["LD_PRELOAD"])
            disabled = launcher.launch_environment(Path("/runtime"), {"STEARLIGHT_STEAM_INPUT": "0"})
            self.assertNotIn("gamepad", disabled["LD_PRELOAD"])

    def test_garden_retains_window_and_gamepad_services_without_changing_vtol(self):
        with tempfile.TemporaryDirectory() as folder:
            runtime = Path(folder)
            platform = runtime / "steamrt4_platform_test"
            platform.mkdir()
            (platform / "usr-mtree.txt.gz").touch()
            command = ["helper", str(runtime / "_v2-entry-point"), "--", "/Proton/proton",
                       "waitforexitandrun", "/game/Game.exe"]
            for appid in ("2530470", "753640", "667970"):
                environment = {"SteamAppId": appid, "STEAM_COMPAT_DATA_PATH": "/prefix",
                               "STEAM_COMPAT_INSTALL_PATH": "/game", "STEARLIGHT_PROTON_GAMESCOPE": "1",
                               "DXVK_CONFIG": "dxgi.maxFrameRate = 24",
                               "SDL_GAMECONTROLLER_IGNORE_DEVICES": "0x28de/0x11ff,0x0000/0x0000,0X0000/0X0000",
                               "SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT": "0x045e/0x028e"}
                with patch.object(launcher.sys, "argv", command), patch.dict(os.environ, environment, clear=True), \
                     patch.object(launcher, "prepare_platform", return_value=platform / "files"), \
                     patch.object(launcher.os, "open", return_value=50), patch.object(launcher.os, "dup2"), \
                     patch.object(launcher.os, "close"), patch.object(launcher.os, "execve") as execute, \
                     patch.object(launcher, "exec_proton") as proton, \
                     patch.object(launcher, "prepare_flat_unity_boot"), patch.object(launcher, "prepare_vtol_bindings"), \
                     patch.object(launcher, "prepare_outerwilds_textures"), \
                     patch.object(launcher, "prepare_outerwilds_settings"), \
                     patch.object(launcher, "prepare_vtol_textures"), patch.object(launcher, "prepare_vtol_prefix"), \
                     patch.object(launcher, "release_streaming_audio"):
                    launcher.main()
                actual = proton.call_args.args[1] if appid in ("2530470", "753640") else execute.call_args.args[2]
                overrides = actual["WINEDLLOVERRIDES"].split(";")
                self.assertNotIn("explorer.exe=d", overrides)
                self.assertNotIn("rpcss.exe=d", overrides)
                if appid in ("2530470", "753640"):
                    self.assertNotIn("winebus.sys=d", overrides)
                    self.assertEqual(actual["STEARLIGHT_WINE_GAMEPAD"], "1")
                    self.assertEqual(actual["PROTON_USE_WINED3D"], "0")
                    if appid == "753640":
                        self.assertEqual(actual["MESA_VK_WSI_DEBUG"], "sw,noshm")
                        self.assertEqual(actual["MESA_VK_ENABLE_SUBMIT_THREAD"], "true")
                        self.assertIn("dxgi.maxFrameRate = 30", actual["DXVK_CONFIG"])
                        self.assertTrue(actual["DXVK_CONFIG"].endswith(environment["DXVK_CONFIG"]))
                        self.assertNotIn("LD_AUDIT", actual)
                        self.assertEqual(actual["MALLOC_ARENA_MAX"], "2")
                        self.assertEqual(proton.call_args.args[0][-2:], ["-job-worker-count", "2"])
                    else:
                        self.assertEqual(actual["MESA_VK_WSI_DEBUG"], "sw,noshm")
                        self.assertIn("dxvk.numCompilerThreads = 2", actual["DXVK_CONFIG"])
                        self.assertTrue(actual["DXVK_CONFIG"].endswith(environment["DXVK_CONFIG"]))
                        self.assertIn("-force-gfx-mt", proton.call_args.args[0])
                        self.assertEqual(proton.call_args.args[0][-2:], ["-job-worker-count", "2"])
                        self.assertNotIn("DXVK_HUD", actual)
                        self.assertEqual(actual["VK_DRIVER_FILES"], "/opt/quest/turnip_icd.json")
                    self.assertEqual(actual["SDL_GAMECONTROLLER_IGNORE_DEVICES"], "0x28de/0x11ff")
                    self.assertEqual(actual["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"], "0x045e/0x028e,0x0000/0x0000")
                else:
                    self.assertIn("winebus.sys=d", overrides)
                    self.assertNotIn("STEARLIGHT_WINE_GAMEPAD", actual)
                    self.assertEqual(actual["SDL_GAMECONTROLLER_IGNORE_DEVICES"], environment["SDL_GAMECONTROLLER_IGNORE_DEVICES"])
                    self.assertIn("dxgi.maxDeviceMemory = 768", actual["DXVK_CONFIG"])
                    self.assertTrue(actual["DXVK_CONFIG"].endswith(environment["DXVK_CONFIG"]))
                    self.assertEqual(execute.call_args.args[1][-2:], ["-job-worker-count", "3"])

    def test_migrated_proot_alias_retargets_current_canonical_file(self):
        with tempfile.TemporaryDirectory() as folder:
            platform = Path(folder)
            files = platform / "files"
            (files / "bin").mkdir(parents=True)
            (files / "current").write_text("current runtime")
            alias = files / "bin/command"
            alias.symlink_to(platform / "removed-platform/old")
            with gzip.open(platform / "usr-mtree.txt.gz", "wt") as manifest:
                manifest.write("./bin type=dir\n./bin/command type=file contents=./current\n")
            # PRoot presents its hard-link aliases as regular files to lstat.
            with patch.object(Path, "is_symlink", return_value=False):
                launcher.prepare_platform(platform)
            self.assertEqual(alias.read_text(), "current runtime")
            self.assertTrue(alias.samefile(files / "current"))
            launcher.prepare_platform(platform)
            self.assertEqual(alias.read_text(), "current runtime")

    def test_runtime_aliases_refresh_after_a_steam_update(self):
        with tempfile.TemporaryDirectory() as folder:
            platform = Path(folder)
            files = platform / "files"
            files.mkdir()
            (files / "old").write_text("old runtime")
            (files / "new").write_text("updated runtime")
            manifest = platform / "usr-mtree.txt.gz"
            with gzip.open(manifest, "wt") as output:
                output.write("./lib type=dir\n./lib/library.so type=file contents=./old\n./lib/alias.so type=link link=library.so\n")
            launcher.prepare_platform(platform)
            self.assertEqual((files / "lib/alias.so").read_text(), "old runtime")
            stamp = (platform / ".quest-aliases.json").stat().st_mtime_ns
            launcher.prepare_platform(platform)
            self.assertEqual((platform / ".quest-aliases.json").stat().st_mtime_ns, stamp)
            with gzip.open(manifest, "wt") as output:
                output.write("./lib type=dir\n./lib/library.so type=file contents=./new\n./lib/alias.so type=link link=library.so\n")
            os.utime(manifest, ns=(manifest.stat().st_atime_ns, manifest.stat().st_mtime_ns + 1))
            launcher.prepare_platform(platform)
            self.assertEqual((files / "lib/alias.so").read_text(), "updated runtime")
            self.assertEqual((files / "old").read_text(), "old runtime")

    def test_manifest_cannot_escape_the_runtime(self):
        with tempfile.TemporaryDirectory() as folder:
            platform = Path(folder)
            with gzip.open(platform / "usr-mtree.txt.gz", "wt") as output:
                output.write("../outside type=dir\n")
            with self.assertRaises(ValueError):
                launcher.prepare_platform(platform)

    def test_official_proton_keeps_steam_identity_audio_and_arguments(self):
        with tempfile.TemporaryDirectory() as folder:
            runtime = Path(folder)
            platform = runtime / "steamrt4_platform_test"
            platform.mkdir()
            (platform / "usr-mtree.txt.gz").touch()
            command = ["helper", str(runtime / "_v2-entry-point"), "--verb=waitforexitandrun", "--",
                       "/common/Proton 11.0 (ARM64)/proton", "waitforexitandrun", "/games/Game.exe", "two words"]
            environment = {"SteamAppId": "123", "STEAM_COMPAT_DATA_PATH": "/prefix/123",
                           "PULSE_SERVER": "unix:/tmp/pulse", "PROOT_QUEST_ROBUST": "1",
                           "VK_INSTANCE_LAYERS": "streaming-layer"}
            with patch.object(launcher.sys, "argv", command), patch.dict(os.environ, environment, clear=True), \
                 patch.object(launcher, "prepare_platform", return_value=platform / "files"), \
                 patch.object(launcher.os, "open", return_value=50), patch.object(launcher.os, "dup2"), \
                 patch.object(launcher.os, "close"), patch.object(launcher.os, "execve") as execute:
                launcher.main()
            executable, arguments, actual = execute.call_args.args
            self.assertEqual(executable, "/usr/bin/python3")
            self.assertEqual(arguments, [executable, *command[4:]])
            for key in ("SteamAppId", "STEAM_COMPAT_DATA_PATH", "PULSE_SERVER", "PROOT_QUEST_ROBUST"):
                self.assertEqual(actual[key], environment[key])
            self.assertEqual(actual["VK_DRIVER_FILES"], "/opt/quest/turnip_icd.json")
            self.assertNotIn("VK_INSTANCE_LAYERS", actual)

    def test_flat_game_panel_uses_quest_xwayland_and_socket_adapter(self):
        with patch.object(launcher.os, "setsid"), patch.object(launcher.os, "execve") as execute:
            launcher.launch_flat_panel(Path("/game.exe"), [], {"PATH": "/usr/bin"}, "2530470")
        _, arguments, environment = execute.call_args.args
        self.assertEqual(environment["WLR_XWAYLAND"], "/opt/quest/desktop-xwayland.sh")
        self.assertIn("/opt/quest/libquest_socket.so", arguments[arguments.index("--preload") + 1].split(":"))

    def test_vtol_defaults_preserve_later_user_choices_and_rpc_services(self):
        with tempfile.TemporaryDirectory() as folder:
            compat = Path(folder)
            settings = compat / "pfx/drive_c/users/steamuser/AppData/Roaming/Boundless Dynamics, LLC/VTOLVR/SaveData/gameSettings.cfg"
            settings.parent.mkdir(parents=True)
            settings.write_text("GAMESETTINGS\n{\n MSAA = 1\n SHADOWS = 1\n BGM_VOLUME = 90\n}\n")
            registry = compat / "pfx/system.reg"
            registry.write_text('[System\\\\ControlSet001\\\\Services\\\\Eventlog] 0\n"Start"=dword:00000002\n\n[System\\\\ControlSet001\\\\Services\\\\RpcSs] 0\n"Start"=dword:00000002\n')
            launcher.prepare_vtol_prefix(compat)
            self.assertIn("MSAA = -1", settings.read_text())
            self.assertIn("BGM_VOLUME = 90", settings.read_text())
            self.assertIn('Eventlog] 0\n"Start"=dword:00000004', registry.read_text())
            self.assertIn('RpcSs] 0\n"Start"=dword:00000002', registry.read_text())
            settings.write_text("user choices")
            launcher.prepare_vtol_prefix(compat)
            self.assertEqual(settings.read_text(), "user choices")

    def test_vtol_preferences_preserve_an_existing_game_profile(self):
        read = Path.read_text

        def quest2_profile(path, *args, **kwargs):
            if path == Path('/run/stearlight/quest/headset-profile'):
                return '1 quest2\n'
            return read(path, *args, **kwargs)

        with tempfile.TemporaryDirectory() as folder, patch.object(Path, 'read_text', quest2_profile):
            game = Path(folder)
            settings = game / "vrpreferences.json"
            launcher.prepare_vtol_preferences(game)
            self.assertFalse(settings.exists())
            (game / "VTOLVR.exe").touch()
            write = Path.write_text

            def partial(path, data):
                write(path, data[:5])
                raise OSError("disk full")

            with patch.object(Path, 'write_text', partial):
                launcher.prepare_vtol_preferences(game)
            self.assertFalse(settings.exists())
            self.assertEqual(list(game.glob('.vrpreferences-*')), [])
            launcher.prepare_vtol_preferences(game)
            self.assertEqual(json.loads(settings.read_text())["stearlight_quest"],
                             {"preferResolution": 896, "preferHalfFramerate": True})
            settings.write_text('{"steam_frame":{"preferResolution":1024}}')
            launcher.prepare_vtol_preferences(game)
            self.assertEqual(json.loads(settings.read_text())["steam_frame"], {"preferResolution": 1024})

    def test_vtol_maps_real_quest_inputs_without_replacing_vendor_bindings(self):
        with tempfile.TemporaryDirectory() as folder:
            game = Path(folder)
            root = game / "VTOLVR_Data/StreamingAssets/SteamVR"
            root.mkdir(parents=True)
            controller = {"controller_type": "oculus_touch", "bindings": {"/actions/default": {
                "sources": [{"path": "/user/hand/left/input/joystick", "mode": "joystick"},
                            {"path": "/user/hand/right/input/grip", "mode": "button",
                             "parameters": {"force_input": "force", "click_activate_threshold": "0.8"}}]}}}
            headset = {"controller_type": "rift", "bindings": {"/actions/default": {
                "sources": [{"path": "/user/head/proximity", "mode": "button",
                             "inputs": {"click": {"output": "/actions/default/in/headsetonhead"}}}]}}}
            for name, content in (("touch.json", controller), ("head.json", headset)):
                (root / name).write_text(json.dumps(content))
            defaults = [{"controller_type": "oculus_touch", "binding_url": "touch.json"},
                        {"controller_type": "rift", "binding_url": "head.json"}]
            manifest = root / "actions.json"
            manifest.write_text(json.dumps({"default_bindings": defaults, "actions": ["original actions"]}))
            original = manifest.read_bytes()
            launcher.prepare_vtol_bindings(game)
            actual = json.loads(manifest.read_text())
            self.assertEqual(actual["default_bindings"][:2], defaults)
            self.assertEqual(actual["actions"], ["original actions"])
            self.assertEqual((root / "actions.json.quest-original").read_bytes(), original)
            self.assertEqual(json.loads((root / "touch.json").read_text()), controller)
            mapped = json.loads((root / "bindings_stearlight_quest.json").read_text())
            sources = mapped["bindings"]["/actions/default"]["sources"]
            self.assertEqual(sources[0]["path"], "/user/hand/left/input/thumbstick")
            self.assertNotIn("force_input", sources[1]["parameters"])
            head = json.loads((root / "binding_stearlight_quest_hmd.json").read_text())
            self.assertEqual(head["controller_type"], "stearlight-quest_hmd")
            self.assertEqual(head["bindings"], headset["bindings"])
            stamp = manifest.stat().st_mtime_ns
            launcher.prepare_vtol_bindings(game)
            self.assertEqual(manifest.stat().st_mtime_ns, stamp)

    @unittest.skipIf(os.name == "nt", "Needs a POSIX shell")
    def test_adapters_keep_vendor_backups_and_refresh_after_steam_updates(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / "steam"
            quest = Path(folder) / "quest"
            quest.mkdir()
            for name in ("proton-runtime-entry.sh", "audio-namespace-launcher.sh"):
                (quest / name).write_bytes((LINUX / name).read_bytes())
            entry = root / "steamapps/common/SteamLinuxRuntime_4-arm64/_v2-entry-point"
            audio = root / "linuxarm64/pw-audio-namespace"
            for path in (entry, audio):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("original Valve file")
            env = dict(os.environ, STEARLIGHT_STEAM_ROOT=str(root), STEARLIGHT_QUEST_ROOT=str(quest))
            def prepare():
                subprocess.run(["/bin/sh", str(LINUX / "prepare-game-runtime.sh")], env=env, check=True)
            prepare(); prepare()
            self.assertEqual(Path(str(entry) + ".quest-original").read_text(), "original Valve file")
            entry.write_text("updated Valve file")
            prepare()
            self.assertEqual(Path(str(entry) + ".quest-original").read_text(), "updated Valve file")
            self.assertEqual(entry.read_bytes(), (quest / "proton-runtime-entry.sh").read_bytes())


if __name__ == "__main__":
    unittest.main()
