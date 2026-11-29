/* lzcm.c - context-mixing lossless compressor
 * 4 context models + match model + logistic mixer + binary arithmetic coding + multithread.
 * Self-contained, no third-party compression library.
 * build: gcc -O3 -march=native -o lzcm.exe lzcm.c
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <windows.h>

/* 高精度计时：GetTickCount64 分辨率约 15.6ms，对短测量误差极大 */
static double qpc_freq=0.0;
static inline double qnow(void){
    LARGE_INTEGER t;
    if(qpc_freq==0.0){ LARGE_INTEGER f; QueryPerformanceFrequency(&f); qpc_freq=(double)f.QuadPart; }
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart/qpc_freq;
}

#ifndef BLOCK_SIZE
#ifndef MIXSTEP
#define MIXSTEP 13
#endif
#ifndef ICMSTEP
#define ICMSTEP 3
#endif
#define BLOCK_SIZE (64u<<20)
#endif
#define APMSKIP   1900
#define NIN        30
#define TBITS      20
static const uint8_t *g_refbuf = NULL;   /* 参考文件（已解压的 v1）*/
static size_t         g_reflen = 0;
static uint32_t       g_bsz = BLOCK_SIZE;   /* runtime block size */

static uint64_t ref_hash(const uint8_t *p, size_t n){
    uint64_t h=1469598103934665603ull; size_t i;
    for(i=0;i<n;i++){ h^=p[i]; h*=1099511628211ull; }
    return h;
}
static int g_nicm = 19;   /* 启用几个 ICM 表（0..18）*/
static int g_tbits = TBITS;
static int g_mbits = 22;   /* 匹配表的位宽，与 ICM 表解耦 */
#define GMASK ((1u<<g_tbits)-1u)
#define TSIZE      (1u<<TBITS)
#define TMASK      (TSIZE-1)
#define NGBITS     20
#define NG2BITS    18
#define NG2SIZE    (1u<<NG2BITS)
#define NG2MASK    (NG2SIZE-1u)
#define NGSIZE     (1u<<NGBITS)
#define IMBITS     18
#define IMASK      ((1u<<IMBITS)-1u)
#define NMBITS     20
#define NMSIZE     (1u<<NMBITS)

static int g_force_mode = 0;   /* 0=auto, 4, 6 */
static uint32_t crc_tab[256];
static void crc_init(void){for(uint32_t i=0;i<256;i++){uint32_t c=i;for(int k=0;k<8;k++)c=(c&1)?(0xEDB88320u^(c>>1)):(c>>1);crc_tab[i]=c;}}
static uint32_t crc32_of(const uint8_t*p,size_t n){uint32_t c=0xFFFFFFFFu;for(size_t i=0;i<n;i++)c=crc_tab[(c^p[i])&0xFF]^(c>>8);return c^0xFFFFFFFFu;}

static uint8_t CLS[256];
static void cls_init(void){
    int i;
    for(i=0;i<256;i++){
        int c=i, k;
        if(c>='a'&&c<='z') k=1;
        else if(c>='A'&&c<='Z') k=2;
        else if(c>='0'&&c<='9') k=3;
        else if(c==' ') k=4;
        else if(c=='\n') k=5;
        else if(c=='\t') k=6;
        else if(c=='_'||c=='-'||c=='.') k=7;
        else if(c=='('||c==')'||c=='['||c==']'||c=='{'||c=='}') k=8;
        else if(c==','||c==';'||c==':') k=9;
        else if(c=='='||c=='<'||c=='>'||c=='+'||c=='*'||c=='/'||c=='%') k=10;
        else if(c=='\''||c=='"'||c=='`'||c=='#') k=11;
        else if(c==0) k=12;
        else k=13;
        CLS[i]=(uint8_t)k;
    }
}
static int STR[4096], SQ[4096];
static const uint8_t STT[256][4] = {
    {  1,  2, 0, 0},{  3,  5, 1, 0},{  4,  6, 0, 1},{  7, 10, 2, 0},
    {  8, 12, 1, 1},{  9, 13, 1, 1},{ 11, 14, 0, 2},{ 15, 19, 3, 0},
    { 16, 23, 2, 1},{ 17, 24, 2, 1},{ 18, 25, 2, 1},{ 20, 27, 1, 2},
    { 21, 28, 1, 2},{ 22, 29, 1, 2},{ 26, 30, 0, 3},{ 31, 33, 4, 0},
    { 32, 35, 3, 1},{ 32, 35, 3, 1},{ 32, 35, 3, 1},{ 32, 35, 3, 1},
    { 34, 37, 2, 2},{ 34, 37, 2, 2},{ 34, 37, 2, 2},{ 34, 37, 2, 2},
    { 34, 37, 2, 2},{ 34, 37, 2, 2},{ 36, 39, 1, 3},{ 36, 39, 1, 3},
    { 36, 39, 1, 3},{ 36, 39, 1, 3},{ 38, 40, 0, 4},{ 41, 43, 5, 0},
    { 42, 45, 4, 1},{ 42, 45, 4, 1},{ 44, 47, 3, 2},{ 44, 47, 3, 2},
    { 46, 49, 2, 3},{ 46, 49, 2, 3},{ 48, 51, 1, 4},{ 48, 51, 1, 4},
    { 50, 52, 0, 5},{ 53, 43, 6, 0},{ 54, 57, 5, 1},{ 54, 57, 5, 1},
    { 56, 59, 4, 2},{ 56, 59, 4, 2},{ 58, 61, 3, 3},{ 58, 61, 3, 3},
    { 60, 63, 2, 4},{ 60, 63, 2, 4},{ 62, 65, 1, 5},{ 62, 65, 1, 5},
    { 50, 66, 0, 6},{ 67, 55, 7, 0},{ 68, 57, 6, 1},{ 68, 57, 6, 1},
    { 70, 73, 5, 2},{ 70, 73, 5, 2},{ 72, 75, 4, 3},{ 72, 75, 4, 3},
    { 74, 77, 3, 4},{ 74, 77, 3, 4},{ 76, 79, 2, 5},{ 76, 79, 2, 5},
    { 62, 81, 1, 6},{ 62, 81, 1, 6},{ 64, 82, 0, 7},{ 83, 69, 8, 0},
    { 84, 71, 7, 1},{ 84, 71, 7, 1},{ 86, 73, 6, 2},{ 86, 73, 6, 2},
    { 44, 59, 5, 3},{ 44, 59, 5, 3},{ 58, 61, 4, 4},{ 58, 61, 4, 4},
    { 60, 49, 3, 5},{ 60, 49, 3, 5},{ 76, 89, 2, 6},{ 76, 89, 2, 6},
    { 78, 91, 1, 7},{ 78, 91, 1, 7},{ 80, 92, 0, 8},{ 93, 69, 9, 0},
    { 94, 87, 8, 1},{ 94, 87, 8, 1},{ 96, 45, 7, 2},{ 96, 45, 7, 2},
    { 48, 99, 2, 7},{ 48, 99, 2, 7},{ 88,101, 1, 8},{ 88,101, 1, 8},
    { 80,102, 0, 9},{103, 69,10, 0},{104, 87, 9, 1},{104, 87, 9, 1},
    {106, 57, 8, 2},{106, 57, 8, 2},{ 62,109, 2, 8},{ 62,109, 2, 8},
    { 88,111, 1, 9},{ 88,111, 1, 9},{ 80,112, 0,10},{113, 85,11, 0},
    {114, 87,10, 1},{114, 87,10, 1},{116, 57, 9, 2},{116, 57, 9, 2},
    { 62,119, 2, 9},{ 62,119, 2, 9},{ 88,121, 1,10},{ 88,121, 1,10},
    { 90,122, 0,11},{123, 85,12, 0},{124, 97,11, 1},{124, 97,11, 1},
    {126, 57,10, 2},{126, 57,10, 2},{ 62,129, 2,10},{ 62,129, 2,10},
    { 98,131, 1,11},{ 98,131, 1,11},{ 90,132, 0,12},{133, 85,13, 0},
    {134, 97,12, 1},{134, 97,12, 1},{136, 57,11, 2},{136, 57,11, 2},
    { 62,139, 2,11},{ 62,139, 2,11},{ 98,141, 1,12},{ 98,141, 1,12},
    { 90,142, 0,13},{143, 95,14, 0},{144, 97,13, 1},{144, 97,13, 1},
    { 68, 57,12, 2},{ 68, 57,12, 2},{ 62, 81, 2,12},{ 62, 81, 2,12},
    { 98,147, 1,13},{ 98,147, 1,13},{100,148, 0,14},{149, 95,15, 0},
    {150,107,14, 1},{150,107,14, 1},{108,151, 1,14},{108,151, 1,14},
    {100,152, 0,15},{153, 95,16, 0},{154, 69,15, 1},{ 80,155, 1,15},
    {100,156, 0,16},{157, 95,17, 0},{158, 69,16, 1},{ 80,159, 1,16},
    {100,160, 0,17},{161, 95,18, 0},{162, 69,17, 1},{ 80,163, 1,17},
    {100,164, 0,18},{165, 95,19, 0},{166, 69,18, 1},{ 80,167, 1,18},
    {100,168, 0,19},{169, 95,20, 0},{170, 69,19, 1},{ 80,171, 1,19},
    {100,172, 0,20},{173, 95,21, 0},{174, 69,20, 1},{ 80,175, 1,20},
    {100,176, 0,21},{177, 95,22, 0},{178, 69,21, 1},{ 80,179, 1,21},
    {100,180, 0,22},{181, 95,23, 0},{182, 69,22, 1},{ 80,183, 1,22},
    {100,184, 0,23},{185, 95,24, 0},{186, 69,23, 1},{ 80,187, 1,23},
    {100,188, 0,24},{189, 95,25, 0},{190, 69,24, 1},{ 80,191, 1,24},
    {100,192, 0,25},{193, 95,26, 0},{194, 69,25, 1},{ 80,195, 1,25},
    {100,196, 0,26},{197, 95,27, 0},{198, 69,26, 1},{ 80,199, 1,26},
    {100,200, 0,27},{201, 95,28, 0},{202, 69,27, 1},{ 80,203, 1,27},
    {100,204, 0,28},{205, 95,29, 0},{206, 69,28, 1},{ 80,207, 1,28},
    {100,208, 0,29},{209, 95,30, 0},{210, 69,29, 1},{ 80,211, 1,29},
    {100,212, 0,30},{213, 95,31, 0},{214, 69,30, 1},{ 80,215, 1,30},
    {100,216, 0,31},{217, 95,32, 0},{218, 69,31, 1},{ 80,219, 1,31},
    {100,220, 0,32},{221, 95,33, 0},{222, 69,32, 1},{ 80,223, 1,32},
    {100,224, 0,33},{225, 95,34, 0},{226, 69,33, 1},{ 80,227, 1,33},
    {100,228, 0,34},{229, 95,35, 0},{230, 69,34, 1},{ 80,231, 1,34},
    {100,232, 0,35},{233, 95,36, 0},{234, 69,35, 1},{ 80,235, 1,35},
    {100,236, 0,36},{237, 95,37, 0},{238, 69,36, 1},{ 80,239, 1,36},
    {100,240, 0,37},{241, 95,38, 0},{242, 69,37, 1},{ 80,243, 1,37},
    {100,244, 0,38},{245, 95,39, 0},{246, 69,38, 1},{ 80,247, 1,38},
    {100,248, 0,39},{249, 95,40, 0},{250, 69,39, 1},{ 80,251, 1,39},
    {100,252, 0,40},{249, 95,41, 0},{250, 69,40, 1},{ 80,251, 1,40},
    {100,252, 0,41},{  1,  2, 0, 0},{  1,  2, 0, 0},{  1,  2, 0, 0}
};

