#define _POSIX_C_SOURCE 200809L
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* One JSON record per rank, rewritten in place and padded to the longest so far, so that a rank
 * which stays in user code for a long time is still reported with its current phase and counters
 * (those of a producer may be 0.1 s old). A shared file system may take ten seconds for one small
 * write. A thread does it, which has always the newest record: the program does not wait. */
#define STATUS_BYTES 4096
struct ctco_recorder {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    char path[4096], record[STATUS_BYTES];
    size_t bytes;
    int due, last, done;            /* to be written; nothing comes after this; the thread is through */
};

static void *write_records(void *argument)
{
    struct ctco_recorder *s=argument; char record[STATUS_BYTES]; int fd=-1,ok=1;
    pthread_mutex_lock(&s->lock);
    for(;;) {
        while(!s->due && !s->last) pthread_cond_wait(&s->changed,&s->lock);
        if(!s->due) break;
        size_t bytes=s->bytes; memcpy(record,s->record,bytes); s->due=0;
        pthread_mutex_unlock(&s->lock);
        if(ok) {
            if(fd<0) fd=open(s->path,O_WRONLY|O_CREAT|O_TRUNC,0644);
            ok=fd>=0 && pwrite(fd,record,bytes,0)==(ssize_t)bytes;
            if(!ok) fprintf(stderr,"cotocoa: cannot write the rank status %s\n",s->path);
        }
        pthread_mutex_lock(&s->lock);
    }
    if(fd>=0) close(fd);
    s->done=1; pthread_cond_broadcast(&s->changed); pthread_mutex_unlock(&s->lock); return NULL;
}
static struct ctco_recorder *start_recorder(const cotocoa_context *ctx)
{
    struct ctco_recorder *s=calloc(1,sizeof(*s)); pthread_t thread; pthread_attr_t detached; sigset_t all,before;
    if(!s || snprintf(s->path,sizeof(s->path),"%s/rank-%06d.json",ctx->status_directory,ctx->world_rank)>=(int)sizeof(s->path)) { free(s); return NULL; }
    pthread_mutex_init(&s->lock,NULL); pthread_cond_init(&s->changed,NULL);
    pthread_attr_init(&detached); pthread_attr_setdetachstate(&detached,PTHREAD_CREATE_DETACHED);
    sigfillset(&all); pthread_sigmask(SIG_SETMASK,&all,&before);        /* signals are for the program */
    int rc=pthread_create(&thread,&detached,write_records,s);
    pthread_sigmask(SIG_SETMASK,&before,NULL); pthread_attr_destroy(&detached);
    if(rc) { free(s); return NULL; }
    return s;
}
void ctco_status_end(cotocoa_context *ctx,double seconds)
{
    struct ctco_recorder *s=ctx->recorder; struct timespec limit; int done;
    if(!s) return;
    clock_gettime(CLOCK_REALTIME,&limit); limit.tv_sec+=(time_t)seconds;
    pthread_mutex_lock(&s->lock); s->last=1; pthread_cond_broadcast(&s->changed);
    while(!s->done && !pthread_cond_timedwait(&s->changed,&s->lock,&limit)) {}
    done=s->done; pthread_mutex_unlock(&s->lock);
    if(done) { pthread_cond_destroy(&s->changed); pthread_mutex_destroy(&s->lock); free(s); }
    else fprintf(stderr,"cotocoa: the last rank status is not in %s after %.0f seconds; the file system does not respond\n",s->path,seconds);
    ctx->recorder=NULL; ctx->status_directory=NULL;
}

static size_t put(char *buffer,size_t used,const char *format,...)
{
    va_list args; va_start(args,format);
    int n=vsnprintf(buffer+used,STATUS_BYTES-used,format,args);
    va_end(args);
    return n<0 || (size_t)n>=STATUS_BYTES-used ? STATUS_BYTES-1 : used+(size_t)n;
}
static size_t put_string(char *buffer,size_t used,const char *text,size_t reserve)
{
    used=put(buffer,used,"\"");
    for(const unsigned char *p=(const unsigned char *)text;*p && used+reserve+8<STATUS_BYTES;++p) {
        if(*p=='"' || *p=='\\') used=put(buffer,used,"\\%c",*p);
        else if(*p<32) used=put(buffer,used,"\\u%04x",*p);
        else buffer[used++]=(char)*p;
    }
    return put(buffer,used,"\"");
}
void ctco_status(cotocoa_context *ctx,const char *phase,const char *detail,int force)
{
    if(!ctx) return;
    if(strcmp(ctx->phase,phase)!=0) { snprintf(ctx->phase,sizeof(ctx->phase),"%s",phase); ctx->status_due=1; }
    if(!ctx->status_directory || !*ctx->status_directory) return;
    double now=MPI_Wtime();
    /* An unchanged phase is a wait loop reporting progress: refresh it once a second. A producer that sends often
     * reports a wait only if it lasts, and that it is back in user code only now and then. */
    int back=!strcmp(phase,"sent") || !strcmp(phase,"publish");
    double pause=!ctx->status_due ? 1.0 : ctx->role==CTCO_PRODUCER && !(back && ctx->status_waits) ? 0.1 : 0.0;
    if(!force && now-ctx->last_status<pause) return;
    if(!ctx->recorder && !(ctx->recorder=start_recorder(ctx))) {
        fprintf(stderr,"cotocoa: cannot write rank status under %s\n",ctx->status_directory); ctx->status_directory=NULL; return;
    }
    char record[STATUS_BYTES]; size_t n=0;
    n=put(record,n,"{\"rank\":%d,\"program\":",ctx->world_rank); n=put_string(record,n,ctx->program>=0 ? ctx->plan.programs[ctx->program].name : "startup",512);
    n=put(record,n,",\"phase\":"); n=put_string(record,n,phase,512);
    n=put(record,n,",\"connection_id\":%d,\"step\":%lld,\"sent\":%llu,\"received\":%llu,\"completed\":%llu,\"dropped\":%llu,\"elapsed_seconds\":%.6f,\"detail\":",
        ctx->current_connection,(long long)ctx->current_step,(unsigned long long)ctx->sent,
        (unsigned long long)ctx->received,(unsigned long long)ctx->completed,(unsigned long long)ctx->dropped,now-ctx->started);
    n=put_string(record,n,detail ? detail : "",4);
    n=put(record,n,"}");
    if(n+1>ctx->status_bytes) ctx->status_bytes=(n/512+1)*512;
    memset(record+n,' ',ctx->status_bytes-n); record[ctx->status_bytes-1]='\n';
    struct ctco_recorder *s=ctx->recorder;
    pthread_mutex_lock(&s->lock);
    memcpy(s->record,record,ctx->status_bytes); s->bytes=ctx->status_bytes; s->due=1;
    pthread_cond_signal(&s->changed); pthread_mutex_unlock(&s->lock);
    ctx->last_status=now; ctx->status_due=0; ctx->status_waits=!back;
}
#endif
