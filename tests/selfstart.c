/* One executable started on all ranks: the ranks beyond the simulation become the
 * viewer, and the simulation (here again tests/launch.py) brings the plan. */
#include "cotocoa.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc,char **argv)
{
    cotocoa_error error={0}; int ranks=argc==3 ? atoi(argv[1]) : 0; char command[4096];
    if(!ranks || cotocoa_launch_size()!=ranks+1) { fprintf(stderr,"unexpected number of ranks %d\n",cotocoa_launch_size()); return 1; }
    snprintf(command,sizeof(command),"%s",argv[2]);
    if(cotocoa_launch_rank()<ranks) {
        char *end=strstr(command,"export.py viewer");
        if(!end) return 1;
        strcpy(end,"launch.py sim");
    }
    cotocoa_launch(command,&error);
    fprintf(stderr,"%s\n",error.message); return 1;
}
