# HDR10+ to Dolby Vision for LG webOS

[![CI](https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/actions/workflows/ci.yml/badge.svg)](https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/VladFlorinIlie/WebOS-HDR10plus-DV)](https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest)
[![License: LGPL-2.1-or-later](https://img.shields.io/badge/License-LGPL--2.1--or--later-blue.svg)](LICENSE)
[![Target: LG webOS 25 & 26](https://img.shields.io/badge/webOS-25%20%26%2026%20(armel)-0ea5e9.svg)](#compatibility)

Real-time, zero-copy **HDR10+ (SMPTE ST 2094-40) → Dolby Vision Profile 8.1** GStreamer parser plugin and control app for rooted LG TVs.

LG OLED and QNED TVs do not support HDR10+ dynamic tone-mapping in hardware, causing HDR10+ videos to fall back to static HDR10. This project converts HDR10+ dynamic metadata into spec-compliant Dolby Vision Profile 8.1 RPU NAL units on the fly inside webOS's native GStreamer pipeline—engaging the TV's built-in Dolby Vision tone-mapping engine without re-encoding files or modifying LG firmware.

---

## Key Features

- **Zero-copy real-time conversion:** Appends generated `UNSPEC62` Dolby Vision Profile 8.1 RPU NAL units (`CMv2.9` L1 + L5 + L6, identity 10-bit polynomial mapping, MPEG-2 CRC32) to each HEVC access unit via shallow `GstMemory` wrapping—no 4K frame `memcpy`.
- **Verified against `dovi_tool`:** Emitted Profile 8.1 RPUs are validated byte-for-byte against `quietvoid/dovi_tool` (`dolby_vision` crate).
- **Non-intrusive stream passthrough:** Automatically passes SDR (`profile=main`), static HDR10, and native Dolby Vision (including hybrid DV + HDR10+ releases) through untouched.
- **Configurable peak brightness modes:** Choose between `Auto`, `MaxSCL`, `Histogram`, `Hist 99%`, and `Luma` directly from the TV UI or CLI.
- **RAM-only runtime registry & clean revert:** Never writes to LG firmware partitions or `/mnt/flash/data/gst_1_0_registry.arm.bin`. Turning Off or Removing restores stock playback immediately.
- **Plugin coexistence:** Works completely standalone and automatically discovers and preserves other GStreamer plugins registered in the live registry (including full dedicated coexistence and handback for [`dts_restore_plus`](https://github.com/josippapez/dts_restore_plus)).
- **Zero idle overhead by default:** Includes a one-click **Resync Registry** button and an optional (off-by-default) background **Auto-Resync Watcher** (15s interval).

---

## Compatibility

| Category | Supported | Not Supported |
| --- | --- | --- |
| **TV Models** | Rooted LG OLED & QNED TVs with **Dolby Vision** hardware running **webOS 25 / 26** (e.g., C5, G5, B5, C4, G4, C3, G3, C2, G2); likely webOS 23 / 24 with GStreamer 1.22+ and glibc >= 2.29 | Older webOS 4/5/6 firmware (older glibc/GStreamer ABI); non-Dolby Vision LG TVs |
| **Playback Sources** | Built-in webOS apps using the native GStreamer media pipeline: **Media Player (USB/DLNA)**, **Plex**, **Jellyfin**, **Emby**, **Stremio**, **Moonfin** (Direct Play) | External HDMI devices (Apple TV, Shield, consoles, Blu-ray players—bypass GStreamer); DRM-protected streaming apps (Prime Video, Apple TV+, Disney+, YouTube) |
| **Video Formats** | Unencrypted **HEVC (H.265) 10-bit HDR10+** in Annex-B (`byte-stream`) or `hvc1`/`hev1` containers (`MKV`, `MP4`, `TS`, `M2TS`) | AV1 HDR10+ (LG's Dolby Vision decoder is HEVC-only) |

> [!NOTE]
> The installer performs automatic preflight checks (32-bit ARM soft-float loader `/lib/ld-linux.so.3`, GStreamer version, and registry proof checks) and refuses cleanly rather than modifying anything on unsupported firmware.

---

## Installation

### Option 1: App Repository (Homebrew Channel / Glasshouse) — Recommended

Every tagged GitHub Release (`vX.Y.Z`) automatically publishes a standard webOS Homebrew Channel catalog (`apps.json`, `repo.json`, manifest, and SHA-256 verified `.ipk`).

1. Add the repository URL in **Homebrew Channel** (**Settings → Add repository**) or **Glasshouse** (**Apps → Repositories**):
   ```text
   https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest/download/apps.json
   ```
   *(Managers that support root `repo.json` also accept `https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV` directly. See [`packaging/homebrew/README.md`](packaging/homebrew/README.md) for GitHub Pages and catalog details.)*
2. Install **HDR10+ to DV** and enable root elevation for `io.github.hdr10plusdv.service` if prompted.
3. Launch **HDR10+ to DV** on the TV and select **Turn On / Apply**.

### Option 2: Manual `.ipk` Install

Download `hdr10plus-dv.ipk` from the [latest release](https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest) and install via **webOS Dev Manager**, `ares-install`, or root SSH:

```sh
luna-send-pub -n 1 luna://com.webos.appInstallService/dev/install \
  '{"id":"io.github.hdr10plusdv","ipkUrl":"/tmp/hdr10plus-dv.ipk","subscribe":false}'
```

### Option 3: Standalone CLI over SSH (Headless / No App Required)

Download `hdr10plus-dv-cli-*.tar.gz` from [Releases](https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest) and run on the TV as `root`:

```sh
scp hdr10plus-dv-cli-*.tar.gz root@<TV-IP>:/tmp/
ssh root@<TV-IP> 'cd /tmp && tar -xzf hdr10plus-dv-cli-*.tar.gz && cd hdr10plus-dv && sh install.sh'
```

**CLI installer flags:**
- `--peak <mode>` — Set initial peak brightness source (`auto`, `maxscl`, `histogram`, `histogram99`, `luma`; default `auto`).
- `--apphdr` — Enable the experimental `configd` HDR10+ capability flags.
- `--watcher` — Enable the optional 15s background auto-resync watcher (default off).

**Useful SSH commands:**
```sh
cat /run/hdr10plusdv/plugin.log                               # Live HDR10+ -> DV conversion log
HDR_SELFTEST=1 sh /var/lib/webosbrew/hdr10plusdv/init_hdr10plusdv.sh  # Verify registration & coexistence
HDR_SYNC=1 sh /var/lib/webosbrew/hdr10plusdv/init_hdr10plusdv.sh      # Manually resync merged registry
sh /tmp/hdr10plus-dv/uninstall.sh                             # Clean complete removal
```

---

## Controls & Options

### Pipeline Actions
| Control | Behavior |
| --- | --- |
| **Turn On / Apply** | Stages `libgsthdr10plusdv.so` and the boot hook (`/var/lib/webosbrew/init.d/z_hdr10plusdv`), builds the RAM-only merged GStreamer registry, and retires idle media workers so the next video picks it up immediately. |
| **Turn Off** | Stops the watcher (if running), removes the boot hook, and unmounts the runtime registry (handing the mount back to DTS Enabler if active, or restoring the stock flash registry). |
| **Resync Registry** | Manually re-discovers all active GStreamer plugins (including DTS Enabler and any third-party plugins in the live registry) and rebuilds the merged registry without toggling the boot hook. |
| **Self-Test** | Verifies `hdr10plusparse` is registered at rank `134` in the live registry and confirms any coexisting plugins remain intact. |
| **Pause / Resume** | Toggles conversion on/off from the next video without unmounting the registry. |

### Peak Brightness Source (`L1 max_pq`)
Changes apply cleanly on the next video playback:

| Mode | Description |
| --- | --- |
| **Auto** *(default)* | Uses the 99th-percentile distribution luminance (or highest available percentile) clamped to `<= max(MaxSCL)` when `MaxSCL > 0`, preventing corrupt histogram outliers from over-dimming while preserving scene-accurate peaks. Falls back to `MaxSCL` when the histogram is absent. |
| **MaxSCL** | Maximum across the R, G, and B `MaxSCL` channels (falls back to histogram max if zero). |
| **Histogram** | Maximum entry across the ST 2094-40 distribution percentile table. |
| **Hist 99%** | Explicit lookup of the 99th percentile entry (falling back to the highest percentile `<= 99`, then `MaxSCL`). |
| **Luma** | BT.2020 luminance-weighted combination of `MaxSCL[R, G, B]` (falls back to histogram max if zero). |

### Additional Options
- **Auto-Resync Watcher *(default: Off)*:** Zero background CPU when off. When enabled, checks every 15 seconds whether another plugin replaced the GStreamer registry bind-mount and automatically re-merges. On boot, the `z_hdr10plusdv` hook already runs after earlier `init.d` scripts, so most setups only need manual **Resync Registry** after toggling another plugin.
- **Advertise HDR10+ to Apps *(Experimental, default: Off)*:** Sets live webOS `configd` keys (`tv.model.supportHDR10Plus`, `tv.config.supportHDR10Plus`) with automatic cold-boot retry and restores the captured original values when disabled or removed. Native direct-play apps (Media Player, Plex, Jellyfin, Emby, Stremio, Moonfin) do not need this enabled.

---

## Architecture

```text
  HEVC stream ──► hdr10plusparse (GstBin, rank 134)
                    ├── h265parse (rank 128)
                    └── hdr10plusconv
                          ├── SDR / static HDR10 / native DV ──► zero-copy passthrough
                          └── ST 2094-40 HDR10+ SEI detected ──► upgrade GstCaps to DV Profile 8.1
                                                                  + append UNSPEC62 RPU (shallow GstMemory)
                                                                       └──► LG Hardware DV Decoder (vdec)
```

### Rank Hierarchy
- `h265parse`: `128` (`GST_RANK_SECONDARY`)
- `hdr10plusparse`: `134` (`GST_RANK_SECONDARY + 6`) — selected automatically by `decodebin` for HEVC streams
- Higher-ranked Dolby Vision Profile 7 FEL plugins (e.g., `dovifelparse` at `140`): remain preferred for Profile 7 FEL streams, while `hdr10plusparse` never interferes with native Dolby Vision (`dolby-vision=true` caps or existing `UNSPEC62` RPU NALUs).

### Safety & Filesystem Footprint
- **Never touched:** `/usr`, `/lib`, `/etc/gst/gstcool.conf`, `/etc/umediaserver/*`, `/mnt/flash/data/gst_1_0_registry.arm.bin` on flash.
- **Persistent state (removed completely on Uninstall):** `/var/lib/webosbrew/hdr10plusdv/` and boot hook symlink `/var/lib/webosbrew/init.d/z_hdr10plusdv`.
- **Runtime RAM state (cleared on reboot / Turn Off):** `/run/hdr10plusdv/` (merged registry, atomic scan lock, optional watcher PID, conversion log) and `/tmp/hdr10plusdv.log`.

---

## Building & Testing from Source

Requires Docker (or Podman), GCC, and Node.js 20+ (for unit tests and packaging).

```sh
# 1. Cross-compile ARM EABI5 soft-float plugin + run qemu-arm GStreamer pipeline tests
./build.sh

# 2. Run C parser/encoder unit & fuzz tests (2,000 iterations) with ASan + UBSan
gcc -std=gnu11 -Wall -Wextra -Werror -O1 -g \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  -Isrc src/hdr10plus_rpu.c test/test_hdr10plus_rpu.c \
  -lm -o /tmp/test_hdr10plus_rpu_asan && /tmp/test_hdr10plus_rpu_asan

# 3. Run webOS service, catalog, and CLI coexistence/UI parity tests
node --test test/test_service.test.js test/test_catalog.test.js
bash test/test_cli_coexistence.sh

# 4. Package CLI tarball, webOS .ipk, and Homebrew Channel / Glasshouse catalog files
./package.sh
```

Output artifacts are placed in `out/` (`libgsthdr10plusdv.so`, `BUILD-REPORT.txt`) and `dist/` (`.ipk`, CLI `.tar.gz`, `apps.json`, `repo.json`, manifest).

---

## License & Acknowledgments

Licensed under **LGPL-2.1-or-later** — see [LICENSE](LICENSE).

- Dolby Vision Profile 8.1 RPU structure validated against [`quietvoid/dovi_tool`](https://github.com/quietvoid/dovi_tool).
- Built to coexist cleanly with [`josippapez/dts_restore_plus`](https://github.com/josippapez/dts_restore_plus) and the wider [webOS Homebrew](https://github.com/webosbrew) ecosystem.
