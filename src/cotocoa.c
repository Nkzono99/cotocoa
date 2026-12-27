#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PROTOCOL 6
_Static_assert(sizeof(int)==4 && sizeof(float)==4 && sizeof(double)==8,
               "CoToCoA requires 32-bit int/float and 64-bit double");

/* A ticket names the slots its array was put into. */
typedef struct { int route,slot; uint64_t serial; } ticket_entry;
struct cotocoa_ticket {
    cotocoa_context *context;
    cotocoa_ticket *next;
    ticket_entry *entries;
    int entry_count,completed;
    unsigned int references;
};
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
/* A consumer with nothing to do leaves the core to others after a
 * millisecond: a viewer may share it with a rank of the simulation. MPI may take
 * in one message per look, and the notice of a frame can be behind the data of
 * hundreds of ranks, so naps are rare while messages arrive. */
static void idle(cotocoa_context *ctx,const char *operation,double started)
{
    ctco_guard(operation,started);
    if(MPI_Wtime()-started<=1e-3) return;
    int arriving; MPI_Iprobe(MPI_ANY_SOURCE,MPI_ANY_TAG,ctx->data_comm,&arriving,MPI_STATUS_IGNORE);
    if(!arriving || ++ctx->looks%256==0) { struct timespec pause={0,100000}; nanosleep(&pause,NULL); }
}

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
static cotocoa_array_view make_view(const void *data,int dtype,int ndim,const int64_t *shape,int order)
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
{ return make_view(p,COTOCOA_FLOAT64,n,s,order); }
cotocoa_array_view cotocoa_view_f32(const float *p,int n,const int64_t *s,int order)
{ return make_view(p,COTOCOA_FLOAT32,n,s,order); }
cotocoa_array_view cotocoa_view_i32(const int32_t *p,int n,const int64_t *s,int order)
{ return make_view(p,COTOCOA_INT32,n,s,order); }
cotocoa_send_options cotocoa_send_defaults(void)
{ cotocoa_send_options o={0}; return o; }

static int groups_of(const ctco_program *a) { return a->ranks/a->group_size; }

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
        if(!(ctx->near[to]=calloc((size_t)groups_of(a),1))) ctco_fatal(ctx,"cannot allocate the layout");
        for(int g=0;g<groups_of(a);++g) {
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
            if(c->kind!=CTCO_INPUT && memchr(ctx->near[c->consumer],1,(size_t)groups_of(&p->programs[c->consumer]))) r->fd=ctco_shared_file("cotocoa-slots",c->slots);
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
    for(int i=0;i<ctx->program;++i) color+=groups_of(&p->programs[i]);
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
           !(*busy=calloc((size_t)groups_of(&p->programs[c->consumer]),sizeof(int)))) ctco_fatal(ctx,"cannot allocate workers");
    }
    guard_context=ctx; opened_by=getpid(); *out=ctx;
    ctco_status(ctx,"open",NULL,1);
    return COTOCOA_OK;
}
MPI_Comm cotocoa_comm(const cotocoa_context *ctx) { return ctx ? ctx->comm : MPI_COMM_NULL; }
MPI_Fint cotocoa_comm_f(const cotocoa_context *ctx) { return MPI_Comm_c2f(cotocoa_comm(ctx)); }

/* ---- producer --------------------------------------------------------------- */

