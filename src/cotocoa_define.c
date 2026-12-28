/* Data export: the ports that a program defines, and what every connection takes of them. */
#include "cotocoa_export_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct ctco_exports *ctco_exports_of(cotocoa_context *ctx)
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
int ctco_find_port(const struct ctco_exports *x,const char *name)
{
    for(int i=0;i<x->port_count;++i) if(!strcmp(x->ports[i].name,name)) return i;
    return -1;
}
/* 1 if a connection takes this port or watches it for a trigger. */
static int add_port(cotocoa_context *ctx,const char *name,int form,port **out,cotocoa_error *error)
{
    if(!ctx || ctx->role!=CTCO_PRODUCER || !name || !*name || strlen(name)>63)
        return ctco_fail(error,COTOCOA_STATE,"define requires the Context of a sending program and a name of at most 63 characters");
    struct ctco_exports *x=ctco_exports_of(ctx);
    if(x->checked) return ctco_fail(error,COTOCOA_STATE,"%s: define every port before the first wants or publish",name);
    if(ctco_find_port(x,name)>=0) return ctco_fail(error,COTOCOA_STATE,"port %s is defined twice",name);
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
static int axis_of(const cotocoa_grid *g,const char *name)
{
    for(int d=0;d<g->ndim;++d) if(!strcmp(g->axes[d],name)) return d;
    return -1;
}
int ctco_choose(const char *where,const cotocoa_grid *g,const ctco_range *ranges,int count,ctco_selection *s,cotocoa_error *error)
{
    for(int d=0;d<3;++d) { s->low[d]=0; s->stride[d]=1; s->count[d]=d<g->ndim ? g->shape[d] : 1; s->fixed[d]=d>=g->ndim; }
    for(int i=0;i<count;++i) {
        const ctco_range *r=&ranges[i]; int d=axis_of(g,r->name);
        double low=r->low<0 ? r->low+(double)g->shape[d] : r->low,high=r->high<0 ? r->high+(double)g->shape[d] : r->high;
        if(low!=floor(low) || high!=floor(high) || low<0 || high<low || high>(double)(g->shape[d]-1))
            return ctco_fail(error,COTOCOA_INVALID,"connection %s: selection %s [%g, %g] is not within the grid points 0 to %lld",
                             where,r->name,r->low,r->high,(long long)(g->shape[d]-1));
        s->low[d]=(int64_t)low; s->stride[d]=r->stride; s->count[d]=((int64_t)high-(int64_t)low)/r->stride+1; s->fixed[d]=r->fixed;
    }
    return COTOCOA_OK;
}
static int64_t ceil_div(int64_t a,int64_t b) { return a>0 ? (a-1)/b+1 : 0; }
static int intersect(const cotocoa_grid *g,const ctco_selection *s,share *m)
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
    char reason[512];
    if(!ctco_check_source(c,COTOCOA_GRID,(const char (*)[64])g->axes,g->ndim,reason,sizeof(reason))) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s",c->name,reason);
    for(int d=0;d<3;++d) { e->needed_low[d]=INT64_MAX; e->needed_high[d]=-1; e->part_shape[d]=e->out_shape[d]=1; }
    e->dtype=x->dtype ? x->dtype : g->dtype;
    if(!x->dtype && g->dtype==COTOCOA_INT32 && (x->point_count || x->reduce>=CTCO_SUM)) e->dtype=COTOCOA_FLOAT64;
    if(x->point_count) { strcpy(out_axes[0],"point"); e->wire=COTOCOA_FLOAT64; return choose_points(ctx,e,g,error); }
    int rc=ctco_choose(c->name,g,x->ranges,x->range_count,&e->chosen,error); if(rc) return rc;
    if(x->reduce) {
        e->combine=x->reduce==CTCO_MEAN ? CTCO_SUM : x->reduce;
        for(int d=0;d<g->ndim && !x->over_count;++d) e->reduced[d]=1;
        for(int i=0;i<x->over_count;++i) e->reduced[axis_of(g,x->over[i])]=1;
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
            char reason[512];
            if(!ctco_check_watched(u,COTOCOA_GRID,(const char (*)[64])g->axes,g->ndim,reason,sizeof(reason))) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s",c->name,reason);
            if((rc=ctco_choose(c->name,g,u->ranges,u->range_count,&w->chosen,error))) return rc;
            intersect(g,&w->chosen,&w->mine); w->points=(double)w->chosen.count[0]*(double)w->chosen.count[1]*(double)w->chosen.count[2];
        }
    }
    return COTOCOA_OK;
}
static int column_of(const port *q,const char *name)
{ int j=0; while(j<q->column_count && strcmp(name,q->columns[j])) ++j; return j; }
int cotocoa_define_rows(cotocoa_context *ctx,const char *name,int columns,const char *const *names,int id_column,const char *time_unit,cotocoa_error *error)
{
    port *q=NULL;
    if(columns<1 || columns>COTOCOA_MAX_COLUMNS || !names || id_column>=columns)
        return ctco_fail(error,COTOCOA_INVALID,"define %s: needs 1 to %d columns",name ? name : "",COTOCOA_MAX_COLUMNS);
    int used=add_port(ctx,name,COTOCOA_ROWS,&q,error); if(used<=0) return used;
    q->column_count=columns; q->id_column=id_column<0 ? -1 : id_column;
    if(time_unit) snprintf(q->time_unit,64,"%s",time_unit);
    for(int i=0;i<columns;++i) snprintf(q->columns[i],64,"%s",names[i]);
    struct ctco_exports *x=ctx->exports; int number=x->port_count-1;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i]; ctco_connection *c=connection_of(ctx,e); ctco_extract *t=&c->extract;
        char reason[512]; int suits=1;
        for(int k=0;k<e->watch_count && suits;++k)
            if(e->watches[k].port==number) suits=ctco_check_watched(&t->trigger->quantities[k],COTOCOA_ROWS,(const char (*)[64])q->columns,columns,reason,sizeof(reason));
        if(e->port==number && suits) suits=ctco_check_source(c,COTOCOA_ROWS,(const char (*)[64])q->columns,columns,reason,sizeof(reason));
        if(!suits) return ctco_fail(error,COTOCOA_INVALID,"connection %s: %s",c->name,reason);
        if(e->port!=number) continue;
        e->contributes=1; e->dtype=e->wire=t->dtype ? t->dtype : COTOCOA_FLOAT64;
        e->column_count=t->column_count ? t->column_count : columns; e->id_output=-1;
        for(int k=0;k<e->column_count;++k) {
            int j=t->column_count ? column_of(q,t->columns[k]) : k;
            e->columns[k]=j;
            if(j==q->id_column) e->id_output=k;
        }
        for(int k=0;t->where && k<t->where->term_count;++k) {
            ctco_term *w=&t->where->terms[k]; if(w->op<CTCO_AND) w->subject=column_of(q,w->name);
        }
        for(int k=0;k<t->range_count;++k) e->range_column[k]=column_of(q,t->ranges[k].name);
        char out_axes[3][64]={"row","column",""};
        e->out_ndim=2; e->out_shape[1]=e->column_count; e->out_shape[2]=1;
        build_definition(ctx,e,q,out_axes);
    }
    return COTOCOA_OK;
}
/* Before the first step: every extraction must have found its port. */
int ctco_check_ports(cotocoa_context *ctx,struct ctco_exports *x,cotocoa_error *error)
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
#endif
