#!/usr/bin/env node
'use strict';

// Generates webOS Homebrew Channel & Glasshouse-compatible catalog files:
//   - <outDir>/io.github.hdr10plusdv.manifest.json
//   - <outDir>/apps.json  (and identical repo.json for Glasshouse / HBC)
//   - optional <pagesDir>/ static GitHub Pages Homebrew repository
//   - optional root repo.json (for bare https://github.com/<owner>/<repo> in Glasshouse)

const crypto = require('crypto');
const fs = require('fs');
const path = require('path');

const ROOT = path.resolve(__dirname, '..', '..');

const APP_DESC =
  'On-the-fly HDR10+ (SMPTE ST 2094-40) to Dolby Vision Profile 8.1 converter ' +
  'for rooted LG webOS 25 & 26 TVs (e.g. LG C5). Coexists cleanly with DTS Enabler ' +
  'and Glasshouse. Requires root and the Homebrew Channel.';

const SHORT_DESC =
  'On-the-fly HDR10+ to Dolby Vision P8.1 on rooted LG webOS 25/26 TVs';

function parseArgs(argv) {
  const opts = {
    ipk: null,
    repo: process.env.GITHUB_REPOSITORY || process.env.REPO_SLUG || '',
    tag: '',
    branch: 'main',
    outDir: path.join(ROOT, 'dist'),
    pagesDir: '',
    writeRootRepoJson: '',
    writeListingYml: ''
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const next = () => {
      if (i + 1 >= argv.length) throw new Error('Missing value for ' + a);
      return argv[++i];
    };
    if (a === '--ipk') opts.ipk = next();
    else if (a === '--repo') opts.repo = next();
    else if (a === '--tag') opts.tag = next();
    else if (a === '--branch') opts.branch = next();
    else if (a === '--out-dir') opts.outDir = next();
    else if (a === '--pages-dir') opts.pagesDir = next();
    else if (a === '--write-root-repo-json') opts.writeRootRepoJson = next();
    else if (a === '--write-listing-yml') opts.writeListingYml = next();
    else if (a === '--help' || a === '-h') {
      console.log(
        'Usage: generate-catalog.js --repo <owner/repo> [--ipk <file.ipk>] [--tag vX.Y.Z]\n' +
        '       [--branch main] [--out-dir dist] [--pages-dir dist/pages]\n' +
        '       [--write-root-repo-json repo.json] [--write-listing-yml path.yml]'
      );
      process.exit(0);
    } else {
      throw new Error('Unknown argument: ' + a);
    }
  }
  return opts;
}

function validateRepoSlug(repo) {
  if (!/^[A-Za-z0-9_.-]+\/[A-Za-z0-9_.-]+$/.test(repo)) {
    throw new Error('Invalid --repo "' + repo + '": expected owner/repo');
  }
  const parts = repo.split('/');
  return { owner: parts[0], name: parts[1], slug: repo };
}

function sha256File(filePath) {
  const buf = fs.readFileSync(filePath);
  return {
    size: buf.length,
    sha256: crypto.createHash('sha256').update(buf).digest('hex')
  };
}

function buildFullDescriptionHtml(repoSlug) {
  const repoUrl = 'https://github.com/' + repoSlug;
  return [
    '<!doctype html>',
    '<meta charset="utf-8">',
    '<title>HDR10+ to Dolby Vision</title>',
    '<h1>HDR10+ to Dolby Vision</h1>',
    '<p>On-the-fly <strong>HDR10+ (SMPTE ST 2094-40) &rarr; Dolby Vision Profile 8.1</strong> ',
    'converter for rooted LG webOS 25 &amp; 26 TVs (ARM EABI5 soft-float, GStreamer 1.24).</p>',
    '<ul>',
    '  <li>Converts unencrypted HEVC HDR10+ playback in USB Media Player, Plex, Jellyfin, ',
    'Emby, Stremio, and Moonfin into Dolby Vision Profile 8.1 dynamic tone-mapping.</li>',
    '  <li>Passes SDR, static HDR10, and native Dolby Vision streams through with zero frame copies.</li>',
    '  <li>Coexists cleanly with <strong>DTS Enabler</strong> (<code>dts_restore_plus</code>) and ',
    '<strong>Glasshouse</strong> &mdash; never edits LG firmware files or flash registries.</li>',
    '  <li>Includes an opt-in <em>Advertise HDR10+ to apps</em> switch and selectable peak-luminance modes.</li>',
    '</ul>',
    '<p>Requires root and the Homebrew Channel. Not endorsed by LG.</p>',
    '<p>Source: <a href="' + repoUrl + '">' + repoUrl + '</a></p>',
    ''
  ].join('\n');
}

