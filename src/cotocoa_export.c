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
#include "cotocoa_internal.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK 512       /* rows examined at a time */

/* Numbers looked at as the words they are made of. */
#if defined(__GNUC__)
#define ANY_TYPE __attribute__((may_alias))
#else
#define ANY_TYPE
#endif
typedef int64_t ANY_TYPE bits_in_place;
typedef uint64_t ANY_TYPE word8;
typedef uint32_t ANY_TYPE word4;

/* The selected points of a grid: point k of an axis is at low + k*stride. */
typedef struct { int64_t low[3], stride[3], count[3]; int fixed[3]; } selection;
/* The selected points that this rank owns: first <= k < first+count. */
typedef struct { int64_t first[3], count[3]; } share;
/* One grid point's contribution to an interpolated point. */
typedef struct { int64_t node[3], point; double weight; } term;

typedef struct {
    char *values;       /* columns one after the other, each with room for `capacity` rows, in the wire type */
    size_t used, capacity;
} lane;

typedef struct {
    char name[64];
    int form, used;
    cotocoa_grid grid;
    int column_count, id_column;
    char columns[COTOCOA_MAX_COLUMNS][64], time_unit[64];
    /* the rows of the current step */
    cotocoa_column now[COTOCOA_MAX_COLUMNS];
    cotocoa_row_filter filters[COTOCOA_MAX_COLUMNS];
    int filter_count, lane_count, open;     /* open: rows_begin was called for the step */
    int64_t step;
} port;

/* A quantity that a trigger compares. */
typedef struct {
    int port, evaluated;        /* port: -1 until defined; evaluated: this rank's part of the current step */
    selection chosen; share mine; double points;
    double local[2], global[2];
} watch;

typedef struct {
    int connection, port;                   /* port: -1 until defined */
    /* what this rank contributes */
    int dtype, wire, combine;               /* combine: shares overlap in the result */
    int contributes;
    selection chosen;
    share mine;
    int reduced[3];
    int64_t part_offset[3], part_shape[3];  /* place in the result */
    int64_t part_elements;
    term *terms; int64_t term_count;
    int64_t needed_low[3], needed_high[3];  /* box of grid points; empty if high < low */
    /* rows */
    int column_count, columns[COTOCOA_MAX_COLUMNS], id_output;      /* id_output: which of them is the id, or -1 */
    int range_column[COTOCOA_MAX_COLUMNS];
    lane *lanes; int lane_count;
    /* result */
    int out_ndim; int64_t out_shape[3], out_elements;
    int64_t *definition; int definition_words; MPI_Request definition_request;  /* rank 0 */
    /* the current step */
    int64_t step; int have_step, active, packed, slot;
    cotocoa_send_options options;
    int64_t row_elements;
    /* room for the next frame of a `latest` connection */
    int deciding, decision, spare; int64_t decision_step; MPI_Request decision_request;
    /* trigger */
    watch *watches; int watch_count, undecided; MPI_Request trigger_requests[COTOCOA_MAX_QUANTITIES];
} export;

struct ctco_exports {
    port *ports; int port_count;
    export *list; int count;
    int checked, undecided;
};

/* ---- definitions --------------------------------------------------------------- */

