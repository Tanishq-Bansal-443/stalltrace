/* SPDX-License-Identifier: GPL-2.0 OR MIT */
#ifndef STALLTRACE_USERSPACE_CORRELATOR_M2_H
#define STALLTRACE_USERSPACE_CORRELATOR_M2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "events_m2.h"
#include "correlator.h"

enum m2_chain_status {
	M2_CHAIN_INCOMPLETE_NO_INODES = 1, /* no valid Stage 1 inode links for txn */
	M2_CHAIN_PARTIAL_MISSING_LINKS,    /* inode link exists, but no temporally matched BIO */
	M2_CHAIN_NO_THROTTLE_OBSERVED,     /* inode->BIO matched, no wait-overlapping TG throttle delay */
	M2_CHAIN_CORRELATED_SAME_CGROUP,   /* wait-overlapping throttle on same cgroup as waiter */
	M2_CHAIN_CORRELATED_CROSS_CGROUP,  /* wait-overlapping throttle on different cgroup (not proven unique txn owner) */
	M2_CHAIN_AMBIGUOUS_OVERLAP,        /* wait-overlapping BIO/throttle shared across >= 2 txns */
};

struct m2_txn_chain_summary {
	uint32_t dev;
	uint32_t txn_id;
	uint32_t epoch;
	enum m2_chain_status status;
	size_t   num_waiters;
	size_t   num_valid_inodes;
	size_t   num_invalid_inodes;
	size_t   num_missing_wait_bounds;
	size_t   num_matched_bios;           /* unique BIOs temporally matched to this txn */
	size_t   num_unique_bios;            /* matched only to this txn (populated by reconcile) */
	size_t   num_shared_bios;            /* matched to >= 2 txns (populated by reconcile) */
	size_t   num_bio_before_wait;        /* inode-matching BIOs rejected as pre-wait / completed */
	size_t   num_bio_after_wait;         /* inode-matching BIOs rejected as submitted after wait */
	size_t   num_throtl_intervals;       /* unique wait-overlapping POP_TG + REENQUEUE intervals */
	size_t   num_unique_throtl_intervals;/* overlapping only this txn (populated by reconcile) */
	size_t   num_shared_throtl_intervals;/* overlapping >= 2 txns (populated by reconcile) */
	size_t   num_throtl_non_overlap;     /* exact-seq intervals for matched BIOs outside wait window */
	size_t   num_throtl_complete_bypass;
	uint64_t total_throtl_ns;            /* sum of full durations of overlapping intervals */
	uint64_t total_overlap_ns;           /* sum of clamped [entry,exit] ∩ [wait_start,wait_end] */
	uint64_t max_throtl_ns;
	uint64_t max_overlap_ns;
	uint64_t waiter_cgroup_id;           /* first fsync waiter's task cgroup */
	uint64_t throtl_cgroup_id;           /* inode wb_blkcg_id / TG cgroup of throttled BIO */
	uint64_t throtl_ino;
	bool     cross_cgroup_inode;
	bool     cross_cgroup_throtl;
	bool     has_wait_overlap;
	bool     has_shared_ambiguous;
};

struct m2_reconciliation {
	size_t total_bio_submits;            /* c->num_bio_events */
	size_t bio_missing_inode;
	size_t bio_unique_txn;               /* matched to exactly 1 txn */
	size_t bio_shared_ambiguous;         /* matched to >= 2 txns */
	size_t bio_unassigned;               /* matched to 0 txns */

	size_t total_throtl_intervals;       /* unique POP_TG + REENQUEUE events */
	size_t throtl_unique_txn;            /* overlaps exactly 1 txn inode wait */
	size_t throtl_shared_ambiguous;      /* overlaps >= 2 txn inode waits */
	size_t throtl_unassigned;            /* overlaps 0 txn inode waits */
};

struct m2_txn_inode_link {
	uint32_t fs_dev;
	uint32_t txn_id;
	uint32_t inode_dev;
	uint32_t jinode_tid;
	uint64_t ino;
	uint64_t wb_blkcg_id;
	uint64_t wb_memcg_id;
	uint64_t task_cgroup_id;
	uint64_t start_ns;
	uint64_t end_ns;
	uint64_t duration_ns;
	uint64_t raw_i_flags;
	uint64_t dirty_start_page;
	uint64_t dirty_end_page;
	int32_t  ret;
	uint32_t flags;
	bool     valid_ctx; /* false when missing ctx, ctx overflow, or dev/tid mismatch */
};

struct correlator_m2 {
	struct st_m2_txn_finish_event *txn_finishes;
	size_t num_txn_finishes;
	size_t cap_txn_finishes;

	struct m2_txn_inode_link *inode_links;
	size_t num_inode_links;
	size_t cap_inode_links;

	struct st_m2_bio_inode_event *bio_events;
	size_t num_bio_events;
	size_t cap_bio_events;

	struct st_m2_throtl_event *throtl_events;
	size_t num_throtl_events;
	size_t cap_throtl_events;

	uint64_t total_events;
	uint64_t unknown_events;
	uint64_t inode_missing_ctx;
	uint64_t inode_missing_inode;
	uint64_t inode_dev_mismatch;
	uint64_t inode_tid_mismatch;
	uint64_t inode_ctx_overflow;
	/* Stage 2 */
	uint64_t bio_missing_inode;
	uint64_t bio_overwrite;
	uint64_t bio_map_fail;
	/* Stage 3 */
	uint64_t throtl_pop_tg;
	uint64_t throtl_reenqueue;
	uint64_t throtl_complete_bypass;
	uint64_t throtl_cancel_disk;
	uint64_t throtl_stale_reuse;
	uint64_t throtl_unmapped_bio;
	/* Stage 1 bounded list diagnostics */
	uint64_t txn_has_finish_cb;
	uint64_t txn_no_finish_cb;
	uint64_t txn_inode_list_empty;
	uint64_t txn_inode_list_nonempty;
	uint64_t txn_inode_list_trunc;
	uint64_t txn_inode_list_read_err;
	uint64_t txn_inodes_traversed;
	bool verbose;
};

void correlator_m2_format_dev(uint32_t dev, char *buf, size_t len);
int correlator_m2_handle_event(void *ctx, void *data, size_t data_sz);
int correlator_m2_summarize_txn(const struct correlator_m2 *c,
				const struct txn_record *txn,
				struct m2_txn_chain_summary *out);
int correlator_m2_reconcile(const struct correlator_m2 *c,
			    const struct correlator *m1,
			    struct m2_reconciliation *out);
void correlator_m2_print_report(const struct correlator_m2 *c,
				const struct st_m2_counters *bpf_cnt);
void correlator_m2_print_end_to_end(const struct correlator_m2 *c,
				    const struct correlator *m1,
				    const struct st_m2_counters *bpf_cnt);
void correlator_m2_free(struct correlator_m2 *c);

#endif /* STALLTRACE_USERSPACE_CORRELATOR_M2_H */
