/* zpack.c —— 打包+压缩合并（无中间文件，读盘与压缩并行）
 * 生产者填块 / N 线程压缩 / 主线程按序写盘，环形队列 NBLK 个 2MB 块
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>

#ifndef BLK_MB
#define BLK_MB 2
#endif
#define BSZ      ((uint32_t)BLK_MB<<20)
#ifndef NBLK
#define NBLK 64
#endif
#define MAXTHR   24
#define ST_EMPTY 0
#define ST_FILL  1
#define ST_CLAIM 2
#define ST_DONE  3
#define ST_WRITE 4

static double qpc_freq=0.0;
static inline double qnow(void){
    LARGE_INTEGER t;
    if(qpc_freq==0.0){ LARGE_INTEGER f; QueryPerformanceFrequency(&f); qpc_freq=(double)f.QuadPart; }
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart/qpc_freq;
}

/* ---------- LZ（与 lzm 同款） ---------- */
#ifndef HBITS
#define HBITS 20
#endif
#define HSIZE (1u<<HBITS)
#define MINMATCH 4
#ifndef OFF_MB
#define OFF_MB 2
#endif
#define MAXOFF ((size_t)((uint64_t)OFF_MB<<20)-1)
static inline uint32_t rd32(const uint8_t*p){uint32_t v;memcpy(&v,p,4);return v;}
static inline uint64_t rd64(const uint8_t*p){uint64_t v;memcpy(&v,p,8);return v;}
static inline uint32_t h4(uint32_t v){return (v*2654435761u)>>(32-HBITS);}

static size_t lz_compress(const uint8_t*src,size_t n,uint8_t*dst,size_t cap,uint32_t*tab){
    size_t op=0,anchor=0,ip=0,step=1; unsigned miss=0;
    memset(tab,0,HSIZE*sizeof(uint32_t));
    if(n<16||cap<32) return 0;
    while(ip+12<n){
        uint32_t cur=rd32(src+ip), h=h4(cur), cand=tab[h];
        tab[h]=(uint32_t)(ip+1);
        if(cand==0||ip<=(size_t)(cand-1)||(ip-(size_t)(cand-1))>MAXOFF||rd32(src+(size_t)(cand-1))!=cur){
            ip+=step; if(++miss>28) step=1u+(miss>>5); continue;
        }
        miss=0; step=1;
        size_t ref=(size_t)(cand-1), off=ip-ref, mlen=MINMATCH;
        while(ip+mlen+8<=n && rd64(src+ref+mlen)==rd64(src+ip+mlen)) mlen+=8;
        while(ip+mlen<n && src[ref+mlen]==src[ip+mlen]) mlen++;
        size_t lit=ip-anchor, ml=mlen-MINMATCH;
        size_t need=lit+1+(lit>=15?lit/255+1:0)+4+(ml>=15?ml/255+1:0)+8;
        if(op+need>cap) return 0;
        uint8_t*tk=dst+op++;
        if(lit>=15){ *tk=(uint8_t)(0xF0|(ml>=15?15:ml)); size_t r=lit-15; while(r>=255){dst[op++]=255;r-=255;} dst[op++]=(uint8_t)r; }
        else *tk=(uint8_t)((lit<<4)|(ml>=15?15:ml));
        if(lit){ memcpy(dst+op,src+anchor,lit); op+=lit; }
        { uint32_t ov=(uint32_t)off; while(ov>=128){dst[op++]=(uint8_t)((ov&0x7F)|0x80);ov>>=7;} dst[op++]=(uint8_t)ov; }
        if(ml>=15){ size_t r=ml-15; while(r>=255){dst[op++]=255;r-=255;} dst[op++]=(uint8_t)r; }
        ip+=mlen; anchor=ip;
        if(ip>=n) break;
        if(ip+12<n) tab[h4(rd32(src+ip))]=(uint32_t)(ip+1);
    }
    { size_t lit=n-anchor; size_t need=lit+1+(lit>=15?lit/255+1:0)+8;
      if(op+need>cap) return 0;
      uint8_t*tk=dst+op++;
      if(lit>=15){ *tk=0xF0; size_t r=lit-15; while(r>=255){dst[op++]=255;r-=255;} dst[op++]=(uint8_t)r; }
      else *tk=(uint8_t)(lit<<4);
      if(lit){ memcpy(dst+op,src+anchor,lit); op+=lit; } }
    return op;
}

