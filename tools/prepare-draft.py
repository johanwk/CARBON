#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a local review archive only. Never tag, install, upload or flash."""
import hashlib
from html.parser import HTMLParser
import json
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
from urllib.parse import unquote
import zipfile

root = Path(__file__).resolve().parents[1]
patch = Path(sys.argv[1]).expanduser().resolve(strict=True)
if patch.name != 'carbon1.vcv':
    sys.exit('Supply the reviewed carbon1.vcv example')
name = 'CARBON-1.40-RC1-DRAFT'
work = Path(tempfile.mkdtemp(prefix=name+'-')).resolve()
print('Review directory:', work, flush=True)
out = work/name
out.mkdir()

def run(*cmd, cwd=root):
    return sp.check_output(cmd, cwd=cwd, text=True).strip()

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

# Tracked source and vendor notices; only named additions from the working tree.
paths = run('git','ls-files','--','src','Drivers','Middlewares','tests',
            'tools/remote_lcd','tools/carbon-backup','carbon','tools/screenshots','docs/screenshots').splitlines()
paths += '''COPYING LICENSING.org README.md BUILDING.org makegen-run-release.sh
makegen.exclude build-release.sh CLOCK-HELP.org SCENE-GATES.org ARP-CHORD.org
UNDO.org HUMANIZE.org RELEASE-CHECKLIST.org RELEASE-NOTES.org KNOWN-ISSUES.org
VIRTUAL-CV.org RELEASE-NOTES-1.40.org carbon-fw-2026-johanw.org
tools/carbon-backup/README.md tools/virtual_cv.py tools/prepare-draft.py
src/virtual_cv.h tests/virtual_cv_test.c.in docs/screenshots/card-chordcircle.svg
docs/screenshots/card-cvscope.svg'''.split()
paths += ['docs/screenshots/fixtures/'+stem+'-lcda.png' for stem in
          '29-chord-dial-cv 30-chord-dial-midi 32-step-edit-chord-dial 33-chord-dial-prb 35-cv-scope 36-step-edit-cv-scope 37-arp-overview'.split()]
paths += ['tools/carbon-cv/'+p for p in '''README.org core/receiver.hpp rack/Carbon.cpp
rack/Makefile rack/plugin.json tests/test.cpp tests/compare.py tests/run.sh
tests/rack.cpp tests/rack.sh'''.split()]
for rel in sorted(set(paths)):
    src = root/rel
    if src.is_symlink() or not src.is_file():
        sys.exit(f'Unexpected source: {rel}')
    (out/rel).parent.mkdir(exist_ok=True,parents=True)
    shutil.copy2(src,out/rel)

# Build only in disposable copies. Catch accidental firmware identity changes.
config = (out/'src/config.h').read_text()
if '#define CARBON_VERSION_MINOR 40' not in config or '"jwk-rc1"' not in config:
    sys.exit('Update draft identity before packaging')
with tempfile.TemporaryDirectory(dir=work) as tmp:
    tree = Path(tmp)/'source'
    shutil.copytree(out,tree)
    run('bash','makegen-run-release.sh',cwd=tree)
    run('make','-j6',cwd=tree)
    symbols=run('arm-none-eabi-nm','main',cwd=tree)
    for symbol in ['gfx_remlcd_get_byte','usbd_midi_virtual_cv']:
        if symbol not in symbols: sys.exit('Missing '+symbol)
    (out/'firmware').mkdir()
    shutil.copyfile(tree/'main.bin',out/'firmware/main.bin')
    run('bash','tests/run-host-tests.sh',cwd=tree)
    run('sh','tools/carbon-cv/tests/run.sh',cwd=tree)
    run(str(Path.home()/'.cargo/bin/cargo'),'test','--locked','--offline','--manifest-path','tools/carbon-backup/Cargo.toml',cwd=tree)
    run('sh','tools/carbon-cv/tests/rack.sh',cwd=tree)
    dist=tree/'tools/carbon-cv/rack/dist'
    run('codesign','--verify',str(dist/'CarbonVirtualCV/plugin.dylib'))
    plugin=dist/'CarbonVirtualCV-2.0.0-mac-arm64.vcvplugin'
    run('zstd','-qt',str(plugin))
    (out/'VCV-Rack').mkdir()
    shutil.copyfile(plugin,out/'VCV-Rack'/plugin.name)

