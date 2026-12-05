#!/usr/bin/python3
"""Stage Valve's ARM64 rendering layer beside the matching SteamVR runtime."""
import json
from pathlib import Path
import shutil
import sys


LIBRARY = 'libVkLayer_VALVE_fdm_injection.so'
MANIFESTS = (
    ('usr/share/vulkan/explicit_layer.d/VkLayer_VALVE_fdm_injection.json',
     'vulkan', 'layer', 'VK_LAYER_VALVE_fdm_injection'),
    ('usr/share/openxr/1/api_layers/implicit.d/XrApiLayer_VALVE_fdm_injection.json',
     'openxr', 'api_layer', 'XR_APILAYER_VALVE_fdm_injection'),
)


def stage(source, runtime):
    library = source / 'usr/lib' / LIBRARY
    if not library.is_file() or not all((source / path).is_file() for path, *_ in MANIFESTS):
        return
    with library.open('rb') as binary:
        header = binary.read(20)
    if header[:6] != b'\x7fELF\x02\x01' or header[18:20] != b'\xb7\x00':
        raise ValueError('Valve foveation layer must be an ARM64 ELF library')

    manifests = []
    for path, directory, entry, name in MANIFESTS:
        manifest = json.loads((source / path).read_text())
        layer = manifest[entry]
        if layer['name'] != name or Path(layer['library_path']).name != LIBRARY:
            raise ValueError(f'Unexpected Valve foveation manifest: {path}')
        layer['library_path'] = '../' + LIBRARY
        # A game explicitly opts in through the launch command.
        for field in ('_enable_environment', 'enable_environment', 'disable_environment'):
            layer.pop(field, None)
        manifests.append((directory, Path(path).name, manifest))

    target = runtime / 'quest-fixed-foveation'
    target.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(library, target / LIBRARY)
    for directory, name, manifest in manifests:
        folder = target / directory
        folder.mkdir(exist_ok=True)
        (folder / name).write_text(json.dumps(manifest) + '\n')


if __name__ == '__main__':
    stage(Path(sys.argv[1]), Path(sys.argv[2]))