/* ---------- 枚举 ---------- */
typedef struct { wchar_t **v; uint64_t *sz; int n,cap; } WList;
static void wl_add(WList*l,const wchar_t*s,uint64_t z){
    if(l->n>=l->cap){ l->cap=l->cap?l->cap*2:1024;
        l->v=(wchar_t**)realloc(l->v,sizeof(wchar_t*)*l->cap);
        l->sz=(uint64_t*)realloc(l->sz,sizeof(uint64_t)*l->cap); }
    size_t L=wcslen(s); l->v[l->n]=(wchar_t*)malloc((L+1)*sizeof(wchar_t));
    memcpy(l->v[l->n],s,(L+1)*sizeof(wchar_t)); l->sz[l->n]=z; l->n++;
}
static void wl_free(WList*l){ for(int i=0;i<l->n;i++) free(l->v[i]); free(l->v); free(l->sz); }
static void scan(const wchar_t*root,const wchar_t*rel,WList*f,WList*d){
    wchar_t pat[MAX_PATH*2];
    if(rel&&rel[0]) _snwprintf(pat,MAX_PATH*2,L"%s\\%s\\*",root,rel);
    else            _snwprintf(pat,MAX_PATH*2,L"%s\\*",root);
    WIN32_FIND_DATAW fd;
    HANDLE h=FindFirstFileExW(pat,FindExInfoBasic,&fd,FindExSearchNameMatch,NULL,FIND_FIRST_EX_LARGE_FETCH);
    if(h==INVALID_HANDLE_VALUE) return;
    do{
        if(!wcscmp(fd.cFileName,L".")||!wcscmp(fd.cFileName,L"..")) continue;
        wchar_t sub[MAX_PATH*2];
        if(rel&&rel[0]) _snwprintf(sub,MAX_PATH*2,L"%s\\%s",rel,fd.cFileName);
        else            _snwprintf(sub,MAX_PATH*2,L"%s",fd.cFileName);
        if(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY){ wl_add(d,sub,0); scan(root,sub,f,d); }
        else wl_add(f,sub,((uint64_t)fd.nFileSizeHigh<<32)|fd.nFileSizeLow);
    }while(FindNextFileW(h,&fd));
    FindClose(h);
}
static int w2u8(const wchar_t*w,char*o,int cap){
    int n=WideCharToMultiByte(CP_UTF8,0,w,-1,o,cap,NULL,NULL); return n<=1?0:n-1;
}

/* ---------- 环形队列 ---------- */
typedef struct { uint8_t *raw,*cmp; size_t rl,cl; int st; } Blk;
static Blk g_b[NBLK];
static CRITICAL_SECTION g_cs;
static CONDITION_VARIABLE g_cv, g_cw;
static long g_fill_i=0;      /* 生产者下一个要填的序号 */
static long g_write_i=0;     /* 主线程下一个要写的序号 */
static int  g_prod_done=0;

/* 输入流状态 */
static const wchar_t *g_root;
static WList g_f={0}, g_d={0};
/* ---------- 按扩展名排序（零成本提升同质性） ---------- */
static int g_sort_by_ext = 1;

static int ext_cmp(const void *A,const void *B){
    int ia=*(const int*)A, ib=*(const int*)B;
    const wchar_t *a=g_f.v[ia], *b=g_f.v[ib];
    const wchar_t *ea=wcsrchr(a,L'.'), *eb=wcsrchr(b,L'.');
    /* 没有扩展名或点在路径分隔符前，视为无扩展名 */
    if(ea && wcschr(ea,L'\\')) ea=NULL;
    if(eb && wcschr(eb,L'\\')) eb=NULL;
    if(ea||eb){
        if(!ea) return 1;
        if(!eb) return -1;
        int c=_wcsicmp(ea,eb);
        if(c) return c;
    }
    return _wcsicmp(a,b);
}

