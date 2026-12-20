#!/usr/bin/env python3
"""Stage a fresh, CPU-only sherpa SDK from already downloaded upstream inputs.
Never executes archive contents, downloads a model, or changes an existing SDK.
"""
import argparse,hashlib,json,os,tarfile,tempfile
from pathlib import Path,PurePosixPath
ROOT=Path(__file__).resolve().parent
def sha(f):
    h=hashlib.sha256()
    with open(f,'rb') as stream:
        for chunk in iter(lambda:stream.read(1024*1024),b''):h.update(chunk)
    return h.hexdigest()
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--platform',choices=('linux','windows'),required=True)
    for k in ('archive','header','output'):p.add_argument('--'+k,type=Path,required=True)
    a=p.parse_args();spec=json.loads((ROOT/'parakeet-runtime.json').read_text())
    archive=spec['archives'][a.platform]
    if a.output.exists() or a.output.is_symlink():p.error('choose a new SDK output directory')
    if sha(a.header)!=spec['header'] or sha(a.archive)!=archive['sha256']:p.error('upstream input digest did not match')
    files=dict(spec[a.platform])
    if a.platform=='windows':files['sherpa-onnx-c-api.lib']=spec['windows_import_lib']
    a.output.parent.mkdir(exist_ok=True,parents=True)
    with tempfile.TemporaryDirectory(dir=a.output.parent) as tmp:
        stage=Path(tmp)/'sdk';(stage/'lib').mkdir(parents=True)
        dst=stage/'include/sherpa-onnx/c-api/c-api.h';dst.parent.mkdir(parents=True);dst.write_bytes(a.header.read_bytes())
        seen=set()
        with tarfile.open(a.archive,mode='r:bz2') as t:
            for m in t:
                parts=PurePosixPath(m.name).parts
                if len(parts)!=3 or parts[-2]!='lib' or parts[-1] not in files:continue
                name=parts[-1]
                if not m.isfile() or name in seen or m.size<=0 or m.size>100_000_000:p.error('unexpected archive member '+name)
                source=t.extractfile(m);data=source.read(m.size+1)
                if len(data)!=m.size or hashlib.sha256(data).hexdigest()!=files[name]:p.error('runtime digest did not match: '+name)
                (stage/'lib'/name).write_bytes(data);seen.add(name)
        if seen!=set(files):p.error('some required libraries are missing')
        stage.rename(a.output)
    print(f'{a.platform}: verified {len(files)} SDK libraries and the pinned header; no model included.')
if __name__=='__main__':main()
