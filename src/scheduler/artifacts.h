#ifndef OSN_ARTIFACTS_H
#define OSN_ARTIFACTS_H
#include <pthread.h>
#include "scheduler.h"
#include "protocol.h"
struct server;
struct peer;
enum artifact_state { ART_NEW,ART_BUSY,ART_READY,ART_PATH,ART_FAILED };
struct artifact {
    int id,fd,applied;
    enum artifact_state state;
    uint64_t size;
    char path[PATH_LEN],key[65],reason[160];
    struct artifact *next;
};
struct artifacts {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    int initialized,stop,notify[2];
    struct artifact *head,*tail;
};
struct artifact_send {
    int id,stage,misses;
    uint64_t run,offset;
};
int artifacts_init(struct artifacts *a);
void artifacts_free(struct artifacts *a);
void artifacts_prepare(struct server *ctx,uint64_t now);
int artifact_begin(struct peer *p,struct job *j);
int artifact_pump(struct peer *p);
int artifact_reply(struct peer *p,const struct protocol_message *msg);
#endif
