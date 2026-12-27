#include "cotocoa_plan.h"
#include <stdio.h>
int main(int argc,char **argv)
{
    static char text[1<<20]; ctco_plan plan; cotocoa_error error={0};
    FILE *file=argc==2 ? fopen(argv[1],"rb") : NULL;
    if(!file) return 2;
    text[fread(text,1,sizeof(text)-1,file)]='\0'; fclose(file);
    if(ctco_plan_parse(text,&plan,&error)) { fprintf(stderr,"%s\n",error.message); return 1; }
    printf("PASS plan programs=%d connections=%d points=%d\n",plan.program_count,plan.connection_count,plan.connections[0].extract.point_count);
    ctco_plan_free(&plan); return 0;
}
