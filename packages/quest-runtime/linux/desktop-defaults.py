#!/usr/bin/python3
"""Initialize desktop defaults while preserving user profiles and layouts."""
import configparser
import os
from pathlib import Path
import re
import shlex
import sys
import time
import xml.etree.ElementTree as ET


VALVE_THEME = 'com.valve.vapor.deck.desktop'
VALVE_LAUNCHER_ICON = 'distributor-logo-steamdeck'
BOOKMARK_NAMESPACE = 'http://www.freedesktop.org/standards/desktop-bookmarks'


def read(path):
    value = configparser.RawConfigParser(strict=False)
    value.optionxform = str
    value.read(path)
    return value


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('w') as stream:
        value.write(stream, space_around_delimiters=False)


def configure_appearance(settings):
    globals_path = settings / 'kdeglobals'
    globals_config = read(globals_path)
    theme = globals_config.get('KDE', 'LookAndFeelPackage', fallback='')
    if theme in ('', 'com.valve.vapor.desktop'):
        if not globals_config.has_section('KDE'):
            globals_config.add_section('KDE')
        globals_config.set('KDE', 'LookAndFeelPackage', VALVE_THEME)
        write(globals_path, globals_config)
        theme = VALVE_THEME

    splash = settings / 'ksplashrc'
    splash_config = read(splash)
    current = splash_config.get('KSplash', 'Theme', fallback='')
    if not current or (current == 'org.kde.breeze.desktop' and theme == VALVE_THEME):
        if not splash_config.has_section('KSplash'):
            splash_config.add_section('KSplash')
        splash_config.set('KSplash', 'Engine', 'KSplashQML')
        splash_config.set('KSplash', 'Theme', theme)
        write(splash, splash_config)

    dolphin = settings / 'dolphinrc'
    config = read(dolphin)
    if not config.has_option('General', 'StearlightFullMenuInitialized'):
        for section in ('General', 'MainWindow'):
            if not config.has_section(section):
                config.add_section(section)
        config.set('MainWindow', 'MenuBar', 'Enabled')
        config.set('General', 'StearlightFullMenuInitialized', 'true')
        write(dolphin, config)


def install_desktop_entries(home, desktop):
    shortcut = home / 'Desktop/Return.desktop'
    legacy = home / 'Desktop/Return to Gaming Mode.desktop'
    template = desktop / 'etc/skel/Desktop/Return.desktop'
    launcher = read(legacy)
    old_default = (
        launcher.get('Desktop Entry', 'Exec', fallback='') == '/usr/local/bin/stearlight-desktop stop'
        and launcher.get('Desktop Entry', 'Icon', fallback='') == 'steam'
        and launcher.get('Desktop Entry', 'Comment', fallback='') == 'Close the Plasma desktop and return to Steam'
    )
    if template.is_file() and not shortcut.exists() and (not legacy.exists() or old_default):
        entry = read(template)
        entry.set('Desktop Entry', 'Exec', '/usr/local/bin/stearlight-desktop stop')
        write(shortcut, entry)
        shortcut.chmod(0o755)
        if old_default:
            legacy.unlink()

    steam_shortcut = home / 'Desktop/Steam.desktop'
    steam_entry = desktop / 'usr/share/applications/steam.desktop'
    if steam_entry.is_file() and not steam_shortcut.exists() and not steam_shortcut.is_symlink():
        steam_shortcut.write_bytes(steam_entry.read_bytes())
        steam_shortcut.chmod(0o755)

    for application in ('org.kde.dolphin', 'org.kde.konsole', 'systemsettings'):
        filename = application + '.desktop'
        target = home / 'Desktop' / filename
        source = desktop / 'usr/share/applications' / filename
        if not target.is_symlink() and target.is_file() and source.is_file() and target.read_bytes() == source.read_bytes():
            target.unlink()


