#!/usr/bin/python3
"""Refresh Steam's desktop API adapter without replacing its interface."""
import json
from pathlib import Path
import re
import secrets
import sys
from frame_menus import enable_performance_tab, enable_window_icons, enable_playspace_icon


def vite_bridge(data):
    # Bind the same APIs the Webpack adapter discovers through module exports.
    if b'SteamOSManager.SetUserPassword#1' not in data or b'Updated Steam Version Info:' not in data:
        return None
    if (data.count(b'globalThis.__stearlightDesktopInstall?.(') == 1
            and data.count(b'globalThis.__stearlightSystemInfo?.(this);') == 1):
        return data
    namespace = re.compile(rb'\.SendMsgSetSteamVRPath=[\w$]+\}\)\((?P<api>[\w$]+)\|\|=\{\}\);')
    store = b'async UpdateSystemInfo(){this.m_systemInfoPromise=SteamClient.System.GetSystemInfo();'
    matches = list(namespace.finditer(data))
    if len(matches) != 1 or data.count(store) != 1:
        return None
    match = matches[0]
    data = (data[:match.end()] + b'globalThis.__stearlightDesktopInstall?.(' + match['api']
            + b');' + data[match.end():])
    return data.replace(store, store.replace(b'{', b'{globalThis.__stearlightSystemInfo?.(this);', 1))


def vite_performance(data):
    hook = b'globalThis.__stearlightFramePerf?.('
    if hook in data:
        return data
    # Vite puts the protobuf classes in the same scope as the store. Its
    # start-up code never exposes them through the Webpack module hooks.
    store = re.compile(
        rb'var [\w$]+=class e\{(?=[^;]*;[^;]*SystemPerfStore=)'
        rb'.{0,1800}?OnStateChanged\([\w$]+\)\{let [\w$]+=(?P<state>[\w$]+)\.deserializeBinary\('
        rb'.{0,220}?CreateSettingsUpdateRequest\([\w$]+=null\)\{.{0,100}?let [\w$]+=new (?P<update>[\w$]+);')
    matches = list(store.finditer(data))
    if len(matches) != 1:
        return data
    match = matches[0]
    return data[:match.start()] + hook + match['state'] + b',' + match['update'] + b');' + data[match.start():]


def write_bundle(path, data):
    temporary = path.with_suffix('.desktop-next')
    temporary.write_bytes(data)
    temporary.chmod(path.stat().st_mode & 0o777)
    temporary.replace(path)


root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path('/opt/steam')
state = Path('/home/stearlight/.local/state/stearlight-desktop')
state.mkdir(parents=True, exist_ok=True)
state.chmod(0o700)
token = state / 'api-token'
if not token.exists():
    token.write_text(secrets.token_hex(32))
    token.chmod(0o600)
begin = b'/* STEARLIGHT_DESKTOP_BEGIN */\n'
end = b'/* STEARLIGHT_DESKTOP_END */\n'
library = next((root / name for name in ['steamui/sp.js', 'steamui/library.js']
                if (root / name).is_file() and b'SteamOSManager.SetUserPassword#1' in (root / name).read_bytes()), None)
bridge = '\n'.join(Path('/opt/quest', name).read_text() for name in
                   ('desktop-ui-bridge.js', 'frame-menu-bridge.js'))
bridge = bridge.replace('__STEARLIGHT_DESKTOP_TOKEN__', json.dumps(token.read_text().strip())).encode()
prefix = begin + bridge + b'\n' + end


def patch_menus(data):
    return enable_playspace_icon(enable_window_icons(enable_performance_tab(data.decode()))).encode()


if library is not None:
    data = library.read_bytes()
    if data.startswith(begin):
        data = data.split(end, 1)[1]
    write_bundle(library, prefix + patch_menus(data))

# The newer library entry imports the dashboard from a separate bundle.
# Read its import instead of pinning the bundle name to a Steam update.
entry = root / 'steamui/library.js'
if entry.is_file() and entry != library:
    imports = re.findall(rb'import\(`\./(chunk~[a-f0-9]+\.js)\?contenthash=[\w-]+`\)', entry.read_bytes())
    for name in dict.fromkeys(imports):
        dock = entry.with_name(name.decode())
        if not dock.is_file():
            continue
        original = dock.read_bytes()
        native = original.split(end, 1)[1] if original.startswith(begin) else original
        updated = patch_menus(native)
        vite = vite_bridge(updated)
        if vite is not None:
            updated = prefix + vite_performance(vite)
        elif original.startswith(begin):
            continue
        if updated != original:
            write_bundle(dock, updated)
