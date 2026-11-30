#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "logging.h"
#include "server.h"

struct owner_event {
    char user[USER_LEN],text[320];
    int public;
    struct owner_event *next;
};
void server_log(const char *msg,void *arg)
{
    struct server *ctx=arg;
    struct owner_event *e;
    struct job *j;
    int id,is_job,is_worker;
    log_line("SCHEDULER","%s",msg);
    if(!ctx) return;
    is_job=sscanf(msg,"Job %d",&id)==1;
    is_worker=!is_job&&sscanf(msg,"Worker %d",&id)==1;
    // Har checkpoint/quota debug line client pe spam nahi karni. State
    // transitions + submit notifications hi asynchronous user events hain.
    if(is_job&&!strstr(msg,"->")&&!strstr(msg,"CANCELLED")&&!strstr(msg,"dispatch FAILED")&&
       !strstr(msg,"submitted by")) return;
    if(!is_job&&!is_worker) return;
    e=calloc(1,sizeof(*e)); if(!e) return;
    if(is_job){
        j=job_find(&ctx->sched,id);
        if(!j){ free(e); return; }
        strcpy(e->user,j->req.user);
    }else e->public=1; // Worker availability is public, as in nodes output.
    snprintf(e->text,sizeof(e->text),"%s",msg);
    if(ctx->event_tail) ctx->event_tail->next=e; else ctx->events=e;
    ctx->event_tail=e;
    // Deferred sending keeps core callbacks read-only and request replies
    // ordered before events created during the same command.
}
void server_events_flush(struct server *ctx)
{
    struct owner_event *e,*next;
    size_t i;
    for(e=ctx->events;e;e=next){
        next=e->next;
        for(i=0;i<MAX_PEERS;i++){
            struct peer *p=&ctx->peers[i];
            if(p->fd<0||p->failed||p->worker_id||!p->user[0]) continue;
            if(e->public||!strcmp(p->user,e->user)) server_queue(p,CLIENT_EVENT,0,e->text,strlen(e->text));
        }
        free(e);
    }
    ctx->events=ctx->event_tail=NULL;
}
