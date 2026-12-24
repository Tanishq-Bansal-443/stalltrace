/* SPDX-License-Identifier: GPL-2.0 OR MIT */
#ifndef STALLTRACE_COMMON_EVENTS_M2_H
#define STALLTRACE_COMMON_EVENTS_M2_H

#ifdef __BPF__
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

/*
 * Milestone 2 event IDs start at 100 so they never collide with frozen
 * Milestone 1 event IDs (1..5 in events.h).
 */
enum st_m2_event_type {
	ST_M2_EVENT_JBD2_TXN_FINISH   = 100, /* journal_finish_inode_data_buffers exit */
	ST_M2_EVENT_JBD2_INODE_FINISH = 101, /* ext4_journal_finish_inode_data_buffers exit */
	ST_M2_EVENT_BIO_INODE         = 102, /* ext4_io_submit */
	ST_M2_EVENT_THROTL_INTERVAL   = 103, /* blk-throttle queue interval / cancel */
};

/* Flags for st_m2_inode_finish_event */
#define ST_M2_INODE_FLAG_MISSING_CTX     (1U << 0)
#define ST_M2_INODE_FLAG_MISSING_INODE   (1U << 1)
#define ST_M2_INODE_FLAG_HAS_WB_BLKCG    (1U << 2)
#define ST_M2_INODE_FLAG_HAS_WB_MEMCG    (1U << 3)
#define ST_M2_INODE_FLAG_CTX_OVERFLOW    (1U << 4)
#define ST_M2_INODE_FLAG_DEV_MISMATCH    (1U << 5)
#define ST_M2_INODE_FLAG_TID_MISMATCH    (1U << 6)

/* Flags for st_m2_txn_finish_event */
#define ST_M2_TXN_FLAG_HAS_FINISH_CB       (1U << 0)
#define ST_M2_TXN_FLAG_INODE_LIST_EMPTY    (1U << 1)
#define ST_M2_TXN_FLAG_INODE_LIST_TRUNC    (1U << 2)
#define ST_M2_TXN_FLAG_LIST_READ_ERR       (1U << 3)
#define ST_M2_TXN_FLAG_REACHED_LIST_HEAD   (1U << 4)

#define ST_M2_MAX_RAW_INODE_FLAGS 4

struct st_m2_txn_finish_event {
	st_u32 type;     /* ST_M2_EVENT_JBD2_TXN_FINISH */
	st_u32 pid;
	st_u32 tid;
	st_u32 dev;      /* journal->j_fs_dev->bd_dev (fallback j_dev) */
	st_u32 txn_id;   /* commit_transaction->t_tid */
	st_s32 ret;
	st_u64 start_ns;
	st_u64 end_ns;
	st_u64 duration_ns;
	st_u32 nest_depth;
	st_u32 flags;    /* ST_M2_TXN_FLAG_* */
	st_u32 inodes_traversed;
	st_u32 raw_flags_count;
	st_u64 raw_i_flags[ST_M2_MAX_RAW_INODE_FLAGS]; /* raw jbd2_inode->i_flags (JI_WAIT_DATA bit not hardcoded) */
};

struct st_m2_inode_finish_event {
	st_u32 type;          /* ST_M2_EVENT_JBD2_INODE_FINISH */
	st_u32 pid;
	st_u32 tid;
	st_u32 fs_dev;        /* from active journal_finish_inode_data_buffers ctx (0 if missing) */
	st_u32 txn_id;        /* from active ctx (0 if missing) */
	st_u32 inode_dev;     /* inode->i_sb->s_dev */
	st_u32 jinode_tid;    /* jinode->i_transaction->t_tid if non-NULL, else 0 */
	st_s32 ret;
	st_u64 ino;           /* inode->i_ino */
	st_u64 wb_blkcg_id;   /* inode->i_wb->blkcg_css->cgroup->kn->id (0 if unavailable) */
	st_u64 wb_memcg_id;   /* inode->i_wb->memcg_css->cgroup->kn->id (0 if unavailable) */
	st_u64 task_cgroup_id;/* bpf_get_current_cgroup_id() at callback entry */
	st_u64 start_ns;
	st_u64 end_ns;
	st_u64 duration_ns;
	st_u64 raw_i_flags;       /* raw jbd2_inode->i_flags at callback entry (JI_WAIT_DATA bit not hardcoded) */
	st_u64 dirty_start_page;  /* jinode->i_dirty_start_page (7.3.6 BTF verified) */
	st_u64 dirty_end_page;    /* jinode->i_dirty_end_page (7.3.6 BTF verified) */
	st_u32 nest_depth;        /* active transaction nesting depth at entry */
	st_u32 flags;             /* ST_M2_INODE_FLAG_* */
};

/* Flags for st_m2_bio_inode_event */
#define ST_M2_BIO_FLAG_NULL_BIO      (1U << 0)
#define ST_M2_BIO_FLAG_MISSING_INODE (1U << 1)
#define ST_M2_BIO_FLAG_HAS_WB_BLKCG  (1U << 2)
#define ST_M2_BIO_FLAG_HAS_WB_MEMCG  (1U << 3)
#define ST_M2_BIO_FLAG_HAS_BIO_BLKG  (1U << 4)
#define ST_M2_BIO_FLAG_OVERWRITE     (1U << 5)
#define ST_M2_BIO_FLAG_MAP_FAIL      (1U << 6)

