#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "server.h"
#include "sha256.h"

#define BINARY_CAP (64u*1024u*1024u)

static int snapshot(struct artifact *a)
{
    struct stat before,after;
    struct sha256 hash;
    unsigned char buf[65536];
    ssize_t n,w;
    size_t off;
    uint64_t total=0;
    FILE *temp=NULL;
    int in=-1,fd=-1,ret=ART_FAILED;
    if(!strchr(a->path,'/')) return ART_PATH;
    in=open(a->path,O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    if(in<0){
        if(errno==ENOENT||errno==EACCES||errno==ENOTDIR) return ART_PATH;
        goto done;
    }
    if(fstat(in,&before)<0) goto done;
    if(!S_ISREG(before.st_mode)){ errno=EINVAL; goto done; }
    if(before.st_size<0||(uint64_t)before.st_size>BINARY_CAP){ errno=EFBIG; goto done; }
    temp=tmpfile();
    if(!temp) goto done;
    fd=fileno(temp);
    if(fcntl(fd,F_SETFD,FD_CLOEXEC)<0) goto done;
    sha256_init(&hash);
    for(;;){
        n=read(in,buf,sizeof(buf));
        if(n<0&&errno==EINTR) continue;
        if(n<0) goto done;
        if(!n) break;
        if((uint64_t)n>BINARY_CAP-total){ errno=EFBIG; goto done; }
        sha256_update(&hash,buf,(size_t)n);
        for(off=0;off<(size_t)n;off+=(size_t)w){
            w=write(fd,buf+off,(size_t)n-off);
            if(w<0&&errno==EINTR){ w=0; continue; }
            if(w<=0) goto done;
        }
        total+=(uint64_t)n;
    }
    if(fstat(in,&after)<0) goto done;
    if(before.st_size!=after.st_size||before.st_mtime!=after.st_mtime||before.st_ctime!=after.st_ctime||
       total!=(uint64_t)before.st_size
#ifdef __APPLE__
       ||before.st_mtimespec.tv_nsec!=after.st_mtimespec.tv_nsec||before.st_ctimespec.tv_nsec!=after.st_ctimespec.tv_nsec
#else
       ||before.st_mtim.tv_nsec!=after.st_mtim.tv_nsec||before.st_ctim.tv_nsec!=after.st_ctim.tv_nsec
#endif
       ){ errno=EBUSY; goto done; }
    // Digest aur transfer dono isi private immutable snapshot se hain.
    // Original path baad mein edit/delete ho toh retry ka content nahi badlega.
    sha256_final(&hash,a->key);
    a->fd=fcntl(fd,F_DUPFD_CLOEXEC,3);
    if(a->fd<0) goto done;
    a->size=total; ret=ART_READY;
done:
    if(ret==ART_FAILED) snprintf(a->reason,sizeof(a->reason),"executable preparation failed: %s",strerror(errno));
    if(temp) fclose(temp);
    if(in>=0) close(in);
    return ret;
}

static void *prepare_thread(void *arg)
{
    struct artifacts *a=arg;
    struct artifact *curr;
    int state;
    pthread_mutex_lock(&a->lock);
    for(;;){
        for(curr=a->head;curr&&curr->state!=ART_NEW;curr=curr->next){}
        if(a->stop) break;
        if(!curr){ pthread_cond_wait(&a->changed,&a->lock); continue; }
        curr->state=ART_BUSY;
        pthread_mutex_unlock(&a->lock);
        state=snapshot(curr);
        pthread_mutex_lock(&a->lock); curr->state=(enum artifact_state)state;
        unsigned char byte=1;
        // Nonblocking notify: pipe already full ho toh poll wakeup pending hai.
        (void)write(a->notify[1],&byte,1);
    }
    pthread_mutex_unlock(&a->lock);
    return NULL;
}
int artifacts_init(struct artifacts *a)
{
    memset(a,0,sizeof(*a)); a->notify[0]=a->notify[1]=-1;
    if(pthread_mutex_init(&a->lock,NULL)) return -1;
    if(pthread_cond_init(&a->changed,NULL)){ pthread_mutex_destroy(&a->lock); return -1; }
    if(pipe(a->notify)<0) goto fail;
    for(int i=0;i<2;i++)
        if(fcntl(a->notify[i],F_SETFD,FD_CLOEXEC)<0||fcntl(a->notify[i],F_SETFL,O_NONBLOCK)<0) goto fail;
    if(pthread_create(&a->thread,NULL,prepare_thread,a)) goto fail;
    a->initialized=1; return 0;
fail:
    if(a->notify[0]>=0) close(a->notify[0]);
    if(a->notify[1]>=0) close(a->notify[1]);
    a->notify[0]=a->notify[1]=-1;
    pthread_cond_destroy(&a->changed); pthread_mutex_destroy(&a->lock); return -1;
}
void artifacts_free(struct artifacts *a)
{
    struct artifact *curr,*next;
    if(!a->initialized) return;
    pthread_mutex_lock(&a->lock); a->stop=1; pthread_cond_signal(&a->changed); pthread_mutex_unlock(&a->lock);
    pthread_join(a->thread,NULL);
    for(curr=a->head;curr;curr=next){ next=curr->next; if(curr->fd>=0) close(curr->fd); free(curr); }
    close(a->notify[0]); close(a->notify[1]);
    pthread_cond_destroy(&a->changed); pthread_mutex_destroy(&a->lock); a->initialized=0;
}
static struct artifact *find(struct artifacts *a,int id)
{
    struct artifact *curr;
    for(curr=a->head;curr;curr=curr->next) if(curr->id==id) return curr;
    return NULL;
}
void artifacts_prepare(struct server *ctx,uint64_t now)
{
    struct artifacts *a=&ctx->artifacts;
    struct artifact *curr;
    struct job *j;
    pthread_mutex_lock(&a->lock);
    for(j=ctx->sched.jobs;j;j=j->next){
        curr=find(a,j->id);
        if(j->state!=QUEUED&&j->state!=WAITING){
            if(curr&&curr->state>=ART_READY&&j->state!=RUNNING&&j->state!=LOST&&curr->fd>=0){ close(curr->fd); curr->fd=-1; }
            continue;
        }
        if(!curr){
            curr=calloc(1,sizeof(*curr));
            if(!curr){ j->artifact_pending=1; continue; }
            curr->id=j->id; curr->fd=-1; strcpy(curr->path,j->req.path);
            if(a->tail) a->tail->next=curr; else a->head=curr; a->tail=curr;
            pthread_cond_signal(&a->changed);
        }
        j->artifact_pending=curr->state==ART_NEW||curr->state==ART_BUSY;
        if(j->artifact_pending||curr->applied) continue;
        curr->applied=1;
        if(curr->state==ART_READY){
            sched_content_set(&ctx->sched,j->id,curr->key);
            sched_note(&ctx->sched,"Job %d executable SHA-256 %s (%llu bytes)",j->id,curr->key,(unsigned long long)curr->size);
        }else if(curr->state==ART_PATH){
            sched_note(&ctx->sched,"Job %d uses worker-local path/PATH execution",j->id);
        }else{
            // Remote reservation abhi nahi hai. Pending slot release karke
            // FAILED publish karo; dependency cascade normal core path se hogi.
            j->state=FAILED; j->end_ms=now; ctx->sched.pending--;
            snprintf(j->reason,sizeof(j->reason),"%s",curr->reason);
            sched_release_holds(&ctx->sched,j->id);
            sched_note(&ctx->sched,"Job %d -> FAILED: %s",j->id,j->reason);
        }
    }
    pthread_mutex_unlock(&a->lock);
    sched_dependencies(&ctx->sched,now);
}

static struct artifact *prepared(struct peer *p,int id)
{
    struct artifact *a;
    pthread_mutex_lock(&p->ctx->artifacts.lock);
    a=find(&p->ctx->artifacts,id);
    pthread_mutex_unlock(&p->ctx->artifacts.lock);
    return a;
}
int artifact_begin(struct peer *p,struct job *j)
{
    struct artifact *a=prepared(p,j->id);
    if(p->sending.id||!a||!a->applied||j->run_id>UINT32_MAX) return -1;
    p->sending=(struct artifact_send){.id=j->id,.run=j->run_id};
    return artifact_pump(p);
}
int artifact_pump(struct peer *p)
{
    struct artifact_send *t=&p->sending;
    struct artifact *a;
    struct job *j;
    unsigned char buf[65552];
    size_t size;
    ssize_t n;
    if(!t->id||p->failed||transport_wants_write(&p->trans)) return 0;
    j=job_find(&p->ctx->sched,t->id);
    if(!j||j->worker_id!=p->worker_id||j->run_id!=t->run||!j->dispatch_pending){ *t=(struct artifact_send){0}; return 0; }
    if(j->stop_pending) return 0;
    a=prepared(p,t->id); if(!a) return -1;
    pack32(buf,(uint32_t)t->id); pack32(buf+4,(uint32_t)t->run);
    if(t->stage==0){
        t->stage=1;
        if(j->checkpoint_no){
            unsigned char *cp=malloc(20+j->checkpoint_size);
            if(!cp) return -1;
            memcpy(cp,buf,8); pack64(cp+8,j->checkpoint_no); pack32(cp+16,(uint32_t)j->checkpoint_size);
            if(j->checkpoint_size) memcpy(cp+20,j->checkpoint,j->checkpoint_size);
            int err=server_queue(p,JOB_RESTORE,0,cp,20+j->checkpoint_size); free(cp); return err;
        }
    }
    if(t->stage==1){
        if(a->state==ART_PATH) t->stage=6;
        else if(!t->misses&&sched_cached(worker_find(&p->ctx->sched,p->worker_id),a->key)){
            memcpy(buf+8,a->key,64); t->stage=5;
            sched_note(&p->ctx->sched,"Job %d cache reference on worker %d",j->id,p->worker_id);
            return server_queue(p,EXEC_REFERENCE,0,buf,72);
        }else{
            pack64(buf+8,a->size); buf[16]=0; buf[17]=64; memcpy(buf+18,a->key,64); t->stage=2; t->offset=0;
            sched_note(&p->ctx->sched,"Job %d transferring executable to worker %d",j->id,p->worker_id);
            return server_queue(p,EXEC_BEGIN,0,buf,82);
        }
    }
    if(t->stage==2){
        // One bounded chunk per readiness pass; heartbeat/client polling keeps running.
        if(t->offset<a->size){
            size=a->size-t->offset>65536?65536:(size_t)(a->size-t->offset);
            do{ n=pread(a->fd,buf+16,size,(off_t)t->offset); }while(n<0&&errno==EINTR);
            if(n<=0) return -1;
            pack64(buf+8,t->offset); t->offset+=(uint64_t)n;
            return server_queue(p,EXEC_CHUNK,0,buf,(size_t)n+16);
        }
        t->stage=5;
        return server_queue(p,EXEC_END,0,buf,8);
    }
    if(t->stage==6){
        size=strlen(j->req.path);
        pack32(buf+8,(uint32_t)j->req.need.cores); pack64(buf+12,(uint64_t)j->req.need.ram);
        pack32(buf+20,(uint32_t)j->req.need.gpu); pack32(buf+24,(uint32_t)j->req.time_limit);
        buf[28]=(unsigned char)(size>>8); buf[29]=(unsigned char)size; memcpy(buf+30,j->req.path,size);
        pack32(buf+30+size,0);
        int err=server_queue(p,JOB_ASSIGN,0,buf,size+34); *t=(struct artifact_send){0}; return err;
    }
    return 0;
}
int artifact_reply(struct peer *p,const struct protocol_message *msg)
{
    struct artifact_send *t=&p->sending;
    struct artifact *a;
    const unsigned char *buf=(const unsigned char *)msg->payload;
    if(msg->payload_len<8||!t->id||wire32(buf)!=(uint32_t)t->id||wire32(buf+4)!=t->run) return S_STALE_RUN;
    if(t->stage!=5) return S_BAD_STATE;
    a=prepared(p,t->id); if(!a) return S_BAD_STATE;
    if(msg->type==EXEC_READY){
        if(msg->payload_len!=8) return S_BAD_INPUT;
        t->stage=6;
        sched_cache_set(&p->ctx->sched,p->worker_id,a->key,1);
    }else{
        if(msg->payload_len!=72||memcmp(buf+8,a->key,64)||t->misses) return S_BAD_INPUT;
        sched_cache_set(&p->ctx->sched,p->worker_id,a->key,0);
        t->misses++; t->stage=1; t->offset=0;
        sched_note(&p->ctx->sched,"Job %d cache miss; resending same execution on worker %d",t->id,p->worker_id);
    }
    sched_loop_request(&p->ctx->loop); return S_OK;
}