/* ICM：状态 -> 先验概率（用状态里记录的 n0/n1） */
static inline int icm_prob(uint8_t st){
    int n0=STT[st][2], n1=STT[st][3];
    int p=(int)((4096.0*(2.0*n1+1.0))/(2.0*(n0+n1)+2.0));
    if(p<1)p=1; if(p>4095)p=4095;
    return p;
}
static inline void icm_update(uint8_t *p, int bit){
    *p = STT[*p][bit];          /* 253 状态机迁移 */
}

static void tables_init(void){
    int i;
    for(i=1;i<4095;i++){
        double v=log((double)i/(4096.0-(double)i))*256.0;
        int r=(int)lround(v); if(r>2047)r=2047; if(r<-2047)r=-2047; STR[i]=r;
    }
    STR[0]=-2047; STR[4095]=2047;
    for(i=-2048;i<2048;i++){
        double v=4096.0/(1.0+exp(-(double)i/256.0));
        int r=(int)lround(v); if(r<1)r=1; if(r>4095)r=4095; SQ[i+2048]=r;
    }
}

/* ICM 完整更新：StateMap 自适应 + 状态迁移 */
#define ICM_Q(qq) do{ \
    if(!c->t[qq]) break; \
    uint8_t _st=c->t[qq][idx[qq]]; \
    int _tg=bit?4095:1; \
    c->smap[qq][_st]=(uint16_t)(c->smap[qq][_st]+((_tg-(int)c->smap[qq][_st])>>5)); \
    icm_update(&c->t[qq][idx[qq]],bit); \
}while(0)



/* ---- binary arithmetic coder, p = P(bit==1) in 12 bits ---- */
typedef struct { uint64_t low; uint32_t range; uint8_t cache; int64_t cs;
                 uint8_t*buf; size_t pos,cap; int ovf; } Enc;
static void enc_init(Enc*e,uint8_t*b,size_t c){e->low=0;e->range=0xFFFFFFFFu;e->cache=0;e->cs=1;e->buf=b;e->pos=0;e->cap=c;e->ovf=0;}
static inline void enc_put(Enc*e,uint8_t x){if(e->pos<e->cap)e->buf[e->pos]=x;else e->ovf=1;e->pos++;}
static inline void enc_sl(Enc*e){
    if((uint32_t)e->low<0xFF000000u||(int)(e->low>>32)!=0){
        uint8_t t=e->cache;
        do{enc_put(e,(uint8_t)(t+(uint8_t)(e->low>>32)));t=0xFF;}while(--e->cs);
        e->cache=(uint8_t)((uint32_t)e->low>>24);
    }
    e->cs++; e->low=(uint64_t)((uint32_t)e->low<<8);
}
static inline void enc_bit(Enc*e,int p1,int bit){
    uint32_t b0;
    if(p1<1)p1=1; if(p1>4094)p1=4094;
    b0=(e->range>>12)*(uint32_t)(4096-p1);
    if(!bit) e->range=b0; else { e->low+=b0; e->range-=b0; }
    while(e->range<(1u<<24)){ e->range<<=8; enc_sl(e); }
}
static size_t enc_end(Enc*e){int i;for(i=0;i<5;i++)enc_sl(e);return e->pos;}

typedef struct { uint32_t range,code; const uint8_t*buf; size_t pos,len; } Dec;
static inline uint8_t dec_byte(Dec*d){return d->pos<d->len?d->buf[d->pos++]:0;}
static void dec_init(Dec*d,const uint8_t*b,size_t l){int i;d->buf=b;d->pos=0;d->len=l;d->range=0xFFFFFFFFu;d->code=0;
    for(i=0;i<5;i++)d->code=(d->code<<8)|dec_byte(d);}
static inline int dec_bit(Dec*d,int p1){
    uint32_t b0; int bit;
    if(p1<1)p1=1; if(p1>4094)p1=4094;
    b0=(d->range>>12)*(uint32_t)(4096-p1);
    if(d->code<b0){ d->range=b0; bit=0; } else { d->code-=b0; d->range-=b0; bit=1; }
    while(d->range<(1u<<24)){ d->range<<=8; d->code=(d->code<<8)|dec_byte(d); }
    return bit;
}

/* ---- model state ---- */
typedef struct {
    uint8_t  *t[24];
    uint16_t  smap[24][256];
    uint8_t  *imap;
    uint16_t *imap2;
    uint8_t   prevline[256], curline[256];
    int       linepos;
    int       wordlen;
    int       runlen;
    int       sdepth;      /* 分隔符嵌套深度 0..7 */
    int       stype;       /* 当前分隔符类型 0=无 1=<> 2=[] 3={} 4== */
    int       spos;        /* 距上一个分隔符的位置 0..31 */
    int       slast;       /* 上一个分隔符字符 */
    int       indent, atstart;
    int       in_comment, in_string, esc, bdepth;           /* 间接模型：上下文 -> 上次字节 */   /* ICM StateMap：状态 -> 自适应概率 */
    int32_t  *w;              /* 2048 mixer contexts * NIN */
    int32_t  *w2;             /* 256 layer-2 contexts * 3 */
    uint16_t  msp[24576];     /* 三路匹配各占 8192：6 字节 / 12 字节 / 20 字节 */
    uint32_t *mht;
    uint32_t *mpchain;      /* 主匹配模型的哈希链（最长匹配用）*/
    uint32_t *mht12;          /* 12 字节哈希的匹配表 */
    uint32_t  mlen12, mptr12;
    uint32_t  hkey12, hkey20;
    uint32_t *mht20;
    uint32_t  mlen20, mptr20;
    int32_t   mw1[8][6], mb1[8], mw2[8], mb2;   /* MLP 权重（Q16） */
    uint32_t *ngtag;          /* n-gram: 上下文标签（校验用） */
    uint8_t  *ngbest, *ngcnt, *ngtot;
    uint32_t *ng2tag;
    uint8_t  *ng2best, *ng2cnt, *ng2tot;            /* match hash -> position */
    uint32_t  mlen, mptr;
    uint8_t  *out;            /* produced bytes */
    size_t    olen;
    uint64_t  hist;
    uint32_t  wordhash;
    uint16_t *apm1;
    uint16_t *apm2;
    uint16_t *apm3;
    uint16_t *apm4;
    int       use6;
} Cm;

