/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 2 Unit Tests
 * Stage 1: JBD2 transaction-to-inode correlation.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "correlator_m2.h"

static void test_stage1_valid_link_and_cgroup_distinction(void)
{
	struct correlator_m2 c = {};
	struct st_m2_txn_finish_event txn = {
		.type = ST_M2_EVENT_JBD2_TXN_FINISH,
		.pid = 99,
		.tid = 99,
		.dev = 0x0700,
		.txn_id = 42,
		.ret = 0,
		.start_ns = 1000,
		.end_ns = 2000,
		.duration_ns = 1000,
		.nest_depth = 1,
	};
	struct st_m2_inode_finish_event ino = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH,
		.pid = 99,
		.tid = 99,
		.fs_dev = 0x0700,
		.txn_id = 42,
		.inode_dev = 0x0700,
		.jinode_tid = 42,
		.ret = 0,
		.ino = 12345,
		.wb_blkcg_id = 2002,
		.wb_memcg_id = 2003,
		.task_cgroup_id = 1, /* kjournald2 root cgroup != inode wb cgroup */
		.start_ns = 1100,
		.end_ns = 1900,
		.duration_ns = 800,
		.nest_depth = 1,
		.flags = ST_M2_INODE_FLAG_HAS_WB_BLKCG | ST_M2_INODE_FLAG_HAS_WB_MEMCG,
	};

	assert(correlator_m2_handle_event(&c, &ino, sizeof(ino)) == 0);
	assert(correlator_m2_handle_event(&c, &txn, sizeof(txn)) == 0);

	assert(c.num_txn_finishes == 1);
	assert(c.num_inode_links == 1);
	assert(c.inode_links[0].valid_ctx == true);
	assert(c.inode_links[0].txn_id == 42);
	assert(c.inode_links[0].ino == 12345);
	assert(c.inode_links[0].wb_blkcg_id == 2002);
	assert(c.inode_links[0].wb_memcg_id == 2003);
	assert(c.inode_links[0].task_cgroup_id == 1);
	assert(c.inode_links[0].wb_blkcg_id != c.inode_links[0].task_cgroup_id);

	correlator_m2_free(&c);
}

static void test_stage1_missing_ctx_and_mismatch_rejected(void)
{
	struct correlator_m2 c = {};
	struct st_m2_inode_finish_event missing = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH,
		.inode_dev = 0x0700,
		.ino = 100,
		.flags = ST_M2_INODE_FLAG_MISSING_CTX,
	};
	struct st_m2_inode_finish_event dev_mm = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH,
		.fs_dev = 0x0700,
		.txn_id = 5,
		.inode_dev = 0x0701,
		.ino = 101,
		.flags = ST_M2_INODE_FLAG_DEV_MISMATCH,
	};
	struct st_m2_inode_finish_event tid_mm = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH,
		.fs_dev = 0x0700,
		.txn_id = 5,
		.inode_dev = 0x0700,
		.jinode_tid = 6,
		.ino = 102,
		.flags = ST_M2_INODE_FLAG_TID_MISMATCH,
	};
	struct st_m2_inode_finish_event overflow = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH,
		.fs_dev = 0x0700,
		.txn_id = 5,
		.inode_dev = 0x0700,
		.ino = 103,
		.flags = ST_M2_INODE_FLAG_CTX_OVERFLOW,
	};

	assert(correlator_m2_handle_event(&c, &missing, sizeof(missing)) == 0);
	assert(correlator_m2_handle_event(&c, &dev_mm, sizeof(dev_mm)) == 0);
	assert(correlator_m2_handle_event(&c, &tid_mm, sizeof(tid_mm)) == 0);
	assert(correlator_m2_handle_event(&c, &overflow, sizeof(overflow)) == 0);

	assert(c.num_inode_links == 4);
	assert(c.inode_missing_ctx == 1);
	assert(c.inode_dev_mismatch == 1);
	assert(c.inode_tid_mismatch == 1);
	assert(c.inode_ctx_overflow == 1);
	for (size_t i = 0; i < 4; i++)
		assert(c.inode_links[i].valid_ctx == false);

	correlator_m2_free(&c);
}

static void test_stage2_bio_inode_and_overwrite_accounting(void)
{
	struct correlator_m2 c = {};
	struct st_m2_bio_inode_event b1 = {
		.type = ST_M2_EVENT_BIO_INODE,
		.bio_ptr = 0xffff888012340000ULL,
		.bio_seq = 1,
		.bio_dev = 0x0700,
		.inode_dev = 0x0700,
		.bi_sector = 4096,
		.bi_size = 4096,
		.ino = 500,
		.wb_blkcg_id = 3001,
		.bio_blkcg_id = 3001,
		.submit_ns = 10000,
		.flags = ST_M2_BIO_FLAG_HAS_WB_BLKCG | ST_M2_BIO_FLAG_HAS_BIO_BLKG,
	};
	struct st_m2_bio_inode_event b2 = {
		.type = ST_M2_EVENT_BIO_INODE,
		.bio_ptr = 0xffff888012340000ULL,
		.bio_seq = 2,
		.prev_bio_seq = 1,
		.bio_dev = 0x0700,
		.inode_dev = 0,
		.bi_sector = 8192,
		.bi_size = 4096,
		.ino = 0,
		.submit_ns = 20000,
		.flags = ST_M2_BIO_FLAG_MISSING_INODE | ST_M2_BIO_FLAG_OVERWRITE,
	};

	assert(correlator_m2_handle_event(&c, &b1, sizeof(b1)) == 0);
	assert(correlator_m2_handle_event(&c, &b2, sizeof(b2)) == 0);

	assert(c.num_bio_events == 2);
	assert(c.bio_missing_inode == 1);
	assert(c.bio_overwrite == 1);
	assert(c.bio_map_fail == 0);
	assert(c.bio_events[1].prev_bio_seq == 1);

	correlator_m2_free(&c);
}

