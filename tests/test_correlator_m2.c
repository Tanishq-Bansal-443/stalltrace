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
	assert(sum.status == M2_CHAIN_COMPLETE_CROSS_CGROUP);
	assert(sum.num_valid_inodes == 1);
	assert(sum.num_matched_bios == 1);
	assert(sum.num_throtl_intervals == 2);
	assert(sum.total_throtl_ns == 30000); /* 10000 + 20000, wrong_seq excluded */
	assert(sum.max_throtl_ns == 20000);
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
	assert(sum.status == M2_CHAIN_COMPLETE_CROSS_CGROUP);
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
	printf("All Milestone 2 correlator unit tests (Stages 1-4 + Stage 3 regression) PASSED.\n");
	return 0;
}
