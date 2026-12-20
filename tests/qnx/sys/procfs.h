/* Stand-in for QNX's <sys/procfs.h>: the process and thread status the daemon reads. */
#ifndef FAKE_SYS_PROCFS_H
#define FAKE_SYS_PROCFS_H

#define DCMD_PROC_INFO 0x5000
#define DCMD_PROC_TIDSTATUS 0x5001
#define STATE_JOIN 5
#define STATE_MUTEX 6
#define STATE_RUNNING 3

typedef struct
{
    unsigned appid;
} debug_process_t;

typedef struct
{
    int tid;
    int state;
    union
    {
        struct
        {
            int tid;
        } join;
        struct
        {
            int id;
            unsigned long sync;
        } sync;
    } blocked;
} procfs_status;

#endif
