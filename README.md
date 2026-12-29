# webos-hdr10plus-dv

On-the-fly **HDR10+ (SMPTE ST 2094-40) → Dolby Vision Profile 8.1** converter for rooted LG webOS 25 & webOS 26 TVs (tested ABI target: LG C5 on webOS 25/26, GStreamer 1.24, ARM EABI5 soft-float).

Built as a standalone GStreamer plugin + Homebrew Channel app that **coexists cleanly with [`dts_restore_plus`](https://github.com/josippapez/dts_restore_plus) (DTS Enabler)** so you can keep **both** installed and active together.

## How it works

LG TVs do not have native HDR10+ tone-mapping in their closed-source display/PQ engine, so HDR10+ videos normally fall back to static HDR10. This project ships a lightweight GStreamer parser wrapper (`hdr10plusparse`, `libgsthdr10plusdv.so`):

1. Registers at rank `GST_RANK_SECONDARY + 6` (134) — **above** LG's `h265parse` (128) and **below** DTS Enabler's `dovifelparse` (140), so Dolby Vision Profile 7 FEL continues to take precedence untouched.
2. Wraps `h265parse` (stock or DTS Enabler's patched build), passing existing Dolby Vision streams and plain SDR / static HDR10 streams through with zero copies.
3. Detects SMPTE ST 2094-40 HDR10+ SEI NAL units (HEVC `PREFIX_SEI` type 39, ITU-T T.35 payload type 4) plus static MDCV (137) and CLLI (144) metadata.
4. Upgrades outgoing `GstCaps` to `dolby-vision=(boolean)true, dolby-vision-profile=(int)8` and appends a spec-compliant Profile 8.1 RPU NAL unit (`UNSPEC62`, CMv2.9 L1 + L5 + L6, identity 10-bit mapping, MPEG-2 CRC32) to each access unit using shallow `GstMemory` append (zero frame memcpy).
5. Your LG C5 triggers its native **Dolby Vision** hardware tone-mapping engine driven by the dynamic per-scene/per-frame luminance metadata from HDR10+.

## Coexistence with DTS Enabler (`dts_restore_plus`)

- Never edits or bind-mounts `/etc/gst/gstcool.conf`, `/etc/umediaserver/device_codec_capability_config.json`, or any stock `.so` file (so DTS Enabler's firmware-drift protection never trips).
- Never overwrites `/mnt/flash/data/gst_1_0_registry.arm.bin` on flash; bind-mounts `/run/hdr10plusdv/registry.bin` over it.
- Boot hook installs at `/var/lib/webosbrew/init.d/z_hdr10plusdv` (runs **after** `restore_dts25`), detects an active DTS Enabler install (app or CLI), scans both plugin directories together, and verifies that `hdr10plusparse`, `dtsdec`, `avdec_truehd`, `adecswitch`, and `dovifelparse` (if FEL is enabled) all register cleanly before mounting.
- A lightweight background watcher automatically re-merges the registry if you later toggle settings, update, or turn off DTS Enabler.
- Turning off or uninstalling `hdr10plus-dv` hands the registry bind-mount straight back to `/run/dts25/registry.bin` so DTS Enabler stays uninterrupted.

## Scope & Limitations

- **Works for:** Unencrypted **HEVC (H.265) HDR10+** files played through LG's GStreamer media pipeline (USB Media Player, DLNA, Plex, Stremio, Moonfin, Emby, Jellyfin Direct Play — MKV, MP4, TS, M2TS).
- **Does not work for:** HDMI inputs (bypass GStreamer), DRM streaming apps (Prime Video, Apple TV+, Disney+, YouTube), or AV1 HDR10+ (LG's Dolby Vision decoder is HEVC-only).

## Quick Install (CLI / SSH — fastest for testing)

Copy `dist/hdr10plus-dv-cli-1.0.0.tar.gz` to your rooted LG C5 and run as `root`:

```sh
# On your computer:
scp dist/hdr10plus-dv-cli-1.0.0.tar.gz root@<TV-IP>:/tmp/

# On the LG C5 (root SSH):
cd /tmp && tar -xzf hdr10plus-dv-cli-1.0.0.tar.gz && cd hdr10plus-dv
sh install.sh
```

Optional CLI flags:
- `--peak auto|maxscl|histogram|histogram99|luma` (default `auto`)
- `--apphdr` (enables the experimental `configd` HDR10+ capability flag for apps)

Verify live playback conversions:
```sh
cat /run/hdr10plusdv/plugin.log
```

Uninstall cleanly (leaves DTS Enabler untouched):
```sh
sh /tmp/hdr10plus-dv/uninstall.sh
```

## Install via Glasshouse or Homebrew Channel (Catalog — Recommended)

Every `vX.Y.Z` GitHub Release automatically builds and attaches the **Homebrew Channel / Glasshouse catalog** (`apps.json`, `repo.json`, `io.github.hdr10plusdv.manifest.json`, and `hdr10plus-dv.ipk`) and publishes a static GitHub Pages repo to `gh-pages`:

1. **In Glasshouse** (`http://<TV-IP>:8080` → **Apps** tab → **Extra repositories / Catalogs** → **Add**), paste either the repo URL directly (uses root [`repo.json`](repo.json)) or the release catalog URL:
   ```text
   https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV
   ```
   or (works in **both Glasshouse and Homebrew Channel → Settings → Add repository**):
   ```text
   https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest/download/apps.json
   ```
   *(Works immediately after pushing a `vX.Y.Z` tag — no GitHub Pages setup needed. If you also enable GitHub Pages on `gh-pages`, `https://vladflorinilie.github.io/WebOS-HDR10plus-DV/api/apps.json` works too.)*
2. Install **HDR10+ to DV** from the catalog list (or paste `https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest/download/hdr10plus-dv.ipk` / upload the `.ipk` under Glasshouse → **Apps → Install from URL or file**).
3. Launch **HDR10+ to DV** on the TV and press **Enable**.

## Install the `.ipk` manually (Dev Manager / SSH)

You can also install `dist/io.github.hdr10plusdv_1.0.0_all.ipk` via **webOS Dev Manager**, `ares-install`, or on the TV via root SSH:

```sh
luna-send-pub -n 1 luna://com.webos.appInstallService/dev/install \
  '{"id":"io.github.hdr10plusdv","ipkUrl":"/tmp/io.github.hdr10plusdv_1.0.0_all.ipk","subscribe":false}'
```

### webOS 26 (webOS 11) one-time Homebrew Channel permission fix

Just like DTS Enabler on webOS 26, webOS 11 restricts newly installed app services from calling `luna://org.webosbrew.hbchannel.service/exec` until the Homebrew group is added once (if you already ran `cli/install.sh`, it does this automatically!):

```sh
F=/var/luna-service2-dev/client-permissions.d/io.github.hdr10plusdv.service.service.json
grep -q hbchannel.service.group "$F" || sed -i 's/"]}$/","org.webosbrew.hbchannel.service.group"]}/' "$F"
ls-control scan-services
```

## Building from source

```sh
./build.sh      # Cross-compiles out/libgsthdr10plusdv.so in Debian 12 armel Docker + runs qemu-arm tests
./package.sh    # Builds dist/hdr10plus-dv-cli-*.tar.gz, dist/*.ipk, and catalog JSON (when REPO_SLUG or git origin is set)
```
