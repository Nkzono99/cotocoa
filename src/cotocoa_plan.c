#define _POSIX_C_SOURCE 200809L
#include "cotocoa_plan.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WORDS 72

size_t ctco_itemsize(int dtype)
{
    return dtype==COTOCOA_FLOAT64 || dtype==COTOCOA_INT64 ? 8 :
        (dtype==COTOCOA_FLOAT32 || dtype==COTOCOA_INT32 ? 4 : 0);
}

static int name(const char *text)
{
    if(!*text || strlen(text)>63) return 0;
    for(size_t i=0;text[i];++i) {
        unsigned char c=(unsigned char)text[i];
        if(!(c=='_' || (c>='a' && c<='z') || (c>='A' && c<='Z') ||
             (i && ((c>='0' && c<='9') || c=='-')))) return 0;
    }
    return 1;
}
static int copy_name(char *out,const char *text)
{ if(!name(text)) return 0; strcpy(out,text); return 1; }
static int integer(const char *text,int64_t low,int64_t high,int64_t *out)
{
    char *end; errno=0; long long v=strtoll(text,&end,10);
    if(errno || end==text || *end || v<low || v>high) return 0;
    *out=v; return 1;
}
static int count(const char *text,int high,int *out)
{ int64_t v; if(!integer(text,1,high,&v)) return 0; *out=(int)v; return 1; }
static int real(const char *text,double *out)
{ char *end; *out=strtod(text,&end); return end!=text && !*end && isfinite(*out); }
static int one_of(const char *text,const char *const *names,int n)
{ for(int i=0;i<n;++i) if(!strcmp(text,names[i])) return i+1; return 0; }
static const char *const reductions[]={"min","max","sum","mean"};

