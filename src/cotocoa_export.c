/* Data export: the ranks of a program publish what they own, and every connection
 * takes the part it was configured for.
 *
 * Each rank packs only its own share and sends it straight to the consumer (on the same
 * node it leaves it in shared memory), which puts the shares together; nothing is
 * gathered inside the program. Rank 0 also
 * sends the notice of the frame and keeps count of how many the consumer still has.
 * The ranks agree on a frame without waiting for each other where that is possible:
 * whether a `latest` connection has room is decided one step ahead, and the value of
 * a trigger is reduced while the program goes on. */
#include "cotocoa_export_internal.h"
#ifndef COTOCOA_WITHOUT_MPI

static int on_schedule(const ctco_extract *x,int64_t step)
{ return step>=x->start && step<=x->stop && (step-x->start)%x->every==0; }

/* Whether the consumer reads this rank's slots in place. */
static int shares_memory(const cotocoa_context *ctx,const export *e)
{ return ctx->routes[e->connection].fd>=0 && ctx->near[ctx->plan.connections[e->connection].consumer][0]; }
static void send_frame(cotocoa_context *ctx,export *e,const port *q)
{
    ctx->current_connection=e->connection; ctx->current_step=e->options.step; ctco_status(ctx,"publish",NULL,0);
    ctco_route *r=&ctx->routes[e->connection]; ctco_slot *s=&r->slots[e->slot];
    if(++r->sequence==1 && ctx->rank==0)
        MPI_Isend(e->definition,e->definition_words,MPI_INT64_T,ctco_consumer_rank(ctx,e->connection),TAG_PAYLOAD+e->connection,ctx->data_comm,&e->definition_request);
    if(e->contributes) {
        int64_t n=q->form==COTOCOA_ROWS ? e->row_elements : e->part_elements;
        if(shares_memory(ctx,e)) { ctco_mark_of(s->buffer)->bytes=n*(int64_t)ctco_itemsize(e->wire); ctco_mark_written(s->buffer,r->sequence); }
        else MPI_Isend(s->buffer,(int)n,ctco_mpi_type(e->wire),ctco_consumer_rank(ctx,e->connection),TAG_PAYLOAD+e->connection,ctx->data_comm,&s->requests[0]);
    }
    if(ctx->rank!=0) return;
    ctco_notice *n=&s->notice; memset(n,0,sizeof(*n));
    n->form=q->form; n->dtype=e->dtype; n->ndim=e->out_ndim; n->elements=e->out_elements;
    n->sequence=r->sequence; n->step=e->options.step; n->has_time=!!e->options.has_time; n->time=e->options.time;
    for(int d=0;d<3;++d) n->shape[d]=n->global_shape[d]=e->out_shape[d];
    ctco_send_notice(ctx,e->connection,s,ctco_consumer_rank(ctx,e->connection));
}
/* The quantities of the trigger are known. A NaN in any of them meets every condition, so that a run that goes wrong
 * does not go unnoticed. */
