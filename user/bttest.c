 //user/bttest.c
 #include"kernel/types.h"
 #include"user/user.h"
 int
 main(int argc,char *argv[])
 {
    //Callsleep(1)sosys_sleep()runsinkernelandtriggers
    // backtrace();
   sleep(1);
   // trace(1);
   printf("bttest: returned from sleep\n");

    // char *bad = (char *)0xFFFFFFFFFFFF;
    // int ret_val = write(1, bad, 100000);
    // printf("returned from write %d\n",ret_val);
    exit(0);
 }