#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "scheduler_cron.h"

void sched_crons_init(struct sched_crons *c)
{
    *c=(struct sched_crons){.next_id=1};
}
void sched_crons_free(struct sched_crons *c)
{
    struct sched_cron *curr,*next;
    for(curr=c->head;curr;curr=next){ next=curr->next; free(curr); }
    sched_crons_init(c);
}
static void injected(struct scheduler *s,struct sched_cron *c,int id)
{
    c->runs++;
    sched_note(s,"Cron %d injected Job %d (run #%llu)",c->id,id,(unsigned long long)c->runs);
}
int sched_cron_add(struct sched_crons *c,struct sched_service *svc,const char *user,
                   const struct job_req *req,uint32_t every,int has_deps,
                   uint64_t now,int *cron_id,int *job_id)
{
    struct sched_cron *ptr;
    int err;
    uint64_t interval=(uint64_t)every*1000;
    if(!c||!svc||!svc->s||!req||!cron_id||!job_id||!every||has_deps||
       !user_valid(user)||now>UINT64_MAX-interval) return S_BAD_INPUT;
    if(c->count>=CRON_CAP) return S_QUEUE_FULL;
    if(c->next_id==INT_MAX) return S_ID_LIMIT;
    ptr=calloc(1,sizeof(*ptr));
    if(!ptr) return S_NO_MEMORY;
    // Template aur pehli copy ek saath accept honge. Queue full pe half cron nahi banega.
    err=sched_submit(svc,user,req,now,job_id);
    if(err!=S_OK){ free(ptr); return err; }
    ptr->req=job_find(svc->s,*job_id)->req;
    ptr->id=c->next_id++; ptr->active=1; ptr->every=every; ptr->next_ms=now+interval;
    if(c->tail) c->tail->next=ptr; else c->head=ptr;
    c->tail=ptr; c->count++; *cron_id=ptr->id;
    injected(svc->s,ptr,*job_id);
    return S_OK;
}
int sched_cron_cancel(struct sched_crons *c,const char *user,int id)
{
    struct sched_cron *curr;
    if(!c||!user_valid(user)||id<=0) return S_BAD_INPUT;
    for(curr=c->head;curr&&curr->id!=id;curr=curr->next){}
    if(!curr) return S_NOT_FOUND;
    if(strcmp(curr->req.user,user)) return S_FORBIDDEN;
    if(!curr->active) return S_BAD_STATE;
    curr->active=0;
    return S_OK;
}
void sched_crons_tick(struct sched_crons *c,struct sched_service *svc,uint64_t now)
{
    struct sched_cron *curr;
    int id,err;
    unsigned int budget=64;
    size_t visited=0;
    if(!c||!svc||!svc->s) return;
    curr=c->cursor?c->cursor:c->head;
    for(;curr&&visited<c->count&&budget;visited++,curr=c->cursor){
        c->cursor=curr->next?curr->next:c->head;
        if(!curr->active||now<curr->next_ms) continue;
        // Ek copy/template/pass, max 64 total. Full queue mein due time rakho;
        // occurrence silently drop nahi hogi aur timer loop bhi block nahi hoga.
        err=sched_submit(svc,curr->req.user,&curr->req,now,&id);
        if(err!=S_OK){
            if(!curr->blocked) sched_note(svc->s,"Cron %d delayed: %s",curr->id,sched_error(err));
            curr->blocked=1; continue;
        }
        budget--; curr->blocked=0; injected(svc->s,curr,id);
        if(curr->next_ms>UINT64_MAX-(uint64_t)curr->every*1000){
            curr->active=0;
            sched_note(svc->s,"Cron %d stopped: timer range exhausted",curr->id);
        }else curr->next_ms+=(uint64_t)curr->every*1000;
    }
}
