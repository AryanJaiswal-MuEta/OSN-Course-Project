#include "scheduler.h"

int sched_priority(const struct job *j,uint64_t now)
{
    uint64_t extra=j->state==QUEUED&&now>=j->queue_ms?now-j->queue_ms:0;
    uint64_t age=j->wait_ms/10000+extra/10000;
    age+=(j->wait_ms%10000+extra%10000)/10000;
    return age>=(uint64_t)(j->req.prio-1)?1:j->req.prio-(int)age;
}

int sched_pick_next(const struct scheduler *s,enum sched_policy policy,
                    uint64_t now,struct sched_pick *out)
{
    const struct job *j,*best=NULL;
    const struct worker *w,*target=NULL;
    int prio,best_prio=4,queued=0;
    if(!s||!out||(policy!=SCHED_FIFO_ORDER&&policy!=SCHED_PRIORITY_ORDER))
        return S_BAD_INPUT;
    *out=(struct sched_pick){0,0};
    for(j=s->jobs;j;j=j->next){
        if(!sched_job_eligible(s,j)||sched_quota_skip(s,j)) continue;
        queued=1;
        if(policy==SCHED_FIFO_ORDER){
            // List submission order mein hai; head fit nahi hua toh wait.
            best=j;
            target=sched_fit(s,j);
            break;
        }
        prio=sched_priority(j,now);
        // Equal priority mein pehle wala hi rakho. Non-fitting job ko
        // skip karo, taaki uske peeche wali job abhi chal sake.
        if(prio>=best_prio) continue;
        w=sched_fit(s,j);
        if(!w||w->dispatch_blocked) continue;
        best=j;
        target=w;
        best_prio=prio;
        if(prio==1) break;
    }
    if(!queued) return S_NOT_FOUND;
    if(!target||target->dispatch_blocked) return S_NO_RESOURCE;
    out->job_id=best->id;
    out->worker_id=target->id;
    return S_OK;
}

int sched_dispatch_next(struct scheduler *s,enum sched_policy policy,
                        uint64_t now,struct sched_pick *out)
{
    struct job *j;
    const struct worker *w;
    int rank,prio,worker_id,err,queued=0;
    if(!s||!out||(policy!=SCHED_FIFO_ORDER&&policy!=SCHED_PRIORITY_ORDER)) return S_BAD_INPUT;
    *out=(struct sched_pick){0,0};
    // Priority 1..3 ke andar list already submission order mein hai.
    // FIFO mein single pass hoga aur aging ordering ko change nahi karegi.
    for(rank=1;rank<=(policy==SCHED_PRIORITY_ORDER?3:1);rank++){
        for(j=s->jobs;j;j=j->next){
            if(!sched_job_eligible(s,j)) continue;
            prio=policy==SCHED_PRIORITY_ORDER?sched_priority(j,now):j->req.prio;
            if(policy==SCHED_PRIORITY_ORDER&&prio!=rank) continue;
            if(sched_quota_skip(s,j)) continue;
            queued=1;
            w=sched_fit(s,j);
            if(w&&!w->dispatch_blocked){out->job_id=j->id;out->worker_id=w->id;return S_OK;}
            // Isi urgent job ka no-fit pehle handle karo. Saari lower-priority
            // jobs start karne ke baad alag preemption pass lagana galat order hai.
            if(!w&&prio==1&&!j->artifact_pending&&!j->preempt_worker){
                err=sched_preempt_ordered(s,j->id,now,policy,&worker_id);
                if(err!=S_OK&&err!=S_NO_RESOURCE&&err!=S_BAD_STATE) return err;
            }
            if(policy==SCHED_FIFO_ORDER) return S_NO_RESOURCE;
        }
    }
    return queued?S_NO_RESOURCE:S_NOT_FOUND;
}
