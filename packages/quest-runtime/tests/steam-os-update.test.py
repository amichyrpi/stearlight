import importlib.util
from contextlib import redirect_stdout
import io
import json
import hashlib
import os
from pathlib import Path
import struct
import sys
import unittest
import tempfile
import fcntl
from unittest.mock import patch, MagicMock

source = Path(__file__).resolve().parents[1] / 'linux/steam-os-update.py'
sys.path.insert(0, str(source.parent))
spec = importlib.util.spec_from_file_location('osupdate', source)
update = importlib.util.module_from_spec(spec)
spec.loader.exec_module(update)


class OSUpdateTest(unittest.TestCase):
    def test_restores_tools_and_scripts_without_changing_assets_or_symlink_targets(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            runtime = root / 'runtime'
            tools = runtime / 'tools/vrlink/bin/linuxarm64'
            tools.mkdir(parents=True)
            contents = {'vrlink': b'\x7fELFtest', 'run_vrlink.sh': b'#!/bin/bash\nexit 0\n',
                        'helper.sh': b'exit 0\n', 'background.png': b'PNGdata'}
            for name, data in contents.items():
                path = tools / name
                path.write_bytes(data)
                path.chmod(0o600)
            outside = root / 'outside'
            outside.write_bytes(b'#!/bin/sh\n')
            outside.chmod(0o600)
            (tools / 'external.sh').symlink_to(outside)
            update.restore_executables(runtime)
            for name in ('vrlink', 'run_vrlink.sh', 'helper.sh'):
                self.assertEqual((tools / name).stat().st_mode & 0o777, 0o755)
            self.assertEqual((tools / 'background.png').stat().st_mode & 0o777, 0o600)
            self.assertEqual(outside.stat().st_mode & 0o777, 0o600)

    def test_chunk_downloads_reuse_tls_and_reconnect_after_failure(self):
        first, second = MagicMock(), MagicMock()
        first.getresponse.return_value.status = 200
        first.getresponse.return_value.read.side_effect = [b'one', b'two']
        second.getresponse.return_value.status = 200
        second.getresponse.return_value.read.return_value = b'three'
        update.HTTP = update.threading.local()
        url = update.IMAGES + 'vr/chunks.castr/abcd/chunk.cacnk'
        with patch.object(update.http.client, 'HTTPSConnection', side_effect=[first, second]) as connect, patch.object(update.time, 'sleep'):
            self.assertEqual(update.fetch(url), b'one')
            self.assertEqual(update.fetch(url), b'two')
            self.assertEqual(connect.call_count, 1)
            first.request.side_effect = OSError('connection closed')
            self.assertEqual(update.fetch(url), b'three')
            self.assertEqual(connect.call_count, 2)
            first.close.assert_called_once()
        update.HTTP = update.threading.local()

    def test_only_beta_trusts_the_pinned_development_key(self):
        with patch.object(update, 'QUEST', source.parent):
            stable = update.trusted_certificates('stable')
            beta = update.trusted_certificates('beta')
            self.assertEqual(stable.count(b'BEGIN CERTIFICATE'), 1)
            self.assertEqual(beta.count(b'BEGIN CERTIFICATE'), 2)
            self.assertIn((source.parent / 'steamos-dev-images.pem').read_bytes(), beta)
            with patch.object(update, 'DEV_CA_HASH', '0' * 64):
                with self.assertRaises(ValueError):
                    update.trusted_certificates('beta')

    def test_zero_chunks_are_sparse_and_old_bytes_are_removed_on_resume(self):
        zero = hashlib.new('sha512_256', bytes(4096)).digest()
        groups, holes = update.sparse_chunks({zero: [(0, 4096), (4096, 4096)], b'x': [(8192, 4096)]})
        self.assertEqual(groups, {b'x': [(8192, 4096)]})
        with tempfile.TemporaryFile() as image:
            image.write(b'x' * 12288)
            image.flush()
            update.clear_extents(image.fileno(), holes)
            self.assertEqual(os.pread(image.fileno(), 12288, 0), bytes(8192) + b'x' * 4096)
            self.assertEqual(os.fstat(image.fileno()).st_size, 12288)

    def image(self):
        return update.candidate('beta')

    def test_only_the_approved_bundle_is_available(self):
        with patch.object(update, 'fetch', side_effect=AssertionError('must not fetch the Valve feed')):
            self.assertIsNone(update.candidate('stable'))
            self.assertEqual(update.candidate('beta')['image']['buildid'], '20261125.6132624')

    def test_rejects_unapproved_bundles_before_install(self):
        item = self.image()
        for candidate, channel in ((item, 'stable'), ({**item, 'update_path': 'vr/unapproved.raucb'}, 'beta')):
            with self.subTest(candidate=candidate, channel=channel), patch.object(update, 'fetch') as fetch:
                with self.assertRaisesRegex(ValueError, 'not an approved upgrade'):
                    update.stage(candidate, channel)
                fetch.assert_not_called()
        with patch.object(update, 'fetch', return_value=b'replaced at the same URL'):
            with self.assertRaisesRegex(ValueError, 'differs from the approved release'):
                update.verified_bundle(item, 'beta')

    def index(self, end=64):
        return (struct.pack('<6Q', 48, 0x96824D9C7B129FF9, 0, 16, 32, 128)
                + struct.pack('<2Q', 96, 0xE75B9E112F17417D)
                + struct.pack('<Q', end) + bytes(32)
                + bytes(32) + struct.pack('<Q', 0x4B4F050E5549ECD1))

    def test_reconstruction_extent_must_match_signed_size(self):
        self.assertEqual(update.index_chunks(self.index(), 64)[bytes(32)], [(0, 64)])
        for size in (32, 128):
            with self.assertRaises(ValueError):
                update.index_chunks(self.index(), size)

    def test_rejects_truncated_or_invalid_chunk_table(self):
        for data in (self.index()[:-1], bytes(104), self.index(0), self.index(256)):
            with self.assertRaises(ValueError):
                update.index_chunks(data, 256)

    def test_verified_completed_download_skips_network_and_rewrite(self):
        with tempfile.TemporaryDirectory() as folder:
            cache = Path(folder)
            image = cache / 'rootfs.img'
            contents = b'completed signed image'
            image.write_bytes(contents)
            (cache / 'index').write_bytes(b'index')
            with patch.object(update, 'CACHE', cache), patch.object(update, 'progress'), \
                    patch.object(update, 'index_chunks', return_value={b'x': [(0, len(contents))]}), \
                    patch.object(update, 'sparse_chunks', side_effect=lambda groups: (groups, [])), \
                    patch.object(update, 'fetch', side_effect=AssertionError('must not download')):
                self.assertEqual(update.reconstruct(cache / 'index', len(contents), hashlib.sha256(contents).hexdigest(), 'vr/chunks.castr'), image)
                self.assertEqual(image.read_bytes(), contents)

    def test_failed_chunk_does_not_queue_the_entire_image(self):
        with tempfile.TemporaryDirectory() as folder:
            cache = Path(folder)
            (cache / 'index').write_bytes(b'index')
            groups = {number.to_bytes(32, 'little'): [(number * 64, 64)] for number in range(1000)}
            with patch.object(update, 'CACHE', cache), patch.object(update, 'progress'), \
                    patch.object(update, 'index_chunks', return_value=groups), \
                    patch.object(update, 'sparse_chunks', side_effect=lambda value: (value, [])), \
                    patch.object(update, 'fetch', side_effect=OSError('connection interrupted')) as fetch:
                with self.assertRaisesRegex(OSError, 'connection interrupted'):
                    update.reconstruct(cache / 'index', 64000, '0' * 64, 'vr/chunks.castr')
                self.assertLessEqual(fetch.call_count, 16)

    def test_native_duplicate_detection_does_not_start_download(self):
        with patch.object(update, 'fetch', side_effect=AssertionError('must not download')):
            self.assertEqual(update.main(['--supports-duplicate-detection']), 0)

    def test_check_and_apply_use_the_same_catalog_even_with_stale_status(self):
        with tempfile.TemporaryDirectory() as folder:
            cache = Path(folder)
            choice = cache / 'channel'
            item = self.image()
            unapproved = {**item['image'], 'buildid': '20261201.6121205'}
            (cache / 'available.json').write_text(json.dumps({'channel': 'beta', 'candidate': {'image': unapproved}}))
            (cache / 'pending.json').write_text(json.dumps(unapproved))
            with patch.object(update, 'CACHE', cache), patch.object(update, 'Path', return_value=choice), \
                    patch.object(update, 'reclaim_previous'), patch.object(update, 'stage') as stage:
                choice.write_text('stable')
                self.assertEqual(update.main(['check']), 7)
                self.assertEqual(update.main([]), 7)
                stage.assert_not_called()
                choice.write_text('beta')
                output = io.StringIO()
                with redirect_stdout(output):
                    self.assertEqual(update.main(['check']), 0)
                self.assertEqual(output.getvalue().strip(), item['image']['buildid'])
                self.assertEqual(update.main([]), 0)
                stage.assert_called_once_with(item, 'beta')
                (cache / 'installed.json').write_text(json.dumps(unapproved))
                self.assertEqual(update.main(['check']), 7)
                self.assertEqual(update.main([]), 7)
                stage.assert_called_once()

    def test_concurrent_check_ignores_stale_cache_and_preserves_progress(self):
        with tempfile.TemporaryDirectory() as folder:
            cache = Path(folder)
            choice = cache / 'channel'
            choice.write_text('beta')
            item = self.image()
            progress = '{"title":"Downloading SteamOS update","fraction":0.5}'
            (cache / 'progress.json').write_text(progress)
            (cache / 'available.json').write_text('invalid cache from an older APK')
            with (cache / 'lock').open('a') as lock, patch.object(update, 'CACHE', cache), \
                    patch.object(update, 'Path', return_value=choice):
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                output = io.StringIO()
                with redirect_stdout(output):
                    self.assertEqual(update.main(['check']), 0)
                self.assertEqual(output.getvalue().strip(), item['image']['buildid'])
                (cache / 'pending.json').write_text(json.dumps(item['image']))
                self.assertEqual(update.main(['check']), 8)
                self.assertEqual((cache / 'progress.json').read_text(), progress)

    def test_duplicate_install_waits_for_current_install_and_reuses_staged_result(self):
        with tempfile.TemporaryDirectory() as folder:
            cache = Path(folder)
            calls = []

            def acquire(fd, flags):
                calls.append(flags)
                if flags & fcntl.LOCK_NB:
                    raise BlockingIOError()
                (cache / 'pending.json').write_text(json.dumps(self.image()['image']))

            with patch.object(update, 'CACHE', cache), patch.object(update.fcntl, 'flock', side_effect=acquire), \
                    patch.object(update, 'stage', side_effect=AssertionError('must not install twice')):
                self.assertEqual(update.main([]), 0)
            self.assertEqual(calls, [fcntl.LOCK_EX | fcntl.LOCK_NB, fcntl.LOCK_EX])


if __name__ == '__main__':
    unittest.main()
