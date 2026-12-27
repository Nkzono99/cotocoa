/* The plan that cotocoa_export_read makes: exportcheck PROGRAM [PROVIDES] < SETTINGS */
#include "cotocoa.h"
#include <stdio.h>
#include <string.h>
int main(int argc,char **argv)
{
    static char settings[1<<22]; cotocoa_error error={0}; cotocoa_export *table;
    settings[fread(settings,1,sizeof(settings)-1,stdin)]='\0';
    if(argc<2 || cotocoa_export_read(argv[1],settings,argc>2 ? argv[2] : NULL,&table,&error)) { fprintf(stderr,"%s\n",error.message); return 1; }
    printf("ranks %d\n%s",cotocoa_export_ranks(table),cotocoa_export_plan(table));
    cotocoa_export_release(table); return 0;
}
