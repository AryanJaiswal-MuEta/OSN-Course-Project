#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include "sha256.h"
int main(int argc,char **argv)
{
    char hex[65];
    int fd,err;
    if(argc!=2) return 2;
    fd=open(argv[1],O_RDONLY);
    if(fd<0) return 1;
    err=sha256_fd(fd,hex); close(fd);
    if(err) return 1;
    puts(hex); return 0;
}
