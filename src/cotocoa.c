/* The life of a context: open, the layout of the job, close; and what every wait and every error goes through. */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PROTOCOL 6
_Static_assert(sizeof(int)==4 && sizeof(float)==4 && sizeof(double)==8,
               "CoToCoA requires 32-bit int/float and 64-bit double");

static int context_used;
static cotocoa_context *guard_context;
static pid_t opened_by;

static const char *program_name(const cotocoa_context *ctx)
{
    return ctx && ctx->program>=0 ? ctx->plan.programs[ctx->program].name : "startup";
}

void ctco_guard(const char *operation,double started)
{
    cotocoa_context *ctx=guard_context;
    if(!ctx) return;
    ctco_status(ctx,operation,NULL,0);
    if(ctx->plan.timeout>0 && MPI_Wtime()-started>=ctx->plan.timeout)
        ctco_fatal(ctx,"timeout waiting for %s; connection=%d step=%lld limit=%.6g seconds",
            operation,ctx->current_connection,(long long)ctx->current_step,ctx->plan.timeout);
}
void ctco_waited(double started) { if(guard_context) guard_context->waited+=MPI_Wtime()-started; }
double cotocoa_waited(const cotocoa_context *ctx) { return ctx ? ctx->waited : 0.0; }
void cotocoa_abort(cotocoa_context *ctx,const cotocoa_error *error)
{
    int initialized=0,finalized=0,rank=-1;
    MPI_Initialized(&initialized); MPI_Finalized(&finalized);
    if(initialized && !finalized) MPI_Comm_rank(MPI_COMM_WORLD,&rank);
    /* Where every rank finds the same error, the first one ends the job before the others repeat it. */
    if(ctx && ctx->rank>0) { struct timespec pause={2,0}; nanosleep(&pause,NULL); }
    fprintf(stderr,"cotocoa: rank=%d program=%s: %s\n",rank,program_name(ctx),error ? error->message : "unrecoverable error");
    fflush(stderr);
    guard_context=NULL;     /* MPI_Abort may call exit */
    if(initialized && !finalized) {
        ctco_status(ctx,"failed",error ? error->message : "unrecoverable error",1);
        if(ctx) ctco_status_end(ctx,2);
        MPI_Abort(MPI_COMM_WORLD,EXIT_FAILURE);
    }
    exit(EXIT_FAILURE);
}
void ctco_fatal(cotocoa_context *ctx,const char *format,...)
{
    cotocoa_error e={.code=COTOCOA_STATE}; va_list args;
    va_start(args,format); vsnprintf(e.message,sizeof(e.message),format,args); va_end(args);
    cotocoa_abort(ctx,&e);
}
/* An error stop, say, leaves the other programs waiting for this one, and not every launcher ends them. A process that
 * the program forked may end as it likes. */
