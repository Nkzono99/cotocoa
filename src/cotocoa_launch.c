/* For programs that decide before MPI_Init what a process of the job shall be. */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
int cotocoa_exec(const char *command,cotocoa_error *error)
{
    int initialized=0; MPI_Initialized(&initialized);
    if(initialized) return ctco_fail(error,COTOCOA_STATE,"exec: MPI has already been initialized");
    if(!command || !*command) return ctco_fail(error,COTOCOA_INVALID,"exec: empty command");
    char *line=malloc(strlen(command)+6);
    if(!line) return ctco_fail(error,COTOCOA_MEMORY,"exec: cannot allocate the command");
    sprintf(line,"exec %s",command); fflush(NULL);
    execl("/bin/sh","sh","-c",line,(char *)NULL);
    free(line); return ctco_fail(error,COTOCOA_STATE,"exec: cannot start '%s'",command);
}