int ctco_check_view(const char *name,const cotocoa_array_view *a,int any_size,cotocoa_error *error)
{
    if(!a || (a->dtype!=COTOCOA_FLOAT64 && a->dtype!=COTOCOA_FLOAT32 && a->dtype!=COTOCOA_INT32) || a->ndim<1 || a->ndim>3)
        return ctco_fail(error,COTOCOA_INVALID,"%s: needs a float64, float32 or int32 array with one to three dimensions",name);
    uint64_t span=0,elements=1;
    for(int d=0;d<a->ndim;++d) {
        if(a->shape[d]<1 || a->strides[d]==INT64_MIN)
            return ctco_fail(error,COTOCOA_INVALID,"%s: the array is empty on dimension %d",name,d+1);
        if(!any_size && elements>(uint64_t)INT_MAX/(uint64_t)a->shape[d])
            return ctco_fail(error,COTOCOA_INVALID,"%s: the array has more than %d elements",name,INT_MAX);
        if(!any_size) elements*=(uint64_t)a->shape[d];
        uint64_t stride=(uint64_t)(a->strides[d]<0 ? -a->strides[d] : a->strides[d]);
        if(a->shape[d]>1 && stride>(PTRDIFF_MAX-span)/(uint64_t)(a->shape[d]-1))
            return ctco_fail(error,COTOCOA_INVALID,"%s: overflowing stride",name);
        span+=(uint64_t)(a->shape[d]-1)*stride;
    }
    if(!a->data) return ctco_fail(error,COTOCOA_INVALID,"%s: null array",name);
    return COTOCOA_OK;
}
int ctco_consumer_rank(const cotocoa_context *ctx,int connection)
{ return ctx->plan.programs[ctx->plan.connections[connection].consumer].first; }
void ctco_send_notice(cotocoa_context *ctx,int connection,ctco_slot *s,int target)
{
    s->notice.connection=connection; s->notice.source_rank=ctx->rank;
    s->notice.slot=(int32_t)(s-ctx->routes[connection].slots);
    MPI_Isend(&s->notice,(int)sizeof(s->notice),MPI_BYTE,target,TAG_NOTICE,ctx->data_comm,&s->requests[1]);
    if(s->state==SLOT_HELD) --ctx->held;
    s->state=SLOT_SENT; ++ctx->sent;
}
static void transmit(cotocoa_context *ctx,int index,ctco_slot *s,int group)
{
    ctco_program *to=&ctx->plan.programs[ctx->plan.connections[index].consumer];
    int target=to->first+group*to->group_size;
    s->group=group; s->notice.fd=-1;
    if(!s->borrowed && ctx->routes[index].fd>=0 && ctx->near[ctx->plan.connections[index].consumer][group]) {
        s->notice.pid=(int32_t)getpid(); s->notice.fd=ctx->routes[index].fd; ctco_mark_written(s->buffer,s->notice.sequence);
    } else if(s->borrowed) {
        MPI_Datatype type; MPI_Type_dup(ctco_mpi_type(s->view.dtype),&type);
        for(int d=0;d<s->view.ndim;++d) {
            MPI_Datatype next;
            MPI_Type_create_hvector((int)s->view.shape[d],1,(MPI_Aint)s->view.strides[d],type,&next);
            MPI_Type_free(&type); type=next;
        }
        MPI_Type_commit(&type);
        MPI_Isend(s->view.data,1,type,target,TAG_PAYLOAD+index,ctx->data_comm,&s->requests[0]);
        MPI_Type_free(&type);
    } else MPI_Isend(s->buffer,(int)s->notice.elements,ctco_mpi_type(s->view.dtype),target,TAG_PAYLOAD+index,ctx->data_comm,&s->requests[0]);
    ctco_send_notice(ctx,index,s,target);
}
static void collect_done(cotocoa_context *ctx)
{
    for(;;) {
        int there=0; MPI_Status status; ctco_done d;
        MPI_Iprobe(MPI_ANY_SOURCE,TAG_DONE,ctx->data_comm,&there,&status);
        if(!there) return;
        int bytes; MPI_Get_count(&status,MPI_BYTE,&bytes);
        if((size_t)bytes>ctx->spare_bytes) {
            free(ctx->spare); ctx->spare_bytes=(size_t)bytes;
            if(!(ctx->spare=malloc((size_t)bytes))) ctco_fatal(ctx,"cannot allocate a value of %d bytes",bytes);
        }
        MPI_Recv(ctx->spare,bytes,MPI_BYTE,status.MPI_SOURCE,TAG_DONE,ctx->data_comm,MPI_STATUS_IGNORE);
        memcpy(&d,ctx->spare,sizeof(d));
        ctco_slot *s=&ctx->routes[d.connection].slots[d.slot]; ctco_connection *c=&ctx->plan.connections[d.connection];
        if(c->kind==CTCO_INPUT && ctx->rank && d.sequence>ctx->routes[d.connection].sequence) { ctco_keep_early(ctx,(size_t)bytes); continue; }
        if(s->state!=SLOT_SENT || s->notice.sequence!=d.sequence) ctco_fatal(ctx,"%s was answered twice",c->name);
        s->state=SLOT_DONE;
        if(c->kind==CTCO_INPUT) {       /* the value stays with the slot, which gives its old memory for the next one */
            char *old=s->buffer; size_t capacity=s->capacity;
            s->buffer=ctx->spare; s->capacity=ctx->spare_bytes; ctx->spare=old; ctx->spare_bytes=capacity;
            s->view.shape[0]=bytes-(int)sizeof(d);
        }
        if(c->kind==CTCO_TASK) ctx->busy[c->consumer][s->group]=0;
    }
}
int ctco_slot_free(cotocoa_context *ctx,ctco_slot *s)
{
    if(s->state==SLOT_SENT) collect_done(ctx);
    if(s->state==SLOT_DONE) {   /* the consumer has the data: these return at once */
        ctco_wait_request(&s->requests[0],"payload"); ctco_wait_request(&s->requests[1],"notice");
        s->state=SLOT_FREE;
    }
    return s->state==SLOT_FREE;
}
static int sent_count(cotocoa_context *ctx,int index)
{
    int sent=0;
    for(int i=0;i<ctx->plan.connections[index].slots;++i) {
        ctco_slot_free(ctx,&ctx->routes[index].slots[i]);
        sent+=ctx->routes[index].slots[i].state==SLOT_SENT;
    }
    return sent;
}
/* The oldest task that waits for this connection's program to have a free group of
 * workers. The rank that submitted a task also hands it out, whenever it calls
 * CoToCoA; a group counts as free once it has answered this rank's last task. */