static Cm* cm_new(void){
    Cm*c=(Cm*)calloc(1,sizeof(Cm));
    int i; uint32_t j;
    for(i=0;i<24;i++){
        size_t sz=(size_t)1u<<g_tbits;
        if(i<=18 && i>=g_nicm){ c->t[i]=NULL; continue; }   /* 分段设计：只分配启用的表 */
        c->t[i]=(uint8_t*)malloc(sz);              /* ICM：1 字节/项 */
        for(j=0;j<sz;j++) c->t[i][j]=0;            /* 状态 0 = 无历史 */
        for(j=0;j<256;j++) c->smap[i][j]=(uint16_t)icm_prob((uint8_t)j);
    }
    c->imap=(uint8_t*)calloc((size_t)1<<IMBITS,1);
    c->imap2=(uint16_t*)calloc((size_t)1<<16,sizeof(uint16_t));
    c->linepos=0; c->wordlen=0; c->runlen=1; c->indent=0; c->atstart=1;
    c->sdepth=0; c->stype=0; c->spos=0; c->slast=0;
    c->in_comment=0; c->in_string=0; c->esc=0; c->bdepth=0;
    c->w=(int32_t*)calloc((size_t)8192*NIN,sizeof(int32_t));
    for(i=0;i<8192*NIN;i++) c->w[i]=65536/NIN;
    c->w2=(int32_t*)calloc((size_t)256*3,sizeof(int32_t));
    for(i=0;i<256*3;i++) c->w2[i]=65536/3;
    for(i=0;i<24576;i++) c->msp[i]=2048;
    c->apm1=(uint16_t*)malloc(256*33*sizeof(uint16_t));
    c->apm2=(uint16_t*)malloc(1024*33*sizeof(uint16_t));
    c->apm3=(uint16_t*)malloc(1024*33*sizeof(uint16_t));
    c->apm4=(uint16_t*)malloc(1024*33*sizeof(uint16_t));
    for(j=0;j<256;j++) for(i=0;i<33;i++){
        int x=(i-16)*128; if(x>2047)x=2047; if(x<-2048)x=-2048;
        c->apm1[j*33+i]=(uint16_t)SQ[x+2048];
    }
    for(j=0;j<1024;j++) for(i=0;i<33;i++){
        int x=(i-16)*128; if(x>2047)x=2047; if(x<-2048)x=-2048;
        c->apm2[j*33+i]=(uint16_t)SQ[x+2048];
        c->apm3[j*33+i]=(uint16_t)SQ[x+2048];
        c->apm4[j*33+i]=(uint16_t)SQ[x+2048];
    }
    c->mht12=(uint32_t*)calloc((size_t)2u<<g_mbits,sizeof(uint32_t));
    c->mlen12=0; c->hkey12=0;
    c->mlen20=0; c->hkey20=0;
    c->mb2=0;
    for(j=0;j<8;j++){
        c->mb1[j]=0; c->mw2[j]=65536/8;
        for(i=0;i<6;i++) c->mw1[j][i]=0;
    }
    c->mht20=(uint32_t*)calloc((size_t)2u<<g_mbits,sizeof(uint32_t));
    c->ngtag=(uint32_t*)malloc((size_t)NGSIZE*sizeof(uint32_t));
    c->ngbest=(uint8_t*)calloc(NGSIZE,1);
    c->ngcnt =(uint8_t*)calloc(NGSIZE,1);
    c->ngtot =(uint8_t*)calloc(NGSIZE,1);
    c->ng2tag=(uint32_t*)malloc((size_t)NG2SIZE*sizeof(uint32_t));
    c->ng2best=(uint8_t*)calloc(NG2SIZE,1);
    c->ng2cnt =(uint8_t*)calloc(NG2SIZE,1);
    c->ng2tot =(uint8_t*)calloc(NG2SIZE,1);
    for(j=0;(size_t)j<NG2SIZE;j++) c->ng2tag[j]=0xFFFFFFFFu;
    for(j=0;(size_t)j<NGSIZE;j++) c->ngtag[j]=0xFFFFFFFFu;
    c->mht=(uint32_t*)calloc((size_t)1u<<g_mbits,sizeof(uint32_t));
    c->mpchain=(uint32_t*)calloc((size_t)g_bsz+16,sizeof(uint32_t));
    c->out=(uint8_t*)malloc((size_t)g_bsz + g_reflen + 16);
    return c;
}
static void cm_free(Cm*c){ int i; for(i=0;i<24;i++) if(c->t[i]) free(c->t[i]); free(c->w); free(c->mht); free(c->mpchain); free(c->mht12); free(c->mht20); free(c->ngtag); free(c->ngbest); free(c->ngcnt); free(c->ngtot); free(c->ng2tag); free(c->ng2best); free(c->ng2cnt); free(c->ng2tot); free(c->out); free(c->imap); free(c->imap2); free(c->apm1); free(c->apm2); free(c->apm3); free(c->apm4); free(c->w2); free(c); }

static inline uint32_t hmix(uint32_t x){ x*=0x9E3779B1u; x^=x>>15; x*=0x85EBCA6Bu; x^=x>>13; return x; }
static inline uint32_t hmix64(uint64_t x){ x^=x>>33; x*=0xFF51AFD7ED558CCDULL; x^=x>>29; x*=0xC4CEB9FE1A85EC53ULL; x^=x>>32; return (uint32_t)x; }

/* code one byte; returns produced byte. enc==NULL means decode */
/* ---- APM / SSE：自适应概率映射，二级 ---- */
static inline int apm_pp(const uint16_t *t, int pr, int cx){
    int s = STR[pr] + 2048;          /* 0..4095 */
    int i = s >> 7;                  /* 0..31 */
    int w = s & 127;
    int base = cx*33 + i;
    int v = (t[base]*(128-w) + t[base+1]*w) >> 7;
    if(v<1)v=1; if(v>4095)v=4095;
    return v;
}
static inline void apm_upd(uint16_t *t, int pr, int cx, int bit){
    int s = STR[pr] + 2048;
    int i = s >> 7;
    int w = s & 127;
    int base = cx*33 + i;
    int g = bit ? 4095 : 0;
    t[base]   = (uint16_t)(t[base]   + (((g - (int)t[base])   * (128-w)) >> 11));
    t[base+1] = (uint16_t)(t[base+1] + (((g - (int)t[base+1]) * w)       >> 11));
}