static void leave(void)
{
    int finalized; if(!guard_context || getpid()!=opened_by) return;
    MPI_Finalized(&finalized); if(!finalized) ctco_fatal(guard_context,"the program ended before it closed its context");
}
/* Handlers run in the reverse order: before main, so that those of the program come first. They may close the context. */
__attribute__((constructor)) static void watch(void) { atexit(leave); }
/* An error that every rank finds, reported once. */
static void reject(cotocoa_context *ctx,const char *format,...)
{
    cotocoa_error e={.code=COTOCOA_INVALID}; va_list args;
    va_start(args,format); vsnprintf(e.message,sizeof(e.message),format,args); va_end(args);
    if(ctx->world_rank==0) cotocoa_abort(ctx,&e);
    MPI_Barrier(MPI_COMM_WORLD);    /* ends with the abort */
}
MPI_Datatype ctco_mpi_type(int dtype)
{ return dtype==COTOCOA_FLOAT64 ? MPI_DOUBLE : (dtype==COTOCOA_FLOAT32 ? MPI_FLOAT : MPI_INT32_T); }
void ctco_wait_request(MPI_Request *request,const char *operation)
{
    int done=0; MPI_Test(request,&done,MPI_STATUS_IGNORE);
    if(done) return;
    for(double started=MPI_Wtime();;) {
        ctco_guard(operation,started); ctco_exports_progress(guard_context); MPI_Test(request,&done,MPI_STATUS_IGNORE);
        if(done) { ctco_waited(started); return; }
    }
}
cotocoa_array_view ctco_make_view(const void *data,int dtype,int ndim,const int64_t *shape,int order)
{
    cotocoa_array_view v={0}; v.data=data; v.dtype=dtype; v.ndim=ndim;
    if(!shape || ndim<1 || ndim>3 || (order!=COTOCOA_ORDER_C && order!=COTOCOA_ORDER_F)) return v;
    for(int d=0;d<3;++d) v.shape[d]=d<ndim ? shape[d] : 1;
    int64_t stride=(int64_t)ctco_itemsize(dtype);
    for(int d=0;d<ndim;++d) {
        int i=order==COTOCOA_ORDER_F ? d : ndim-1-d;
        if(shape[i]<0 || shape[i]>INT64_MAX/stride) { memset(v.shape,0,sizeof(v.shape)); return v; }
        v.strides[i]=stride; stride*=shape[i]>0 ? shape[i] : 1;
    }
    return v;
}
cotocoa_array_view cotocoa_view_f64(const double *p,int n,const int64_t *s,int order)
{ return ctco_make_view(p,COTOCOA_FLOAT64,n,s,order); }
cotocoa_array_view cotocoa_view_f32(const float *p,int n,const int64_t *s,int order)
{ return ctco_make_view(p,COTOCOA_FLOAT32,n,s,order); }
cotocoa_array_view cotocoa_view_i32(const int32_t *p,int n,const int64_t *s,int order)
{ return ctco_make_view(p,COTOCOA_INT32,n,s,order); }
cotocoa_send_options cotocoa_send_defaults(void)
{ cotocoa_send_options o={0}; return o; }

/* ---- open ------------------------------------------------------------------- */

/* The plan file of `cotocoa run`, read by one rank only. */
static char *read_plan(const char *path)
{
    FILE *file=fopen(path,"rb"); char *text=NULL; size_t used=0,capacity=0;
    if(!file) return NULL;
    for(;;) {
        if(used+4096>capacity) { char *grown=realloc(text,capacity=2*capacity+8192); if(!grown) break; text=grown; }
        size_t n=fread(text+used,1,4095,file); used+=n;
        if(!n) { fclose(file); text[used]='\0'; return text; }
    }
    free(text); fclose(file); return NULL;
}
/* Every rank gets the same text: from COTOCOA_PLAN, or from a program that has one. */
static char *share_plan(cotocoa_context *ctx,const char *given)
{
    char *text=NULL; const char *path=getenv("COTOCOA_PLAN"); int from[2]={0,ctx->world_rank},owner[2];
    if(ctx->world_rank==0 && path && *path) {
        if(!(text=read_plan(path))) ctco_fatal(ctx,"cannot read the plan %s",path);
        from[0]=2;
    } else if(given && *given) from[0]=1;
    MPI_Allreduce(from,owner,1,MPI_2INT,MPI_MAXLOC,MPI_COMM_WORLD);
    if(!owner[0]) reject(ctx,"no program brought a plan: start the job with `cotocoa run`, or let a program pass its connections to open");
    const char *source=text ? text : given;
    int length=ctx->world_rank==owner[1] ? (int)strlen(source)+1 : 0;
    MPI_Bcast(&length,1,MPI_INT,owner[1],MPI_COMM_WORLD);
    char *shared=malloc((size_t)length);
    if(!shared) ctco_fatal(ctx,"cannot allocate the plan");
    if(ctx->world_rank==owner[1]) memcpy(shared,source,(size_t)length);
    MPI_Bcast(shared,length,MPI_CHAR,owner[1],MPI_COMM_WORLD);
    int differs=owner[0]==1 && from[0]==1 && strcmp(given,shared),any;
    MPI_Allreduce(&differs,&any,1,MPI_INT,MPI_MAX,MPI_COMM_WORLD);
    if(any) reject(ctx,"the programs of this job brought different plans");
    free(text); return shared;
}
typedef struct { int program,pid,fd,key; } identity;
static const char *probe_name(char text[64],int rank,int key) { snprintf(text,64,"cotocoa-%d-%08x",rank,(unsigned)key); return text; }
/* Which ranks belong to which program, from the names they opened with, and which
 * consumers can read the memory of this rank. */
