#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Assemble the SDK archives, retain licenses and build the BPKs."""
from pathlib import Path
import json,os,re,shutil,subprocess
here=Path(__file__).resolve().parent;root=here.parent.parent
out=Path(os.environ.get('LIBJS_OUT',str(here/'build/banana')))
src=Path(os.environ.get('LIBJS_SRC',str(here/'src')))
manifest=json.loads((here/'sources.json').read_text())
source=Path(os.environ.get('LADYBIRD_SOURCE',str(src/manifest['ladybird']['directory'])))
crate=here/'rust';cargo_target=Path(os.environ.get('LIBJS_RUST_TARGET',str(out/'rust')))
base=['gcc','-O2','-fPIC','-ffunction-sections','-fdata-sections','-mno-red-zone',
      '-fno-stack-protector','-nostdinc','-I'+str(root/'sdk/include'),
      '-I'+str(root/'ports/llvm/include'),'-isystem',
      subprocess.check_output(['gcc','-print-file-name=include'],text=True).strip()]
for c,name in [(root/'ports/llvm/compat.c','locale-compat'),(here/'compat.c','compat'),
               (root/'sdk/rust/banana_rt.c','banana-rt')]:
    subprocess.run([*base,'-c',str(c),'-o',str(out/(name+'.o'))],check=True)
# Keep GNU locale ABI support private and weak; actual SDK functions win.
subprocess.run(['objcopy','--weaken',str(out/'locale-compat.o')],check=True)
# The Rust standard library was built with unwind tables; with panic=abort the
# unwinder is never entered. GCC's real unwinder (libgcc_eh) wins over the stubs.
subprocess.run(['objcopy','--weaken',str(out/'banana-rt.o')],check=True)
objects=[Path(p) for p in json.loads((out/'objects.json').read_text())]+sorted((out/'deps').glob('*.o'))
objects += [out/'locale-compat.o',out/'compat.o',out/'banana-rt.o']
if len(objects)<100:raise SystemExit('missing compiled SDK objects')
archive=out/'libjs-prototype.a';archive.unlink(missing_ok=True)
subprocess.run(['ar','rcs',str(archive),*[str(p) for p in objects]],check=True)
# The Rust half: one static library holding the runtime crates and one std.
rust=cargo_target/'x86_64-unknown-linux-musl/release/libbanana_libjs.a'
if not rust.is_file():raise SystemExit('missing Rust runtime '+str(rust))
shutil.copy2(rust,out/'libjs-rust.a')
parts=['Banana OS LibJS - source revisions\n'+(here/'sources.json').read_text()]
def notice(path,title=None):
    parts.append('\n===== '+(title or str(path.relative_to(root) if path.is_relative_to(root) else path.name))+' =====\n'+path.read_text(errors='replace'))
notice(root/'LICENSE');notice(source/'LICENSE','Ladybird LICENSE')
# Retain individual notices, including compiled-but-unlinked libraries.
seen=set()
for base_dir in [source/'AK',source/'Libraries']:
    for path in sorted(base_dir.rglob('*')):
        if path.suffix not in ['.h','.cpp','.c','.inc','.rs'] or not path.is_file():continue
        text=path.read_text(errors='replace');m=re.match(r'(/\*.*?\*/|(//[^\n]*\n)+)',text,re.S)
        if m and ('Copyright' in m[0] or 'SPDX-License' in m[0]) and m[0] not in seen:
            seen.add(m[0]);parts.append(m[0])
for entry,name in [('icu','LICENSE'),('simdutf','LICENSE-MIT'),('fast_float','LICENSE-MIT'),
                   ('zmij','LICENSE'),('llvm-libc','libc/LICENSE.TXT')]:
    path=src/manifest[entry]['directory']/name
    notice(path,entry+' '+manifest[entry]['revision']+' '+name)
notice(Path('/usr/share/doc/libstdc++-14-dev/copyright'),'libstdc++ copyright')
# Every crate the Rust half links, with its own license files.
env=dict(os.environ);env['PATH']=str(Path.home()/'.cargo/bin')+':'+env['PATH']
meta=json.loads(subprocess.check_output(['cargo','metadata','--format-version','1','--offline',
    '--filter-platform','x86_64-unknown-linux-musl','--manifest-path',str(crate/'Cargo.toml')],env=env))
packages={p['id']:p for p in meta['packages']}
nodes={n['id']:n for n in meta['resolve']['nodes']}
linked=set();stack=[meta['resolve']['root']]
while stack:
    current=stack.pop()
    if current in linked:continue
    linked.add(current)
    for dep in nodes[current]['deps']:
        if any(k['kind'] is None for k in dep['dep_kinds']):stack.append(dep['pkg'])
for pid in sorted(linked,key=lambda p:(packages[p]['name'],packages[p]['version'])):
    p=packages[pid]
    if not p['source']:continue
    folder=Path(p['manifest_path']).parent
    files=sorted(f for f in folder.iterdir() if re.match(r'(LICEN[CS]E|COPYING|NOTICE)',f.name,re.I) and f.is_file())
    parts.append('\n===== crate '+p['name']+' '+p['version']+' ('+str(p['license'])+') =====')
    for f in files:parts.append('--- '+f.name+' ---\n'+f.read_text(errors='replace'))
    if not files:parts.append('License: '+str(p['license'])+' (no license file in the crate)')
(out/'THIRD_PARTY_NOTICES.txt').write_text('\n'.join(parts))
print('crates linked:',sum(1 for p in linked if packages[p]['source']),flush=True)
subprocess.run(['make','-C',str(root/'apps/libjsprobe'),'-j'+os.environ.get('JOBS','2')],check=True)
subprocess.run(['make','-C',str(root/'apps/libjsworker'),'-j'+os.environ.get('JOBS','2')],check=True)
for app in ['libjsprobe','libjsworker']:
    elf=root/'apps'/app/'build/app-x86_64'
    dynamic=subprocess.check_output(['readelf','-d',str(elf)],text=True)
    if '(NEEDED)' in dynamic:raise SystemExit('host shared library dependency in '+app)
    program=subprocess.check_output(['readelf','-l',str(elf)],text=True)
    if 'INTERP' in program:raise SystemExit('host interpreter in '+app)
    package=root/'apps'/app/(app+'-x86_64.bpk')
    subprocess.run(['python3',str(root/'sdk/tools/bpkg'),'check',str(package)],check=True)
    for path in [elf,package,package.with_suffix('.bpk.z')]:
        print(app+'/'+path.name+': '+str(path.stat().st_size)+' bytes')
