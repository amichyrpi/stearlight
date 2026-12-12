#!/usr/bin/python3
"""Run Steam's x86 games in its installed runtime without privileged containers."""
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import sys
import time


def unescape(value):
    return re.sub(r"\\([0-7]{3})", lambda m: chr(int(m[1], 8)), value)


def release_streaming_audio(state=Path("/run/stearlight/quest")):
    # Local games use PulseAudio. Reuse the existing VR-game handover rather
    # than exceed Android's child-process limit with idle streaming services.
    if not (state / "local-vr-audio.supported").exists():
        return
    (state / "local-vr.pid").write_text(str(os.getpid()))
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if (state / "local-vr-audio.paused").exists():
            return
        time.sleep(0.05)
    raise RuntimeError("Streaming audio did not release the local game process budget")


def prepare_rootfs(platform, destination):
    files = platform / "files"
    manifest = platform / "usr-mtree.txt.gz"
    stamp = destination / "manifest.json"
    signature = [6, str(platform), manifest.stat().st_size, manifest.stat().st_mtime_ns]
    if not stamp.exists() or json.loads(stamp.read_text()) != signature:
        records = []
        with gzip.open(manifest, "rt") as source:
            for line in source:
                fields = line.split()
                if not fields or fields[0].startswith("#"):
                    continue
                relative = Path(unescape(fields[0]))
                if relative.is_absolute() or ".." in relative.parts:
                    raise ValueError("Invalid Steam runtime manifest path")
                attributes = dict(f.split("=", 1) for f in fields[1:] if "=" in f)
                records.append((files / relative, attributes))
        # Steam downloads canonical files; pressure-vessel normally creates
        # these aliases. Keep existing files and Valve's update ownership.
        for path, attributes in records:
            if attributes.get("type") == "dir":
                path.mkdir(parents=True, exist_ok=True)
        for path, attributes in records:
            if attributes.get("type") == "link" and not os.path.lexists(path):
                path.symlink_to(unescape(attributes["link"]))
            elif attributes.get("type") == "file" and "contents" in attributes and not os.path.lexists(path):
                content = Path(unescape(attributes["contents"]))
                if content.is_absolute() or ".." in content.parts:
                    raise ValueError("Invalid Steam runtime content path")
                os.link(files / content, path)
        destination.mkdir(parents=True, exist_ok=True)
        # FEX's GPU guest bridges require glibc >= 2.34. Older games still
        # select soldier (2.31), so overlay the compatible x86 loader and C++
        # libraries in our per-game root without changing Valve's runtime.
        usr = destination / "usr"
        if usr.is_symlink():
            usr.unlink()
        usr.mkdir(exist_ok=True)
        for directory, source, excluded in ((usr, files, "lib"), (usr / "lib", files / "lib", "x86_64-linux-gnu")):
            directory.mkdir(exist_ok=True)
            for item in source.iterdir():
                link = directory / item.name
                if item.name == excluded:
                    continue
                # A Steam runtime update moves its platform files. Refresh
                # the private aliases rather than keeping deleted old paths.
                if link.is_symlink() and os.readlink(link) != str(item):
                    link.unlink()
                if not os.path.lexists(link):
                    link.symlink_to(item)
        libraries = usr / "lib/x86_64-linux-gnu"
        libraries.mkdir(exist_ok=True)
        for source in (files / "lib/x86_64-linux-gnu", Path("/opt/quest/fex-runtime/lib/x86_64-linux-gnu"), Path("/opt/quest/fex-runtime/usr/lib/x86_64-linux-gnu")):
            if not source.is_dir():
                continue
            for item in source.iterdir():
                link = libraries / item.name
                if link.is_symlink() or link.is_file():
                    link.unlink()
                if item.is_symlink():
                    link.symlink_to(os.readlink(item))
                elif item.is_file():
                    shutil.copy2(item, link)
                elif item.name == "pulseaudio":
                    if link.is_dir():
                        shutil.rmtree(link)
                    shutil.copytree(item, link)
                else:
                    if link.is_dir() and not link.is_symlink():
                        shutil.rmtree(link)
                    link.symlink_to(item)
        for name, target in {"bin": "usr/bin", "sbin": "usr/sbin",
                             "lib": "usr/lib", "lib64": "usr/lib/x86_64-linux-gnu",
                             "etc": "usr/etc"}.items():
            link = destination / name
            if link.is_symlink():
                if os.readlink(link) == target:
                    continue
                link.unlink()
            link.symlink_to(target)
        stamp.write_text(json.dumps(signature))
    return destination