static void sort_files_by_ext(void){
    if(!g_sort_by_ext || g_f.n<2) return;
    int *idx=(int*)malloc(sizeof(int)*g_f.n);
    if(!idx) return;
    for(int i=0;i<g_f.n;i++) idx[i]=i;
    qsort(idx,(size_t)g_f.n,sizeof(int),ext_cmp);
    wchar_t **nv=(wchar_t**)malloc(sizeof(wchar_t*)*g_f.n);
    uint64_t *ns=(uint64_t*)malloc(sizeof(uint64_t)*g_f.n);
    if(!nv||!ns){ free(idx); free(nv); free(ns); return; }
    for(int i=0;i<g_f.n;i++){ nv[i]=g_f.v[idx[i]]; ns[i]=g_f.sz[idx[i]]; }
    free(g_f.v); free(g_f.sz);
    g_f.v=nv; g_f.sz=ns;
    free(idx);
}

static int g_cur=0;
static HANDLE g_h=INVALID_HANDLE_VALUE;
static uint64_t g_left=0;
static int g_hdr=0;

static void put16(uint8_t*p,uint16_t v){memcpy(p,&v,2);}
static void put32(uint8_t*p,uint32_t v){memcpy(p,&v,4);}
static void put64(uint8_t*p,uint64_t v){memcpy(p,&v,8);}

static size_t fill_block(uint8_t *buf,size_t cap){
    size_t used=0; char u8[MAX_PATH*4]; wchar_t fp[MAX_PATH*2];
    while(used<cap){
        if(!g_hdr){
            size_t need=16+(size_t)(g_f.n+g_d.n)*4+65536;
            if(need>cap) return 0;
            /* 头部单独成一个块（第一块只放头） */
            memcpy(buf,"ZPAK",4);
            put32(buf+4,(uint32_t)g_f.n); put32(buf+8,(uint32_t)g_d.n); put32(buf+12,BSZ);
            size_t p=16;
            for(int i=0;i<g_d.n;i++){ int L=w2u8(g_d.v[i],u8,sizeof(u8)); put16(buf+p,(uint16_t)L); p+=2; memcpy(buf+p,u8,(size_t)L); p+=L; }
            for(int i=0;i<g_f.n;i++){ int L=w2u8(g_f.v[i],u8,sizeof(u8)); put16(buf+p,(uint16_t)L); p+=2; memcpy(buf+p,u8,(size_t)L); p+=L; put64(buf+p,g_f.sz[i]); p+=8; }
            g_hdr=1;
            return p;
        }
        if(g_cur>=g_f.n) break;
        if(g_h==INVALID_HANDLE_VALUE){
            _snwprintf(fp,MAX_PATH*2,L"%s\\%s",g_root,g_f.v[g_cur]);
            g_h=CreateFileW(fp,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,NULL);
            if(g_h==INVALID_HANDLE_VALUE){ g_cur++; continue; }
            g_left=g_f.sz[g_cur];
        }
        size_t room=cap-used;
        DWORD want=(DWORD)((g_left<room)?g_left:room);
        if(want==0){ CloseHandle(g_h); g_h=INVALID_HANDLE_VALUE; g_cur++; continue; }
        DWORD got=0;
        if(!ReadFile(g_h,buf+used,want,&got,NULL)||got==0){ CloseHandle(g_h); g_h=INVALID_HANDLE_VALUE; g_cur++; continue; }
        used+=got; g_left-=got;
        if(g_left==0){ CloseHandle(g_h); g_h=INVALID_HANDLE_VALUE; g_cur++; }
    }
    return used;
}

