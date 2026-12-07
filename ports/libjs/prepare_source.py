#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetch pinned source archives and publish only verified, complete trees."""
from pathlib import Path
import hashlib,json,os,shutil,tarfile,tempfile,urllib.request
here=Path(__file__).resolve().parent
sources=json.loads((here/'sources.json').read_text())
cache=here/'src';cache.mkdir(exist_ok=True)
reuse=Path(os.environ.get('LIBJS_DOWNLOAD_CACHE',str(cache)))
def digest(path):
    with path.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
PATCH_LEVEL='2'
def patch(path,old,new,what,count=1):
    text=path.read_text()
    if text.count(old)!=count:raise RuntimeError(what+' patch no longer applies')
    path.write_text(text.replace(old,new))
for name,entry in sources.items():
    archive=cache/entry['archive']
    if not archive.exists():
        with tempfile.NamedTemporaryFile(dir=cache,delete=False) as f:
            temporary=Path(f.name)
            try:
                if (reuse/entry['archive']).is_file():
                    with (reuse/entry['archive']).open('rb') as source:shutil.copyfileobj(source,f)
                else:
                    req=urllib.request.Request(entry['url'],headers={'User-Agent':'BananaOS-LibJS'})
                    with urllib.request.urlopen(req,timeout=600) as source:shutil.copyfileobj(source,f)
                f.flush()
                if digest(temporary)!=entry['sha256']:raise RuntimeError('source checksum mismatch: '+name)
                os.replace(temporary,archive)
            finally:
                temporary.unlink(missing_ok=True)
    if digest(archive)!=entry['sha256']:raise RuntimeError('source checksum mismatch: '+name)
    target=cache/entry['directory']
    marker=target/'.banana-source-sha256'
    # (the patch level makes a tree patched by an older version of this script be replaced)
    stamp=entry['sha256']+(' patches '+PATCH_LEVEL if name=='ladybird' else '')
    if target.exists():
        if not marker.exists():raise RuntimeError('unverified existing source directory: '+str(target))
        if marker.read_text().strip()==stamp:continue
        # An older pin that this script published itself (for example ICU 76.1).
        shutil.rmtree(target)
    with tempfile.TemporaryDirectory(dir=cache) as temporary:
        with tarfile.open(archive) as tar:
            if 'members' in entry:
                # Only a subtree is used (llvm-libc out of llvm-project).
                tar.extractall(temporary,members=[m for m in tar if m.name.startswith(entry['members'])],filter='data')
            else:
                tar.extractall(temporary,filter='data')
        tree=Path(temporary)/entry['directory']
        if not tree.is_dir():raise RuntimeError('missing archive root: '+name)
        (tree/'.banana-source-sha256').write_text(stamp+'\n')
        if name=='ladybird':
            # SDK pthread_getattr_np already returns the actual usable stack.
            old='#if defined(AK_OS_LINUX) && !defined(AK_OS_ANDROID) && !defined(AK_LIBC_GLIBC)\n'
            patch(tree/'AK/StackInfo.cpp',old,old[:-1]+' && !defined(__BANANA_OS__)\n','StackInfo')
            # The SDK allocator serves AK containers and the GC; mimalloc is not ported.
            old='#if __has_feature(address_sanitizer) || defined(__SANITIZE_ADDRESS__) || defined(HAS_THREAD_SANITIZER)\n'
            patch(tree/'AK/kmalloc.cpp',old,old[:-1]+' || defined(__BANANA_OS__)\n','kmalloc')
            old='#if !__has_feature(address_sanitizer) && !defined(__SANITIZE_ADDRESS__) && !defined(HAS_THREAD_SANITIZER)\n'
            patch(tree/'Libraries/LibCore/StatsLog.cpp',old,old[:-1]+' && !defined(__BANANA_OS__)\n','StatsLog',2)
            # The sandboxed web worker has no event loop (it may not create the wake pipe), so the GC timers stay
            # off: the sweep finishes in step with allocation, and collections run at their byte thresholds.
            heap=tree/'Libraries/LibGC/Heap.cpp'
            off='#ifdef __BANANA_OS__\n    return;\n#endif\n'
            for fn in ('void Heap::schedule_collection_that_moves_cells()','void Heap::start_incremental_sweep_timer()',
                       'void Heap::start_idle_gc_timer()','void Heap::schedule_release_of_abandoned_object_graph_memory()',
                       'void Heap::schedule_release_of_allocator_memory()'):
                patch(heap,fn+'\n{\n',fn+'\n{\n'+off,'GC timer '+fn)
            old='    limit_gc_bytes_threshold_for_abandoned_object_graph();\n\n    if (m_abandoned_object_graph_state == AbandonedObjectGraphState::WaitingToCollect)\n        return;\n'
            patch(heap,old,old.replace('\n\n','\n'+off+'\n',1),'GC abandoned graph')
        os.replace(tree,target)
    print('verified source:',name,entry['revision'],flush=True)
