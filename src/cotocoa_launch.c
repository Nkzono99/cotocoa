/* For programs that decide before MPI_Init what a process of the job shall be. */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <unistd.h>

static int from_launcher(const char *const *names)
{
    for(;*names;++names) {
        const char *text=getenv(*names); char *end; long v;
        if(text && *text && (v=strtol(text,&end,10),!*end) && v>=0) return (int)v;
    }
    return -1;
}
/* The variables of the process manager come before those of Slurm, which mpiexec
 * inside a batch job inherits from its own step. */
int cotocoa_launch_rank(void)
{
    static const char *const names[]={"PMI_RANK","OMPI_COMM_WORLD_RANK","MV2_COMM_WORLD_RANK","PMIX_RANK","SLURM_PROCID",NULL};
    return from_launcher(names);
}
/* Every process of the job comes here with the same message, and the end of the first may end the others: all of them
 * have to leave time for rank 0, which writes at once. It may be missing here, where it is another program. */
void cotocoa_export_stop(const cotocoa_error *error)
{
    fflush(NULL);
    if(cotocoa_launch_rank()>0) sleep(2);
    fprintf(stderr,"%s\n",error ? error->message : "[export]: unknown error");
    exit(EXIT_FAILURE);
}
#ifndef COTOCOA_WITHOUT_MPI
int cotocoa_launch_size(void)
{
    static const char *const names[]={"PMI_SIZE","OMPI_COMM_WORLD_SIZE","MV2_COMM_WORLD_SIZE","PMIX_SIZE","SLURM_STEP_NUM_TASKS","SLURM_NTASKS",NULL};
    return from_launcher(names);
}
/* A launched program tells the process that waits for it when it opens and closes its context. */
static const char LAUNCHER[]="COTOCOA_LAUNCH_FD";
void ctco_tell_launcher(char event)
{
    const char *text=getenv(LAUNCHER); struct stat info;
    if(!text || !*text) return;
    int fd=atoi(text);
    if(fstat(fd,&info) || !S_ISFIFO(info.st_mode)) return;
    while(write(fd,&event,1)<0 && errno==EINTR) {}
}
/* The program has ended but not as it should. Before it opened its context, the other ranks of the job wait for it in
 * MPI_Init. Not every launcher ends them (srun needs --kill-on-bad-exit), so this process takes its place there and ends
 * the job. Later, the end of this process has to tell the launcher what the end of the program would have. */
static void end_as(const char *command,int status,int opened)
{
    int code=WIFEXITED(status) && WEXITSTATUS(status) ? WEXITSTATUS(status) : EXIT_FAILURE;
    char how[64]="";
    if(WIFSIGNALED(status)) snprintf(how,sizeof(how)," with signal %d",WTERMSIG(status));
    else if(WEXITSTATUS(status)) snprintf(how,sizeof(how)," with exit code %d",WEXITSTATUS(status));
    fprintf(stderr,"cotocoa: '%s' ended%s %s\n",command,how,opened ? "before it closed its context" : "without opening a context");
    fflush(stderr);
    if(!opened) {
        signal(SIGALRM,SIG_DFL); alarm(120);     /* should the others not come to MPI_Init any more */
        MPI_Init(NULL,NULL); MPI_Abort(MPI_COMM_WORLD,code);
    }
    if(WIFSIGNALED(status)) { signal(WTERMSIG(status),SIG_DFL); raise(WTERMSIG(status)); }
    _exit(code);
}
int cotocoa_launch(const char *command,cotocoa_error *error)
{
    int initialized=0,status,ends[2]; MPI_Initialized(&initialized);
    if(initialized) return ctco_fail(error,COTOCOA_STATE,"launch: MPI has already been initialized");
    if(!command || !*command) return ctco_fail(error,COTOCOA_INVALID,"launch: empty command");
    if(pipe(ends)) return ctco_fail(error,COTOCOA_STATE,"launch: cannot start '%s': %s",command,strerror(errno));
    char fd[16]; snprintf(fd,sizeof(fd),"%d",ends[1]);
    fflush(NULL);
    pid_t child=fork();
    if(child<0) {
        close(ends[0]); close(ends[1]);
        return ctco_fail(error,COTOCOA_STATE,"launch: cannot start '%s': %s",command,strerror(errno));
    }
    if(child==0) {
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG,SIGTERM);     /* a launcher may only end the process that it started */
#endif
        close(ends[0]); setenv(LAUNCHER,fd,1);
        execl("/bin/sh","sh","-c",command,(char *)NULL); _exit(127);
    }
    close(ends[1]);
    while(waitpid(child,&status,0)<0 && errno==EINTR) {}
    /* What the program started in the background may still hold the other end. */
    char events[2]; fcntl(ends[0],F_SETFL,O_NONBLOCK);
    ssize_t told=read(ends[0],events,sizeof(events));
    if(told<2 || !WIFEXITED(status) || WEXITSTATUS(status)) end_as(command,status,told>0);
    _exit(EXIT_SUCCESS);
}
int cotocoa_export_launch(const cotocoa_export *x,cotocoa_error *error)
{
    const char *run=getenv("COTOCOA_PLAN"); int ranks=cotocoa_export_ranks(x),size=cotocoa_launch_size(),rank=cotocoa_launch_rank();
    if(!x) return ctco_fail(error,COTOCOA_INVALID,"launch requires what cotocoa_export_read returned");
    if(run && *run) return ctco_fail(error,COTOCOA_STATE,"the job already has a CoToCoA configuration (COTOCOA_PLAN); remove [export] from the input");
    if(!ranks) return COTOCOA_OK;
    if(size<0 || rank<0) return ctco_fail(error,COTOCOA_STATE,"[export]: this MPI launcher does not tell a process its rank before MPI_Init; "
        "remove command and start the programs yourself, as in mpiexec -n 8 SIMULATION : -n 1 PROGRAM");
    if(size<=ranks) return ctco_fail(error,COTOCOA_STATE,"[export]: the programs take the last %d ranks, and none of the %d ranks of the job is left for the simulation",ranks,size);
    int first=size-ranks;
    for(int i=0;i<x->program_count;first+=x->programs[i++].ranks)
        if(rank>=first && rank<first+x->programs[i].ranks) return cotocoa_launch(x->programs[i].command,error);
    return COTOCOA_OK;
}
#endif
