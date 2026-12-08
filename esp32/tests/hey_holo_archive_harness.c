// SPDX-License-Identifier: Apache-2.0
#define _DEFAULT_SOURCE
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "ww_mn_archive.c"

static const esp_vfs_t *mounted;
static bool fail_register;
int esp_vfs_register(const char *base, const esp_vfs_t *ops, void *ctx) {
    assert(!mounted && !ctx && !strcmp(base,WW_MN_VFS_ROOT));
    if (fail_register) return -1;
    mounted=ops;return ESP_OK;
}
int esp_vfs_unregister(const char *base) {
    assert(mounted && !strcmp(base,WW_MN_VFS_ROOT));mounted=NULL;return ESP_OK;
}
int psa_hash_setup(psa_hash_operation_t *op,int alg) {assert(alg==1);*op=0;return 0;}
int psa_hash_update(psa_hash_operation_t *op,const uint8_t *p,size_t n) {
    assert(n<=1024);
    for (size_t i=0;i<n;i++) if (p[i]!=((*op+i)%251)) return -1;
    *op+=n;return 0;
}
int psa_hash_finish(psa_hash_operation_t *op,uint8_t *out,size_t cap,size_t *len) {
    assert(*op==WW_MN_ARCHIVE_BYTES && cap==32);memset(out,7,32);*len=32;return 0;
}
static void write_fixture(const char *name, int length) {
    FILE *f=fopen(name,"wb");assert(f);
    for (int i=0;i<length;++i)assert(fputc(i%251,f)!=EOF);
    assert(fclose(f)==0);
}
int main(int argc,char **argv) {
    assert(argc==3);
    const char *archive=argv[1], *renamed=argv[2];
    uint8_t hash[32];memset(hash,7,sizeof(hash));
    write_fixture(archive,WW_MN_ARCHIVE_BYTES);
    hash[0]^=1;assert(!ww_mn_archive_open(archive,hash) && !mounted);hash[0]^=1;
    fail_register=true;assert(!ww_mn_archive_open(archive,hash));fail_register=false;
    assert(ww_mn_archive_open(archive,hash) && mounted);
    assert(!ww_mn_archive_open(archive,hash));
    assert(rename(archive,renamed)==0);
    write_fixture(archive,20); /* the open snapshot is still the verified file */
    assert(file_open(NULL,"/unknown",O_RDONLY,0)==-1 && errno==ENOENT);
    assert(file_open(NULL,files[0].path,O_RDWR,0)==-1 && errno==EROFS);
    for (size_t i=0;i<3;i++) {
        int fd=file_open(NULL,files[i].path,O_RDONLY,0);assert(fd>=0);
        int other=file_open(NULL,files[i].path,O_RDONLY,0);assert(other>=0 && other!=fd);
        struct stat st;assert(file_fstat(NULL,fd,&st)==0 && st.st_size==files[i].size && S_ISREG(st.st_mode));
        uint8_t dst[16];assert(file_read(NULL,fd,dst,16)==16);
        for (int j=0;j<16;j++)assert(dst[j]==(files[i].start+j)%251);
        assert(file_seek(NULL,fd,-3,SEEK_END)==files[i].size-3);
        assert(file_read(NULL,fd,dst,16)==3);
        for (int j=0;j<3;j++)assert(dst[j]==(files[i].start+files[i].size-3+j)%251);
        assert(file_read(NULL,fd,dst,16)==0);
        assert(file_seek(NULL,fd,-1,SEEK_SET)==-1 && errno==EINVAL);
        assert(file_seek(NULL,fd,1,SEEK_END)==-1 && errno==EINVAL);
        assert(file_seek(NULL,other,0,SEEK_CUR)==0);
        assert(file_close(NULL,other)==0 && file_close(NULL,fd)==0);
        assert(file_read(NULL,fd,dst,1)==-1 && errno==EBADF);
    }
    int handles[8];for(int i=0;i<8;i++){handles[i]=file_open(NULL,files[1].path,O_RDONLY,0);assert(handles[i]>=0);}
    assert(file_open(NULL,files[2].path,O_RDONLY,0)==-1 && errno==EMFILE);
    for(int i=0;i<8;i++)assert(file_close(NULL,handles[i])==0);
    ww_mn_archive_close();assert(!mounted);ww_mn_archive_close();
    assert(!ww_mn_archive_open(archive,hash));
    write_fixture(archive,WW_MN_ARCHIVE_BYTES+1);assert(!ww_mn_archive_open(archive,hash));
    return 0;
}
