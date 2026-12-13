#!/usr/bin/env python3
"""Check a running Stearlight session and launch installed catalog games."""
import argparse
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import re
import shlex
import statistics
import struct
import subprocess
import time

PACKAGE = "net.stearlight.quest"
STATE = "files/state/"
COMPOSITOR_LOGS = ("files/tmp/stearlight-steamvr-native.log", "files/tmp/quest-runtime-monitor.log")
STEAM = "/opt/steam/steamrtarm64/steam"
ROOT = Path(__file__).resolve().parents[1]
MANUAL = {
    "dashboard_controls": "Docks, lasers, window controls, transitions, stray textures and haptic feel",
    "hand_and_gamepad_input": "Hand gestures, tracker mode, physical pose alignment and paired controller input",
    "audio_and_microphone": "Long playback, audibility, audio sync and microphone capture",
    "wireless": "Wi-Fi changes, Bluetooth pairing and input from a paired device",
    "desktop_apps": "Visible windows, laser input, Dolphin, Discover, Chromium, Konsole and VLC",
    "desktop_remote_access": "SSH and Remote Desktop login with the user's existing credentials",
    "performance_ui": "Open Quick Access, change Advanced View, and inspect the timing graph in stereo",
    "steam_sign_in": "Fresh-profile password, QR and nearby sign-in, plus the VR keyboard",
    "pc_streaming_and_sharing": "Host connection, stereo, sound, passthrough and motion comfort",
    "passthrough_picture": "Room visibility, tint and theater floor",
    "os_update_install": "Full download, installation and restart",
}

DESKTOP_SESSION = r"""
import json
from pathlib import Path
import re
import subprocess
state = Path('/home/stearlight/.local/state/stearlight-desktop')
log = (state / 'desktop.log').read_text(errors='replace')
display = re.search(r'Starting Xwayland on :(\d+)', log)
runtime = Path('/tmp/stearlight-runtime/stearlight-plasma')
def name(p):
    try:
        return (p / 'comm').read_text().strip()
    except OSError:
        return ''
plasma = any(name(p) == 'plasmashell' for p in Path('/proc').iterdir() if p.name.isdigit())
if plasma:
    plasma = subprocess.run(['/bin/sh', '-c', '. /run/stearlight/quest/desktop-shell.env && '
        'exec /usr/bin/dbus-send --session --print-reply --reply-timeout=2000 '
        '--dest=org.kde.plasmashell /PlasmaShell org.freedesktop.DBus.Peer.Ping'],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=4).returncode == 0
print(json.dumps({
    'wrapper': "Using Xwayland binary '/opt/quest/desktop-xwayland.sh'" in log,
    'xwayland': bool(display and Path('/tmp/.X11-unix/X' + display[1]).is_socket()),
    'wayland': (runtime / 'wayland-0').is_socket(),
    'plasma': plasma,
    'crash': any(text in log for text in ('Xwayland startup failed', 'Caught signal 11')),
}))
"""