static int hand_out(cotocoa_context *ctx)
{
    int index=-1,group=-1; ctco_slot *oldest=NULL;
    for(int i=0;i<ctx->plan.connection_count;++i) {
        ctco_connection *c=&ctx->plan.connections[i]; ctco_route *r=&ctx->routes[i];
        if(!r->slots || c->kind!=CTCO_TASK) continue;
        int groups=groups_of(&ctx->plan.programs[c->consumer]),spare=-1;
        for(int k=0;k<groups && spare<0;++k) {
            int g=(ctx->rank+k)%groups;     /* ranks that submit start with different groups */
            if(!ctx->busy[c->consumer][g]) spare=g;
        }
        if(spare<0) continue;
        for(int s=0;s<c->slots;++s) if(r->slots[s].state==SLOT_HELD && (!oldest || r->slots[s].serial<oldest->serial)) {
            oldest=&r->slots[s]; index=i; group=spare;
        }
    }
    if(!oldest) return 0;
    ctx->busy[ctx->plan.connections[index].consumer][group]=1;
    transmit(ctx,index,oldest,group); return 1;
}
/* Send what is held here and whose turn has come. */
void ctco_pump(cotocoa_context *ctx)
{
    ctco_exports_progress(ctx);
    if(!ctx->held) return;
    collect_done(ctx);
    while(hand_out(ctx)) {}
    for(int i=0;i<ctx->plan.connection_count;++i) {
        ctco_connection *c=&ctx->plan.connections[i]; ctco_route *r=&ctx->routes[i];
        if(!r->slots || c->delivery!=CTCO_LATEST) continue;
        for(int s=0;s<c->slots;++s)
            if(r->slots[s].state==SLOT_HELD && sent_count(ctx,i)<c->slots-1) transmit(ctx,i,&r->slots[s],0);
    }
}
int ctco_next_slot(cotocoa_context *ctx,int index)
{
    ctco_route *r=&ctx->routes[index]; int slot=r->next_slot;
    r->next_slot=(slot+1)%ctx->plan.connections[index].slots;
    if(ctco_slot_free(ctx,&r->slots[slot])) return slot;
    double started=MPI_Wtime();
    do { ctco_pump(ctx); ctco_guard("consumer",started); } while(!ctco_slot_free(ctx,&r->slots[slot]));
    ctco_waited(started); return slot;
}
static int any_slot(cotocoa_context *ctx,int index)
{
    double started=MPI_Wtime();
    for(int waited=0;;waited=1) {
        for(int s=0;s<ctx->plan.connections[index].slots;++s)
            if(ctco_slot_free(ctx,&ctx->routes[index].slots[s])) { if(waited) ctco_waited(started); return s; }
        ctco_pump(ctx); ctco_guard("worker",started);
    }
}
static void release_slot(ctco_route *r,ctco_slot *s)
{
    if(r->fd>=0) ctco_shared_unmap(s->buffer,s->capacity); else free(s->buffer);
    s->buffer=NULL; s->capacity=0;
}
int ctco_reserve(cotocoa_context *ctx,int index,int slot,size_t bytes)
{
    ctco_route *r=&ctx->routes[index]; ctco_slot *s=&r->slots[slot];
    if(s->capacity>=bytes && s->buffer) return 1;
    release_slot(r,s);
    bytes+=bytes/8+1;       /* what is not used takes no memory */
    s->buffer=r->fd>=0 ? ctco_shared_map(0,r->fd,slot,bytes) : malloc(bytes);
    if(s->buffer) s->capacity=bytes;
    return s->buffer!=NULL;
}
/* `latest` never waits: it replaces the array that is still held, and at most
 * slots-1 are on their way, so one slot is always available. */