def install_game_shortcuts(home, steam=Path('/opt/steam')):
    for manifest in (steam / 'steamapps').glob('appmanifest_*.acf'):
        appid = manifest.stem.removeprefix('appmanifest_')
        if not re.fullmatch(r'[0-9]+', appid):
            continue
        # Steam provides library art for visible titles. Compatibility tools and
        # redistributables also have manifests but don't have this artwork.
        icon = steam / 'appcache/librarycache' / appid / 'library_600x900.jpg'
        shortcut = home / 'Desktop' / ('Steam-' + appid + '.desktop')
        if not icon.is_file() or shortcut.exists() or shortcut.is_symlink():
            continue
        try:
            data = manifest.read_text(encoding='utf-8-sig')
        except (OSError, UnicodeError):
            continue
        name = re.search(r'^\s*"name"\s+"([^\r\n]+)"\s*$', data, re.MULTILINE | re.IGNORECASE)
        installed = re.search(r'^\s*"StateFlags"\s+"([0-9]+)"', data, re.MULTILINE | re.IGNORECASE)
        if not name or not installed or not int(installed[1]) & 4:
            continue
        title = name[1].replace(r'\\"', '"')
        shortcut.write_text(f'[Desktop Entry]\nType=Application\nName={title}\nIcon={icon}\n'
                            f'Exec=/usr/bin/steam steam://rungameid/{appid}\n', encoding='utf-8')
        shortcut.chmod(0o755)


def configure_file_places(home, settings, steam=Path('/opt/steam')):
    user_dirs = settings / 'user-dirs.dirs'
    current = user_dirs.read_text() if user_dirs.is_file() else ''
    defaults = (
        ('DOCUMENTS', 'Documents', 'folder-documents'),
        ('DOWNLOAD', 'Downloads', 'folder-download'),
        ('MUSIC', 'Music', 'folder-music'),
        ('PICTURES', 'Pictures', 'folder-pictures'),
        ('VIDEOS', 'Videos', 'folder-videos'),
    )
    additions = []
    places = []
    for key, title, icon in defaults:
        key = 'XDG_' + key + '_DIR'
        if not re.search(r'^\s*' + key + '=', current, re.MULTILINE):
            folder = home / title
            folder.mkdir(exist_ok=True)
            additions.append(f'{key}="$HOME/{title}"')
            places.append((folder.as_uri(), title, icon))
    if additions:
        user_dirs.write_text(current.rstrip('\n') + '\n' + '\n'.join(additions) + '\n')
    places.append(('file:///', 'System Files', 'drive-harddisk'))
    library = steam / 'steamapps/common'
    if library.is_dir():
        places.append((library.as_uri(), 'Steam Library', 'steam'))

    path = home / '.local/share/user-places.xbel'
    try:
        root = ET.parse(path).getroot()
    except FileNotFoundError:
        # KDE seeds the standard navigation items when it opens this file.
        root = ET.Element('xbel')
    except ET.ParseError:
        return
    existing = {item.get('href') for item in root.findall('bookmark')}
    for index, (url, title, icon) in enumerate(places):
        if url in existing:
            continue
        item = ET.SubElement(root, 'bookmark', href=url)
        ET.SubElement(item, 'title').text = title
        info = ET.SubElement(item, 'info')
        metadata = ET.SubElement(info, 'metadata', owner='http://freedesktop.org')
        ET.SubElement(metadata, f'{{{BOOKMARK_NAMESPACE}}}icon', name=icon)
        metadata = ET.SubElement(info, 'metadata', owner='http://www.kde.org')
        ET.SubElement(metadata, 'ID').text = f'{time.time_ns()}/{index}'
    if any(url not in existing for url, _, _ in places):
        ET.register_namespace('bookmark', BOOKMARK_NAMESPACE)
        ET.indent(root, space=' ')
        path.parent.mkdir(parents=True, exist_ok=True)
        temporary = path.with_suffix('.next')
        temporary.write_bytes(b'<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE xbel>\n' +
                              ET.tostring(root, encoding='utf-8') + b'\n')
        temporary.chmod(0o600)
        temporary.replace(path)