UI_BRIDGES = r"""
import json
from pathlib import Path
import re
ui = Path('/opt/steam/steamui')
entry = ui / 'library.js'
files = [ui / 'sp.js', entry]
if entry.is_file():
    files.extend(ui / name for name in re.findall(
        r'import\(`\./(chunk~[a-f0-9]+\.js)\?contenthash=[\w-]+`\)', entry.read_text()))
bundles = [path.read_text() for path in dict.fromkeys(files) if path.is_file()]
print(json.dumps({
    'tab': any('#QuickAccess_Tab_Perf_Title' in data and re.search(
        r'\.IN_GAMESCOPE\|\|[^;]{1,60}\.ON_FRAME\)', data) for data in bundles),
    'bridge': any('/* STEARLIGHT_DESKTOP_BEGIN */' in data
        and ('globalThis.__stearlightFramePerf?.(' in data or path.name == 'sp.js')
        for path, data in zip((p for p in dict.fromkeys(files) if p.is_file()), bundles)),
}))
"""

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

    def adb_call(self, *args, timeout=40):
        return subprocess.run([*self.adb, *args], capture_output=True, text=True, encoding="utf-8",
                              errors="replace", timeout=timeout)

    def shell(self, *args):
        return self.adb_call("shell", f"run-as {PACKAGE} sh -c " + shlex.quote(shlex.join(args)))

    def guest(self, *args, timeout=40):
        command = self.env + " " + shlex.join([*self.proot, *args])
        return self.adb_call("shell", f"run-as {PACKAGE} sh -c " + shlex.quote(command), timeout=timeout)

    def probe(self, *args):
        call = self.guest("/usr/bin/env", "VR_OVERRIDE=/opt/steamvr", "VR_CONFIG_PATH=/opt/steam/config",
                          "/opt/quest/headset-benchmark-probe", *args)
        if call.returncode:
            raise RuntimeError(f"OpenVR probe returned {call.returncode}")
        return call.stdout.splitlines()

    def passthrough_preference(self):
        return next(line for line in self.probe("passthrough") if line in ("on", "off"))

    def compositor_marker(self, marker):
        return self.shell("grep", "-Fxq", marker, *COMPOSITOR_LOGS).returncode == 0

    def compositor_marker_count(self, marker):
        return sum(int(line.rsplit(':', 1)[-1]) for line in
                   self.shell("grep", "-Fxc", marker, *COMPOSITOR_LOGS).stdout.splitlines())

    def guest_json(self, *args):
        response = self.guest("/usr/bin/python3", *args)
        if response.returncode:
            lines = (response.stderr or response.stdout).strip().splitlines()
            raise RuntimeError(lines[-1][:300] if lines else f"Guest check exited {response.returncode}")
        return json.loads(response.stdout)

    def desktop(self, operation, **args):
        return self.guest_json(
            "-c", "import json,runpy,sys; client=runpy.run_path('/opt/quest/desktop-manager.py')['client']; "
            "print(json.dumps(client(sys.argv[1], **json.loads(sys.argv[2]))))",
            operation, json.dumps(args))

    def origin(self):
        response = subprocess.run(
            [*self.adb, "exec-out", "run-as", PACKAGE, "cat", STATE + "standing-origin"],
            capture_output=True, timeout=15)
        if response.returncode or len(response.stdout) != struct.calcsize("<I16f"):
            return None
        sequence, *transform = struct.unpack("<I16f", response.stdout)
        if not sequence or sequence % 2 or not all(map(math.isfinite, transform)):
            return None
        return sequence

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


def run_check(report, name, check):
    try:
        report[name] = check()
    except (RuntimeError, ValueError, OSError, StopIteration, KeyError, subprocess.SubprocessError) as error:
        report[name] = result("fail", str(error))


def check_controller_poses(quest):
    tracking = next(line for line in quest.probe("snapshot") if line.startswith("tracking "))
    _, controllers, trackers = map(int, tracking.split()[1:])
    return result("pass" if controllers == 2 else "blocked",
                  "Valid OpenVR controller poses at capture time", controllers=controllers, trackers=trackers)


def check_playspace(quest, wait_seconds):
    baseline = quest.origin()
    if not baseline:
        return result("fail", "The running renderer has no valid standing origin")
    if not wait_seconds:
        trace = f"QUEST_STANDING_VIEWS_ALIGNED: sequence {baseline}"
        if quest.compositor_marker(trace):
            return result("pass", "Current standing origin was applied to rendered eyes",
                          origin_sequence=baseline)
        return result("blocked", "Origin is valid. Rerun with --recenter-wait and press Playspace during the check",
                      origin_sequence=baseline)
    print("Press the Playspace cube in the headset after looking a different direction.", flush=True)
    changed = wait_for(lambda: (seq if (seq := quest.origin()) and seq != baseline else None), wait_seconds)
    if not changed:
        return result("blocked", "No standing reset observed", origin_sequence=baseline)
    trace = f"QUEST_STANDING_VIEWS_ALIGNED: sequence {changed}"
    aligned = wait_for(lambda: quest.compositor_marker(trace), 6)
    return result("pass" if aligned else "fail", "Standing reset and renderer conversion",
                  previous_sequence=baseline, origin_sequence=changed)


def check_performance(quest):
    bridges = quest.guest_json("-c", UI_BRIDGES)
    if not all(bridges.values()):
        return result("fail", "Steam's active UI has no Performance gate or settings bridge", **bridges)
    before = quest.desktop("status")["frame"]
    requested = {"advanced": not before["advanced"], "overlay": (before["overlay"] + 1) % 5,
                 "filter": before["filter"] % 3 + 1, "scaler": before["scaler"] % 5 + 1}
    try:
        quest.desktop("frame-settings", **requested)
        changed = quest.desktop("status")["frame"]
    finally:
        quest.desktop("frame-settings", **{key: before[key] for key in requested})
    restored = quest.desktop("status")["frame"]
    ok = all(changed[key] == value and restored[key] == before[key] for key, value in requested.items())
    return result("pass" if ok else "fail", "Native Performance bridge and settings round trip", **bridges)