static int latest_slot(cotocoa_context *ctx,int index)
{
    ctco_slot *slots=ctx->routes[index].slots; int n=ctx->plan.connections[index].slots;
    sent_count(ctx,index);
    for(int s=0;s<n;++s) if(slots[s].state==SLOT_HELD) { ++ctx->dropped; --ctx->held; slots[s].state=SLOT_FREE; return s; }
    for(int s=0;s<n;++s) if(slots[s].state==SLOT_FREE) return s;
    ctco_fatal(ctx,"no slot for the newest array"); return -1;
}
static void send_one(cotocoa_context *ctx,int index,const cotocoa_array_view *a,
                      const cotocoa_send_options *o,int borrowed,ticket_entry *entry)
{
    ctco_connection *c=&ctx->plan.connections[index]; ctco_route *r=&ctx->routes[index];
    ctx->current_connection=index; ctx->current_step=o->step;
    int number=c->kind==CTCO_TASK ? any_slot(ctx,index) :
        (c->delivery==CTCO_LATEST ? latest_slot(ctx,index) : ctco_next_slot(ctx,index));
    ctco_slot *s=&r->slots[number]; size_t unit=ctco_itemsize(a->dtype);
    s->serial=++ctx->serial; s->borrowed=borrowed; s->view=*a;
    ctco_notice *n=&s->notice; memset(n,0,sizeof(*n));
    n->form=COTOCOA_ARRAY; n->dtype=a->dtype; n->ndim=a->ndim; n->elements=1;
    n->sequence=++r->sequence; n->step=o->step; n->has_time=!!o->has_time; n->time=o->time;
    for(int d=0;d<3;++d) {
        if(d>=a->ndim) { s->view.shape[d]=1; s->view.strides[d]=0; }
        else { n->offset[d]=o->offset[d]; n->global_shape[d]=o->global_shape[d]; }
        n->shape[d]=s->view.shape[d]; n->elements*=n->shape[d];
    }
    if(!borrowed) {
        if(!ctco_reserve(ctx,index,number,(size_t)n->elements*unit)) ctco_fatal(ctx,"%s: cannot allocate a copy of %lld elements",c->name,(long long)n->elements);
        const int64_t *m=s->view.shape,into[3]={1,m[0],m[0]*m[1]};
        ctco_copy_box(s->buffer,a->dtype,a->data,a->dtype,m,s->view.strides,into);
    }
    if(entry) { entry->route=index; entry->slot=number; entry->serial=s->serial; }
    if(c->kind==CTCO_TASK) { s->state=SLOT_HELD; ++ctx->held; ctco_pump(ctx); }
    else if(c->delivery==CTCO_LATEST && sent_count(ctx,index)>=c->slots-1) { s->state=SLOT_HELD; ++ctx->held; }
    else transmit(ctx,index,s,0);
    ctco_status(ctx,"sent",NULL,0);
}
static int send_all(cotocoa_context *ctx,const char *port,int kind,const cotocoa_array_view *a,
                     const cotocoa_send_options *o,int borrowed,cotocoa_ticket **out,cotocoa_error *error)
{
    cotocoa_send_options defaults=cotocoa_send_defaults(); if(!o) o=&defaults;
    if(out) *out=NULL;
    if(!ctx || ctx->role!=CTCO_PRODUCER || !port) return ctco_fail(error,COTOCOA_STATE,"send/submit requires the Context of a sending program and a port");
    int matches=0,rc=ctco_check_view(port,a,0,error); if(rc) return rc;
    if(o->has_time && !isfinite(o->time)) return ctco_fail(error,COTOCOA_INVALID,"%s: non-finite time",port);
    for(int d=0;d<a->ndim;++d) if(o->offset[d]<0 || o->global_shape[d]<0 ||
        (o->global_shape[d] && (a->shape[d]>o->global_shape[d] || o->offset[d]>o->global_shape[d]-a->shape[d])))
            return ctco_fail(error,COTOCOA_INVALID,"%s: the array does not fit into the global shape on dimension %d",port,d+1);
    for(int i=0;i<ctx->plan.connection_count;++i) {
        ctco_connection *c=&ctx->plan.connections[i];
        if(c->producer!=ctx->program || strcmp(c->source_port,port) || c->kind!=kind) continue;
        if(ctx->routes[i].published) return ctco_fail(error,COTOCOA_STATE,"port %s was defined; use publish for it",port);
        if(c->extract.given) return ctco_fail(error,COTOCOA_INVALID,
            "connection %s extracts data (every, selection, ...), which only publish does; the program sends %s with send",c->name,port);
        ++matches;
    }
    if(!matches) return ctco_fail(error,COTOCOA_INVALID,"no %s connection takes port '%s'",kind==CTCO_TASK ? "task" : "stream",port);
    cotocoa_ticket *t=NULL;
    if(out) {
        t=calloc(1,sizeof(*t));
        if(t && !(t->entries=calloc((size_t)matches,sizeof(ticket_entry)))) { free(t); t=NULL; }
        if(!t) return ctco_fail(error,COTOCOA_MEMORY,"cannot allocate ticket");
        t->references=1; t->context=ctx; t->next=ctx->tickets; ctx->tickets=t; *out=t;
    }
    ctco_pump(ctx);
    for(int i=0;i<ctx->plan.connection_count;++i) {
        ctco_connection *c=&ctx->plan.connections[i];
        if(c->producer==ctx->program && c->kind==kind && !strcmp(c->source_port,port))
            send_one(ctx,i,a,o,borrowed,t ? &t->entries[t->entry_count++] : NULL);
    }
    return COTOCOA_OK;
}
int cotocoa_send(cotocoa_context *ctx,const char *name,const cotocoa_array_view *a,
                 const cotocoa_send_options *o,cotocoa_error *error)
{ return send_all(ctx,name,CTCO_STREAM,a,o,0,NULL,error); }
int cotocoa_submit(cotocoa_context *ctx,const char *name,const cotocoa_array_view *a,
                   const cotocoa_send_options *o,cotocoa_ticket **out,cotocoa_error *error)
{ return out ? send_all(ctx,name,CTCO_TASK,a,o,0,out,error) : ctco_fail(error,COTOCOA_INVALID,"submit requires a ticket output"); }
int cotocoa_borrow(cotocoa_context *ctx,const char *name,const cotocoa_array_view *a,
                   const cotocoa_send_options *o,cotocoa_ticket **out,cotocoa_error *error)
{ return out ? send_all(ctx,name,CTCO_STREAM,a,o,1,out,error) : ctco_fail(error,COTOCOA_INVALID,"borrow requires a ticket output"); }
int cotocoa_submit_borrow(cotocoa_context *ctx,const char *name,const cotocoa_array_view *a,
                          const cotocoa_send_options *o,cotocoa_ticket **out,cotocoa_error *error)
{ return out ? send_all(ctx,name,CTCO_TASK,a,o,1,out,error) : ctco_fail(error,COTOCOA_INVALID,"submit requires a ticket output"); }

