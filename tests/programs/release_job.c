#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#ifndef RELEASE_MODE
#define RELEASE_MODE 0
#endif
// Mode compile time pe fix hai; transferred binary ka filename SHA key hota hai.
int main(int argc,char **argv)
{
    struct timespec delay={0,100000000};
    struct rlimit lim;
    (void)argc;(void)argv;
    if(RELEASE_MODE==1){
        char buf[4096];memset(buf,'x',sizeof(buf));
        for(int i=0;i<2048;i++) if(fwrite(buf,1,sizeof(buf),stdout)!=sizeof(buf)) return 4;
    }else if(RELEASE_MODE==2){
        volatile unsigned long n=0;while(1) n++;
    }else if(RELEASE_MODE==3) return 7;
    else if(RELEASE_MODE==4){
        for(int i=0;i<50;i++){printf("tick=%d\n",i);fflush(stdout);nanosleep(&delay,NULL);}
    }else{
        printf("hello uid=%ld gid=%ld\n",(long)getuid(),(long)getgid());
        if(getrlimit(RLIMIT_NPROC,&lim)) return 3;
        printf("process_limit=%llu\n",(unsigned long long)lim.rlim_cur);
        if(getrlimit(RLIMIT_AS,&lim)) return 3;
        printf("address_limit=%llu\n",(unsigned long long)lim.rlim_cur);
        if(getrlimit(RLIMIT_CPU,&lim)) return 3;
        printf("cpu_limit=%llu\n",(unsigned long long)lim.rlim_cur);
    }
    return 0;
}