def check_foveation(quest):
    profile = wait_for(lambda: (status if (status := quest.read(STATE + "foveation.status")).startswith("angular ") else None), 8)
    if not profile:
        return result("fail", "The current OpenXR presentation did not activate its angular profile")
    density, degrees, pixels, protected = map(int, profile.split()[1:])
    graph = quest.guest_json(
        "-c", "import json; d=json.load(open('/opt/steam/config/steamvr.vrsettings')); "
        "print(json.dumps(any(isinstance(s,dict) and s.get('perfGraphInHMD') is True for s in d.values())))")
    valid = 0 < density <= 26 and (degrees, pixels) == (43, 1152) and (not graph or protected)
    return result("pass" if valid else "fail", "OpenXR angular profile and timing graph",
                  pixels_per_degree=density, degrees=degrees, focus_pixels=pixels,
                  timing_graph_enabled=graph, timing_graph_protected=bool(protected))


def check_stream(quest, seconds):
    pid = quest.adb_call("shell", "pidof", PACKAGE).stdout.split()
    if not pid:
        return result("blocked", "Stearlight is closed")

    def frames():
        log = quest.adb_call("logcat", "-d", "--pid=" + pid[0], "-s", "StearlightVideo").stdout
        samples = re.findall(r"Streaming decoded frames=(\d+) (\d+)x(\d+)", log)
        return tuple(map(int, samples[-1])) if samples else (0, 0, 0)

    before = frames()[0]
    latest = wait_for(lambda: (sample if (sample := frames())[0] >= before + 300 else None), seconds, 2)
    if not latest:
        return result("fail", "The active PCVR connection did not produce fresh decoder samples")
    if quest.adb_call("shell", "pidof", "vrlink").returncode:
        return result("fail", "PCVR disconnected while producing frames")
    return result("pass", "Live PCVR connection is delivering fresh decoded frames",
                  frames_observed=latest[0] - before, width=latest[1], height=latest[2])


def restore_passthrough(quest, preference, previous_camera):
    quest.probe("passthrough", preference)
    if quest.passthrough_preference() != preference:
        return False
    # Room View can be requested while the session is hidden. In that case
    # restoring the preference does not require the camera to become visible.
    if preference == "on" and previous_camera == "inactive":
        return True
    expected = "active" if preference == "on" else "inactive"
    return bool(wait_for(lambda: quest.read(STATE + "passthrough.status") == expected, 8))


def check_stream_passthrough(quest, linked_screen):
    status = STATE + "passthrough.status"
    previous_camera = quest.read(status)
    if previous_camera not in ("active", "inactive"):
        return result("blocked", "Passthrough is unavailable")
    prior = quest.passthrough_preference()
    traces = {True: "QUEST_ROOMVIEW_STREAM_SCENE_KEYED", False: "QUEST_ROOMVIEW_STREAM_SCENE_HIDDEN"}
    active = composed = keyed = False
    try:
        quest.probe("passthrough", "off")
        if wait_for(lambda: quest.read(status) == "inactive" and not quest.exists(STATE + "passthrough.enabled"), 8):
            previous = {mode: quest.compositor_marker_count(trace) for mode, trace in traces.items()}
            quest.probe("passthrough", "on")
            active = wait_for(lambda: quest.read(status) == "active", 8)
            if active:
                keyed = bool(wait_for(lambda: quest.exists(STATE + "passthrough.stream-keyed"), 8)) if linked_screen else quest.exists(STATE + "passthrough.stream-keyed")
                composed = wait_for(lambda: quest.compositor_marker_count(traces[keyed]) > previous[keyed], 8)
    finally:
        restored = restore_passthrough(quest, prior, previous_camera)
    valid = active and composed and restored and (keyed or not linked_screen)
    return result("pass" if valid else "fail", "PCVR room-view compositor and camera state",
                  camera_active=bool(active), composed=bool(composed), state_restored=bool(restored),
                  keyed_stream=keyed)


