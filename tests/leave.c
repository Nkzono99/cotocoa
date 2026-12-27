/* What may end while a context is open: a process that the program forked, and the program itself if a handler of its own
 * closes the context.   leave fork|handler   on two ranks */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static cotocoa_context *ctx;
static void check(int rc,cotocoa_error *error) { if(rc<0) cotocoa_abort(ctx,error); }
static void finish(void)
{
    cotocoa_error error; if(!ctx) return;
    check(cotocoa_close(ctx,&error),&error); ctx=NULL; MPI_Finalize(); puts("PASS closed");
}

int main(int argc,char **argv)
{
    if(argc!=2) return 2;
    int rank,handler=!strcmp(argv[1],"handler"); cotocoa_error error; if(handler) atexit(finish);
    MPI_Init(&argc,&argv); MPI_Comm_rank(MPI_COMM_WORLD,&rank);
    check(cotocoa_open(rank ? "viewer" : "sim",rank ? NULL : "COTOCOA_PLAN 1\nprogram sim\nprogram viewer\n"
                       "connection x\nfrom sim x\nto viewer x\n",&ctx,&error),&error);
    if(!rank) {
        if(!handler) {
            fflush(NULL); pid_t child=fork(); int status=-1; if(!child) exit(0);
            if(child<0 || waitpid(child,&status,0)!=child || status) { fputs("the child failed\n",stderr); return 1; }
        }
        double x=1; int64_t shape=1; cotocoa_array_view view=cotocoa_view_f64(&x,1,&shape,COTOCOA_ORDER_C);
        cotocoa_send_options options=cotocoa_send_defaults();
        check(cotocoa_send(ctx,"x",&view,&options,&error),&error); check(cotocoa_flush(ctx,&error),&error);
    } else {
        cotocoa_message *message; int rc,count=0;
        for(;(rc=cotocoa_receive(ctx,"x",&message,&error))!=COTOCOA_END;++count) {
            check(rc,&error); check(cotocoa_complete(message,&error),&error); cotocoa_message_release(message);
        }
        if(count!=1) { fprintf(stderr,"%d messages\n",count); return 1; }
    }
    if(!handler) finish();
    return 0;
}
