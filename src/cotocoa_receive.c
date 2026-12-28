/* A consumer: one message at a time, and the answer that lets the producer go on. */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void ctco_drop_views(cotocoa_context *ctx,int index)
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
        for(int k=0;k<ctx->plan.connection_count;++k) ctco_drop_views(ctx,k);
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
    *out=ctco_make_view(m->data,m->metadata.dtype,m->metadata.ndim,m->metadata.shape,COTOCOA_ORDER_F); return COTOCOA_OK;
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
#endif
