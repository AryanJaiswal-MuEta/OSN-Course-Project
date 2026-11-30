#include <errno.h>
#include <string.h>
#include <unistd.h>
#include "sha256.h"

// SHA-256 compression/padding: NIST FIPS 180-4. Ye content digest hai,
// registry lookup/hash-table nahi. Test vectors aur hashlib se verify kiya hai.
static const uint32_t k[64]={
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};
static uint32_t rotr(uint32_t x,unsigned n){ return x>>n|x<<(32-n); }
static void block(struct sha256 *s,const unsigned char *p)
{
    uint32_t w[64],a,b,c,d,e,f,g,h,t1,t2,x,y;
    int i;
    for(i=0;i<16;i++) w[i]=(uint32_t)p[i*4]<<24|(uint32_t)p[i*4+1]<<16|(uint32_t)p[i*4+2]<<8|p[i*4+3];
    for(i=16;i<64;i++){
        x=w[i-15]; y=w[i-2];
        w[i]=w[i-16]+(rotr(x,7)^rotr(x,18)^(x>>3))+w[i-7]+(rotr(y,17)^rotr(y,19)^(y>>10));
    }
    a=s->h[0]; b=s->h[1]; c=s->h[2]; d=s->h[3]; e=s->h[4]; f=s->h[5]; g=s->h[6]; h=s->h[7];
    for(i=0;i<64;i++){
        t1=h+(rotr(e,6)^rotr(e,11)^rotr(e,25))+((e&f)^(~e&g))+k[i]+w[i];
        t2=(rotr(a,2)^rotr(a,13)^rotr(a,22))+((a&b)^(a&c)^(b&c));
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    s->h[0]+=a; s->h[1]+=b; s->h[2]+=c; s->h[3]+=d;
    s->h[4]+=e; s->h[5]+=f; s->h[6]+=g; s->h[7]+=h;
}
void sha256_init(struct sha256 *s)
{
    *s=(struct sha256){.h={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                 0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}};
}
void sha256_update(struct sha256 *s,const void *data,size_t size)
{
    const unsigned char *p=data;
    size_t n;
    s->bytes+=size;
    while(size){
        n=64-s->used; if(n>size) n=size;
        memcpy(s->buf+s->used,p,n); s->used+=n; p+=n; size-=n;
        if(s->used==64){ block(s,s->buf); s->used=0; }
    }
}
void sha256_final(struct sha256 *s,char hex[65])
{
    static const char digits[]="0123456789abcdef";
    uint64_t bits=s->bytes*8;
    unsigned char pad[128]={0x80};
    size_t n=s->used<56?56-s->used:120-s->used;
    int i;
    sha256_update(s,pad,n);
    for(i=0;i<8;i++) pad[i]=(unsigned char)(bits>>(56-i*8));
    sha256_update(s,pad,8);
    for(i=0;i<32;i++){
        unsigned char x=(unsigned char)(s->h[i/4]>>(24-(i%4)*8));
        hex[2*i]=digits[x>>4]; hex[2*i+1]=digits[x&15];
    }
    hex[64]=0;
}
int sha256_fd(int fd,char hex[65])
{
    struct sha256 s;
    unsigned char buf[65536];
    off_t off=0;
    ssize_t n;
    sha256_init(&s);
    for(;;){
        n=pread(fd,buf,sizeof(buf),off);
        if(n<0&&errno==EINTR) continue;
        if(n<0) return -1;
        if(!n) break;
        sha256_update(&s,buf,(size_t)n); off+=n;
    }
    sha256_final(&s,hex); return 0;
}
