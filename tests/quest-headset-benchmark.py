#!/usr/bin/env python3
"""Check a running Stearlight session and launch installed catalog games."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import time

PACKAGE = "net.stearlight.quest"
STATE = "files/state/"
STEAM = "/opt/steam/steamrtarm64/steam"
ROOT = Path(__file__).resolve().parents[1]
MANUAL = {
    "dashboard_controls": "Docks, lasers, window controls and haptic feedback",
    "hand_and_gamepad_input": "Hand gestures, tracker mode and paired controller input",
    "audio_and_microphone": "Audibility, audio sync and microphone recording",
    "wireless": "Wi-Fi changes and Bluetooth pairing",
    "desktop_apps": "Plasma, Dolphin, Discover, Chromium, Konsole, VLC, SSH and Remote Desktop",
    "pc_streaming_and_sharing": "Host connection, stereo, sound, passthrough and motion comfort",
    "passthrough_picture": "Room visibility, tint and theater floor",
    "os_update_install": "Full download, installation and restart",
}

# Require the game's path as the executable or interpreter target. Gamescope
# and Steam's reaper include that path in their arguments before it starts.
SCAN = r"""
import json, os, pathlib, signal, sys
appid, folder, stop = sys.argv[1:]
path = ('/common/' + folder + '/').casefold()
rows = []
for p in pathlib.Path('/proc').iterdir():
    if not p.name.isdecimal():
        continue
    try:
        env = (p/'environ').read_bytes().split(b'\0')
        if not any((key + appid).encode() in env for key in ('SteamAppId=', 'STEAM_COMPAT_APP_ID=')):
            continue
        argv = (p/'cmdline').read_bytes().decode(errors='replace').split('\0')
        name = argv[0].rsplit('/', 1)[-1]
        targets = argv[:3] if name in ('FEX', 'FEXInterpreter', 'python', 'python3', 'wine', 'wine64') else argv[:1]
        payload = any(path in arg.replace(chr(92), '/').casefold() for arg in targets)
        start = (p/'stat').read_text().rsplit(')', 1)[1].split()[19]
        rows.append([int(p.name), start, payload])
        if stop in ('stop', 'kill'):
            os.kill(int(p.name), signal.SIGTERM if stop == 'stop' else signal.SIGKILL)
    except (OSError, IndexError):
        pass
