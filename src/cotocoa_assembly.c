/* Local assembly of the arrays that the ranks of one stream sent for a step. */
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int64_t offset[3], shape[3]; } box;
typedef struct pending_frame {
    cotocoa_metadata metadata;
    box *boxes;             /* of each source rank */
    void **shards;          /* copies; NULL: not arrived */
    int count;
    int64_t extent[3];
    struct pending_frame *next;
} pending_frame;
struct cotocoa_assembler {
    int capacity, pending, sources;
    uint64_t max_bytes;
    cotocoa_metadata first;
    int64_t *last_steps;    /* of each source rank; valid if have_steps */
    unsigned char *have_steps;
    box *verified;          /* the decomposition of the last frame, known to be sound */
    pending_frame *frames;
};
static int invalid(cotocoa_error *e,const char *text)
{ return ctco_fail(e,COTOCOA_INVALID,"assembler: %s",text); }
static void free_pending(pending_frame *p)
{
    for(int r=0;p->shards && r<p->metadata.source_count;++r) free(p->shards[r]);
    free(p->boxes); free(p->shards); free(p);
}
int cotocoa_assembler_create(int capacity,uint64_t max_bytes,cotocoa_assembler **out,cotocoa_error *e)
{
    if(!out) return invalid(e,"missing output");
    *out=NULL;
    if(capacity<1 || capacity>1024 || !max_bytes || max_bytes>SIZE_MAX)
        return invalid(e,"require 1..1024 pending steps and a positive frame byte limit");
    cotocoa_assembler *a=calloc(1,sizeof(*a));
    if(!a) return ctco_fail(e,COTOCOA_MEMORY,"assembler: allocation failed");
    a->capacity=capacity; a->max_bytes=max_bytes; *out=a;
    return COTOCOA_OK;
}
static int overlap(const box *a,const box *b)
{
    for(int d=0;d<3;++d) if(a->offset[d]>=b->offset[d]+b->shape[d] || b->offset[d]>=a->offset[d]+a->shape[d]) return 0;
    return 1;
}
/* All shards are there: do they tile the frame? */
static const char *check_tiles(cotocoa_assembler *a,const box *boxes,const int64_t *extent)
{
    uint64_t volume=0;
    if(memcmp(boxes,a->verified,(size_t)a->sources*sizeof(box)))
        for(int r=0;r<a->sources;++r) for(int s=0;s<r;++s) if(overlap(&boxes[r],&boxes[s])) return "overlapping shards";
    for(int r=0;r<a->sources;++r) volume+=(uint64_t)(boxes[r].shape[0]*boxes[r].shape[1]*boxes[r].shape[2]);
    return volume==(uint64_t)(extent[0]*extent[1]*extent[2]) ? NULL : "all sources arrived but the global frame has holes";
}
void ctco_place(char *frame,const int64_t *whole,const int64_t *offset,const int64_t *shape,const char *part,size_t unit)
{
    size_t row=(size_t)shape[0]*unit;
    for(int64_t k=0;k<shape[2];++k) for(int64_t j=0;j<shape[1];++j,part+=row)
        memcpy(frame+(size_t)(((k+offset[2])*whole[1]+j+offset[1])*whole[0]+offset[0])*unit,part,row);
}
static cotocoa_message *assemble(cotocoa_assembler *a,pending_frame *p)
{
    size_t unit=ctco_itemsize(p->metadata.dtype); const int64_t *g=p->extent;
    cotocoa_message *m=calloc(1,sizeof(*m));
    if(m && !(m->data=malloc((size_t)(g[0]*g[1]*g[2])*unit))) { free(m); m=NULL; }
    if(!m) return NULL;
    m->completed=1; m->metadata=p->metadata;
    m->metadata.source_rank=-1; m->metadata.sequence=0;
    for(int d=0;d<3;++d) { m->metadata.shape[d]=m->metadata.global_shape[d]=g[d]; m->metadata.offset[d]=0; }
    for(int r=0;r<a->sources;++r) {
        const box *b=&p->boxes[r]; ctco_place(m->data,g,b->offset,b->shape,p->shards[r],unit);
    }
    memcpy(a->verified,p->boxes,(size_t)a->sources*sizeof(box));
    return m;
}
int cotocoa_assembler_push(cotocoa_assembler *a,const cotocoa_message *shard,cotocoa_message **out,cotocoa_error *e)
{
    if(!a || !shard || !out || !shard->data) return invalid(e,"missing assembler, shard or output");
    *out=NULL;
    const cotocoa_metadata *m=&shard->metadata; int r=m->source_rank,n=m->source_count;
    size_t unit=ctco_itemsize(m->dtype); uint64_t elements=1,limit=a->max_bytes/(unit ? unit : 1);
    if(m->form!=COTOCOA_ARRAY) return invalid(e,"a published frame is already whole");
    if(m->kind!=COTOCOA_STREAM || m->delivery!=COTOCOA_ALL || !unit || m->ndim<1 || m->ndim>3 || r<0 || r>=n)
        return invalid(e,"requires a stream that delivers everything");
    if(a->sources && (a->first.connection_id!=m->connection_id || a->first.dtype!=m->dtype || a->first.ndim!=m->ndim || a->sources!=n))
        return invalid(e,"connection, type or dimensions differ from the first shard");
    if(a->sources && a->have_steps[r] && m->step<=a->last_steps[r]) return invalid(e,"duplicate or decreasing step from source rank");
    pending_frame **link=&a->frames;
    while(*link && (*link)->metadata.step!=m->step) link=&(*link)->next;
    pending_frame *p=*link;
    if(p && (p->metadata.has_time!=m->has_time || (m->has_time && p->metadata.time!=m->time))) return invalid(e,"shards of a step have different times");
    if(p && memcmp(p->metadata.global_shape,m->global_shape,sizeof(m->global_shape))) return invalid(e,"shards of a step have different global shapes");
    box b; int64_t extent[3];
    for(int d=0;d<3;++d) {
        int64_t whole=d<m->ndim ? m->global_shape[d] : 0;
        b.offset[d]=d<m->ndim ? m->offset[d] : 0; b.shape[d]=d<m->ndim ? m->shape[d] : 1;
        if(b.offset[d]<0 || b.shape[d]<1 || b.offset[d]>INT64_MAX-b.shape[d] || whole<0 || (whole && b.offset[d]+b.shape[d]>whole))
            return invalid(e,"invalid shape or offset");
        extent[d]=whole ? whole : b.offset[d]+b.shape[d];
        if(p && p->extent[d]>extent[d]) extent[d]=p->extent[d];
        if((uint64_t)extent[d]>limit/elements) return invalid(e,"the frame exceeds max_frame_bytes");
        elements*=(uint64_t)extent[d];
    }
    if(!p && a->pending==a->capacity) return invalid(e,"pending step capacity exceeded; finish older frames first");
    if(!a->sources) {
        a->last_steps=calloc((size_t)n,sizeof(int64_t)); a->have_steps=calloc((size_t)n,1); a->verified=calloc((size_t)n,sizeof(box));
        if(!a->last_steps || !a->have_steps || !a->verified) {
            free(a->last_steps); free(a->have_steps); free(a->verified); a->last_steps=NULL; a->have_steps=NULL; a->verified=NULL;
            return ctco_fail(e,COTOCOA_MEMORY,"assembler: allocation failed");
        }
        a->first=*m; a->sources=n;
    }
    int fresh=!p; size_t bytes=(size_t)(b.shape[0]*b.shape[1]*b.shape[2])*unit; void *copy=malloc(bytes);
    if(!p && (p=calloc(1,sizeof(*p)))) {
        p->metadata=*m; p->boxes=calloc((size_t)n,sizeof(box)); p->shards=calloc((size_t)n,sizeof(void *));
    }
    if(!copy || !p || !p->boxes || !p->shards) {
        free(copy); if(p && fresh) free_pending(p);
        return ctco_fail(e,COTOCOA_MEMORY,"assembler: allocation failed");
    }
    memcpy(copy,shard->data,bytes); p->boxes[r]=b; p->shards[r]=copy;
    if(p->count+1==n) {
        const char *reason=check_tiles(a,p->boxes,extent);
        if(!reason) { memcpy(p->extent,extent,sizeof(extent)); if(!(*out=assemble(a,p))) reason="allocation failed for the frame"; }
        if(reason) {    /* the shard was not taken */
            memset(&p->boxes[r],0,sizeof(box)); free(copy); p->shards[r]=NULL; if(fresh) free_pending(p);
            return invalid(e,reason);
        }
    }
    memcpy(p->extent,extent,sizeof(extent)); ++p->count;
    a->have_steps[r]=1; a->last_steps[r]=m->step;
    if(fresh) { p->next=NULL; *link=p; ++a->pending; }
    if(*out) { *link=p->next; --a->pending; free_pending(p); }
    return COTOCOA_OK;
}
int cotocoa_assembler_finish(cotocoa_assembler *a,cotocoa_error *e)
{
    if(!a) return invalid(e,"missing assembler");
    if(a->pending) return ctco_fail(e,COTOCOA_STATE,"assembler: %d unfinished step(s); step %lld has %d/%d sources",
        a->pending,(long long)a->frames->metadata.step,a->frames->count,a->sources);
    return COTOCOA_OK;
}
void cotocoa_assembler_release(cotocoa_assembler *a)
{
    if(!a) return;
    while(a->frames) { pending_frame *p=a->frames; a->frames=p->next; free_pending(p); }
    free(a->last_steps); free(a->have_steps); free(a->verified); free(a);
}
#endif
