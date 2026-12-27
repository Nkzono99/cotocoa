/* The [export] table of a simulation's input file, as JSON: its text as a plan, and the programs to start. A
 * simulation reads its input before MPI_Init, or without MPI, so nothing here depends on it. */
#define _POSIX_C_SOURCE 200809L
#include "cotocoa_plan.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MAX_RANKS=1000000 };

/* ---- JSON ------------------------------------------------------------------------- */

enum { OTHER, NUMBER, STRING, LIST, TABLE };      /* OTHER: null, true, false */
typedef struct value value;
struct value {
    int type, count;
    char *key, *text;       /* text: a string, or a number as it was written */
    value *first, *next;    /* the entries of a list or a table */
};
typedef struct { const char *at; int depth, no_memory; } reader;

static void forget(value *v)
{
    while(v) { value *next=v->next; forget(v->first); free(v->key); free(v->text); free(v); v=next; }
}
static void skip_blanks(reader *r) { while(*r->at && strchr(" \t\r\n",*r->at)) ++r->at; }
static int sign(reader *r,char c) { skip_blanks(r); if(*r->at!=c) return 0; ++r->at; return 1; }
static int hexadecimal(reader *r,unsigned *out)
{
    *out=0;
    for(int i=0;i<4;++i,++r->at) {
        static const char digits[]="0123456789abcdef"; char c=*r->at; if(c>='A' && c<='F') c=(char)(c-'A'+'a');
        const char *d=c ? strchr(digits,c) : NULL; if(!d) return 0;
        *out=16**out+(unsigned)(d-digits);
    }
    return 1;
}
/* Behind the opening quote. No escape is shorter than what it stands for. */
static char *string(reader *r)
{
    size_t length=0; while(r->at[length] && r->at[length]!='"') length+=r->at[length]=='\\' && r->at[length+1] ? 2 : 1;
    char *text=malloc(length+1),*out=text;
    if(!text) { r->no_memory=1; return NULL; }
    while(*r->at && *r->at!='"') {
        if(*r->at!='\\') { *out++=*r->at++; continue; }
        static const char names[]="\"\\/bfnrt",meant[]="\"\\/\b\f\n\r\t"; const char *n=r->at[1] ? strchr(names,r->at[1]) : NULL;
        unsigned c,low;
        if(n) { *out++=meant[n-names]; r->at+=2; continue; }
        if(r->at[1]!='u') goto bad;
        r->at+=2;
        if(!hexadecimal(r,&c) || !c) goto bad;
        if(c>=0xd800 && c<0xe000) {
            if(c>=0xdc00 || r->at[0]!='\\' || r->at[1]!='u') goto bad;
            r->at+=2; if(!hexadecimal(r,&low) || low<0xdc00 || low>0xdfff) goto bad;
            c=0x10000+((c-0xd800)<<10)+(low-0xdc00);
        }
        if(c<0x80) *out++=(char)c;
        else {
            int more=c<0x800 ? 1 : (c<0x10000 ? 2 : 3); static const unsigned lead[]={0,0xc0,0xe0,0xf0};
            *out++=(char)(lead[more]|c>>6*more);
            while(more--) *out++=(char)(0x80|(c>>6*more&0x3f));
        }
    }
    if(*r->at!='"') goto bad;
    ++r->at; *out='\0'; return text;
bad:
    free(text); return NULL;
}
static size_t number(const char *text)
{
    static const char digits[]="0123456789"; size_t n=text[0]=='-',part=strspn(text+n,digits);
    if(!part || (part>1 && text[n]=='0')) return 0;
    n+=part;
    if(text[n]=='.') { if(!(part=strspn(text+n+1,digits))) return 0; n+=1+part; }
    if(text[n]=='e' || text[n]=='E') { ++n; n+=text[n]=='-' || text[n]=='+'; if(!(part=strspn(text+n,digits))) return 0; n+=part; }
    return n;
}
/* NULL if there is no valid value. */
static value *json(reader *r)
{
    value *v=calloc(1,sizeof(*v)); if(!v) { r->no_memory=1; return NULL; }
    skip_blanks(r); size_t n;
    if(*r->at=='{' || *r->at=='[') {
        char close=*r->at=='{' ? '}' : ']'; v->type=close=='}' ? TABLE : LIST; ++r->at;
        if(++r->depth>16) goto bad;
        value **end=&v->first;
        if(!sign(r,close)) {
            do {
                char *key=NULL;
                if(v->type==TABLE) {
                    if(!sign(r,'"') || !(key=string(r))) goto bad;
                    for(const value *a=v->first;a;a=a->next) if(!strcmp(a->key,key)) { free(key); goto bad; }
                    if(!sign(r,':')) { free(key); goto bad; }
                }
                if(!(*end=json(r))) { free(key); goto bad; }
                (*end)->key=key; end=&(*end)->next; ++v->count;
            } while(sign(r,','));
            if(!sign(r,close)) goto bad;
        }
        --r->depth; return v;
    }
    if(*r->at=='"') { ++r->at; v->type=STRING; if(!(v->text=string(r))) goto bad; return v; }
    if((n=number(r->at))) {
        v->type=NUMBER; v->text=malloc(n+1); if(!v->text) { r->no_memory=1; goto bad; }
        memcpy(v->text,r->at,n); v->text[n]='\0'; r->at+=n;
        double whole=strtod(v->text,NULL);      /* 10.0 and 1e1 are 10 */
        if(strpbrk(v->text,".eE") && fabs(whole)<1e15 && whole==floor(whole)) {
            char shorter[24]; int m=snprintf(shorter,sizeof(shorter),"%.0f",whole);
            if((size_t)m<=n) strcpy(v->text,shorter);
            else { free(v->text); if(!(v->text=strdup(shorter))) { r->no_memory=1; goto bad; } }
        }
        return v;
    }
    static const char *const others[]={"null","true","false"};
    for(int i=0;i<3;++i) if(!strncmp(r->at,others[i],strlen(others[i]))) { r->at+=strlen(others[i]); return v; }
bad:
    forget(v); return NULL;
}

