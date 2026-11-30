#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "protocol.h"
#include "transport.h"
#include "worker_discovery.h"

#define MAX_LINE 4096
struct client {
    struct transport trans;
    struct worker_config cfg;
    char user[32],line[MAX_LINE];
    size_t len,log_left;
    int fd,logged,pending_type,eof,discard,broken,log_terminal;
    uint32_t seq,pending,log_req,log_job;
    uint64_t deadline;
    volatile sig_atomic_t follow;
};
static volatile sig_atomic_t stop,detach;
static struct client *active;

static void interrupted(int sig)
{
    if(sig==SIGINT&&active&&active->follow) detach=1;
    else stop=1;
}
static void put16(unsigned char *p,uint16_t n){ p[0]=(unsigned char)(n>>8);p[1]=(unsigned char)n; }
static void put32(unsigned char *p,uint32_t n){ for(int i=3;i>=0;i--){p[i]=(unsigned char)n;n>>=8;} }
static void put64(unsigned char *p,uint64_t n){ for(int i=7;i>=0;i--){p[i]=(unsigned char)n;n>>=8;} }
static uint16_t get16(const unsigned char *p){ return (uint16_t)((p[0]<<8)|p[1]); }
static uint32_t get32(const unsigned char *p){ return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }
static int number(const char *s,uint64_t min,uint64_t max,uint64_t *out)
{
    char *end;
    unsigned long long n;
    if(!s||!*s) return 0;
    for(const char *p=s;*p;p++) if(*p<'0'||*p>'9') return 0;
    errno=0;n=strtoull(s,&end,10);
    if(errno||*end||n<min||n>max) return 0;
    *out=n;return 1;
}
static int username(const char *s)
{
    if(!*s||strlen(s)>31) return 0;
    for(;*s;s++) if(!((*s>='a'&&*s<='z')||(*s>='A'&&*s<='Z')||
       (*s>='0'&&*s<='9')||*s=='_'||*s=='-'||*s=='.')) return 0;
    return 1;
}
static void prompt(struct client *c)
{
    if(c->logged&&!c->pending&&!c->follow&&!c->eof&&!stop) printf("client> ");
}
static uint64_t now_ms(void)
{
    struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}