static void find_layout(cotocoa_context *ctx,const char *name)
{
    ctco_plan *p=&ctx->plan; identity mine={.program=-1,.fd=-1}; char probe[64];
    for(int i=0;i<p->program_count;++i) if(!strcmp(name,p->programs[i].name)) mine.program=i;
    if(mine.program>=0 && p->programs[mine.program].role==CTCO_CONSUMER) {
        struct timespec t; clock_gettime(CLOCK_REALTIME,&t);
        mine.pid=(int)getpid(); mine.key=(int)(t.tv_nsec^t.tv_sec);
        ctx->probe=mine.fd=ctco_shared_file(probe_name(probe,ctx->world_rank,mine.key),1);
    }
    identity *all=malloc((size_t)ctx->world_size*sizeof(*all));
    if(!all) ctco_fatal(ctx,"cannot allocate the layout");
    MPI_Allgather(&mine,(int)sizeof(mine),MPI_BYTE,all,(int)sizeof(mine),MPI_BYTE,MPI_COMM_WORLD);
    if(mine.program<0) ctco_fatal(ctx,"program %s is not in the plan",name);
    int ranks[COTOCOA_MAX_PROGRAMS]={0};
    for(int r=0;r<ctx->world_size;++r) {
        int i=all[r].program;
        if(i<0) continue;   /* that rank reports the error */
        if(!ranks[i]) p->programs[i].first=r;
        else if(all[r-1].program!=i) reject(ctx,"the ranks of program %s are not consecutive",p->programs[i].name);
        ++ranks[i];
    }
    for(int i=0;i<p->program_count;++i) {
        ctco_program *a=&p->programs[i];
        if(!ranks[i]) reject(ctx,"no rank opened as program %s; %d ranks were started",a->name,ctx->world_size);
        if(a->ranks && a->ranks!=ranks[i]) reject(ctx,"program %s has %d ranks; the plan says %d",a->name,ranks[i],a->ranks);
        if(a->group_size && ranks[i]%a->group_size) reject(ctx,"program %s: %d ranks are not a multiple of the group size %d",a->name,ranks[i],a->group_size);
        a->ranks=ranks[i]; if(!a->group_size) a->group_size=a->ranks;
    }
    ctx->program=mine.program; ctx->role=p->programs[mine.program].role;
    for(int k=0;k<p->connection_count;++k) {
        int to=p->connections[k].consumer; const ctco_program *a=&p->programs[to];
        if(p->connections[k].producer!=ctx->program || ctx->near[to]) continue;
        if(!(ctx->near[to]=calloc((size_t)ctco_groups_of(a),1))) ctco_fatal(ctx,"cannot allocate the layout");
        for(int g=0;g<ctco_groups_of(a);++g) {
            int r=a->first+g*a->group_size;
            ctx->near[to][g]=(char)ctco_shared_reaches(all[r].pid,all[r].fd,probe_name(probe,r,all[r].key));
        }
    }
    free(all);
}
/* The first exchange of the job, and the only one that other programs may never come to: one of them may have ended after
 * it started MPI. Only a rank that has the plan knows how long to wait for them. */
