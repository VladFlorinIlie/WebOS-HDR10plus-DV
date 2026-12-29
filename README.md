# webos-hdr10plus-dv

On-the-fly **HDR10+ (SMPTE ST 2094-40) → Dolby Vision Profile 8.1** converter for rooted LG webOS 25 & webOS 26 TVs (target ABI: ARM EABI5 soft-float, GStreamer 1.24).

## How it works

LG TVs do not support native HDR10+ dynamic tone-mapping in their display/PQ hardware, so HDR10+ videos normally fall back to static HDR10. This project ships a standalone GStreamer parser plugin (`hdr10plusparse`, `libgsthdr10plusdv.so`) and webOS control app:

1. Registers at rank `GST_RANK_SECONDARY + 6` (134) — above LG's `h265parse` (128), while leaving higher-ranked Dolby Vision Profile 7 FEL plugins untouched.
2. Wraps `h265parse`, passing SDR (`profile=main`), static HDR10, and native Dolby Vision streams through with zero frame copies.
3. Detects SMPTE ST 2094-40 HDR10+ SEI NAL units (HEVC `PREFIX_SEI` type 39, ITU-T T.35 payload type 4) plus static MDCV (137) and CLLI (144) metadata.
4. Upgrades outgoing `GstCaps` to `dolby-vision=(boolean)true, dolby-vision-profile=(int)8` and appends a spec-compliant Profile 8.1 RPU NAL unit (`UNSPEC62`, CMv2.9 L1 + L5 + L6, identity 10-bit mapping, MPEG-2 CRC32) to each access unit using shallow `GstMemory` append (zero frame memcpy).
5. The TV engages its native **Dolby Vision** hardware tone-mapping engine driven by the dynamic luminance metadata from HDR10+.

## Safety & Clean Revert

- **Never modifies LG firmware or flash files:** Does not touch `/usr`, `/lib`, `/etc/gst/gstcool.conf`, `/etc/umediaserver/*`, or `/mnt/flash/data/gst_1_0_registry.arm.bin` on flash.
- **RAM-only runtime registry:** Scans plugins into `/run/hdr10plusdv/registry.bin` (verifying `hdr10plusparse`, `h265parse`, and core demuxers all register cleanly) and bind-mounts it over the GStreamer registry path.
- **Turn Off / Remove from TV:** Removes the boot hook (`/var/lib/webosbrew/init.d/z_hdr10plusdv`), unmounts the runtime registry, resets optional `configd` capability flags, and deletes all state files — restoring stock playback immediately.
- **Coexistence:** Works completely standalone; if another GStreamer registry mod (such as [`dts_restore_plus`](https://github.com/josippapez/dts_restore_plus)) is also installed, the boot hook automatically merges both plugin directories and hands the registry mount back cleanly on Turn Off / Remove.

## Scope & Limitations

- **Works for:** Unencrypted **HEVC (H.265) HDR10+** files played through LG's GStreamer media pipeline (USB Media Player, DLNA, Plex, Stremio, Moonfin, Emby, Jellyfin Direct Play — MKV, MP4, TS, M2TS).
- **Does not work for:** HDMI inputs (bypass GStreamer), DRM streaming apps (Prime Video, Apple TV+, Disney+, YouTube), or AV1 HDR10+ (LG's Dolby Vision decoder is HEVC-only).

## Install via App Repository (Homebrew Channel / Compatible Managers)

Every `vX.Y.Z` GitHub Release automatically builds and attaches the standard webOS Homebrew Channel catalog (`apps.json`, `repo.json`, `io.github.hdr10plusdv.manifest.json`, and `hdr10plus-dv.ipk`) and publishes a static repository to `gh-pages`:

1. Add the repository URL in **Homebrew Channel** (**Settings → Add repository**) or any compatible webOS app manager (such as Glasshouse):
   ```text
   https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest/download/apps.json
   ```
   *(Managers that resolve `HEAD/repo.json` also accept `https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV` directly, and if GitHub Pages is enabled on `gh-pages`, `https://vladflorinilie.github.io/WebOS-HDR10plus-DV/api/apps.json` works too.)*
2. Install **HDR10+ to DV** (enabling root elevation for `io.github.hdr10plusdv.service` if prompted).
3. Launch **HDR10+ to DV** on the TV and press **Turn On / Apply**.

## Install Manually (`.ipk` or CLI over SSH)

Install the `.ipk` from Releases via **webOS Dev Manager**, `ares-install`, or root SSH:

```sh
luna-send-pub -n 1 luna://com.webos.appInstallService/dev/install \
  '{"id":"io.github.hdr10plusdv","ipkUrl":"/tmp/hdr10plus-dv.ipk","subscribe":false}'
```

Or use the standalone CLI tarball (no app required):

```sh
scp hdr10plus-dv-cli-*.tar.gz root@<TV-IP>:/tmp/
ssh root@<TV-IP> 'cd /tmp && tar -xzf hdr10plus-dv-cli-*.tar.gz && cd hdr10plus-dv && sh install.sh'
```

Optional CLI flags: `--peak auto|maxscl|histogram|histogram99|luma` (default `auto`), `--apphdr`.
Live conversion log: `cat /run/hdr10plusdv/plugin.log`. Uninstall: `sh /tmp/hdr10plus-dv/uninstall.sh`.

## Building from source

```sh
./build.sh      # Cross-compiles out/libgsthdr10plusdv.so in Debian 12 armel Docker + runs qemu-arm tests
./package.sh    # Builds dist/hdr10plus-dv-cli-*.tar.gz, dist/*.ipk, and catalog JSON (when REPO_SLUG or git origin is set)
```