static DWORD WINAPI producer(LPVOID p){
    (void)p;
    for(;;){
        EnterCriticalSection(&g_cs);
        while((g_fill_i-g_write_i)>=NBLK) SleepConditionVariableCS(&g_cv,&g_cs,50);
        long idx=g_fill_i;
        LeaveCriticalSection(&g_cs);

        size_t n=fill_block(g_b[idx%NBLK].raw,BSZ);
        if(n==0){
            EnterCriticalSection(&g_cs); g_prod_done=1; WakeAllConditionVariable(&g_cv); WakeAllConditionVariable(&g_cw); LeaveCriticalSection(&g_cs);
            break;
        }
        EnterCriticalSection(&g_cs);
        g_b[idx%NBLK].rl=n; g_b[idx%NBLK].st=ST_FILL; g_fill_i++;
        WakeAllConditionVariable(&g_cv); WakeAllConditionVariable(&g_cw);
        LeaveCriticalSection(&g_cs);
    }
    return 0;
}

static DWORD WINAPI worker(LPVOID p){
    uint32_t *tab=(uint32_t*)p;
    for(;;){
        long idx=-1;
        EnterCriticalSection(&g_cs);
        for(;;){
            for(long i=g_write_i;i<g_fill_i;i++){
                if(g_b[i%NBLK].st==ST_FILL){ idx=i; break; }
            }
            if(idx>=0) break;
            if(g_prod_done && g_write_i>=g_fill_i) break;
            SleepConditionVariableCS(&g_cv,&g_cs,20);
        }
        if(idx<0 && g_prod_done && g_write_i>=g_fill_i){ LeaveCriticalSection(&g_cs); break; }
        if(idx<0){ LeaveCriticalSection(&g_cs); continue; }
        Blk *b=&g_b[idx%NBLK]; b->st=ST_CLAIM;
        size_t rl=b->rl;
        LeaveCriticalSection(&g_cs);

        size_t cap=BSZ+BSZ/16+65536, c=lz_compress(b->raw,rl,b->cmp,cap,tab);
        if(c==0||c>=rl){ memcpy(b->cmp,b->raw,rl); c=rl; }

        EnterCriticalSection(&g_cs);
        b->cl=c; b->st=ST_DONE; WakeAllConditionVariable(&g_cw);
        LeaveCriticalSection(&g_cs);
    }
    return 0;
}


/* ================= 解压 ================= */
static int lz_decompress(const uint8_t*src,size_t sn,uint8_t*dst,size_t dn){
    size_t ip=0, op=0;
    while(ip<sn && op<dn){
        uint8_t tk=src[ip++];
        size_t lit=tk>>4;
        if(lit==15){ uint8_t b; do{ if(ip>=sn) return -1; b=src[ip++]; lit+=b; }while(b==255); }
        if(op+lit>dn) return -1;
        if(lit){ if(ip+lit>sn) return -1; memcpy(dst+op,src+ip,lit); op+=lit; ip+=lit; }
        if(op>=dn) break;
        size_t off=0; { int sh=0; uint8_t b; do{ if(ip>=sn) return -1; b=src[ip++]; off|=(size_t)(b&0x7F)<<sh; sh+=7; }while(b&0x80); }
        if(off==0||off>op) return -1;
        size_t ml=tk&0x0F;
        if(ml==15){ uint8_t b; do{ if(ip>=sn) return -1; b=src[ip++]; ml+=b; }while(b==255); }
        ml+=MINMATCH;
        if(op+ml>dn) return -1;
        size_t from=op-off;
        if(off>=8){ size_t k=0; for(;k+8<=ml;k+=8) memcpy(dst+op+k,dst+from+k,8); for(;k<ml;k++) dst[op+k]=dst[from+k]; }
        else { size_t k=0; for(;k<ml;k++) dst[op+k]=dst[from+k]; }
        op+=ml;
    }
    return (op==dn)?0:-1;
}