#define PATIENCE 600.0
static void meet(cotocoa_context *ctx,const char *plan,int *values,int count)
{
    const char *path=getenv("COTOCOA_PLAN"); char *text=ctx->world_rank==0 && path && *path ? read_plan(path) : NULL;
    const char *known=text ? text : plan; double limit=0; int done=0; MPI_Request request;
    if(known && *known) {
        ctco_plan p; cotocoa_error reason;
        limit=PATIENCE;
        if(!ctco_plan_parse(known,&p,&reason)) { if(p.timeout>0) limit=p.timeout; ctco_plan_free(&p); }
    }
    free(text);
    MPI_Iallreduce(MPI_IN_PLACE,values,count,MPI_INT,MPI_MAX,MPI_COMM_WORLD,&request);
    for(MPI_Test(&request,&done,MPI_STATUS_IGNORE);!done;MPI_Test(&request,&done,MPI_STATUS_IGNORE)) {
        if(limit<=0 || MPI_Wtime()-ctx->started<limit) continue;
        if(ctx->world_rank) sleep(2);       /* one report is enough */
        ctco_fatal(ctx,"timeout waiting for the other programs of the job to open a context; limit=%.6g seconds",limit);
    }
}
int cotocoa_open(const char *name,const char *plan,cotocoa_context **out,cotocoa_error *error)
{
    if(!out || !name) return ctco_fail(error,COTOCOA_INVALID,"open requires a program name and an output");
    *out=NULL;
    int initialized,finalized; MPI_Finalized(&finalized);
    if(finalized || context_used) return ctco_fail(error,COTOCOA_STATE,"only one Context lifetime is supported per process");
    MPI_Initialized(&initialized); if(!initialized) { int provided; MPI_Init_thread(NULL,NULL,MPI_THREAD_FUNNELED,&provided); }
    ctco_tell_launcher('o');
    cotocoa_context *ctx=calloc(1,sizeof(*ctx));
    if(!ctx) ctco_fatal(NULL,"cannot allocate Context");
    ctx->program=-1; ctx->probe=-1; ctx->owns_mpi=!initialized; ctx->current_connection=-1;
    ctx->status_directory=getenv("COTOCOA_RUN_DIR");
    MPI_Comm_rank(MPI_COMM_WORLD,&ctx->world_rank); MPI_Comm_size(MPI_COMM_WORLD,&ctx->world_size);
    ctx->started=MPI_Wtime();
    uint32_t endian=1;
    /* Five numbers in every version, so that all of them can take part. */
    int abi[5]={PROTOCOL,(int)(sizeof(ctco_notice)*65536+sizeof(cotocoa_question)),(int)sizeof(size_t),*(unsigned char *)&endian,(int)sizeof(MPI_Aint)},bounds[10],differs=0;
    for(int i=0;i<5;++i) { bounds[i]=abi[i]; bounds[5+i]=-abi[i]; }
    meet(ctx,plan,bounds,10);
    for(int i=0;i<5;++i) differs|=bounds[i]!=-bounds[5+i];
    if(differs) reject(ctx,"the programs of this job use different versions of CoToCoA or different data formats");
    char *text=share_plan(ctx,plan); cotocoa_error reason={0};
    if(ctco_plan_parse(text,&ctx->plan,&reason)) reject(ctx,"%s",reason.message);
    free(text);
    find_layout(ctx,name);
    ctco_plan *p=&ctx->plan;
    ctx->routes=calloc((size_t)p->connection_count,sizeof(ctco_route));
    if(!ctx->routes) ctco_fatal(ctx,"cannot allocate connection states");
    for(int i=0;i<p->connection_count;++i) {
        ctco_connection *c=&p->connections[i]; ctco_route *r=&ctx->routes[i]; r->fd=-1;
        if(ctx->role==CTCO_PRODUCER && c->producer==ctx->program) {
            if(!(r->slots=calloc((size_t)c->slots,sizeof(ctco_slot)))) ctco_fatal(ctx,"cannot allocate slots");
            if(c->kind!=CTCO_INPUT && memchr(ctx->near[c->consumer],1,(size_t)ctco_groups_of(&p->programs[c->consumer]))) r->fd=ctco_shared_file("cotocoa-slots",c->slots);
            for(int s=0;s<c->slots;++s) r->slots[s].requests[0]=r->slots[s].requests[1]=MPI_REQUEST_NULL;
        } else if(ctx->role==CTCO_CONSUMER && c->consumer==ctx->program) {
            size_t sources=(size_t)p->programs[c->producer].ranks;
            r->received=calloc(sources,sizeof(int64_t)); r->views=calloc(sources*(size_t)c->slots,sizeof(*r->views));
            if(!r->received || !r->views) ctco_fatal(ctx,"cannot allocate sequences");
        }
    }
    context_used=1;
    MPI_Comm_dup(MPI_COMM_WORLD,&ctx->data_comm);
    /* One communicator per producer and per group of a consumer. */
    int color=0;
    for(int i=0;i<ctx->program;++i) color+=ctco_groups_of(&p->programs[i]);
    color+=(ctx->world_rank-p->programs[ctx->program].first)/p->programs[ctx->program].group_size;
    MPI_Comm_split(MPI_COMM_WORLD,color,ctx->world_rank,&ctx->comm);
    MPI_Comm_dup(ctx->comm,&ctx->agree_comm);
    MPI_Comm_rank(ctx->comm,&ctx->rank); MPI_Comm_size(ctx->comm,&ctx->ranks); ctx->listeners=ctx->ranks;
    /* A consumer has seen everything once each program that sends to it said so. */
    for(int i=0;i<p->program_count;++i) for(int k=0;k<p->connection_count;++k)
        if(p->connections[k].producer==i && p->connections[k].consumer==ctx->program) { ++ctx->byes; break; }
    if(ctx->role==CTCO_PRODUCER) for(int k=0;k<p->connection_count;++k) {
        ctco_connection *c=&p->connections[k]; int **busy=&ctx->busy[c->consumer];
        if(c->kind==CTCO_TASK && c->producer==ctx->program && !*busy &&
           !(*busy=calloc((size_t)ctco_groups_of(&p->programs[c->consumer]),sizeof(int)))) ctco_fatal(ctx,"cannot allocate workers");
    }
    guard_context=ctx; opened_by=getpid(); *out=ctx;
    ctco_status(ctx,"open",NULL,1);
    return COTOCOA_OK;
}
MPI_Comm cotocoa_comm(const cotocoa_context *ctx) { return ctx ? ctx->comm : MPI_COMM_NULL; }
MPI_Fint cotocoa_comm_f(const cotocoa_context *ctx) { return MPI_Comm_c2f(cotocoa_comm(ctx)); }