static void test_stage3_throtl_outcomes_and_reenqueue(void)
{
	struct correlator_m2 c = {};
	struct st_m2_throtl_event reenq = {
		.type = ST_M2_EVENT_THROTL_INTERVAL,
		.outcome = ST_M2_THROTL_OUTCOME_REENQUEUE,
		.dev = 0x0700,
		.bio_ptr = 0xffff888012340000ULL,
		.bio_seq = 1,
		.tg_cgroup_id = 4001,
		.entry_ns = 1000,
		.exit_ns = 5000,
		.duration_ns = 4000,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_HAS_BIO_META,
	};
	struct st_m2_throtl_event pop_tg = {
		.type = ST_M2_EVENT_THROTL_INTERVAL,
		.outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = 0x0700,
		.bio_ptr = 0xffff888012340000ULL,
		.bio_seq = 1,
		.tg_cgroup_id = 4000,
		.entry_ns = 5000,
		.exit_ns = 9000,
		.duration_ns = 4000,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_HAS_BIO_META |
			 ST_M2_THROTL_FLAG_SQ_HAS_PAR,
	};
	struct st_m2_throtl_event comp = {
		.type = ST_M2_EVENT_THROTL_INTERVAL,
		.outcome = ST_M2_THROTL_OUTCOME_COMPLETE,
		.dev = 0x0700,
		.bio_ptr = 0xffff888012340001ULL,
		.entry_ns = 2000,
		.exit_ns = 8000,
		.duration_ns = 6000,
	};
	struct st_m2_throtl_event cancel = {
		.type = ST_M2_EVENT_THROTL_INTERVAL,
		.outcome = ST_M2_THROTL_OUTCOME_CANCEL_DISK,
		.dev = 0x0700,
		.exit_ns = 12000,
	};

	assert(correlator_m2_handle_event(&c, &reenq, sizeof(reenq)) == 0);
	assert(correlator_m2_handle_event(&c, &pop_tg, sizeof(pop_tg)) == 0);
	assert(correlator_m2_handle_event(&c, &comp, sizeof(comp)) == 0);
	assert(correlator_m2_handle_event(&c, &cancel, sizeof(cancel)) == 0);

	assert(c.num_throtl_events == 4);
	assert(c.throtl_reenqueue == 1);
	assert(c.throtl_pop_tg == 1);
	assert(c.throtl_complete_bypass == 1);
	assert(c.throtl_cancel_disk == 1);
	assert(c.throtl_unmapped_bio == 0);

	correlator_m2_free(&c);
}

