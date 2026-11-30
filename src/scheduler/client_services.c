#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "server.h"

static int terminal(enum job_state state)
{
    return state==COMPLETED||state==FAILED||state==CANCELLED||state==FAILED_PERMANENT;
}
static int log_data(struct peer *p,int id,uint64_t run,const void *data,size_t size,uint64_t request)
{
    unsigned char buf[16396];
    const unsigned char *ptr=data;
    size_t n;
    // Binary safe, NUL bytes se output truncate nahi hoga. Chunk bounded rakho.
    while(size){
        n=size>16384?16384:size;
        pack32(buf,(uint32_t)id); pack64(buf+4,run); memcpy(buf+12,ptr,n);
        if(server_queue(p,LOGS_DATA,request,buf,n+12)) return -1;
        ptr+=n; size-=n;
    }
    return 0;
}
static int log_end(struct peer *p,const struct job *j,uint64_t request)
{
    unsigned char buf[100];
    int n;
    pack32(buf,(uint32_t)j->id); pack32(buf+4,(uint32_t)j->state);
    n=snprintf((char *)buf+8,sizeof(buf)-8,"-- Job %d finished --",j->id);
    return server_queue(p,LOGS_END,request,buf,(size_t)n+8);
}
void server_follow_output(struct server *ctx,const struct job *j,const void *buf,size_t size)
{
    size_t i;
    for(i=0;i<MAX_PEERS;i++){
        struct peer *p=&ctx->peers[i];
        if(p->fd<0||p->failed||p->worker_id||p->follow_id!=j->id||strcmp(p->user,j->req.user)) continue;
        log_data(p,j->id,j->run_id,buf,size,p->follow_request);
    }
}
void server_follow_finish(struct server *ctx)
{
    size_t i;
    struct job *j;
    for(i=0;i<MAX_PEERS;i++){
        struct peer *p=&ctx->peers[i];
        if(p->fd<0||p->failed||!p->follow_id) continue;
        j=job_find(&ctx->sched,p->follow_id);
        if(j&&terminal(j->state)){
            log_end(p,j,p->follow_request); p->follow_id=0; p->follow_request=0;
        }
    }
}

static int list_crons(struct peer *p,uint64_t request)
{
    struct sched_cron *c;
    char buf[30000];
    size_t used=0;
    int n;
    for(c=p->ctx->crons.head;c;c=c->next){
        if(strcmp(c->req.user,p->user)||!c->active) continue;
        n=snprintf(buf+used,sizeof(buf)-used,
            "id=%d every=%u runs=%llu user=%s command=%s cores=%d ram=%lld gpu=%d prio=%d group=%d preemptible=%d\n",
            c->id,c->every,(unsigned long long)c->runs,c->req.user,c->req.path,
            c->req.need.cores,c->req.need.ram,c->req.need.gpu,c->req.prio,c->req.group,c->req.preemptible);
        if(n<0||(size_t)n>=sizeof(buf)-used)
            return server_reply(p,request,S_BUFFER_SMALL,0,"cron list too large");
        used+=(size_t)n;
    }
    buf[used]=0;
    return server_reply(p,request,S_OK,0,used?buf:"No active crons");
}

int server_services(struct peer *p,const struct protocol_message *msg,uint64_t now)
{
    const unsigned char *buf=(const unsigned char *)msg->payload;
    size_t size=msg->payload_len;
    struct job *j;
    struct sched_status status;
    char text[96];
    int id,err;
    (void)now;
    if(msg->type==CRONS_QUERY){
        if(size) return server_reply(p,msg->request_id,S_BAD_INPUT,0,"crons expects empty payload");
        return list_crons(p,msg->request_id);
    }
    if((msg->type==LOGS_QUERY||msg->type==JOB_OUTPUT)&&size!=5)
        return server_reply(p,msg->request_id,S_BAD_INPUT,0,"logs expects job:u32 follow:u8");
    if((msg->type==LOGS_UNFOLLOW||msg->type==CRON_CANCEL)&&size!=4)
        return server_reply(p,msg->request_id,S_BAD_INPUT,0,"expected id:u32");
    if(size<4||!wire32(buf)||wire32(buf)>INT_MAX)
        return server_reply(p,msg->request_id,S_BAD_INPUT,0,"invalid id");
    id=(int)wire32(buf);
    if(msg->type==CRON_CANCEL){
        err=sched_cron_cancel(&p->ctx->crons,p->user,id);
        if(err==S_OK) sched_note(&p->ctx->sched,"Cron %d cancelled by %s",id,p->user);
        return server_reply(p,msg->request_id,err,id,
            err==S_OK?"Cron cancelled; existing jobs unchanged":
            err==S_BAD_STATE?"Cron already cancelled":err==S_NOT_FOUND?"Unknown cron":sched_error(err));
    }
    err=sched_status_owned(&p->ctx->svc,p->user,id,&status);
    if(err!=S_OK) return server_reply(p,msg->request_id,err,id,sched_error(err));
    if(msg->type==LOGS_UNFOLLOW){
        if(p->follow_id==id){ p->follow_id=0; p->follow_request=0; }
        return server_reply(p,msg->request_id,S_OK,id,"Unfollowed");
    }
    if(buf[4]>1) return server_reply(p,msg->request_id,S_BAD_INPUT,id,"invalid follow flag");
    j=job_find(&p->ctx->sched,id);
    p->follow_id=0; p->follow_request=0;
    snprintf(text,sizeof(text),"%s bytes=%zu terminal=%d",buf[4]?"Following logs":"Logs snapshot",
             j->output_size,terminal(j->state));
    if(server_reply(p,msg->request_id,S_OK,id,text)) return -1;
    if(log_data(p,id,j->run_id,j->output,j->output_size,msg->request_id)) return -1;
    if(terminal(j->state)) return log_end(p,j,msg->request_id);
    if(buf[4]){ p->follow_id=id; p->follow_request=msg->request_id; }
    return 0;
}