static struct ctco_exports *exports_of(cotocoa_context *ctx)
{
    if(ctx->exports) return ctx->exports;
    struct ctco_exports *x=calloc(1,sizeof(*x));
    ctco_plan *p=&ctx->plan;
    if(x) x->list=calloc((size_t)p->connection_count,sizeof(export));
    if(!x || !x->list) ctco_fatal(ctx,"cannot allocate exports");
    for(int i=0;i<p->connection_count;++i) {
        ctco_connection *c=&p->connections[i];
        if(c->producer!=ctx->program || c->kind!=CTCO_STREAM) continue;
        export *e=&x->list[x->count++];
        e->connection=i; e->port=-1; e->decision_request=e->definition_request=MPI_REQUEST_NULL;
        if(!c->extract.trigger) continue;
        e->watch_count=c->extract.trigger->quantity_count;
        if(!(e->watches=calloc((size_t)e->watch_count,sizeof(watch)))) ctco_fatal(ctx,"cannot allocate exports");
        for(int k=0;k<e->watch_count;++k) e->watches[k].port=-1;
    }
    ctx->exports=x; return x;
}
static ctco_connection *connection_of(cotocoa_context *ctx,const export *e)
{ return &ctx->plan.connections[e->connection]; }
static int find_port(const struct ctco_exports *x,const char *name)
{
    for(int i=0;i<x->port_count;++i) if(!strcmp(x->ports[i].name,name)) return i;
    return -1;
}
/* 1 if a connection takes this port or watches it for a trigger. */
static int add_port(cotocoa_context *ctx,const char *name,int form,port **out,cotocoa_error *error)
{
    if(!ctx || ctx->role!=CTCO_PRODUCER || !name || !*name || strlen(name)>63)
        return ctco_fail(error,COTOCOA_STATE,"define requires the Context of a sending program and a name of at most 63 characters");
    struct ctco_exports *x=exports_of(ctx);
    if(x->checked) return ctco_fail(error,COTOCOA_STATE,"%s: define every port before the first wants or publish",name);
    if(find_port(x,name)>=0) return ctco_fail(error,COTOCOA_STATE,"port %s is defined twice",name);
    for(int i=0;i<x->count;++i) if(ctx->routes[x->list[i].connection].sequence && !strcmp(connection_of(ctx,&x->list[i])->source_port,name))
        return ctco_fail(error,COTOCOA_STATE,"define %s: this program has already used send for it",name);
    port *grown=realloc(x->ports,(size_t)(x->port_count+1)*sizeof(port));
    if(!grown) return ctco_fail(error,COTOCOA_MEMORY,"cannot allocate port %s",name);
    x->ports=grown; port *q=&grown[x->port_count++]; memset(q,0,sizeof(*q));
    strcpy(q->name,name); q->form=form; *out=q;
    for(int i=0;i<x->count;++i) {
        ctco_connection *c=connection_of(ctx,&x->list[i]);
        if(!strcmp(c->source_port,name)) { x->list[i].port=x->port_count-1; q->used=ctx->routes[x->list[i].connection].published=1; }
        for(int k=0;k<x->list[i].watch_count;++k)
            if(!strcmp(c->extract.trigger->quantities[k].port,name)) { x->list[i].watches[k].port=x->port_count-1; q->used=1; }
    }
    return q->used;
}
static int watches_port(const export *e,int number)
{ for(int k=0;k<e->watch_count;++k) if(e->watches[k].port==number) return 1; return 0; }
static int axis_of(const cotocoa_grid *g,const char *name)
{
    for(int d=0;d<g->ndim;++d) if(!strcmp(g->axes[d],name)) return d;
    return -1;
}
static void axis_names(const cotocoa_grid *g,char *out)
{
    out[0]='\0';
    for(int d=0;d<g->ndim;++d) { if(d) strcat(out,", "); strcat(out,g->axes[d]); }
}
/* Turn the configured ranges into grid points. Negative positions count from the end. */
static int choose(const char *where,const cotocoa_grid *g,const ctco_range *ranges,int count,selection *s,cotocoa_error *error)
{
    char names[256]; axis_names(g,names);
    for(int d=0;d<3;++d) { s->low[d]=0; s->stride[d]=1; s->count[d]=d<g->ndim ? g->shape[d] : 1; s->fixed[d]=d>=g->ndim; }
    for(int i=0;i<count;++i) {
        const ctco_range *r=&ranges[i]; int d=axis_of(g,r->name);
        if(d<0) return ctco_fail(error,COTOCOA_INVALID,"connection %s: the grid has no axis '%s'; it has %s",where,r->name,names);
        double low=r->low<0 ? r->low+(double)g->shape[d] : r->low,high=r->high<0 ? r->high+(double)g->shape[d] : r->high;
        if(low!=floor(low) || high!=floor(high) || low<0 || high<low || high>(double)(g->shape[d]-1))
            return ctco_fail(error,COTOCOA_INVALID,"connection %s: selection %s [%g, %g] is not within the grid points 0 to %lld",
                             where,r->name,r->low,r->high,(long long)(g->shape[d]-1));
        s->low[d]=(int64_t)low; s->stride[d]=r->stride; s->count[d]=((int64_t)high-(int64_t)low)/r->stride+1; s->fixed[d]=r->fixed;
    }
    return COTOCOA_OK;
}
static int64_t ceil_div(int64_t a,int64_t b) { return a>0 ? (a-1)/b+1 : 0; }
static int intersect(const cotocoa_grid *g,const selection *s,share *m)
{
    int any=1;
    for(int d=0;d<3;++d) {
        int64_t offset=d<g->ndim ? g->offset[d] : 0,owned=d<g->ndim ? g->count[d] : 1;
        int64_t first=ceil_div(offset-s->low[d],s->stride[d]),last=offset+owned-1-s->low[d];
        int64_t end=owned<1 || last<0 ? 0 : last/s->stride[d]+1;
        if(end>s->count[d]) end=s->count[d];
        m->first[d]=first; m->count[d]=end>first ? end-first : 0;
        if(!m->count[d]) any=0;
    }
    if(!any) for(int d=0;d<3;++d) m->count[d]=0;
    return any;
}
static void widen(export *e,int d,int64_t low,int64_t high)
{
    if(low<e->needed_low[d]) e->needed_low[d]=low;
    if(high>e->needed_high[d]) e->needed_high[d]=high;
}
/* Interpolation between grid points becomes a sum of weighted points, each added by
 * the rank that owns it, so no rank needs its neighbour's values. */