static void test_stage4_end_to_end_cross_cgroup_and_missing_links(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_txn_chain_summary sum;
	uint32_t dev = 0x0700;

	/* M1: Cgroup A (1001) fsync waits on txn 77 */
	struct st_jbd2_phase_event p_start = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_START_COMMIT,
		.dev = dev, .txn_id = 77, .ts_ns = 1000,
	};
	struct st_jbd2_phase_event p_end = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_END_COMMIT,
		.dev = dev, .txn_id = 77, .ts_ns = 50000,
	};
	struct st_txn_wait_event tw = {
		.type = ST_EVENT_TXN_WAIT, .pid = 10, .tid = 10,
		.dev = dev, .txn_id = 77, .start_ns = 1100, .end_ns = 49000,
		.duration_ns = 47900, .j_commit_seq_entry = 76, .j_commit_seq_exit = 77,
	};
	struct st_fsync_event fs = {
		.type = ST_EVENT_FSYNC, .pid = 10, .tid = 10, .dev = dev,
		.cgroup_id = 1001, .ino = 10, .start_ns = 1000, .end_ns = 50000, .comm = "appA",
	};
	assert(correlator_handle_event(&m1, &p_start, sizeof(p_start)) == 0);
	assert(correlator_handle_event(&m1, &tw, sizeof(tw)) == 0);
	assert(correlator_handle_event(&m1, &p_end, sizeof(p_end)) == 0);
	assert(correlator_handle_event(&m1, &fs, sizeof(fs)) == 0);

	/* M2 Stage 1: txn 77 finishes inode 999 owned by Cgroup B (2002) */
	struct st_m2_inode_finish_event ino = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 77,
		.inode_dev = dev, .jinode_tid = 77, .ino = 999,
		.wb_blkcg_id = 2002, .task_cgroup_id = 1,
		.start_ns = 5000, .end_ns = 40000, .duration_ns = 35000,
		.flags = ST_M2_INODE_FLAG_HAS_WB_BLKCG,
	};
	/* M2 Stage 2: BIO submitted for inode 999 with bio_seq=55 */
	struct st_m2_bio_inode_event bio = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xffff0001ULL, .bio_seq = 55,
		.bio_dev = dev, .inode_dev = dev, .ino = 999, .wb_blkcg_id = 2002,
		.submit_ns = 6000, .flags = ST_M2_BIO_FLAG_HAS_WB_BLKCG,
	};
	/* M2 Stage 3: Two disjoint hierarchical intervals for bio_seq=55 */
	struct st_m2_throtl_event th1 = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_REENQUEUE,
		.dev = dev, .bio_ptr = 0xffff0001ULL, .bio_seq = 55,
		.tg_cgroup_id = 2002, .entry_ns = 6500, .exit_ns = 16500, .duration_ns = 10000,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_HAS_BIO_META,
	};
	struct st_m2_throtl_event th2 = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xffff0001ULL, .bio_seq = 55,
		.tg_cgroup_id = 2002, .entry_ns = 16500, .exit_ns = 36500, .duration_ns = 20000,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_HAS_BIO_META |
			 ST_M2_THROTL_FLAG_SQ_HAS_PAR,
	};
	/* Mismatched bio_seq must NOT be joined */
	struct st_m2_throtl_event wrong_seq = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xffff0001ULL, .bio_seq = 99,
		.tg_cgroup_id = 2002, .entry_ns = 1000, .exit_ns = 9000, .duration_ns = 8000,
	};

	assert(correlator_m2_handle_event(&m2, &ino, sizeof(ino)) == 0);
	assert(correlator_m2_handle_event(&m2, &bio, sizeof(bio)) == 0);
	assert(correlator_m2_handle_event(&m2, &th1, sizeof(th1)) == 0);
	assert(correlator_m2_handle_event(&m2, &th2, sizeof(th2)) == 0);
	assert(correlator_m2_handle_event(&m2, &wrong_seq, sizeof(wrong_seq)) == 0);

	assert(m1.num_txns == 1);
	assert(correlator_m2_summarize_txn(&m2, &m1.txns[0], &sum) == 0);
	assert(sum.status == M2_CHAIN_CORRELATED_CROSS_CGROUP);
	assert(sum.num_valid_inodes == 1);
	assert(sum.num_matched_bios == 1);
	assert(sum.num_throtl_intervals == 2);
	assert(sum.total_throtl_ns == 30000); /* 10000 + 20000, wrong_seq excluded */
	assert(sum.total_overlap_ns == 30000);
	assert(sum.max_throtl_ns == 20000);
	assert(sum.has_wait_overlap == true);
	assert(sum.cross_cgroup_inode == true);
	assert(sum.cross_cgroup_throtl == true);

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

static void test_stage1_bounded_list_diagnostics(void)
{
	struct correlator_m2 c = {};
	struct st_m2_txn_finish_event empty_no_cb = {
		.type = ST_M2_EVENT_JBD2_TXN_FINISH,
		.dev = (7U << 20),
		.txn_id = 1,
		.flags = ST_M2_TXN_FLAG_INODE_LIST_EMPTY | ST_M2_TXN_FLAG_REACHED_LIST_HEAD,
	};
	struct st_m2_txn_finish_event nonempty_trunc = {
		.type = ST_M2_EVENT_JBD2_TXN_FINISH,
		.dev = (7U << 20),
		.txn_id = 2,
		.inodes_traversed = 16,
		.raw_flags_count = 2,
		.raw_i_flags = { 0x1, 0x3 },
		.flags = ST_M2_TXN_FLAG_HAS_FINISH_CB | ST_M2_TXN_FLAG_INODE_LIST_TRUNC,
	};

	assert(correlator_m2_handle_event(&c, &empty_no_cb, sizeof(empty_no_cb)) == 0);
	assert(correlator_m2_handle_event(&c, &nonempty_trunc, sizeof(nonempty_trunc)) == 0);

	assert(c.txn_has_finish_cb == 1);
	assert(c.txn_no_finish_cb == 1);
	assert(c.txn_inode_list_empty == 1);
	assert(c.txn_inode_list_nonempty == 1);
	assert(c.txn_inode_list_trunc == 1);
	assert(c.txn_inodes_traversed == 16);
	assert(c.txn_finishes[1].raw_flags_count == 2);
	assert(c.txn_finishes[1].raw_i_flags[1] == 0x3);

	correlator_m2_free(&c);
}