static inline int cm_byte(Cm*c, Enc*e, Dec*d, int inbyte, uint32_t *ctxh)
{
    uint64_t hist=c->hist;
    uint32_t h1=hmix((uint32_t)(hist&0xFF));
    uint32_t h2=hmix((uint32_t)(hist&0xFFFF)^0x51u);
    uint32_t h3=hmix((uint32_t)(hist&0xFFFFFF)^0xA3u);
    uint32_t h4=hmix((uint32_t)(hist&0xFFFFFFFFu)^0x17u);
    uint32_t h5=hmix64((hist&0xFFFFFFFFFFULL)^0x61u);
    uint32_t h6=hmix64((hist&0xFFFFFFFFFFFFULL)^0x2Bu);
    uint32_t h8=hmix64(hist^0x7Du);
    uint32_t hw=hmix(c->wordhash^0x3Fu);
    uint32_t hs=hmix((uint32_t)((hist>>8)&0xFFFF)^0xC7u);   /* 稀疏：跳过最近 1 字节 */
    /* 三路稀疏：最近 1 字节 + 远端第 SK_A/SK_B/SK_C 字节（复用 t[19..21]）*/
#ifndef SK_A
#define SK_A 4
#endif
#ifndef SK_B
#define SK_B 8
#endif
#ifndef SK_C
#define SK_C 6
#endif
    uint32_t hsp4=hmix((uint32_t)(((hist&0xFFu)|(((hist>>(8*(SK_A-1)))&0xFFu)<<8)))^0x1Fu);
    uint32_t hsp8=hmix((uint32_t)(((hist&0xFFu)|(((hist>>(8*(SK_B-1)))&0xFFu)<<8)))^0x6Du);
    uint32_t hsp6=hmix((uint32_t)(((hist&0xFFu)|(((hist>>(8*(SK_C-1)))&0xFFu)<<8)))^0x8Bu);
    uint32_t ictx=hmix((uint32_t)(hist&0xFFFF)^0x3Bu)&IMASK;
    uint8_t  ilast=c->imap[ictx];
    uint32_t hind=hmix(ictx^((uint32_t)ilast<<17)^0x5Du);
    int col=(c->linepos<255)?c->linepos:255;
    uint32_t hcol=hmix(((uint32_t)c->prevline[col])|((uint32_t)col<<8)
                       |((uint32_t)c->prevline[col?col-1:0]<<16)^0x77u);
    uint32_t hlex=hmix((uint32_t)(c->in_comment?1:0)
                       | ((uint32_t)(c->in_string?2:0)<<1)
                       | ((uint32_t)(c->bdepth>15?15:c->bdepth)<<3)
                       | ((uint32_t)c->atstart<<7)
                       | ((uint32_t)((c->linepos>31?31:c->linepos)&31)<<8));
    uint32_t ng2ctx=(uint32_t)(hist&0xFFFFu);
    uint32_t ng2idx=hmix(ng2ctx^0x3Du)&NG2MASK;
    int      ng2ok=(c->ng2tag[ng2idx]==ng2ctx && c->ng2tot[ng2idx]>0);
    int      ng2best=c->ng2best[ng2idx], ng2cnt=c->ng2cnt[ng2idx], ng2tot=c->ng2tot[ng2idx];
    uint32_t ngctx=(uint32_t)hmix64(hist&0xFFFFFFFFFFFFULL);
    uint32_t ngidx=hmix(ngctx^0xA7u)&(NGSIZE-1u);
    int      ngok=(c->ngtag[ngidx]==ngctx && c->ngtot[ngidx]>0);
    int      ngbest=c->ngbest[ngidx], ngcnt=c->ngcnt[ngidx], ngtot=c->ngtot[ngidx];
    uint32_t ic2=hmix((uint32_t)(hist&0xFFFFFF)^0xE1u)&0xFFFFu;
    uint32_t h_ind2=hmix(ic2^((uint32_t)c->imap2[ic2]<<11)^0xD3u);
    uint32_t hcls=hmix((uint32_t)CLS[hist&0xFF] | ((uint32_t)CLS[(hist>>8)&0xFF]<<4)
                       | ((uint32_t)CLS[(hist>>16)&0xFF]<<8) | ((uint32_t)CLS[(hist>>24)&0xFF]<<12));
    uint32_t hst=hmix((uint32_t)((c->sdepth&7) | ((c->stype&7)<<3) | ((c->spos&31)<<6) | ((c->slast&7)<<11)) ^ 0x51u);
    uint32_t hrun=hmix((uint32_t)(hist&0xFF)|((uint32_t)((c->runlen>31)?31:(c->runlen&31))<<8)^0x67u);
    uint32_t hwp=hmix(c->wordhash ^ ((uint32_t)(c->wordlen>31?31:c->wordlen)<<13));
    uint32_t hind2=hmix((uint32_t)(c->indent>15?15:c->indent) | ((uint32_t)(c->linepos>63?63:c->linepos)<<4)
                        | ((uint32_t)c->atstart<<11));
    uint32_t hsp2=hmix((uint32_t)(((hist>>8)&0xFF)|(((hist>>24)&0xFF)<<8)|(((hist>>40)&0xFF)<<16))^0x91u);
    uint32_t h12, h16;
    {
        uint32_t a=0x1234567u, b2=0x7654321u, c3=0x2468ACE1u; int t;
        for(t=1;t<=20;t++){
            uint8_t ch=(c->olen>=(size_t)t)?c->out[c->olen-t]:0;
            if(t<=12) a=(a*0x9E3779B1u)^ch;
            if(t<=16) b2=(b2*0x85EBCA6Bu)^ch;
            c3=(c3*0xC2B2AE35u)^ch;
        }
        h12=hmix(a); h16=hmix(b2);
        c->hkey12=((uint32_t)a)&((1u<<g_mbits)-1u);
        c->hkey20=((uint32_t)c3)&((1u<<g_mbits)-1u);
    }
    uint32_t idx[24];
    /* MLP 无需哈希表 */
    int c0=1, k;
    int mexp=1, mact=(c->mlen>0);
    int mexp12=1, mact12=(c->mlen12>0);
    uint8_t mbyte12=(mact12 && c->mptr12<c->olen)?c->out[c->mptr12]:0;
    int mexp20=1, mact20=(c->mlen20>0);
    uint8_t mbyte20=(mact20 && c->mptr20<c->olen)?c->out[c->mptr20]:0;
    uint8_t mbyte=(mact && c->mptr<c->olen)?c->out[c->mptr]:0;
    int st[NIN];
    int32_t *w=c->w;

    for(k=0;k<8;k++){
        uint32_t mm=0x2545F491u*(uint32_t)c0;
        int mctx=0;
        if(k<7){
            uint32_t c0a=(uint32_t)(c0<<1), c0b=c0a|1u;
            uint32_t ma=0x2545F491u*c0a, mb=0x2545F491u*c0b;
            __builtin_prefetch(&c->t[0][(h1^ma)&GMASK]);
            __builtin_prefetch(&c->t[1][(h2^ma)&GMASK]);
            __builtin_prefetch(&c->t[2][(h3^ma)&GMASK]);
            __builtin_prefetch(&c->t[3][(h4^ma)&GMASK]);
            __builtin_prefetch(&c->t[6][(hw^ma)&GMASK]);
            __builtin_prefetch(&c->t[7][(h5^ma)&GMASK]);
            __builtin_prefetch(&c->t[8][(hs^ma)&GMASK]);
            __builtin_prefetch(&c->t[9][(h12^ma)&GMASK]);
            __builtin_prefetch(&c->t[10][(h16^ma)&GMASK]);
            __builtin_prefetch(&c->t[11][(hind^ma)&GMASK]);
            __builtin_prefetch(&c->t[12][(hsp2^ma)&GMASK]);
            __builtin_prefetch(&c->t[13][(hcol^ma)&GMASK]);
            __builtin_prefetch(&c->t[14][(hcls^ma)&GMASK]);
            __builtin_prefetch(&c->t[15][(hwp^ma)&GMASK]);
            __builtin_prefetch(&c->t[16][(hind2^ma)&GMASK]);
            __builtin_prefetch(&c->t[17][(hlex^ma)&GMASK]);
            __builtin_prefetch(&c->t[18][(h_ind2^ma)&GMASK]);
            if(c->use6){ __builtin_prefetch(&c->t[4][(h6^ma)&GMASK]); __builtin_prefetch(&c->t[5][(h8^ma)&GMASK]); }
            __builtin_prefetch(&c->t[0][(h1^mb)&GMASK]);
            __builtin_prefetch(&c->t[1][(h2^mb)&GMASK]);
            __builtin_prefetch(&c->t[2][(h3^mb)&GMASK]);
            __builtin_prefetch(&c->t[3][(h4^mb)&GMASK]);
            __builtin_prefetch(&c->t[6][(hw^mb)&GMASK]);
            __builtin_prefetch(&c->t[7][(h5^mb)&GMASK]);
            __builtin_prefetch(&c->t[8][(hs^mb)&GMASK]);
            __builtin_prefetch(&c->t[9][(h12^mb)&GMASK]);
            __builtin_prefetch(&c->t[10][(h16^mb)&GMASK]);
            __builtin_prefetch(&c->t[11][(hind^mb)&GMASK]);
            __builtin_prefetch(&c->t[12][(hsp2^mb)&GMASK]);
            __builtin_prefetch(&c->t[13][(hcol^mb)&GMASK]);
            __builtin_prefetch(&c->t[14][(hcls^mb)&GMASK]);
            __builtin_prefetch(&c->t[15][(hwp^mb)&GMASK]);
            __builtin_prefetch(&c->t[16][(hind2^mb)&GMASK]);
            __builtin_prefetch(&c->t[17][(hlex^mb)&GMASK]);
            __builtin_prefetch(&c->t[18][(h_ind2^mb)&GMASK]);
            if(c->use6){ __builtin_prefetch(&c->t[4][(h6^mb)&GMASK]); __builtin_prefetch(&c->t[5][(h8^mb)&GMASK]); }
        }
        int32_t dot;
        int p, p1, pf, bit, err, mi, q;
        int apm_cx1=0, apm_cx2=0, apm_cx3=0, apm_cx4=0;
        int mlp_o=0;
        int mlp_hout_0=0,mlp_hout_1=0,mlp_hout_2=0,mlp_hout_3=0;
        int mlp_hout_4=0,mlp_hout_5=0,mlp_hout_6=0,mlp_hout_7=0;
        int mlp_i0=0,mlp_i1=0,mlp_i2=0,mlp_i3=0,mlp_i4=0,mlp_i5=0;
        int32_t *w2=c->w2;

        idx[0]=(h1^mm)&GMASK;
        idx[1]=(h2^mm)&GMASK;
        idx[2]=(h3^mm)&GMASK;
        idx[3]=(h4^mm)&GMASK;
        idx[6]=(hw^mm)&GMASK;
        idx[7]=(h5^mm)&GMASK;
        idx[8]=(hs^mm)&GMASK;
        idx[9]=(h12^mm)&GMASK;
        idx[10]=(h16^mm)&GMASK;
        idx[11]=(hind^mm)&GMASK;
        idx[12]=(hsp2^mm)&GMASK;
        idx[13]=(hcol^mm)&GMASK;
        idx[14]=(hcls^mm)&GMASK;
        idx[15]=(hwp^mm)&GMASK;
        idx[16]=(hind2^mm)&GMASK;
        idx[17]=(hlex^mm)&GMASK;
        idx[18]=(h_ind2^mm)&GMASK;
        idx[22]=(hrun^mm)&GMASK;
        idx[23]=(hst^mm)&GMASK;
        idx[19]=(hsp4^mm)&GMASK;
        idx[20]=(hsp8^mm)&GMASK;
        idx[21]=(hsp6^mm)&GMASK;
        st[0]=STR[c->smap[0][c->t[0][idx[0]]]];
        st[1]=(1<g_nicm)?STR[c->smap[1][c->t[1][idx[1]]]]:0;
        st[2]=(2<g_nicm)?STR[c->smap[2][c->t[2][idx[2]]]]:0;
        st[3]=(3<g_nicm)?STR[c->smap[3][c->t[3][idx[3]]]]:0;
        st[6]=(6<g_nicm)?STR[c->smap[6][c->t[6][idx[6]]]]:0;
        st[7]=(7<g_nicm)?STR[c->smap[7][c->t[7][idx[7]]]]:0;
        st[8]=(8<g_nicm)?STR[c->smap[8][c->t[8][idx[8]]]]:0;
        st[9]=(9<g_nicm)?STR[c->smap[9][c->t[9][idx[9]]]]:0;
        st[10]=(10<g_nicm)?STR[c->smap[10][c->t[10][idx[10]]]]:0;
        st[11]=(11<g_nicm)?STR[c->smap[11][c->t[11][idx[11]]]]:0;
        st[12]=(12<g_nicm)?STR[c->smap[12][c->t[12][idx[12]]]]:0;
        st[13]=(13<g_nicm)?STR[c->smap[13][c->t[13][idx[13]]]]:0;
        st[14]=(14<g_nicm)?STR[c->smap[14][c->t[14][idx[14]]]]:0;
        st[15]=(15<g_nicm)?STR[c->smap[15][c->t[15][idx[15]]]]:0;
        st[16]=(16<g_nicm)?STR[c->smap[16][c->t[16][idx[16]]]]:0;
        st[17]=(17<g_nicm)?STR[c->smap[17][c->t[17][idx[17]]]]:0;
        st[18]=(18<g_nicm)?STR[c->smap[18][c->t[18][idx[18]]]]:0;
        st[25]=STR[c->smap[22][c->t[22][idx[22]]]];
        st[26]=STR[c->smap[23][c->t[23][idx[23]]]];
        st[27]=STR[c->smap[19][c->t[19][idx[19]]]];
        st[28]=STR[c->smap[20][c->t[20][idx[20]]]];
        st[29]=STR[c->smap[21][c->t[21][idx[21]]]];
        if(c->use6){
            idx[4]=(h6^mm)&GMASK;
            idx[5]=(h8^mm)&GMASK;
            st[4]=(4<g_nicm)?STR[c->smap[4][c->t[4][idx[4]]]]:0;
            st[5]=(5<g_nicm)?STR[c->smap[5][c->t[5][idx[5]]]]:0;
        } else { st[4]=0; st[5]=0; }

        if(mact && c0==mexp){
            int pred=(mbyte>>(7-k))&1;
            uint32_t ml=c->mlen; if(ml>4095) ml=4095;
            st[19]=STR[c->msp[ml*2+(uint32_t)pred]];
        } else { mact=0; st[19]=0; }

        if(mact12 && c0==mexp12){
            int pred=(mbyte12>>(7-k))&1;
            uint32_t ml=c->mlen12; if(ml>4095) ml=4095;
            st[20]=STR[c->msp[8192+ml*2+(uint32_t)pred]];
        } else { mact12=0; st[20]=0; }

        if(mact20 && c0==mexp20){
            int pred=(mbyte20>>(7-k))&1;
            uint32_t ml=c->mlen20; if(ml>4095) ml=4095;
            st[22]=STR[c->msp[16384+ml*2+(uint32_t)pred]];
        } else { mact20=0; st[22]=0; }

        /* n-gram 精确计数：强度 = cnt/tot，方向 = 最可能字节在当前位的取值 */
        if(ngok){
            int prefix_ok = (ngbest>>(8-k)) == (c0-(1<<k));
            if(prefix_ok){
                int conf=(ngtot>0)?(ngcnt*255/ngtot):0;
                if(conf>255) conf=255;
                int pred=(ngbest>>(7-k))&1;
                int mag=conf*8;                 /* 0..2040 */
                st[21]= pred? mag : -mag;
            } else st[21]=0;

        /* 二阶 n-gram（2 字节上下文，兜底） */
        if(ng2ok){
            int prefix_ok2 = (ng2best>>(8-k)) == (c0-(1<<k));
            if(prefix_ok2){
                int conf2=(ng2tot>0)?(ng2cnt*255/ng2tot):0;
                if(conf2>255) conf2=255;
                int pred2=(ng2best>>(7-k))&1;
                int mag2=conf2*8;
                st[24]= pred2? mag2 : -mag2;
            } else st[24]=0;
        } else st[24]=0;
        } else st[21]=0;

        /* 二阶 n-gram（2 字节上下文，兜底） */
        if(ng2ok){
            int prefix_ok2 = (ng2best>>(8-k)) == (c0-(1<<k));
            if(prefix_ok2){
                int conf2=(ng2tot>0)?(ng2cnt*255/ng2tot):0;
                if(conf2>255) conf2=255;
                int pred2=(ng2best>>(7-k))&1;
                int mag2=conf2*8;
                st[24]= pred2? mag2 : -mag2;
            } else st[24]=0;
        } else st[24]=0;

        /* ---- MLP 前向（定点 Q16）---- */
        {
            int hin[6]; int hout[8]; int h, i2;
            hin[0]=st[0]>>1; hin[1]=st[3]>>1; hin[2]=st[6]>>1;
            hin[3]=st[11]>>1; hin[4]=st[19]>>1; hin[5]=st[21]>>1;
            for(h=0;h<8;h++){
                int32_t acc=c->mb1[h];
                for(i2=0;i2<6;i2++) acc+=(c->mw1[h][i2]*hin[i2])>>10;
                if(acc>1024) acc=1024; if(acc<-1024) acc=-1024;
                hout[h]=(int)acc;
            }
            {
                int32_t o=c->mb2;
                for(h=0;h<8;h++) o+=(c->mw2[h]*hout[h])>>10;
                if(o>1024) o=1024; if(o<-1024) o=-1024;
                mlp_o=(int)o;
                st[23]=mlp_o*2;                 /* 到拉升值域 -2048..2048 */
            }
            /* 权重更新放在比特确定之后，先把本轮的中间量留给下方使用 */
            mlp_hout_0=hout[0]; mlp_hout_1=hout[1]; mlp_hout_2=hout[2]; mlp_hout_3=hout[3];
            mlp_hout_4=hout[4]; mlp_hout_5=hout[5]; mlp_hout_6=hout[6]; mlp_hout_7=hout[7];
            mlp_i0=hin[0]; mlp_i1=hin[1]; mlp_i2=hin[2]; mlp_i3=hin[3]; mlp_i4=hin[4]; mlp_i5=hin[5];
        }

        mi=(c0<256)?c0:255;
        {
            int prevb0=(c->olen>0)?c->out[c->olen-1]:0;
            {
                uint32_t mbest=(c->mlen12>c->mlen)?c->mlen12:c->mlen;
                int mlq=0;
                if(mact||mact12){
                    if(mbest<8) mlq=1; else if(mbest<16) mlq=2; else if(mbest<24) mlq=3;
                    else if(mbest<48) mlq=4; else if(mbest<96) mlq=5;
                    else if(mbest<256) mlq=6; else mlq=7;
                }
                mctx = mi + (mlq<<8) + ((prevb0>>6)<<11);          /* 0..8191 */
            }
            int32_t *ww=w+mctx*NIN;
            dot=(ww[0]*st[0]+ww[1]*st[1]+ww[2]*st[2]+ww[3]*st[3]
                +ww[4]*st[4]+ww[5]*st[5]+ww[6]*st[6]+ww[7]*st[7]
                +ww[8]*st[8]+ww[9]*st[9]+ww[10]*st[10]+ww[11]*st[11]+ww[12]*st[12]+ww[13]*st[13]+ww[14]*st[14]+ww[15]*st[15]+ww[16]*st[16]+ww[17]*st[17]+ww[18]*st[18]+ww[19]*st[19]+ww[20]*st[20]+ww[21]*st[21]+ww[22]*st[22]+ww[23]*st[23]+ww[24]*st[24]+ww[25]*st[25]+ww[26]*st[26]+ww[27]*st[27]+ww[28]*st[28]+ww[29]*st[29])>>16;
        }
        if(dot>2047)dot=2047; if(dot<-2047)dot=-2047;
        p1=SQ[dot+2048];
        if(p1<1)p1=1; if(p1>4095)p1=4095;
        /* 第二层：复用已取出的 st 值，不新增任何内存访问 */
        {
            int32_t *ww2=w2+mi*3;
            int32_t d2=(ww2[0]*STR[p1]+ww2[1]*st[0]+ww2[2]*st[19])>>16;
            if(d2>2047)d2=2047; if(d2<-2047)d2=-2047;
            p=SQ[d2+2048];
            if(p<1)p=1; if(p>4095)p=4095;
        }
        {
            int prevb=(c->olen>0)?c->out[c->olen-1]:0;
            int cx1=mi;
            int cx2=((c0<<2)^(prevb>>2))&1023;
            int cx3=(int)(hmix((uint32_t)(c->hist&0xFFFF)^((uint32_t)c0<<8))&1023);
            int mlen_c=mact?((int)(c->mlen>31?31:c->mlen)):0;
            int cx4=((mlen_c<<5)|(mact?16:0)|((c0>>1)&15))&1023;
            /* 自适应计算：已极度自信（>96.4% 或 <3.6%）时跳过 4 级 APM */
            if(p > 2048+APMSKIP || p < 2048-APMSKIP){
                pf = p;
                apm_cx1 = -1; apm_cx2 = -1; apm_cx3 = -1; apm_cx4 = -1;
            } else {
                int q4=apm_pp(c->apm4,p,cx4);
                int q1=apm_pp(c->apm1,p,cx1);
                int q2=apm_pp(c->apm2,p,cx2);
                int q3=apm_pp(c->apm3,p,cx3);
                pf=(q1+q2+q3+q4)>>2;
                apm_cx3=cx3; apm_cx4=cx4;
                if(pf<1)pf=1; if(pf>4095)pf=4095;
                apm_cx1=cx1; apm_cx2=cx2;
            }
        }

        if(e){ bit=(inbyte>>(7-k))&1; enc_bit(e,pf,bit); }
        else if(d){ bit=dec_bit(d,pf); }
        else { bit=(inbyte>>(7-k))&1; }   /* 预热模式：只跑模型，不产生比特 */

        /* ---- MLP 训练（SGD，定点）---- */
        {
            int tgt2 = bit? 2048 : -2048;
            int err2 = tgt2 - (mlp_o*2);
            int h, i2;
            int hb[8]; int ih[6];
            hb[0]=mlp_hout_0; hb[1]=mlp_hout_1; hb[2]=mlp_hout_2; hb[3]=mlp_hout_3;
            hb[4]=mlp_hout_4; hb[5]=mlp_hout_5; hb[6]=mlp_hout_6; hb[7]=mlp_hout_7;
            ih[0]=mlp_i0; ih[1]=mlp_i1; ih[2]=mlp_i2; ih[3]=mlp_i3; ih[4]=mlp_i4; ih[5]=mlp_i5;
            c->mb2 += err2>>16;
            if(c->mb2>(1<<20))c->mb2=(1<<20); if(c->mb2<-(1<<20))c->mb2=-(1<<20);
            for(h=0;h<8;h++){
                int32_t d=(err2*hb[h])>>18;
                c->mw2[h]+=d;
                if(c->mw2[h]>(1<<20))c->mw2[h]=(1<<20);
                if(c->mw2[h]<-(1<<20))c->mw2[h]=-(1<<20);
                {
                    int32_t dh=(err2*c->mw2[h])>>20;
                    if(hb[h]>=1024||hb[h]<=-1024) dh=0;   /* 激活饱和，梯度截断 */
                    c->mb1[h]+=dh>>8;
                    if(c->mb1[h]>(1<<20))c->mb1[h]=(1<<20);
                    if(c->mb1[h]<-(1<<20))c->mb1[h]=-(1<<20);
                    for(i2=0;i2<6;i2++){
                        c->mw1[h][i2]+=(dh*ih[i2])>>20;
                        if(c->mw1[h][i2]>(1<<20))c->mw1[h][i2]=(1<<20);
                        if(c->mw1[h][i2]<-(1<<20))c->mw1[h][i2]=-(1<<20);
                    }
                }
            }
        }
        if(apm_cx1 >= 0){
            apm_upd(c->apm1, p, apm_cx1, bit);
            apm_upd(c->apm2, p, apm_cx2, bit);
            apm_upd(c->apm3, p, apm_cx3, bit);
            apm_upd(c->apm4, p, apm_cx4, bit);
        }
        {
            int e1=((bit<<12)-p1);
            int32_t *ww=w+mctx*NIN;
            for(q=0;q<NIN;q++){ ww[q]+=(e1*st[q])>>MIXSTEP; }
            for(q=0;q<NIN;q++){
                if(ww[q]>(1<<20))ww[q]=(1<<20);
                if(ww[q]<-(1<<20))ww[q]=-(1<<20);
            }
            {
                int e2=((bit<<12)-p);
                int32_t *ww2=w2+mi*3;
                ww2[0]+=(e2*STR[p1])>>14;
                ww2[1]+=(e2*st[0])>>14;
                ww2[2]+=(e2*st[19])>>14;
                for(q=0;q<3;q++){
                    if(ww2[q]>(1<<20))ww2[q]=(1<<20);
                    if(ww2[q]<-(1<<20))ww2[q]=-(1<<20);
                }
            }
        }
        {
          for(q=0;q<4;q++){ ICM_Q(q); }
          ICM_Q(6);
          ICM_Q(7);
          ICM_Q(8);
        ICM_Q(9);
        ICM_Q(10);
        ICM_Q(11);
        ICM_Q(12);
        ICM_Q(13);
        ICM_Q(14);
        ICM_Q(15);
        ICM_Q(16);
        ICM_Q(17);
        ICM_Q(18);
        ICM_Q(22);
        ICM_Q(23);
        ICM_Q(19);
        ICM_Q(20);
        ICM_Q(21);
          if(c->use6){
            for(q=4;q<6;q++){ ICM_Q(q); }
          }
        }
        if(mact && c0==mexp){
            int pred=(mbyte>>(7-k))&1;
            uint32_t ml=c->mlen; if(ml>4095) ml=4095;
            uint32_t mi2=ml*2+(uint32_t)pred; int tgt=bit?4095:1; uint16_t cur=c->msp[mi2];
            c->msp[mi2]=(uint16_t)(cur+((tgt-(int)cur)>>ICMSTEP));
            mexp=(mexp<<1)|pred;
        }
        if(mact12 && c0==mexp12){
            int pred=(mbyte12>>(7-k))&1;
            uint32_t ml=c->mlen12; if(ml>4095) ml=4095;
            uint32_t mi3=8192+ml*2+(uint32_t)pred; int t2=bit?4095:1; uint16_t cur=c->msp[mi3];
            c->msp[mi3]=(uint16_t)(cur+((t2-(int)cur)>>5));
            mexp12=(mexp12<<1)|pred;
        }
        if(mact20 && c0==mexp20){
            int pred=(mbyte20>>(7-k))&1;
            uint32_t ml=c->mlen20; if(ml>4095) ml=4095;
            uint32_t mi4=16384+ml*2+(uint32_t)pred; int t3=bit?4095:1; uint16_t cu=c->msp[mi4];
            c->msp[mi4]=(uint16_t)(cu+((t3-(int)cu)>>5));
            mexp20=(mexp20<<1)|pred;
        }
        c0=(c0<<1)|bit;
    }
    (void)ctxh;
    return c0&0xFF;
}