struct st_m2_bio_inode_event {
	st_u32 type;          /* ST_M2_EVENT_BIO_INODE */
	st_u32 pid;
	st_u32 tid;
	st_u32 bio_dev;       /* bio->bi_bdev->bd_dev */
	st_u32 inode_dev;     /* inode->i_sb->s_dev */
	st_u32 bi_size;       /* bio->bi_iter.bi_size */
	st_u64 bio_ptr;       /* (u64)bio */
	st_u64 bio_seq;       /* monotonic sequence for BIO pointer reuse disambiguation */
	st_u64 prev_bio_seq;  /* overwritten entry seq if ST_M2_BIO_FLAG_OVERWRITE */
	st_u64 bi_sector;     /* bio->bi_iter.bi_sector */
	st_u64 ino;           /* inode->i_ino */
	st_u64 wb_blkcg_id;   /* inode->i_wb->blkcg_css->cgroup->kn->id */
	st_u64 wb_memcg_id;   /* inode->i_wb->memcg_css->cgroup->kn->id */
	st_u64 bio_blkcg_id;  /* bio->bi_blkg->blkcg->css.cgroup->kn->id */
	st_u64 submit_ns;
	st_u32 flags;         /* ST_M2_BIO_FLAG_* */
	st_u32 pad;
};

/* Outcomes for st_m2_throtl_event */
enum st_m2_throtl_outcome {
	ST_M2_THROTL_OUTCOME_POP_TG      = 1, /* popped from TG service queue (sq->parent_sq != NULL) */
	ST_M2_THROTL_OUTCOME_REENQUEUE   = 2, /* prior TG interval closed on hierarchical re-enqueue (same bio_seq) */
	ST_M2_THROTL_OUTCOME_COMPLETE    = 3, /* BIO completed while still tracked as queued (bypassed pop) */
	ST_M2_THROTL_OUTCOME_CANCEL_DISK = 4, /* blk_throtl_cancel_bios(disk) marker */
	ST_M2_THROTL_OUTCOME_STALE_REUSE = 5, /* invalidated stale active_throtl_bio on BIO pointer reuse */
};

/* Flags for st_m2_throtl_event */
#define ST_M2_THROTL_FLAG_HAS_TG_CG    (1U << 0)
#define ST_M2_THROTL_FLAG_HAS_BIO_META (1U << 1)
#define ST_M2_THROTL_FLAG_SQ_HAS_PAR   (1U << 2)
#define ST_M2_THROTL_FLAG_MAP_FAIL     (1U << 3)
#define ST_M2_THROTL_FLAG_RW_WRITE     (1U << 4)

struct st_m2_throtl_event {
	st_u32 type;          /* ST_M2_EVENT_THROTL_INTERVAL */
	st_u32 outcome;       /* enum st_m2_throtl_outcome */
	st_u32 dev;           /* bio->bi_bdev->bd_dev or MKDEV(disk->major, disk->first_minor) */
	st_u32 bi_size;       /* bio->bi_iter.bi_size */
	st_u64 bio_ptr;       /* (u64)bio (0 for CANCEL_DISK) */
	st_u64 bio_seq;       /* matched seq from bio_inode_map (0 if unmapped) */
	st_u64 tg_ptr;        /* (u64)tg at enqueue */
	st_u64 tg_cgroup_id;  /* tg->pd.blkg->blkcg->css.cgroup->kn->id */
	st_u64 bi_sector;     /* bio->bi_iter.bi_sector */
	st_u64 entry_ns;      /* throtl_add_bio_tg timestamp */
	st_u64 exit_ns;       /* pop / re-enqueue / complete / cancel timestamp */
	st_u64 duration_ns;   /* exit_ns - entry_ns (0 for CANCEL_DISK) */
	st_u32 flags;         /* ST_M2_THROTL_FLAG_* */
	st_u32 pad;
};

/* Counters exposed via BPF .bss for explicit error/loss reporting. */
struct st_m2_counters {
	st_u64 dropped_events;
	st_u64 inode_missing_ctx;
	st_u64 inode_missing_inode;
	st_u64 inode_ctx_overflow;
	st_u64 inode_cb_overflow;
	st_u64 inode_map_fail;
	st_u64 inode_orphan_exit;
	st_u64 txn_ctx_overflow;
	st_u64 txn_map_fail;
	st_u64 txn_orphan_exit;
	/* Stage 1 bounded diagnostics */
	st_u64 txn_has_finish_cb;
	st_u64 txn_no_finish_cb;
	st_u64 txn_inode_list_empty;
	st_u64 txn_inode_list_nonempty;
	st_u64 txn_inode_list_truncated;
	st_u64 txn_inode_list_read_err;
	st_u64 txn_inodes_traversed;
	/* Stage 2 */
	st_u64 bio_null; /* informational no-op: ext4_io_submit called with io->io_bio == NULL */
	st_u64 bio_missing_inode;
	st_u64 bio_map_fail;
	st_u64 bio_map_overwrite;
	/* Stage 3 */
	st_u64 throtl_enqueues;
	st_u64 throtl_enqueues_mapped;
	st_u64 throtl_map_fail;
	st_u64 throtl_tg_pops;
	st_u64 throtl_top_level_pops;
	st_u64 throtl_pop_unmatched;
	st_u64 throtl_reenqueue;
	st_u64 throtl_complete_while_queued;
	st_u64 throtl_cancel_events;
	st_u64 throtl_stale_cleaned;
	st_u64 throtl_stale_on_submit;
	st_u64 throtl_stale_on_enqueue;
};

struct st_m2_event {
	union {
		st_u32 type;
		struct st_m2_txn_finish_event   txn_finish;
		struct st_m2_inode_finish_event inode_finish;
		struct st_m2_bio_inode_event    bio_inode;
		struct st_m2_throtl_event       throtl;
	};
};

#endif /* STALLTRACE_COMMON_EVENTS_M2_H */