static int choose_points(cotocoa_context *ctx,export *e,const cotocoa_grid *g,cotocoa_error *error)
{
    ctco_connection *c=connection_of(ctx,e); ctco_extract *x=&c->extract;
    if(x->point_ndim!=g->ndim) return ctco_fail(error,COTOCOA_INVALID,"connection %s: points need %d coordinates",c->name,g->ndim);
    e->combine=CTCO_SUM; e->out_ndim=1; e->out_shape[0]=x->point_count;
    int64_t first=x->point_count,last=-1; size_t capacity=0;
    for(int64_t p=0;p<x->point_count;++p) {
        int64_t base[3]={0,0,0}; double f[3]={0,0,0};
        for(int d=0;d<g->ndim;++d) {
            double v=x->points[p][d];
            if(v<0 || v>(double)(g->shape[d]-1)) return ctco_fail(error,COTOCOA_INVALID,
                "connection %s: point %lld has %s=%g outside the grid points 0 to %lld",c->name,(long long)p+1,g->axes[d],v,(long long)(g->shape[d]-1));
            base[d]=(int64_t)floor(v); f[d]=v-(double)base[d];
        }
        for(int corner=0;corner<8;++corner) {
            term t={.point=p,.weight=1}; int mine=1;
            for(int d=0;d<3;++d) {
                int up=corner>>d&1; t.node[d]=base[d]+up; t.weight*=up ? f[d] : 1-f[d];
                if(d<g->ndim && (t.node[d]<g->offset[d] || t.node[d]>=g->offset[d]+g->count[d])) mine=0;
            }
            if(t.weight==0 || !mine) continue;
            if((size_t)e->term_count==capacity) {
                term *grown=realloc(e->terms,(capacity=2*capacity+64)*sizeof(term));
                if(!grown) return ctco_fail(error,COTOCOA_MEMORY,"cannot allocate the points of %s",c->name);
                e->terms=grown;
            }
            e->terms[e->term_count++]=t;
            for(int d=0;d<3;++d) widen(e,d,t.node[d],t.node[d]);
            if(p<first) first=p;
            if(p>last) last=p;
        }
    }
    e->contributes=e->term_count>0;
    e->part_offset[0]=e->contributes ? first : 0; e->part_shape[0]=e->contributes ? last-first+1 : 0;
    return COTOCOA_OK;
}
static int choose_grid(cotocoa_context *ctx,export *e,const cotocoa_grid *g,char out_axes[3][64],cotocoa_error *error)
{
    ctco_connection *c=connection_of(ctx,e); ctco_extract *x=&c->extract;
    if(x->where) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s is a grid; a selection with and, or, not is for rows. Give a range for each axis",c->name,c->source_port);
    if(x->column_count || x->sample!=1) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s is a grid; columns and sample are for rows",c->name,c->source_port);
    for(int d=0;d<3;++d) { e->needed_low[d]=INT64_MAX; e->needed_high[d]=-1; e->part_shape[d]=e->out_shape[d]=1; }
    e->dtype=x->dtype ? x->dtype : g->dtype;
    if(!x->dtype && g->dtype==COTOCOA_INT32 && (x->point_count || x->reduce>=CTCO_SUM)) e->dtype=COTOCOA_FLOAT64;
    if(x->point_count) { strcpy(out_axes[0],"point"); e->wire=COTOCOA_FLOAT64; return choose_points(ctx,e,g,error); }
    int rc=choose(c->name,g,x->ranges,x->range_count,&e->chosen,error); if(rc) return rc;
    if(x->reduce) {
        e->combine=x->reduce==CTCO_MEAN ? CTCO_SUM : x->reduce;
        for(int d=0;d<g->ndim && !x->over_count;++d) e->reduced[d]=1;
        for(int i=0;i<x->over_count;++i) {
            int d=axis_of(g,x->over[i]); char names[256]; axis_names(g,names);
            if(d<0) return ctco_fail(error,COTOCOA_INVALID,"connection %s: cannot reduce over '%s'; the grid has %s",c->name,x->over[i],names);
            e->reduced[d]=1;
        }
    }
    e->wire=e->combine ? COTOCOA_FLOAT64 : e->dtype;
    if(e->wire!=g->dtype && e->wire!=COTOCOA_FLOAT64 && g->dtype!=COTOCOA_FLOAT64)
        return ctco_fail(error,COTOCOA_INVALID,"connection %s: cannot send this grid as another type",c->name);
    e->contributes=intersect(g,&e->chosen,&e->mine);
    for(int d=0;d<g->ndim;++d) {
        if(e->contributes) widen(e,d,e->chosen.low[d]+e->mine.first[d]*e->chosen.stride[d],
                                 e->chosen.low[d]+(e->mine.first[d]+e->mine.count[d]-1)*e->chosen.stride[d]);
        if(e->chosen.fixed[d] || e->reduced[d]) continue;
        int o=e->out_ndim++; e->out_shape[o]=e->chosen.count[d]; strcpy(out_axes[o],g->axes[d]);
        e->part_offset[o]=e->mine.first[d]; e->part_shape[o]=e->mine.count[d];
    }
    for(int d=g->ndim;d<3 && e->contributes;++d) widen(e,d,0,0);
    if(!e->out_ndim) { e->out_ndim=1; strcpy(out_axes[0],"value"); }
    if(!e->contributes) for(int d=0;d<3;++d) { e->part_offset[d]=0; e->part_shape[d]=0; }
    return COTOCOA_OK;
}

/* The definition a consumer needs to put frames together, as 64-bit words. */
enum { D_FORM, D_DTYPE, D_WIRE, D_COMBINE, D_REDUCE, D_NDIM, D_SHAPE, D_AXES=D_SHAPE+3, D_UNITS=D_AXES+24, D_TIME_UNIT=D_UNITS+8,
       D_GRID_NDIM=D_TIME_UNIT+8, D_GRID_SHAPE, D_GRID_AXES=D_GRID_SHAPE+3, D_LOW=D_GRID_AXES+24, D_STRIDE=D_LOW+3, D_COUNT=D_STRIDE+3,
       D_REDUCED=D_COUNT+3, D_REDUCED_POINTS=D_REDUCED+3, D_POINTS, D_COLUMN_COUNT, D_ID, D_PARTS, D_HEAD };
enum { PART_WORDS=9 };  /* rank, offset, shape, process and file of the shared slots (-1: it sends messages) */

