/* Inputs: arrays that a program takes from another one while it runs.
 *
 * Rank 0 of the program that wants a value sends a question, which is a notice without
 * data, after the frames that were published before it. The other program answers with a
 * `done` that carries the array: all of it to rank 0, which hands it on, or to each
 * rank the part that it named in define_input. Several questions may be open, so that
 * values can be asked for in advance; they come back in any order. */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ctco_input {
    cotocoa_question *definition;       /* sent with the first question */
    MPI_Request request;
    int64_t mine;                       /* elements for this rank */
    int started, used;                  /* used: a value was given */
    int64_t step, asked, holds;         /* last step seen, last one asked for, and the one whose value holds */
};
/* Rank 0 asks for all ranks, so the part of another one may come before that rank gets to the step. */
struct ctco_early { ctco_early *next; char *data; size_t bytes; };
struct ctco_reply { ctco_reply *next; int count; MPI_Request *requests; char *data; };

static int input_of(const cotocoa_context *ctx,const char *port)
{
    for(int i=0;i<ctx->plan.connection_count;++i) {
        const ctco_connection *c=&ctx->plan.connections[i];
        if(c->kind==CTCO_INPUT && c->producer==ctx->program && !strcmp(c->source_port,port)) return i;
    }
    return -1;
}
/* Whether define_input was called for this port, also if no program gives it. */
static int is_defined(const cotocoa_context *ctx,const char *port)
{
    size_t n=strlen(port);
    for(const char *at=ctx->input_ports;at && *at;at+=2) {
        const char *end=at+strcspn(at,",");
        if((size_t)(end-at)==n && !memcmp(at,port,n)) return 1;
        if(!*(at=end)) break;
    }
    return 0;
}
int cotocoa_define_input(cotocoa_context *ctx,const char *port,const cotocoa_grid *g,cotocoa_error *error)
{
    if(!ctx || !port || !g) return ctco_fail(error,COTOCOA_INVALID,"define_input requires a Context, a port and a grid");
    int good=g->ndim>=1 && g->ndim<=3 && (g->dtype==COTOCOA_FLOAT64 || g->dtype==COTOCOA_FLOAT32),index=input_of(ctx,port);
    if(!good && index<0) return ctco_fail(error,COTOCOA_INVALID,"define_input %s: needs one to three axes and float64 or float32",port);
    if(!is_defined(ctx,port)) {
        size_t used=ctx->input_ports ? strlen(ctx->input_ports) : 0,size=used+strlen(port)+3; char *grown=realloc(ctx->input_ports,size);
        if(!grown) return ctco_fail(error,COTOCOA_MEMORY,"cannot allocate the input %s",port);
        snprintf(grown+used,size-used,"%s%s",used ? ", " : "",port); ctx->input_ports=grown;
    }
    if(index<0) return COTOCOA_OK;
    ctco_route *r=&ctx->routes[index];
    if(r->input) return ctco_fail(error,COTOCOA_STATE,"define_input %s: it is already defined",port);
    enum { DTYPE, NDIM, SHAPE, BOX=5, WORDS=11 };
    int64_t mine[WORDS]={g->dtype,g->ndim,1,1,1},elements=1; int inside=1,none=0;
    for(int d=0;good && d<3;++d) {
        int64_t n=d<g->ndim ? g->shape[d] : 1,low=d<g->ndim ? g->offset[d] : 0,count=d<g->ndim ? g->count[d] : 1;
        inside=inside && n>0 && low>=0 && count>=0 && low<=n && count<=n-low;
        none|=!count; mine[SHAPE+d]=n; mine[BOX+d]=low; mine[BOX+3+d]=count;
        if(inside && !none) { if(elements>INT_MAX/count) inside=0; else elements*=count; }
    }
    if(none) { memset(&mine[BOX],0,6*sizeof(*mine)); elements=0; }
    if(!good) mine[DTYPE]=-2;       /* the other ranks hear of it, too */
    else if(!inside || elements>(INT_MAX-(int64_t)sizeof(ctco_done))/(int64_t)ctco_itemsize(g->dtype)) mine[DTYPE]=-1;
    int64_t *all=malloc((size_t)ctx->ranks*sizeof(mine)); size_t bytes=sizeof(cotocoa_question)+(size_t)ctx->ranks*6*sizeof(int64_t);
    ctco_input *in=calloc(1,sizeof(*in)); cotocoa_question *q=calloc(1,bytes);
    if(!all || !in || !q) ctco_fatal(ctx,"cannot allocate the input %s",port);
    MPI_Allgather(mine,WORDS,MPI_INT64_T,all,WORDS,MPI_INT64_T,ctx->comm);
    const char *reason=NULL;
    for(int i=0;i<ctx->ranks;++i) {
        const int64_t *a=all+i*WORDS;
        if(a[DTYPE]==-2) reason="needs one to three axes and float64 or float32";
        else if(a[DTYPE]<0) reason="a part is not inside the array, or has more than 2 GB";
        else if(!reason && memcmp(a,all,BOX*sizeof(*a))) reason="the ranks define different arrays";
        q->wanted.parts|=memcmp(&a[BOX],(int64_t[6]){0,0,0,all[SHAPE],all[SHAPE+1],all[SHAPE+2]},6*sizeof(*a))!=0;
        memcpy(q->boxes[i],&a[BOX],6*sizeof(*a));
    }
    free(all);
    if(reason) { free(in); free(q); return ctco_fail(error,COTOCOA_INVALID,"define_input %s: %s",port,reason); }
    q->bytes=q->wanted.parts ? (int64_t)bytes : (int64_t)sizeof(*q); q->done.connection=index;
    q->wanted.dtype=g->dtype; q->wanted.ndim=g->ndim; memcpy(q->wanted.shape,&mine[SHAPE],sizeof(q->wanted.shape));
    memcpy(q->wanted.axes,g->axes,sizeof(g->axes)); memcpy(q->wanted.units,g->units,64); memcpy(q->wanted.time_unit,g->time_unit,64);
    in->definition=q; in->mine=elements; in->request=MPI_REQUEST_NULL; r->input=in;
    return COTOCOA_OK;
}
/* Before the first question: every input that a program gives must be one that this program takes. */
static int check_inputs(cotocoa_context *ctx,cotocoa_error *error)
{
    for(int i=0;i<ctx->plan.connection_count;++i) {
        const ctco_connection *c=&ctx->plan.connections[i];
        if(c->kind==CTCO_INPUT && c->producer==ctx->program && !ctx->routes[i].input)
            return ctco_fail(error,COTOCOA_INVALID,"connection %s: program %s does not take '%s'; it takes %s",c->name,
                ctx->plan.programs[ctx->program].name,c->source_port,ctx->input_ports ? ctx->input_ports : "nothing");
    }
    ctx->inputs_checked=1; return COTOCOA_OK;
}
void ctco_keep_early(cotocoa_context *ctx,size_t bytes)
{
    ctco_early **link=&ctx->early,*e=malloc(sizeof(*e)); if(!e) ctco_fatal(ctx,"cannot allocate a value");
    *e=(ctco_early){.data=ctx->spare,.bytes=bytes}; ctx->spare=NULL; ctx->spare_bytes=0;
    while(*link) link=&(*link)->next;
    *link=e;
}
static void take_early(cotocoa_context *ctx,int index,ctco_slot *s)
{
    for(ctco_early **link=&ctx->early;*link;link=&(*link)->next) {
        ctco_early *e=*link; ctco_done d; memcpy(&d,e->data,sizeof(d));
        if(d.connection!=index || d.sequence!=s->notice.sequence) continue;
        free(s->buffer); s->buffer=e->data; s->capacity=e->bytes; s->view.shape[0]=(int64_t)(e->bytes-sizeof(d));
        s->state=SLOT_DONE; *link=e->next; free(e); return;
    }
}
static void ask(cotocoa_context *ctx,int index,int64_t step,const cotocoa_send_options *o,double time)
{
    ctco_route *r=&ctx->routes[index]; ctco_input *in=r->input; const ctco_wanted *w=&in->definition->wanted;
    if(ctx->rank && !(w->parts && in->mine)) return;        /* gets nothing from the other program */
    ctco_slot *s=&r->slots[ctco_next_slot(ctx,index)]; ctco_notice *n=&s->notice; memset(n,0,sizeof(*n));
    n->form=COTOCOA_ARRAY; n->dtype=w->dtype; n->ndim=w->ndim; n->elements=w->shape[0]*w->shape[1]*w->shape[2];
    n->sequence=++r->sequence; n->step=step; n->has_time=!!o->has_time; n->time=time;
    for(int d=0;d<3;++d) { n->shape[d]=w->shape[d]; if(d<w->ndim) n->global_shape[d]=w->shape[d]; }
    if(ctx->rank) { s->state=SLOT_SENT; take_early(ctx,index,s); return; }
    if(n->sequence==1) MPI_Isend(in->definition,(int)in->definition->bytes,MPI_BYTE,ctco_consumer_rank(ctx,index),TAG_PAYLOAD+index,ctx->data_comm,&in->request);
    ctco_send_notice(ctx,index,s,ctco_consumer_rank(ctx,index));
}
/* Wait for the value of this step. */
static void take(cotocoa_context *ctx,int index,int64_t step,void *values)
{
    ctco_route *r=&ctx->routes[index]; const ctco_input *in=r->input; const ctco_wanted *w=&in->definition->wanted;
    size_t bytes=(size_t)in->mine*ctco_itemsize(w->dtype);
    if(w->parts ? in->mine>0 : ctx->rank==0) {
        ctco_slot *s=r->slots; double started=MPI_Wtime();
        while(!s->notice.sequence || s->notice.step!=step) ++s;
        while(!ctco_slot_free(ctx,s)) { ctco_pump(ctx); ctco_guard("the value of an input",started); }
        ctco_waited(started);
        if(s->view.shape[0]!=(int64_t)bytes) ctco_fatal(ctx,"%s: got %lld bytes instead of %lld",ctx->plan.connections[index].name,(long long)s->view.shape[0],(long long)bytes);
        memcpy(values,s->buffer+sizeof(ctco_done),bytes);
    }
    if(w->parts) return;
    MPI_Request request; MPI_Ibcast(values,(int)in->mine,ctco_mpi_type(w->dtype),0,ctx->agree_comm,&request);
    double started=MPI_Wtime(); int done;
    while(MPI_Test(&request,&done,MPI_STATUS_IGNORE),!done) { ctco_pump(ctx); ctco_guard("the value of an input",started); }
    ctco_waited(started);
}
static void write_shape(char *text,size_t size,const int64_t *shape,int ndim)
{
    size_t n=0; for(int d=0;d<ndim && n<size;++d) n+=(size_t)snprintf(text+n,size-n,"%s%lld",d ? ", " : "",(long long)shape[d]);
}
/* Whether `values` is this rank's part, without gaps. */
static int fits(const ctco_input *in,int rank,const cotocoa_array_view *values)
{
    const ctco_wanted *w=&in->definition->wanted; const int64_t *count=&in->definition->boxes[rank][3];
    if(!in->mine) return 1;
    int64_t stride=(int64_t)ctco_itemsize(w->dtype); int good=values && values->data && values->dtype==w->dtype && values->ndim==w->ndim;
    for(int d=0;good && d<w->ndim;++d) { good=values->shape[d]==count[d] && (count[d]==1 || values->strides[d]==stride); stride*=count[d]; }
    return good;
}
int cotocoa_input(cotocoa_context *ctx,const char *port,const cotocoa_send_options *o,double time_step,const cotocoa_array_view *values,int *given,cotocoa_error *error)
{
    if(!ctx || !port || !o || !given) return ctco_fail(error,COTOCOA_INVALID,"input requires a Context, a port, a step and an output");
    *given=0;
    int rc=ctx->inputs_checked ? COTOCOA_OK : check_inputs(ctx,error); if(rc) return rc;
    if(!is_defined(ctx,port)) return ctco_fail(error,COTOCOA_INVALID,"input %s: call define_input for it first",port);
    int index=input_of(ctx,port); if(index<0) return COTOCOA_OK;
    const ctco_connection *c=&ctx->plan.connections[index]; ctco_input *in=ctx->routes[index].input; int64_t every=c->extract.every;
    if(!fits(in,ctx->rank,values)) {
        const ctco_wanted *w=&in->definition->wanted; char shape[80]=""; write_shape(shape,sizeof(shape),&in->definition->boxes[ctx->rank][3],w->ndim);
        return ctco_fail(error,COTOCOA_INVALID,"input %s: the values need a float%d array of (%s) without gaps",port,w->dtype==COTOCOA_FLOAT64 ? 64 : 32,shape);
    }
    if(o->has_time && !(isfinite(o->time) && isfinite(time_step))) return ctco_fail(error,COTOCOA_INVALID,"input %s: non-finite time",port);
    if(in->started && o->step<=in->step) return ctco_fail(error,COTOCOA_STATE,"input %s: step %lld does not come after step %lld",port,(long long)o->step,(long long)in->step);
    int64_t rest=o->step%every,holds=o->step-(rest<0 ? rest+every : rest);     /* values are for the multiples of every */
    int64_t next=in->started && in->asked+every>holds ? in->asked+every : holds;
    if(o->has_time && time_step==0) for(int64_t s=next;s<=o->step+c->ahead;s+=every) if(s!=o->step)
        return ctco_fail(error,COTOCOA_INVALID,"input %s: at step %lld it asks for step %lld, whose time needs time_step",port,(long long)o->step,(long long)s);
    ctx->current_connection=index; ctx->current_step=holds; ctco_status(ctx,"input",NULL,0);
    in->started=1; in->step=o->step;
    if(next<=o->step+c->ahead) ctco_exports_settle(ctx);    /* a frame with a trigger comes before the question, or not at all */
    for(;next<=o->step+c->ahead;next+=every) { ask(ctx,index,next,o,o->time+(double)(next-o->step)*time_step); in->asked=next; }
    if(in->used && in->holds==holds) return COTOCOA_OK;
    ctx->current_connection=index; ctx->current_step=holds;
    take(ctx,index,holds,in->mine ? (void *)(uintptr_t)values->data : NULL); in->used=1; in->holds=holds; *given=1;
    return COTOCOA_OK;
}
void ctco_inputs_check_unused(cotocoa_context *ctx)
{
    for(int i=0;ctx->rank==0 && i<ctx->plan.connection_count;++i) {
        const ctco_connection *c=&ctx->plan.connections[i];
        if(c->kind!=CTCO_INPUT || c->producer!=ctx->program || ctx->routes[i].sequence) continue;
        fprintf(stderr,"cotocoa: warning: connection %s: program %s has never asked for '%s'\n",c->name,ctx->plan.programs[ctx->program].name,c->source_port);
        fflush(stderr);
    }
}
void ctco_inputs_finish(cotocoa_context *ctx)
{
    for(int i=0;i<ctx->plan.connection_count;++i) if(ctx->routes[i].input) ctco_wait_request(&ctx->routes[i].input->request,"the definition of an input");
}
void ctco_inputs_free(cotocoa_context *ctx)
{
    for(ctco_early *e=ctx->early;e;) { ctco_early *next=e->next; free(e->data); free(e); e=next; }
    free(ctx->input_ports);
    for(int i=0;i<ctx->plan.connection_count;++i) {
        ctco_route *r=&ctx->routes[i];
        if(r->input) free(r->input->definition);
        free(r->input); free(r->question);
    }
}