static void test_bio_reuse_stale_throttle_vs_reenqueue_and_dev_fmt(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_txn_chain_summary sum;
	char devbuf[32];
	uint32_t kdev = (7U << 20) | 0U; /* MKDEV(7, 0) = loop0 */

	/* Kernel dev_t decoding must yield "7:0", not glibc's "0:1792". */
	correlator_m2_format_dev(kdev, devbuf, sizeof(devbuf));
	assert(strcmp(devbuf, "7:0") == 0);

	/* M1 waiter on txn 88 */
	struct st_jbd2_phase_event p_start = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_START_COMMIT,
		.dev = kdev, .txn_id = 88, .ts_ns = 1000,
	};
	struct st_jbd2_phase_event p_end = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_END_COMMIT,
		.dev = kdev, .txn_id = 88, .ts_ns = 50000,
	};
	struct st_txn_wait_event tw = {
		.type = ST_EVENT_TXN_WAIT, .pid = 20, .tid = 20,
		.dev = kdev, .txn_id = 88, .start_ns = 1100, .end_ns = 49000,
		.duration_ns = 47900, .j_commit_seq_entry = 87, .j_commit_seq_exit = 88,
	};
	struct st_fsync_event fs = {
		.type = ST_EVENT_FSYNC, .pid = 20, .tid = 20, .dev = kdev,
		.cgroup_id = 1001, .ino = 20, .start_ns = 1000, .end_ns = 50000, .comm = "appA",
	};
	assert(correlator_handle_event(&m1, &p_start, sizeof(p_start)) == 0);
	assert(correlator_handle_event(&m1, &tw, sizeof(tw)) == 0);
	assert(correlator_handle_event(&m1, &p_end, sizeof(p_end)) == 0);
	assert(correlator_handle_event(&m1, &fs, sizeof(fs)) == 0);

	struct st_m2_inode_finish_event ino = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = kdev, .txn_id = 88,
		.inode_dev = kdev, .jinode_tid = 88, .ino = 777,
		.wb_blkcg_id = 2002, .task_cgroup_id = 1,
		.start_ns = 2000, .end_ns = 45000, .duration_ns = 43000,
		.flags = ST_M2_INODE_FLAG_HAS_WB_BLKCG,
	};
	struct st_m2_bio_inode_event bio1 = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xffff1111ULL, .bio_seq = 10,
		.bio_dev = kdev, .inode_dev = kdev, .ino = 777, .wb_blkcg_id = 2002,
		.submit_ns = 3000, .flags = ST_M2_BIO_FLAG_HAS_WB_BLKCG,
	};
	/* Overwrite with no active throttle state */
	struct st_m2_bio_inode_event bio1_reuse = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xffff1111ULL, .bio_seq = 11,
		.prev_bio_seq = 10, .bio_dev = kdev, .inode_dev = kdev, .ino = 777,
		.submit_ns = 4000, .flags = ST_M2_BIO_FLAG_OVERWRITE,
	};
	/* Stale active throttle state invalidated on reuse: must NOT count as reenqueue or delay */
	struct st_m2_throtl_event stale = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_STALE_REUSE,
		.dev = kdev, .bio_ptr = 0xffff1111ULL, .bio_seq = 10,
		.tg_cgroup_id = 2002, .entry_ns = 3100, .exit_ns = 40000, .duration_ns = 36900,
	};
	/* Genuine hierarchical re-enqueue + pop on bio_seq=11 */
	struct st_m2_throtl_event reenq = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_REENQUEUE,
		.dev = kdev, .bio_ptr = 0xffff1111ULL, .bio_seq = 11,
		.tg_cgroup_id = 2002, .entry_ns = 4100, .exit_ns = 6100, .duration_ns = 2000,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_HAS_BIO_META,
	};
	struct st_m2_throtl_event pop = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = kdev, .bio_ptr = 0xffff1111ULL, .bio_seq = 11,
		.tg_cgroup_id = 2002, .entry_ns = 6100, .exit_ns = 9100, .duration_ns = 3000,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_HAS_BIO_META |
			 ST_M2_THROTL_FLAG_SQ_HAS_PAR,
	};

	assert(correlator_m2_handle_event(&m2, &ino, sizeof(ino)) == 0);
	assert(correlator_m2_handle_event(&m2, &bio1, sizeof(bio1)) == 0);
	assert(correlator_m2_handle_event(&m2, &bio1_reuse, sizeof(bio1_reuse)) == 0);
	assert(correlator_m2_handle_event(&m2, &stale, sizeof(stale)) == 0);
	assert(correlator_m2_handle_event(&m2, &reenq, sizeof(reenq)) == 0);
	assert(correlator_m2_handle_event(&m2, &pop, sizeof(pop)) == 0);

	assert(m2.bio_overwrite == 1);
	assert(m2.throtl_stale_reuse == 1);
	assert(m2.throtl_reenqueue == 1);
	assert(m2.throtl_pop_tg == 1);

	assert(correlator_m2_summarize_txn(&m2, &m1.txns[0], &sum) == 0);
	assert(sum.status == M2_CHAIN_CORRELATED_CROSS_CGROUP);
	assert(sum.num_throtl_intervals == 2);
	assert(sum.total_throtl_ns == 5000); /* 2000 + 3000; stale 36900 excluded */

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

