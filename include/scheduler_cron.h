#ifndef OSN_SCHEDULER_CRON_H
#define OSN_SCHEDULER_CRON_H
#include "scheduler_service.h"
#define CRON_CAP 1024
struct sched_cron {
    int id,active;
    uint32_t every;
    uint64_t next_ms,runs;
    int blocked;
    struct job_req req;
    struct sched_cron *next;
};
struct sched_crons {
    struct sched_cron *head,*tail,*cursor;
    int next_id;
    size_t count;
};
void sched_crons_init(struct sched_crons *c);
void sched_crons_free(struct sched_crons *c);
int sched_cron_add(struct sched_crons *c,struct sched_service *svc,const char *user,
                   const struct job_req *req,uint32_t every,int has_deps,
                   uint64_t now,int *cron_id,int *job_id);
int sched_cron_cancel(struct sched_crons *c,const char *user,int id);
void sched_crons_tick(struct sched_crons *c,struct sched_service *svc,uint64_t now);
#endif
