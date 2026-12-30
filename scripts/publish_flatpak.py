#!/usr/bin/env python3
"""Publish an accepted CI artifact, without rebuilding or replacing a published release."""
import argparse
import base64
import configparser
import ctypes
import ctypes.util
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'packaging/flatpak'))
from bundle_metadata import bundle_metadata_and_size
REPO = 'NextKde/NkMail'
APP = 'org.nextkde.NkMail'
ARCHES = ('x86_64', 'aarch64')


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def api(path):
    return json.loads(run('gh', 'api', f'repos/{REPO}/{path}'))


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def check_bundle_identity(path, arch, expected):
    flatpak = ctypes.CDLL(ctypes.util.find_library('flatpak'))
    gio = ctypes.CDLL(ctypes.util.find_library('gio-2.0'))
    objects = ctypes.CDLL(ctypes.util.find_library('gobject-2.0'))
    gio.g_file_new_for_path.argtypes = [ctypes.c_char_p]
    gio.g_file_new_for_path.restype = ctypes.c_void_p
    flatpak.flatpak_bundle_ref_new.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    flatpak.flatpak_bundle_ref_new.restype = ctypes.c_void_p
    objects.g_object_unref.argtypes = [ctypes.c_void_p]
    file = gio.g_file_new_for_path(os.fsencode(path))
    bundle = flatpak.flatpak_bundle_ref_new(file, None)
    try:
        if not bundle:
            raise ValueError('Invalid Flatpak bundle')
        for name, wanted in {'flatpak_ref_get_name': APP if expected else APP + '.Sources',
                             'flatpak_ref_get_arch': arch,
                             'flatpak_ref_get_branch': 'stable',
                             **({'flatpak_ref_get_commit': expected['commit']} if expected else {}),
                             'flatpak_bundle_ref_get_origin': None,
                             'flatpak_bundle_ref_get_runtime_repo_url': None}.items():
            function = getattr(flatpak, name)
            function.argtypes = [ctypes.c_void_p]
            function.restype = ctypes.c_char_p
            value = function(bundle)
            if (value.decode() if value else None) != wanted:
                raise ValueError(f'Unexpected bundle property: {name}')
    finally:
        if bundle:
            objects.g_object_unref(bundle)
        if file:
            objects.g_object_unref(file)


def check_tag(tag, revision):
    matches = [item for item in api(f'git/matching-refs/tags/{tag}')
               if item['ref'] == 'refs/tags/' + tag]
    if not matches:
        return
    if len(matches) != 1:
        raise ValueError('Ambiguous existing tag')
    obj = matches[0]['object']
    for _ in range(8):
        if not re.fullmatch('[0-9a-f]{40}', obj['sha']):
            raise ValueError('Invalid tag object')
        if obj['type'] == 'commit':
            if obj['sha'] != revision:
                raise ValueError('Existing tag points to different source; never move it')
            return
        if obj['type'] != 'tag':
            raise ValueError('Tag does not resolve to a commit')
        obj = api(f"git/tags/{obj['sha']}")['object']
    raise ValueError('Tag nesting exceeds verification limit')


