/* Slots that a consumer on the same node reads in place.
 *
 * The slots of a connection lie in an anonymous file in memory, which the consumer opens
 * through /proc. Marks in front of the data say which share is there and which was taken
 * last, so neither side waits until the other calls MPI, and the data is copied only once
 * on its way. If the consumer cannot open the file (another node, another container, not
 * Linux), the data goes by message from ordinary memory. */
#define _GNU_SOURCE
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__) && SIZE_MAX>UINT32_MAX
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#ifdef SYS_memfd_create
#define WINDOW ((off_t)1<<35)   /* of a slot in the file: more than INT_MAX elements; only what is written takes memory */

int ctco_shared_file(const char *name,int slots)
{
    if(getenv("COTOCOA_TEST_NO_SHARED_MEMORY")) return -1;      /* so that a test on one node can cover the messages */
    struct rlimit most;     /* a file beyond it would end the program */
    if(getrlimit(RLIMIT_FSIZE,&most) || (most.rlim_cur!=RLIM_INFINITY && most.rlim_cur<(rlim_t)(slots*WINDOW))) return -1;
    if(prctl(PR_GET_DUMPABLE)!=1) return -1;    /* others may not look into this process */
    int fd=(int)syscall(SYS_memfd_create,name,1U /* close on exec */);
    if(fd>=0 && ftruncate(fd,slots*WINDOW)) { close(fd); fd=-1; }
    return fd;
}
/* Every rank returns its memory itself: the consumer, which has it mapped, would need long for all of it. */
void ctco_shared_close(int fd) { if(fd>=0) { if(ftruncate(fd,0)) {} close(fd); } }
int ctco_shared_reaches(int pid,int fd,const char *name)
{
    char path[64],expected[80],found[80]={0};
    snprintf(path,sizeof(path),"/proc/%d/fd/%d",pid,fd); snprintf(expected,sizeof(expected),"/memfd:%s ",name);
    /* On another node this may be any process: look at the name before opening it. */
    if(fd<0 || readlink(path,found,sizeof(found)-1)<0 || strncmp(found,expected,strlen(expected))) return 0;
    int opened=open(path,O_RDWR|O_CLOEXEC);
    if(opened<0) return 0;
    close(opened); return 1;
}
static size_t length(size_t bytes) { return sizeof(ctco_mark)+bytes; }
char *ctco_shared_map(int pid,int fd,int slot,size_t bytes)
{
    int from=fd;
    if(pid) {
        char path[64]; snprintf(path,sizeof(path),"/proc/%d/fd/%d",pid,fd);
        if((from=open(path,O_RDWR|O_CLOEXEC))<0) return NULL;
    }
    char *p=mmap(NULL,length(bytes),PROT_READ|PROT_WRITE,MAP_SHARED,from,slot*WINDOW);
    if(pid) close(from);
    return p==MAP_FAILED ? NULL : p+sizeof(ctco_mark);
}
void ctco_shared_unmap(char *data,size_t bytes) { if(data) munmap(data-sizeof(ctco_mark),length(bytes)); }
#else
int ctco_shared_file(const char *name,int slots) { (void)name; (void)slots; return -1; }
void ctco_shared_close(int fd) { (void)fd; }
int ctco_shared_reaches(int pid,int fd,const char *name) { (void)pid; (void)fd; (void)name; return 0; }
char *ctco_shared_map(int pid,int fd,int slot,size_t bytes) { (void)pid; (void)fd; (void)slot; (void)bytes; return NULL; }
void ctco_shared_unmap(char *data,size_t bytes) { (void)data; (void)bytes; }
#endif
#endif