/* update match model + word model with the completed byte */
static inline void cm_after(Cm*c,int byte){
    c->out[c->olen++]=(uint8_t)byte;
    c->hist=(c->hist<<8)|(uint64_t)(uint8_t)byte;
    /* 词模型：字母/数字累积，其它字符清零 */
    if((byte>='a'&&byte<='z')||(byte>='A'&&byte<='Z')||(byte>='0'&&byte<='9')||byte=='_')
        c->wordhash=c->wordhash*0x2F1F9u + (uint32_t)(byte|0x20);
    else
        c->wordhash=0;
    if(byte=='\n'){
        memcpy(c->prevline,c->curline,256); memset(c->curline,0,256);
        c->linepos=0; c->indent=0; c->atstart=1; c->wordlen=0;
    } else {
        if(c->linepos<255){ c->curline[c->linepos]=(uint8_t)byte; }
        if(c->atstart && (byte==' '||byte=='\t')) c->indent++;
        else c->atstart=0;
        c->linepos++;
        if((byte>='a'&&byte<='z')||(byte>='A'&&byte<='Z')||(byte>='0'&&byte<='9')||byte=='_')
            c->wordlen++;
        else c->wordlen=0;
    }
    /* 词法状态 */
    if(c->in_comment){
        if(byte=='\n') c->in_comment=0;
    } else if(c->in_string){
        if(c->esc) c->esc=0;
        else if(byte=='\\') c->esc=1;
        else if(byte==c->in_string) c->in_string=0;
    } else {
        if(byte=='#') c->in_comment=1;
        else if(byte=='\''||byte=='"'){ c->in_string=byte; c->esc=0; }
        else if(byte=='('||byte=='['||byte=='{'){ if(c->bdepth<63) c->bdepth++; }
        else if(byte==')'||byte==']'||byte=='}'){ if(c->bdepth>0) c->bdepth--; }
    }
    {
        uint32_t ic=hmix((uint32_t)((c->hist>>8)&0xFFFF)^0x3Bu)&IMASK;
        c->imap[ic]=(uint8_t)byte;
        { uint32_t ic2b=hmix((uint32_t)((c->hist>>8)&0xFFFFFF)^0xE1u)&0xFFFFu;
          c->imap2[ic2b]=(uint16_t)((c->imap2[ic2b]<<8)|(uint8_t)byte); }      /* 记录本上下文之后出现的字节 */
    }
    if(c->mlen>0 && c->mptr<c->olen && c->out[c->mptr]==(uint8_t)byte){
        c->mptr++; c->mlen++;
    } else {
        c->mlen=0;
    }
    /* 第二路（12 字节）先推进，再用新上下文找候选 */
    if(c->mlen12>0 && c->mptr12<c->olen && c->out[c->mptr12]==(uint8_t)byte){
        c->mptr12++; c->mlen12++;
    } else { c->mlen12=0; }
    /* 二阶 n-gram 更新 */
    {
        uint32_t i2b=hmix((uint32_t)((c->hist>>8)&0xFFFFu)^0x3Du)&NG2MASK;
        uint32_t c2b=(uint32_t)((c->hist>>8)&0xFFFFu);
        if(c->ng2tag[i2b]==c2b){
            if(c->ng2best[i2b]==(uint8_t)byte){ if(c->ng2cnt[i2b]<255) c->ng2cnt[i2b]++; }
            else { if(c->ng2cnt[i2b]>1) c->ng2cnt[i2b]--; else { c->ng2best[i2b]=(uint8_t)byte; c->ng2cnt[i2b]=1; } }
            if(c->ng2tot[i2b]<255) c->ng2tot[i2b]++;
        } else {
            c->ng2tag[i2b]=c2b; c->ng2best[i2b]=(uint8_t)byte; c->ng2cnt[i2b]=1; c->ng2tot[i2b]=1;
        }
    }
    if((uint8_t)((c->hist>>8)&0xFF)==(uint8_t)byte){ if(c->runlen<255) c->runlen++; } else c->runlen=1;
    /* 结构状态推进：检测分隔符 */
    {
        int t=0;
        if(byte=='<') t=1; else if(byte=='>') t=-1;
        else if(byte=='[') t=2; else if(byte==']') t=-2;
        else if(byte=='{') t=3; else if(byte=='}') t=-3;
        else if(byte=='=') t=4;
        if(t>0){ if(c->sdepth<7) c->sdepth++; c->stype=t; c->spos=0; c->slast=t; }
        else if(t<0){ if(c->sdepth>0) c->sdepth--; c->stype=0; c->spos=0; c->slast=(-t); }
        else { if(c->spos<31) c->spos++; }
        if(c->slast>7) c->slast=7;
    }
    /* n-gram 精确计数更新 */
    {
        uint32_t idx2=hmix((uint32_t)hmix64((c->hist>>8)&0xFFFFFFFFFFFFULL)^0xA7u)&(NGSIZE-1u);
        uint32_t ctx2=(uint32_t)hmix64((c->hist>>8)&0xFFFFFFFFFFFFULL);
        if(c->ngtag[idx2]==ctx2){
            if(c->ngbest[idx2]==(uint8_t)byte){
                if(c->ngcnt[idx2]<255) c->ngcnt[idx2]++;
            } else {
                if(c->ngcnt[idx2]>1) c->ngcnt[idx2]--;
                else { c->ngbest[idx2]=(uint8_t)byte; c->ngcnt[idx2]=1; }
            }
            if(c->ngtot[idx2]<255) c->ngtot[idx2]++;
        } else {
            c->ngtag[idx2]=ctx2; c->ngbest[idx2]=(uint8_t)byte;
            c->ngcnt[idx2]=1; c->ngtot[idx2]=1;
        }
    }
    /* 第三路（20 字节） */
    if(c->mlen20>0 && c->mptr20<c->olen && c->out[c->mptr20]==(uint8_t)byte){
        c->mptr20++; c->mlen20++;
    } else { c->mlen20=0; }
    {
        uint32_t k3=c->hkey20<<1;
        uint32_t cs[2];
        cs[0]=c->mht20[k3]; cs[1]=c->mht20[k3+1];
        c->mht20[k3+1]=cs[0];
        c->mht20[k3]=(uint32_t)c->olen;
        if(c->mlen20==0){
            uint32_t best=0; int bestb=-1, ci;
            for(ci=0;ci<2;ci++){
                uint32_t cd=cs[ci];
                if(cd==0 || cd>=(uint32_t)c->olen) continue;
                size_t lim=(size_t)(c->olen-cd); if(lim>96) lim=96; if(lim>cd) lim=cd;
                int b=0;
                while((size_t)b<lim && c->out[c->olen-1-(size_t)b]==c->out[cd-1-(size_t)b]) b++;
                if(b>bestb){ bestb=b; best=cd; }
            }
            if(best && bestb>=11){ c->mlen20=(uint32_t)(bestb+1); c->mptr20=best; }
            else if(cs[0] && cs[0]<(uint32_t)c->olen){ c->mlen20=12; c->mptr20=cs[0]; }
        }
    }
    {
        uint32_t k2=c->hkey12<<1;
        uint32_t cands[2];
        cands[0]=c->mht12[k2]; cands[1]=c->mht12[k2+1];
        c->mht12[k2+1]=cands[0];
        c->mht12[k2]=(uint32_t)c->olen;
        if(c->mlen12==0){
            uint32_t best=0; int bestb=-1, ci;
            for(ci=0;ci<2;ci++){
                uint32_t cd=cands[ci];
                if(cd==0 || cd>=(uint32_t)c->olen) continue;
                size_t lim=(size_t)(c->olen-cd); if(lim>64) lim=64; if(lim>cd) lim=cd;
                int b=0;
                while((size_t)b<lim && c->out[c->olen-1-(size_t)b]==c->out[cd-1-(size_t)b]) b++;
                if(b>bestb){ bestb=b; best=cd; }
            }
            if(best && bestb>=7){
                c->mlen12=(uint32_t)(bestb+1); c->mptr12=best;
            } else if(cands[0] && cands[0]<(uint32_t)c->olen){
                /* 校验不通过时回退到最近候选，保证不丢匹配 */
                c->mlen12=8; c->mptr12=cands[0];
            }
        }
    }
    {
        uint32_t key=hmix64(c->hist&0xFFFFFFFFFFFFULL)&((1u<<g_mbits)-1u);
        uint32_t cand=c->mht[key];
        c->mpchain[c->olen]=cand;      /* 链入 */
        c->mht[key]=(uint32_t)c->olen;
        if(c->mlen==0 && cand>0 && cand<(uint32_t)c->olen){
#ifndef MATCH_DEPTH
#define MATCH_DEPTH 8
#endif
#ifndef BACK_MAX
#define BACK_MAX 16
#endif
            uint32_t best=cand, bestL=0, pp=cand;
            int tries=MATCH_DEPTH;
            while(pp>0 && pp<(uint32_t)c->olen && tries-->0){
                uint32_t L=0;
                while(L<BACK_MAX && pp>L && c->out[pp-1-L]==c->out[c->olen-1-L]) L++;
                if(L>bestL){ bestL=L; best=pp; }
                pp=c->mpchain[pp];
            }
            c->mlen=6; c->mptr=best;
        }
    }
}