print(json.dumps(rows))
"""


class Quest:
    def __init__(self, adb, serial):
        self.adb = [str(Path(adb).resolve()) if Path(adb).is_file() else adb,
                    *(["-s", serial] if serial else [])]
        installed = self.adb_call("shell", "pm", "path", PACKAGE)
        if installed.returncode and installed.stderr.strip():
            raise RuntimeError(installed.stderr.strip())
        apk = next((line[8:] for line in installed.stdout.splitlines() if line.startswith("package:")), "")
        if not apk:
            raise RuntimeError("ADB could not find Stearlight on the selected Quest")
        libs = apk.rsplit("/", 1)[0] + "/lib/arm64"
        root = f"/data/user/0/{PACKAGE}/files"
        mounts = ("/dev", "/proc", "/sys", root + "/tmp:/tmp", root + "/shm:/dev/shm",
                  root + "/state:/run/stearlight/quest")
        self.env = "HOME=/home/stearlight PROOT_TMP_DIR=" + shlex.quote(root + "/tmp") + \
            " PROOT_LOADER=" + shlex.quote(libs + "/libproot_loader.so")
        self.proot = [libs + "/libproot_exec.so",
                      "--kill-on-exit", "--sysvipc", "--link2symlink", "-r", root + "/rootfs",
                      *(value for mount in mounts for value in ("-b", mount)), "-w", "/home/stearlight"]

    def adb_call(self, *args):
        return subprocess.run([*self.adb, *args], capture_output=True, text=True, encoding="utf-8",
                              errors="replace", timeout=40)

    def shell(self, *args):
        return self.adb_call("shell", f"run-as {PACKAGE} sh -c " + shlex.quote(shlex.join(args)))

    def guest(self, *args):
        command = self.env + " " + shlex.join([*self.proot, *args])
        return self.adb_call("shell", f"run-as {PACKAGE} sh -c " + shlex.quote(command))

    def probe(self, *args):
        call = self.guest("/usr/bin/env", "VR_OVERRIDE=/opt/steamvr", "VR_CONFIG_PATH=/opt/steam/config",
                          "/opt/quest/headset-benchmark-probe", *args)
        if call.returncode:
            raise RuntimeError(f"OpenVR probe returned {call.returncode}")
        return call.stdout.splitlines()

    def read(self, filename):
        return self.shell("cat", filename).stdout.strip()

    def exists(self, filename, kind="-f"):
        return self.shell("test", kind, filename).returncode == 0

    def processes(self, appid, folder, action="scan"):
        call = self.guest("/usr/bin/python3", "-c", SCAN, str(appid), folder, action)
        if call.returncode:
            raise RuntimeError(f"Process probe exited {call.returncode}")
        return json.loads(call.stdout)

    def install_folder(self, appid):
        manifest = self.read(f"files/rootfs/opt/steam/steamapps/appmanifest_{appid}.acf")
        state = re.search(r'"StateFlags"\s+"(\d+)"', manifest)
        folder = re.search(r'"installdir"\s+"([^"/\\]+)"', manifest)
        if state and int(state[1]) & 4 and folder and folder[1] not in (".", ".."):
            return folder[1]
        return None


def result(status, detail, **metrics):
    return {"status": status, "detail": detail, **metrics}


def wait_for(check, seconds, interval=1):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = check()
        if value:
            return value
        time.sleep(interval)
    return None


def check_features(quest, report):
    for label, name, kind in (
        ("dashboard_ready", "dashboard.ready", "-f"),
        ("gpu_endpoint", "gpu.sock", "-S"),
        ("decoder_endpoint", "video.sock", "-S"),
        ("audio_playback_endpoint", "audio-output.sock", "-S"),
        ("microphone_endpoint", "audio-input.sock", "-S"),
        ("haptic_endpoint", "haptics.sock", "-S"),
    ):
        report[label] = result("pass" if quest.exists(STATE + name, kind) else "fail", name)
    wifi = {}
    for line in quest.read(STATE + "network.tsv").splitlines():
        key, _, value = line.partition("\t")
        if key in ("enabled", "connected", "validated") and value in ("0", "1"):
            wifi[key] = value == "1"
    report["wifi"] = result("pass" if len(wifi) == 3 else "fail", "Wi-Fi status published", **wifi)
    device = json.loads(quest.read(STATE + "device.json") or "{}")
    percent = device.get("battery_percent", -1)
    report["battery_state"] = result("pass" if 0 <= percent <= 100 else "fail",
                                     "Android battery data", percent=percent, charging=device.get("charging"),
                                     temperature_tenths_c=device.get("battery_temperature_tenths_c"))
    bluetooth = device.get("bluetooth_available") and device.get("bluetooth_permission")
    report["bluetooth_state"] = result("pass" if bluetooth else "blocked", "Adapter and Android permission",
                                       enabled=device.get("bluetooth_enabled"))
    update = quest.guest("/usr/bin/steamos-update", "check")
    report["os_update_check"] = result("pass" if update.returncode in (0, 7, 8) else "fail",
                                       "Check only", exit_code=update.returncode, build=update.stdout.strip())
    timings = quest.shell("tail", "-n", "200", "files/tmp/quest-runtime-monitor.log").stdout
    frames = re.findall(r"Quest frame timing: ([\d.]+) fps; record ([\d.]+) ms, GPU wait ([\d.]+) ms, "
                        r"display wait ([\d.]+) ms", timings)
    if frames:
        fps, record, gpu, display = (statistics.median(map(float, column)) for column in zip(*frames))
        report["compositor_timing"] = result("pass", "Recent compositor frame timing samples",
                                             median_fps=fps, median_record_ms=record, median_gpu_wait_ms=gpu,
                                             median_display_wait_ms=display, samples=len(frames))
    else:
        report["compositor_timing"] = result("blocked", "No frame timing samples in the runtime log")
    snapshot = quest.probe("snapshot")
    tracking = next(line for line in snapshot if line.startswith("tracking "))
    valid, controllers, trackers = map(int, tracking.split()[1:])
    report["headset_tracking"] = result("pass" if valid else "blocked", "Valid OpenVR pose")
    report["controller_tracking"] = result("pass" if controllers == 2 else "blocked", "Valid poses", count=controllers)
    report["tracker_poses"] = result("pass" if trackers else "blocked", "Valid poses", count=trackers)
    overlay = quest.probe("overlay", "valve.steam.gamepadui.main")
    report["steam_panel_texture"] = result("pass" if any(line.startswith("texture ") for line in overlay) else "blocked",
                                           "Steam main panel texture at capture time")
    path = STATE + "passthrough.status"
    prior = quest.read(path)
    if prior not in ("active", "inactive") or not quest.exists(STATE + "passthrough.composition-ready"):
        report["passthrough_toggle"] = result("blocked", "Compositor passthrough is unavailable")
        return
    target = "inactive" if prior == "active" else "active"
    try:
        quest.probe("passthrough", "on" if target == "active" else "off")
        changed = wait_for(lambda: quest.read(path) == target, 8)
    finally:
        quest.probe("passthrough", "on" if prior == "active" else "off")
    restored = wait_for(lambda: quest.read(path) == prior, 8)
    report["passthrough_toggle"] = result("pass" if changed and restored else "fail", "Toggle and restore Android state")


def test_game(quest, appid, seconds):
    folder = quest.install_folder(appid)
    if not folder:
        return result("blocked", "Game is missing or installation is incomplete")
    if quest.processes(appid, folder):
        return result("blocked", "Game is already running")
    start = time.monotonic()
    try:
        launch = quest.guest(STEAM, "-applaunch", str(appid))
        if launch.returncode:
            return result("fail", "Steam rejected the launch command", exit_code=launch.returncode)

        def payloads():
            return [row[:2] for row in quest.processes(appid, folder) if row[2]]

        launched = wait_for(payloads, seconds, 2)
        if not launched:
            return result("fail", "No game executable appeared before the launch deadline")
        elapsed = round(time.monotonic() - start, 2)
        time.sleep(6)
        survivors = payloads()
        if not any(pid in survivors for pid in launched):
            return result("fail", "Game executable exited during startup", launch_seconds=elapsed)
        return result("pass", "Game executable survived the launch smoke test", launch_seconds=elapsed)
    finally:
        quest.processes(appid, folder, "stop")
        if not wait_for(lambda: not quest.processes(appid, folder), 10):
            quest.processes(appid, folder, "kill")
            if not wait_for(lambda: not quest.processes(appid, folder), 5):
                raise RuntimeError("Game cleanup timed out")


def check_desktop(quest):
    command = ("/usr/bin/python3", "/opt/quest/desktop-manager.py")
    status = quest.guest(*command, "status")
    if status.returncode:
        return result("blocked", "Could not reach the desktop manager")
    state = json.loads(status.stdout)
    if state["desktop_running"]:
        return result("blocked", "A desktop session is already running")
    if not state["desktop_available"]:
        return result("blocked", "Plasma is missing")
    start = time.monotonic()
    try:
        opened = quest.guest(*command, "start")
        if opened.returncode:
            return result("fail", "Desktop manager could not start Plasma", exit_code=opened.returncode)
        if not json.loads(opened.stdout)["desktop_running"]:
            return result("fail", "Plasma did not remain running")
        return result("pass", "Plasma session started", launch_seconds=round(time.monotonic() - start, 2))
    finally:
        closed = quest.guest(*command, "stop")
        if closed.returncode or json.loads(closed.stdout)["desktop_running"]:
            raise RuntimeError("Could not return from Desktop")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial")
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--timeout", type=int, default=90)
    parser.add_argument("--startup-timeout", type=int, default=180)
    parser.add_argument("--features-only", action="store_true")
    parser.add_argument("--appid", type=int, action="append", help="Limit checks to specific catalog AppIDs")
    args = parser.parse_args()
    if args.timeout <= 0 or args.startup_timeout <= 0:
        parser.error("Timeouts must be positive")
    try:
        quest = Quest(args.adb, args.serial)
    except (RuntimeError, OSError, subprocess.SubprocessError) as error:
        parser.error(str(error))
    report = {
        "started_at": datetime.now(timezone.utc).isoformat(),
        "device": quest.adb_call("shell", "getprop", "ro.product.model").stdout.strip(),
        "apk_version": next((line.strip().partition("=")[2] for line in
                             quest.adb_call("shell", "dumpsys", "package", PACKAGE).stdout.splitlines()
                             if line.strip().startswith("versionName=")), ""),
        "features": {name: result("manual", detail) for name, detail in MANUAL.items()},
        "games": {},
    }

    def save():
        args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    def finish():
        report["finished_at"] = datetime.now(timezone.utc).isoformat()
        save()
        print(args.report)
        return int(any(row["status"] == "fail" for group in ("features", "games")
                       for row in report[group].values()))

    running = quest.adb_call("shell", "ps", "-A", "-o", "NAME").stdout.splitlines()
    if "vrlink" in running:
        report["features"]["standalone_session"] = result("blocked", "Stop the active PCVR stream")
        return finish()
    if PACKAGE not in running:
        start = time.monotonic()
        opened = quest.adb_call("shell", "am", "start", "-n", PACKAGE + "/.QuestActivity")
        if opened.returncode or "Error" in opened.stdout:
            report["features"]["dashboard_ready"] = result("fail", "Android could not launch Stearlight")
            return finish()
        report["features"]["app_startup"] = result("pass", "Android accepted activity launch")
    else:
        start = None
    ready = wait_for(lambda: quest.exists(STATE + "dashboard.ready") and
                     quest.adb_call("shell", "pidof", "steam").returncode == 0, args.startup_timeout, 2)
    if not ready:
        report["features"]["dashboard_ready"] = result("fail", "Steam dashboard did not become ready")
        return finish()
    if start is not None:
        report["features"]["app_startup"]["dashboard_seconds"] = round(time.monotonic() - start, 2)
    installed = quest.read("files/rootfs/home/stearlight/.cache/stearlight/os-update/installed.json")
    try:
        report["installed_os"] = json.loads(installed or "null")
    except ValueError:
        report["features"]["os_build_metadata"] = result("fail", "Invalid installed build record")
    try:
        check_features(quest, report["features"])
    except (RuntimeError, ValueError, StopIteration, subprocess.SubprocessError) as error:
        report["features"]["automated_probe"] = result("blocked", str(error))
    save()
    if not args.features_only:
        for game in json.loads((ROOT / "games.json").read_text(encoding="utf-8")):
            appid = game["appid"]
            if args.appid and appid not in args.appid:
                continue
            try:
                row = test_game(quest, appid, args.timeout)
            except (RuntimeError, ValueError, subprocess.SubprocessError) as error:
                row = result("blocked", str(error))
            report["games"][str(appid)] = {"name": game["name"], "compatibility": game["status"], **row}
            print(f"{game['name']}: {row['status']}. {row['detail']}", flush=True)
            save()
    try:
        report["features"]["desktop_session"] = check_desktop(quest)
    except (RuntimeError, ValueError, subprocess.SubprocessError) as error:
        report["features"]["desktop_session"] = result("fail", str(error))
    return finish()


if __name__ == "__main__":
    raise SystemExit(main())
