#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "scheduler_cron.h"

static int checks;
#define CHECK(x) do{ checks++; if(!(x)){ fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); exit(1); } }while(0)
int main(void)
{
    struct scheduler s;
    struct sched_service svc;
    struct sched_crons crons;
    struct job_req req={0};
    struct job *j;
    int cid,jid,id,w,i;
    uint64_t run,due;
    strcpy(req.path,"true"); req.need=(struct resource){1,64,2}; req.time_limit=30;
    req.prio=3; req.group=9; req.preemptible=1;
    sched_init(&s); sched_service_init(&svc,&s,NULL,NULL,NULL); sched_crons_init(&crons);
    CHECK(sched_cron_add(&crons,&svc,"alice",&req,0,0,100,&cid,&jid)==S_BAD_INPUT);
    CHECK(sched_cron_add(&crons,&svc,"alice",&req,2,1,100,&cid,&jid)==S_BAD_INPUT);
    CHECK(!s.job_count&&!crons.count);
    CHECK(sched_cron_add(&crons,&svc,"alice",&req,2,0,100,&cid,&jid)==S_OK);
    CHECK(cid==1&&jid==1&&crons.head->runs==1&&s.job_count==1);
    CHECK(worker_add(&s,(struct resource){2,128,4},100,&w)==S_OK);
    CHECK(job_start(&s,jid,w,100,&run)==S_OK);
    sched_crons_tick(&crons,&svc,2099); CHECK(s.job_count==1);
    sched_crons_tick(&crons,&svc,2100);
    CHECK(s.job_count==2&&job_find(&s,jid)->state==RUNNING&&crons.head->runs==2);
    j=job_find(&s,2);
    CHECK(j->req.preemptible==1&&j->req.group==9&&j->req.prio==3&&j->req.need.gpu==2);
    CHECK(!strcmp(j->req.user,"alice"));
    CHECK(sched_cron_cancel(&crons,"bob",cid)==S_FORBIDDEN);
    CHECK(sched_cron_cancel(&crons,"alice",9999)==S_NOT_FOUND);
    due=crons.head->next_ms;
    for(i=1;i<QUEUE_CAP;i++) CHECK(sched_submit(&svc,"alice",&req,2100,&id)==S_OK);
    CHECK(s.pending==QUEUE_CAP);
    sched_crons_tick(&crons,&svc,due);
    CHECK(crons.head->runs==2&&crons.head->next_ms==due&&crons.head->blocked);
    CHECK(job_cancel_pending(&s,2,"free slot",due)==S_OK);
    sched_crons_tick(&crons,&svc,due+1000);
    CHECK(crons.head->runs==3&&crons.head->next_ms==due+2000&&!crons.head->blocked);
    CHECK(s.pending==QUEUE_CAP);
    CHECK(sched_cron_cancel(&crons,"alice",cid)==S_OK);
    CHECK(sched_cron_cancel(&crons,"alice",cid)==S_BAD_STATE);
    sched_crons_tick(&crons,&svc,due+10000); CHECK(crons.head->runs==3);
    CHECK(job_find(&s,jid)->state==RUNNING);
    CHECK(sched_cron_add(&crons,&svc,"alice",&req,1,0,due,&cid,&jid)==S_QUEUE_FULL);
    CHECK(crons.count==1&&crons.next_id==2);
    sched_crons_free(&crons); sched_free(&s);

    sched_init(&s); sched_service_init(&svc,&s,NULL,NULL,NULL); sched_crons_init(&crons);
    for(i=0;i<70;i++) CHECK(sched_cron_add(&crons,&svc,"alice",&req,1,0,0,&cid,&jid)==S_OK);
    sched_crons_tick(&crons,&svc,1000);
    CHECK(s.job_count==134);
    sched_crons_tick(&crons,&svc,1000);
    CHECK(s.job_count==140); // Rotation ensures templates 65..70 are not starved.
    CHECK(crons.tail->runs==2);
    sched_crons_free(&crons); sched_free(&s);
    printf("PASS cron admission/overlap/inheritance/ownership/full-queue: %d checks\n",checks);
    return 0;
}