function buildPagesIndexHtml(owner, name) {
  const slug = owner + '/' + name;
  const pagesUrl = 'https://' + owner + '.github.io/' + name + '/api/apps.json';
  const releaseAppsUrl = 'https://github.com/' + slug + '/releases/latest/download/apps.json';
  const releaseIpkUrl = 'https://github.com/' + slug + '/releases/latest/download/hdr10plus-dv.ipk';
  const repoUrl = 'https://github.com/' + slug;
  return [
    '<!doctype html>',
    '<meta charset="utf-8">',
    '<title>' + name + ' — webOS Homebrew &amp; Glasshouse catalog</title>',
    '<style>body{font-family:system-ui,sans-serif;max-width:740px;margin:2.5rem auto;padding:0 1.25rem;line-height:1.55;background:#0b1020;color:#e5e7eb}a{color:#38bdf8}pre{background:#111827;border:1px solid #334155;border-radius:8px;padding:.75rem 1rem;overflow-x:auto}</style>',
    '<h1>HDR10+ to Dolby Vision — webOS App Catalog</h1>',
    '<p>Add either catalog URL in <strong>Glasshouse</strong> (Apps &rarr; Repositories / Catalogs) or ',
    '<strong>Homebrew Channel</strong> (Settings &rarr; Add repository):</p>',
    '<pre>' + pagesUrl + '</pre>',
    '<p>Or directly from GitHub Releases (no GitHub Pages required):</p>',
    '<pre>' + releaseAppsUrl + '</pre>',
    '<p>Direct latest <code>.ipk</code> URL (Glasshouse &rarr; Apps &rarr; Install from URL or file):</p>',
    '<pre>' + releaseIpkUrl + '</pre>',
    '<p>Catalog JSON: <a href="api/apps.json">api/apps.json</a> &middot; ',
    'Source: <a href="' + repoUrl + '">' + slug + '</a></p>',
    ''
  ].join('\n');
}

function buildListingYaml(repoSlug, branch) {
  const iconUri = 'https://raw.githubusercontent.com/' + repoSlug + '/' + branch + '/app/icon.png';
  const manifestUrl =
    'https://github.com/' + repoSlug + '/releases/latest/download/io.github.hdr10plusdv.manifest.json';
  return [
    'title: HDR10+ to DV',
    'iconUri: ' + iconUri,
    'manifestUrl: ' + manifestUrl,
    'category: multimedia',
    'pool: main',
    'requirements:',
    "  webosRelease: '>=10.0'",
    'shortDescription: ' + SHORT_DESC,
    'description: |',
    '  # HDR10+ to Dolby Vision',
    '  On-the-fly **HDR10+ (SMPTE ST 2094-40) -> Dolby Vision Profile 8.1** converter',
    '  for rooted LG webOS 25 and 26 TVs (LG C5 / G5 / 2025+ ARM soft-float GStreamer 1.24).',
    '',
    '  - Converts unencrypted HEVC HDR10+ playback in USB Media Player, Plex, Jellyfin,',
    '    Emby, Stremio and Moonfin into Dolby Vision Profile 8.1 dynamic tone-mapping.',
    '  - Zero-copy passthrough for SDR, static HDR10, and native Dolby Vision streams.',
    '  - Coexists cleanly with **DTS Enabler** (`dts_restore_plus`) and **Glasshouse**.',
    '  - Includes an opt-in **Advertise HDR10+ to apps** switch and selectable peak modes.',
    '',
    '  LG firmware files are never edited. **Turn off** in the app restores the stock',
    '  (or DTS Enabler) GStreamer registry immediately.',
    '',
    '  Requires the [Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel)',
    '  with **root**. Not endorsed by LG.',
    ''
  ].join('\n');
}

function buildRootRepoJson(appInfo, repoSlug, branch) {
  const iconUri = 'https://raw.githubusercontent.com/' + repoSlug + '/' + branch + '/app/icon.png';
  const manifestUrl =
    'https://github.com/' + repoSlug + '/releases/latest/download/' + appInfo.id + '.manifest.json';
  return {
    paging: {
      page: 1,
      count: 1,
      maxPage: 1,
      itemsTotal: 1,
      prevUrl: null,
      nextUrl: null
    },
    packages: [
      {
        id: appInfo.id,
        title: appInfo.title,
        iconUri: iconUri,
        manifestUrl: manifestUrl,
        pool: 'main',
        category: 'multimedia',
        requirements: {
          webosRelease: '>=10.0'
        },
        shortDescription: SHORT_DESC
      }
    ]
  };
}

