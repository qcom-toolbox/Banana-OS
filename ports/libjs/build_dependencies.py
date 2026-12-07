#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build ICU, simdutf and zmij against SDK headers."""
from pathlib import Path
import concurrent.futures,hashlib,json,os,subprocess,sys
here=Path(__file__).resolve().parent;root=here.parent.parent
out=Path(os.environ.get('LIBJS_OUT',str(here/'build/banana')));src=Path(os.environ.get('LIBJS_SRC',str(here/'src')))
(out/'deps').mkdir(parents=True,exist_ok=True)
manifest=json.loads((here/'sources.json').read_text())
simdutf=src/manifest['simdutf']['directory'];zmij=src/manifest['zmij']['directory']
icu_version=manifest['icu']['revision'].split('.')[0]
version=subprocess.check_output(['g++','-dumpversion'],text=True).strip().split('.')[0]
triple=subprocess.check_output(['g++','-dumpmachine'],text=True).strip()
cxx=['-nostdinc','-nostdinc++']
for directory in ['/usr/include/c++/'+version,'/usr/include/'+triple+'/c++/'+version,
                  str(root/'sdk/include'),str(root/'ports/llvm/include'),
                  subprocess.check_output(['gcc','-print-file-name=include'],text=True).strip()]:
    cxx+=['-isystem',directory]
cxx+=['-I'+str(out/'include'),'-include',str(here/'include/libjs_compat.h'),'-std=c++20']
base=['-O2','-fPIC','-ffunction-sections','-fdata-sections','-fno-exceptions',
      '-mno-red-zone','-fno-stack-protector','-march=x86-64','-mtune=generic',
      '-mtls-dialect=gnu','-D__BANANA_OS__']
icu=src/'icu/source'
groups={}
for part in ['common','i18n']:
    extra=['-I'+str(icu/'common'),'-I'+str(icu/'i18n'),'-DU_STATIC_IMPLEMENTATION',
           '-DUCONFIG_NO_FILE_IO=1','-DU_ENABLE_DYLOAD=0','-DU_HAVE_MMAP=0',
           '-DU_COMMON_IMPLEMENTATION' if part=='common' else '-DU_I18N_IMPLEMENTATION']
    groups['icu'+part]=[(p,['g++',*cxx,*base,*extra]) for p in sorted((icu/part).glob('*.cpp'))]
groups['simdutf']=[(simdutf/'src/simdutf.cpp',
    ['g++',*cxx,*base,'-I'+str(simdutf/'include'),'-I'+str(simdutf/'src')])]
groups['zmij']=[(zmij/'zmij.cc',['g++',*cxx,*base,'-I'+str(zmij)])]
# Cache keys include declaration headers and compiler identity, not just sources.
header_hash=hashlib.sha256(subprocess.check_output(['g++','--version']))
for base_dir in [root/'sdk/include',root/'ports/llvm/include',here/'include',
                 icu/'common',icu/'i18n',simdutf/'include',simdutf/'src',zmij]:
    for path in sorted(base_dir.rglob('*')):
        if path.is_file() and path.suffix in ['.h','.inc']:
            header_hash.update(str(path).encode());header_hash.update(path.read_bytes())
header_stamp=header_hash.hexdigest()
wanted=sys.argv[1:] or list(groups)
jobs=[(group,p,flags) for group in wanted for p,flags in groups[group]]
def build(job):
    group,p,flags=job
    target=out/'deps'/(group+'_'+p.stem+'.o')
    cmd=[*flags,'-c',str(p),'-o',str(target)]
    sig=hashlib.sha256((json.dumps(cmd)+header_stamp+p.read_text()).encode()).hexdigest()
    stamp=target.with_suffix('.signature')
    if target.exists() and stamp.exists() and stamp.read_text()==sig:return group,target,0,''
    result=subprocess.run(cmd,capture_output=True,text=True)
    (out/'deps'/(group+'_'+p.stem+'.log')).write_text(result.stderr)
    if not result.returncode:stamp.write_text(sig)
    return group,target,result.returncode,result.stderr
objects={g:[] for g in wanted};failed=[]
with concurrent.futures.ThreadPoolExecutor(int(os.environ.get('JOBS','2'))) as pool:
    for n,(group,target,rc,err) in enumerate(pool.map(build,jobs),1):
        if rc:
            failed.append(str(target))
            print('FAILED',target.name,err[-2500:],flush=True)
        else:objects[group].append(str(target))
        if not n%25:print('dependencies',n,'/',len(jobs),flush=True)
if failed:raise SystemExit(str(len(failed))+' dependency failures')
for group,files in objects.items():
    archive=out/'deps'/('lib'+group+'.a');archive.unlink(missing_ok=True)
    subprocess.run(['ar','rcs',str(archive),*files],check=True)
if 'icucommon' in wanted:
    assembly=out/'deps/icudata.S';symbol='icudt'+icu_version+'_dat'
    assembly.write_text('.section .rodata\n.balign 16\n.globl '+symbol+'\n.type '+symbol+',@object\n'+symbol+':\n.incbin "'+
        str(icu/'data/in'/('icudt'+icu_version+'l.dat'))+'"\n.size '+symbol+',.-'+symbol+'\n.section .note.GNU-stack,"",@progbits\n')
    subprocess.run(['gcc','-c',str(assembly),'-o',str(out/'deps/icudata.o')],check=True)
print('SDK dependencies built:',', '.join(wanted),flush=True)
