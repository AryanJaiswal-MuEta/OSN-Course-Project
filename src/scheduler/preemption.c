#include <stdlib.h>
#include "scheduler.h"

static int enough(struct resource free_res,struct resource need)
{
    return free_res.cores>=need.cores&&free_res.ram>=need.ram&&free_res.gpu>=need.gpu;
}

static int before(const struct job *a,const struct job *b,uint64_t now,enum sched_policy policy)
{
    int pa=policy==SCHED_PRIORITY_ORDER?sched_priority(a,now):a->req.prio;
    int pb=policy==SCHED_PRIORITY_ORDER?sched_priority(b,now):b->req.prio;
    if(pa!=pb) return pa>pb;
    if(a->submit_ms!=b->submit_ms) return a->submit_ms>b->submit_ms;
    return a->id>b->id;
}

int sched_preempt_ordered(struct scheduler *s,int id,uint64_t now,
                          enum sched_policy policy,int *worker_id)
{
    struct job *j=job_find(s,id),*curr,**victims,*temp;
    struct worker *w;
    struct resource free_res;
    size_t n,i,k,take;
    if(!s||!worker_id||(policy!=SCHED_FIFO_ORDER&&policy!=SCHED_PRIORITY_ORDER)) return S_BAD_INPUT;
    if(!j) return S_NOT_FOUND;
    if(j->artifact_pending||!sched_job_eligible(s,j)||sched_quota_skip(s,j)||
       (policy==SCHED_PRIORITY_ORDER?sched_priority(j,now):j->req.prio)!=1||j->preempt_worker)
        return S_BAD_STATE;
    if(sched_fit(s,j)) return S_BAD_STATE;
    if(s->job_count>SIZE_MAX/sizeof(*victims)) return S_NO_MEMORY;
    victims=malloc(s->job_count*sizeof(*victims));
    if(!victims) return S_NO_MEMORY;
    for(w=s->workers;w;w=w->next){
        if(w->state!=ALIVE||w->dispatch_blocked||w->preempt_for||!enough(w->total,j->req.need)) continue;
        n=0;
        for(curr=s->jobs;curr;curr=curr->next){
            if(curr->worker_id!=w->id||curr->state!=RUNNING||!curr->req.preemptible||curr->stop_pending)
                continue;
            victims[n++]=curr;
        }
        // List chhoti hogi; insertion sort mein global comparator context nahi chahiye.
        for(i=1;i<n;i++){
            temp=victims[i]; k=i;
            while(k&&before(temp,victims[k-1],now,policy)){ victims[k]=victims[k-1]; k--; }
            victims[k]=temp;
        }
        free_res=worker_free(w);
        for(take=0;take<n&&!enough(free_res,j->req.need);take++){
            free_res.cores+=victims[take]->req.need.cores;
            free_res.ram+=victims[take]->req.need.ram;
            free_res.gpu+=victims[take]->req.need.gpu;
        }
        if(!take||!enough(free_res,j->req.need)) continue;
        // Puri feasibility prove hone ke baad hi stop intents publish karo.
        // Worker lock se freed resources koi third job nahi chura sakti.
        w->preempt_for=id; j->preempt_worker=w->id;
        for(i=0;i<take;i++){
            victims[i]->stop_pending=S_STOP_PREEMPT; victims[i]->hold_for=id;
            victims[i]->stop_ms=now;
            sched_note(s,"Job %d preempt requested for priority-1 job %d",victims[i]->id,id);
        }
        *worker_id=w->id;
        free(victims);
        return S_OK;
    }
    free(victims);
    return S_NO_RESOURCE;
}

int sched_preempt(struct scheduler *s,int id,uint64_t now,int *worker_id)
{
    return sched_preempt_ordered(s,id,now,SCHED_PRIORITY_ORDER,worker_id);
}

int sched_preempt_next(struct scheduler *s,enum sched_policy policy,uint64_t now)
{
    struct job *j;
    int worker_id,err;
    if(!s||(policy!=SCHED_FIFO_ORDER&&policy!=SCHED_PRIORITY_ORDER)) return S_BAD_INPUT;
    for(j=s->jobs;j;j=j->next){
        if(!sched_job_eligible(s,j)||sched_quota_skip(s,j)) continue;
        if(!j->artifact_pending&&(policy==SCHED_PRIORITY_ORDER?sched_priority(j,now):j->req.prio)==1&&
           !j->preempt_worker&&!sched_fit(s,j)){
            err=sched_preempt_ordered(s,j->id,now,policy,&worker_id);
            if(err!=S_NO_RESOURCE) return err;
            // PRIORITY mein impossible head ke peeche feasible urgent job ho
            // sakti hai. FIFO mein head blocking waise hi preserve karni hai.
        }
        if(policy==SCHED_FIFO_ORDER) break;
    }
    return S_NOT_FOUND;
}

void sched_refresh_holds(struct scheduler *s)
{
    struct worker *w;
    struct job *j;
    if(!s) return;
    for(w=s->workers;w;w=w->next){
        if(!w->preempt_for) continue;
        j=job_find(s,w->preempt_for);
        if(!j||j->state!=QUEUED||j->stop_pending==S_STOP_CANCEL||
           w->state==DEAD||w->state==DRAINING||sched_quota_skip(s,j)){
            sched_note(s,"Preemption hold for job %d released: beneficiary/worker no longer eligible",w->preempt_for);
            sched_release_holds(s,w->preempt_for);
        }
    }
}
