<p align="center">
  <a href="https://github.com/amichyrpi/stearlight">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/stearlight_small_white.svg">
      <img src="assets/stearlight_small_black.svg" alt="Stearlight">
    </picture>
  </a>
</p>

<h1 align="center">Stearlight OS</h1>

<p align="center"><strong>Steam Frame OS Quest application</strong></p>

<p align="center">
  Full Steam Frame OS port with Proton, FEX, streaming, and standalone capability all in one app.
</p>

<p align="center">
  <a href="https://github.com/amichyrpi/stearlight/releases/tag/continuous"><strong>Install Stearlight OS</strong></a>
  ·
  <a href="https://github.com/amichyrpi/stearlight#known-issues">Known issues</a>
</p>

<p align="center">
  <a href="https://github.com/amichyrpi/stearlight">
    <picture>
      <img src="assets/celeste-passthrough-2026-10-13.png" alt="Celeste standalone">
    </picture>
  </a>
</p>

<p align="center">
  <a href="https://github.com/amichyrpi/stearlight" style="display: inline-flex; align-items: center; gap: 40px;">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/steamos_powered_white.png">
      <img src="assets/steamos_powered_black.png" alt="Steam OS" height="120">
    </picture>
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/steamvr_white.png">
      <img src="assets/steamvr_black.png" alt="Steam VR" height="120">
    </picture>
  </a>
</p>

## About

Stearlight is a Linux application for the Quest platform
that brings the full Steam Frame OS to the Quest.

One APK supports Quest 2, Quest 3 and Quest 3S. See the
[Quest runtime notes](packages/quest-runtime/README.md) for
compatibility details and diagnostic commands.

It includes:

- ARM64 SteamVR with FEX and Proton
- Tracking support and passthrough
- VR streaming for VR and non-VR games with usb support
- Bluetooth support for sign-in
- Standalone capability for VR and non-VR games
- Desktop mode
- Hand tracking
- Controller support

> [!IMPORTANT]
> Please read the Contributing Guidelines before opening an issue or submitting a pull request.
> Most common issues, including first boot problems, Steam login issues, missing permissions, and unsupported games, are already explained there.
> Issues that do not follow these guidelines may be closed without further investigation.

## Known-issues

All clear for once! I hope it stays like this.

## Rooted headsets

Stearlight comes with built-in fixes and additional features for rooted headsets,
including `Chroot` for improved performance and a fix that disables `Android's Phantom Process Killer`.

**Grant root access with Singularity Magisk**

1. Open **Stearlight OS** once from the Quest app library so it can request root access.
2. Open **Singularity Magisk**, go to the **Superuser** tab, and enable access for **Stearlight OS**.
3. Quit and reopen **Stearlight OS** to start with the new permission.

The same APK checks for root every time Stearlight opens. It uses chroot when
root access is granted and chroot starts successfully. PRoot handles unrooted
headsets, denied root access, and failed chroot startup.

## Performance

For a better VR experience, you will need to disable battery-saving
mode on your Quest. That means a smoother experience but shorter playtime.

## Setup and troubleshooting

See the [Quest setup guide](docs/quest-setup.md) for PC streaming, library
filters, Touch gamepad input, text readability, and Chromium diagnostics.

## Development

This project bundles a VM version of the OS and a Quest version of the OS.
The VM version is not maintained anymore, so the Quest
version is the only one maintained.

### Standalone gaming

Every game is different and therefore has different issues. In this
project, we have added patches for standalone gaming, but they are not perfect,
and some games still don't run. If you want to run a game and you have patched
the project for your game, your changes will be merged.

**Supported games**

You can find a list of all games tested on Stearlight OS, along with their
compatibility ratings and known issues, in the [Standalone Compatibility](STANDALONE_COMPATIBILITY.md) file.

Stearlight presents Steam and local games with a 43° center region and a
lower-resolution surround. The center tile supports up to 26 pixels per degree.
The effective density also depends on the headset's eye buffer size and field
of view. Stearlight uses the headset's
fixed-foveation preset when the presentation cannot fit both regions.
VTOL VR also uses Valve's fixed foveation in its DXVK renderer when the
SteamVR runtime includes the matching layer. A compatible native ARM64
OpenXR/Vulkan game can use the same layer with Steam launch options
`/opt/quest/with-fixed-foveation %command%`.

## Build the Quest APK

The **Quest APK** workflow builds the complete standalone application for
pull requests and pushes to `main`. Download the `stearlight-quest` artifact
from the workflow run to test a PR.

Successful builds on the default branch publish `stearlight-quest.apk`,
checksums and dependency sources to the [Continuous build](https://github.com/amichyrpi/stearlight/releases/tag/continuous).
Sideload the APK and open **Stearlight OS** from the Quest app library.
The APK includes its Linux rootfs, SteamVR, KDE, drivers and adapters.

See the [Quest build guide](packages/quest-runtime/README.md#building-the-apk)
for local build commands and continuous signing setup. The workflow uses
the pinned public Frame recovery and builds from repository sources; it
does not require files from a developer's PC or a signed-in Steam account.
VM build tools remain archived in the repository and are not built or
published by CI.

## Contribution

Before contributing to this project, please look at the [`Contribution guidelines`](CONTRIBUTING.md).

## Contributors

Thanks to everyone who helped make Stearlight OS possible!

<a href="https://github.com/amichyrpi/stearlight/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=amichyrpi/stearlight" />
</a>

## Special Thanks

Special thanks to everyone who helped bring Quest 3 support to Stearlight OS!

- [matmon3](https://github.com/matmon3)
- [jiink](https://github.com/jiink)

## License

Stearlight code is licensed under the **FSL-1.1-ALv2** license. Valve assets and intellectual property are owned by Valve themselves.
