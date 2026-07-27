#include "kernel/types.h"
#include "user/user.h"

int main(int argc, char * argv[]){

    int trace_mask = atoi(argv[1]);

    trace(trace_mask);

    exec(argv[2], &argv[2]);
    
}