/* Kept until the first frame: a consumer that gets none does not ask for it. */
static void build_definition(cotocoa_context *ctx,export *e,const port *q,char out_axes[3][64])
{
    ctco_connection *c=connection_of(ctx,e); ctco_extract *x=&c->extract;
    int64_t part[PART_WORDS]={ctx->rank}; int parts=0,fd=ctx->routes[e->connection].fd;
    for(int d=0;d<3;++d) { part[1+d]=e->part_offset[d]; part[4+d]=e->part_shape[d]; }
    part[7]=getpid(); part[8]=ctx->near[c->consumer][0] ? fd : -1;
    if(!e->contributes) part[0]=-1;
    int64_t *all=NULL;
    if(ctx->rank==0 && !(all=malloc((size_t)ctx->ranks*sizeof(part)))) ctco_fatal(ctx,"cannot allocate the definition of %s",c->name);
    MPI_Gather(part,PART_WORDS,MPI_INT64_T,all,PART_WORDS,MPI_INT64_T,0,ctx->agree_comm);
    if(ctx->rank!=0) return;
    for(int r=0;r<ctx->ranks;++r) if(all[r*PART_WORDS]>=0)
        memmove(&all[PART_WORDS*parts++],&all[PART_WORDS*r],sizeof(part));
    size_t words=D_HEAD+(size_t)parts*PART_WORDS+(size_t)x->point_count*3+(size_t)e->column_count*8;
    if(words>INT_MAX) ctco_fatal(ctx,"%s has too many parts",c->name);
    int64_t *w=calloc(words,sizeof(*w)); if(!w) ctco_fatal(ctx,"cannot allocate the definition of %s",c->name);
    w[D_FORM]=q->form; w[D_DTYPE]=e->dtype; w[D_WIRE]=e->wire; w[D_COMBINE]=e->combine; w[D_REDUCE]=x->reduce;
    w[D_NDIM]=e->out_ndim; w[D_REDUCED_POINTS]=1; w[D_POINTS]=x->point_count; w[D_COLUMN_COUNT]=e->column_count; w[D_ID]=e->id_output; w[D_PARTS]=parts;
    for(int d=0;d<3;++d) {
        w[D_SHAPE+d]=e->out_shape[d]; memcpy(&w[D_AXES+8*d],out_axes[d],64);
        w[D_LOW+d]=e->chosen.low[d]; w[D_STRIDE+d]=e->chosen.stride[d]; w[D_COUNT+d]=e->chosen.count[d]; w[D_REDUCED+d]=e->reduced[d];
        if(e->reduced[d]) w[D_REDUCED_POINTS]*=e->chosen.count[d];
        if(q->form==COTOCOA_GRID) { w[D_GRID_SHAPE+d]=q->grid.shape[d]; memcpy(&w[D_GRID_AXES+8*d],q->grid.axes[d],64); }
    }
    if(q->form==COTOCOA_GRID) { w[D_GRID_NDIM]=q->grid.ndim; memcpy(&w[D_UNITS],q->grid.units,64); memcpy(&w[D_TIME_UNIT],q->grid.time_unit,64); }
    else memcpy(&w[D_TIME_UNIT],q->time_unit,64);
    int64_t *tail=w+D_HEAD; memcpy(tail,all,(size_t)parts*sizeof(part)); tail+=parts*PART_WORDS; free(all);
    if(x->point_count) memcpy(tail,x->points,(size_t)x->point_count*3*sizeof(double));
    tail+=x->point_count*3;
    for(int i=0;i<e->column_count;++i,tail+=8) strcpy((char *)tail,q->columns[e->columns[i]]);
    e->definition=w; e->definition_words=(int)words;
}
static void allocate_parts(cotocoa_context *ctx,export *e,const char *name,cotocoa_error *error,int *rc)
{
    double total=1; e->out_elements=e->part_elements=1;
    for(int d=0;d<3;++d) { total*=(double)e->out_shape[d]; e->out_elements*=e->out_shape[d]; e->part_elements*=e->part_shape[d]; }
    if(total>INT_MAX) { *rc=ctco_fail(error,COTOCOA_INVALID,"connection %s: a frame has %.3g elements, more than %d; select a region or a stride",name,total,INT_MAX); return; }
    if(!e->contributes) return;
    for(int s=0;s<ctx->plan.connections[e->connection].slots;++s)
        if(!ctco_reserve(ctx,e->connection,s,(size_t)e->part_elements*ctco_itemsize(e->wire)))
            ctco_fatal(ctx,"%s: cannot allocate send buffers",name);
}
int cotocoa_define_grid(cotocoa_context *ctx,const char *name,const cotocoa_grid *grid,cotocoa_error *error)
{
    port *q=NULL;
    if(!grid || grid->ndim<1 || grid->ndim>3 || (grid->dtype!=COTOCOA_FLOAT64 && grid->dtype!=COTOCOA_FLOAT32 && grid->dtype!=COTOCOA_INT32))
        return ctco_fail(error,COTOCOA_INVALID,"define %s: needs one to three axes and float64, float32 or int32",name ? name : "");
    static const char *const defaults[]={"x","y","z"}; cotocoa_grid named=*grid;
    for(int d=0;d<named.ndim;++d) {
        if(!named.axes[d][0]) strcpy(named.axes[d],defaults[d]);
        named.axes[d][63]='\0';
        for(int k=0;k<d;++k) if(!strcmp(named.axes[k],named.axes[d]))
            return ctco_fail(error,COTOCOA_INVALID,"define %s: two axes have the name %s",name ? name : "",named.axes[d]);
    }
    int used=add_port(ctx,name,COTOCOA_GRID,&q,error); if(used<=0) return used;
    cotocoa_grid *g=&q->grid; *g=named;
    double part=1,sum,whole=1; int bad=0,any;
    for(int d=0;d<3;++d) {
        if(d>=g->ndim) { g->shape[d]=g->count[d]=1; g->offset[d]=0; g->axes[d][0]='\0'; continue; }
        bad|=g->shape[d]<1 || g->count[d]<0 || g->offset[d]<0 || g->offset[d]>g->shape[d]-g->count[d];
        part*=(double)g->count[d]; whole*=(double)g->shape[d];
    }
    MPI_Allreduce(&bad,&any,1,MPI_INT,MPI_MAX,ctx->agree_comm);
    if(any) return ctco_fail(error,COTOCOA_INVALID,"define %s: %s",name,bad ? "the owned part does not lie in the grid" : "another rank gave a part outside the grid");
    MPI_Allreduce(&part,&sum,1,MPI_DOUBLE,MPI_SUM,ctx->agree_comm);
    if(sum!=whole) return ctco_fail(error,COTOCOA_INVALID,"define %s: the parts of the ranks hold %.0f points, the grid %.0f; give owned points only, without ghost cells",name,sum,whole);
    struct ctco_exports *x=ctx->exports; int number=x->port_count-1;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i]; ctco_connection *c=connection_of(ctx,e); int rc=COTOCOA_OK;
        if(e->port==number) {
            char out_axes[3][64]={{0}};
            rc=choose_grid(ctx,e,g,out_axes,error);
            if(!rc) allocate_parts(ctx,e,c->name,error,&rc);
            /* The same on every rank, except for a lack of memory. */
            MPI_Allreduce(&rc,&any,1,MPI_INT,MPI_MIN,ctx->agree_comm);
            if(any) return rc ? rc : ctco_fail(error,any,"define %s: another rank failed",name);
            build_definition(ctx,e,q,out_axes);
        }
        for(int k=0;k<e->watch_count;++k) {
            watch *w=&e->watches[k]; const ctco_quantity *u=&c->extract.trigger->quantities[k]; if(w->port!=number) continue;
            if((rc=choose(c->name,g,u->ranges,u->range_count,&w->chosen,error))) return rc;
            intersect(g,&w->chosen,&w->mine); w->points=(double)w->chosen.count[0]*(double)w->chosen.count[1]*(double)w->chosen.count[2];
        }
    }
    return COTOCOA_OK;
}
int cotocoa_define_rows(cotocoa_context *ctx,const char *name,int columns,const char *const *names,int id_column,const char *time_unit,cotocoa_error *error)
{
    port *q=NULL;
    if(columns<1 || columns>COTOCOA_MAX_COLUMNS || !names || id_column>=columns)
        return ctco_fail(error,COTOCOA_INVALID,"define %s: needs 1 to %d columns",name ? name : "",COTOCOA_MAX_COLUMNS);
    int used=add_port(ctx,name,COTOCOA_ROWS,&q,error); if(used<=0) return used;
    q->column_count=columns; q->id_column=id_column<0 ? -1 : id_column;
    if(time_unit) snprintf(q->time_unit,64,"%s",time_unit);
    char listed[1024]="";
    for(int i=0;i<columns;++i) {
        snprintf(q->columns[i],64,"%s",names[i]);
        size_t n=strlen(listed); snprintf(listed+n,sizeof(listed)-n,"%s%s",i ? ", " : "",names[i]);
    }
    struct ctco_exports *x=ctx->exports; int number=x->port_count-1;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i]; ctco_connection *c=connection_of(ctx,e); ctco_extract *t=&c->extract;
        if(watches_port(e,number)) return ctco_fail(error,COTOCOA_INVALID,"connection %s: a trigger watches a grid, not the rows of %s",c->name,name);
        if(e->port!=number) continue;
        if(t->reduce || t->point_count) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s has rows; reduce and points are for grids",c->name,name);
        e->contributes=1; e->dtype=e->wire=t->dtype ? t->dtype : COTOCOA_FLOAT64;
        e->column_count=t->column_count ? t->column_count : columns; e->id_output=-1;
        for(int k=0;k<e->column_count;++k) {
            int j=t->column_count ? 0 : k;
            while(t->column_count && j<columns && strcmp(t->columns[k],q->columns[j])) ++j;
            if(j==columns) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s has no column '%s'; it has %s",c->name,name,t->columns[k],listed);
            e->columns[k]=j;
            if(j==q->id_column) e->id_output=k;
        }
        for(int k=0;t->where && k<t->where->term_count;++k) {
            ctco_term *w=&t->where->terms[k]; if(w->op>=CTCO_AND) continue;
            int j=0; while(j<columns && strcmp(w->name,q->columns[j])) ++j;
            if(j==columns) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s has no column '%s'; it has %s",c->name,name,w->name,listed);
            w->subject=j;
        }
        for(int k=0;k<t->range_count;++k) {
            int j=0; while(j<columns && strcmp(t->ranges[k].name,q->columns[j])) ++j;
            if(j==columns) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s has no column '%s'; it has %s",c->name,name,t->ranges[k].name,listed);
            if(t->ranges[k].stride!=1 || t->ranges[k].high<t->ranges[k].low) return ctco_fail(error,COTOCOA_INVALID,"connection %s: the range of column %s needs [low, high]",c->name,q->columns[j]);
            e->range_column[k]=j;
        }
        char out_axes[3][64]={"row","column",""};
        e->out_ndim=2; e->out_shape[1]=e->column_count; e->out_shape[2]=1;
        build_definition(ctx,e,q,out_axes);
    }
    return COTOCOA_OK;
}
/* Before the first step: every extraction must have found its port. */
static int check_ports(cotocoa_context *ctx,struct ctco_exports *x,cotocoa_error *error)
{
    if(x->checked) return COTOCOA_OK;
    char known[384]="";
    for(int i=0;i<x->port_count;++i) { size_t n=strlen(known); snprintf(known+n,sizeof(known)-n,"%s%s",i ? ", " : "",x->ports[i].name); }
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i]; ctco_connection *c=connection_of(ctx,e);
        if(e->port<0 && c->extract.given) return ctco_fail(error,COTOCOA_INVALID,"connection %s: program %s does not provide '%s'; it provides %s",
            c->name,ctx->plan.programs[ctx->program].name,c->source_port,known);
        for(int k=0;k<e->watch_count;++k) if(e->watches[k].port<0) return ctco_fail(error,COTOCOA_INVALID,"connection %s: the trigger watches '%s', which program %s does not provide; it provides %s",
            c->name,c->extract.trigger->quantities[k].port,ctx->plan.programs[ctx->program].name,known);
    }
    x->checked=1; return COTOCOA_OK;
}
/* A connection without extraction settings may also be served by send, so that a wrong port name shows only at the end. */
void ctco_exports_check_unused(cotocoa_context *ctx)
{
    struct ctco_exports *x=ctx->exports;
    for(int i=0;x && x->port_count && i<ctx->plan.connection_count;++i) {
        const ctco_connection *c=&ctx->plan.connections[i]; int known=0; int64_t sent=ctx->routes[i].sequence,any=0;
        for(int k=0;k<x->port_count;++k) known|=!strcmp(x->ports[k].name,c->source_port);
        if(known || c->producer!=ctx->program || c->kind!=CTCO_STREAM) continue;
        MPI_Reduce(&sent,&any,1,MPI_INT64_T,MPI_MAX,0,ctx->comm);
        if(ctx->rank==0 && !any) {
            fprintf(stderr,"cotocoa: warning: connection %s: program %s has never sent '%s'\n",c->name,ctx->plan.programs[ctx->program].name,c->source_port);
            fflush(stderr);
        }
    }
}

