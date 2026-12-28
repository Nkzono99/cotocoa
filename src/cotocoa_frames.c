/* Data export, on the side of the consumer: rank 0 puts the shares of a frame together as they come. */
#include "cotocoa_export_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <limits.h>
#include <stdlib.h>

struct ctco_origin {
    int references;
    int64_t *words;
    MPI_Datatype *types;    /* where the share of each rank goes in the frame */
    MPI_Request *requests;
    double *shares;         /* of a combined frame, one after the other */
};
void ctco_origin_release(ctco_origin *o)
{
    if(!o || --o->references) return;
    free(o->words); free(o->shares); free(o->requests); free(o->types); free(o);
}
/* What rank 0 needs to put the shares together. */
static void prepare_parts(cotocoa_context *ctx,ctco_origin *o)
{
    int parts=(int)o->words[D_PARTS]; const int64_t *w=o->words; int64_t total=0;
    if(w[D_FORM]!=COTOCOA_GRID) return;
    o->requests=malloc((size_t)(parts ? parts : 1)*sizeof(MPI_Request));
    for(int p=0;p<parts;++p) { const int64_t *q=&w[D_HEAD+p*PART_WORDS]; if(q[8]<0) total+=q[4]*q[5]*q[6]; }
    if(w[D_COMBINE]) o->shares=malloc((size_t)(total ? total : 1)*sizeof(double));
    else {
        o->types=malloc((size_t)(parts ? parts : 1)*sizeof(MPI_Datatype));
        for(int p=0;o->types && p<parts;++p) {
            const int64_t *q=&w[D_HEAD+p*PART_WORDS]; int whole[3],part[3],offset[3];
            for(int d=0;d<3;++d) { whole[d]=(int)w[D_SHAPE+d]; part[d]=(int)q[4+d]; offset[d]=(int)q[1+d]; }
            MPI_Type_create_subarray(3,whole,part,offset,MPI_ORDER_FORTRAN,ctco_mpi_type((int)w[D_WIRE]),&o->types[p]);
            MPI_Type_commit(&o->types[p]);
        }
    }
    if(!o->requests || (!o->shares && !o->types)) ctco_fatal(ctx,"cannot allocate the parts of a frame");
}
static ctco_origin *new_origin(cotocoa_context *ctx,int words)
{
    ctco_origin *o=calloc(1,sizeof(*o));
    if(!o || !(o->words=malloc((size_t)words*sizeof(int64_t)))) ctco_fatal(ctx,"cannot allocate a definition");
    o->references=1; return o;
}
/* On rank 0: the definition, which comes before the shares of the first frame. */
static int definition_arrived(cotocoa_context *ctx,int connection)
{
    ctco_route *r=&ctx->routes[connection]; int there,words; MPI_Message pending; MPI_Status status;
    if(r->origin) return 1;
    MPI_Improbe(ctx->plan.programs[ctx->plan.connections[connection].producer].first,TAG_PAYLOAD+connection,ctx->data_comm,&there,&pending,&status);
    if(!there) return 0;
    MPI_Get_count(&status,MPI_INT64_T,&words); r->origin=new_origin(ctx,words);
    MPI_Mrecv(r->origin->words,words,MPI_INT64_T,&pending,MPI_STATUS_IGNORE);
    prepare_parts(ctx,r->origin); return 1;
}
/* From rank 0 to the other ranks, with the first frame that is delivered. */
static void share_definition(cotocoa_context *ctx,ctco_route *r)
{
    if(!r->described && ctx->listeners>1) {
        int words=0; if(ctx->rank==0) words=(int)(D_HEAD+r->origin->words[D_PARTS]*PART_WORDS+r->origin->words[D_POINTS]*3+r->origin->words[D_COLUMN_COUNT]*8);
        MPI_Bcast(&words,1,MPI_INT,0,ctx->comm);
        if(ctx->rank) r->origin=new_origin(ctx,words);
        MPI_Bcast(r->origin->words,words,MPI_INT64_T,0,ctx->comm);
    }
    r->described=1;
}
/* A rank that only looks at shared memory must still let MPI work: others may wait for its messages. */
static void progress_mpi(cotocoa_context *ctx)
{ int there; MPI_Iprobe(MPI_ANY_SOURCE,TAG_NOTICE,ctx->data_comm,&there,MPI_STATUS_IGNORE); }
static void store(void *to,int dtype,const double *from,int64_t n)
{
    if(dtype==COTOCOA_FLOAT64) memcpy(to,from,(size_t)n*8);
    else if(dtype==COTOCOA_FLOAT32) for(int64_t i=0;i<n;++i) ((float *)to)[i]=(float)from[i];
    else for(int64_t i=0;i<n;++i) ((int32_t *)to)[i]=(int32_t)lround(from[i]);
}
/* The share of a rank in the slot of this frame, or NULL if it is not there or already taken. */
static char *shared_share(cotocoa_context *ctx,const ctco_notice *n,const int64_t *part,size_t bytes)
{
    char *data=ctco_view(ctx,n->connection,(int)part[0],n->slot,(int)part[7],(int)part[8],bytes);
    return ctco_mark_ready(data,n->sequence) ? data : NULL;
}
/* Take what has come of a frame; 1 when that is all of it. The shares go to their places in the order in which they
 * come, those of a combined frame are added in the order of the ranks: a sum must not depend on their timing. */
