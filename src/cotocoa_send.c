/* A producer: arrays go into the slots of their connections, and from there to the consumer. */
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A ticket names the slots its array was put into. */
typedef struct { int route,slot; uint64_t serial; } ticket_entry;
struct cotocoa_ticket {
    cotocoa_context *context;
    cotocoa_ticket *next;
    ticket_entry *entries;
    int entry_count,completed;
    unsigned int references;
};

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
        int groups=ctco_groups_of(&ctx->plan.programs[c->consumer]),spare=-1;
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
void ctco_release_slot(ctco_route *r,ctco_slot *s)
{
    if(r->fd>=0) ctco_shared_unmap(s->buffer,s->capacity); else free(s->buffer);
    s->buffer=NULL; s->capacity=0;
}
int ctco_reserve(cotocoa_context *ctx,int index,int slot,size_t bytes)
{
    ctco_route *r=&ctx->routes[index]; ctco_slot *s=&r->slots[slot];
    if(s->capacity>=bytes && s->buffer) return 1;
    ctco_release_slot(r,s);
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
/* The context closes; a ticket may live on. */
void ctco_tickets_end(cotocoa_context *ctx)
{
    for(cotocoa_ticket *t=ctx->tickets;t;) { cotocoa_ticket *next=t->next; t->completed=1; t->context=NULL; t->next=NULL; t=next; }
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
#endif