def validate_candidate(src, arch, revision, version):
    asset = f'{APP}-{version}-{arch}.flatpak'
    sources = f'{APP}.Sources-{version}-{arch}.flatpak'
    names = {asset, sources, 'flatpak-release.json', f'nkmail-{version}.tar.gz',
             f'{APP}.build-manifest.json', f'{APP}.build-environment.json',
             'inbox.png', 'compose.png', 'account.png'}
    if ({p.name for p in src.iterdir()} != names
            or any(p.is_symlink() or not p.is_file() or not p.stat().st_size for p in src.iterdir())):
        raise ValueError('Unexpected or missing artifact files')
    plan = json.loads((src / 'flatpak-release.json').read_text())
    if (plan['schemaVersion'] != 2 or plan['appId'] != APP or plan['revision'] != revision
            or plan['version'] != version or set(plan['bundles']) != {arch}):
        raise ValueError('Unexpected release identity')
    entry = plan['bundles'][arch]
    if (entry['asset'] != asset or entry['ref'] != f'app/{APP}/{arch}/stable'
            or not re.fullmatch('[a-f0-9]{64}', entry['commit'])):
        raise ValueError('Unexpected application asset/ref')
    bundle = src / asset
    if digest(bundle) != entry['sha256'] or bundle.stat().st_size != entry['size']:
        raise ValueError('Application bundle digest/size mismatch')
    metadata, size = bundle_metadata_and_size(bundle)
    if (metadata != base64.b64decode(entry['metadata'], validate=True)
            or hashlib.sha256(metadata).hexdigest() != entry['metadataSha256']
            or size != entry['installedSize'] or not 0 < size <= 2**31):
        raise ValueError('Application metadata/installed size mismatch')
    config = configparser.ConfigParser(interpolation=None)
    config.read_string(metadata.decode())
    runtime = f'org.kde.Platform/{arch}/6.11'
    if (config['Application']['name'] != APP or config['Application']['runtime'] != runtime
            or entry['runtime'] != {'ref': 'runtime/' + runtime}
            or entry['requiredExtensions'] != []
            or any(section.startswith('Extension ') and not config.getboolean(section, 'autodelete', fallback=False)
                   for section in config.sections())
            or config['Session Bus Policy']['org.NextKde.NkMail'] != 'own'):
        raise ValueError('Unexpected runtime or single-instance ownership')
    check_bundle_identity(bundle, arch, entry)
    check_bundle_identity(src / sources, arch, None)
    manifest = json.loads((src / f'{APP}.build-manifest.json').read_text())
    expected = json.loads(run('git', 'show', f'{revision}:packaging/flatpak/{APP}.json'))
    expected['modules'][-1]['sources'] = [
        {'type': 'git', 'url': f'https://github.com/{REPO}.git', 'commit': revision}]
    if manifest != expected:
        raise ValueError('Expected the reviewed official source')
    pins = json.loads((src / f'{APP}.build-environment.json').read_text())
    for role in ('runtime', 'sdk', 'base'):
        if (pins[role]['ref'] != f'{manifest[role]}/{arch}/6.11'
                or not re.fullmatch('[a-f0-9]{64}', pins[role]['commit'])):
            raise ValueError('Build dependency mismatch')
    return names, entry


