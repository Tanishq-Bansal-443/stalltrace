/* SPDX-License-Identifier: GPL-2.0 OR MIT */
#ifndef STALLTRACE_COMMON_EVENTS_H
#define STALLTRACE_COMMON_EVENTS_H

#ifdef __BPF__
/* vmlinux.h provides u8/u32/u64/s32 etc. */
typedef __u8  st_u8;
typedef __u32 st_u32;
typedef __u64 st_u64;
typedef __s32 st_s32;
#else
#include <stdint.h>
typedef uint8_t  st_u8;
typedef uint32_t st_u32;
typedef uint64_t st_u64;
typedef int32_t  st_s32;
#endif

#define ST_COMM_LEN 16

enum st_event_type {
	ST_EVENT_FSYNC       = 1,
	ST_EVENT_TXN_WAIT    = 2,
	ST_EVENT_FAST_COMMIT = 3,
	ST_EVENT_JBD2_PHASE  = 4,
	ST_EVENT_JBD2_STATS  = 5,
};

enum st_jbd2_phase {
	ST_JBD2_START_COMMIT    = 1,
	ST_JBD2_COMMIT_LOCKING  = 2,
	ST_JBD2_COMMIT_FLUSHING = 3,
	ST_JBD2_COMMIT_LOGGING  = 4,
	ST_JBD2_END_COMMIT      = 5,
};

struct st_fsync_event {
	st_u32 type; /* ST_EVENT_FSYNC */
	st_u32 pid;  /* tgid */
	st_u32 tid;  /* kernel pid */
	st_u32 dev;  /* sb->s_dev */
	st_u64 cgroup_id;
	st_u64 ino;
	st_u64 start_ns;
	st_u64 end_ns;
	st_s32 ret;
	st_u32 i_sync_tid;
	st_u32 i_datasync_tid;
	st_u8  datasync;
	st_u8  pad[3];
	char   comm[ST_COMM_LEN];
};

struct st_txn_wait_event {
	st_u32 type; /* ST_EVENT_TXN_WAIT */
	st_u32 pid;
	st_u32 tid;
	st_u32 dev;    /* journal->j_fs_dev->bd_dev */
	st_u32 txn_id; /* tid_t passed to jbd2_complete_transaction */
	st_s32 ret;
	st_u64 start_ns;
	st_u64 end_ns;
	st_u64 duration_ns;
	st_u32 j_commit_seq_entry;
	st_u32 j_commit_seq_exit;
};

#define ST_FC_FLAG_STARTED (1U << 0)
#define ST_FC_FLAG_STOPPED (1U << 1)

struct st_fast_commit_event {
	st_u32 type; /* ST_EVENT_FAST_COMMIT */
	st_u32 pid;
	st_u32 tid;
	st_u32 dev;    /* journal->j_fs_dev->bd_dev */
	st_u32 txn_id; /* commit_tid */
	st_s32 ret;
	st_u64 start_ns;
	st_u64 end_ns;
	st_u64 duration_ns;
	st_s32 nblks;    /* from ext4_fc_commit_stop (0 if not observed) */
	st_s32 reason;   /* from ext4_fc_commit_stop (-1 if not observed) */
	st_u32 fc_flags; /* ST_FC_FLAG_STARTED | ST_FC_FLAG_STOPPED */
	st_u32 pad;
};

struct st_jbd2_phase_event {
	st_u32 type;  /* ST_EVENT_JBD2_PHASE */
	st_u32 phase; /* enum st_jbd2_phase */
	st_u32 dev;   /* journal->j_fs_dev->bd_dev */
	st_u32 txn_id;
	st_u32 pid;   /* context PID (caller for start_commit, kjournald2 for commit) */
	st_u32 tid;
	st_u64 ts_ns;
	st_u32 t_state;
	st_u32 t_handle_count;
	st_u32 t_nr_buffers;
	st_u8  t_synchronous_commit;
	st_u8  t_need_data_flush;
	st_u8  pad[2];
};

struct st_jbd2_stats_event {
	st_u32 type; /* ST_EVENT_JBD2_STATS */
	st_u32 dev;
	st_u32 txn_id;
	st_u32 pad;
	st_u64 ts_ns;
	/* Note: rs_* fields in transaction_run_stats_s are in jiffies */
	st_u64 rs_wait;
	st_u64 rs_request_delay;
	st_u64 rs_running;
	st_u64 rs_locked;
	st_u64 rs_flushing;
	st_u64 rs_logging;
	st_u32 rs_handle_count;
	st_u32 rs_blocks;
	st_u32 rs_blocks_logged;
	st_u32 pad2;
};

struct st_event {
	union {
		st_u32 type;
		struct st_fsync_event       fsync;
		struct st_txn_wait_event    txn_wait;
		struct st_fast_commit_event fast_commit;
		struct st_jbd2_phase_event  jbd2_phase;
		struct st_jbd2_stats_event  jbd2_stats;
	};
};

#endif /* STALLTRACE_COMMON_EVENTS_H */
