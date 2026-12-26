/* Opens and closes the connections of COTOCOA_PLAN without the programs themselves. */
#include "cotocoa.h"
#include "cotocoa_plan.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc,char **argv)
{
    MPI_Init(&argc,&argv);
    int rank,size; MPI_Comm_rank(MPI_COMM_WORLD,&rank); MPI_Comm_size(MPI_COMM_WORLD,&size);
    cotocoa_error error={0}; ctco_plan plan; char text[1<<20]="";
    const char *path=getenv("COTOCOA_PLAN"); FILE *file=path ? fopen(path,"rb") : NULL;
    if(file) { text[fread(text,1,sizeof(text)-1,file)]='\0'; fclose(file); }
    if(ctco_plan_parse(text,&plan,&error)) cotocoa_abort(NULL,&error);
    const char *name="?"; int first=0,role=CTCO_PRODUCER;
    for(int i=0;i<plan.program_count;first+=plan.programs[i++].ranks)
        if(rank>=first) { name=plan.programs[i].name; role=plan.programs[i].role; }
    cotocoa_context *ctx=NULL; cotocoa_message *message=NULL;
    if(cotocoa_open(name,NULL,&ctx,&error)) cotocoa_abort(ctx,&error);
    if(role==CTCO_CONSUMER && cotocoa_receive(ctx,NULL,&message,&error)!=COTOCOA_END) cotocoa_abort(ctx,&error);
    if(cotocoa_close(ctx,&error)) cotocoa_abort(NULL,&error);
    if(!rank) printf("PASS probe: %d ranks opened, shared the plan and closed\n",size);
    MPI_Finalize(); return 0;
}
