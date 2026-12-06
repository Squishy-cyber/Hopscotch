#ifndef BS_GLES1_TEXTURE_PAK_H
#define BS_GLES1_TEXTURE_PAK_H
/* Disposable on-disk cache. Lossless relative to the renderer's RGBA4444
 * conversion: a tile is indexed only when all its colors fit in 256 entries. */
#include <sys/stat.h>
#include <stdio.h>
#include <stdbool.h>
#include <unistd.h>
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include "sha1.h"

typedef struct {uint32_t offset,length,hash;} TilePakEntry;
typedef struct {
    uint32_t magic,version,width,height,tw,th,columns,rows,count,indexHash,headerHash,byteOrder,pageId,reserved;
    uint64_t identity;
} TilePakHeader;
typedef struct {uint16_t palette[256];uint8_t indices[128*128];} TilePakIndexed;
typedef char TilePakLayoutCheck[sizeof(TilePakHeader)==64 && sizeof(TilePakEntry)==12 && sizeof(TilePakIndexed)==16896?1:-1];
static char* tilePakDirectory;
static uint64_t tilePakIdentity;
static TilePakIndexed tilePakScratch;
static int tilePakLock=-1;
static bool tilePakUseIndex;
static struct {bool valid;uint64_t identity,used;uint32_t page,offset,hash,length;uint16_t pixels[128*128];TilePakIndexed encoded;bool indexed;} tilePakRecent[4];
static bool tilePakReadIndexed;
static uint64_t tilePakRecentClock;
typedef struct {uint32_t magic,version,indexed,reserved;uint64_t pathHash;uint8_t digest[20];uint32_t checksum;} TilePakOwner;

