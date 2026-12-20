#!/usr/bin/env python3
"""Verify the shipped speech payload using only pinned hashes and tracked license text. No app launch."""
import argparse
import hashlib
import json
import stat
import sys
from pathlib import Path
RELEASE=Path(__file__).resolve().parent
def digest(path):
    h=hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda:f.read(1024*1024),b''):
            h.update(chunk)
    return h.hexdigest()

def kind(p):
    try: st=p.lstat()
    except OSError: return 'missing'
    if stat.S_ISLNK(st.st_mode) or getattr(st,'st_file_attributes',0)&getattr(stat,'FILE_ATTRIBUTE_REPARSE_POINT',0):return 'link'
    if stat.S_ISREG(st.st_mode):return 'file'
    if stat.S_ISDIR(st.st_mode):return 'directory'
    return 'other'

def regular(prefix,rel):
    path=prefix
    for part in Path(rel).parts[:-1]:
        path=path/part
        if kind(path)!='directory':return False
    return kind(prefix/rel)=='file'

def verify(prefix,layout,spec,licenses,module=None):
    if layout not in ('linux-stage','appimage','windows'):raise ValueError('unknown layout')
    if kind(prefix)!='directory':return ['installation prefix is missing or redirected']
    win=layout=='windows'
    voice = Path('voice' if win else 'bin/voice')
    runtime = voice/spec['runtimeDir']
    notices = Path('licenses/voice' if win else 'share/doc/ForeverTAS/licenses/voice')
    expected = spec['windows' if win else 'linux']
    errs = []
    allowed = {runtime/name for name in expected}
    # The bundled voice module (voice-module.json): exactly the pinned file, or none.
    if module is None: module = json.loads((RELEASE/'voice-module.json').read_text())
    bundled = voice/'module'/'forevertas-voice.wasm'
    if module.get('version'):
        allowed.add(bundled)
        if not regular(prefix,bundled) or digest(prefix/bundled)!=module['sha256']:
            errs.append('missing or changed bundled voice module: '+str(bundled))
    pk=json.loads((RELEASE/'parakeet-runtime.json').read_text())
    pkfiles=pk['windows' if win else 'linux']
    helper='forevertas-parakeet-worker.exe' if win else 'forevertas-parakeet-worker'
    helper_rel=voice/'parakeet'/helper
    allowed.add(helper_rel)
    if not regular(prefix,helper_rel):
        errs.append('missing private Parakeet worker: '+str(helper_rel))
    else:
        with (prefix/helper_rel).open('rb') as binary: magic=binary.read(4)
        if not (magic[:2]==b'MZ' if win else magic==b'\x7fELF'):
            errs.append('wrong native Parakeet worker format')
    pk_allowed=set()
    for name,want in pkfiles.items():
        rel=voice/'parakeet'/name;allowed.add(rel);pk_allowed.add(rel)
        if not regular(prefix,rel) or digest(prefix/rel)!=want:
            errs.append('missing or changed Parakeet runtime: '+name)
    pknotices=notices.parent/'parakeet'
    for name,want in pk['licenses'].items():
        if not regular(prefix,pknotices/name) or digest(prefix/pknotices/name)!=want:
            errs.append('missing or changed Parakeet notice: '+name)
    parents = {p for f in allowed for p in f.parents}
    for name,want in expected.items():
        rel = runtime/name
        if not regular(prefix,rel) or digest(prefix/rel)!=want:
            errs.append('missing or changed speech engine: '+name)
    if kind(prefix/voice) != 'directory':
        errs.append('missing or redirected voice directory')
    else:
        stack=[voice]
        while stack:
            rel=stack.pop()
            for item in (prefix/rel).iterdir():
                child=rel/item.name; k=kind(item)
                if child in allowed and k=='file': continue
                if child in parents and k=='directory': stack.append(child); continue
                errs.append('unexpected file, directory or link in speech payload: '+str(child))
    # No model weights, legacy speech engine, or duplicate speech DLL/SO
    # anywhere else in the shipped prefix, including a stale old install tree.
    legacy = {'libvosk.dll','libvosk.so','libvosk.lib','final.mdl','hclrg.fst','gr.fst',
              'libmoonshine.so','moonshine.dll','onnxruntime.dll'}
    for folder in (prefix/'share/forevertas/voice', prefix/'lib/voice'):
        if kind(folder)!='missing': errs.append('unexpected legacy speech tree: '+str(folder.relative_to(prefix)))
    known = {x.lower() for system in ('linux','windows') for x in spec[system]}
    for f in prefix.rglob('*'):
        n = f.name.lower()
        rel=f.relative_to(prefix)
        if rel in pk_allowed:continue # checked regular, exact upstream digest above
        if n in {name.lower() for system in ('linux','windows') for name in pk[system]} or n in {'encoder.int8.onnx','decoder.int8.onnx','joiner.int8.onnx','model.safetensors'}:
            errs.append('duplicate CPU runtime or packaged model weights: '+str(rel))
        if n.startswith('vosk-model-') or n.startswith('libonnxruntime') or n in legacy or n.endswith('.ort') or (
                n in known and f.relative_to(prefix) not in allowed):
            errs.append('speech weights, legacy engine or duplicate runtime outside allowlist: '+str(f.relative_to(prefix)))
    for name,want in spec['licenses'].items():
        if not regular(prefix,notices/name) or digest(prefix/notices/name)!=want or not regular(licenses,name) or digest(licenses/name)!=want:
            errs.append('missing or changed notice: '+name)
    if kind(prefix/notices)=='directory':
        extra={p.name for p in (prefix/notices).iterdir()}-set(spec['licenses'])
        if extra: errs.append('unexpected speech notices: '+', '.join(sorted(extra)))
    return errs

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('layout',choices=('linux-stage','appimage','windows'))
    parser.add_argument('prefix',type=Path)
    a=parser.parse_args()
    errors=verify(a.prefix,a.layout,json.loads((RELEASE/'voice.json').read_text()),RELEASE.parent/'licenses/voice')
    for err in errors:print(err,file=sys.stderr)
    if errors:return 1
    print(f'{a.layout}: pinned speech engine + full notice contents verified; no packaged model')
    return 0
if __name__=='__main__':sys.exit(main())