static int send_msg(struct client *c,uint16_t type,const void *buf,size_t len)
{
    struct protocol_message msg={type,++c->seq,buf,len};
    int ret=transport_queue(&c->trans,&msg);
    if(ret==TRANSPORT_OK) ret=transport_flush(&c->trans);
    if(ret!=TRANSPORT_OK&&ret!=TRANSPORT_WOULD_BLOCK){c->broken=1;return -1;}
    c->pending=msg.request_id;c->pending_type=type;c->deadline=now_ms()+10000;
    return 0;
}
static int packet(const struct protocol_message *msg,void *arg)
{
    struct client *c=arg;
    const unsigned char *p=(const unsigned char *)msg->payload;
    if(msg->type==CLIENT_EVENT){
        printf("\n[Event] %.*s\n",(int)msg->payload_len,(const char *)p);
        prompt(c);return 0;
    }
    if(msg->type==SCHED_REPLY){
        uint32_t err,id;
        unsigned long long bytes;
        unsigned terminal;
        if(msg->payload_len<10||get16(p+8)!=msg->payload_len-10){
            fprintf(stderr,"[ERROR] Malformed scheduler reply\n");return -1;
        }
        if(msg->request_id!=c->pending) return 0;
        err=get32(p);id=get32(p+4);
        if(err) printf("[ERROR] %.*s\n",get16(p+8),(const char *)p+10);
        else if(id) printf("[%s ID: %u] %.*s\n",c->pending_type==CRON_SUBMIT||
                           c->pending_type==CRON_CANCEL?"Cron":"Job",id,get16(p+8),(const char *)p+10);
        else printf("%.*s\n",get16(p+8),(const char *)p+10);
        if(c->pending_type==CLIENT_LOGIN){
            if(err){stop=1;return 0;}
            c->logged=1;printf("Logged in as '%s'. Type 'help' for command list.\n",c->user);
        }
        if(c->pending_type==LOGS_QUERY&&!err){
            char text[160];size_t n=get16(p+8);
            if(n>=sizeof(text)) return -1;
            memcpy(text,p+10,n);text[n]=0;
            if(sscanf(text,"Logs snapshot bytes=%llu terminal=%u",&bytes,&terminal)!=2&&
               sscanf(text,"Following logs bytes=%llu terminal=%u",&bytes,&terminal)!=2) return -1;
            if(bytes>65536||terminal>1) return -1;
            c->log_left=(size_t)bytes;c->log_terminal=(int)terminal;
            // Snapshot ke saare bytes/footer padhe bina next command mat bhejna.
            if(bytes||terminal) return 0;
        }
        if(err&&c->pending_type==LOGS_QUERY){c->follow=0;c->log_req=0;}
        c->pending=0;prompt(c);return 0;
    }
    if(msg->type==LOGS_DATA){
        if(msg->payload_len<12) return -1;
        if(msg->request_id!=c->log_req||get32(p)!=c->log_job) return 0;
        fwrite(p+12,1,msg->payload_len-12,stdout);
        if(c->log_left){
            size_t n=msg->payload_len-12;
            c->log_left=n>=c->log_left?0:c->log_left-n;
            // Active snapshot ka footer nahi aata, isliye byte count se finish hoga.
            if(!c->log_left&&!c->log_terminal){c->pending=0;prompt(c);}
        }
        return 0;
    }
    if(msg->type==LOGS_END){
        if(msg->payload_len<8) return -1;
        if(msg->request_id!=c->log_req||get32(p)!=c->log_job) return 0;
        printf("\n%.*s\n",(int)msg->payload_len-8,(const char *)p+8);
        c->follow=0;c->log_req=0;c->pending=0;c->log_left=0;prompt(c);
    }
    return 0;
}
static void help(void)
{
    puts("Commands:\n"
         "  submit <path> -cores <n> -ram <MB> -time <sec> -prio <1-3>\n"
         "    [-gpu <n>] [-group <id>] [-preemptible]\n"
         "    [-depends-on <id,gID,...> | -every <sec>]\n"
         "  nodes | status <id> | logs <id> [-f]\n"
         "  cancel <id> | migrate <id> | crons | cancel-cron <id>\n"
         "  help | quit | exit\nPaths containing spaces can be quoted.");
}
// Quotes ko shell mein execute nahi karna; bas ek path token banana hai.
static int tokens(char *s,char **v,int max)
{
    int n=0;
    char *r=s,*w=s;
    while(*r){
        char quote=0;
        while(*r==' '||*r=='\t'||*r=='\r') r++;
        if(!*r) break;
        if(n==max) return -1;
        v[n++]=w;
        while(*r){
            if(!quote&&(*r==' '||*r=='\t'||*r=='\r')) break;
            if(*r=='\''||*r=='"'){
                if(!quote){quote=*r++;continue;}
                if(quote==*r){quote=0;r++;continue;}
            }
            *w++=*r++;
        }
        if(quote) return -1;
        while(*r==' '||*r=='\t'||*r=='\r') r++;
        *w++=0;
    }
    return n;
}
static int submit(struct client *c,int argc,char **v)
{
    const char *flags[]={"-cores","-ram","-time","-prio","-gpu","-group","-preemptible","-every","-depends-on"};
    uint64_t val[8]={0},n;
    uint32_t ids[64];unsigned char groups[64];size_t count=0;
    unsigned seen=0;
    unsigned char buf[2048],*p=buf;
    size_t ulen=strlen(c->user),plen;
    if(argc<2||(plen=strlen(v[1]))==0||plen>=512) return -1;
    for(int i=2;i<argc;i++){
        int f;
        for(f=0;f<9;f++) if(!strcmp(v[i],flags[f])) break;
        if(f==9||(seen&(1u<<f))) return -1;
        seen|=1u<<f;
        if(f==6){val[f]=1;continue;}
        if(++i>=argc) return -1;
        if(f==8){
            char *item=v[i],*end;
            while(*item){
                if(count==64) return -1;
                end=strchr(item,',');if(end) *end=0;
                groups[count]=*item=='g';
                if(!number(item+groups[count],1,UINT32_MAX,&n)) return -1;
                ids[count++]=(uint32_t)n;
                if(!end) break;
                item=end+1;if(!*item) return -1;
            }
            if(!count) return -1;
        }else{
            uint64_t min=(f==4)?0:1,max=f==1?UINT64_MAX:UINT32_MAX;
            if(f==3) max=3;
            if(!number(v[i],min,max,&val[f])) return -1;
        }
    }
    if((seen&15)!=15||((seen&(1u<<7))&&(seen&(1u<<8)))) return -1;
    if(val[7]){put32(p,(uint32_t)val[7]);p+=4;}
    put16(p,(uint16_t)ulen);p+=2;memcpy(p,c->user,ulen);p+=ulen;
    put16(p,(uint16_t)plen);p+=2;memcpy(p,v[1],plen);p+=plen;
    put32(p,(uint32_t)val[0]);p+=4;put64(p,val[1]);p+=8;
    put32(p,(uint32_t)val[4]);p+=4;put32(p,(uint32_t)val[2]);p+=4;
    *p++=(unsigned char)val[3];put32(p,(uint32_t)val[5]);p+=4;*p++=(unsigned char)val[6];
    if(count){put16(p,(uint16_t)count);p+=2;
        for(size_t i=0;i<count;i++){*p++=groups[i];put32(p,ids[i]);p+=4;}}
    return send_msg(c,val[7]?CRON_SUBMIT:JOB_SUBMIT,buf,(size_t)(p-buf));
}
static void command(struct client *c,char *line)
{
    char *v[192];int n=tokens(line,v,192),type=0;
    uint64_t id;unsigned char buf[5];
    if(n==0){prompt(c);return;}
    if(n<0) goto bad;
    if(!strcmp(v[0],"submit")){if(submit(c,n,v)<0) goto bad;return;}
    if(!strcmp(v[0],"help")&&n==1){help();prompt(c);return;}
    if((!strcmp(v[0],"quit")||!strcmp(v[0],"exit"))&&n==1){stop=1;return;}
    if(!strcmp(v[0],"nodes")&&n==1){send_msg(c,NODES_QUERY,NULL,0);return;}
    if(!strcmp(v[0],"crons")&&n==1){send_msg(c,CRONS_QUERY,NULL,0);return;}
    if(!strcmp(v[0],"status")) type=STATUS_QUERY;
    else if(!strcmp(v[0],"cancel")) type=JOB_CANCEL;
    else if(!strcmp(v[0],"migrate")) type=JOB_MIGRATE;
    else if(!strcmp(v[0],"logs")) type=LOGS_QUERY;
    else if(!strcmp(v[0],"cancel-cron")) type=CRON_CANCEL;
    if(!type||n<2||!number(v[1],1,UINT32_MAX,&id)) goto bad;
    if(n!=2&&(type!=LOGS_QUERY||n!=3||strcmp(v[2],"-f"))) goto bad;
    put32(buf,(uint32_t)id);buf[4]=n==3;
    if(send_msg(c,(uint16_t)type,buf,type==LOGS_QUERY?5:4)<0) return;
    if(type==LOGS_QUERY){c->log_job=(uint32_t)id;c->log_req=c->pending;c->follow=n==3;}
    return;
bad:
    puts("[ERROR] Usage: invalid command, flags or value. Type 'help' for syntax.");prompt(c);
}
static int connect_to(struct client *c)
{
    struct worker_endpoint ep;
    struct sockaddr_in addr={0};
    struct pollfd p;
    int fd,flags,err=0;socklen_t len=sizeof(err);
    puts("[CLIENT] Searching for scheduler...");
    if(worker_find_scheduler_cancel(&c->cfg,&ep,&stop)!=0) return -1;
    printf("[CLIENT] Connecting to %s:%d%s\n",ep.ip,ep.port,ep.used_fallback?" (fallback)":" (discovered)");
    fd=socket(AF_INET,SOCK_STREAM,0);
    if(fd<0) return -1;
    flags=fcntl(fd,F_GETFL,0);
    if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0) goto fail;
    addr.sin_family=AF_INET;addr.sin_port=htons((uint16_t)ep.port);
    if(inet_pton(AF_INET,ep.ip,&addr.sin_addr)!=1) goto fail;
    if(connect(fd,(struct sockaddr *)&addr,sizeof(addr))<0){
        if(errno!=EINPROGRESS) goto fail;
        p=(struct pollfd){fd,POLLOUT,0};
        int ret=poll(&p,1,5000);
        if(ret<=0||stop||getsockopt(fd,SOL_SOCKET,SO_ERROR,&err,&len)<0||err) goto fail;
    }
    c->fd=fd;c->logged=0;c->broken=0;
    if(transport_init(&c->trans,fd,0)!=TRANSPORT_OK) goto fail;
    return send_msg(c,CLIENT_LOGIN,c->user,strlen(c->user));