/* ---- the text of the plan ------------------------------------------------------------ */

typedef struct {
    char *text; size_t used, capacity; int no_memory;
    const char *program;            /* the simulation */
    const value *programs;
    char (*names)[64]; int count;   /* of the connections so far */
    char where[256];                /* what is being read, for messages */
    cotocoa_error *error;
} plan;

static void add(plan *p,const char *format,...)
{
    if(p->no_memory) return;
    for(;;) {
        va_list args; va_start(args,format);
        int n=vsnprintf(p->text ? p->text+p->used : NULL,p->capacity-p->used,format,args); va_end(args);
        if(n>=0 && (size_t)n<p->capacity-p->used) { p->used+=(size_t)n; return; }
        size_t larger=2*p->capacity+(size_t)(n<0 ? 0 : n)+256; char *grown=n<0 ? NULL : realloc(p->text,larger);
        if(!grown) { p->no_memory=1; return; }
        p->text=grown; p->capacity=larger;
    }
}
/* 0, for `return refuse(...)`. */
static int refuse(plan *p,const char *format,...)
{
    char reason[512]; va_list args; va_start(args,format); vsnprintf(reason,sizeof(reason),format,args); va_end(args);
    ctco_fail(p->error,COTOCOA_INVALID,"%s: %s",p->where,reason); return 0;
}
static const value *find(const value *table,const char *key)
{
    for(const value *v=table->first;v;v=v->next) if(!strcmp(v->key,key)) return v;
    return NULL;
}
/* known: the keys between blanks. */
static int only(plan *p,const value *table,const char *part,const char *known)
{
    for(const value *v=table->first;v;v=v->next) {
        const char *at=known; size_t n=strchr(v->key,' ') ? 0 : strlen(v->key);
        while(n && (at=strstr(at,v->key)) && !((at==known || at[-1]==' ') && (at[n]==' ' || !at[n]))) at+=n;
        if(!n || !at) return refuse(p,"%sunknown key %s (known: %s)",part,v->key,known);
    }
    return 1;
}
/* A NUMBER, or a STRING without blanks. */
static int word(plan *p,const value *v,const char *key,int type)
{
    if(v->type!=type) return refuse(p,"%s must be a %s",key,type==NUMBER ? "number" : "string");
    if(!*v->text) return refuse(p,"%s must not be empty",key);
    for(const char *c=v->text;*c;++c) if((unsigned char)*c<=' ') return refuse(p,"%s must not contain blanks",key);
    add(p," %s",v->text); return 1;
}
/* A list of them, in which no STRING is repeated. */
static int words(plan *p,const value *v,const char *key,int type)
{
    if(v->type!=LIST) return refuse(p,"%s must be a list",key);
    if(!v->count) return refuse(p,"%s must not be empty",key);
    for(const value *a=v->first;a;a=a->next) {
        if(!word(p,a,key,type)) return 0;
        if(type==STRING) for(const value *b=v->first;b!=a;b=b->next) if(!strcmp(a->text,b->text)) return refuse(p,"%s has %s twice",key,a->text);
    }
    return 1;
}
/* KEYWORD and the value of a key as a line, nothing if the key is absent. type: NUMBER, STRING, or LIST of strings. */
static int line(plan *p,const value *table,const char *key,const char *keyword,int type)
{
    const value *v=find(table,key); if(!v) return 1;
    add(p,"%s",keyword); if(!(type==LIST ? words(p,v,key,STRING) : word(p,v,key,type))) return 0;
    add(p,"\n"); return 1;
}
/* A text as one line, such as a condition or a label; an indented condition of several lines has to fit into one. */
static void phrase(plan *p,const char *keyword,const char *text)
{
    add(p,"%s",keyword); size_t from=p->used,to=from; add(p," %s",text); if(p->no_memory) return;
    for(size_t i=from;i<p->used;++i)
        if((unsigned char)p->text[i]>' ') p->text[to++]=p->text[i];
        else if(i==from || p->text[to-1]!=' ') p->text[to++]=' ';
    if(to>from+1 && p->text[to-1]==' ') --to;
    p->used=to; p->text[to]='\0'; add(p,"\n");
}
static int integer(const value *v,long low,long high,long *out)
{
    char *end; if(!v || v->type!=NUMBER) return 0;
    *out=strtol(v->text,&end,10); return !*end && *out>=low && *out<=high;
}