/* ---- frames ----------------------------------------------------------------- */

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
/* Negative for a NaN, by its bits: a compiler may take v!=v for false. Loops over this become vector instructions,
 * with some compilers only if the element is read as an integer in place. */
#if defined(__GNUC__)
static inline int64_t nan_sign(const double *v) { return INT64_C(0x7ff0000000000000)-(*(const bits_in_place *)v&INT64_MAX); }
#else
static inline int64_t nan_sign(const double *v) { int64_t b; memcpy(&b,v,8); return INT64_C(0x7ff0000000000000)-(b&INT64_MAX); }
#endif
static inline int is_nan(double v) { return nan_sign(&v)<0; }
static double neutral(int op) { return op==CTCO_SUM ? 0 : (op==CTCO_MIN ? INFINITY : -INFINITY); }
static int combined(int op) { return op==CTCO_MEAN ? CTCO_SUM : op; }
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
static void start_trigger(cotocoa_context *ctx,export *e)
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
static int activate(cotocoa_context *ctx,export *e,int64_t step)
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
static ctco_slot *frame_slot(cotocoa_context *ctx,export *e)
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
static void frame_done(cotocoa_context *ctx,export *e,const cotocoa_send_options *o)
{
    e->options=*o; e->packed=1;
    if(connection_of(ctx,e)->extract.trigger) start_trigger(ctx,e);
    else send_frame(ctx,e,&ctx->exports->ports[e->port]);
    look_ahead(ctx,e,e->step);
}
static int ready(cotocoa_context *ctx,const char *name,int *number,cotocoa_error *error)
{
    if(!ctx || ctx->role!=CTCO_PRODUCER || !name) return ctco_fail(error,COTOCOA_STATE,"publish requires the Context of a sending program and a port");
    struct ctco_exports *x=exports_of(ctx);
    int rc=check_ports(ctx,x,error); if(rc) return rc;
    if((*number=find_port(x,name))<0) return ctco_fail(error,COTOCOA_INVALID,"port %s is not defined",name);
    return COTOCOA_OK;
}
int cotocoa_wants(cotocoa_context *ctx,const char *name,int64_t step,int *wanted,cotocoa_error *error)
{
    int number; if(!wanted) return ctco_fail(error,COTOCOA_INVALID,"wants requires an output");
    *wanted=0;
    int rc=ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports;
    if(!x->ports[number].used) return COTOCOA_OK;
    ctco_exports_progress(ctx);
    for(int i=0;i<x->count;++i)
        if(x->list[i].port==number || watches_port(&x->list[i],number)) *wanted|=activate(ctx,&x->list[i],step);
    return COTOCOA_OK;
}
int cotocoa_needed(cotocoa_context *ctx,const char *name,int64_t offset[3],int64_t count[3],cotocoa_error *error)
{
    int number,rc=ready(ctx,name,&number,error); if(rc) return rc;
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

/* ---- packing a grid ------------------------------------------------------------- */

static double load(const char *p,int dtype)
{
    if(dtype==COTOCOA_FLOAT64) return *(const double *)p;
    return dtype==COTOCOA_FLOAT32 ? (double)*(const float *)p : (double)*(const int32_t *)p;
}
static void copy_line(char *to,int wire,const char *from,int dtype,int64_t stride,int64_t n)
{
    size_t unit=ctco_itemsize(dtype);
    if(wire==dtype && stride==(int64_t)unit) memcpy(to,from,(size_t)n*unit);
    else if(wire==dtype && unit==8) for(int64_t i=0;i<n;++i) memcpy(to+8*i,from+i*stride,8);
    else if(wire==dtype) for(int64_t i=0;i<n;++i) memcpy(to+4*i,from+i*stride,4);
    else if(wire==COTOCOA_FLOAT32) { float *a=(float *)to; for(int64_t i=0;i<n;++i) a[i]=(float)*(const double *)(from+i*stride); }
    else { double *a=(double *)to; for(int64_t i=0;i<n;++i) a[i]=load(from+i*stride,dtype); }
}
/* A square of an array whose lines are along the other axis, such as one of NumPy. It passes through a buffer that
 * fits into the fastest cache, so that every page is visited once for a whole piece of a line on either side: with
 * sides that are powers of two, the lines of a plain loop push each other out of the caches. */
enum { TILE=64 };
#define TRANSPOSE(type) { const type *b=(const type *)(const void *)piece; for(int64_t j=0;j<nj;++j) { \
    type *a=(type *)(to+(size_t)(j*into)*sizeof(type)); for(int64_t i=0;i<ni;++i) a[i]=b[i*TILE+j]; } }