fail:
    close(fd);return -1;
}
int main(int argc,char **argv)
{
    struct client c={.fd=-1,.cfg={.discovery_port=9999}};
    uint64_t n;int have_user=0,have_discovery=0;
    struct sigaction sa={0};
    setvbuf(stdout,NULL,_IONBF,0);
    // Stdio ki hidden read-ahead buffer se poll ko commands miss nahi hone dene.
    setvbuf(stdin,NULL,_IONBF,0);
    for(int i=1;i<argc;i++){
        if(!strcmp(argv[i],"-user")&&!have_user&&i+1<argc){
            const char *s=argv[++i];have_user=1;
            if(!username(s)) goto usage;
            strcpy(c.user,s);
        }else if(!strcmp(argv[i],"-discovery-port")&&!have_discovery&&i+1<argc){
            have_discovery=1;if(!number(argv[++i],1,65535,&n)) goto usage;c.cfg.discovery_port=(int)n;
        }else if(argv[i][0]!='-'&&!c.cfg.has_fallback&&i+1<argc){
            struct in_addr addr;
            if(inet_pton(AF_INET,argv[i],&addr)!=1||!number(argv[i+1],1,65535,&n)) goto usage;
            strcpy(c.cfg.scheduler_ip,argv[i]);c.cfg.scheduler_port=(int)n;c.cfg.has_fallback=1;i++;
        }else goto usage;
    }
    while(!username(c.user)){
        char buf[256];printf("Username: ");
        if(!fgets(buf,sizeof(buf),stdin)) return 1;
        size_t len=strcspn(buf,"\r\n");
        if(!strchr(buf,'\n')&&!feof(stdin)){int ch;while((ch=getchar())!='\n'&&ch!=EOF){} len=sizeof(buf);}
        if(len<sizeof(c.user)){memcpy(c.user,buf,len);c.user[len]=0;}
        else c.user[0]=0;
        if(!username(c.user)) puts("Invalid username. Use 1-31 ASCII letters, digits, '.', '_' or '-'.");
    }
    active=&c;sa.sa_handler=interrupted;sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,&sa,NULL);sigaction(SIGTERM,&sa,NULL);signal(SIGPIPE,SIG_IGN);
    if(connect_to(&c)<0){fprintf(stderr,"[ERROR] Scheduler discovery/connection failed\n");return 1;}
    while(!stop){
        struct pollfd p[2];
        if(detach){
            unsigned char buf[4];detach=0;c.follow=0;c.log_req=0;c.log_left=0;
            put32(buf,c.log_job);send_msg(&c,LOGS_UNFOLLOW,buf,4);
            puts("\n[Detached from log stream]");
        }
        // Ek request pending ho toh stdin ka agla byte bhi mat consume karo.
        p[0]=(struct pollfd){c.eof||c.pending||c.follow?-1:STDIN_FILENO,POLLIN,0};
        p[1]=(struct pollfd){c.fd,POLLIN|(transport_wants_write(&c.trans)?POLLOUT:0),0};
        int ret=poll(p,2,200);
        if(ret<0){if(errno==EINTR) continue;break;}
        if(p[1].revents&(POLLIN|POLLHUP|POLLERR)){
            ret=transport_read(&c.trans,packet,&c);
            if(ret!=TRANSPORT_OK&&ret!=TRANSPORT_WOULD_BLOCK) c.broken=1;
        }
        if(p[1].revents&POLLOUT){
            ret=transport_flush(&c.trans);
            if(ret!=TRANSPORT_OK&&ret!=TRANSPORT_WOULD_BLOCK) c.broken=1;
        }
        if(c.pending&&now_ms()>=c.deadline){
            puts("[ERROR] Scheduler reply timed out; command outcome is unknown.");c.broken=1;
        }
        if(c.broken){
            transport_free(&c.trans);close(c.fd);c.fd=-1;
            c.pending=0;c.follow=0;c.log_req=0;c.log_left=0;c.len=0;c.discard=0;
            puts("\n[Disconnected; pending commands will NOT be replayed. Reconnecting...]");
            if(c.eof||stop) break;
            if(connect_to(&c)<0){
                if(stop) break;
                // Scheduler restart mein busy loop na ho; next attempt bounded wait ke baad.
                poll(NULL,0,500);c.broken=1;
            }
            continue;
        }
        if(p[0].revents&(POLLIN|POLLHUP)){
            char ch;ssize_t got=read(STDIN_FILENO,&ch,1);
            if(got==0){
                c.eof=1;
                if(c.len&&!c.discard){c.line[c.len]=0;command(&c,c.line);c.len=0;}
            }else if(got<0){if(errno!=EINTR&&errno!=EAGAIN) break;}
            else if(ch=='\n'){
                if(c.discard){puts("[ERROR] Input too long");c.discard=0;prompt(&c);}
                else {c.line[c.len]=0;command(&c,c.line);}
                c.len=0;
            }else if(!c.discard){
                if(ch==0||c.len==sizeof(c.line)-1){c.discard=1;c.len=0;}
                else c.line[c.len++]=ch;
            }
        }
        if(c.eof&&!c.pending&&!transport_wants_write(&c.trans)) break;
    }
    if(c.fd>=0){transport_free(&c.trans);close(c.fd);}
    return 0;
usage:
    fprintf(stderr,"Usage: client [IPv4 port] [-user name] [-discovery-port port]\n");return 1;
}