static int position(const value *v,double *out)
{
    if(!v || v->type!=LIST || v->count<1 || v->count>3) return 0;
    for(const value *a=v->first;a;a=a->next) { if(a->type!=NUMBER) return 0; *out++=strtod(a->text,NULL); }
    return v->count;
}
/* points = [[x, y, z], ...] or line = {from = [x, y, z], to = [x, y, z], count = n} */
static int read_points(plan *p,const value *c)
{
    const value *points=find(c,"points"),*between=find(c,"line");
    if(points && between) return refuse(p,"give either points or line");
    if(points) {
        if(points->type!=LIST || points->count<1 || points->count>COTOCOA_MAX_POINTS) return refuse(p,"points lists 1 to %d positions, such as [[16, 16, 32]]",COTOCOA_MAX_POINTS);
        for(const value *a=points->first;a;a=a->next) {
            double unused[3]; if(!position(a,unused)) return refuse(p,"points lists positions, such as [[16, 16, 32]]");
            add(p,"point"); words(p,a,"points",NUMBER); add(p,"\n");
        }
    }
    if(!between) return 1;
    double first[3],last[3]; int axes=0; long count=0;
    if(between->type==TABLE) {
        if(!only(p,between,"line: ","from to count")) return 0;
        axes=position(find(between,"from"),first); if(position(find(between,"to"),last)!=axes) axes=0;
    }
    if(!axes || !integer(find(between,"count"),2,COTOCOA_MAX_POINTS,&count))
        return refuse(p,"line needs from and to, positions with the same axes, and count from 2 to %d",COTOCOA_MAX_POINTS);
    for(long i=0;i<count;++i) {
        add(p,"point");
        /* The last one is exactly that of the input: the sum can end beyond the grid by its rounding. */
        for(int d=0;d<axes;++d) add(p," %.17g",i==count-1 ? last[d] : first[d]+(last[d]-first[d])*(double)i/(double)(count-1));
        add(p,"\n");
    }
    return 1;
}
/* {x = [low, high], z = value}, or a condition */
static int read_selection(plan *p,const value *v)
{
    if(!v) return 1;
    if(v->type==STRING) { phrase(p,"where",v->text); return 1; }
    if(v->type!=TABLE) return refuse(p,"selection maps axes or columns to a value, [low, high] or [low, high, stride], or is a condition");
    for(const value *a=v->first;a;a=a->next) {
        if(!ctco_is_name(a->key)) return refuse(p,"selection.%.70s is not the name of an axis or a column",a->key);
        if(a->type==LIST ? a->count<2 || a->count>3 : a->type!=NUMBER) return refuse(p,"selection.%s is a value, [low, high] or [low, high, stride]",a->key);
        add(p,"select %s",a->key); if(!(a->type==LIST ? words : word)(p,a,"selection",NUMBER)) return 0;
        add(p,"\n");
    }
    return 1;
}
/* "max", over all axes, or {op = "max", over = ["z"]} */
static int read_reduce(plan *p,const value *v)
{
    if(!v) return 1;
    const value *op=v,*over=NULL;
    if(v->type==TABLE) { if(!only(p,v,"reduce: ","op over")) return 0; op=find(v,"op"); over=find(v,"over"); }
    if(!op || op->type!=STRING) return refuse(p,"reduce needs op: min, max, sum or mean");
    add(p,"reduce"); if(!word(p,op,"reduce",STRING) || (over && !words(p,over,"reduce.over",STRING))) return 0;
    add(p,"\n"); return 1;
}
static int name_taken(const plan *p,const char *name)
{
    for(int i=0;i<p->count;++i) if(!strcmp(p->names[i],name)) return 1;
    return 0;
}
/* A name of the simulation, also written as SIMULATION.NAME. */
static const char *own(const plan *p,const char *text)
{ size_t n=strlen(p->program); return !strncmp(text,p->program,n) && text[n]=='.' ? text+n+1 : text; }
/* PROGRAM.PORT of another program, and `mine`, which is ours: the program, or NULL if one is not, which `rule` says. */
static const value *other(plan *p,const char *text,const char **port,const char *mine,const char *rule)
{
    *port=strchr(text,'.'); size_t n=*port ? (size_t)((*port)++-text) : 0;
    if(!ctco_is_name(mine) || !n || !ctco_is_name(*port)) { refuse(p,"%s",rule); return NULL; }
    for(const value *v=p->programs->first;v;v=v->next) if(strlen(v->key)==n && !memcmp(v->key,text,n)) return v;
    refuse(p,"there is no [export.programs.%.*s]",(int)n,text); return NULL;
}
/* The line that begins a connection. Without a name it has that of the port, with a number if it is taken. */
static int begin(plan *p,const value *c,const char *port)
{
    char name[80]; const value *given=find(c,"name");
    if(given && (given->type!=STRING || !ctco_is_name(given->text) || name_taken(p,given->text)))
        return refuse(p,"name must be a name of at most 63 characters that no other connection has");
    snprintf(name,sizeof(name),given ? "%s" : "%.58s",given ? given->text : port);
    for(int i=2;!given && name_taken(p,name);++i) snprintf(name,sizeof(name),"%.58s_%d",port,i);
    strcpy(p->names[p->count++],name); add(p,"connection %s\n",name); return 1;
}
static int read_connection(plan *p,const value *c,int number)
{
    snprintf(p->where,sizeof(p->where),"[export] connection %d",number);
    if(c->type!=TABLE) return refuse(p,"connections must be written as [[export.connections]]");
    if(!only(p,c,"","name from to every start stop selection reduce points line columns sample dtype trigger delivery buffer_slots units time_unit")) return 0;
    const value *source=find(c,"from"),*target=find(c,"to"),*v; const char *port;
    if(!source || source->type!=STRING || !target || target->type!=STRING) return refuse(p,"needs from (a quantity) and to (program.port)");
    snprintf(p->where,sizeof(p->where),"[export] connection %d (%.90s -> %.90s)",number,source->text,target->text);
    const char *from=own(p,source->text);
    if(!(v=other(p,target->text,&port,from,"from is a quantity and to is program.port")) || !begin(p,c,port)) return 0;
    add(p,"from %s %s\nto %s %s\n",p->program,from,v->key,port);
    /* A connection with a schedule has to name a quantity that the simulation provides. */
    if(!find(c,"every")) add(p,"every 1\n");
    static const struct { const char *key,*keyword; int type; } copied[]={{"every","every",NUMBER},{"start","start",NUMBER},{"stop","stop",NUMBER},
        {"sample","sample",NUMBER},{"dtype","dtype",STRING},{"columns","columns",LIST},{"buffer_slots","slots",NUMBER}};
    for(size_t i=0;i<sizeof(copied)/sizeof(*copied);++i) if(!line(p,c,copied[i].key,copied[i].keyword,copied[i].type)) return 0;
    static const char *const labels[]={"units","time_unit"};
    for(int i=0;i<2;++i) if((v=find(c,labels[i]))) {
        if(v->type!=STRING || !v->text[strspn(v->text," ")] || strlen(v->text)>63) return refuse(p,"%s must be a text of 1 to 63 bytes",labels[i]);
        phrase(p,labels[i],v->text);
    }
    if((v=find(c,"delivery"))) {
        if(v->type!=STRING || (strcmp(v->text,"all") && strcmp(v->text,"latest"))) return refuse(p,"delivery is \"all\" or \"latest\"");
        if(!strcmp(v->text,"latest")) add(p,"latest\n");
    }
    if(!read_selection(p,find(c,"selection")) || !read_reduce(p,find(c,"reduce")) || !read_points(p,c)) return 0;
    if((v=find(c,"trigger"))) {
        if(v->type!=STRING) return refuse(p,"trigger is a condition such as \"max(rho, z=[0, 4]) > 3 and not min(phi) < -1\"");
        phrase(p,"trigger",v->text);
    }
    return 1;
}
/* A value that the simulation takes from another program. */
static int read_input(plan *p,const value *c,int number)
{
    snprintf(p->where,sizeof(p->where),"[export] input %d",number);
    if(c->type!=TABLE) return refuse(p,"inputs must be written as [[export.inputs]]");
    if(!only(p,c,"","name from to every ahead selection")) return 0;
    const value *source=find(c,"from"),*target=find(c,"to"),*part=find(c,"selection"),*v; const char *port;
    if(!source || source->type!=STRING || !target || target->type!=STRING)
        return refuse(p,"needs from (program.port) and to (a value that the simulation takes)");
    snprintf(p->where,sizeof(p->where),"[export] input %d (%.90s -> %.90s)",number,source->text,target->text);
    const char *to=own(p,target->text);
    if(!(v=other(p,source->text,&port,to,"from is program.port and to is a value that the simulation takes")) || !begin(p,c,to)) return 0;
    add(p,"from %s %s\nto %s %s\ninput\n",v->key,port,p->program,to);
    if(part && part->type!=TABLE) return refuse(p,"selection is a point or [low, high] for each axis, such as {x = [10, 50], z = 16}");
    for(const value *a=part ? part->first : NULL;a;a=a->next)
        if(a->type==LIST ? a->count!=2 : a->type!=NUMBER) return refuse(p,"selection.%.70s is a grid point or [low, high], without a stride",a->key);
    return line(p,c,"every","every",NUMBER) && line(p,c,"ahead","ahead",NUMBER) && read_selection(p,part);
}