def configure(home, settings, desktop=Path('/opt/stearlight-desktop')):
    configure_appearance(settings)
    install_desktop_entries(home, desktop)
    install_game_shortcuts(home)
    configure_file_places(home, settings)
    face = home / '.face.icon'
    source = desktop / 'usr/share/pixmaps/steamos.png'
    legacy = desktop / 'usr/share/steamos/steam_icon.png'
    default_face = not face.exists() or (legacy.is_file() and face.read_bytes() == legacy.read_bytes())
    if default_face and source.is_file():
        temporary = face.with_suffix('.next')
        temporary.write_bytes(source.read_bytes())
        temporary.replace(face)
    header = desktop / 'usr/share/plasma/plasmoids/org.kde.plasma.kickoff/contents/ui/Header.qml'
    if header.is_file():
        source = header.read_text()
        gate = 'visible: KConfig.KAuthorized.authorizeControlModule("kcm_users")'
        if gate in source:
            # The account editor is unavailable in PRoot; the real KUser
            # identity/avatar should still be visible as a read-only profile.
            source = source.replace(gate,
                'visible: true\n            enabled: KConfig.KAuthorized.authorizeControlModule("kcm_users")')
        # Kirigami's compiled avatar uses a shader unsupported by Qt Quick's
        # software renderer. Override only this menu's image, preserving the
        # native KUser identity and the user's selected face icon.
        if '// Stearlight profile image' not in source:
            source = source.replace('source: kuser.faceIconUrl', '''source: kuser.faceIconUrl

            // Stearlight profile image
            contentItem: Image {
                source: kuser.faceIconUrl
                fillMode: Image.PreserveAspectFit
                cache: false
            }''')
        header.write_text(source)
    profile = home / '.local/share/konsole/Stearlight.profile'
    if not profile.exists():
        profile.parent.mkdir(parents=True, exist_ok=True)
        profile.write_text('[Appearance]\nColorScheme=Vapor\n[General]\n'
            'Name=Stearlight\nParent=Vapor.profile\n'
            'Command=/bin/bash /opt/quest/desktop-shell.sh\n'
            'Directory=/home/stearlight\n')
    path = settings / 'konsolerc'
    value = read(path)
    current = value.get('Desktop Entry', 'DefaultProfile', fallback='')
    if current in ('', 'Vapor.profile', 'FALLBACK/'):
        if not value.has_section('Desktop Entry'):
            value.add_section('Desktop Entry')
        value.set('Desktop Entry', 'DefaultProfile', 'Stearlight.profile')
        write(path, value)
    # Upgrade only the original minimal panel, not a user's rearranged layout.
    path = settings / 'plasma-org.kde.plasma.desktop-appletsrc'
    value = read(path)
    panel = 'Containments][2'
    general = panel + '][General'
    changed = False
    if value.get(general, 'AppletOrder', fallback='') == '3;4;5':
        identifiers = [int(x) for section in value.sections()
                       for x in re.findall(r'\]\[(\d+)', '[' + section)]
        tray = str(max(identifiers + [5]) + 1)
        section = panel + '][Applets][' + tray
        value.add_section(section)
        value.set(section, 'plugin', 'org.kde.plasma.systemtray')
        value.set(general, 'AppletOrder', '3;4;' + tray + ';5')
        changed = True
    for section in value.sections():
        if value.get(section, 'plugin', fallback='') != 'org.kde.plasma.kickoff':
            continue
        general = section + '][Configuration][General'
        icon = value.get(general, 'icon', fallback='')
        if icon in ('', 'start-here-kde', 'start-here-kde-plasma', 'start-here-symbolic'):
            if not value.has_section(general):
                value.add_section(general)
            value.set(general, 'icon', VALVE_LAUNCHER_ICON)
            changed = True
    if changed:
        write(path, value)


def locale(settings):
    value = read(settings / 'plasma-localerc')
    language = value.get('Formats', 'LANG', fallback='C.UTF-8')
    translations = value.get('Translations', 'LANGUAGE', fallback='')
    if not re.fullmatch(r'[A-Za-z0-9_.@-]+', language):
        language = 'C.UTF-8'
    if not re.fullmatch(r'[A-Za-z0-9_.@:-]*', translations):
        translations = ''
    return {'LANG': language, 'LC_ALL': language, 'LANGUAGE': translations}


if __name__ == '__main__':
    home = Path(os.environ['HOME'])
    settings = Path(os.environ['XDG_CONFIG_HOME'])
    if sys.argv[1:] == ['locale']:
        print('\n'.join('export ' + key + '=' + shlex.quote(value)
                        for key, value in locale(settings).items()))
    else:
        configure(home, settings)
