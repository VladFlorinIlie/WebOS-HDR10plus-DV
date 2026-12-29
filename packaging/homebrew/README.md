# Glasshouse & Homebrew Channel Catalog

Every tagged GitHub Release (`vX.Y.Z`) automatically generates and publishes the
standard **webOS Homebrew Channel repository format** (`apps.json` +
`io.github.hdr10plusdv.manifest.json`), which is natively supported by both
**Glasshouse** (extra app repositories on the **Apps** tab) and **Homebrew Channel**
(**Settings → Add repository**).

## 1. Zero-config GitHub Release catalog (works right after pushing a tag)

Once you push a `vX.Y.Z` tag and the Release workflow completes, add this URL in
**Glasshouse** or **Homebrew Channel**:

```text
https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV/releases/latest/download/apps.json
```

Glasshouse and Homebrew Channel will read `apps.json`, verify the `.ipk` against its
SHA-256 checksum, install the app, and show future tagged releases as one-click updates.

## 2. Optional GitHub Pages catalog (`gh-pages` branch)

The Release workflow also publishes a static repository site to the `gh-pages` branch.
If you enable **Settings → Pages → Deploy from a branch (`gh-pages`)**, you can also use:

```text
https://vladflorinilie.github.io/WebOS-HDR10plus-DV/api/apps.json
```

## 3. Bare-repo URL in Glasshouse (`repo.json`)

The root `repo.json` in this repository points to
`releases/latest/download/io.github.hdr10plusdv.manifest.json`, so you can also paste the
plain repository URL directly into Glasshouse:

```text
https://github.com/VladFlorinIlie/WebOS-HDR10plus-DV
```

It automatically tracks every future release without needing edits.

## Note on `glasshouse-catalog` (Community Add-ons)

Glasshouse's separate *Community Catalog* (`rorygallagher2024/glasshouse-catalog`) only
lists pure-web/QML screensavers, launchers, no-signal screens, and add-ons with **no
native ELF binaries and no background services**. Because `HDR10+ to DV` ships a native
ARM GStreamer `.so` plugin and a webOS Luna service, it uses the **Homebrew Channel
external repository catalog format (`apps.json` / `repo.json`)**, which Glasshouse's
**Apps** tab supports directly.