static int condition_holds(const export *e,const ctco_condition *c)
{
    double v[COTOCOA_MAX_QUANTITIES]; int holds[COTOCOA_MAX_COMPARISONS],top=0;
    for(int k=0;k<e->watch_count;++k) {
        const watch *w=&e->watches[k]; v[k]=c->quantities[k].reduce==CTCO_MEAN ? w->global[0]/w->points : w->global[0];
        if(w->global[1]!=0 || is_nan(v[k])) return 1;
    }
    for(int k=0;k<c->term_count;++k) {
        const ctco_term *t=&c->terms[k];
        switch(t->op) {
        case CTCO_NOT: holds[top-1]=!holds[top-1]; break;
        case CTCO_AND: --top; holds[top-1]=holds[top-1] && holds[top]; break;
        case CTCO_OR: --top; holds[top-1]=holds[top-1] || holds[top]; break;
        case CTCO_EQUAL: holds[top++]=v[t->subject]==t->value; break;
        case CTCO_DIFFERENT: holds[top++]=v[t->subject]!=t->value; break;
        case CTCO_NOT_ABOVE: holds[top++]=v[t->subject]<=t->value; break;
        case CTCO_NOT_BELOW: holds[top++]=v[t->subject]>=t->value; break;
        case CTCO_BELOW: holds[top++]=v[t->subject]<t->value; break;
        default: holds[top++]=v[t->subject]>t->value;
        }
    }
    return holds[0];
}
/* Send the packed frame or forget it. */
static void decide(cotocoa_context *ctx,export *e)
{
    e->undecided=0; --ctx->exports->undecided;
    if(condition_holds(e,connection_of(ctx,e)->extract.trigger)) send_frame(ctx,e,&ctx->exports->ports[e->port]);
    else { ctx->routes[e->connection].next_slot=e->slot; e->spare=1; }      /* the slot was not used */
}
void ctco_exports_progress(cotocoa_context *ctx)
{
    struct ctco_exports *x=ctx ? ctx->exports : NULL;
    if(!x || !x->undecided) return;
    int connection=ctx->current_connection; int64_t step=ctx->current_step;     /* of the caller, for its messages */
    for(int i=0;i<x->count && x->undecided;++i) if(x->list[i].undecided) {
        int done; MPI_Testall(x->list[i].watch_count,x->list[i].trigger_requests,&done,MPI_STATUSES_IGNORE);
        if(done) decide(ctx,&x->list[i]);
    }
    ctx->current_connection=connection; ctx->current_step=step;
}
static void finish_trigger(cotocoa_context *ctx,export *e)
{
    ctco_exports_progress(ctx);
    if(!e->undecided) return;
    double started=MPI_Wtime();
    do { ctco_guard("trigger",started); ctco_exports_progress(ctx); } while(e->undecided);
    ctco_waited(started);
}
void ctco_exports_settle(cotocoa_context *ctx)
{
    struct ctco_exports *x=ctx->exports;
    for(int i=0;x && i<x->count && x->undecided;++i) finish_trigger(ctx,&x->list[i]);
}
void ctco_start_trigger(cotocoa_context *ctx,export *e)
{
    if(!e->packed) return;
    for(int k=0;k<e->watch_count;++k) if(!e->watches[k].evaluated) return;
    for(int k=0;k<e->watch_count;++k) {
        watch *w=&e->watches[k]; int op=combined(connection_of(ctx,e)->extract.trigger->quantities[k].reduce),bad=is_nan(w->local[0]);
        /* MPI does not say what the maximum of a NaN and a number is, so that travels beside the value. */
        if(bad) w->local[0]=neutral(op);
        w->local[1]=bad ? (op==CTCO_MIN ? -1 : 1) : 0;
        MPI_Iallreduce(w->local,w->global,2,MPI_DOUBLE,op==CTCO_MIN ? MPI_MIN : (op==CTCO_MAX ? MPI_MAX : MPI_SUM),ctx->agree_comm,&e->trigger_requests[k]);
    }
    e->undecided=1; ++ctx->exports->undecided;
}
/* Rank 0 knows whether the consumer has given back the next slot of a `latest`
 * connection. It tells the others one step ahead, so that nobody has to wait. While a
 * trigger is open, that is the slot after the one of its frame; if it turns out not to
 * be met, every rank knows that the frame has left its own slot (`spare`). */
static void start_decision(cotocoa_context *ctx,export *e,int64_t step)
{
    if(e->deciding) ctco_wait_request(&e->decision_request,"room for a frame");
    if(ctx->rank==0) {
        ctco_route *r=&ctx->routes[e->connection];
        e->decision=ctco_slot_free(ctx,&r->slots[r->next_slot]);
    }
    MPI_Ibcast(&e->decision,1,MPI_INT,0,ctx->agree_comm,&e->decision_request);
    e->deciding=1; e->decision_step=step;
}
static void look_ahead(cotocoa_context *ctx,export *e,int64_t step)
{
    ctco_connection *c=connection_of(ctx,e);
    if(c->delivery==CTCO_LATEST && step<INT64_MAX && on_schedule(&c->extract,step+1)) start_decision(ctx,e,step+1);
}
/* Whether this connection takes a frame at this step; the same on every rank. */
int ctco_activate(cotocoa_context *ctx,export *e,int64_t step)
{
    if(e->have_step && e->step==step) return e->active;
    ctco_connection *c=connection_of(ctx,e);
    e->have_step=1; e->step=step; e->active=e->packed=0;
    for(int k=0;k<e->watch_count;++k) e->watches[k].evaluated=0;
    if(!on_schedule(&c->extract,step)) { look_ahead(ctx,e,step); return 0; }
    finish_trigger(ctx,e);
    if(c->delivery==CTCO_LATEST) {
        if(!e->deciding || e->decision_step!=step) start_decision(ctx,e,step);
        ctco_wait_request(&e->decision_request,"room for a frame"); e->deciding=0;
        if(!e->decision && !e->spare) { ++ctx->dropped; look_ahead(ctx,e,step); return 0; }
    }
    e->spare=0;
    return e->active=1;
}
/* Wait until this rank's share in the slot is gone. The others may need frames from this
 * rank before that, whose triggers it does not know yet. */