def check_audio_server(quest):
    audio = quest.guest("/usr/bin/env", "PULSE_SERVER=unix:/tmp/stearlight-runtime/pulse/native",
                        "/usr/bin/pactl", "info")
    return result("pass" if audio.returncode == 0 else "fail", "PulseAudio accepts a live client connection")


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
    usb = json.loads(quest.read(STATE + "usb-network.json") or "{}")
    report["usb_network"] = result(
        "pass" if usb.get("available") else "blocked", "Android USB network interface",
        interface=usb.get("interface"), link_status=usb.get("status"))
    update = quest.guest("/usr/bin/steamos-update", "check")
    report["os_update_check"] = result("pass" if update.returncode in (0, 7, 8) else "fail",
                                       "Check only", exit_code=update.returncode, build=update.stdout.strip())
    pattern = (r"Quest frame timing: ([\d.]+) fps; record ([\d.]+) ms, GPU wait ([\d.]+) ms, "
               r"display wait ([\d.]+) ms")
    for path in COMPOSITOR_LOGS:
        frames = re.findall(pattern, quest.shell("tail", "-n", "200", path).stdout)
        if frames:
            break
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
    previous_camera = quest.read(path)
    if previous_camera not in ("active", "inactive") or not quest.exists(STATE + "passthrough.composition-ready"):
        report["passthrough_toggle"] = result("blocked", "Compositor passthrough is unavailable")
        return
    prior = quest.passthrough_preference()
    enable = prior == "off"
    target = "active" if enable else "inactive"
    try:
        quest.probe("passthrough", "on" if enable else "off")
        changed = wait_for(lambda: quest.read(path) == target, 8)
    finally:
        restored = restore_passthrough(quest, prior, previous_camera)
    report["passthrough_toggle"] = result("pass" if changed and restored else "fail", "Toggle camera and restore Steam preference")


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
            return {tuple(row[:2]) for row in quest.processes(appid, folder) if row[2]}

        # Give Steam and Wine a quiet startup window before adding PRoot probes.
        time.sleep(min(12, seconds / 2))
        first_seen = {}
        saw_payload = False
        while time.monotonic() < start + seconds:
            current = payloads()
            now = time.monotonic()
            saw_payload = saw_payload or bool(current)
            first_seen = {pid: first_seen.get(pid, now) for pid in current}
            for detected in first_seen.values():
                if now - detected >= 6:
                    return result("pass", "Game executable survived the launch smoke test",
                                  launch_seconds=round(detected - start, 2))
            time.sleep(3)
        detail = ("No game executable remained running after startup" if saw_payload else
                  "No game executable appeared before the launch deadline")
        return result("fail", detail)
    finally:
        quest.processes(appid, folder, "stop")
        if not wait_for(lambda: not quest.processes(appid, folder), 10):
            quest.processes(appid, folder, "kill")
            if not wait_for(lambda: not quest.processes(appid, folder), 5):
                raise RuntimeError("Game cleanup timed out")


def check_desktop(quest):
    state = quest.desktop("status")
    if state["desktop_running"]:
        return result("blocked", "A desktop session is already running")
    if not state["desktop_available"]:
        return result("fail", "Plasma is missing from the installed package")
    launches = []
    for cycle in (1, 2):
        started = time.monotonic()
        try:
            opened = quest.guest("/usr/bin/steamos-nested-desktop", timeout=90)
            if opened.returncode:
                raise RuntimeError(f"Desktop launch {cycle} failed (exit {opened.returncode})")
            previous = {}

            def plasma_ready():
                nonlocal previous
                previous = quest.guest_json("-c", DESKTOP_SESSION)
                state = quest.desktop("status")
                if previous["crash"] or not state["desktop_running"]:
                    raise RuntimeError(f"Desktop launch {cycle} exited during Xwayland or Plasma startup")
                return state["focus_id"] and all(previous[key] for key in ("wrapper", "xwayland", "wayland", "plasma"))

            if not wait_for(plasma_ready, 25):
                raise RuntimeError(f"Desktop launch {cycle} did not become ready: {previous}")
            launches.append(round(time.monotonic() - started, 2))
            time.sleep(5)
            if not plasma_ready():
                raise RuntimeError(f"Desktop launch {cycle} did not remain usable")
        finally:
            closed = quest.desktop("stop")
            if closed["desktop_running"] or not wait_for(
                lambda: not quest.exists(STATE + "desktop-mode.active") and dashboard_ready(quest), 35
            ):
                raise RuntimeError(f"Could not return to Gaming Mode after Desktop launch {cycle}")
    return result("pass", "Steam launcher opened Plasma twice and returned to Gaming Mode both times",
                  launch_seconds=launches)