/* ---- the program that gives the values -------------------------------------------- */

void ctco_receive_question(cotocoa_context *ctx,const ctco_notice *n,cotocoa_message *message)
{
    ctco_route *r=&ctx->routes[n->connection]; const ctco_connection *c=&ctx->plan.connections[n->connection];
    if(!r->question) {
        int bytes=0;
        if(ctx->rank==0) {
            int from=ctx->plan.programs[c->producer].first+n->source_rank,there=0; MPI_Status status; double started=MPI_Wtime();
            while(MPI_Iprobe(from,TAG_PAYLOAD+n->connection,ctx->data_comm,&there,&status),!there) ctco_guard("the definition of an input",started);
            MPI_Get_count(&status,MPI_BYTE,&bytes);
            if(!(r->question=malloc((size_t)bytes))) ctco_fatal(ctx,"cannot allocate the definition of %s",c->name);
            MPI_Recv(r->question,bytes,MPI_BYTE,from,TAG_PAYLOAD+n->connection,ctx->data_comm,MPI_STATUS_IGNORE);
        }
        if(ctx->listeners>1) {
            MPI_Bcast(&bytes,1,MPI_INT,0,ctx->comm);
            if(ctx->rank && !(r->question=malloc((size_t)bytes))) ctco_fatal(ctx,"cannot allocate the definition of %s",c->name);
            MPI_Bcast(r->question,bytes,MPI_BYTE,0,ctx->comm);
        }
    }
    if(!(message->question=malloc((size_t)r->question->bytes))) ctco_fatal(ctx,"cannot allocate a question for %s",c->name);
    memcpy(message->question,r->question,(size_t)r->question->bytes);
    message->question->done=(ctco_done){.connection=n->connection,.slot=n->slot,.sequence=n->sequence};
    const ctco_wanted *w=&r->question->wanted; cotocoa_metadata *m=&message->metadata;
    for(int d=0;d<3;++d) if(w->axes[d][0]) memcpy(m->axes[d],w->axes[d],64);
    if(w->units[0]) memcpy(m->units,w->units,64);
    if(w->time_unit[0]) memcpy(m->time_unit,w->time_unit,64);
}
const cotocoa_question *cotocoa_message_question(const cotocoa_message *m,size_t *bytes)
{
    if(bytes) *bytes=m && m->question ? (size_t)m->question->bytes : 0;
    return m ? m->question : NULL;
}
static void drop_replies(cotocoa_context *ctx)
{
    for(ctco_reply **link=&ctx->replies;*link;) {
        ctco_reply *p=*link; int done; MPI_Testall(p->count,p->requests,&done,MPI_STATUSES_IGNORE);
        if(!done) { link=&p->next; continue; }
        *link=p->next; free(p->requests); free(p->data); free(p);
    }
}
void ctco_replies_finish(cotocoa_context *ctx)
{ for(double started=MPI_Wtime();drop_replies(ctx),ctx->replies;) ctco_guard("the end of an answer",started); }
int cotocoa_reply(cotocoa_message *m,const cotocoa_array_view *a,cotocoa_error *error)
{
    if(!m || !m->context || !m->question) return ctco_fail(error,COTOCOA_STATE,"reply answers a message that asks for a value, before complete");
    return cotocoa_answer(m->context,m->question,a,error);
}
int cotocoa_answer(cotocoa_context *ctx,const cotocoa_question *q,const cotocoa_array_view *a,cotocoa_error *error)
{
    if(!ctx || ctx->role!=CTCO_CONSUMER || !q) return ctco_fail(error,COTOCOA_STATE,"answer requires the Context of the program that was asked, and a question");
    const ctco_connection *c=&ctx->plan.connections[q->done.connection]; const ctco_wanted *w=&q->wanted; int same;
    int rc=ctco_check_view(c->target_port,a,1,error); if(rc) return rc;
    same=a->ndim==w->ndim; for(int d=0;d<w->ndim;++d) same=same && a->shape[d]==w->shape[d];
    if(!same) {
        char wanted[80]="",got[80]=""; write_shape(wanted,sizeof(wanted),w->shape,w->ndim); write_shape(got,sizeof(got),a->shape,a->ndim);
        return ctco_fail(error,COTOCOA_INVALID,"reply %s: an array of (%s) is wanted, not of (%s)",c->target_port,wanted,got);
    }
    if(a->dtype!=w->dtype && a->dtype!=COTOCOA_FLOAT64 && w->dtype!=COTOCOA_FLOAT64) return ctco_fail(error,COTOCOA_INVALID,"reply %s: needs a float32 or float64 array",c->target_port);
    cotocoa_message *m=ctx->active;
    if(m && m->question && m->question->done.connection==q->done.connection && m->question->done.sequence==q->done.sequence) {
        if(m->replied) return ctco_fail(error,COTOCOA_STATE,"reply %s: step %lld was answered before",c->target_port,(long long)m->metadata.step);
        m->replied=1;
    }
    if(!ctx->alone && ctx->rank) return COTOCOA_OK;
    drop_replies(ctx);
    const ctco_program *to=&ctx->plan.programs[c->producer]; int ranks=w->parts ? to->ranks : 1; size_t unit=ctco_itemsize(w->dtype),total=0;
    const int64_t whole[6]={0,0,0,w->shape[0],w->shape[1],w->shape[2]};
    for(int i=0;i<ranks;++i) { const int64_t *b=w->parts ? q->boxes[i] : whole; total+=2*sizeof(ctco_done)+(size_t)(b[3]*b[4]*b[5])*unit; }
    ctco_reply *p=calloc(1,sizeof(*p));
    if(!p || !(p->data=malloc(total)) || !(p->requests=malloc((size_t)ranks*sizeof(MPI_Request)))) ctco_fatal(ctx,"cannot allocate %zu bytes for %s",total,c->name);
    char *at=p->data;
    for(int i=0;i<ranks;++i) {
        const int64_t *b=w->parts ? q->boxes[i] : whole; int64_t n=b[3]*b[4]*b[5],strides[3]={0,0,0},into[3]={1,b[3],b[3]*b[4]};
        if(!n && i) continue;           /* rank 0 always hears that the question is answered */
        memcpy(at,&q->done,sizeof(q->done));
        const char *from=a->data;
        for(int d=0;d<w->ndim;++d) { strides[d]=a->strides[d]; from+=b[d]*a->strides[d]; }
        if(n) ctco_copy_box(at+sizeof(q->done),w->dtype,from,a->dtype,&b[3],strides,into);
        size_t bytes=sizeof(q->done)+(size_t)n*unit;
        MPI_Isend(at,(int)bytes,MPI_BYTE,to->first+i,TAG_DONE,ctx->data_comm,&p->requests[p->count++]);
        at+=(bytes+sizeof(q->done)-1)/sizeof(q->done)*sizeof(q->done);
    }
    p->next=ctx->replies; ctx->replies=p;
    return COTOCOA_OK;
}
#endif