/* 按块头 128KB 的 top-32 字节覆盖率判定档位：文本 >90% 走 4 模型（快），否则 6 模型 */
static int probe_use6(const uint8_t*in, size_t n){
    size_t sn = n < 131072 ? n : 131072;
    uint32_t cnt[256];
    size_t i; int k,j;
    memset(cnt,0,sizeof(cnt));
    for(i=0;i<sn;i++) cnt[in[i]]++;
    uint64_t sum=0;
    for(k=0;k<32;k++){
        int best=-1; uint32_t bv=0;
        for(j=0;j<256;j++){ if(cnt[j]>bv){ bv=cnt[j]; best=j; } }
        if(best<0||bv==0) break;
        sum+=bv; cnt[best]=0;
    }
    double cov = sn ? (double)sum/(double)sn : 0.0;
    return (cov > 0.90) ? 0 : 1;
}

/* ---- block codec ---- */
static size_t encode_block(const uint8_t*in,size_t n,uint8_t*out,size_t cap,int use6){
    Cm*c=cm_new(); c->use6=use6;
    Enc e; enc_init(&e,out,cap);
    size_t i;
    /* 预热：把参考文件完整过一遍模型（不编码）*/
    if(g_refbuf && g_reflen){
        for(i=0;i<g_reflen;i++){ int b=cm_byte(c,NULL,NULL,g_refbuf[i],NULL); cm_after(c,b); }
    }
    for(i=0;i<n;i++){ int b=cm_byte(c,&e,NULL,in[i],NULL); cm_after(c,b); }
    size_t pos=enc_end(&e);
    cm_free(c);
    if(e.ovf) return 0;
    return pos;
}