static void test_stage3_unmapped_and_unrelated_throtl_not_linked(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_txn_chain_summary sum;
	uint32_t kdev = (7U << 20);

	struct st_jbd2_phase_event p_start = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_START_COMMIT,
		.dev = kdev, .txn_id = 91, .ts_ns = 1000,
	};
	struct st_jbd2_phase_event p_end = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_END_COMMIT,
		.dev = kdev, .txn_id = 91, .ts_ns = 50000,
	};
	struct st_txn_wait_event tw = {
		.type = ST_EVENT_TXN_WAIT, .pid = 30, .tid = 30,
		.dev = kdev, .txn_id = 91, .start_ns = 1100, .end_ns = 49000,
		.duration_ns = 47900, .j_commit_seq_entry = 90, .j_commit_seq_exit = 91,
	};
	struct st_fsync_event fs = {
		.type = ST_EVENT_FSYNC, .pid = 30, .tid = 30, .dev = kdev,
		.cgroup_id = 1001, .ino = 30, .start_ns = 1000, .end_ns = 50000, .comm = "appA",
	};
	assert(correlator_handle_event(&m1, &p_start, sizeof(p_start)) == 0);
	assert(correlator_handle_event(&m1, &tw, sizeof(tw)) == 0);
	assert(correlator_handle_event(&m1, &p_end, sizeof(p_end)) == 0);
	assert(correlator_handle_event(&m1, &fs, sizeof(fs)) == 0);

	struct st_m2_inode_finish_event ino = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = kdev, .txn_id = 91,
		.inode_dev = kdev, .jinode_tid = 91, .ino = 888,
		.wb_blkcg_id = 2002, .task_cgroup_id = 1,
		.start_ns = 2000, .end_ns = 45000, .duration_ns = 43000,
		.flags = ST_M2_INODE_FLAG_HAS_WB_BLKCG,
	};
	struct st_m2_bio_inode_event bio = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xffff2222ULL, .bio_seq = 5,
		.bio_dev = kdev, .inode_dev = kdev, .ino = 888, .wb_blkcg_id = 2002,
		.submit_ns = 3000, .flags = ST_M2_BIO_FLAG_HAS_WB_BLKCG,
	};
	/* Unmapped throttled BIO overlapping in time must NOT be linked to txn 91. */
	struct st_m2_throtl_event unmapped = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = kdev, .bio_ptr = 0xffff9999ULL, .bio_seq = 0,
		.tg_cgroup_id = 2002, .entry_ns = 3500, .exit_ns = 35000, .duration_ns = 31500,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_SQ_HAS_PAR,
	};

	assert(correlator_m2_handle_event(&m2, &ino, sizeof(ino)) == 0);
	assert(correlator_m2_handle_event(&m2, &bio, sizeof(bio)) == 0);
	assert(correlator_m2_handle_event(&m2, &unmapped, sizeof(unmapped)) == 0);

	assert(m2.throtl_pop_tg == 1);
	assert(m2.throtl_unmapped_bio == 1);

	assert(correlator_m2_summarize_txn(&m2, &m1.txns[0], &sum) == 0);
	assert(sum.status == M2_CHAIN_NO_THROTTLE_OBSERVED);
	assert(sum.num_throtl_intervals == 0);
	assert(sum.total_throtl_ns == 0);

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

static void add_m1_txn(struct correlator *m1, uint32_t dev, uint32_t tid,
		       uint64_t cg, uint64_t start_ns, uint64_t end_ns)
{
	struct st_jbd2_phase_event p_start = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_START_COMMIT,
		.dev = dev, .txn_id = tid, .ts_ns = start_ns,
	};
	struct st_jbd2_phase_event p_end = {
		.type = ST_EVENT_JBD2_PHASE, .phase = ST_JBD2_END_COMMIT,
		.dev = dev, .txn_id = tid, .ts_ns = end_ns,
	};
	struct st_txn_wait_event tw = {
		.type = ST_EVENT_TXN_WAIT, .pid = tid, .tid = tid,
		.dev = dev, .txn_id = tid, .start_ns = start_ns + 1, .end_ns = end_ns - 1,
		.duration_ns = end_ns - start_ns - 2,
		.j_commit_seq_entry = tid - 1, .j_commit_seq_exit = tid,
	};
	struct st_fsync_event fs = {
		.type = ST_EVENT_FSYNC, .pid = tid, .tid = tid, .dev = dev,
		.cgroup_id = cg, .ino = 10, .start_ns = start_ns, .end_ns = end_ns, .comm = "appA",
	};
	assert(correlator_handle_event(m1, &p_start, sizeof(p_start)) == 0);
	assert(correlator_handle_event(m1, &tw, sizeof(tw)) == 0);
	assert(correlator_handle_event(m1, &p_end, sizeof(p_end)) == 0);
	assert(correlator_handle_event(m1, &fs, sizeof(fs)) == 0);
}

/*
 * Test A — Cross-transaction inode reuse.
 * Same inode appears in txn 2 and txn 3. A BIO + throttle interval that finished
 * during txn 2 must NOT be counted as belonging to txn 3.
 */
static void test_regression_a_cross_txn_inode_reuse(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_txn_chain_summary s2, s3;
	struct m2_reconciliation rec;
	uint32_t dev = (7U << 20) | 2U;

	add_m1_txn(&m1, dev, 2, 1001, 1000, 10000);
	add_m1_txn(&m1, dev, 3, 1001, 20000, 30000);

	struct st_m2_inode_finish_event il2 = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 2,
		.inode_dev = dev, .jinode_tid = 2, .ino = 14, .wb_blkcg_id = 2002,
		.start_ns = 1500, .end_ns = 9500, .duration_ns = 8000,
		.flags = ST_M2_INODE_FLAG_HAS_WB_BLKCG,
	};
	struct st_m2_inode_finish_event il3 = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 3,
		.inode_dev = dev, .jinode_tid = 3, .ino = 14, .wb_blkcg_id = 2002,
		.start_ns = 20500, .end_ns = 29500, .duration_ns = 9000,
		.flags = ST_M2_INODE_FLAG_HAS_WB_BLKCG,
	};
	struct st_m2_bio_inode_event bio_t2 = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xaaa1ULL, .bio_seq = 1,
		.bio_dev = dev, .inode_dev = dev, .ino = 14, .wb_blkcg_id = 2002,
		.submit_ns = 2000, .flags = ST_M2_BIO_FLAG_HAS_WB_BLKCG,
	};
	struct st_m2_throtl_event th_t2 = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xaaa1ULL, .bio_seq = 1, .tg_cgroup_id = 2002,
		.entry_ns = 2100, .exit_ns = 9000, .duration_ns = 6900,
		.flags = ST_M2_THROTL_FLAG_HAS_TG_CG | ST_M2_THROTL_FLAG_HAS_BIO_META,
	};

	assert(correlator_m2_handle_event(&m2, &il2, sizeof(il2)) == 0);
	assert(correlator_m2_handle_event(&m2, &il3, sizeof(il3)) == 0);
	assert(correlator_m2_handle_event(&m2, &bio_t2, sizeof(bio_t2)) == 0);
	assert(correlator_m2_handle_event(&m2, &th_t2, sizeof(th_t2)) == 0);

	assert(correlator_m2_summarize_txn(&m2, &m1.txns[0], &s2) == 0);
	assert(correlator_m2_summarize_txn(&m2, &m1.txns[1], &s3) == 0);

	assert(s2.num_matched_bios == 1);
	assert(s2.num_throtl_intervals == 1);
	assert(s2.status == M2_CHAIN_CORRELATED_CROSS_CGROUP);

	assert(s3.num_matched_bios == 0);
	assert(s3.num_throtl_intervals == 0);
	assert(s3.num_bio_before_wait == 1);
	assert(s3.status == M2_CHAIN_PARTIAL_MISSING_LINKS);

	assert(correlator_m2_reconcile(&m2, &m1, &rec) == 0);
	assert(rec.total_bio_submits == 1 && rec.bio_unique_txn == 1 && rec.bio_shared_ambiguous == 0);
	assert(rec.total_throtl_intervals == 1 && rec.throtl_unique_txn == 1 && rec.throtl_shared_ambiguous == 0);

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