function buildReleaseCatalog(appInfo, ipkPath, repoSlug, tag) {
  const ipkName = path.basename(ipkPath);
  const info = sha256File(ipkPath);
  const iconUri = 'https://raw.githubusercontent.com/' + repoSlug + '/' + tag + '/app/icon.png';
  const sourceUrl = 'https://github.com/' + repoSlug;
  const releaseBase = 'https://github.com/' + repoSlug + '/releases/download/' + tag;
  const manifestName = appInfo.id + '.manifest.json';
  const manifestUrl = releaseBase + '/' + manifestName;
  const ipkUrl = releaseBase + '/' + ipkName;

  const manifest = {
    id: appInfo.id,
    version: appInfo.version,
    type: appInfo.type || 'web',
    title: appInfo.title,
    appDescription: APP_DESC,
    iconUri: iconUri,
    sourceUrl: sourceUrl,
    rootRequired: true,
    ipkUrl: ipkUrl,
    ipkSize: info.size,
    ipkHash: {
      sha256: info.sha256
    }
  };

  const appsIndex = {
    paging: {
      page: 1,
      count: 1,
      maxPage: 1,
      itemsTotal: 1,
      prevUrl: null,
      nextUrl: null
    },
    packages: [
      {
        id: appInfo.id,
        title: appInfo.title,
        iconUri: iconUri,
        manifestUrl: manifestUrl,
        manifest: manifest,
        pool: 'main',
        category: 'multimedia',
        requirements: {
          webosRelease: '>=10.0'
        },
        shortDescription: SHORT_DESC
      }
    ]
  };

  return { manifestName, manifest, appsIndex };
}

function writeJson(filePath, obj) {
  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  fs.writeFileSync(filePath, JSON.stringify(obj, null, 2) + '\n', 'utf8');
}

function main(argv) {
  const opts = parseArgs(argv);
  const appInfo = JSON.parse(fs.readFileSync(path.join(ROOT, 'app', 'appinfo.json'), 'utf8'));
  const repo = validateRepoSlug(opts.repo);
  const tag = opts.tag || ('v' + appInfo.version);

  if (opts.writeRootRepoJson) {
    const rootDoc = buildRootRepoJson(appInfo, repo.slug, opts.branch);
    writeJson(path.resolve(opts.writeRootRepoJson), rootDoc);
    console.log('Wrote root repo.json:', opts.writeRootRepoJson);
  }

  if (opts.writeListingYml) {
    const ymlPath = path.resolve(opts.writeListingYml);
    fs.mkdirSync(path.dirname(ymlPath), { recursive: true });
    fs.writeFileSync(ymlPath, buildListingYaml(repo.slug, opts.branch), 'utf8');
    console.log('Wrote Homebrew listing YAML:', opts.writeListingYml);
  }

  if (!opts.ipk) {
    if (!opts.writeRootRepoJson && !opts.writeListingYml) {
      throw new Error('Provide --ipk <path.ipk> (or --write-root-repo-json / --write-listing-yml)');
    }
    return;
  }

  const ipkPath = path.resolve(opts.ipk);
  if (!fs.existsSync(ipkPath)) {
    throw new Error('IPK file not found: ' + ipkPath);
  }

  const { manifestName, manifest, appsIndex } = buildReleaseCatalog(appInfo, ipkPath, repo.slug, tag);
  const outDir = path.resolve(opts.outDir);

  writeJson(path.join(outDir, manifestName), manifest);
  writeJson(path.join(outDir, 'apps.json'), appsIndex);
  writeJson(path.join(outDir, 'repo.json'), appsIndex);
  console.log('Wrote catalog files to:', outDir);

  if (opts.pagesDir) {
    const pagesDir = path.resolve(opts.pagesDir);
    const apiDir = path.join(pagesDir, 'api');
    const appApiDir = path.join(apiDir, 'apps', appInfo.id);
    fs.mkdirSync(path.join(appApiDir, 'releases'), { recursive: true });

    const pagesAppsIndex = JSON.parse(JSON.stringify(appsIndex));
    pagesAppsIndex.packages[0].fullDescriptionUrl =
      'apps/' + appInfo.id + '/full_description.html';

    writeJson(path.join(apiDir, 'apps.json'), pagesAppsIndex);
    writeJson(path.join(appApiDir, 'releases', 'latest.json'), manifest);
    fs.writeFileSync(
      path.join(appApiDir, 'full_description.html'),
      buildFullDescriptionHtml(repo.slug),
      'utf8'
    );
    writeJson(path.join(pagesDir, 'apps.json'), appsIndex);
    writeJson(path.join(pagesDir, 'repo.json'), appsIndex);
    fs.copyFileSync(path.join(ROOT, 'app', 'icon.png'), path.join(pagesDir, 'icon.png'));
    fs.writeFileSync(path.join(pagesDir, '.nojekyll'), '', 'utf8');
    fs.writeFileSync(
      path.join(pagesDir, 'index.html'),
      buildPagesIndexHtml(repo.owner, repo.name),
      'utf8'
    );
    console.log('Wrote GitHub Pages Homebrew repo to:', pagesDir);
  }
}

if (require.main === module) {
  try {
    main(process.argv.slice(2));
  } catch (err) {
    console.error('ERROR:', err.message);
    process.exit(1);
  }
}

module.exports = {
  buildReleaseCatalog,
  buildRootRepoJson,
  buildListingYaml,
  buildFullDescriptionHtml,
  buildPagesIndexHtml,
  validateRepoSlug,
  APP_DESC,
  SHORT_DESC
};