static int decode_block(const uint8_t*in,size_t inlen,uint8_t*out,size_t rawlen,int use6){
    Cm*c=cm_new(); c->use6=use6;
    Dec d; dec_init(&d,in,inlen);
    size_t i;
    /* 预热：与编码端完全相同的顺序 */
    if(g_refbuf && g_reflen){
        for(i=0;i<g_reflen;i++){ int b=cm_byte(c,NULL,NULL,g_refbuf[i],NULL); cm_after(c,b); }
    }
    for(i=0;i<rawlen;i++){ int b=cm_byte(c,NULL,&d,0,NULL); out[i]=(uint8_t)b; cm_after(c,b); }
    cm_free(c);
    return 0;
}

/* ---- container ---- */
static const char MAGIC[4]={'L','C','M','1'};

typedef struct { const uint8_t*in; size_t n; uint8_t*out; size_t cap; size_t result; int use6; } Job;
static DWORD WINAPI worker_proc(LPVOID p){
    Job*j=(Job*)p;
    j->result=encode_block(j->in,j->n,j->out,j->cap,j->use6);
    return 0;
}

static int do_compress(const char*src,const char*dst,int nt){
    FILE*f=fopen(src,"rb"); if(!f){fprintf(stderr,"cannot open %s\n",src);return 1;}
    _fseeki64(f,0,SEEK_END); long long total=_ftelli64(f); _fseeki64(f,0,SEEK_SET);
    FILE*g=fopen(dst,"wb"); if(!g){fprintf(stderr,"cannot write %s\n",dst);fclose(f);return 1;}
    /* adaptive block size: single-thread -> big block (ratio), multi-thread -> total/nt (parallel) */
    {
        int ntx = (nt<1)?1:nt;
        uint64_t want = (ntx>1) ? ((uint64_t)total/(uint64_t)ntx) : (uint64_t)total;
        uint64_t lo = 8ull<<20;
        uint64_t hi = (ntx>1) ? (64ull<<20) : (256ull<<20);
        if (want < lo) want = lo;
        if (want > hi) want = hi;
        g_bsz = (uint32_t)want;
    }
    /* 按可用物理内存限制线程数：每线程约 43 * 2^tbits 字节
       （23 张 ICM 表 + 6/12/20 字节匹配表 + 间接表 + n-gram 表） */
    {
        MEMORYSTATUSEX ms; ms.dwLength=sizeof(MEMORYSTATUSEX);
        if(GlobalMemoryStatusEx(&ms)){
            uint64_t avail=ms.ullAvailPhys*7/10;
            uint32_t nbpre=(uint32_t)((total+g_bsz-1)/g_bsz);
            uint32_t need=(nbpre< (uint32_t)nt) ? nbpre : (uint32_t)nt;
            uint64_t per;
            /* 自适应：先用全尺寸匹配表，放不下再逐步缩小 */
            g_mbits = g_tbits;
            for(;;){
                per=(((uint64_t)23)<<g_tbits)+(((uint64_t)20)<<g_mbits);
                if(per*(uint64_t)need <= avail) break;
                if(g_mbits<=18) break;
                g_mbits--;
            }
            { const char*eb=getenv("LCMBITS");
              if(eb){ int v=atoi(eb); if(v>=10&&v<=30) g_mbits=v; } }
            {
                int maxby=(int)(avail/per);
                if(maxby<1) maxby=1;
                if(nt>maxby){
                    fprintf(stderr,"[内存] 表%d 匹配表2^%d 每线程 %.2f GB, 可用 %.1f GB -> 线程 %d 限制为 %d\n",
                            g_tbits, g_mbits, (double)per/1073741824.0,
                            (double)ms.ullAvailPhys/1073741824.0, nt, maxby);
                    nt=maxby;
                } else {
                    fprintf(stderr,"[内存] 表%d 匹配表2^%d 每线程 %.2f GB, %d 线程够用\n",
                            g_tbits, g_mbits, (double)per/1073741824.0, nt);
                }
            }
        }
    }
    if(nt<1)nt=1;
    fwrite(MAGIC,1,4,g); uint8_t ver=2; fwrite(&ver,1,1,g);
    { uint8_t ur=(g_refbuf && g_reflen)?1:0; fwrite(&ur,1,1,g);
      if(ur){ uint64_t rh=ref_hash(g_refbuf,g_reflen); fwrite(&rh,8,1,g); } }
    { uint8_t tb=(uint8_t)g_tbits; fwrite(&tb,1,1,g);
      { uint8_t mb=(uint8_t)g_mbits; fwrite(&mb,1,1,g); } }
    uint32_t nb=(uint32_t)((total+g_bsz-1)/g_bsz), bsz=g_bsz;
    fwrite(&bsz,4,1,g); fwrite(&nb,4,1,g);
    uint64_t tot=(uint64_t)total; fwrite(&tot,8,1,g);

    if(nt<1)nt=1;
    if((uint32_t)nt>nb)nt=(int)(nb?nb:1);
    Job*jobs=(Job*)calloc((size_t)nt,sizeof(Job));
    HANDLE*th=(HANDLE*)calloc((size_t)nt,sizeof(HANDLE));
    uint8_t**inb=(uint8_t**)calloc((size_t)nt,sizeof(uint8_t*));
    int i;
    size_t cap=(size_t)g_bsz+(g_bsz>>3)+65536;
    for(i=0;i<nt;i++){ jobs[i].cap=cap; jobs[i].out=(uint8_t*)malloc(cap); inb[i]=(uint8_t*)malloc(g_bsz); }

    uint64_t ob=4+1+4+4+8;
    double t0=qnow();
    uint32_t b=0;
    while(b<nb){
        int batch=nt; if((uint32_t)batch>nb-b) batch=(int)(nb-b);
        int k;
        for(k=0;k<batch;k++){
            uint32_t bi=b+(uint32_t)k;
            uint64_t off=(uint64_t)bi*g_bsz; size_t want=g_bsz;
            if(off+want>(uint64_t)total) want=(size_t)((uint64_t)total-off);
            if(fread(inb[k],1,want,f)!=want){fprintf(stderr,"read error\n");return 1;}
            jobs[k].in=inb[k]; jobs[k].n=want;
            jobs[k].use6 = g_force_mode ? (g_force_mode==6) : probe_use6(inb[k],want);
            th[k]=CreateThread(NULL,0,worker_proc,&jobs[k],0,NULL);
        }
        WaitForMultipleObjects((DWORD)batch,th,TRUE,INFINITE);
        for(k=0;k<batch;k++){
            CloseHandle(th[k]);
            size_t want=jobs[k].n, cn=jobs[k].result;
            uint32_t crc=crc32_of(inb[k],want);
            uint8_t md=(uint8_t)(jobs[k].use6?6:4);
            if(cn==0||cn>=want){
                uint8_t m=0; fwrite(&m,1,1,g); fwrite(&md,1,1,g);
                uint32_t rl=(uint32_t)want,cl=(uint32_t)want;
                fwrite(&rl,4,1,g);fwrite(&cl,4,1,g);fwrite(&crc,4,1,g);
                fwrite(inb[k],1,want,g); ob+=14+want;
            } else {
                uint8_t m=1; fwrite(&m,1,1,g); fwrite(&md,1,1,g);
                uint32_t rl=(uint32_t)want,cl=(uint32_t)cn;
                fwrite(&rl,4,1,g);fwrite(&cl,4,1,g);fwrite(&crc,4,1,g);
                fwrite(jobs[k].out,1,cn,g); ob+=14+cn;
            }
        }
        b+=(uint32_t)batch;
        fprintf(stderr,"\r  block %u/%u ",b>nb?nb:b,nb);
    }
    double t1=qnow(); fclose(f); fclose(g);
    for(i=0;i<nt;i++){ free(jobs[i].out); free(inb[i]); }
    free(jobs); free(th); free(inb);
    double sec=(double)(t1-t0);
    fprintf(stderr,"\n");
    printf("orig    : %lld bytes\n",total);
    printf("comp    : %llu bytes\n",(unsigned long long)ob);
    printf("ratio   : %.3fx\n", ob?(double)total/(double)ob:0);
    printf("time    : %.2f s   threads %d\n",sec,nt);
    printf("speed   : %.2f MB/s\n", sec>0?(double)total/sec/1048576.0:0);
    return 0;
}