static void ticket_update(cotocoa_ticket *t)
{
    if(t->completed || !t->context) return;
    ctco_pump(t->context); t->completed=1;
    for(int i=0;i<t->entry_count;++i) {
        ticket_entry *e=&t->entries[i]; ctco_slot *s=&t->context->routes[e->route].slots[e->slot];
        if(s->serial==e->serial && !ctco_slot_free(t->context,s)) t->completed=0;
    }
}
int cotocoa_ticket_test(cotocoa_ticket *t,int *done,cotocoa_error *error)
{
    if(!t || !done) return ctco_fail(error,COTOCOA_INVALID,"ticket test requires ticket and output");
    ticket_update(t); *done=t->completed; return COTOCOA_OK;
}
int cotocoa_ticket_wait(cotocoa_ticket *t,cotocoa_error *error)
{
    if(!t) return ctco_fail(error,COTOCOA_INVALID,"wait requires a ticket");
    double started=MPI_Wtime();
    for(ticket_update(t);!t->completed && t->context;ticket_update(t)) ctco_guard("ticket-completion",started);
    ctco_waited(started);
    return COTOCOA_OK;
}
void cotocoa_ticket_retain(cotocoa_ticket *t) { if(t) ++t->references; }
void cotocoa_ticket_release(cotocoa_ticket *t)
{
    if(!t || --t->references) return;
    if(t->context) {
        cotocoa_ticket **link=&t->context->tickets;
        while(*link && *link!=t) link=&(*link)->next;
        if(*link) *link=t->next;
    }
    free(t->entries); free(t);
}
int cotocoa_flush(cotocoa_context *ctx,cotocoa_error *error)
{
    if(!ctx || ctx->role!=CTCO_PRODUCER) return ctco_fail(error,COTOCOA_STATE,"flush requires the Context of a sending program");
    ctco_exports_settle(ctx);       /* counts its own waiting */
    double started=MPI_Wtime();
    for(int busy=1;busy;) {
        ctco_pump(ctx); busy=0;
        for(int i=0;i<ctx->plan.connection_count;++i) if(ctx->routes[i].slots)
            for(int s=0;s<ctx->plan.connections[i].slots;++s) busy|=!ctco_slot_free(ctx,&ctx->routes[i].slots[s]);
        if(busy) ctco_guard("flush",started);
    }
    ctco_waited(started);
    return COTOCOA_OK;
}