static int by_name(const void *a,const void *b)
{ return strcmp((*(const value *const *)a)->key,(*(const value *const *)b)->key); }
/* In the order of their names: the reader of the input file may not know in which order they were written. */
static int read_programs(plan *p,const value *programs,cotocoa_export *x)
{
    if(!programs || programs->type!=TABLE || !programs->count) return refuse(p,"needs another program, [export.programs.NAME]");
    if(programs->count>=COTOCOA_MAX_PROGRAMS) return refuse(p,"at most %d programs can receive",COTOCOA_MAX_PROGRAMS-1);
    const value *sorted[COTOCOA_MAX_PROGRAMS]; int n=0; p->programs=programs;
    for(const value *v=programs->first;v;v=v->next) sorted[n++]=v;
    qsort(sorted,(size_t)n,sizeof(*sorted),by_name);
    for(int i=0;i<n;++i) {
        const value *v=sorted[i]; long ranks=0;
        snprintf(p->where,sizeof(p->where),"[export.programs.%.90s]",v->key);
        if(!ctco_is_name(v->key)) return refuse(p,"not a name: at most 63 letters, digits, _ and -, with a letter or _ first");
        if(v->type!=TABLE) return refuse(p,"must be a table");
        if(!strcmp(v->key,p->program)) return refuse(p,"%s is the simulation itself; choose another name",p->program);
        if(!only(p,v,"","command ranks")) return 0;
        const value *command=find(v,"command"),*given=find(v,"ranks");
        if(command && (command->type!=STRING || !command->text[strspn(command->text," \t\r\n")])) return refuse(p,"command must be a string, the command line of the program");
        if(given && !integer(given,1,MAX_RANKS,&ranks)) return refuse(p,"ranks must be an integer from 1 to %d",MAX_RANKS);
        if(command && !given) ranks=1;
        add(p,"program %s",v->key); add(p,ranks ? " %ld\n" : "\n",ranks);
        if(!command) continue;
        x->programs[x->program_count].ranks=(int)ranks;
        if(!(x->programs[x->program_count++].command=strdup(command->text))) p->no_memory=1;
    }
    return 1;
}
static const struct { const char *key,*kind; int (*read)(plan *,const value *,int); } entries[]=
    {{"connections","connection",read_connection},{"inputs","input",read_input}};       /* in the order of the plan */
