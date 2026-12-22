/*
 * Restore native directory ownership for existing Android package data roots.
 * Run as QNX root before Android init, while no Android app can change data.
 * libbionic's own mapping functions supply the native UID/GID and reverse
 * mapping. Only directories owned by QNX root or android_root are eligible.
 * No file contents, databases, modes, or package identities are changed.
 */
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <expat.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROOT "/var/bb10rt/data/data"
#define REGISTRY "/var/bb10rt/data/system/packages.xml"

typedef unsigned (*map_fn)(unsigned);
typedef struct {
    char name[256];
    unsigned uid;
    int shared;
} Package;
typedef struct {
    XML_Parser parser;
    Package *packages;
    size_t count;
    unsigned *shared;
    size_t shared_count;
    int depth, invalid;
} Registry;

static const char *attr(const char **atts, const char *key) {
    for (; *atts; atts += 2)
        if (!strcmp(atts[0], key)) return atts[1];
    return NULL;
}
static int number(const char *s, unsigned *n) {
    if (!s || !*s) return 0;
    for (const char *c=s; *c; ++c) if (*c<'0'||*c>'9') return 0;
    errno=0;
    unsigned long v=strtoul(s,NULL,10);
    if(errno || v>(unsigned)-1) return 0;
    *n=(unsigned)v;
    return 1;
}
static int package_name(const char *s) {
    if(!s || !*s || strlen(s)>=sizeof(((Package *)0)->name) ||
       s[0]=='.' || s[strlen(s)-1]=='.' || strstr(s,"..")) return 0;
    for(const unsigned char *c=(const unsigned char *)s;*c;c++)
        if(!isalnum(*c) && *c!='_' && *c!='.') return 0;
    return 1;
}
static void reject(Registry *r) {
    r->invalid=1;
    XML_StopParser(r->parser,XML_FALSE);
}
static void XMLCALL start(void *opaque,const char *name,const char **atts) {
    Registry *r=opaque;
    ++r->depth;
    if(r->depth==1 && strcmp(name,"packages")) {reject(r);return;}
    if(r->depth!=2)return;
    if(!strcmp(name,"shared-user")) {
        unsigned uid;
        if(!number(attr(atts,"userId"),&uid)) {reject(r);return;}
        unsigned *v=realloc(r->shared,(r->shared_count+1)*sizeof(*v));
        if(!v){reject(r);return;}
        r->shared=v;
        r->shared[r->shared_count++]=uid;
    } else if(!strcmp(name,"package")) {
        const char *pkg=attr(atts,"name");
        const char *direct=attr(atts,"userId"),*shared=attr(atts,"sharedUserId");
        unsigned uid;
        if(!package_name(pkg) || (!!direct==!!shared) ||
            !number(shared?shared:direct,&uid)) {reject(r);return;}
        Package *v=realloc(r->packages,(r->count+1)*sizeof(*v));
        if(!v){reject(r);return;}
        r->packages=v;
        Package *p=&r->packages[r->count++];
        strcpy(p->name,pkg);
        p->uid=uid;
        p->shared=shared!=NULL;
    }
}
static void XMLCALL end(void *opaque,const char *name) {
    (void)name;
    --((Registry *)opaque)->depth;
}
static void XMLCALL doctype(void *opaque,const char *name,const char *sysid,
                             const char *pubid,int internal) {
    (void)name;(void)sysid;(void)pubid;(void)internal;
    reject(opaque);
}
static int compare(const void *a,const void *b) {
    return strcmp(((const Package *)a)->name,((const Package *)b)->name);
}
static int parse(Registry *r) {
    FILE *f=fopen(REGISTRY,"rb");
    if(!f) return errno==ENOENT?0:-1;
    r->parser=XML_ParserCreate(NULL);
    if(!r->parser){fclose(f);return -1;}
    XML_SetUserData(r->parser,r);
    XML_SetElementHandler(r->parser,start,end);
    XML_SetStartDoctypeDeclHandler(r->parser,doctype);
    char buf[8192];
    size_t total=0,n;
    int ok=1;
    do {
        n=fread(buf,1,sizeof(buf),f);
        total+=n;
        if(ferror(f) || total>16*1024*1024 ||
           XML_Parse(r->parser,buf,(int)n,feof(f))==XML_STATUS_ERROR) {
            ok=0;break;
        }
    } while(!feof(f));
    XML_ParserFree(r->parser);
    fclose(f);
    if(!ok||r->invalid||r->depth)return -1;
    qsort(r->packages,r->count,sizeof(Package),compare);
    for(size_t i=0;i<r->count;i++) {
        Package *p=&r->packages[i];
        if(i && !strcmp(p->name,r->packages[i-1].name))return -1;
        if(p->shared){
            size_t j=0;
            while(j<r->shared_count && r->shared[j]!=p->uid)j++;
            if(j==r->shared_count)return -1;
        }
    }
    return 1;
}
int main(int argc,char **argv) {
    int apply=argc==2&&!strcmp(argv[1],"--apply");
    if(argc!=2||(!apply&&strcmp(argv[1],"--check"))||getuid()!=0) {
        fprintf(stderr,"usage (QNX root): uid_owner_repair --check|--apply\n");
        return 2;
    }
    Registry r={0};
    int parsed=parse(&r);
    if(!parsed){puts("No package registry yet");return 0;}
    if(parsed<0){fprintf(stderr,"Invalid package registry; no changes made\n");return 1;}
    void *h=dlopen("libbionic.so",RTLD_NOW|RTLD_LOCAL);
    if(!h){fprintf(stderr,"libbionic: %s\n",dlerror());return 1;}
    map_fn to_u=(map_fn)dlsym(h,"android_uid_to_qnx");
    map_fn to_g=(map_fn)dlsym(h,"android_gid_to_qnx");
    map_fn from_u=(map_fn)dlsym(h,"qnx_uid_to_android");
    map_fn from_g=(map_fn)dlsym(h,"qnx_gid_to_android");
    if(!to_u||!to_g||!from_u||!from_g)return 1;
    /* Validate every mapping before mutating any directory. */
    for(size_t i=0;i<r.count;i++) {
        unsigned uid=r.packages[i].uid;
        if(from_u(to_u(uid))!=uid||from_g(to_g(uid))!=uid){
            fprintf(stderr,"Invalid UID round trip: %u\n",uid);return 1;
        }
    }
    size_t eligible=0,changed=0,errors=0;
    for(size_t i=0;i<r.count;i++) {
        Package *p=&r.packages[i];
        char path[sizeof(ROOT)+sizeof(p->name)+1];
        snprintf(path,sizeof(path),ROOT "/%s",p->name);
        struct stat st,opened,after;
        if(lstat(path,&st)!=0) {
            if(errno!=ENOENT){perror(path);errors++;}
            continue;
        }
        if(!S_ISDIR(st.st_mode)){fprintf(stderr,"Skip non-directory %s\n",p->name);errors++;continue;}
        if(from_u(st.st_uid)==p->uid)continue;
        if((st.st_uid!=0 && st.st_uid!=800)||(st.st_mode&07000)) {
            fprintf(stderr,"Unexpected owner or special mode for %s; left intact\n",p->name);
            errors++;continue;
        }
        unsigned u=to_u(p->uid),g=to_g(p->uid);
        int fd=open(path,O_RDONLY);
        if(fd<0||fstat(fd,&opened)||!S_ISDIR(opened.st_mode)||
           opened.st_dev!=st.st_dev||opened.st_ino!=st.st_ino||
           opened.st_uid!=st.st_uid||opened.st_gid!=st.st_gid||
           opened.st_mode!=st.st_mode){
            fprintf(stderr,"Directory changed: %s\n",p->name);
            if(fd>=0)close(fd);
            errors++;continue;
        }
        eligible++;
        printf("%s %u:%u -> %u:%u mode %o\n",p->name,(unsigned)st.st_uid,
               (unsigned)st.st_gid,u,g,(unsigned)(st.st_mode&07777));
        if(apply) {
            if(fchown(fd,(uid_t)u,(gid_t)g)||fstat(fd,&after)||
               after.st_uid!=u||after.st_gid!=g||after.st_mode!=st.st_mode){
                fprintf(stderr,"Ownership readback failed: %s\n",p->name);
                /* Only undo if the same directory has the intended new owner. */
                if(!fstat(fd,&after)&&after.st_uid==u&&after.st_gid==g)
                    (void)fchown(fd,st.st_uid,st.st_gid);
                errors++;
            } else changed++;
        }
        close(fd);
    }
    printf("Packages %u; eligible %u; changed %u; errors %u\n",
           (unsigned)r.count,(unsigned)eligible,(unsigned)changed,(unsigned)errors);
    free(r.packages);free(r.shared);
    return errors?1:0;
}
