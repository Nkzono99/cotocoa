/* Data export: a rank picks the rows of a table and packs them. */
#include "cotocoa_export_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <limits.h>
#include <stdlib.h>

int cotocoa_rows_needs(cotocoa_context *ctx,const char *name,int column,int *needed,cotocoa_error *error)
{
    int number,rc=ctco_ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports; const port *q=&x->ports[number];
    /* Without a connection, the columns were not kept. */
    if(!needed || q->form!=COTOCOA_ROWS || column<0 || (q->used && column>=q->column_count)) return ctco_fail(error,COTOCOA_INVALID,"rows_needs %s: needs a port of rows and one of its columns",name);
    *needed=0;
    for(int i=0;i<x->count;++i) {
        const export *e=&x->list[i]; if(e->port!=number || !e->active) continue;
        const ctco_extract *t=&connection_of(ctx,e)->extract;
        for(int k=0;k<e->column_count;++k) *needed|=e->columns[k]==column;
        for(int k=0;k<t->range_count;++k) *needed|=e->range_column[k]==column;
        for(int k=0;t->where && k<t->where->term_count;++k) *needed|=t->where->terms[k].op<CTCO_AND && t->where->terms[k].subject==column;
        *needed|=t->sample>1 && q->id_column==column;
    }
    return COTOCOA_OK;
}
int cotocoa_rows_begin(cotocoa_context *ctx,const char *name,int64_t step,const cotocoa_column *columns,int filters,const cotocoa_row_filter *filter,int lanes,cotocoa_error *error)
{
    int number,rc=ctco_ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports; port *q=&x->ports[number];
    if(q->form!=COTOCOA_ROWS || filters<0 || filters>COTOCOA_MAX_COLUMNS || lanes<1) return ctco_fail(error,COTOCOA_INVALID,"rows_begin %s: needs a port of rows and at least one lane",name);
    if(!q->used) return COTOCOA_OK;
    ctco_exports_progress(ctx); q->open=1; q->step=step;
    memcpy(q->now,columns,(size_t)q->column_count*sizeof(*columns));
    if(filters) memcpy(q->filters,filter,(size_t)filters*sizeof(*filter));
    q->filter_count=filters; q->lane_count=lanes;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i];
        if(e->port!=number || !ctco_activate(ctx,e,step)) continue;
        if(e->lane_count<lanes) {
            lane *grown=realloc(e->lanes,(size_t)lanes*sizeof(lane));
            if(!grown) return ctco_fail(error,COTOCOA_MEMORY,"rows_begin %s: cannot allocate lanes",name);
            memset(grown+e->lane_count,0,(size_t)(lanes-e->lane_count)*sizeof(lane)); e->lanes=grown; e->lane_count=lanes;
        }
        for(int l=0;l<e->lane_count;++l) e->lanes[l].used=0;
    }
    return COTOCOA_OK;
}
#define GATHER(type) for(int i=0;i<n;++i) out[i]=(double)*(const type *)(base+(int64_t)index[i]*c->stride)*c->scale
static void gather(const cotocoa_column *c,int64_t first,const int *index,int n,double *out)
{
    const char *base=(const char *)c->data+first*c->stride;
    if(c->dtype==COTOCOA_FLOAT64) GATHER(double);
    else if(c->dtype==COTOCOA_FLOAT32) GATHER(float);
    else if(c->dtype==COTOCOA_INT64) GATHER(int64_t);
    else GATHER(int32_t);
}
static void gather_ids(const cotocoa_column *c,int64_t first,const int *index,int n,int64_t *out)
{
    const char *base=(const char *)c->data+first*c->stride;
    if(c->dtype==COTOCOA_INT64) for(int i=0;i<n;++i) out[i]=*(const int64_t *)(base+(int64_t)index[i]*c->stride);
    else {
        double v[BLOCK]; cotocoa_column plain=*c; plain.scale=1; gather(&plain,first,index,n,v);
        for(int i=0;i<n;++i) out[i]=(int64_t)v[i];
    }
}
/* Sampling by the id itself would follow its pattern, such as one particle per cell. */
static uint64_t scatter(uint64_t v)
{
    v^=v>>30; v*=UINT64_C(0xbf58476d1ce4e5b9);
    v^=v>>27; v*=UINT64_C(0x94d049bb133111eb);
    return v^v>>31;
}
/* Whether a number divides others, without a division for each of them: exactly its multiples,
 * times the inverse of its odd part modulo 2^64 and rotated by its zero bits, stay below the limit. */