static uint32_t tilePakHash(const void* data,size_t length) {
    const uint8_t* p=data;uint32_t h=2166136261u;
    while(length--)h=(h^*p++)*16777619u;return h;
}
static uint64_t tilePakHash64(uint64_t h,const void* data,size_t length) {
    const uint8_t* p=data;while(length--)h=(h^*p++)*1099511628211ull;return h;
}
static uint32_t tilePakHeaderHash(TilePakHeader h) {
    h.headerHash=0;return tilePakHash(&h,sizeof(h));
}
static void tilePakReset(void) {
    memset(tilePakRecent,0,sizeof(tilePakRecent));tilePakRecentClock=0;tilePakReadIndexed=false;
    if(tilePakLock>=0)close(tilePakLock);tilePakLock=-1;
    free(tilePakDirectory);tilePakDirectory=NULL;tilePakIdentity=0;
}
static bool tilePakClearOwned(bool tempsOnly) {
    DIR* dir=opendir(tilePakDirectory);if(!dir)return false;
    bool ok=true;struct dirent* entry;
    while((entry=readdir(dir))) {
        if(strncmp(entry->d_name,"lftex-",6))continue;
        if(tempsOnly && !strstr(entry->d_name,".tmp-"))continue;
        size_t n=strlen(tilePakDirectory)+strlen(entry->d_name)+2;char* path=malloc(n);
        if(!path){ok=false;break;}
        snprintf(path,n,"%s/%s",tilePakDirectory,entry->d_name);
        struct stat s;
        if(lstat(path,&s)==0 && (S_ISREG(s.st_mode)||S_ISLNK(s.st_mode)) && unlink(path)!=0)ok=false;
        free(path);
    }
    closedir(dir);return ok;
}
static void tilePakInit(const char* source) {
    tilePakReset();const char* enabled=getenv("BUTTERSCOTCH_TEXTURE_PAK");
    if(!enabled || !*enabled || !strcmp(enabled,"0"))return;
    struct stat s;if(stat(source,&s)!=0 || !S_ISREG(s.st_mode))return;
    char* absolute=realpath(source,NULL);const char* path=absolute?absolute:source;
    uint64_t pathHash=tilePakHash64(14695981039346656037ull,path,strlen(path));
    FILE* input=fopen(source,"rb");
    uint8_t digest[20];bool hashed=false;
    if(input) {
        SHA1_CTX ctx;SHA1Init(&ctx);uint8_t buffer[65536];size_t n;
        fprintf(stderr,"CACHE: checking game content hash\n");
        while((n=fread(buffer,1,sizeof(buffer),input)))SHA1Update(&ctx,buffer,(uint32_t)n);
        hashed=!ferror(input);fclose(input);SHA1Final(digest,&ctx);
    }
    free(absolute);
    if(!hashed)return;
    const char* mode=getenv("BUTTERSCOTCH_TEXTURE_PAK_INDEXED");
    tilePakUseIndex=mode && *mode && strcmp(mode,"0");
    const char* root=getenv("BUTTERSCOTCH_TEXTURE_PAK_DIR");
    if(!root || !*root)root="/roms/butterscotch/texturecache";
    tilePakDirectory=strdup(root);if(!tilePakDirectory)return;
    size_t len=strlen(tilePakDirectory);while(len>1 && tilePakDirectory[len-1]=='/')tilePakDirectory[--len]=0;
    struct stat directory;
    if(len<2 || (mkdir(tilePakDirectory,0700)!=0 && errno!=EEXIST) ||
        lstat(tilePakDirectory,&directory)!=0 || !S_ISDIR(directory.st_mode))goto failed;
    size_t length=len+64;char* ownerPath=malloc(length);char* tempPath=malloc(length);
    if(!ownerPath || !tempPath){free(ownerPath);free(tempPath);goto failed;}
    snprintf(ownerPath,length,"%s/lftex.lock",tilePakDirectory);
    tilePakLock=open(ownerPath,O_RDWR|O_CREAT|O_NOFOLLOW,0600);
    if(tilePakLock<0 || flock(tilePakLock,LOCK_EX|LOCK_NB)!=0){free(ownerPath);free(tempPath);goto failed;}
    TilePakOwner owner={.magic=0x574f544c,.version=1,.indexed=tilePakUseIndex,.pathHash=pathHash};
    memcpy(owner.digest,digest,sizeof(digest));owner.checksum=tilePakHash(&owner,offsetof(TilePakOwner,checksum));
    snprintf(ownerPath,length,"%s/lftex-owner",tilePakDirectory);
    TilePakOwner previous;FILE* f=fopen(ownerPath,"rb");
    bool same=f && fread(&previous,1,sizeof(previous),f)==sizeof(previous) && !memcmp(&previous,&owner,sizeof(owner));
    if(f)fclose(f);
    if(!same) {
        if(!tilePakClearOwned(false)){free(ownerPath);free(tempPath);goto failed;}
        snprintf(tempPath,length,"%s/lftex-owner.tmp-XXXXXX",tilePakDirectory);
        int fd=mkstemp(tempPath);f=fd<0?NULL:fdopen(fd,"wb");bool written=false;
        if(f) {written=fwrite(&owner,1,sizeof(owner),f)==sizeof(owner);if(fclose(f)!=0)written=false;}
        else if(fd>=0)close(fd);
        if(!written || rename(tempPath,ownerPath)!=0) {
            if(fd>=0)unlink(tempPath);free(ownerPath);free(tempPath);goto failed;
        }
        fprintf(stderr,"CACHE: game identity changed; cleared previous texture cache\n");
    } else tilePakClearOwned(true); // Remove abandoned atomic-write files under the exclusive lock.
    free(ownerPath);free(tempPath);
    tilePakIdentity=tilePakHash64(pathHash,digest,sizeof(digest));
    fprintf(stderr,"CACHE: texture pak directory=%s storage=%s\n",tilePakDirectory,tilePakUseIndex?"exact-indexed-or-16bpp":"GPU-ready-16bpp");
    return;
failed:
    logWarn("CACHE: texture pak directory unavailable or busy; using temporary backing\n");tilePakReset();
}
static char* tilePakPath(uint32_t page) {
    if(!tilePakDirectory)return NULL;
    size_t n=strlen(tilePakDirectory)+64;char* path=malloc(n);
    if(path)snprintf(path,n,"%s/lftex-%016llx-%08x.pak",tilePakDirectory,(unsigned long long)tilePakIdentity,page);
    return path;
}
static FILE* tilePakOpen(uint32_t page,TilePakHeader* h,TilePakEntry** entries) {
    *entries=NULL;char* path=tilePakPath(page);if(!path)return NULL;
    FILE* f=fopen(path,"rb");free(path);if(!f)return NULL;
    TilePakEntry* index=NULL;
    if(fread(h,1,sizeof(*h),f)!=sizeof(*h) || h->magic!=0x4b50544c || h->version!=1 ||
        h->byteOrder!=0x01020304 || h->pageId!=page || h->reserved!=0 || h->identity!=tilePakIdentity || h->headerHash!=tilePakHeaderHash(*h) ||
        !h->width || !h->height || h->width>16384 || h->height>16384)goto bad;
    uint32_t tw=1,th=1;while(tw<h->width)tw*=2;while(th<h->height)th*=2;
    if(h->tw!=tw || h->th!=th || h->columns!=(tw+125)/126 || h->rows!=(th+125)/126 ||
        h->count!=h->columns*h->rows)goto bad;
    size_t bytes=(size_t)h->count*sizeof(*index);index=malloc(bytes);if(!index)goto bad;
    if(fread(index,1,bytes,f)!=bytes || tilePakHash(index,bytes)!=h->indexHash || fseek(f,0,SEEK_END)!=0)goto bad;
    long size=ftell(f);if(size<0)goto bad;
    for(uint32_t i=0;i<h->count;++i)
        if((index[i].length!=32768 && index[i].length!=sizeof(TilePakIndexed)) ||
            index[i].offset<sizeof(*h)+bytes || (uint64_t)index[i].offset+index[i].length>(uint64_t)size)goto bad;
    *entries=index;return f;
bad:
    free(index);fclose(f);return NULL;
}
static bool tilePakRead(FILE* f,uint32_t page,const TilePakEntry* entry,uint16_t pixels[128*128],bool* cached) {
    *cached=false;tilePakReadIndexed=false;unsigned oldest=0;
    if(entry->length!=32768 && entry->length!=sizeof(TilePakIndexed))return false;
    for(unsigned i=0;i<4;++i) {
        if(tilePakRecent[i].valid && tilePakRecent[i].identity==tilePakIdentity && tilePakRecent[i].page==page &&
            tilePakRecent[i].offset==entry->offset && tilePakRecent[i].hash==entry->hash && tilePakRecent[i].length==entry->length) {
            if(tilePakRecent[i].indexed){tilePakScratch=tilePakRecent[i].encoded;tilePakReadIndexed=true;}
            memcpy(pixels,tilePakRecent[i].pixels,32768);tilePakRecent[i].used=++tilePakRecentClock;*cached=true;return true;
        }
        if(tilePakRecent[i].used<tilePakRecent[oldest].used)oldest=i;
    }
    void* output=entry->length==32768?(void*)pixels:(void*)&tilePakScratch;
    if(fseek(f,(long)entry->offset,SEEK_SET)!=0 || fread(output,1,entry->length,f)!=entry->length ||
        tilePakHash(output,entry->length)!=entry->hash)return false;
    tilePakReadIndexed=entry->length==sizeof(TilePakIndexed);
    if(tilePakReadIndexed)for(int i=0;i<128*128;++i)pixels[i]=tilePakScratch.palette[tilePakScratch.indices[i]];
    tilePakRecent[oldest].indexed=tilePakReadIndexed;
    if(tilePakReadIndexed)tilePakRecent[oldest].encoded=tilePakScratch;
    tilePakRecent[oldest].valid=true;tilePakRecent[oldest].identity=tilePakIdentity;tilePakRecent[oldest].page=page;
    tilePakRecent[oldest].offset=entry->offset;tilePakRecent[oldest].hash=entry->hash;tilePakRecent[oldest].length=entry->length;
    tilePakRecent[oldest].used=++tilePakRecentClock;memcpy(tilePakRecent[oldest].pixels,pixels,32768);
    return true;
}
static size_t tilePakEncode(const uint16_t pixels[128*128],uint16_t* lookup) {
    memset(lookup,255,65536*sizeof(*lookup));unsigned colors=0;
    memset(tilePakScratch.palette,0,sizeof(tilePakScratch.palette));
    for(int i=0;i<128*128;++i) {
        uint16_t color=pixels[i],index=lookup[color];
        if(index==UINT16_MAX) {
            if(colors==256)return 32768;
            index=(uint16_t)colors++;lookup[color]=index;tilePakScratch.palette[index]=color;
        }
        tilePakScratch.indices[i]=(uint8_t)index;
    }
    return sizeof(TilePakIndexed);
}
static bool tilePakWrite(uint32_t page,FILE* raw,long offset,int width,int height,int tw,int th) {
    char* target=tilePakPath(page);if(!target)return false;
    size_t n=strlen(target)+16;char* temp=malloc(n);FILE* f=NULL;TilePakEntry* entries=NULL;uint16_t* lookup=NULL;
    bool ok=false;int fd=-1;
    if(!temp)goto done;
    snprintf(temp,n,"%s.tmp-XXXXXX",target);fd=mkstemp(temp);if(fd<0)goto done;
    f=fdopen(fd,"w+b");if(!f){close(fd);goto done;}
    TilePakHeader h={.magic=0x4b50544c,.version=1,.width=(uint32_t)width,.height=(uint32_t)height,
        .tw=(uint32_t)tw,.th=(uint32_t)th,.columns=(uint32_t)(tw+125)/126,.rows=(uint32_t)(th+125)/126,
        .byteOrder=0x01020304,.pageId=page,.identity=tilePakIdentity};
    h.count=h.columns*h.rows;
    entries=calloc(h.count,sizeof(*entries));if(tilePakUseIndex)lookup=malloc(65536*sizeof(*lookup));
    if(!entries || (tilePakUseIndex && !lookup) || fseek(f,(long)(sizeof(h)+h.count*sizeof(*entries)),SEEK_SET)!=0)goto done;
    uint16_t pixels[128*128];
    for(uint32_t i=0;i<h.count;++i) {
        if(fseek(raw,offset+(long)i*32768,SEEK_SET)!=0 || fread(pixels,1,sizeof(pixels),raw)!=sizeof(pixels))goto done;
        size_t length=tilePakUseIndex?tilePakEncode(pixels,lookup):32768;
        const void* data=length==32768?(const void*)pixels:(const void*)&tilePakScratch;
        long pos=ftell(f);if(pos<0 || (uint64_t)pos+length>UINT32_MAX)goto done;
        entries[i]=(TilePakEntry){(uint32_t)pos,(uint32_t)length,tilePakHash(data,length)};
        if(fwrite(data,1,length,f)!=length)goto done;
    }
    h.indexHash=tilePakHash(entries,h.count*sizeof(*entries));h.headerHash=tilePakHeaderHash(h);
    if(fseek(f,0,SEEK_SET)!=0 || fwrite(&h,1,sizeof(h),f)!=sizeof(h) ||
        fwrite(entries,sizeof(*entries),h.count,f)!=h.count || fflush(f)!=0)goto done;
    if(fclose(f)!=0){f=NULL;goto done;}f=NULL;
    if(rename(temp,target)==0)ok=true;
done:
    if(f)fclose(f);if(!ok && temp && fd>=0)unlink(temp);
    free(lookup);free(entries);free(temp);free(target);return ok;
}
#endif
