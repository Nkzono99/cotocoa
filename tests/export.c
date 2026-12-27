/* Publishes what tests/export_cases.py describes, from arrays with ghost cells. */
#include "cotocoa.h"
#include <stdlib.h>
#include <string.h>

static cotocoa_context *ctx; static cotocoa_error error;
static void check(int rc) { if(rc<0) cotocoa_abort(ctx,&error); }
static double value(int port,int64_t i,int64_t j,int64_t k,int64_t s)
{
    if(port==0) return 1000.0*s+100*i+10*j+k+0.25*((i*j*k)%3);
    if(port==1) return s%4+0.001*(i+j+k);
    return port==2 ? (double)(i*j+k+s) : i-0.5*j+s;
}
typedef struct { double x,vz; int32_t species; int64_t id; } particle;

int main(void)
{
    static const char *const ports[]={"phi","rho","flags","surface"},*const columns[]={"x","vz","id"};
    static const int types[]={COTOCOA_FLOAT64,COTOCOA_FLOAT64,COTOCOA_INT32,COTOCOA_FLOAT32};
    static const int64_t offsets[5][3]={{0,0,0},{4,0,0},{0,3,0},{4,3,0},{0,0,0}},counts[5][3]={{4,3,5},{5,3,5},{4,4,5},{5,4,5},{0,0,0}};
    check(cotocoa_open("sim",NULL,&ctx,&error));
    int rank; MPI_Comm_rank(cotocoa_comm(ctx),&rank);
    for(int p=0;p<4;++p) {
        cotocoa_grid g={.dtype=types[p],.ndim=p==3 ? 2 : 3,.shape={9,7,5}};
        memcpy(g.offset,offsets[rank],sizeof(g.offset)); memcpy(g.count,counts[rank],sizeof(g.count));
        if(p<3) { strcpy(g.units,"V"); strcpy(g.time_unit,"s"); }
        check(cotocoa_define_grid(ctx,ports[p],&g,&error));
    }
    check(cotocoa_define_rows(ctx,"particles",3,columns,2,"s",&error));
    for(int64_t s=0;s<14;++s) {
        cotocoa_send_options o=cotocoa_send_defaults(); o.step=s; o.has_time=1; o.time=s*0.5; int wanted;
        for(int p=0;p<4;++p) {
            /* The whole array surrounded by ghost cells that hold nonsense, last axis first. */
            static char data[11][11][11][8]; int64_t box[3],n[3]; size_t unit=types[p]==COTOCOA_FLOAT64 ? 8 : 4;
            check(cotocoa_wants(ctx,ports[p],s,&wanted,&error)); if(!wanted) continue;
            check(cotocoa_needed(ctx,ports[p],box,n,&error));
            memset(data,0x7f,sizeof(data));
            for(int64_t i=box[0];i<box[0]+n[0];++i) for(int64_t j=box[1];j<box[1]+n[1];++j) for(int64_t k=box[2];k<box[2]+(p==3 ? 1 : n[2]);++k) {
                double v=value(p,i,j,p==3 ? 0 : k,s); float f=(float)v; int32_t l=(int32_t)v;
                memcpy(data[i+1][j+1][k+1],types[p]==COTOCOA_FLOAT64 ? (void *)&v : (types[p]==COTOCOA_INT32 ? (void *)&l : (void *)&f),unit);
            }
            cotocoa_array_view a={.data=data[0][0][p==3 ? 1 : 0],.dtype=types[p],.ndim=p==3 ? 2 : 3,.shape={11,11,11},.strides={11*11*8,11*8,8}};
            for(int d=0;d<3;++d) o.offset[d]=-1;
            check(cotocoa_publish(ctx,ports[p],&a,&o,&error));
        }
        check(cotocoa_wants(ctx,"particles",s,&wanted,&error)); if(!wanted) continue;
        int64_t n=500*rank+7*s; particle *q=malloc((size_t)(n+1)*sizeof(particle));
        for(int64_t l=0;l<n;++l) {
            int64_t id=100000*rank+l;       /* published with more bits than a double has */
            q[l]=(particle){.x=((id*37)%901)/100.0*4,.vz=((id*53)%201-100)/10.0,.species=(int32_t)(l%3),.id=((int64_t)(rank+40)<<48)+l};
        }
        cotocoa_column c[3]={{&q->x,COTOCOA_FLOAT64,sizeof(particle),0.25},{&q->vz,COTOCOA_FLOAT64,sizeof(particle),1},{&q->id,COTOCOA_INT64,sizeof(particle),1}};
        cotocoa_row_filter f={{&q->species,COTOCOA_INT32,sizeof(particle),1},1,1};
        check(cotocoa_rows_begin(ctx,"particles",s,c,1,&f,3,&error));
        for(int lane=2;lane>=0;--lane) check(cotocoa_rows_scan(ctx,"particles",lane,n*lane/3,n*(lane+1)/3-n*lane/3,&error));
        check(cotocoa_publish_rows(ctx,"particles",&o,&error)); free(q);
    }
    check(cotocoa_flush(ctx,&error)); if(cotocoa_waited(ctx)<=0 || cotocoa_waited(ctx)>60) { return 1; }
    check(cotocoa_close(ctx,&error)); return 0;
}