/* For messages: the entry that this connection of the plan was, counted from 1. */
static void locate(plan *p,const value *settings,int number)
{
    strcpy(p->where,"[export]");
    for(int k=0,i=0;k<2;++k) {
        const value *list=find(settings,entries[k].key); int in_list=0;
        for(const value *c=list ? list->first : NULL;c;c=c->next) if(++in_list,++i==number)
            snprintf(p->where,sizeof(p->where),"[export] %s %d (%.90s -> %.90s)",entries[k].kind,in_list,find(c,"from")->text,find(c,"to")->text);
    }
}
static int read_settings(plan *p,const value *settings,cotocoa_export *x)
{
    strcpy(p->where,"[export]");
    if(settings->type!=TABLE) return refuse(p,"must be a table");
    if(!only(p,settings,"","programs connections inputs timeout_seconds")) return 0;
    add(p,"COTOCOA_PLAN 1\n"); if(!line(p,settings,"timeout_seconds","timeout",NUMBER)) return 0;
    add(p,"program %s\n",p->program);
    if(!read_programs(p,find(settings,"programs"),x)) return 0;
    const value *lists[2]; int count=0; strcpy(p->where,"[export]");
    for(int k=0;k<2;++k) if((lists[k]=find(settings,entries[k].key))) {
        if(lists[k]->type!=LIST || !lists[k]->count) return refuse(p,"%s needs at least one [[export.%s]]",entries[k].key,entries[k].key);
        if(lists[k]->count>COTOCOA_MAX_CONNECTIONS || (count+=lists[k]->count)>COTOCOA_MAX_CONNECTIONS)
            return refuse(p,"at most %d connections and inputs",COTOCOA_MAX_CONNECTIONS);
    }
    if(!count) return refuse(p,"needs at least one [[export.connections]] or [[export.inputs]]");
    if(!(p->names=calloc((size_t)count,sizeof(*p->names)))) { p->no_memory=1; return 1; }
    for(int k=0;k<2;++k) {
        int number=0;
        for(const value *c=lists[k] ? lists[k]->first : NULL;c;c=c->next) if(!entries[k].read(p,c,++number)) return 0;
    }
    return 1;
}