static void copy_tile(char *to,int wire,int64_t into,const char *from,int dtype,int64_t si,int64_t ni,int64_t sj,int64_t nj)
{
    double piece[TILE*TILE]; size_t unit=ctco_itemsize(wire);
    for(int64_t i=0;i<ni;++i) copy_line((char *)piece+(size_t)(i*TILE)*unit,wire,from+i*si,dtype,sj,nj);
    if(unit==8) TRANSPOSE(word8) else TRANSPOSE(word4)
}
void ctco_copy_box(char *to,int wire,const char *from,int dtype,const int64_t *n,const int64_t *strides,const int64_t *into)
{
    /* The axes with more than one element; a is the one along which the source has the shortest steps. */
    int64_t m[3]={1,1,1},f[3]={0,0,0},o[3]={0,0,0}; int used=0,a=0; size_t unit=ctco_itemsize(wire);
    for(int d=0;d<3;++d) if(n[d]>1) { m[used]=n[d]; f[used]=strides[d]; o[used++]=into[d]; }
    for(int d=1;d<used;++d) if(llabs(f[d])<llabs(f[a])) a=d;
    if(!a) {
        for(int64_t k=0;k<m[2];++k) for(int64_t j=0;j<m[1];++j) copy_line(to+(size_t)(j*o[1]+k*o[2])*unit,wire,from+j*f[1]+k*f[2],dtype,f[0],m[0]);
        return;
    }
    int b=3-a;
    for(int64_t k=0;k<m[b];++k) for(int64_t j=0;j<m[a];j+=TILE) for(int64_t i=0;i<m[0];i+=TILE)
        copy_tile(to+(size_t)(i+j*o[a]+k*o[b])*unit,wire,o[a],from+i*f[0]+j*f[a]+k*f[b],dtype,
                  f[0],m[0]-i<TILE ? m[0]-i : TILE,f[a],m[a]-j<TILE ? m[a]-j : TILE);
}
/* A line of the array into one number (into==0) or into consecutive ones. A NaN stays, as with NumPy: that is asked of
 * both sides, as a compiler that expects none may turn a comparison round. */