/* ---- consumer --------------------------------------------------------------- */

static void drop_views(cotocoa_context *ctx,int index)
{
    ctco_route *r=&ctx->routes[index]; const ctco_connection *c=&ctx->plan.connections[index];
    for(int i=0;r->views && i<ctx->plan.programs[c->producer].ranks*c->slots;++i) {
        ctco_shared_unmap(r->views[i].data,r->views[i].capacity); r->views[i].data=NULL; r->views[i].capacity=0;
    }
}
char *ctco_view(cotocoa_context *ctx,int index,int source,int slot,int pid,int fd,size_t bytes)
{
    const ctco_connection *c=&ctx->plan.connections[index]; int i=source*c->slots+slot;
    char **data=&ctx->routes[index].views[i].data; size_t *capacity=&ctx->routes[index].views[i].capacity;
    if(*data && *capacity>=bytes) return *data;
    ctco_shared_unmap(*data,*capacity); bytes+=bytes/8;
    if(!(*data=ctco_shared_map(pid,fd,slot,bytes))) {      /* too many at a time? */
        for(int k=0;k<ctx->plan.connection_count;++k) drop_views(ctx,k);
        if(!(*data=ctco_shared_map(pid,fd,slot,bytes))) ctco_fatal(ctx,"%s: cannot read the memory of rank %d on this node",c->name,source);
    }
    *capacity=bytes; return *data;
}
/* Tell the sender that this message is done, which lets it use the slot again. */
void ctco_answer(cotocoa_context *ctx,const ctco_notice *n)
{
    ctco_done done={.connection=n->connection,.slot=n->slot,.sequence=n->sequence};
    MPI_Send(&done,(int)sizeof(done),MPI_BYTE,ctx->plan.programs[ctx->plan.connections[n->connection].producer].first+n->source_rank,TAG_DONE,ctx->data_comm);
}
static int receive_impl(cotocoa_context *ctx,const char *name,int kind,cotocoa_message **out,cotocoa_error *error)
{
    if(!ctx || ctx->role!=CTCO_CONSUMER || !out) return ctco_fail(error,COTOCOA_STATE,"receive requires the Context of a receiving program");
    *out=NULL;
    if(ctx->active) return ctco_fail(error,COTOCOA_STATE,"receive: complete the previous message first");
    if(name && !strcmp(name,"*")) name=NULL;
    for(int i=0;i<ctx->plan.connection_count;++i) {
        ctco_connection *c=&ctx->plan.connections[i]; if(c->consumer!=ctx->program) continue;
        if((name && strcmp(name,c->target_port)) || (kind>=0 && c->kind!=kind))
            return ctco_fail(error,COTOCOA_STATE,"receive %s: this program also gets %s; receive any port and look at message.port",name ? name : "",c->target_port);
    }
    if(ctx->ended) return COTOCOA_END;
    ctco_status(ctx,"receive",NULL,0);
    ctco_notice n; ctco_arrival frame={0}; double started=MPI_Wtime(),since=started,before=ctx->waited;
    while(ctx->rank==0) {
        int there=0; MPI_Status status;
        if(!ctx->byes && !ctx->arrival_count) { n.connection=-1; break; }
        MPI_Iprobe(MPI_ANY_SOURCE,TAG_NOTICE,ctx->data_comm,&there,&status);
        if(there) {
            MPI_Recv(&n,(int)sizeof(n),MPI_BYTE,status.MPI_SOURCE,TAG_NOTICE,ctx->data_comm,MPI_STATUS_IGNORE);
            if(n.connection<0) --ctx->byes;
            else if(n.form==COTOCOA_ARRAY && ctx->plan.connections[n.connection].kind!=CTCO_INPUT) break;
            else ctco_expect_frame(ctx,&n);
        }
        if(ctco_next_frame(ctx,&frame,&there)) { n=frame.notice; break; }
        if(there) { since=MPI_Wtime(); continue; }
        if(ctx->arrival_count) { ctx->current_connection=ctx->arrivals[0].notice.connection; ctx->current_step=ctx->arrivals[0].notice.step; }
        idle(ctx,ctx->arrival_count ? "parts of a frame" : "receive",since);
    }
    if(ctx->listeners>1) MPI_Bcast(&n,(int)sizeof(n),MPI_BYTE,0,ctx->comm);
    ctx->waited=before+MPI_Wtime()-started;     /* with the waits inside */
    if(n.connection<0) { ctx->ended=1; return COTOCOA_END; }
    ctco_connection *c=&ctx->plan.connections[n.connection]; ctco_route *r=&ctx->routes[n.connection];
    ctco_program *a=&ctx->plan.programs[c->producer];
    ctx->current_connection=n.connection; ctx->current_step=n.step;
    int64_t *last=&r->received[n.source_rank];
    if(n.sequence<=*last || (c->kind==CTCO_STREAM && c->delivery==CTCO_ALL && n.sequence!=*last+1))
        ctco_fatal(ctx,"out-of-order message on %s from rank %d",c->name,(int)n.source_rank);
    *last=n.sequence;
    cotocoa_message *message=calloc(1,sizeof(*message));
    if(!message) ctco_fatal(ctx,"cannot allocate message for %s",c->name);
    message->context=ctx; int sender=a->first+n.source_rank;
    message->notice=n; message->answered=frame.answered;
    cotocoa_metadata *m=&message->metadata;
    m->step=n.step; m->sequence=n.sequence; m->source_rank=n.source_rank; m->has_time=n.has_time; m->time=n.time;
    m->dtype=n.dtype; m->ndim=n.ndim; m->form=n.form;
    m->kind=c->kind; m->connection_id=n.connection; m->source_count=a->ranks; m->delivery=c->delivery;
    memcpy(m->offset,n.offset,sizeof(m->offset)); memcpy(m->shape,n.shape,sizeof(m->shape));
    memcpy(m->global_shape,n.global_shape,sizeof(m->global_shape));
    for(int d=0;d<3;++d)
        if(c->axes[d][0]) memcpy(m->axes[d],c->axes[d],64); else snprintf(m->axes[d],64,"axis_%d",d);
    strcpy(m->units,c->units[0] ? c->units : "1"); strcpy(m->time_unit,c->time_unit[0] ? c->time_unit : "1");
    memcpy(m->name,c->name,64); memcpy(m->port,c->target_port,64); memcpy(m->source,a->name,64);
    memcpy(m->source_port,c->source_port,64);
    static const char *const reductions[]={"","min","max","sum","mean"};
    strcpy(m->reduce,reductions[c->extract.reduce]);
    if(c->kind==CTCO_INPUT) ctco_receive_question(ctx,&n,message);
    else if(n.form==COTOCOA_ARRAY) {
        message->data=malloc((size_t)n.elements*ctco_itemsize(n.dtype));
        if(!message->data) ctco_fatal(ctx,"cannot allocate %lld elements for %s",(long long)n.elements,c->name);
        if(ctx->rank==0 && n.fd>=0) {
            size_t bytes=(size_t)n.elements*ctco_itemsize(n.dtype); char *from=ctco_view(ctx,n.connection,n.source_rank,n.slot,n.pid,n.fd,bytes);
            double started=MPI_Wtime();
            while(!ctco_mark_ready(from,n.sequence)) ctco_guard("payload",started);
            memcpy(message->data,from,bytes); ctco_mark_taken(from,n.sequence);
        } else if(ctx->rank==0) {
            MPI_Request request;
            MPI_Irecv(message->data,(int)n.elements,ctco_mpi_type(n.dtype),sender,TAG_PAYLOAD+n.connection,ctx->data_comm,&request);
            ctco_wait_request(&request,"payload");
        }
        if(ctx->listeners>1) MPI_Bcast(message->data,(int)n.elements,ctco_mpi_type(n.dtype),0,ctx->comm);
    } else ctco_deliver_frame(ctx,&n,&frame,message);
    ctx->active=message; *out=message;
    ++ctx->received; ctco_status(ctx,"processing",NULL,0);
    return COTOCOA_OK;
}
const char *cotocoa_incoming(const cotocoa_context *ctx,int index,int *kind,int *buffer_slots,int64_t *start,int64_t *stop,int64_t *every)
{
    if(ctx) for(int k=0;k<ctx->plan.connection_count;++k) {
        const ctco_connection *c=&ctx->plan.connections[k];
        if(c->consumer!=ctx->program || index--) continue;
        if(kind) *kind=c->kind;
        if(buffer_slots) *buffer_slots=c->slots;
        if(start) *start=c->extract.given ? c->extract.start : INT64_MIN;
        if(stop) *stop=c->extract.stop;
        if(every) *every=c->extract.every;
        return c->target_port;
    }
    return NULL;
}
int cotocoa_receive_alone(cotocoa_context *ctx,cotocoa_error *e)
{
    if(!ctx || ctx->role!=CTCO_CONSUMER || (!ctx->alone && (ctx->ended || ctx->received))) return ctco_fail(e,COTOCOA_STATE,"receive_alone comes before the first receive of a receiving program");
    for(int k=0;k<ctx->plan.connection_count;++k)
        if(ctx->plan.connections[k].consumer==ctx->program && ctx->plan.connections[k].kind==CTCO_TASK)
            return ctco_fail(e,COTOCOA_STATE,"receive_alone: %s gets tasks; every rank of a group receives those",ctx->plan.connections[k].target_port);
    if(!ctx->alone) { ctx->alone=1; ctx->listeners=1; ctx->ended=ctx->rank!=0; }
    return COTOCOA_OK;
}
int cotocoa_receive(cotocoa_context *ctx,const char *name,cotocoa_message **out,cotocoa_error *e)
{ return receive_impl(ctx,name,-1,out,e); }
int cotocoa_next_task(cotocoa_context *ctx,const char *name,cotocoa_message **out,cotocoa_error *e)
{ return receive_impl(ctx,name,CTCO_TASK,out,e); }
int cotocoa_message_view(const cotocoa_message *m,cotocoa_array_view *out,cotocoa_error *e)
{
    if(!m || !out) return ctco_fail(e,COTOCOA_INVALID,"message_view requires message and output");
    *out=make_view(m->data,m->metadata.dtype,m->metadata.ndim,m->metadata.shape,COTOCOA_ORDER_F); return COTOCOA_OK;
}
int cotocoa_message_metadata(const cotocoa_message *m,cotocoa_metadata *out,cotocoa_error *e)
{ if(!m || !out) return ctco_fail(e,COTOCOA_INVALID,"metadata requires message and output"); *out=m->metadata; return COTOCOA_OK; }
int cotocoa_complete(cotocoa_message *m,cotocoa_error *e)
{
    if(!m) return ctco_fail(e,COTOCOA_INVALID,"complete requires a message");
    if(m->completed) return ctco_fail(e,COTOCOA_STATE,"message already completed");
    cotocoa_context *ctx=m->context;
    /* With receive_alone, another process may give the value, and later. */
    if(m->question && !m->replied && !ctx->alone && ctx->rank==0) return ctco_fail(e,COTOCOA_STATE,"complete: %s asks for a value; reply first",m->metadata.port);
    if(ctx->listeners>1) MPI_Barrier(ctx->comm);
    if(ctx->rank==0 && !m->answered && !m->question) ctco_answer(ctx,&m->notice);
    ++ctx->completed; ctco_status(ctx,"completed",NULL,0);
    ctx->active=NULL; m->context=NULL; m->completed=1; return COTOCOA_OK;
}
void cotocoa_message_release(cotocoa_message *m)
{
    if(!m) return;
    if(!m->completed) ctco_fatal(m->context,"cannot release an incomplete message");
    ctco_origin_release(m->origin); free(m->question); free(m->data); free(m->ids); free(m);
}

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
    for(cotocoa_ticket *t=ctx->tickets;t;) { cotocoa_ticket *next=t->next; t->completed=1; t->context=NULL; t->next=NULL; t=next; }
    ctco_exports_free(ctx); ctco_inputs_free(ctx); free(ctx->spare);
    for(int i=0;i<COTOCOA_MAX_PROGRAMS;++i) { free(ctx->busy[i]); free(ctx->near[i]); }
    for(int i=0;i<p->connection_count;++i) {
        ctco_route *r=&ctx->routes[i];
        for(int s=0;r->slots && s<p->connections[i].slots;++s) release_slot(r,&r->slots[s]);
        ctco_shared_close(r->fd); drop_views(ctx,i);
        free(r->slots); free(r->received); free(r->views); ctco_origin_release(r->origin);
    }
    ctco_shared_close(ctx->probe);
    int owns=ctx->owns_mpi; free(ctx->arrivals); free(ctx->routes); ctco_plan_free(p); free(ctx); if(owns) MPI_Finalize(); return COTOCOA_OK;
}
#endif