/* ---- the quantities of the simulation -------------------------------------------------- */

enum { TAKEN=-1 };                      /* beside COTOCOA_GRID and COTOCOA_ROWS: a value that the simulation takes */
typedef struct { char name[64], names[COTOCOA_MAX_COLUMNS][64]; int form, count; } quantity;

/* taken: among the values that the simulation takes, else among what it sends. */
static const quantity *find_quantity(const quantity *list,int count,int taken,const char *name)
{
    for(int i=0;i<count;++i) if((list[i].form==TAKEN)==taken && !strcmp(list[i].name,name)) return &list[i];
    return NULL;
}
static int not_a_quantity(const char *from,cotocoa_error *error)
{ return ctco_fail(error,COTOCOA_INVALID,"what the simulation provides: not `grid NAME AXIS ...`, `rows NAME COLUMN ...` or `input NAME [AXIS ...]`: %.100s",from); }
/* The number of lines `grid|rows NAME WORD ...` or `input NAME [WORD ...]`, or a negative code. */
static int read_quantities(const char *text,quantity **out,cotocoa_error *error)
{
    int count=0; size_t lines=1;
    for(const char *c=text;*c;++c) lines+=*c=='\n';
    quantity *list=*out=calloc(lines,sizeof(*list)); if(!list) return ctco_fail(error,COTOCOA_MEMORY,"cannot allocate the quantities");
    while(*text) {
        quantity *q=&list[count]; int n=0; size_t rest=strcspn(text,"\n"); const char *from=text;
        for(;;++n) {
            size_t gap=strspn(text," "); text+=gap<rest ? gap : rest; rest-=gap<rest ? gap : rest; if(!rest) break;
            size_t length=strcspn(text," \n");
            if(!n) {
                q->form=length==4 && !memcmp(text,"grid",4) ? COTOCOA_GRID : length==4 && !memcmp(text,"rows",4) ? COTOCOA_ROWS : TAKEN;
                if(q->form==TAKEN && (length!=5 || memcmp(text,"input",5))) return not_a_quantity(from,error);
            } else {
                if(length>63 || n-2>=(q->form==COTOCOA_ROWS ? COTOCOA_MAX_COLUMNS : 3)) return not_a_quantity(from,error);
                char *to=n==1 ? q->name : q->names[n-2]; memcpy(to,text,length); to[length]='\0';
            }
            text+=length; rest-=length;
        }
        text+=*text=='\n'; if(!n) continue;
        if(n<(q->form==TAKEN ? 2 : 3)) return not_a_quantity(from,error);
        q->count=n-2; ++count;
    }
    return count;
}
static int unknown(plan *p,const quantity *list,int count,int taken,const char *what,const char *name)
{
    char all[384]="none"; size_t n=0;
    for(int i=0;i<count && n<sizeof(all);++i) if((list[i].form==TAKEN)==taken)
        n+=(size_t)snprintf(all+n,sizeof(all)-n,"%s%s",n ? ", " : "",list[i].name);
    return refuse(p,taken ? "%sthe simulation takes no value %s from another program; it takes %s" : "%sthe simulation has no quantity %s; it has %s",what,name,all);
}
static int check_quantities(plan *p,const value *settings,const ctco_plan *read,const quantity *list,int count)
{
    for(int i=0;i<read->connection_count;++i) {
        const ctco_connection *c=&read->connections[i]; const ctco_condition *t=c->extract.trigger; char reason[512];
        /* In the plan as it was read, the source of an input is the simulation, which asks for it. */
        int taken=c->kind==CTCO_INPUT; const quantity *q=find_quantity(list,count,taken,c->source_port);
        locate(p,settings,i+1);
        if(!q) return unknown(p,list,count,taken,"",c->source_port);
        if(taken && !q->count) continue;        /* the simulation did not say which axes it has */
        if(!ctco_check_source(c,taken ? COTOCOA_GRID : q->form,(const char (*)[64])q->names,q->count,reason,sizeof(reason))) return refuse(p,"%s",reason);
        for(int k=0;t && k<t->quantity_count;++k) {
            if(!(q=find_quantity(list,count,0,t->quantities[k].port))) return unknown(p,list,count,0,"trigger: ",t->quantities[k].port);
            if(!ctco_check_watched(&t->quantities[k],q->form,(const char (*)[64])q->names,q->count,reason,sizeof(reason))) return refuse(p,"trigger: %s",reason);
        }
    }
    return 1;
}

