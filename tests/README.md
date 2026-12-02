# Validation

From the repository root:

```sh
bash build_files/check.sh
```

With the bundled Windows runtime:

```powershell
.\tests\launcher-test.ps1 -QemuDirectory .\dist\qemu
```

These check recovery preparation, Containerfile inputs, runtime lifecycle,
launcher paths and the portable account disk. GitHub also builds the ARM64
image, checks its filesystem, builds QEMU and validates the ZIP layout.

For visual verification, boot a freshly extracted package on a Windows host
with a Vulkan driver. Capture native sign-in, the separate vertical dock,
bottom dock and laser in both eyes. Check laser movement and dock hover.
The developer capture helper is `tests/test-arm64.ps1`.

## Quest regression benchmark

Connect an unlocked Quest with ADB. Use an APK built with the benchmark probe
and leave PC streaming stopped. The benchmark opens Stearlight if it is closed
and waits for Steam. Complete sign-in before testing installed games.

```sh
python tests/quest-headset-benchmark.py --report quest-benchmark.json
```

The JSON report records the installed OS build, automated feature checks,
recent compositor timing and launch results for each title in `games.json`.
The runner closes games it starts and restores the original passthrough state.
Leave the headset controls idle while the benchmark is running.
Missing titles and disconnected controllers are reported as blocked. A passing
launch means the game process stayed alive through the smoke test. Visual
quality, audio, input and motion comfort require the manual checks listed in
the report. The runner exits with status 1 when an automated check fails.

Use `--features-only` to skip game launches or repeat `--appid` to select
specific titles. Use `--serial` if multiple devices are connected. Increase
`--startup-timeout` for first boot and `--timeout` for first-time game setup.