def assemble(inputs, work, revision):
    cmake = run('git', 'show', f'{revision}:CMakeLists.txt')
    version = re.search(r'project\(NkMail VERSION ([0-9.]+) ', cmake)[1]
    if not re.fullmatch(r'(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)', version):
        raise ValueError('Invalid source version')
    work.mkdir(parents=True, exist_ok=False)
    plan = {'schemaVersion': 2, 'appId': APP, 'version': version, 'revision': revision, 'bundles': {}}
    for arch in ARCHES:
        src = inputs / f'nkmail-flatpak-{arch}'
        names, entry = validate_candidate(src, arch, revision, version)
        plan['bundles'][arch] = entry
        for name in sorted(names - {'flatpak-release.json'}):
            source, dest = src / name, work / name
            if dest.exists():
                if name in (f'nkmail-{version}.tar.gz', f'{APP}.build-manifest.json'):
                    if digest(source) != digest(dest):
                        raise ValueError('Common source assets differ between native builds')
                    continue
                dest = dest.with_name(f'{dest.stem}-{arch}{dest.suffix}')
            if dest.exists():
                raise ValueError('Duplicate release asset')
            shutil.copyfile(source, dest)
    (work / 'flatpak-release.json').write_text(json.dumps(plan, indent=2) + '\n')
    files = {p.name for p in work.iterdir()}
    (work / 'SHA256SUMS').write_text(''.join(f'{digest(work / name)}  {name}\n' for name in sorted(files)))
    return version, files | {'SHA256SUMS'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run-id', required=True, type=int)
    args = parser.parse_args()
    if args.run_id <= 0 or os.environ.get('GITHUB_REPOSITORY') != REPO:
        raise ValueError('Use the official repository and a positive run ID')
    build = api(f'actions/runs/{args.run_id}')
    revision = build['head_sha']
    if (build['path'] != '.github/workflows/flatpak.yml'
            or build['head_repository']['full_name'] != REPO
            or build['event'] not in ('pull_request', 'workflow_dispatch')
            or build['conclusion'] != 'success'
            or not re.fullmatch('[0-9a-f]{40}', revision)):
        raise ValueError('A successful Flatpak workflow is required')
    subprocess.run(['git', 'merge-base', '--is-ancestor', revision, 'HEAD'], cwd=ROOT, check=True)
    if os.environ.get('GITHUB_EVENT_NAME') == 'push':
        if (run('git', 'rev-parse', 'HEAD^2') != revision
                or run('git', 'rev-parse', 'HEAD^{tree}') != run('git', 'rev-parse', revision + '^{tree}')):
            raise ValueError('The merge must contain exactly the accepted package source')
    gates = api(f'actions/runs?head_sha={revision}&per_page=100')['workflow_runs']
    if not any(item['path'] == '.github/workflows/ci.yml' and item['conclusion'] == 'success' for item in gates):
        raise ValueError('The release-gate workflow must have succeeded on the artifact source')
    inputs = ROOT / 'tmp' / f'publish-flatpak-{args.run_id}'
    inputs.mkdir(parents=True, exist_ok=False)
    for arch in ARCHES:
        name = f'nkmail-flatpak-{arch}'
        run('gh', 'run', 'download', str(args.run_id), '--repo', REPO,
            '--name', name, '--dir', str(inputs / name))
    work = inputs / 'release'
    version, files = assemble(inputs, work, revision)
    tag = f'v{version}'
    check_tag(tag, revision)
    releases = json.loads(run('gh', 'api', '--paginate', '--slurp', f'repos/{REPO}/releases?per_page=100'))
    matches = [release for page in releases for release in page if release['tag_name'] == tag]
    if len(matches) > 1:
        raise ValueError('Ambiguous release tag')
    if matches:
        release = matches[0]
        if not release['draft'] or release['target_commitish'] != revision or release['prerelease']:
            raise ValueError('Never overwrite a published release or a different draft source')
    else:
        notes = work / 'release-notes.txt'
        notes.write_text(f'NkMail {version}, Linux x86_64 and aarch64 Flatpaks. Shared KDE runtime 6.11.\n\n'
                         f'Validated source: {revision}. Build and lifecycle acceptance: '
                         f'https://github.com/{REPO}/actions/runs/{args.run_id}\n\n'
                         'Includes the schema-2 release plan and matching sources. Synthetic offline '
                         'previews, single-instance activation, reinstall and data-preserving uninstall passed. '
                         'Application-password login; Google OAuth is not configured. Catalog signing is separate.\n')
        run('gh', 'release', 'create', tag, '--repo', REPO, '--target', revision, '--draft',
            '--title', f'NkMail {version} — Flatpak', '--notes-file', str(notes))
        release = next(item for item in api('releases') if item['tag_name'] == tag)
    existing = {item['name']: item for item in release['assets']}
    if set(existing) - files:
        raise ValueError('Draft contains unexpected assets')
    for name in sorted(files):
        path = work / name
        if name in existing:
            item = existing[name]
            if item['state'] != 'uploaded' or item['size'] != path.stat().st_size or item.get('digest') != 'sha256:' + digest(path):
                raise ValueError(f'Draft asset differs or is incomplete: {name}')
        else:
            run('gh', 'release', 'upload', tag, str(path), '--repo', REPO)
        print(f'Verified release asset: {name}', flush=True)
    uploaded = api(f"releases/{release['id']}")
    if (not uploaded['draft'] or uploaded['target_commitish'] != revision
            or len(uploaded['assets']) != len(files)):
        raise ValueError('Draft changed while uploading')
    for item in uploaded['assets']:
        path = work / item['name']
        if item['state'] != 'uploaded' or item['size'] != path.stat().st_size or item.get('digest') != 'sha256:' + digest(path):
            raise ValueError('Uploaded release asset verification failed')
    check_tag(tag, revision)
    if os.environ.get('GITHUB_EVENT_NAME') == 'push' and api('git/ref/heads/main')['object']['sha'] != run('git', 'rev-parse', 'HEAD'):
        raise ValueError('Main advanced during publication')
    run('gh', 'release', 'edit', tag, '--repo', REPO, '--draft=false', '--latest')
    print(f'Published https://github.com/{REPO}/releases/tag/{tag}')


if __name__ == '__main__':
    main()