int cotocoa_export_read(const char *program,const char *settings,const char *provides,cotocoa_export **out,cotocoa_error *error)
{
    if(!program || !settings || !out) return ctco_fail(error,COTOCOA_INVALID,"export_read requires a program name, settings and an output");
    *out=NULL;
    cotocoa_export *x=calloc(1,sizeof(*x)); reader r={settings,0,0}; value *all=json(&r); quantity *quantities=NULL;
    plan p={0}; p.program=program; p.error=error; ctco_plan read; int rc=COTOCOA_INVALID,known=0;
    memset(&read,0,sizeof(read)); skip_blanks(&r);
    if(!x || r.no_memory) p.no_memory=1;
    else if(!all || *r.at) ctco_fail(error,COTOCOA_INVALID,"[export]: the settings are not valid JSON from character %td: %.60s",r.at-settings+1,r.at);
    else if(provides && (known=read_quantities(provides,&quantities,error))<0) rc=known;
    else if(read_settings(&p,all,x) && !p.no_memory) {
        if(ctco_plan_parse(p.text,&read,NULL)) {
            const char *reason=read.failure.reason; locate(&p,all,read.failure.connection);
            if(!read.failure.line[0]) refuse(&p,"%s",reason);
            else refuse(&p,"%s: %s",strcmp(reason,"invalid line") ? reason : "not valid",read.failure.line);
        } else if(!provides || check_quantities(&p,all,&read,quantities,known)) {
            x->plan=p.text; p.text=NULL; *out=x; x=NULL; rc=COTOCOA_OK;
        }
    }
    if(p.no_memory) rc=ctco_fail(error,COTOCOA_MEMORY,"[export]: out of memory");
    ctco_plan_free(&read); forget(all); free(quantities); free(p.names); free(p.text); cotocoa_export_release(x);
    return rc;
}
const char *cotocoa_export_plan(const cotocoa_export *x) { return x ? x->plan : NULL; }
int cotocoa_export_ranks(const cotocoa_export *x)
{ int ranks=0; for(int i=0;x && i<x->program_count;++i) ranks+=x->programs[i].ranks; return ranks; }
void cotocoa_export_release(cotocoa_export *x)
{
    for(int i=0;x && i<x->program_count;++i) free(x->programs[i].command);
    if(x) free(x->plan);
    free(x);
}

