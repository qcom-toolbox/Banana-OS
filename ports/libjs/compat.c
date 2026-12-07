/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
/* GNU libstdc++'s large-file entry points use the SDK's 64-bit offsets. */
int fseeko64(FILE* file,off_t offset,int whence){return fseeko(file,offset,whence);}
off_t ftello64(FILE* file){return ftello(file);}

/* Positioned vector I/O, which Rust's std links for its file API. The engine
 * opens no files, so these only have to be correct, not fast. */
ssize_t preadv(int fd,const struct iovec* iov,int count,off_t offset){
    ssize_t total=0;
    for(int i=0;i<count;i++){
        ssize_t n=pread(fd,iov[i].iov_base,iov[i].iov_len,offset+total);
        if(n<0)return total?total:-1;
        total+=n;
        if((size_t)n<iov[i].iov_len)break;
    }
    return total;
}
ssize_t pwritev(int fd,const struct iovec* iov,int count,off_t offset){
    ssize_t total=0;
    for(int i=0;i<count;i++){
        ssize_t n=pwrite(fd,iov[i].iov_base,iov[i].iov_len,offset+total);
        if(n<0)return total?total:-1;
        total+=n;
        if((size_t)n<iov[i].iov_len)break;
    }
    return total;
}
/* std::io::copy tries splice first and falls back to read/write on ENOSYS. */
ssize_t splice(int in,off_t* in_offset,int out,off_t* out_offset,size_t length,unsigned flags){
    (void)in;(void)in_offset;(void)out;(void)out_offset;(void)length;(void)flags;
    errno=ENOSYS;return -1;
}
