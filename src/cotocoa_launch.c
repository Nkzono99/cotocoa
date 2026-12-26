/* For programs that decide before MPI_Init what a process of the job shall be. */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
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
    static const char *const names[]={"PMI_RANK","OMPI_COMM_WORLD_RANK","PMIX_RANK","SLURM_PROCID",NULL};
    return from_launcher(names);
}
int cotocoa_launch_size(void)
{
    static const char *const names[]={"PMI_SIZE","OMPI_COMM_WORLD_SIZE","PMIX_SIZE","SLURM_STEP_NUM_TASKS","SLURM_NTASKS",NULL};
    return from_launcher(names);
}
/* The other ranks of the job wait in MPI_Init for this one. Where the launcher does not end them (srun without
 * --kill-on-bad-exit), a program that fails before it has started MPI, such as a script that misses a module, would
 * leave them there. So this process joins them and ends the job. */
static void end_job(const char *command,int status)
{
    fprintf(stderr,"cotocoa: '%s' ended with %s %d\n",command,WIFSIGNALED(status) ? "signal" : "exit code",
        WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    fflush(stderr);
    signal(SIGALRM,SIG_DFL); alarm(120);     /* the others have left MPI already */
    int code=WIFEXITED(status) ? WEXITSTATUS(status) : EXIT_FAILURE;
    MPI_Init(NULL,NULL); MPI_Abort(MPI_COMM_WORLD,code);
    exit(code);
}
int cotocoa_launch(const char *command,cotocoa_error *error)
{
    int initialized=0,status; MPI_Initialized(&initialized);
    if(initialized) return ctco_fail(error,COTOCOA_STATE,"launch: MPI has already been initialized");
    if(!command || !*command) return ctco_fail(error,COTOCOA_INVALID,"launch: empty command");
    fflush(NULL);
    pid_t child=fork();
    if(child<0) return ctco_fail(error,COTOCOA_STATE,"launch: cannot start '%s'",command);
    if(child==0) { execl("/bin/sh","sh","-c",command,(char *)NULL); _exit(127); }
    while(waitpid(child,&status,0)<0) if(errno!=EINTR) return ctco_fail(error,COTOCOA_STATE,"launch: lost '%s'",command);
    if(!WIFEXITED(status) || WEXITSTATUS(status)) end_job(command,status);
    _exit(EXIT_SUCCESS);
}
