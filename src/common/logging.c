#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "logging.h"

static int worker_id;
void log_set_worker(int id){ worker_id=id>0?id:0; }

void log_line(const char *component,const char *fmt,...)
{
    time_t now=time(NULL);
    struct tm tm;
    char stamp[16];
    va_list args;
    if(!component||!fmt) return;
    localtime_r(&now,&tm); strftime(stamp,sizeof(stamp),"%H:%M:%S",&tm);
    // Ek hi helper se component logs ka format same rahega.
    // Registered worker ke cache/job/drain logs mein bhi wahi ID rahegi.
    if(worker_id&&!strcmp(component,"WORKER")) printf("[%s] [WORKER %d] ",stamp,worker_id);
    else printf("[%s] [%s] ",stamp,component);
    va_start(args,fmt); vprintf(fmt,args); va_end(args);
    putchar('\n'); fflush(stdout);
}