static void fold_line(double *to,int into,int op,const char *from,int dtype,int64_t stride,int64_t n)
{
    double copy[BLOCK];
    /* Not for the sum over a line: its rounding would depend on how the array is aligned. */
    int direct=dtype==COTOCOA_FLOAT64 && stride==8 && (into || op!=CTCO_SUM);
    if(!into && is_nan(*to)) return;
    for(int64_t done=0;done<n;) {
        int64_t m=n-done<BLOCK ? n-done : BLOCK; const double *line=direct ? (const double *)(from+done*stride) : copy;
        if(!direct) copy_line((char *)copy,COTOCOA_FLOAT64,from+done*stride,dtype,stride,m);
        if(into) {
            double *a=to+done;
            if(op==CTCO_SUM) for(int64_t i=0;i<m;++i) a[i]+=line[i];
            else if(op==CTCO_MIN) for(int64_t i=0;i<m;++i) a[i]=is_nan(a[i]) ? a[i] : (line[i]<a[i] || is_nan(line[i]) ? line[i] : a[i]);
            else for(int64_t i=0;i<m;++i) a[i]=is_nan(a[i]) ? a[i] : (line[i]>a[i] || is_nan(line[i]) ? line[i] : a[i]);
        } else {
            double v=*to; int64_t bad=0;
            if(op==CTCO_SUM) for(int64_t i=0;i<m;++i) v+=line[i];
            else if(op==CTCO_MIN) for(int64_t i=0;i<m;++i) { v=line[i]<v ? line[i] : v; bad|=nan_sign(&line[i]); }
            else for(int64_t i=0;i<m;++i) { v=line[i]>v ? line[i] : v; bad|=nan_sign(&line[i]); }
            *to=bad<0 ? NAN : v;
            if(bad<0) return;
        }
        done+=m;
    }
}

/* Address of grid point `node` in the published array. */
static const char *at(const cotocoa_array_view *a,const int64_t *origin,const int64_t *node)
{
    const char *p=a->data;
    for(int d=0;d<a->ndim;++d) p+=(node[d]-origin[d])*a->strides[d];
    return p;
}
/* The points of a share, one by one or combined with `op`, to consecutive elements with the first axis first. */
static void walk(const selection *s,const share *m,const int *reduced,int op,int wire,const cotocoa_array_view *a,const int64_t *origin,char *to)
{
    int64_t first[3],n[3]={1,1,1},from[3]={0,0,0},into[3]={0,0,0},elements=1; int used=0;
    for(int d=0;d<3;++d) {
        first[d]=s->low[d]+m->first[d]*s->stride[d];
        int keep=!s->fixed[d] && !(reduced && reduced[d]) && d<a->ndim;
        if(m->count[d]>1) { n[used]=m->count[d]; from[used]=a->strides[d]*s->stride[d]; into[used++]=keep ? elements : 0; }
        if(keep) elements*=m->count[d];
    }
    const char *base=at(a,origin,first);
    if(!op) { ctco_copy_box(to,wire,base,a->dtype,n,from,into); return; }
    /* Along the lines of the array, whichever axis these are; the result is turned at the end if that is another order. */
    int by[3]={0,1,2},turned=0; int64_t part[3]={0,0,0},size=1;
    for(int i=1;i<used;++i) for(int k=i;k && llabs(from[by[k]])<llabs(from[by[k-1]]);--k) { int t=by[k]; by[k]=by[k-1]; by[k-1]=t; }
    for(int k=0;k<used;++k) if(into[by[k]]) { part[by[k]]=size; size*=n[by[k]]; turned|=part[by[k]]!=into[by[k]]; }
    double *sum=turned ? malloc((size_t)elements*sizeof(double)) : (double *)to;
    if(!sum) { sum=(double *)to; turned=0; for(int k=0;k<3;++k) { by[k]=k; part[k]=into[k]; } }
    if(turned) for(int64_t i=0;i<elements;++i) sum[i]=neutral(op);
    int x=by[0],y=by[1],z=by[2];
    for(int64_t k=0;k<n[z];++k) for(int64_t j=0;j<n[y];++j)
        fold_line(sum+j*part[y]+k*part[z],part[x]!=0,op,base+j*from[y]+k*from[z],a->dtype,from[x],n[x]);
    if(!turned) return;
    int64_t kept[3],step[3]; for(int d=0;d<3;++d) { kept[d]=into[d] ? n[d] : 1; step[d]=part[d]*(int64_t)sizeof(double); }
    ctco_copy_box(to,COTOCOA_FLOAT64,(const char *)sum,COTOCOA_FLOAT64,kept,step,into); free(sum);
}
static void pack(export *e,const cotocoa_array_view *a,const int64_t *origin,char *to)
{
    double *values=(double *)to;
    if(e->combine) for(int64_t i=0;i<e->part_elements;++i) values[i]=neutral(e->combine);
    if(e->terms) for(int64_t i=0;i<e->term_count;++i) {
        const term *t=&e->terms[i]; values[t->point-e->part_offset[0]]+=t->weight*load(at(a,origin,t->node),a->dtype);
    } else walk(&e->chosen,&e->mine,e->reduced,e->combine,e->wire,a,origin,to);
}
static int covers(const cotocoa_array_view *a,const int64_t *origin,int axes,const int64_t *low,const int64_t *high)
{
    for(int d=0;d<axes;++d) if(low[d]<origin[d] || high[d]>=origin[d]+a->shape[d]) return 0;
    return 1;
}
int cotocoa_publish(cotocoa_context *ctx,const char *name,const cotocoa_array_view *a,const cotocoa_send_options *o,cotocoa_error *error)
{
    int number,rc=ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports; port *q=&x->ports[number];
    if(!q->used) return COTOCOA_OK;
    if(q->form!=COTOCOA_GRID || !o) return ctco_fail(error,COTOCOA_INVALID,"publish %s: needs a grid port and a step",name);
    if(o->has_time && !isfinite(o->time)) return ctco_fail(error,COTOCOA_INVALID,"publish %s: non-finite time",name);
    ctco_exports_progress(ctx);
    int checked=0;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i];
        int data=e->port==number,watched=watches_port(e,number),owns=data && e->contributes;
        if((!data && !watched) || !activate(ctx,e,o->step)) continue;
        int before=data && e->packed;
        for(int k=0;k<e->watch_count;++k) if(e->watches[k].port==number) { before|=e->watches[k].evaluated; owns|=e->watches[k].mine.count[0]>0; }
        if(before) return ctco_fail(error,COTOCOA_STATE,"publish %s: step %lld was published before",name,(long long)o->step);
        if(!checked && owns) {
            if((rc=ctco_check_view(name,a,1,error))) return rc;
            if(a->dtype!=q->grid.dtype || a->ndim!=q->grid.ndim) return ctco_fail(error,COTOCOA_INVALID,"publish %s: the array differs in type or dimensions from its definition",name);
            checked=1;
        }
        for(int k=0;k<e->watch_count;++k) {
            watch *w=&e->watches[k]; int op=combined(connection_of(ctx,e)->extract.trigger->quantities[k].reduce); if(w->port!=number) continue;
            w->local[0]=neutral(op); w->evaluated=1;
            if(!w->mine.count[0]) continue;
            int64_t low[3],high[3]; static const int all[3]={1,1,1};
            for(int d=0;d<3;++d) { low[d]=w->chosen.low[d]+w->mine.first[d]*w->chosen.stride[d]; high[d]=low[d]+(w->mine.count[d]-1)*w->chosen.stride[d]; }
            if(!covers(a,o->offset,a->ndim,low,high)) return ctco_fail(error,COTOCOA_INVALID,"publish %s: the array does not cover the part of the grid this rank owns",name);
            walk(&w->chosen,&w->mine,all,op,COTOCOA_FLOAT64,a,o->offset,(char *)w->local);
        }
        if(data) {
            if(e->contributes && !covers(a,o->offset,a->ndim,e->needed_low,e->needed_high))
                return ctco_fail(error,COTOCOA_INVALID,"publish %s: the array does not cover the part of the grid this rank owns",name);
            ctco_slot *s=frame_slot(ctx,e);
            if(e->contributes) pack(e,a,o->offset,s->buffer);
            frame_done(ctx,e,o);
        } else start_trigger(ctx,e);
    }
    return COTOCOA_OK;
}

