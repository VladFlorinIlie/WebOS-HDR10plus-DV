'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const url = require('node:url');
const { execFileSync } = require('node:child_process');

const ROOT = path.resolve(__dirname, '..');
const GEN_SCRIPT = path.join(ROOT, 'packaging', 'homebrew', 'generate-catalog.js');
const appInfo = JSON.parse(fs.readFileSync(path.join(ROOT, 'app', 'appinfo.json'), 'utf8'));

// Mirrors Glasshouse server/lib/repo.js parsePackage() + checkCatalog() validation rules.
const GLASSHOUSE_NAME_RE = /^[A-Za-z0-9][A-Za-z0-9._+-]{0,127}$/;

function parseGlasshousePackage(item, pageBase, externalManifest) {
  assert.ok(item && typeof item === 'object');
  const m = externalManifest !== undefined ? externalManifest : item.manifest;
  assert.ok(m && typeof m === 'object', 'manifest object required');
  const id = item.id || m.id || '';
  const version = m.version || '';
  const ipk = m.ipkUrl || '';
  const hash = (m.ipkHash && m.ipkHash.sha256 || '').toLowerCase();
  assert.match(id, GLASSHOUSE_NAME_RE, 'id must satisfy Glasshouse NAME_RE');
  assert.ok(version.length > 0, 'version required');
  assert.ok(ipk.length > 0, 'ipkUrl required');
  assert.match(hash, /^[0-9a-f]{64}$/, '64-char hex sha256 required');
  const base = externalManifest === undefined
    ? url.resolve(pageBase, item.manifestUrl || '')
    : pageBase;
  const resolvedIpkUrl = url.resolve(base, ipk);
  assert.match(resolvedIpkUrl, /^https:\/\//i, 'resolved ipkUrl must be https');
  const icon = item.iconUri || m.iconUri || '';
  assert.match(icon, /^https:\/\//i, 'iconUri must be https');
  const size = typeof m.ipkSize === 'number' && m.ipkSize > 0 ? m.ipkSize : null;
  assert.ok(size && size > 0, 'positive numeric ipkSize required');
  assert.equal(m.rootRequired, true, 'rootRequired must be true');
  assert.match(m.sourceUrl, /^https:\/\/github\.com\/[^/]+\/[^/]+$/);
  return { id, version, ipkUrl: resolvedIpkUrl, sha256: hash, size, iconUri: icon };
}

test('generate-catalog.js produces valid Glasshouse & Homebrew Channel catalog + gh-pages site', () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'hdr10plus-cat-'));
  try {
    const fakeIpk = path.join(tmp, `io.github.hdr10plusdv_${appInfo.version}_all.ipk`);
    const payload = Buffer.from('!<arch>\ndebian-binary   dummy-ipk-payload-for-catalog-test\n');
    fs.writeFileSync(fakeIpk, payload);
    const expectedSha = crypto.createHash('sha256').update(payload).digest('hex');

    const outDir = path.join(tmp, 'dist');
    const pagesDir = path.join(tmp, 'pages');
    const rootRepoJson = path.join(tmp, 'repo.json');
    const listingYml = path.join(tmp, 'listing.yml');

    execFileSync(process.execPath, [
      GEN_SCRIPT,
      '--repo', 'exampleuser/webos-hdr10plus-dv',
      '--ipk', fakeIpk,
      '--tag', `v${appInfo.version}`,
      '--out-dir', outDir,
      '--pages-dir', pagesDir,
      '--write-root-repo-json', rootRepoJson,
      '--write-listing-yml', listingYml
    ], { stdio: 'pipe' });

    // 1. Standalone manifest.json
    const manifestPath = path.join(outDir, 'io.github.hdr10plusdv.manifest.json');
    const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
    assert.equal(manifest.id, 'io.github.hdr10plusdv');
    assert.equal(manifest.version, appInfo.version);
    assert.equal(manifest.type, 'web');
    assert.equal(manifest.rootRequired, true);
    assert.equal(manifest.ipkSize, payload.length);
    assert.equal(manifest.ipkHash.sha256, expectedSha);
    assert.equal(
      manifest.ipkUrl,
      `https://github.com/exampleuser/webos-hdr10plus-dv/releases/download/v${appInfo.version}/io.github.hdr10plusdv_${appInfo.version}_all.ipk`
    );

    // 2. Release apps.json & repo.json (inline manifest)
    const appsDoc = JSON.parse(fs.readFileSync(path.join(outDir, 'apps.json'), 'utf8'));
    const repoDoc = JSON.parse(fs.readFileSync(path.join(outDir, 'repo.json'), 'utf8'));
    assert.deepEqual(appsDoc, repoDoc);
    assert.equal(appsDoc.paging.page, 1);
    assert.equal(appsDoc.paging.maxPage, 1);
    assert.equal(appsDoc.paging.count, 1);
    assert.equal(appsDoc.paging.itemsTotal, 1);
    assert.equal(appsDoc.packages.length, 1);
    assert.ok(appsDoc.packages[0].shortDescription.length <= 80);

    const parsedInline = parseGlasshousePackage(
      appsDoc.packages[0],
      'https://github.com/exampleuser/webos-hdr10plus-dv/releases/latest/download/apps.json'
    );
    assert.equal(parsedInline.sha256, expectedSha);
    assert.equal(parsedInline.size, payload.length);

    // 3. Root repo.json (bare GitHub URL shortcut in Glasshouse: fetches external manifestUrl)
    const rootDoc = JSON.parse(fs.readFileSync(rootRepoJson, 'utf8'));
    assert.ok(Array.isArray(rootDoc.packages));
    assert.equal(rootDoc.packages.length, 1);
    assert.equal(rootDoc.packages[0].manifest, undefined);
    assert.equal(
      rootDoc.packages[0].manifestUrl,
      'https://github.com/exampleuser/webos-hdr10plus-dv/releases/latest/download/io.github.hdr10plusdv.manifest.json'
    );
    const parsedExternal = parseGlasshousePackage(
      rootDoc.packages[0],
      rootDoc.packages[0].manifestUrl,
      manifest
    );
    assert.equal(parsedExternal.sha256, expectedSha);

    // 4. Static GitHub Pages Homebrew repo
    const pagesApps = JSON.parse(fs.readFileSync(path.join(pagesDir, 'api', 'apps.json'), 'utf8'));
    assert.equal(
      pagesApps.packages[0].fullDescriptionUrl,
      'apps/io.github.hdr10plusdv/full_description.html'
    );
    assert.ok(fs.existsSync(path.join(pagesDir, 'api', 'apps', 'io.github.hdr10plusdv', 'full_description.html')));
    assert.ok(fs.existsSync(path.join(pagesDir, 'api', 'apps', 'io.github.hdr10plusdv', 'releases', 'latest.json')));
    assert.ok(fs.existsSync(path.join(pagesDir, '.nojekyll')));
    assert.ok(fs.existsSync(path.join(pagesDir, 'icon.png')));
    assert.ok(fs.existsSync(path.join(pagesDir, 'index.html')));

    const parsedPages = parseGlasshousePackage(
      pagesApps.packages[0],
      'https://exampleuser.github.io/webos-hdr10plus-dv/api/apps.json'
    );
    assert.equal(parsedPages.sha256, expectedSha);

    // 5. webosbrew/apps-repo YAML listing
    const yml = fs.readFileSync(listingYml, 'utf8');
    assert.match(yml, /^title: HDR10\+ to DV$/m);
    assert.match(yml, /^manifestUrl: https:\/\/github\.com\/exampleuser\/webos-hdr10plus-dv\/releases\/latest\/download\/io\.github\.hdr10plusdv\.manifest\.json$/m);
    assert.match(yml, /^category: multimedia$/m);
    assert.match(yml, /^pool: main$/m);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test('generate-catalog.js rejects malformed --repo slugs', () => {
  assert.throws(() => {
    execFileSync(process.execPath, [
      GEN_SCRIPT,
      '--repo', 'not-a-valid-slug',
      '--write-root-repo-json', '/tmp/should-not-write.json'
    ], { stdio: 'pipe' });
  });
});
