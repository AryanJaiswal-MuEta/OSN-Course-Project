#ifndef OSN_SCHED_SERVER_H
#define OSN_SCHED_SERVER_H
#include "scheduler_loop.h"
#include "scheduler_service.h"
#include "transport.h"
#include "scheduler_cron.h"
#include "artifacts.h"

#define MAX_PEERS 256
struct server;
struct peer {
    int fd,worker_id,failed;
    char user[USER_LEN];
    uint64_t connected_ms;
    int follow_id;
    uint64_t follow_request;
    struct artifact_send sending;
    struct transport trans;
    struct server *ctx;
};
struct server {
    struct scheduler sched;
    struct sched_service svc;
    struct sched_crons crons;
    struct artifacts artifacts;
    struct sched_loop loop;
    enum sched_policy policy;
    int port,listen_fd,udp_fd;
    struct peer peers[MAX_PEERS];
    struct owner_event *events,*event_tail;
};

uint32_t wire32(const unsigned char *p);
uint64_t wire64(const unsigned char *p);
void pack32(unsigned char *p,uint32_t n);
void pack64(unsigned char *p,uint64_t n);
int server_queue(struct peer *p,int type,uint64_t request,const void *buf,size_t size);
int server_message(const struct protocol_message *msg,void *arg);
int server_assign(struct peer *p,struct job *j);
void server_stops(struct server *ctx);
void server_close(struct peer *p);
void server_log(const char *msg,void *arg);
int server_reply(struct peer *p,uint64_t req,int err,int id,const char *text);
int server_services(struct peer *p,const struct protocol_message *msg,uint64_t now);
void server_follow_output(struct server *ctx,const struct job *j,const void *buf,size_t size);
void server_follow_finish(struct server *ctx);
void server_events_flush(struct server *ctx);
#endif