/*
 * Test B — Temporal boundary classification.
 * Verify before-wait (completed), pre-wait (in-flight overlapping), during-wait,
 * and after-wait BIOs.
 */
static void test_regression_b_temporal_boundaries(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_txn_chain_summary sum;
	uint32_t dev = (7U << 20) | 2U;

	add_m1_txn(&m1, dev, 10, 1001, 10000, 30000);
	struct st_m2_inode_finish_event il = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 10,
		.inode_dev = dev, .jinode_tid = 10, .ino = 42, .wb_blkcg_id = 2002,
		.start_ns = 15000, .end_ns = 25000, .duration_ns = 10000,
		.flags = ST_M2_INODE_FLAG_HAS_WB_BLKCG,
	};
	/* 1. Submitted before wait, throttle ended before wait -> REJECTED before */
	struct st_m2_bio_inode_event b_before = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xb001ULL, .bio_seq = 1,
		.bio_dev = dev, .inode_dev = dev, .ino = 42, .submit_ns = 5000,
	};
	struct st_m2_throtl_event t_before = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xb001ULL, .bio_seq = 1, .tg_cgroup_id = 2002,
		.entry_ns = 5100, .exit_ns = 12000, .duration_ns = 6900,
	};
	/* 2. Submitted before wait, throttle overlaps wait -> MATCHED (in-flight) */
	struct st_m2_bio_inode_event b_inflight = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xb002ULL, .bio_seq = 2,
		.bio_dev = dev, .inode_dev = dev, .ino = 42, .submit_ns = 14000,
	};
	struct st_m2_throtl_event t_inflight = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xb002ULL, .bio_seq = 2, .tg_cgroup_id = 2002,
		.entry_ns = 14100, .exit_ns = 20000, .duration_ns = 5900,
	};
	/* 3. Submitted during wait, throttle overlaps wait -> MATCHED */
	struct st_m2_bio_inode_event b_during = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xb003ULL, .bio_seq = 3,
		.bio_dev = dev, .inode_dev = dev, .ino = 42, .submit_ns = 18000,
	};
	struct st_m2_throtl_event t_during = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xb003ULL, .bio_seq = 3, .tg_cgroup_id = 2002,
		.entry_ns = 18100, .exit_ns = 27000, .duration_ns = 8900,
	};
	/* 4. Submitted after wait -> REJECTED after */
	struct st_m2_bio_inode_event b_after = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xb004ULL, .bio_seq = 4,
		.bio_dev = dev, .inode_dev = dev, .ino = 42, .submit_ns = 26000,
	};

	assert(correlator_m2_handle_event(&m2, &il, sizeof(il)) == 0);
	assert(correlator_m2_handle_event(&m2, &b_before, sizeof(b_before)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_before, sizeof(t_before)) == 0);
	assert(correlator_m2_handle_event(&m2, &b_inflight, sizeof(b_inflight)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_inflight, sizeof(t_inflight)) == 0);
	assert(correlator_m2_handle_event(&m2, &b_during, sizeof(b_during)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_during, sizeof(t_during)) == 0);
	assert(correlator_m2_handle_event(&m2, &b_after, sizeof(b_after)) == 0);

	assert(correlator_m2_summarize_txn(&m2, &m1.txns[0], &sum) == 0);
	assert(sum.num_matched_bios == 2); /* inflight + during */
	assert(sum.num_bio_before_wait == 1);
	assert(sum.num_bio_after_wait == 1);
	assert(sum.num_throtl_intervals == 2);
	/* Clamped overlap: [15000, 20000]=5000 + [18100, 25000]=6900 = 11900 */
	assert(sum.total_overlap_ns == 11900);
	assert(sum.total_throtl_ns == 5900 + 8900);

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

/*
 * Test C — Shared/ambiguous BIO spanning two transaction waits.
 */