/* ---- rows --------------------------------------------------------------------- */

int cotocoa_rows_begin(cotocoa_context *ctx,const char *name,int64_t step,const cotocoa_column *columns,int filters,const cotocoa_row_filter *filter,int lanes,cotocoa_error *error)
{
    int number,rc=ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports; port *q=&x->ports[number];
    if(q->form!=COTOCOA_ROWS || filters<0 || filters>COTOCOA_MAX_COLUMNS || lanes<1) return ctco_fail(error,COTOCOA_INVALID,"rows_begin %s: needs a port of rows and at least one lane",name);
    if(!q->used) return COTOCOA_OK;
    ctco_exports_progress(ctx); q->open=1; q->step=step;
    memcpy(q->now,columns,(size_t)q->column_count*sizeof(*columns));
    if(filters) memcpy(q->filters,filter,(size_t)filters*sizeof(*filter));
    q->filter_count=filters; q->lane_count=lanes;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i];
        if(e->port!=number || !activate(ctx,e,step)) continue;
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
/* Rows travel by column. Values of the wire type per row: an id takes 64 bits, and keeps
 * all of them. column_at: the first byte of a column among those of a number of rows. */
static size_t row_width(int64_t columns,int64_t id,int wire) { return (size_t)columns+(id>=0 && wire==COTOCOA_FLOAT32); }
static size_t column_at(int64_t j,int64_t id,int wire,size_t rows) { return row_width(j,id<j ? id : -1,wire)*rows*ctco_itemsize(wire); }
static size_t column_size(int64_t j,int64_t id,int wire) { return j==id ? 8 : ctco_itemsize(wire); }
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
    struct ctco_exports *x=ctx->exports; int at=find_port(x,name);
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
    int number,rc=ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports;
    if(!x->ports[number].used) return COTOCOA_OK;
    port *q=&x->ports[number];
    if(q->form!=COTOCOA_ROWS || !o) return ctco_fail(error,COTOCOA_INVALID,"publish_rows %s: needs a port of rows and a step",name);
    if(o->has_time && !isfinite(o->time)) return ctco_fail(error,COTOCOA_INVALID,"publish_rows %s: non-finite time",name);
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i];
        if(e->port!=number || !activate(ctx,e,o->step)) continue;
        if(e->packed) return ctco_fail(error,COTOCOA_STATE,"publish_rows %s: step %lld was published before",name,(long long)o->step);
        if(!q->open || q->step!=o->step) return ctco_fail(error,COTOCOA_STATE,"publish_rows %s: call rows_begin for step %lld first",name,(long long)o->step);
        ctco_slot *s=frame_slot(ctx,e);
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
        frame_done(ctx,e,o);
    }
    q->open=0; return COTOCOA_OK;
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
void ctco_exports_free(cotocoa_context *ctx)
{
    struct ctco_exports *x=ctx->exports; if(!x) return;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i];
        for(int l=0;l<e->lane_count;++l) free(e->lanes[l].values);
        free(e->lanes); free(e->terms); free(e->watches); free(e->definition);
    }
    free(x->list); free(x->ports); free(x); ctx->exports=NULL;
}

/* ---- consumer ---------------------------------------------------------------- */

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
            fold_line(sum+((k+q[3])*w[D_SHAPE+1]+j+q[2])*w[D_SHAPE]+q[1],1,op,(const char *)from,COTOCOA_FLOAT64,8,q[4]);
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