sample=out/'VCV-Rack/carbon1.vcv'
shutil.copyfile(patch,sample)
data=sp.check_output(['zstd','-dc',sample])
import io, tarfile
with tarfile.open(fileobj=io.BytesIO(data)) as tar:
    if [p.name.lstrip('./') for p in tar if p.isfile()] != ['patch.json']:
        sys.exit('Review additional patch assets')
    song=json.load(tar.extractfile(next(p for p in tar if p.isfile())))
if {m['plugin'] for m in song['modules']} != {'Fundamental','CarbonVirtualCV','Core','NegativeDamage'}:
    sys.exit('Review changed patch dependencies')

class Links(HTMLParser):
    def handle_starttag(self, tag, attrs):
        for key, val in attrs:
            if key in ('src','href') and val and ':' not in val and not val.startswith('#'):
                dest=(doc.parent/unquote(val.split('#')[0])).resolve()
                if out not in dest.parents or not dest.is_file():
                    sys.exit('Broken local link: '+val)

for rel in ['carbon-fw-2026-johanw.org','tools/carbon-cv/README.org','RELEASE-NOTES-1.40.org']:
    doc=out/rel
    run('emacs','-Q','--batch',rel,'--eval',"(require 'ox-html)",'--eval',
        '(let ((org-export-use-babel nil) (org-html-postamble nil) (org-html-link-org-files-as-html nil) (org-export-with-author nil)) (org-html-export-to-html))',cwd=out)
    Links().feed(doc.with_suffix('.html').read_text())

(out/'START-HERE.txt').write_text('''CARBON community 1.40 RC1 — PRIVATE REVIEW DRAFT
Firmware identity: 1.40-jwk-rc1. This snapshot is for review only.
Do not publish or install as a versioned release. Back up songs before testing.

Changes: RELEASE-NOTES-1.40.html (older notes/checklists are historical)
Illustrated guide: carbon-fw-2026-johanw.html — keep its folders together.
Firmware: firmware/main.bin; safety and recovery: README.md; build: BUILDING.org
Rebuild from this directory: bash makegen-run-release.sh && make -j6
Rack: tools/carbon-cv/README.html; binary and patch: VCV-Rack/
Select your own audio interface; the patch was saved with a ZOOM U-44.
LCD: tools/remote_lcd/README.md; use this directory as the source root.
Source and notices: src/, Drivers/, Middlewares/, tools/, COPYING, LICENSING.org.
Verify from this directory: shasum -a 256 -c SHA256SUMS

Working-tree snapshot based on '''+run('git','rev-parse','HEAD')+'\n'+run('arm-none-eabi-gcc','--version').splitlines()[0]+'\n'+run('/usr/bin/clang++','--version').splitlines()[0]+'\n')
files=sorted(p for p in out.rglob('*') if p.is_file())
manifest=out/'SHA256SUMS'
manifest.write_text(''.join(f'{digest(p)}  {p.relative_to(out)}\n' for p in files))
archive=work/(name+'.zip')
with zipfile.ZipFile(archive,'x',zipfile.ZIP_DEFLATED) as z:
    for p in files+[manifest]: z.write(p,p.relative_to(work))
with zipfile.ZipFile(archive) as z:
    if z.testzip(): sys.exit('Archive integrity failure')
    for p in files+[manifest]:
        if z.read(str(p.relative_to(work))) != p.read_bytes(): sys.exit(str(p))
archive.with_suffix('.zip.sha256').write_text(f'{digest(archive)}  {archive.name}\n')
print(archive, len(files), 'payload files verified')
