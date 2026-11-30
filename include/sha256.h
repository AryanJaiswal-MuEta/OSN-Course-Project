#ifndef OSN_SHA256_H
#define OSN_SHA256_H
#include <stddef.h>
#include <stdint.h>
struct sha256 {
    uint32_t h[8];
    uint64_t bytes;
    unsigned char buf[64];
    size_t used;
};
void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s,const void *data,size_t size);
void sha256_final(struct sha256 *s,char hex[65]);
int sha256_fd(int fd,char hex[65]);
#endif
