"""Exact SteamOS bundles approved for Stearlight."""
import json
import re


APPROVED = {
    'beta': {
        'image': {
            'arch': 'aarch64', 'branch': 'beta', 'buildid': '20261125.6132624',
            'default_update_branch': 'beta', 'estimated_size': 0, 'product': 'steamos',
            'release': 'holo', 'variant': 'vr', 'version': '0.5.11',
        },
        'update_path': 'vr/20261125.6132624/deckard-20261125.6132624-0.5.11.raucb',
        'chunks_store_path': 'vr/chunks.castr',
        'bundle_sha256': '1b663050b8832e26822cc8f585734c7d913676b6188797db691b6473c47e2aa2',
    },
}


def build_order(build):
    if not isinstance(build, str) or not re.fullmatch(r'\d{8}\.\d+', build):
        raise ValueError('Invalid SteamOS build ID')
    return tuple(map(int, build.split('.')))


def is_newer(image, cache):
    installed = cache / 'installed.json'
    if not installed.exists():
        return True
    return build_order(image['buildid']) > build_order(json.loads(installed.read_text())['buildid'])


def approved_pending(cache):
    try:
        image = json.loads((cache / 'pending.json').read_text())
    except (FileNotFoundError, ValueError):
        return False
    return any(image == item['image'] for item in APPROVED.values()) and is_newer(image, cache)