static void test_regression_c_shared_ambiguous_bio(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_reconciliation rec;
	uint32_t dev = (7U << 20) | 2U;

	add_m1_txn(&m1, dev, 2, 1001, 1000, 10000);
	add_m1_txn(&m1, dev, 3, 1001, 12000, 25000);

	struct st_m2_inode_finish_event il2 = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 2,
		.inode_dev = dev, .jinode_tid = 2, .ino = 14, .wb_blkcg_id = 2002,
		.start_ns = 1500, .end_ns = 9500, .duration_ns = 8000,
	};
	struct st_m2_inode_finish_event il3 = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 3,
		.inode_dev = dev, .jinode_tid = 3, .ino = 14, .wb_blkcg_id = 2002,
		.start_ns = 12500, .end_ns = 24500, .duration_ns = 12000,
	};
	/* Single BIO overlapping both txn 2 and txn 3 wait intervals */
	struct st_m2_bio_inode_event b_shared = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xc001ULL, .bio_seq = 5,
		.bio_dev = dev, .inode_dev = dev, .ino = 14, .submit_ns = 3000,
	};
	struct st_m2_throtl_event t_shared = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xc001ULL, .bio_seq = 5, .tg_cgroup_id = 2002,
		.entry_ns = 3100, .exit_ns = 18000, .duration_ns = 14900,
	};

	assert(correlator_m2_handle_event(&m2, &il2, sizeof(il2)) == 0);
	assert(correlator_m2_handle_event(&m2, &il3, sizeof(il3)) == 0);
	assert(correlator_m2_handle_event(&m2, &b_shared, sizeof(b_shared)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_shared, sizeof(t_shared)) == 0);

	assert(correlator_m2_reconcile(&m2, &m1, &rec) == 0);
	assert(rec.total_bio_submits == 1);
	assert(rec.bio_unique_txn == 0);
	assert(rec.bio_shared_ambiguous == 1);
	assert(rec.bio_unassigned == 0);
	assert(rec.total_throtl_intervals == 1);
	assert(rec.throtl_unique_txn == 0);
	assert(rec.throtl_shared_ambiguous == 1);
	assert(rec.throtl_unassigned == 0);

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

/*
 * Test D — Throttle interval uniqueness.
 * Preserve distinct sequential hierarchical intervals (appB -> parent -> root),
 * but never duplicate an interval when the same inode appears twice in one txn.
 */
static void test_regression_d_interval_uniqueness(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_txn_chain_summary sum;
	uint32_t dev = (7U << 20) | 2U;

	add_m1_txn(&m1, dev, 7, 1001, 1000, 20000);
	/* Duplicate inode link records for ino=14 in the same txn */
	struct st_m2_inode_finish_event il_a = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 7,
		.inode_dev = dev, .jinode_tid = 7, .ino = 14, .wb_blkcg_id = 2002,
		.start_ns = 2000, .end_ns = 18000, .duration_ns = 16000,
	};
	struct st_m2_inode_finish_event il_b = il_a;
	struct st_m2_bio_inode_event bio = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xd001ULL, .bio_seq = 9,
		.bio_dev = dev, .inode_dev = dev, .ino = 14, .submit_ns = 3000,
	};
	struct st_m2_throtl_event t_leaf = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xd001ULL, .bio_seq = 9, .tg_cgroup_id = 2002,
		.entry_ns = 3100, .exit_ns = 8100, .duration_ns = 5000,
	};
	struct st_m2_throtl_event t_parent = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xd001ULL, .bio_seq = 9, .tg_cgroup_id = 2000,
		.entry_ns = 8100, .exit_ns = 8150, .duration_ns = 50,
	};
	struct st_m2_throtl_event t_root = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xd001ULL, .bio_seq = 9, .tg_cgroup_id = 1,
		.entry_ns = 8150, .exit_ns = 8160, .duration_ns = 10,
	};

	assert(correlator_m2_handle_event(&m2, &il_a, sizeof(il_a)) == 0);
	assert(correlator_m2_handle_event(&m2, &il_b, sizeof(il_b)) == 0);
	assert(correlator_m2_handle_event(&m2, &bio, sizeof(bio)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_leaf, sizeof(t_leaf)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_parent, sizeof(t_parent)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_root, sizeof(t_root)) == 0);

	assert(correlator_m2_summarize_txn(&m2, &m1.txns[0], &sum) == 0);
	assert(sum.num_matched_bios == 1);      /* NOT 2 */
	assert(sum.num_throtl_intervals == 3);  /* NOT 6; preserves leaf+parent+root */
	assert(sum.total_throtl_ns == 5060);
	assert(sum.total_overlap_ns == 5060);

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

/*
 * Test E — Run-wide reconciliation invariant across unique, shared, unassigned,
 * missing-inode, and non-queue throttle events.
 */