def unwrap(arguments):
    args = list(arguments)
    if args and args[0] == "--":
        args.pop(0)
    # These Steam wrappers only establish a mount namespace. PRoot already
    # supplies our filesystem; FEX uses the same official runtime directly.
    while args:
        if args[0] == "--":
            args.pop(0)
            continue
        executable = Path(args[0])
        if executable.name == "_v2-entry-point" and executable.parent.name.startswith("SteamLinuxRuntime"):
            try:
                end = args.index("--", 1)
            except ValueError:
                raise ValueError("Missing Steam runtime command")
            args = args[end + 1:]
        elif executable.name == "scout-on-soldier-entry-point-v2" and executable.parent.name == "SteamLinuxRuntime":
            args = args[1:]
        else:
            break
    if not args:
        raise ValueError("Missing game command")
    return args


def prepare_game_script(command):
    # MonoKickstart's stock Linux launcher leaves an emulated Bash waiting
    # beside the game. Replacing that final child launch preserves its setup
    # and arguments while saving a process on Android's limited budget.
    path = Path(command[0])
    try:
        with path.open("rb") as source:
            header = source.read(65537)
        if len(header) > 65536 or not header.startswith(b"#!/bin/bash") or b"# MonoKickstart picks the right libfolder" not in header:
            return
        text = header.decode("utf-8")
        patched = re.sub(r'(?m)^(\s*)(\./[\w.-]+\.bin\.x86(?:_64)?) \$@$', r'\1exec \2 "$@"', text)
        if text != patched:
            path.write_text(patched)
        # Execute the verified 64-bit payload directly. The shell's uname/
        # dirname helpers may be native ARM64 binaries under PRoot, and must
        # not inherit an x86-only input preload.
        candidates = re.findall(r"\./([\w.-]+\.bin\.x86_64)", text)
        if path.name == "Celeste" and len(set(candidates)) == 1:
            binary = path.parent / candidates[0]
            with binary.open("rb") as source:
                elf = source.read(20)
            if elf[:6] == b"\x7fELF\x02\x01" and elf[18:20] == b"\x3e\x00":
                return binary
    except (OSError, UnicodeError):
        pass


def prepare_celeste_memory(game, enabled=True, runtime=Path("/opt/quest/fna3d")):
    # Only replace the tested game renderer. Preserve Steam updates and keep
    # a verified original for the launch-option opt-out.
    library = game / "lib64/libFNA3D.so.0"
    original = "547990f643e09bf4ab68c755f89dad7548b8d07803a843c2e18c08ef2e9d3300"
    capped = "9faec3d27262f11723a1dded814715a0fb70a7cc8fbba3a5732ec4b71dba6261"
    try:
        data = library.read_bytes()
    except FileNotFoundError:
        return
    digest = hashlib.sha256(data).hexdigest()
    backup = library.with_name(library.name + ".quest-original")
    marker = library.with_name(library.name + ".quest-profile.json")
    try:
        installed_profile = json.loads(marker.read_text())
        installed = (installed_profile.get("sha256"), installed_profile.get("previous_sha256"))
    except (OSError, ValueError):
        installed = ()
    backup_valid = backup.exists() and hashlib.sha256(backup.read_bytes()).hexdigest() == original
    managed = digest == capped or (backup_valid and digest in installed)
    def replace(content):
        temporary = library.with_name(library.name + ".quest-next")
        temporary.write_bytes(content)
        temporary.chmod(library.stat().st_mode & 0o777)
        temporary.replace(library)
    if not enabled:
        if managed and backup_valid:
            replace(backup.read_bytes())
            marker.unlink(missing_ok=True)
        return
    try:
        profile = json.loads((runtime / "profile.json").read_text())
        updated = (runtime / "libFNA3D.so.0").read_bytes()
    except (OSError, ValueError):
        return
    replacement = hashlib.sha256(updated).hexdigest()
    if replacement != profile.get("sha256"):
        raise ValueError("Celeste renderer checksum mismatch")
    if digest != original and not managed and not (backup_valid and digest == replacement):
        print("Stearlight: unrecognized Celeste FNA3D; keeping its allocator", file=sys.stderr)
        return
    if digest == original and not backup_valid:
        backup.write_bytes(data)
        backup_valid = True
    if not backup_valid:
        raise ValueError("Celeste renderer original is missing or damaged")
    # Write ownership before replacing, so an interrupted install is
    # recognized on the next launch. The original is already durable.
    marker_next = marker.with_suffix(".next")
    marker_next.write_text(json.dumps({"sha256": replacement, "previous_sha256": digest}))
    marker_next.replace(marker)
    if digest != replacement:
        replace(updated)