static void wait_share(cotocoa_context *ctx,export *e,ctco_slot *s)
{
    double started=MPI_Wtime();
    for(int gone=0,waited=0;;waited=1) {
        MPI_Test(&s->requests[0],&gone,MPI_STATUS_IGNORE);
        if(gone && (!shares_memory(ctx,e) || !s->buffer || ctco_mark_gone(s->buffer))) { if(waited) ctco_waited(started); return; }
        int there; MPI_Iprobe(MPI_ANY_SOURCE,TAG_DONE,ctx->data_comm,&there,MPI_STATUS_IGNORE);     /* lets MPI work */
        ctco_exports_progress(ctx); ctco_guard("payload",started);
    }
}
/* The slot for this frame. Rank 0 waits until the consumer has completed the frame
 * that used it last, the others only until their own share of it has left. */
ctco_slot *ctco_frame_slot(cotocoa_context *ctx,export *e)
{
    ctx->current_connection=e->connection; ctx->current_step=e->step;
    ctco_route *r=&ctx->routes[e->connection]; ctco_slot *s;
    if(ctx->rank==0) { e->slot=ctco_next_slot(ctx,e->connection); s=&r->slots[e->slot]; }
    else {
        e->slot=r->next_slot; s=&r->slots[e->slot]; r->next_slot=(e->slot+1)%connection_of(ctx,e)->slots;
        wait_share(ctx,e,s);
    }
    return s;
}
void ctco_frame_done(cotocoa_context *ctx,export *e,const cotocoa_send_options *o)
{
    e->options=*o; e->packed=1;
    if(connection_of(ctx,e)->extract.trigger) ctco_start_trigger(ctx,e);
    else send_frame(ctx,e,&ctx->exports->ports[e->port]);
    look_ahead(ctx,e,e->step);
}
int ctco_ready(cotocoa_context *ctx,const char *name,int *number,cotocoa_error *error)
{
    if(!ctx || ctx->role!=CTCO_PRODUCER || !name) return ctco_fail(error,COTOCOA_STATE,"publish requires the Context of a sending program and a port");
    struct ctco_exports *x=ctco_exports_of(ctx);
    int rc=ctco_check_ports(ctx,x,error); if(rc) return rc;
    if((*number=ctco_find_port(x,name))<0) return ctco_fail(error,COTOCOA_INVALID,"port %s is not defined",name);
    return COTOCOA_OK;
}
int cotocoa_wants(cotocoa_context *ctx,const char *name,int64_t step,int *wanted,cotocoa_error *error)
{
    int number; if(!wanted) return ctco_fail(error,COTOCOA_INVALID,"wants requires an output");
    *wanted=0;
    int rc=ctco_ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports;
    if(!x->ports[number].used) return COTOCOA_OK;
    ctco_exports_progress(ctx);
    for(int i=0;i<x->count;++i)
        if(x->list[i].port==number || watches_port(&x->list[i],number)) *wanted|=ctco_activate(ctx,&x->list[i],step);
    return COTOCOA_OK;
}
int cotocoa_needed(cotocoa_context *ctx,const char *name,int64_t offset[3],int64_t count[3],cotocoa_error *error)
{
    int number,rc=ctco_ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports; int64_t low[3]={INT64_MAX,INT64_MAX,INT64_MAX},high[3]={-1,-1,-1};
    for(int i=0;i<x->count;++i) {
        const export *e=&x->list[i];
        if(!e->active) continue;
        for(int d=0;d<3;++d) {
            if(e->port==number && e->contributes) {
                if(e->needed_low[d]<low[d]) low[d]=e->needed_low[d];
                if(e->needed_high[d]>high[d]) high[d]=e->needed_high[d];
            }
            for(int k=0;k<e->watch_count;++k) {
                const watch *w=&e->watches[k]; if(w->port!=number || !w->mine.count[0]) continue;
                int64_t a=w->chosen.low[d]+w->mine.first[d]*w->chosen.stride[d],b=a+(w->mine.count[d]-1)*w->chosen.stride[d];
                if(a<low[d]) low[d]=a;
                if(b>high[d]) high[d]=b;
            }
        }
    }
    for(int d=0;d<3;++d) { offset[d]=high[0]<0 ? 0 : low[d]; count[d]=high[0]<0 ? 0 : high[d]-low[d]+1; }
    return COTOCOA_OK;
}
void ctco_exports_finish(cotocoa_context *ctx)
{
    struct ctco_exports *x=ctx->exports; if(!x) return;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i]; ctco_route *r=&ctx->routes[e->connection];
        finish_trigger(ctx,e);
        if(e->deciding) ctco_wait_request(&e->decision_request,"room for a frame");
        ctco_wait_request(&e->definition_request,"definition");
        if(ctx->rank!=0) for(int s=0;s<ctx->plan.connections[e->connection].slots;++s) wait_share(ctx,e,&r->slots[s]);
    }
}
#endif
