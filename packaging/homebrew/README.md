# App Repository Catalog (Homebrew Channel & Glasshouse)

Every tagged GitHub Release (`vX.Y.Z`) automatically generates and publishes the standard **webOS Homebrew Channel repository format** (`apps.json`, `repo.json`, and `io.github.hdr10plusdv.manifest.json`), compatible with both **Homebrew Channel** and **Glasshouse**.

## Repository URLs

### 1. GitHub Releases Catalog (Recommended)

Works immediately after any tagged release without extra GitHub Pages setup:

```text
https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest/download/apps.json
```

Compatible managers verify the `.ipk` against its SHA-256 checksum, install the app, and surface future tagged releases as one-click updates.

### 2. Direct Repository URL (`repo.json`)

The root [`repo.json`](../../repo.json) points to `releases/latest/download/io.github.hdr10plusdv.manifest.json`, so managers that resolve `HEAD/repo.json` (such as Glasshouse) also accept the repository URL directly:

```text
https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV
```

### 3. Optional GitHub Pages Mirror (`gh-pages`)

The Release workflow also publishes a static mirror to the `gh-pages` branch. If **Settings → Pages** is configured to deploy from `gh-pages`, the following URL is also available:

```text
https://vladflorinilie.github.io/WebOS-HDR10plus-DV/api/apps.json
```

## Packaging Format Notes

- `HDR10+ to DV` bundles a native ARM EABI5 soft-float GStreamer plugin (`libgsthdr10plusdv.so`) and a webOS Luna backend service (`io.github.hdr10plusdv.service`).
- Because it ships a native binary and background service, it uses the standard **external app repository format (`apps.json` / `repo.json`)** rather than pure-web add-on catalogs.
- Catalog generation is handled automatically by [`generate-catalog.js`](generate-catalog.js) during `./package.sh` and `.github/workflows/release.yml`, and verified by [`test/test_catalog.test.js`](../../test/test_catalog.test.js).