static void mkdirs_w(const wchar_t*p){
    wchar_t tmp[MAX_PATH*2];
    wcsncpy(tmp,p,MAX_PATH*2-1); tmp[MAX_PATH*2-1]=0;
    for(wchar_t*q=tmp;*q;q++){
        if(*q==L'\\'||*q==L'/'){ wchar_t c=*q; *q=0;
            if(wcslen(tmp)>0) CreateDirectoryW(tmp,NULL); *q=c; }
    }
    CreateDirectoryW(tmp,NULL);
}

static int run_unpack(const char*inPath,const char*outDir){
    HANDLE hin=CreateFileA(inPath,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,NULL);
    if(hin==INVALID_HANDLE_VALUE){ fprintf(stderr,"cannot open %s\n",inPath); return 0; }

    /* 读第一块（头部） */
    uint8_t bh[8]; DWORD rd=0;
    if(!ReadFile(hin,bh,8,&rd,NULL)||rd!=8){ fprintf(stderr,"truncated\n"); return 0; }
    uint32_t rl=0, cl=0; memcpy(&rl,bh,4); memcpy(&cl,bh+4,4);
    uint8_t *craw=(uint8_t*)malloc(BSZ+BSZ/16+65536);
    uint8_t *raw=(uint8_t*)malloc(BSZ);
    if(!craw||!raw) return 0;
    if(!ReadFile(hin,craw,cl,&rd,NULL)||rd!=cl){ fprintf(stderr,"truncated blk\n"); return 0; }
    if(cl==rl) memcpy(raw,craw,rl);
    else if(lz_decompress(craw,cl,raw,rl)!=0){ fprintf(stderr,"bad block 0\n"); return 0; }

    /* 解析头部 */
    if(rl<16||memcmp(raw,"ZPAK",4)){ fprintf(stderr,"bad magic\n"); return 0; }
    uint32_t nf=0,nd=0,bsz=0;
    memcpy(&nf,raw+4,4); memcpy(&nd,raw+8,4); memcpy(&bsz,raw+12,4);
    size_t p=16;
    wchar_t wout[MAX_PATH*2];
    MultiByteToWideChar(CP_ACP,0,outDir,-1,wout,MAX_PATH*2);
    mkdirs_w(wout);

    wchar_t **fnames=(wchar_t**)calloc(nf,sizeof(wchar_t*));
    uint64_t *fsizes=(uint64_t*)calloc(nf,sizeof(uint64_t));
    char u8[MAX_PATH*4];

    for(uint32_t i=0;i<nd;i++){
        uint16_t L; memcpy(&L,raw+p,2); p+=2;
        memcpy(u8,raw+p,L); u8[L]=0; p+=L;
        wchar_t wr[MAX_PATH*2]; MultiByteToWideChar(CP_UTF8,0,u8,-1,wr,MAX_PATH*2);
        wchar_t full[MAX_PATH*2];
        _snwprintf(full,MAX_PATH*2,L"%s\\%s",wout,wr);
        mkdirs_w(full);
    }
    for(uint32_t i=0;i<nf;i++){
        uint16_t L; memcpy(&L,raw+p,2); p+=2;
        memcpy(u8,raw+p,L); u8[L]=0; p+=L;
        uint64_t sz; memcpy(&sz,raw+p,8); p+=8;
        fnames[i]=(wchar_t*)malloc(sizeof(wchar_t)*MAX_PATH*2);
        MultiByteToWideChar(CP_UTF8,0,u8,-1,fnames[i],MAX_PATH*2);
        fsizes[i]=sz;
    }

    /* 逐块解压并分发到文件 */
    double t0=qnow();
    uint32_t cur=0; uint64_t left=fsizes[0]; HANDLE hf=INVALID_HANDLE_VALUE;
    wchar_t full[MAX_PATH*2];
    if(nf>0){
        _snwprintf(full,MAX_PATH*2,L"%s\\%s",wout,fnames[0]);
        hf=CreateFileW(full,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,NULL);
    }
    uint64_t total=0; int err=0;
    uint64_t expect=0;
    for(uint32_t i=0;i<nf;i++) expect += fsizes[i];
    uint32_t pblocks=0;
    for(;;){
        /* 头部块已消费，这里总是读下一个数据块 */
        if(!ReadFile(hin,bh,8,&rd,NULL)||rd==0) break;
        if(rd!=8){ err=1; break; }
        memcpy(&rl,bh,4); memcpy(&cl,bh+4,4);
        if(!ReadFile(hin,craw,cl,&rd,NULL)||rd!=cl){ err=1; break; }
        if(cl==rl) memcpy(raw,craw,rl);
        else if(lz_decompress(craw,cl,raw,rl)!=0){ err=1; break; }
        size_t off=0, n=rl;
        while(off<n && cur<nf){
            if(left==0){
                if(hf!=INVALID_HANDLE_VALUE){ CloseHandle(hf); hf=INVALID_HANDLE_VALUE; }
                cur++;
                if(cur>=nf) break;
                left=fsizes[cur];
                _snwprintf(full,MAX_PATH*2,L"%s\\%s",wout,fnames[cur]);
                hf=CreateFileW(full,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,NULL);
                continue;
            }
            size_t take=(size_t)((left<n-off)?left:(n-off));
            if(take==0) break;
            if(hf!=INVALID_HANDLE_VALUE){
                DWORD w=0; WriteFile(hf,raw+off,(DWORD)take,&w,NULL); total+=w;
            }
            off+=take; left-=take;
        }
        if((++pblocks & 3) == 0){
            printf("PROG %llu %llu\n",(unsigned long long)total,(unsigned long long)expect);
            fflush(stdout);
        }
    }
    if(hf!=INVALID_HANDLE_VALUE) CloseHandle(hf);
    CloseHandle(hin);
    for(uint32_t i=0;i<nf;i++) free(fnames[i]);
    free(fnames); free(fsizes); free(raw); free(craw);

    double dt=qnow()-t0;
    printf("restored %u files, %llu bytes\n",nf,(unsigned long long)total);
    printf("time: %.2f s  speed %.0f MB/s\n",dt,dt>0?total/dt/1048576.0:0);
    return err?0:1;
}