static int grid_arrived(cotocoa_context *ctx,ctco_arrival *a,ctco_origin *o,int *news)
{
    const ctco_notice *n=&a->notice; const int64_t *w=o->words; int parts=(int)w[D_PARTS],done; size_t unit=ctco_itemsize((int)w[D_WIRE]);
    if(!a->begun) {
        int first=ctx->plan.programs[ctx->plan.connections[n->connection].producer].first; double *share=o->shares;
        if(!(a->data=malloc((size_t)n->elements*ctco_itemsize(n->dtype)))) ctco_fatal(ctx,"cannot allocate a frame of %s",ctx->plan.connections[n->connection].name);
        for(int p=0;p<parts;++p) {
            const int64_t *q=&w[D_HEAD+p*PART_WORDS]; int from=first+(int)q[0]; int64_t count=q[4]*q[5]*q[6];
            if(q[8]>=0) { o->requests[p]=MPI_REQUEST_NULL; ++a->missing; }
            else if(o->types) MPI_Irecv(a->data,1,o->types[p],from,TAG_PAYLOAD+n->connection,ctx->data_comm,&o->requests[p]);
            else { MPI_Irecv(share,(int)count,MPI_DOUBLE,from,TAG_PAYLOAD+n->connection,ctx->data_comm,&o->requests[p]); share+=count; }
        }
        a->begun=1;
    }
    if(a->missing) {
        int waiting=0,messages=a->missing<parts;
        for(int p=0;p<parts;++p) {
            const int64_t *q=&w[D_HEAD+p*PART_WORDS]; if(q[8]<0) continue;
            char *from=shared_share(ctx,n,q,(size_t)(q[4]*q[5]*q[6])*unit);
            if(!o->types) { if(from) continue; waiting=1; break; }
            if(!from) continue;
            ctco_place(a->data,&w[D_SHAPE],&q[1],&q[4],from,unit); ctco_mark_taken(from,n->sequence); --a->missing; *news=1;
            if(messages) progress_mpi(ctx);
        }
        if(!o->types && !waiting) a->missing=0;
    }
    MPI_Testall(parts,o->requests,&done,MPI_STATUSES_IGNORE);
    if(!done || a->missing) return 0;
    if(o->types) return 1;
    int op=(int)w[D_COMBINE]; double *sum=malloc((size_t)n->elements*sizeof(double)); const double *share=o->shares;
    if(!sum) ctco_fatal(ctx,"cannot allocate a frame");
    for(int64_t i=0;i<n->elements;++i) sum[i]=neutral(op);
    for(int p=0;p<parts;++p) {
        const int64_t *q=&w[D_HEAD+p*PART_WORDS]; int64_t count=q[4]*q[5]*q[6];
        char *own=q[8]>=0 ? shared_share(ctx,n,q,(size_t)count*8) : NULL; const double *from=own ? (const double *)own : share;
        for(int64_t k=0;k<q[6];++k) for(int64_t j=0;j<q[5];++j,from+=q[4])
            ctco_fold_line(sum+((k+q[3])*w[D_SHAPE+1]+j+q[2])*w[D_SHAPE]+q[1],1,op,(const char *)from,COTOCOA_FLOAT64,8,q[4]);
        if(own) ctco_mark_taken(own,n->sequence); else share+=count;
    }
    if(w[D_REDUCE]==CTCO_MEAN) for(int64_t i=0;i<n->elements;++i) sum[i]/=(double)w[D_REDUCED_POINTS];
    store(a->data,(int)w[D_DTYPE],sum,n->elements); free(sum); return 1;
}
static int rows_arrived(cotocoa_context *ctx,ctco_arrival *a,const ctco_origin *o,int *news)
{
    const ctco_notice *n=&a->notice; const int64_t *w=o->words; const char *name=ctx->plan.connections[n->connection].name;
    const ctco_program *from=&ctx->plan.programs[ctx->plan.connections[n->connection].producer]; int ranks=from->ranks,wire=(int)w[D_WIRE];
    int64_t columns=w[D_COLUMN_COUNT],id=w[D_ID],width=(int64_t)row_width(columns,id,wire),rows=0; size_t unit=ctco_itemsize(wire),messages=0;
    if(!a->begun) {
        a->counts=malloc((size_t)ranks*sizeof(int)); a->pending=malloc((size_t)ranks*sizeof(MPI_Message)); a->missing=ranks; a->begun=1;
        if(!a->counts || !a->pending) ctco_fatal(ctx,"cannot allocate a frame of rows");
        for(int r=0;r<ranks;++r) a->counts[r]=-1;
    }
    for(int r=0;r<ranks && a->missing;++r) if(a->counts[r]<0) {
        const int64_t *q=&w[D_HEAD+r*PART_WORDS]; int there=0; MPI_Status status; char *own;
        if(q[8]<0) {
            MPI_Improbe(from->first+r,TAG_PAYLOAD+n->connection,ctx->data_comm,&there,&a->pending[r],&status);
            if(there) MPI_Get_count(&status,ctco_mpi_type(wire),&a->counts[r]);
        } else if((own=shared_share(ctx,n,q,0))) { a->counts[r]=(int)(ctco_mark_of(own)->bytes/(int64_t)unit); there=1; }
        if(there) { --a->missing; *news=1; }
    }
    if(a->missing) return 0;
    for(int r=0;r<ranks;++r) { rows+=a->counts[r]/width; if(w[D_HEAD+r*PART_WORDS+8]<0) messages+=(size_t)a->counts[r]*unit; }
    if(rows>INT_MAX/width) ctco_fatal(ctx,"%s: a frame has %lld rows, too many; use sample or a selection",name,(long long)rows);
    a->rows=rows; a->data=malloc((size_t)(rows ? rows*columns : 1)*unit);
    if(id>=0) a->ids=malloc((size_t)(rows ? rows : 1)*8);
    char *parts=malloc(messages ? messages : 1),*part=parts; MPI_Request *requests=malloc((size_t)ranks*sizeof(MPI_Request));
    if(!a->data || !parts || !requests || (id>=0 && !a->ids)) ctco_fatal(ctx,"cannot allocate %lld rows",(long long)rows);
    for(int r=0;r<ranks;++r) if(w[D_HEAD+r*PART_WORDS+8]<0) {
        MPI_Imrecv(part,a->counts[r],ctco_mpi_type(wire),&a->pending[r],&requests[r]); part+=(size_t)a->counts[r]*unit;
    }
    int64_t at=0; part=parts;
    for(int r=0;r<ranks;++r) {
        const int64_t *q=&w[D_HEAD+r*PART_WORDS]; char *own=NULL; int64_t count=a->counts[r]/width;
        if(q[8]>=0) own=shared_share(ctx,n,q,(size_t)a->counts[r]*unit);
        else ctco_wait_request(&requests[r],"rows");
        for(int64_t j=0;j<columns;++j) {
            const char *source=(own ? own : part)+column_at(j,id,wire,(size_t)count); char *to=(char *)a->data+(size_t)(j*rows+at)*unit;
            if(j!=id) { memcpy(to,source,(size_t)count*unit); continue; }
            int64_t *v=a->ids+at; memcpy(v,source,(size_t)count*8);
            if(wire==COTOCOA_FLOAT64) for(int64_t i=0;i<count;++i) ((double *)to)[i]=(double)v[i];
            else for(int64_t i=0;i<count;++i) ((float *)to)[i]=(float)v[i];
        }
        if(own) ctco_mark_taken(own,n->sequence); else part+=(size_t)a->counts[r]*unit;
        at+=count;
    }
    free(parts); free(requests); free(a->pending); free(a->counts); return 1;
}
void ctco_expect_frame(cotocoa_context *ctx,const ctco_notice *notice)
{
    if(ctx->arrival_count==ctx->arrival_capacity) {
        ctco_arrival *grown=realloc(ctx->arrivals,(size_t)(ctx->arrival_capacity=2*ctx->arrival_capacity+16)*sizeof(*grown));
        if(!grown) ctco_fatal(ctx,"cannot allocate the notices of frames");
        ctx->arrivals=grown;
    }
    ctx->arrivals[ctx->arrival_count++]=(ctco_arrival){.notice=*notice};
}
int ctco_next_frame(cotocoa_context *ctx,ctco_arrival *frame,int *news)
{
    int64_t pass=++ctx->pass;
    for(int i=0;i<ctx->arrival_count;++i) {
        ctco_arrival *a=&ctx->arrivals[i]; ctco_route *r=&ctx->routes[a->notice.connection];
        int from=ctx->plan.connections[a->notice.connection].producer,behind=ctx->passed[from]==pass; ctx->passed[from]=pass;
        /* One connection after the other. For rank 0 alone, and after a question that waits, everything from one
         * program comes in its order. */
        int held=behind && (ctx->alone || ctx->asked[from]==pass);
        if(ctx->plan.connections[a->notice.connection].kind==CTCO_INPUT) {      /* asked after what came before it */
            if(behind) { ctx->asked[from]=pass; continue; }
            a->here=1;
        }
        if(!a->here) {
            if(r->passed==pass) continue;
            if(definition_arrived(ctx,a->notice.connection))
                a->here=a->notice.form==COTOCOA_ROWS ? rows_arrived(ctx,a,r->origin,news) : grid_arrived(ctx,a,r->origin,news);
            if(!a->here) { r->passed=pass; continue; }
        }
        if(held) {
            /* The sender goes on already: the frame before may wait for a rank that waits for the sender. */
            if(!a->answered) { ctco_answer(ctx,&a->notice); a->answered=*news=1; }
            continue;
        }
        *frame=*a; memmove(a,a+1,(size_t)(--ctx->arrival_count-i)*sizeof(*a)); return 1;
    }
    return 0;
}
void ctco_deliver_frame(cotocoa_context *ctx,const ctco_notice *n,const ctco_arrival *frame,cotocoa_message *message)
{
    ctco_route *r=&ctx->routes[n->connection]; ctco_connection *c=&ctx->plan.connections[n->connection];
    share_definition(ctx,r);
    const int64_t *w=r->origin->words; cotocoa_metadata *m=&message->metadata;
    message->origin=r->origin; ++r->origin->references;
    m->source_rank=-1; m->column_count=(int)w[D_COLUMN_COUNT]; m->grid_ndim=(int)w[D_GRID_NDIM];
    for(int d=0;d<3;++d) {
        m->shape[d]=m->global_shape[d]=w[D_SHAPE+d]; m->offset[d]=0; m->grid_shape[d]=w[D_GRID_SHAPE+d];
        memcpy(m->axes[d],&w[D_AXES+8*d],64); memcpy(m->grid_axes[d],&w[D_GRID_AXES+8*d],64);
    }
    if(!c->units[0]) memcpy(m->units,((const char *)&w[D_UNITS])[0] ? (const char *)&w[D_UNITS] : "1\0",((const char *)&w[D_UNITS])[0] ? 64 : 2);
    if(!c->time_unit[0]) memcpy(m->time_unit,((const char *)&w[D_TIME_UNIT])[0] ? (const char *)&w[D_TIME_UNIT] : "1\0",((const char *)&w[D_TIME_UNIT])[0] ? 64 : 2);
    int64_t elements=n->elements,rows=0;
    if(ctx->rank==0) { message->data=frame->data; message->ids=frame->ids; rows=frame->rows; }
    if(n->form==COTOCOA_ROWS) {
        if(ctx->listeners>1) MPI_Bcast(&rows,1,MPI_INT64_T,0,ctx->comm);
        m->shape[0]=m->global_shape[0]=rows; elements=rows*w[D_COLUMN_COUNT];
    }
    if(ctx->listeners==1) return;
    int ids=n->form==COTOCOA_ROWS && w[D_ID]>=0;
    if(ctx->rank) {
        message->data=malloc((size_t)(elements ? elements : 1)*ctco_itemsize(m->dtype));
        if(ids) message->ids=malloc((size_t)(rows ? rows : 1)*8);
        if(!message->data || (ids && !message->ids)) ctco_fatal(ctx,"cannot allocate a frame of %s",c->name);
    }
    MPI_Bcast(message->data,(int)elements,ctco_mpi_type(m->dtype),0,ctx->comm);
    if(ids) MPI_Bcast(message->ids,(int)rows,MPI_INT64_T,0,ctx->comm);
}
int cotocoa_message_positions(const cotocoa_message *m,int axis,int64_t capacity,double *values,int64_t *count,cotocoa_error *error)
{
    if(!m || !count) return ctco_fail(error,COTOCOA_INVALID,"positions requires a message and an output");
    *count=0;
    if(m->question) return ctco_question_positions(m,axis,capacity,values,count,error);
    if(!m->origin || m->metadata.form!=COTOCOA_GRID) return COTOCOA_OK;
    const int64_t *w=m->origin->words;
    if(axis<0 || axis>=w[D_GRID_NDIM]) return ctco_fail(error,COTOCOA_INVALID,"positions: the grid has %d axes",(int)w[D_GRID_NDIM]);
    const double *points=(const double *)(w+D_HEAD+w[D_PARTS]*PART_WORDS);
    if(w[D_POINTS]) *count=w[D_POINTS]; else if(!w[D_REDUCED+axis]) *count=w[D_COUNT+axis];
    if(values && *count>capacity) return ctco_fail(error,COTOCOA_INVALID,"positions: room for %lld values, needed %lld",(long long)capacity,(long long)*count);
    for(int64_t i=0;values && i<*count;++i) values[i]=w[D_POINTS] ? points[3*i+axis] : (double)(w[D_LOW+axis]+i*w[D_STRIDE+axis]);
    return COTOCOA_OK;
}
const int64_t *cotocoa_message_ids(const cotocoa_message *m,int *column)
{
    if(column) *column=m && m->ids ? (int)m->origin->words[D_ID] : -1;
    return m ? m->ids : NULL;
}
const char *cotocoa_message_column(const cotocoa_message *m,int column)
{
    if(!m || !m->origin || column<0 || column>=m->metadata.column_count) return NULL;
    const int64_t *w=m->origin->words;
    return (const char *)(w+D_HEAD+w[D_PARTS]*PART_WORDS+3*w[D_POINTS]+8*column);
}
#endif
