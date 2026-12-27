#define _POSIX_C_SOURCE 200809L
#include "cotocoa_plan.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WORDS 72

int ctco_fail(cotocoa_error *error,int code,const char *format,...)
{
    if(error) {
        va_list args;
        error->code=code;
        va_start(args,format);
        vsnprintf(error->message,sizeof(error->message),format,args);
        va_end(args);
    }
    return code;
}

size_t ctco_itemsize(int dtype)
{
    return dtype==COTOCOA_FLOAT64 || dtype==COTOCOA_INT64 ? 8 :
        (dtype==COTOCOA_FLOAT32 || dtype==COTOCOA_INT32 ? 4 : 0);
}

int ctco_is_name(const char *text)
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
{ if(!ctco_is_name(text)) return 0; strcpy(out,text); return 1; }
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

/* The integers next to a number: the last one that is not above it, the first one that is not below it.
 * -1 or 1 if the number is below or above all of them. */
static int around(const char *text,int64_t *below,int64_t *above)
{
    char *end; errno=0; long long n=strtoll(text,&end,10);
    if(end!=text && !*end) { *below=*above=n; return errno ? (n<0 ? -1 : 1) : 0; }
    double v=strtod(text,NULL),limit=9223372036854775808.0;
    if(v>=limit || v<-limit) return v>0 ? 1 : -1;
    *below=(int64_t)floor(v); *above=(int64_t)ceil(v); return 0;
}
static int range(char **w,int n,ctco_range *ranges,int *used,int capacity)
{
    if(*used==capacity || n<3 || n>5) return 0;
    ctco_range *r=&ranges[*used]; r->stride=1; r->fixed=n==3;
    if(!copy_name(r->name,w[1]) || !real(w[2],&r->low) || !real(w[n==3 ? 2 : 3],&r->high) ||
       (n==5 && !integer(w[4],1,INT64_MAX,&r->stride))) return 0;
    int64_t unused; int low=around(w[2],&unused,&r->first),high=around(w[n==3 ? 2 : 3],&r->last,&unused);
    if(low<0) r->first=INT64_MIN;
    if(high>0) r->last=INT64_MAX;
    if(low>0 || high<0) { r->first=INT64_MAX; r->last=INT64_MIN; }
    for(int i=0;i<*used;++i) if(!strcmp(r->name,ranges[i].name)) return 0;
    ++*used; return 1;
}
/* A condition, by recursive descent. `at` moves behind what was read; 0 means that it is not valid. */
typedef struct { const char *at; ctco_condition *to; int trigger, depth; const char *reason; } reader;
static int in_name(char c) { return c=='_' || (c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9'); }
static void skip_blanks(reader *r) { while(*r->at==' ') ++r->at; }
static int token(reader *r,const char *text)
{
    skip_blanks(r); size_t n=strlen(text);
    if(strncmp(r->at,text,n) || (in_name(*text) && in_name(r->at[n]))) return 0;
    r->at+=n; return 1;
}
static int take(reader *r,size_t n,char *out)
{ if(!n || n>63) return 0; memcpy(out,r->at,n); out[n]='\0'; r->at+=n; return 1; }
static size_t digits(const char *text) { size_t n=0; while(text[n]>='0' && text[n]<='9') ++n; return n; }
static int number(reader *r,char *out)
{
    skip_blanks(r); const char *p=r->at; double v;
    p+=*p=='-' || *p=='+';
    size_t whole=digits(p),part=p[whole]=='.' ? digits(p+whole+1) : 0;
    if(!whole && !part) return 0;
    p+=whole; if(*p=='.') p+=1+part;
    if(*p=='e' || *p=='E') { int sign=p[1]=='-' || p[1]=='+'; size_t n=digits(p+1+sign); if(n) p+=1+sign+n; }
    if(in_name(*p) || *p=='.') return 0;
    const char *from=r->at;
    if(take(r,(size_t)(p-from),out) && real(out,&v)) return 1;
    r->at=from; return 0;
}
static int identifier(reader *r,char *out)
{
    skip_blanks(r); size_t n=0; while(in_name(r->at[n])) ++n;
    return take(r,n,out) && ctco_is_name(out) && strcmp(out,"and") && strcmp(out,"or") && strcmp(out,"not");
}
static int comparator(reader *r)
{
    static const char *const signs[]={"==","!=","<=",">=","<",">"};
    for(int i=0;i<6;++i) if(token(r,signs[i])) return i+1;
    return 0;
}
static int refuse(reader *r,const char *reason) { r->reason=reason; return 0; }
static ctco_term *term(reader *r,int op)
{ ctco_term *t=&r->to->terms[r->to->term_count++]; t->op=op; return t; }
/* The operand is on top of the stack. Two of them cancel, so that there is room for all. */
static void negate(reader *r)
{ if(r->to->terms[r->to->term_count-1].op==CTCO_NOT) --r->to->term_count; else term(r,CTCO_NOT); }
static int compare(reader *r,const char *name,int subject,int op,const char *text)
{
    if(r->to->comparison_count++==COTOCOA_MAX_COMPARISONS) return refuse(r,"a condition has at most 64 comparisons");
    ctco_term *t=term(r,op); strcpy(t->name,name); t->subject=subject; real(text,&t->value);
    int64_t below=0,above=0; int side=around(text,&below,&above);
    t->first=INT64_MIN; t->last=INT64_MAX;
    int none=0;     /* no integer is on this side */
    if(op==CTCO_NOT_BELOW || op==CTCO_EQUAL || op==CTCO_DIFFERENT) { if(side) none=side>0 || op!=CTCO_NOT_BELOW; else t->first=above; }
    if(op==CTCO_NOT_ABOVE || op==CTCO_EQUAL || op==CTCO_DIFFERENT) { if(side) none|=side<0 || op!=CTCO_NOT_ABOVE; else t->last=below; }
    if(op==CTCO_ABOVE) { if(side || below==INT64_MAX) none=side>=0; else t->first=below+1; }
    if(op==CTCO_BELOW) { if(side || above==INT64_MIN) none=side<=0; else t->last=above-1; }
    if(none) { t->first=INT64_MAX; t->last=INT64_MIN; }
    return 1;
}
/* REDUCTION(PORT, AXIS=VALUE, AXIS=[LOW, HIGH, STRIDE]) */
static int quantity(reader *r,int *subject)
{
    ctco_quantity q; ctco_condition *c=r->to; char w[5][64]; memset(&q,0,sizeof(q));
    if(!identifier(r,w[0]) || !(q.reduce=one_of(w[0],reductions,4)) || !token(r,"(") || !identifier(r,q.port)) return 0;
    while(token(r,",")) {
        char *words[5]; int n=2;
        for(int i=0;i<5;++i) words[i]=w[i];
        if(!identifier(r,w[1]) || !token(r,"=")) return 0;
        if(token(r,"[")) {
            do if(n==5 || !number(r,w[n++])) return 0; while(token(r,","));
            if(n<4 || !token(r,"]")) return 0;
        } else if(!number(r,w[n++])) return 0;
        if(!range(words,n,q.ranges,&q.range_count,3)) return 0;
    }
    if(!token(r,")")) return 0;
    for(*subject=0;*subject<c->quantity_count;++*subject) if(!memcmp(&q,&c->quantities[*subject],sizeof(q))) return 1;
    if(c->quantity_count==COTOCOA_MAX_QUANTITIES) return refuse(r,"a trigger has at most 16 different quantities");
    memcpy(&c->quantities[c->quantity_count++],&q,sizeof(q)); return 1;
}
/* SUBJECT op NUMBER, NUMBER op SUBJECT or NUMBER op SUBJECT op NUMBER */
static int comparison(reader *r)
{
    static const int mirrored[]={0,CTCO_EQUAL,CTCO_DIFFERENT,CTCO_NOT_BELOW,CTCO_NOT_ABOVE,CTCO_ABOVE,CTCO_BELOW};
    char left[64],name[64]="",right[64]; int before=0,after,subject=0;
    if(number(r,left) && !(before=comparator(r))) return 0;
    if(!(r->trigger ? quantity(r,&subject) : identifier(r,name))) return 0;
    after=comparator(r);
    if((after ? !number(r,right) : !before) || (before && after && (before==CTCO_DIFFERENT || after==CTCO_DIFFERENT))) return 0;
    if(before && !compare(r,name,subject,mirrored[before],left)) return 0;
    if(after && !compare(r,name,subject,after,right)) return 0;
    if(before && after) term(r,CTCO_AND);
    return 1;
}
static int either(reader *r);
static int single(reader *r)
{
    int inverted=0; while(token(r,"not")) inverted^=1;
    if(token(r,"(")) {
        if(++r->depth>COTOCOA_MAX_COMPARISONS) return refuse(r,"a condition has at most 64 parentheses in each other");
        if(!either(r) || !token(r,")")) return 0;
        --r->depth;
    } else if(!comparison(r)) return 0;
    if(inverted) negate(r);
    return 1;
}
static int both(reader *r)
{
    if(!single(r)) return 0;
    while(token(r,"and")) { if(!single(r)) return 0; term(r,CTCO_AND); }
    return 1;
}
static int either(reader *r)
{
    if(!both(r)) return 0;
    while(token(r,"or")) { if(!both(r)) return 0; term(r,CTCO_OR); }
    return 1;
}
/* The reason if the text is not valid, otherwise NULL. */
static const char *condition(const char *text,int trigger,ctco_condition **out)
{
    if(*out) return "given twice";
    if(!(*out=calloc(1,sizeof(**out)))) return "out of memory";
    reader r={text,*out,trigger,0,trigger ? "not a condition such as `max(rho, z=[0, 4]) > 3 and not min(phi) < -1`" :
                                            "not a selection such as `vz > 0 and not (x < 10 or x > 50)`"};
    if(either(&r)) { skip_blanks(&r); if(!*r.at) return NULL; }
    return r.reason;
}
static int find_program(const ctco_plan *p,const char *text)
{
    for(int i=0;i<p->program_count;++i) if(!strcmp(p->programs[i].name,text)) return i;
    return -1;
}
/* One line that describes a connection; 0 if it is not valid. */
static int connection_line(ctco_plan *p,ctco_connection *c,char **w,int n,const char *rest,const char **reason)
{
    ctco_extract *x=&c->extract; const char *key=w[0];
    if(!strcmp(key,"from")) return n==3 && (c->producer=find_program(p,w[1]))>=0 && copy_name(c->source_port,w[2]);
    if(!strcmp(key,"to")) return n==3 && (c->consumer=find_program(p,w[1]))>=0 && copy_name(c->target_port,w[2]);
    if(!strcmp(key,"task")) { c->kind=CTCO_TASK; return n==1; }
    if(!strcmp(key,"input")) { c->kind=CTCO_INPUT; return n==1; }
    if(!strcmp(key,"ahead")) return n==2 && integer(w[1],0,COTOCOA_MAX_AHEAD,&c->ahead);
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
    x->given|=1;
    if(!strcmp(key,"every")) return n==2 && integer(w[1],1,INT64_MAX,&x->every);
    if(!strcmp(key,"select")) return range(w,n,x->ranges,&x->range_count,COTOCOA_MAX_COLUMNS);
    x->given|=2;
    if(!strcmp(key,"start")) return n==2 && integer(w[1],INT64_MIN,INT64_MAX,&x->start);
    if(!strcmp(key,"stop")) return n==2 && integer(w[1],INT64_MIN,INT64_MAX,&x->stop);
    if(!strcmp(key,"sample")) return n==2 && integer(w[1],1,INT64_MAX,&x->sample);
    if(!strcmp(key,"dtype")) {
        static const char *const types[]={"float64","float32"};
        return n==2 && (x->dtype=one_of(w[1],types,2))!=0;
    }
    if(!strcmp(key,"where")) return !(*reason=condition(rest,0,&x->where));
    if(!strcmp(key,"trigger")) return !(*reason=condition(rest,1,&x->trigger));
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
    return 0;
}
/* What only holds for the plan as a whole. Returns the reason if it is not valid. */
static const char *validate(ctco_plan *p)
{
    int produces[COTOCOA_MAX_PROGRAMS]={0},consumes[COTOCOA_MAX_PROGRAMS]={0};
    for(int i=0;i<p->connection_count;++i) {
        ctco_connection *c=&p->connections[i]; ctco_extract *x=&c->extract; p->failure.connection=i+1;
        if(!c->source_port[0] || !c->target_port[0]) return "a connection needs `from` and `to`";
        if(c->ahead && c->kind!=CTCO_INPUT) return "ahead is for an input";
        if(c->kind==CTCO_INPUT) {
            if(c->delivery!=CTCO_ALL || (x->given&2)) return "an input takes no option but every, ahead and a selection of ranges";
            for(int k=0;k<x->range_count;++k) {
                const ctco_range *r=&x->ranges[k];
                if(r->stride!=1 || r->low!=(double)r->first || r->high!=(double)r->last) return "the selection of an input takes a grid point or [low, high] for each axis, without a stride";
            }
            /* The program that uses the value asks for it, so that a program still either sends or receives. */
            int asks=c->consumer; char port[64];
            c->consumer=c->producer; c->producer=asks;
            memcpy(port,c->target_port,64); memcpy(c->target_port,c->source_port,64); memcpy(c->source_port,port,64);
            c->slots=(int)(c->ahead/x->every)+2;
        }
        produces[c->producer]=consumes[c->consumer]=1;
        if(c->kind==CTCO_TASK && (c->delivery!=CTCO_ALL || x->given)) return "a task connection delivers every array as it was submitted";
        if(c->delivery==CTCO_LATEST && c->slots<2) return "latest needs at least two slots";
        if(x->trigger && c->slots<2) return "trigger needs at least two slots";
        if(x->stop<x->start) return "stop is before start";
        if(x->point_count && (x->range_count || x->where || x->reduce || x->column_count)) return "points cannot be combined with select, reduce or columns";
        for(int j=0;j<i;++j) {
            ctco_connection *b=&p->connections[j];
            if(!strcmp(c->name,b->name)) return "two connections have the same name";
            if(c->producer==b->producer && !strcmp(c->source_port,b->source_port) && c->kind==CTCO_INPUT && b->kind==CTCO_INPUT)
                return "an input has one source";
            if(c->producer==b->producer && !strcmp(c->source_port,b->source_port) &&
               (c->kind==CTCO_TASK || b->kind==CTCO_TASK)) return "a task port has one destination";
        }
    }
    p->failure.connection=0;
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
    for(int i=0;i<p->connection_count;++i) {
        ctco_extract *x=&p->connections[i].extract; free(x->points); free(x->where); free(x->trigger);
    }
    free(p->connections); p->connections=NULL; p->connection_count=0;
}
int ctco_plan_parse(const char *text,ctco_plan *p,cotocoa_error *error)
{
    memset(p,0,sizeof(*p));
    ctco_connection *c=NULL; const char *reason="not a CoToCoA plan"; int number=0;
    char line[4096],shown[160]="";
    while(text && *text) {
        size_t length=strcspn(text,"\n"); ++number;
        snprintf(shown,sizeof(shown),"%.*s",(int)(length<150 ? length : 150),text);
        if(length>=sizeof(line)) { reason="line too long"; goto bad; }
        memcpy(line,text,length); line[length]='\0';
        text+=length+(text[length]=='\n');
        char *rest=line+strspn(line," "); rest+=strcspn(rest," "); rest+=strspn(rest," ");
        char value[4096]; strcpy(value,rest);
        char *w[MAX_WORDS],*state=NULL; int n=0;
        for(char *t=strtok_r(line," ",&state);t;t=strtok_r(NULL," ",&state)) {
            if(n==MAX_WORDS) { if(!strcmp(w[0],"where") || !strcmp(w[0],"trigger")) break; reason="too many words"; goto bad; }
            w[n++]=t;
        }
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
        } else if(!c || !connection_line(p,c,w,n,value,&reason)) goto bad;
    }
    if(!number) goto bad;
    number=0; reason=p->connection_count ? validate(p) : "no connection";
    if(!reason) return COTOCOA_OK;
bad:
    p->failure.reason=reason;
    if(number) { strcpy(p->failure.line,shown); p->failure.connection=p->connection_count; }
    ctco_plan_free(p);
    return number ? ctco_fail(error,COTOCOA_INVALID,"plan line %d, \"%s\": %s",number,shown,reason) : ctco_fail(error,COTOCOA_INVALID,"plan: %s",reason);
}

static int among(const char (*names)[64],int count,const char *name)
{
    for(int i=0;i<count;++i) if(!strcmp(names[i],name)) return 1;
    return 0;
}
static int unsuitable(char *reason,size_t size,const char *format,...)
{ va_list args; va_start(args,format); vsnprintf(reason,size,format,args); va_end(args); return 0; }
static void listed(const char (*names)[64],int count,char *out,size_t size)
{
    size_t n=0; out[0]='\0';
    for(int i=0;i<count && n<size;++i) n+=(size_t)snprintf(out+n,size-n,"%s%s",i ? ", " : "",names[i]);
}
int ctco_check_source(const ctco_connection *c,int form,const char (*names)[64],int count,char *reason,size_t size)
{
    const ctco_extract *x=&c->extract; const char *port=c->source_port; char all[384]; listed(names,count,all,sizeof(all));
    if(form==COTOCOA_GRID) {
        if(x->where) return unsuitable(reason,size,"%s is a grid; a selection with and, or, not is for rows. Give a range for each axis",port);
        if(x->column_count || x->sample!=1) return unsuitable(reason,size,"%s is a grid; columns and sample are for rows",port);
        if(x->point_count && x->point_ndim!=count) return unsuitable(reason,size,"points need %d coordinates",count);
        for(int i=0;i<x->range_count;++i) if(!among(names,count,x->ranges[i].name))
            return unsuitable(reason,size,"the grid has no axis '%s'; it has %s",x->ranges[i].name,all);
        for(int i=0;i<x->over_count;++i) if(!among(names,count,x->over[i]))
            return unsuitable(reason,size,"cannot reduce over '%s'; the grid has %s",x->over[i],all);
        return 1;
    }
    if(x->reduce || x->point_count) return unsuitable(reason,size,"%s has rows; reduce and points are for grids",port);
    const char *missing=NULL;
    for(int i=0;i<x->column_count;++i) if(!among(names,count,x->columns[i])) missing=x->columns[i];
    for(int i=0;x->where && i<x->where->term_count;++i) {
        const ctco_term *t=&x->where->terms[i];
        if(t->op<CTCO_AND && !among(names,count,t->name)) missing=t->name;
    }
    for(int i=0;i<x->range_count;++i) {
        const ctco_range *r=&x->ranges[i];
        if(!among(names,count,r->name)) missing=r->name;
        else if(r->stride!=1 || r->high<r->low) return unsuitable(reason,size,"the range of column %s needs [low, high]",r->name);
    }
    return missing ? unsuitable(reason,size,"%s has no column '%s'; it has %s",port,missing,all) : 1;
}
int ctco_check_watched(const ctco_quantity *q,int form,const char (*names)[64],int count,char *reason,size_t size)
{
    if(form!=COTOCOA_GRID) return unsuitable(reason,size,"a trigger watches a grid, not the rows of %s",q->port);
    char all[384]; listed(names,count,all,sizeof(all));
    for(int i=0;i<q->range_count;++i) if(!among(names,count,q->ranges[i].name))
        return unsuitable(reason,size,"the grid has no axis '%s'; it has %s",q->ranges[i].name,all);
    return 1;
}