int main(int argc,char**argv){
    if(argc<4){ fprintf(stderr,"usage: %s c <folder> <out.zp> [threads]\n",argv[0]); return 1; }
    if(argv[1][0]=='d'){
        if(argc<4){ fprintf(stderr,"usage: %s d <in.zp> <out-dir>\n",argv[0]); return 1; }
        return run_unpack(argv[2],argv[3])?0:1;
    }
    if(argv[1][0]!='c'){ fprintf(stderr,"only c/d\n"); return 1; }
    int nt=(argc>=5)?atoi(argv[4]):(int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if(nt<1)nt=1; if(nt>MAXTHR)nt=MAXTHR;

    wchar_t wsrc[MAX_PATH*2];
    if(!MultiByteToWideChar(CP_ACP,0,argv[2],-1,wsrc,MAX_PATH*2)) return 1;
    DWORD at=GetFileAttributesW(wsrc);
    if(at==INVALID_FILE_ATTRIBUTES){ fprintf(stderr,"path not found\n"); return 1; }

    static wchar_t rootbuf[MAX_PATH*2];
    double t0=qnow();
    if(at & FILE_ATTRIBUTE_DIRECTORY){
        wcscpy(rootbuf, wsrc);
        g_root = rootbuf;
        scan(wsrc,L"",&g_f,&g_d);
    } else {
        /* 单文件：root=父目录，只打包这一个文件 */
        wcscpy(rootbuf, wsrc);
        wchar_t *sl = wcsrchr(rootbuf, L'\\');
        const wchar_t *bn = wcsrchr(wsrc, L'\\');
        bn = bn ? bn + 1 : wsrc;
        if(sl) *sl = 0; else wcscpy(rootbuf, L".");
        g_root = rootbuf;
        WIN32_FILE_ATTRIBUTE_DATA fa;
        uint64_t sz = 0;
        if(GetFileAttributesExW(wsrc, GetFileExInfoStandard, &fa))
            sz = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        wl_add(&g_f, bn, sz);
    }
    sort_files_by_ext();
    double ts=qnow()-t0;
    uint64_t tot=0; for(int i=0;i<g_f.n;i++) tot+=g_f.sz[i];

    for(int i=0;i<NBLK;i++){
        g_b[i].raw=(uint8_t*)malloc(BSZ);
        g_b[i].cmp=(uint8_t*)malloc(BSZ+BSZ/16+65536);
        g_b[i].st=ST_EMPTY;
    }
    uint32_t *tabs=(uint32_t*)malloc(sizeof(uint32_t)*HSIZE*(size_t)nt);
    InitializeCriticalSection(&g_cs);
    InitializeConditionVariable(&g_cv); InitializeConditionVariable(&g_cw);

    HANDLE hout=CreateFileA(argv[3],GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,NULL);
    if(hout==INVALID_HANDLE_VALUE){ fprintf(stderr,"cannot write\n"); return 1; }

    HANDLE hp=CreateThread(NULL,0,producer,NULL,0,NULL);
    HANDLE *hw=(HANDLE*)calloc((size_t)nt,sizeof(HANDLE));
    for(int k=0;k<nt;k++) hw[k]=CreateThread(NULL,0,worker,tabs+(size_t)k*HSIZE,0,NULL);

    uint64_t outb=0, done_raw=0; long blocks=0;
    for(;;){
        EnterCriticalSection(&g_cs);
        for(;;){
            if(g_write_i<g_fill_i && g_b[g_write_i%NBLK].st==ST_DONE) break;
            if(g_prod_done && g_write_i>=g_fill_i) break;
            SleepConditionVariableCS(&g_cw,&g_cs,50);
        }
        if(g_write_i>=g_fill_i && g_prod_done){ LeaveCriticalSection(&g_cs); break; }
        Blk*b=&g_b[g_write_i%NBLK]; b->st=ST_WRITE;
        uint32_t rl=(uint32_t)b->rl, cl=(uint32_t)b->cl; uint8_t *cp=b->cmp;
        LeaveCriticalSection(&g_cs);

        uint8_t hd[8]; put32(hd,rl); put32(hd+4,cl);
        DWORD w=0;
        WriteFile(hout,hd,8,&w,NULL);
        WriteFile(hout,cp,cl,&w,NULL);
        outb+=8+cl; blocks++;
        done_raw += rl;
        if((blocks & 3) == 0){
            printf("PROG %llu %llu\n",(unsigned long long)done_raw,(unsigned long long)tot);
            fflush(stdout);
        }

        EnterCriticalSection(&g_cs);
        b->st=ST_EMPTY; g_write_i++; WakeAllConditionVariable(&g_cv);
        LeaveCriticalSection(&g_cs);
    }

    WaitForSingleObject(hp,INFINITE);
    WaitForMultipleObjects((DWORD)nt,hw,TRUE,INFINITE);
    for(int k=0;k<nt;k++) CloseHandle(hw[k]);
    CloseHandle(hp); CloseHandle(hout); DeleteCriticalSection(&g_cs);
    for(int i=0;i<NBLK;i++){ free(g_b[i].raw); free(g_b[i].cmp); }
    free(tabs); free(hw);
    int nf=g_f.n, nd=g_d.n; wl_free(&g_f); wl_free(&g_d);

    double dt=qnow()-t0;
    printf("files=%d dirs=%d threads=%d blocks=%ld\n",nf,nd,nt,blocks);
    printf("in  : %llu bytes\n",(unsigned long long)tot);
    printf("out : %llu bytes\n",(unsigned long long)outb);
    printf("ratio: %.4fx\n", outb?(double)tot/outb:0);
    printf("time: %.2f s  (scan %.2f s)\n",dt,ts);
    printf("speed: %.0f MB/s\n", dt>0?tot/dt/1048576.0:0);
    return 0;
}