/* ---- close ------------------------------------------------------------------ */

int cotocoa_close(cotocoa_context *ctx,cotocoa_error *e)
{
    if(!ctx) return ctco_fail(e,COTOCOA_STATE,"close requires an open Context");
    ctco_plan *p=&ctx->plan;
    if(ctx->role!=CTCO_PRODUCER && (!ctx->ended || ctx->active))
        ctco_fatal(ctx,"a receiving program must receive to the end of the stream before close");
    if(ctx->role==CTCO_PRODUCER) {
        ctco_exports_finish(ctx); cotocoa_flush(ctx,e); ctco_inputs_finish(ctx); ctco_exports_check_unused(ctx); ctco_inputs_check_unused(ctx);
        MPI_Barrier(ctx->agree_comm);   /* everything this program sent has been consumed */
        ctco_notice bye={.connection=-1};
        for(int i=0;i<p->program_count && ctx->rank==0;++i) for(int k=0;k<p->connection_count;++k)
            if(p->connections[k].producer==ctx->program && p->connections[k].consumer==i) {
                for(int r=0;r<p->programs[i].ranks;r+=p->programs[i].group_size)
                    MPI_Send(&bye,(int)sizeof(bye),MPI_BYTE,p->programs[i].first+r,TAG_NOTICE,ctx->data_comm);
                break;
            }
    }
    ctco_replies_finish(ctx);
    MPI_Comm_free(&ctx->comm); MPI_Comm_free(&ctx->agree_comm); MPI_Comm_free(&ctx->data_comm);
    ctco_status(ctx,"closed",NULL,1); ctco_status_end(ctx,10);
    guard_context=NULL; ctco_tell_launcher('c');
    ctco_tickets_end(ctx);
    ctco_exports_free(ctx); ctco_inputs_free(ctx); free(ctx->spare);
    for(int i=0;i<COTOCOA_MAX_PROGRAMS;++i) { free(ctx->busy[i]); free(ctx->near[i]); }
    for(int i=0;i<p->connection_count;++i) {
        ctco_route *r=&ctx->routes[i];
        for(int s=0;r->slots && s<p->connections[i].slots;++s) ctco_release_slot(r,&r->slots[s]);
        ctco_shared_close(r->fd); ctco_drop_views(ctx,i);
        free(r->slots); free(r->received); free(r->views); ctco_origin_release(r->origin);
    }
    ctco_shared_close(ctx->probe);
    int owns=ctx->owns_mpi; free(ctx->arrivals); free(ctx->routes); ctco_plan_free(p); free(ctx); if(owns) MPI_Finalize(); return COTOCOA_OK;
}
#endif