static void test_regression_e_run_wide_reconciliation(void)
{
	struct correlator m1 = {};
	struct correlator_m2 m2 = {};
	struct m2_reconciliation rec;
	uint32_t dev = (7U << 20) | 2U;

	add_m1_txn(&m1, dev, 2, 1001, 1000, 10000);
	add_m1_txn(&m1, dev, 3, 1001, 12000, 25000);

	struct st_m2_inode_finish_event il2 = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 2,
		.inode_dev = dev, .jinode_tid = 2, .ino = 14, .start_ns = 1500, .end_ns = 9500,
	};
	struct st_m2_inode_finish_event il3 = {
		.type = ST_M2_EVENT_JBD2_INODE_FINISH, .fs_dev = dev, .txn_id = 3,
		.inode_dev = dev, .jinode_tid = 3, .ino = 14, .start_ns = 12500, .end_ns = 24500,
	};
	/* Unique to txn 2 */
	struct st_m2_bio_inode_event b1 = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xe001ULL, .bio_seq = 1,
		.bio_dev = dev, .inode_dev = dev, .ino = 14, .submit_ns = 2000,
	};
	struct st_m2_throtl_event t1 = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xe001ULL, .bio_seq = 1, .entry_ns = 2100, .exit_ns = 8000, .duration_ns = 5900,
	};
	/* Shared between txn 2 and txn 3 */
	struct st_m2_bio_inode_event b2 = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xe002ULL, .bio_seq = 2,
		.bio_dev = dev, .inode_dev = dev, .ino = 14, .submit_ns = 4000,
	};
	struct st_m2_throtl_event t2 = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xe002ULL, .bio_seq = 2, .entry_ns = 4100, .exit_ns = 16000, .duration_ns = 11900,
	};
	/* Unassigned (after all waits) */
	struct st_m2_bio_inode_event b3 = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xe003ULL, .bio_seq = 3,
		.bio_dev = dev, .inode_dev = dev, .ino = 14, .submit_ns = 40000,
	};
	struct st_m2_throtl_event t3 = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xe003ULL, .bio_seq = 3, .entry_ns = 40100, .exit_ns = 45000, .duration_ns = 4900,
	};
	/* Missing inode BIO */
	struct st_m2_bio_inode_event b4 = {
		.type = ST_M2_EVENT_BIO_INODE, .bio_ptr = 0xe004ULL, .bio_seq = 4,
		.flags = ST_M2_BIO_FLAG_MISSING_INODE, .submit_ns = 5000,
	};
	/* Unmapped throttle interval */
	struct st_m2_throtl_event t4 = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_POP_TG,
		.dev = dev, .bio_ptr = 0xe099ULL, .bio_seq = 0, .entry_ns = 5000, .exit_ns = 6000, .duration_ns = 1000,
	};
	/* Non-queue event (excluded from total_throtl_intervals) */
	struct st_m2_throtl_event t_cancel = {
		.type = ST_M2_EVENT_THROTL_INTERVAL, .outcome = ST_M2_THROTL_OUTCOME_CANCEL_DISK,
		.dev = dev, .exit_ns = 50000,
	};

	assert(correlator_m2_handle_event(&m2, &il2, sizeof(il2)) == 0);
	assert(correlator_m2_handle_event(&m2, &il3, sizeof(il3)) == 0);
	assert(correlator_m2_handle_event(&m2, &b1, sizeof(b1)) == 0);
	assert(correlator_m2_handle_event(&m2, &t1, sizeof(t1)) == 0);
	assert(correlator_m2_handle_event(&m2, &b2, sizeof(b2)) == 0);
	assert(correlator_m2_handle_event(&m2, &t2, sizeof(t2)) == 0);
	assert(correlator_m2_handle_event(&m2, &b3, sizeof(b3)) == 0);
	assert(correlator_m2_handle_event(&m2, &t3, sizeof(t3)) == 0);
	assert(correlator_m2_handle_event(&m2, &b4, sizeof(b4)) == 0);
	assert(correlator_m2_handle_event(&m2, &t4, sizeof(t4)) == 0);
	assert(correlator_m2_handle_event(&m2, &t_cancel, sizeof(t_cancel)) == 0);

	assert(correlator_m2_reconcile(&m2, &m1, &rec) == 0);
	assert(rec.total_bio_submits == 4);
	assert(rec.bio_missing_inode == 1);
	assert(rec.bio_unique_txn == 1);
	assert(rec.bio_shared_ambiguous == 1);
	assert(rec.bio_unassigned == 2); /* b3 + b4 */
	assert(rec.total_bio_submits ==
	       rec.bio_unique_txn + rec.bio_shared_ambiguous + rec.bio_unassigned);

	assert(rec.total_throtl_intervals == 4);
	assert(rec.throtl_unique_txn == 1);
	assert(rec.throtl_shared_ambiguous == 1);
	assert(rec.throtl_unassigned == 2); /* t3 + t4 */
	assert(rec.total_throtl_intervals ==
	       rec.throtl_unique_txn + rec.throtl_shared_ambiguous + rec.throtl_unassigned);

	correlator_m2_free(&m2);
	correlator_free(&m1);
}

int main(void)
{
	test_stage1_valid_link_and_cgroup_distinction();
	test_stage1_missing_ctx_and_mismatch_rejected();
	test_stage2_bio_inode_and_overwrite_accounting();
	test_stage3_throtl_outcomes_and_reenqueue();
	test_stage4_end_to_end_cross_cgroup_and_missing_links();
	test_stage1_bounded_list_diagnostics();
	test_bio_reuse_stale_throttle_vs_reenqueue_and_dev_fmt();
	test_stage3_unmapped_and_unrelated_throtl_not_linked();
	test_regression_a_cross_txn_inode_reuse();
	test_regression_b_temporal_boundaries();
	test_regression_c_shared_ambiguous_bio();
	test_regression_d_interval_uniqueness();
	test_regression_e_run_wide_reconciliation();
	printf("All Milestone 2 correlator unit tests (Stages 1-4 + Regression A-E) PASSED.\n");
	return 0;
}