def guest_gamepad(rootfs, library=Path("/opt/quest/libquest_gamepad_x86_64.so")):
    # FEX's guest environment keeps this x86 library out of native Gamescope
    # and the ARM64 emulator. Mono's SDL entry points are adapted in-process.
    if not library.is_file():
        return []
    target = rootfs / "usr/lib/x86_64-linux-gnu/libquest_gamepad.so"
    target.parent.mkdir(parents=True, exist_ok=True)
    if not target.exists() or target.read_bytes() != library.read_bytes():
        temporary = target.with_suffix(".so.next")
        shutil.copyfile(library, temporary)
        temporary.replace(target)
    return ["LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libquest_gamepad.so"]


def native_renpy(command, environment, runtimes=Path("/opt/quest/renpy")):
    # Keep the game's scripts, assets and saves. Only replace the x86 engine
    # with the official ARM64 build of exactly the same Ren'Py release.
    profiles = {"2386250": ("7.5.3", "Itgetssolonelyhere.py", "py2-linux-aarch64"),
                "4122860": ("8.0.3", "ZATO.py", "py3-linux-aarch64")}
    profile = profiles.get(environment.get("SteamAppId"))
    if not profile or environment.get("STEARLIGHT_QUEST_GAME_PROFILE", "1") == "0":
        return None
    version, filename, architecture = profile
    game = Path(environment.get("STEAM_COMPAT_INSTALL_PATH", str(Path(command[0]).parent)))
    python = runtimes / version / "lib" / architecture / "python"
    try:
        source = (game / "renpy/__init__.py").read_text()
    except (OSError, UnicodeError):
        return None
    signature = "version_tuple = (" + ", ".join(version.split(".")) + ","
    if not python.is_file() or not (game / filename).is_file() or signature not in source:
        return None
    return python, game / filename, runtimes / version


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("run", "waitforexitandrun"):
        raise ValueError("Unsupported FEX launch command")
    tool = Path(sys.argv[0]).resolve().parent
    common = tool.parent
    command = unwrap(sys.argv[2:])
    native = native_renpy(command, os.environ)
    app = os.environ.get("SteamAppId", "")
    ddlc = ((app or os.environ.get("STEAM_COMPAT_APP_ID")) == "698780"
            and os.environ.get("STEARLIGHT_QUEST_GAME_PROFILE", "1") != "0"
            and Path(command[0]).name == "DDLC.sh")
    if ddlc:
        app = "698780"
    runtime = common / "SteamLinuxRuntime_soldier"
    for argument in sys.argv[2:]:
        path = Path(argument)
        if path.name == "_v2-entry-point" and path.parent.name.startswith("SteamLinuxRuntime_"):
            runtime = path.parent
            break
    renpy = os.environ.get("SteamAppId") in ("2386250", "4122860") and os.environ.get("STEARLIGHT_QUEST_GAME_PROFILE", "1") != "0"
    # The same in-process SDL adapter also protects Ren'Py's GL startup.
    # Keep that part when input is disabled; the adapter leaves the pad off.
    guest = []
    if not native:
        candidates = sorted(runtime.glob("*_platform_*/usr-mtree.txt.gz"))
        if not candidates:
            raise RuntimeError(f"{runtime.name} must finish downloading before launching this game")
        data = Path(os.environ.get("STEAM_COMPAT_DATA_PATH", str(Path.home() / ".local/share/stearlight/fex")))
        rootfs = prepare_rootfs(candidates[-1].parent, data / "quest-rootfs")
        config = data / "quest-fex.json"
        guest = guest_gamepad(rootfs) if ddlc or (app and (renpy or os.environ.get("STEARLIGHT_STEAM_INPUT", "1") != "0")) else []
        config.write_text(json.dumps({"Config": {}, "ThunksDB": {} if ddlc else {"GL": 1, "Vulkan": 1}}))
    environment = dict(os.environ)
    # Native glibc needs rseq disabled in PRoot, but soldier's older x86
    # glibc cannot parse that tunable while initializing its allocator.
    for key in ("GLIBC_TUNABLES", "LD_PRELOAD", "LD_LIBRARY_PATH"):
        environment.pop(key, None)
    if guest:
        environment["FEX_ENV"] = guest[0]
        if ddlc:
            # The bundled SDL stalls opening PulseAudio. The Steam Linux
            # Runtime ships an ABI-compatible SDL with a working audio path.
            environment["FEX_ENV"] += ":/usr/lib/x86_64-linux-gnu/libSDL2-2.0.so.0"
    if not native:
        environment.update({
            "FEX_PORTABLE": "1", "FEX_ROOTFS": str(rootfs), "FEX_APP_CONFIG": str(config),
            "FEX_THUNKHOSTLIBS": str(tool / "usr/lib/aarch64-linux-gnu/fex-emu/HostThunks"),
            "FEX_THUNKGUESTLIBS": str(tool / "usr/share/fex-emu/GuestThunks"),
            "FEX_THUNKCONFIG": str(config),
        })
    environment.update({
        "PATH": str(tool / "usr/bin") + ":" + environment.get("PATH", "/usr/bin:/bin"),
        "VK_ICD_FILENAMES": "/opt/quest/turnip_icd.json",
        "VK_DRIVER_FILES": "/opt/quest/turnip_icd.json",
        # Xvfb has no DRI3 scanout. Mesa renders on Turnip and presents the
        # completed game image through X11's shared-memory transport.
        "MESA_VK_WSI_DEBUG": "sw",
        "GALLIUM_DRIVER": "zink", "MESA_LOADER_DRIVER_OVERRIDE": "zink",
        "LIBGL_KOPPER_DISABLE": "true", "LIBGL_KOPPER_DRI2": "1",
    })
    if environment.get("SteamAppId") == "504230" and environment.get("STEAM_COMPAT_INSTALL_PATH"):
        prepare_celeste_memory(Path(environment["STEAM_COMPAT_INSTALL_PATH"]), environment.get("STEARLIGHT_QUEST_GAME_PROFILE", "1") != "0")
    binary = prepare_game_script(command)
    if binary:
        os.chdir(binary.parent)
        command[0] = str(binary)
    environment["MESA_SHADER_CACHE_MAX_SIZE"] = environment["MESA_GLSL_CACHE_MAX_SIZE"] = environment.get("STEARLIGHT_SHADER_CACHE_MAX_SIZE", "128M")
    environment.setdefault("FNA3D_FORCE_DRIVER", "Vulkan")
    environment.setdefault("SDL_AUDIODRIVER", "pulseaudio")
    if renpy:
        environment.setdefault("RENPY_RENDERER", "gl2")
        environment["STEARLIGHT_RENPY_SDL"] = "1"
    if ddlc:
        environment.update({
            "RENPY_RENDERER": "sw", "STEARLIGHT_RENPY_SOFTWARE": "1",
            "SDL_FRAMEBUFFER_ACCELERATION": "0", "SDL_VIDEO_X11_XRANDR": "0",
            "SDL_VIDEODRIVER": "x11",
        })
    if environment.get("STEARLIGHT_FEX_GAMESCOPE") != "1" and app:
        release_streaming_audio()
        environment["STEARLIGHT_FEX_GAMESCOPE"] = "1"
        environment["GLIBC_TUNABLES"] = "glibc.pthread.rseq=0"
        environment["XKB_CONFIG_ROOT"] = "/opt/frame-gamescope/share/X11/xkb"
        environment["WLR_XWAYLAND"] = "/opt/quest/desktop-xwayland.sh"
        environment["PATH"] = "/opt/quest:" + environment["PATH"]
        environment.pop("MESA_VK_WSI_DEBUG", None)
        loader = "/opt/frame-gamescope/lib/ld-linux-aarch64.so.1"
        libraries = "/usr/lib/aarch64-linux-gnu/libpipewire-0.3.so.0"
        preload = ["--preload", "/opt/quest/libquest_socket.so:" + libraries]
        # Keep local panels compact independently of the eye-buffer size.
        # Celeste's 320x180 artwork scales by three with fewer copy pixels.
        width, height = (960, 540) if environment.get("STEARLIGHT_QUEST_GAME_PROFILE", "1") != "0" else (1280, 720)
        compositor = [loader, *preload, "--library-path", "/opt/frame-gamescope/lib:/usr/lib/aarch64-linux-gnu",
                      "/opt/frame-gamescope/bin/gamescope", "--backend", "openvr", "--expose-wayland",
                      "--xwayland-count", "1", "-w", str(width), "-h", str(height), "-W", str(width), "-H", str(height), "-r", "60",
                      "--steam", "--virtual-connector-strategy", "SingleApplication",
                      "--vr-overlay-key", "valve.steam.desktopgame." + app,
                      "--vr-app-overlay-key", "valve.steam.desktopgame",
                      "--vr-overlay-show-immediately", "--vr-overlay-enable-control-bar", "--vr-overlay-enable-control-bar-keyboard",
                      "--", str(tool / "fex-compat-tool"), "run", *command]
        # Gamescope's shutdown must not signal Steam's inherited process group.
        if os.getpgrp() != os.getpid():
            os.setsid()
        os.execve(loader, compositor, environment)
        return
    if ddlc:
        # The distributed shell launcher relies on x86 shell utilities.
        # Run its bundled interpreter directly with the original arguments.
        game = Path(command[0]).resolve().parent
        os.chdir(game)
        command = [str(game / "lib/linux-x86_64/DDLC"), "-EO", str(game / "DDLC.py"), *command[1:]]
    if native:
        python, script, engine = native
        environment.pop("FEX_ENV", None)
        environment["LD_PRELOAD"] = "/opt/quest/libquest_gamepad_aarch64.so"
        environment.setdefault("SDL_DYNAMIC_API", environment["LD_PRELOAD"])
        environment["PYTHONHOME"] = str(engine)
        environment["LD_LIBRARY_PATH"] = str(python.parent) + ":/usr/lib/aarch64-linux-gnu"
        environment["GLIBC_TUNABLES"] = "glibc.pthread.rseq=0"
        os.chdir(script.parent)
        print("Stearlight: native ARM64 Ren'Py " + engine.name, file=sys.stderr, flush=True)
        os.execve(python, [str(python), str(script), *command[1:]], environment)
        return
    print("Stearlight FEX: launching " + command[0], file=sys.stderr, flush=True)
    if renpy and guest:
        environment.setdefault("SDL_DYNAMIC_API", guest[0].partition("=")[2])
    # Steam can replace FEX between app launches. Adapt its verified build in
    # this existing launcher, including after a runtime download, before exec.
    adapter = Path("/opt/quest/prepare-fex.py")
    if adapter.is_file():
        try:
            runpy.run_path(str(adapter))["prepare"](tool / "usr/bin/FEX",
                environment.get("STEARLIGHT_FEX_SIGNAL_FIX", "1") == "0")
        except (OSError, ValueError) as error:
            print(f"Quest FEX signal adapter unavailable: {error}", file=sys.stderr)
    if environment.get("STEARLIGHT_LINUX_BACKEND") == "chroot":
        environment["LD_PRELOAD"] = "/opt/quest/libquest_fex_openat2.so"
    os.execve(tool / "usr/bin/FEX", [str(tool / "usr/bin/FEX"), *command], environment)


if __name__ == "__main__":
    main()