/* The first integer that is not below a bound, or the last one that is not above it. */
static int64_t whole(const char *text,double v,int up)
{
    int64_t exact; if(integer(text,INT64_MIN,INT64_MAX,&exact)) return exact;
    v=up ? ceil(v) : floor(v);
    return v>=9223372036854775807.0 ? INT64_MAX : (v<=-9223372036854775808.0 ? INT64_MIN : (int64_t)v);
}
static int range(char **w,int n,ctco_range *ranges,int *used,int capacity)
{
    if(*used==capacity || n<3 || n>5) return 0;
    ctco_range *r=&ranges[*used]; r->stride=1; r->fixed=n==3;
    if(!copy_name(r->name,w[1]) || !real(w[2],&r->low) || !real(w[n==3 ? 2 : 3],&r->high) ||
       (n==5 && !integer(w[4],1,INT64_MAX,&r->stride))) return 0;
    r->first=whole(w[2],r->low,1); r->last=whole(w[n==3 ? 2 : 3],r->high,0);
    for(int i=0;i<*used;++i) if(!strcmp(r->name,ranges[i].name)) return 0;
    ++*used; return 1;
}
static int find_program(const ctco_plan *p,const char *text)
{
    for(int i=0;i<p->program_count;++i) if(!strcmp(p->programs[i].name,text)) return i;
    return -1;
}
/* One line that describes a connection; 0 if it is not valid. */
static int connection_line(ctco_plan *p,ctco_connection *c,char **w,int n,const char *rest)
{
    ctco_extract *x=&c->extract; const char *key=w[0];
    if(!strcmp(key,"from")) return n==3 && (c->producer=find_program(p,w[1]))>=0 && copy_name(c->source_port,w[2]);
    if(!strcmp(key,"to")) return n==3 && (c->consumer=find_program(p,w[1]))>=0 && copy_name(c->target_port,w[2]);
    if(!strcmp(key,"task")) { c->kind=CTCO_TASK; return n==1; }
    if(!strcmp(key,"latest")) { c->delivery=CTCO_LATEST; return n==1; }
    if(!strcmp(key,"slots")) return n==2 && count(w[1],4094,&c->slots);
    if(!strcmp(key,"axes")) {
        if(n<2 || n>4) return 0;
        for(int d=1;d<n;++d) if(!copy_name(c->axes[d-1],w[d])) return 0;
        return 1;
    }
    if(!strcmp(key,"units") || !strcmp(key,"time_unit")) {
        if(n<2 || strlen(rest)>63) return 0;
        strcpy(key[0]=='u' ? c->units : c->time_unit,rest); return 1;
    }
    x->given=1;
    if(!strcmp(key,"every")) return n==2 && integer(w[1],1,INT64_MAX,&x->every);
    if(!strcmp(key,"start")) return n==2 && integer(w[1],INT64_MIN,INT64_MAX,&x->start);
    if(!strcmp(key,"stop")) return n==2 && integer(w[1],INT64_MIN,INT64_MAX,&x->stop);
    if(!strcmp(key,"sample")) return n==2 && integer(w[1],1,INT64_MAX,&x->sample);
    if(!strcmp(key,"dtype")) {
        static const char *const types[]={"float64","float32"};
        return n==2 && (x->dtype=one_of(w[1],types,2))!=0;
    }
    if(!strcmp(key,"select")) return range(w,n,x->ranges,&x->range_count,COTOCOA_MAX_COLUMNS);
    if(!strcmp(key,"trigger_select")) return range(w,n,x->trigger_ranges,&x->trigger_range_count,3);
    if(!strcmp(key,"reduce")) {
        if(n<2 || n>5 || x->reduce || !(x->reduce=one_of(w[1],reductions,4))) return 0;
        for(int i=2;i<n;++i) if(!copy_name(x->over[x->over_count++],w[i])) return 0;
        return 1;
    }
    if(!strcmp(key,"point")) {
        if(n<2 || n>4 || (x->point_ndim && x->point_ndim!=n-1) || x->point_count==COTOCOA_MAX_POINTS) return 0;
        if(x->point_count%256==0) {
            void *grown=realloc(x->points,(size_t)(x->point_count+256)*sizeof(*x->points));
            if(!grown) return 0;
            x->points=grown;
        }
        double *q=x->points[x->point_count]; q[0]=q[1]=q[2]=0; x->point_ndim=n-1;
        for(int d=1;d<n;++d) if(!real(w[d],&q[d-1])) return 0;
        ++x->point_count; return 1;
    }
    if(!strcmp(key,"columns")) {
        if(n<2 || n>COTOCOA_MAX_COLUMNS+1 || x->column_count) return 0;
        for(int i=1;i<n;++i) if(!copy_name(x->columns[x->column_count++],w[i])) return 0;
        return 1;
    }
    if(!strcmp(key,"trigger")) {
        static const char *const sides[]={"above","below"};
        return n==5 && copy_name(x->trigger_port,w[1]) && (x->trigger_reduce=one_of(w[2],reductions,4)) &&
            (x->trigger=one_of(w[3],sides,2)) && real(w[4],&x->threshold);
    }
    return 0;
}
/* What only holds for the plan as a whole. Returns the reason if it is not valid. */
static const char *validate(ctco_plan *p)
{
    int produces[COTOCOA_MAX_PROGRAMS]={0},consumes[COTOCOA_MAX_PROGRAMS]={0};
    for(int i=0;i<p->connection_count;++i) {
        ctco_connection *c=&p->connections[i]; ctco_extract *x=&c->extract;
        if(!c->source_port[0] || !c->target_port[0]) return "a connection needs `from` and `to`";
        produces[c->producer]=consumes[c->consumer]=1;
        if(c->kind==CTCO_TASK && (c->delivery!=CTCO_ALL || x->given)) return "a task connection delivers every array as it was submitted";
        if(c->delivery==CTCO_LATEST && c->slots<2) return "latest needs at least two slots";
        if(x->trigger && c->slots<2) return "trigger needs at least two slots";
        if(x->stop<x->start) return "stop is before start";
        if(x->point_count && (x->range_count || x->reduce || x->column_count)) return "points cannot be combined with select, reduce or columns";
        if(x->trigger_range_count && !x->trigger) return "trigger_select needs a trigger";
        for(int j=0;j<i;++j) {
            ctco_connection *b=&p->connections[j];
            if(!strcmp(c->name,b->name)) return "two connections have the same name";
            if(c->producer==b->producer && !strcmp(c->source_port,b->source_port) &&
               (c->kind==CTCO_TASK || b->kind==CTCO_TASK)) return "a task port has one destination";
        }
    }
    for(int i=0;i<p->program_count;++i) {
        ctco_program *a=&p->programs[i];
        if(produces[i]==consumes[i]) return produces[i] ? "a program cannot both send and receive" : "a program has no connection";
        a->role=produces[i] ? CTCO_PRODUCER : CTCO_CONSUMER;
        if(a->group_size && (!a->ranks || a->ranks%a->group_size)) return "ranks must be a multiple of the group size";
        if(a->group_size && a->group_size!=a->ranks) {
            if(a->role==CTCO_PRODUCER) return "a sending program is one group";
            for(int k=0;k<p->connection_count;++k)
                if(p->connections[k].consumer==i && p->connections[k].kind!=CTCO_TASK) return "several groups need task connections only";
        }
    }
    return NULL;
}
void ctco_plan_free(ctco_plan *p)
{
    for(int i=0;i<p->connection_count;++i) free(p->connections[i].extract.points);
    free(p->connections); p->connections=NULL; p->connection_count=0;
}
int ctco_plan_parse(const char *text,ctco_plan *p,cotocoa_error *error)
{
    memset(p,0,sizeof(*p));
    ctco_connection *c=NULL; const char *reason="not a CoToCoA plan"; int number=0;
    char line[4096],shown[160]="";
    while(text && *text) {
        size_t length=strcspn(text,"\n"); ++number;
        if(length>=sizeof(line)) { reason="line too long"; goto bad; }
        memcpy(line,text,length); line[length]='\0';
        text+=length+(text[length]=='\n'); snprintf(shown,sizeof(shown),"%.150s",line);
        char *rest=line+strcspn(line," "); while(*rest==' ') ++rest;
        char value[4096]; strcpy(value,rest);
        char *w[MAX_WORDS],*state=NULL; int n=0;
        for(char *t=strtok_r(line," ",&state);t;t=strtok_r(NULL," ",&state)) { if(n==MAX_WORDS) { reason="too many words"; goto bad; } w[n++]=t; }
        if(number==1) { if(n!=2 || strcmp(w[0],"COTOCOA_PLAN") || strcmp(w[1],"1")) goto bad; continue; }
        if(!n) continue;
        reason="invalid line";
        if(!strcmp(w[0],"timeout")) { if(n!=2 || !real(w[1],&p->timeout) || p->timeout<0) goto bad; }
        else if(!strcmp(w[0],"program")) {
            ctco_program *a=&p->programs[p->program_count];
            if(n<2 || n>4 || p->program_count==COTOCOA_MAX_PROGRAMS || find_program(p,w[1])>=0 || !copy_name(a->name,w[1]) ||
               (n>2 && !count(w[2],INT_MAX,&a->ranks)) || (n>3 && !count(w[3],INT_MAX,&a->group_size))) goto bad;
            ++p->program_count;
        } else if(!strcmp(w[0],"connection")) {
            if(n!=2 || p->connection_count==COTOCOA_MAX_CONNECTIONS) goto bad;
            ctco_connection *grown=realloc(p->connections,(size_t)(p->connection_count+1)*sizeof(*grown));
            if(!grown) { reason="out of memory"; goto bad; }
            p->connections=grown; c=&grown[p->connection_count++]; memset(c,0,sizeof(*c));
            c->slots=2; c->extract.every=1; c->extract.sample=1; c->extract.stop=INT64_MAX;
            if(!copy_name(c->name,w[1])) goto bad;
        } else if(!c || !connection_line(p,c,w,n,value)) goto bad;
    }
    if(!number) goto bad;
    number=0; reason=p->connection_count ? validate(p) : "no connection";
    if(!reason) return COTOCOA_OK;
bad:
    if(error) {
        error->code=COTOCOA_INVALID;
        if(number) snprintf(error->message,sizeof(error->message),"plan line %d, \"%s\": %s",number,shown,reason);
        else snprintf(error->message,sizeof(error->message),"plan: %s",reason);
    }
    ctco_plan_free(p); return COTOCOA_INVALID;
}