typedef struct { uint64_t inverse,limit; int zeros; } divisor;
static divisor divisor_of(uint64_t n)
{
    divisor d={.limit=UINT64_MAX/n};
    while(!(n&1)) { n>>=1; ++d.zeros; }
    d.inverse=n;
    for(int bits=3;bits<64;bits*=2) d.inverse*=2-n*d.inverse;
    return d;
}
static int divides(const divisor *d,uint64_t v) { v*=d->inverse; return (v>>d->zeros|v<<(-d->zeros&63))<=d->limit; }
static int keep_within(const cotocoa_column *c,double low,double high,int64_t first,int *index,int n)
{
    double v[BLOCK]; int kept=0;
    gather(c,first,index,n,v);
    for(int i=0;i<n;++i) { index[kept]=index[i]; kept+=v[i]>=low && v[i]<=high; }
    return kept;
}
/* Whole numbers above 2^53 are not all doubles. */
static int is_whole(const port *q,int column)
{ return column==q->id_column || (q->now[column].dtype==COTOCOA_INT64 && q->now[column].scale==1); }
static int keep_between(const cotocoa_column *c,int64_t low,int64_t high,int64_t first,int *index,int n)
{
    int64_t v[BLOCK]; int kept=0;
    gather_ids(c,first,index,n,v);
    for(int i=0;i<n;++i) { index[kept]=index[i]; kept+=v[i]>=low && v[i]<=high; }
    return kept;
}
#define COMPARE(sign) for(int i=0;i<n;++i) to[i]=v[i] sign a; break
static void compare(const double *v,int op,double a,unsigned char *to,int n)
{
    switch(op) {
    case CTCO_EQUAL: COMPARE(==);
    case CTCO_DIFFERENT: COMPARE(!=);
    case CTCO_NOT_ABOVE: COMPARE(<=);
    case CTCO_NOT_BELOW: COMPARE(>=);
    case CTCO_BELOW: COMPARE(<);
    case CTCO_ABOVE: COMPARE(>);
    }
}
/* A selection with and, or and not. Not inline: that slows down the scan without one. */
#ifdef __GNUC__
__attribute__((noinline))
#endif
static int keep_matching(const port *q,const ctco_condition *where,int64_t first,int *index,int n)
{
    unsigned char match[COTOCOA_MAX_COMPARISONS][BLOCK]; int top=0,kept=0,read=-1;
    double v[BLOCK]; int64_t id[BLOCK];     /* of the column `read`; the next comparison often needs it again */
    for(int k=0;k<where->term_count;++k) {
        const ctco_term *t=&where->terms[k];
        if(t->op==CTCO_NOT) { for(int i=0;i<n;++i) match[top-1][i]^=1; continue; }
        if(t->op==CTCO_AND) { --top; for(int i=0;i<n;++i) match[top-1][i]&=match[top][i]; continue; }
        if(t->op==CTCO_OR) { --top; for(int i=0;i<n;++i) match[top-1][i]|=match[top][i]; continue; }
        const cotocoa_column *c=&q->now[t->subject]; int whole=is_whole(q,t->subject); unsigned char *to=match[top++];
        if(read!=t->subject) { if(whole) gather_ids(c,first,index,n,id); else gather(c,first,index,n,v); }
        read=t->subject;
        if(!whole) { compare(v,t->op,t->value,to,n); continue; }
        int different=t->op==CTCO_DIFFERENT;
        for(int i=0;i<n;++i) to[i]=((id[i]>=t->first)&(id[i]<=t->last))^different;
    }
    for(int i=0;i<n;++i) { index[kept]=index[i]; kept+=match[0][i]; }
    return kept;
}
/* Room for another block; the capacity stays a multiple of it, so that every column is aligned. */
static int grow_lane(const export *e,lane *l)
{
    size_t capacity=l->capacity+(l->capacity/(2*BLOCK)+1)*BLOCK;
    char *grown=malloc(capacity*row_width(e->column_count,e->id_output,e->wire)*ctco_itemsize(e->wire));
    if(!grown) return 0;
    for(int j=0;j<e->column_count && l->used;++j)
        memcpy(grown+column_at(j,e->id_output,e->wire,capacity),l->values+column_at(j,e->id_output,e->wire,l->capacity),l->used*column_size(j,e->id_output,e->wire));
    free(l->values); l->values=grown; l->capacity=capacity; return 1;
}
int cotocoa_rows_scan(cotocoa_context *ctx,const char *name,int number,int64_t first,int64_t count,cotocoa_error *error)
{
    if(!ctx || !ctx->exports) return ctco_fail(error,COTOCOA_STATE,"rows_scan requires rows_begin");
    struct ctco_exports *x=ctx->exports; int at=ctco_find_port(x,name);
    if(at<0 || first<0 || count<0) return ctco_fail(error,COTOCOA_INVALID,"rows_scan %s: unknown port or invalid rows",name);
    port *q=&x->ports[at];
    if(number<0 || (q->used && number>=q->lane_count)) return ctco_fail(error,COTOCOA_INVALID,"rows_scan %s: lane %d does not exist",name,number);
    for(int k=0;k<x->count;++k) {
        export *e=&x->list[k]; if(e->port!=at || !e->active) continue;
        const ctco_extract *t=&connection_of(ctx,e)->extract; lane *l=&e->lanes[number]; const divisor sample=divisor_of((uint64_t)t->sample);
        for(int64_t start=first;start<first+count;start+=BLOCK) {
            int index[BLOCK],n=(int)(first+count-start<BLOCK ? first+count-start : BLOCK);
            for(int i=0;i<n;++i) index[i]=i;
            /* Sampling first: it usually leaves the least to read. */
            if(t->sample>1) {
                int kept=0;
                if(q->id_column<0) { for(int i=0;i<n;++i) if((start+i)%t->sample==0) index[kept++]=i; }
                else {
                    int64_t id[BLOCK]; gather_ids(&q->now[q->id_column],start,index,n,id);
                    for(int i=0;i<n;++i) { index[kept]=i; kept+=divides(&sample,scatter((uint64_t)id[i])); }
                }
                n=kept;
            }
            for(int f=0;f<q->filter_count && n;++f) n=keep_within(&q->filters[f].column,q->filters[f].low,q->filters[f].high,start,index,n);
            for(int r=0;r<t->range_count && n;++r) {
                const cotocoa_column *c=&q->now[e->range_column[r]]; const ctco_range *a=&t->ranges[r];
                if(is_whole(q,e->range_column[r])) n=keep_between(c,a->first,a->last,start,index,n);
                else n=keep_within(c,a->low,a->high,start,index,n);
            }
            if(t->where && n) n=keep_matching(q,t->where,start,index,n);
            if(!n) continue;
            if(l->used+(size_t)n>l->capacity && !grow_lane(e,l)) return ctco_fail(error,COTOCOA_MEMORY,"rows_scan %s: cannot allocate %zu rows",name,l->used+(size_t)n);
            for(int j=0;j<e->column_count;++j) {
                const cotocoa_column *c=&q->now[e->columns[j]];
                char *to=l->values+column_at(j,e->id_output,e->wire,l->capacity)+l->used*column_size(j,e->id_output,e->wire);
                if(j==e->id_output) gather_ids(c,start,index,n,(int64_t *)to);
                else if(e->wire==COTOCOA_FLOAT64) gather(c,start,index,n,(double *)to);
                else { double v[BLOCK]; gather(c,start,index,n,v); for(int i=0;i<n;++i) ((float *)to)[i]=(float)v[i]; }
            }
            l->used+=(size_t)n;
        }
    }
    return COTOCOA_OK;
}
int cotocoa_publish_rows(cotocoa_context *ctx,const char *name,const cotocoa_send_options *o,cotocoa_error *error)
{
    int number,rc=ctco_ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports;
    if(!x->ports[number].used) return COTOCOA_OK;
    port *q=&x->ports[number];
    if(q->form!=COTOCOA_ROWS || !o) return ctco_fail(error,COTOCOA_INVALID,"publish_rows %s: needs a port of rows and a step",name);
    if(o->has_time && !isfinite(o->time)) return ctco_fail(error,COTOCOA_INVALID,"publish_rows %s: non-finite time",name);
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i];
        if(e->port!=number || !ctco_activate(ctx,e,o->step)) continue;
        if(e->packed) return ctco_fail(error,COTOCOA_STATE,"publish_rows %s: step %lld was published before",name,(long long)o->step);
        if(!q->open || q->step!=o->step) return ctco_fail(error,COTOCOA_STATE,"publish_rows %s: call rows_begin for step %lld first",name,(long long)o->step);
        ctco_slot *s=ctco_frame_slot(ctx,e);
        size_t rows=0,width=row_width(e->column_count,e->id_output,e->wire);
        for(int l=0;l<e->lane_count;++l) rows+=e->lanes[l].used;
        if(rows>(size_t)INT_MAX/width) return ctco_fail(error,COTOCOA_INVALID,"publish_rows %s: %zu rows on one rank are too many",name,rows);
        if(!ctco_reserve(ctx,e->connection,e->slot,rows*width*ctco_itemsize(e->wire))) return ctco_fail(error,COTOCOA_MEMORY,"publish_rows %s: cannot allocate %zu rows",name,rows);
        char *to=s->buffer;
        for(int j=0;j<e->column_count;++j) for(int i=0;i<e->lane_count;++i) if(e->lanes[i].used) {
            const lane *l=&e->lanes[i]; size_t bytes=l->used*column_size(j,e->id_output,e->wire);
            memcpy(to,l->values+column_at(j,e->id_output,e->wire,l->capacity),bytes); to+=bytes;
        }
        for(int l=0;l<e->lane_count;++l) e->lanes[l].used=0;
        e->row_elements=(int64_t)(rows*width);
        ctco_frame_done(ctx,e,o);
    }
    q->open=0; return COTOCOA_OK;
}
#endif