def dashboard_ready(quest):
    return (quest.exists(STATE + "dashboard.ready") and
            quest.adb_call("shell", "pidof", "steam").returncode == 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial")
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--timeout", type=int, default=90)
    parser.add_argument("--startup-timeout", type=int, default=180)
    parser.add_argument("--features-only", action="store_true")
    parser.add_argument("--expect-backend", choices=("chroot", "proot"),
                        help="Require the selected Linux backend")
    parser.add_argument("--recenter-wait", type=int, default=0, metavar="SECONDS",
                        help="Wait for a Playspace reset in the headset and verify renderer alignment")
    parser.add_argument("--stream-seconds", type=int, default=0, metavar="SECONDS",
                        help="Measure the active PCVR decoder instead of running standalone checks")
    parser.add_argument("--linked-screen", action="store_true",
                        help="Require native keyed room view during an active linked-PC screen check")
    parser.add_argument("--appid", type=int, action="append", help="Limit checks to specific catalog AppIDs")
    args = parser.parse_args()
    if args.timeout <= 0 or args.startup_timeout <= 0 or min(args.recenter_wait, args.stream_seconds) < 0:
        parser.error("Launch timeouts must be positive and observation waits cannot be negative")
    if args.linked_screen and not args.stream_seconds:
        parser.error("--linked-screen requires --stream-seconds")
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

    def record_backend():
        backend = quest.read(STATE + "linux-backend")
        status = "pass" if backend in ("chroot", "proot") else "blocked"
        if args.expect_backend and backend != args.expect_backend:
            status = "fail"
        report["features"]["linux_backend"] = result(
            status, "Linux backend selected at app startup", actual=backend, expected=args.expect_backend)
        return status != "fail"

    running = quest.adb_call("shell", "ps", "-A", "-o", "NAME").stdout.splitlines()
    if args.stream_seconds:
        if not record_backend():
            return finish()
        result_row = report["features"]
        if "vrlink" in running:
            run_check(result_row, "pcvr_decoder", lambda: check_stream(quest, args.stream_seconds))
            run_check(result_row, "pcvr_controller_tracking", lambda: check_controller_poses(quest))
            run_check(result_row, "pcvr_passthrough", lambda: check_stream_passthrough(quest, args.linked_screen))
        else:
            result_row["pcvr_decoder"] = result("blocked", "Start a PCVR stream before running this check")
        return finish()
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
    ready = wait_for(lambda: dashboard_ready(quest), args.startup_timeout, 2)
    if not ready:
        report["features"]["dashboard_ready"] = result("fail", "Steam dashboard did not become ready")
        return finish()
    if start is not None:
        report["features"]["app_startup"]["dashboard_seconds"] = round(time.monotonic() - start, 2)
    if not record_backend():
        return finish()
    installed = quest.read("files/rootfs/home/stearlight/.cache/stearlight/os-update/installed.json")
    try:
        report["installed_os"] = json.loads(installed or "null")
    except ValueError:
        report["features"]["os_build_metadata"] = result("fail", "Invalid installed build record")
    features = report["features"]
    # Check the first Desktop launch before other probes let Steam settle.
    run_check(features, "desktop_session", lambda: check_desktop(quest))
    try:
        check_features(quest, features)
    except (RuntimeError, ValueError, StopIteration, subprocess.SubprocessError) as error:
        features["automated_probe"] = result("fail", str(error))
    run_check(features, "playspace_recenter", lambda: check_playspace(quest, args.recenter_wait))
    run_check(features, "performance_settings", lambda: check_performance(quest))
    run_check(features, "angular_foveation", lambda: check_foveation(quest))
    run_check(features, "audio_server", lambda: check_audio_server(quest))
    save()
    if not args.features_only:
        for game in json.loads((ROOT / "games.json").read_text(encoding="utf-8")):
            appid = game["appid"]
            if args.appid and appid not in args.appid:
                continue
            if game["status"] == "unsupported":
                row = result("skipped", "Catalog marks this game unsupported")
            else:
                try:
                    row = test_game(quest, appid, args.timeout)
                except (RuntimeError, ValueError, subprocess.SubprocessError) as error:
                    row = result("fail", str(error))
            report["games"][str(appid)] = {"name": game["name"], "compatibility": game["status"], **row}
            print(f"{game['name']}: {row['status']}. {row['detail']}", flush=True)
            save()
        run_check(features, "audio_server_after_games", lambda: check_audio_server(quest))
    return finish()


if __name__ == "__main__":
    raise SystemExit(main())