/* ---- the job before MPI_Init ------------------------------------------------ */

static int from_launcher(const char *const *names)
{
    for(;*names;++names) {
        const char *text=getenv(*names); char *end; long v;
        if(text && *text && (v=strtol(text,&end,10),!*end) && v>=0) return (int)v;
    }
    return -1;
}
/* The variables of the process manager come before those of Slurm, which mpiexec
 * inside a batch job inherits from its own step. */
int cotocoa_launch_rank(void)
{
    static const char *const names[]={"PMI_RANK","OMPI_COMM_WORLD_RANK","MV2_COMM_WORLD_RANK","PMIX_RANK","SLURM_PROCID",NULL};
    return from_launcher(names);
}
int cotocoa_launch_size(void)
{
    static const char *const names[]={"PMI_SIZE","OMPI_COMM_WORLD_SIZE","MV2_COMM_WORLD_SIZE","PMIX_SIZE","SLURM_STEP_NUM_TASKS","SLURM_NTASKS",NULL};
    return from_launcher(names);
}
/* Every process of the job comes here with the same message, and the end of the first may end the others: all of them
 * have to leave time for rank 0, which writes at once. It may be missing here, where it is another program. */
void cotocoa_export_stop(const cotocoa_error *error)
{
    fflush(NULL);
    if(cotocoa_launch_rank()>0) sleep(2);
    fprintf(stderr,"%s\n",error ? error->message : "[export]: unknown error");
    exit(EXIT_FAILURE);
}