typedef struct { const uint8_t*in; size_t inlen; uint8_t*out; size_t rawlen;
                 uint8_t method; int ok; uint32_t crc; int use6; } DJob;
static DWORD WINAPI dworker(LPVOID p){
    DJob*j=(DJob*)p;
    if(j->method==0){ memcpy(j->out,j->in,j->rawlen); j->ok=1; }
    else j->ok=(decode_block(j->in,j->inlen,j->out,j->rawlen,j->use6)==0);
    return 0;
}

static int do_decompress(const char*src,const char*dst){
    FILE*f=fopen(src,"rb"); if(!f){fprintf(stderr,"cannot open %s\n",src);return 1;}
    char mg[4]; if(fread(mg,1,4,f)!=4||memcmp(mg,MAGIC,4)){fprintf(stderr,"not lzcm file\n");return 1;}
    { int vr=fgetc(f); int ur=(vr>=2)?fgetc(f):0;
      if(ur){
          uint64_t rh=0; if(fread(&rh,8,1,f)!=1) return 1;
          if(!g_refbuf || !g_reflen){ fprintf(stderr,"this file needs a reference (-LCREF)\n"); return 1; }
          if(ref_hash(g_refbuf,g_reflen)!=rh){ fprintf(stderr,"reference mismatch\n"); return 1; }
      } else { g_refbuf=NULL; g_reflen=0; }
    }
    { int tb=fgetc(f); if(tb>=14&&tb<=29) g_tbits=tb;
      int mb=fgetc(f); if(mb>=14&&mb<=26) g_mbits=mb; if(g_mbits>g_tbits) g_mbits=g_tbits; }
    uint32_t bsz,nb; uint64_t total;
    if(fread(&bsz,4,1,f)!=1||fread(&nb,4,1,f)!=1||fread(&total,8,1,f)!=1)return 1;
    g_bsz = bsz;
    FILE*g=fopen(dst,"wb"); if(!g){fprintf(stderr,"cannot write %s\n",dst);return 1;}

    int nt=0;
    SYSTEM_INFO si; GetSystemInfo(&si); nt=(int)si.dwNumberOfProcessors;
    if(nt<1)nt=1; if(nt>16)nt=16; if((uint32_t)nt>nb)nt=(int)(nb?nb:1);

    DJob *dj=(DJob*)calloc((size_t)nt,sizeof(DJob));
    HANDLE *th=(HANDLE*)calloc((size_t)nt,sizeof(HANDLE));
    uint8_t **cb=(uint8_t**)calloc((size_t)nt,sizeof(uint8_t*));
    size_t cap=(size_t)bsz+(bsz>>3)+65536;
    int i;
    for(i=0;i<nt;i++){ dj[i].out=(uint8_t*)malloc(bsz); cb[i]=(uint8_t*)malloc(cap); }

    /* 先读入全部块头与数据到临时文件位置，逐批解码 */
    uint64_t w=0; double t0=qnow();
    uint32_t b=0;
    while(b<nb){
        int batch=nt; if((uint32_t)batch>nb-b) batch=(int)(nb-b);
        int k;
        for(k=0;k<batch;k++){
            uint8_t m=(uint8_t)fgetc(f); uint8_t md=(uint8_t)fgetc(f); uint32_t rl,cl,crc;
            if(fread(&rl,4,1,f)!=1||fread(&cl,4,1,f)!=1||fread(&crc,4,1,f)!=1){fprintf(stderr,"bad header\n");return 1;}
            if(cl>cap){fprintf(stderr,"block too big\n");return 1;}
            if(fread(cb[k],1,cl,f)!=cl){fprintf(stderr,"read error\n");return 1;}
            dj[k].in=cb[k]; dj[k].inlen=cl; dj[k].rawlen=rl; dj[k].method=m; dj[k].ok=-1; dj[k].use6=(md==6);
            dj[k].crc=crc;
            th[k]=CreateThread(NULL,0,dworker,&dj[k],0,NULL);
        }
        WaitForMultipleObjects((DWORD)batch,th,TRUE,INFINITE);
        for(k=0;k<batch;k++){
            CloseHandle(th[k]);
            if(!dj[k].ok){fprintf(stderr,"\nblock %u decode failed\n",b+(uint32_t)k);return 1;}
            if(crc32_of(dj[k].out,dj[k].rawlen)!=dj[k].crc){fprintf(stderr,"\nblock %u crc fail\n",b+(uint32_t)k);return 1;}
            fwrite(dj[k].out,1,dj[k].rawlen,g); w+=dj[k].rawlen;
        }
        b+=(uint32_t)batch;
        fprintf(stderr,"\r  block %u/%u ",b>nb?nb:b,nb);
    }
    double t1=qnow(); fclose(f); fclose(g);
    for(i=0;i<nt;i++){ free(dj[i].out); free(cb[i]); }
    free(dj); free(th); free(cb);
    fprintf(stderr,"\n");
    double sec=(double)(t1-t0);
    printf("out     : %llu bytes (expect %llu)\n",(unsigned long long)w,(unsigned long long)total);
    printf("time    : %.2f s   speed %.2f MB/s   threads %d\n",sec,sec>0?(double)w/sec/1048576.0:0,nt);
    return w==total?0:1;
}

int main(int argc,char**argv){
    if(argc<4){fprintf(stderr,"usage:\n  lcmxn c <in> <out> [threads] [4|6] [tbits 14-22]\n  lzcm d <in> <out>\n");return 1;}
    crc_init(); tables_init(); cls_init();
    { const char*e=getenv("LCREF");
      if(e && e[0]){
          FILE*rf=fopen(e,"rb");
          if(rf){
              _fseeki64(rf,0,SEEK_END); long long rn=_ftelli64(rf); _fseeki64(rf,0,SEEK_SET);
              if(rn>0){ uint8_t*buf=(uint8_t*)malloc((size_t)rn);
                  if(buf && fread(buf,1,(size_t)rn,rf)==(size_t)rn){ g_refbuf=buf; g_reflen=(size_t)rn; } }
              fclose(rf);
          } else fprintf(stderr,"cannot open reference %s\n",e);
      } }
    { const char*e=getenv("LCNICM"); if(e){ int v=atoi(e); if(v>=1&&v<=19) g_nicm=v; }
      { const char*e2=getenv("LCTB"); if(e2){ int v=atoi(e2); if(v>=14&&v<=29) g_tbits=v; } } }
    int r;
    if(argv[1][0]=='c'){
        int nt=(argc>=5)?atoi(argv[4]):0;
        if(argc>=6){ int mm=atoi(argv[5]); if(mm==4||mm==6) g_force_mode=mm; }
        if(argc>=7){ int tb=atoi(argv[6]); if(tb>=14&&tb<=29) g_tbits=tb; if(g_mbits>g_tbits) g_mbits=g_tbits; }
        if(nt<=0){SYSTEM_INFO si;GetSystemInfo(&si);nt=(int)si.dwNumberOfProcessors; if(nt<1)nt=1; if(nt>8)nt=8;}
        r=do_compress(argv[2],argv[3],nt);
    } else if(argv[1][0]=='d') r=do_decompress(argv[2],argv[3]);
    else {fprintf(stderr,"unknown cmd\n");r=1;}
    return r;
}
