/* Data export: a rank packs its share of a grid, and its part of what the triggers watch. */
#include "cotocoa_export_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <stdlib.h>

typedef uint64_t ANY_TYPE word8;
typedef uint32_t ANY_TYPE word4;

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
void ctco_fold_line(double *to,int into,int op,const char *from,int dtype,int64_t stride,int64_t n)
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
static void walk(const ctco_selection *s,const share *m,const int *reduced,int op,int wire,const cotocoa_array_view *a,const int64_t *origin,char *to)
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
        ctco_fold_line(sum+j*part[y]+k*part[z],part[x]!=0,op,base+j*from[y]+k*from[z],a->dtype,from[x],n[x]);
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
    int number,rc=ctco_ready(ctx,name,&number,error); if(rc) return rc;
    struct ctco_exports *x=ctx->exports; port *q=&x->ports[number];
    if(!q->used) return COTOCOA_OK;
    if(q->form!=COTOCOA_GRID || !o) return ctco_fail(error,COTOCOA_INVALID,"publish %s: needs a grid port and a step",name);
    if(o->has_time && !isfinite(o->time)) return ctco_fail(error,COTOCOA_INVALID,"publish %s: non-finite time",name);
    ctco_exports_progress(ctx);
    int checked=0;
    for(int i=0;i<x->count;++i) {
        export *e=&x->list[i];
        int data=e->port==number,watched=watches_port(e,number),owns=data && e->contributes;
        if((!data && !watched) || !ctco_activate(ctx,e,o->step)) continue;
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
            ctco_slot *s=ctco_frame_slot(ctx,e);
            if(e->contributes) pack(e,a,o->offset,s->buffer);
            ctco_frame_done(ctx,e,o);
        } else ctco_start_trigger(ctx,e);
    }
    return COTOCOA_OK;
}
#endif
