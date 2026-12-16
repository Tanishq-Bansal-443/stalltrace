/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 1 Unit Tests for Userspace Correlation Engine
 */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "correlator.h"

static void emit_phase(struct correlator *c, uint32_t dev, uint32_t tid,
		       uint32_t phase, uint64_t ts)
{
	struct st_jbd2_phase_event ev = {
		.type = ST_EVENT_JBD2_PHASE,
		.phase = phase,
		.dev = dev,
		.txn_id = tid,
		.pid = 88,
		.tid = 88,
		.ts_ns = ts,
	};
	assert(correlator_handle_event(c, &ev, sizeof(ev)) == 0);
}

static void emit_txn_wait(struct correlator *c, uint32_t pid, uint32_t tid_k,
			  uint32_t dev, uint32_t txn_id, uint64_t s, uint64_t e,
			  uint32_t seq_in, uint32_t seq_out, int32_t ret)
{
	struct st_txn_wait_event ev = {
		.type = ST_EVENT_TXN_WAIT,
		.pid = pid,
		.tid = tid_k,
		.dev = dev,
		.txn_id = txn_id,
		.ret = ret,
		.start_ns = s,
		.end_ns = e,
		.duration_ns = e - s,
		.j_commit_seq_entry = seq_in,
		.j_commit_seq_exit = seq_out,
	};
	assert(correlator_handle_event(c, &ev, sizeof(ev)) == 0);
}

static void emit_fc(struct correlator *c, uint32_t pid, uint32_t tid_k,
		    uint32_t dev, uint32_t txn_id, uint64_t s, uint64_t e,
		    int32_t ret, int32_t nblks, int32_t reason, uint32_t flags)
{
	struct st_fast_commit_event ev = {
		.type = ST_EVENT_FAST_COMMIT,
		.pid = pid,
		.tid = tid_k,
		.dev = dev,
		.txn_id = txn_id,
		.ret = ret,
		.start_ns = s,
		.end_ns = e,
		.duration_ns = e - s,
		.nblks = nblks,
		.reason = reason,
		.fc_flags = flags,
	};
	assert(correlator_handle_event(c, &ev, sizeof(ev)) == 0);
}

static void emit_fsync(struct correlator *c, uint32_t pid, uint32_t tid_k,
		       uint32_t dev, uint64_t ino, uint8_t datasync,
		       uint64_t s, uint64_t e, int32_t ret)
{
	struct st_fsync_event ev = {
		.type = ST_EVENT_FSYNC,
		.pid = pid,
		.tid = tid_k,
		.dev = dev,
		.cgroup_id = 1,
		.ino = ino,
		.start_ns = s,
		.end_ns = e,
		.ret = ret,
		.datasync = datasync,
		.comm = "test",
	};
	assert(correlator_handle_event(c, &ev, sizeof(ev)) == 0);
}

static void test_fc_fallback_waiter_insertion(void)
{
	struct correlator c = {};
	uint32_t dev = 0x0700;

	emit_phase(&c, dev, 2, ST_JBD2_START_COMMIT, 1100);
	emit_fc(&c, 100, 100, dev, 2, 1050, 1080, 0, 0, 8, ST_FC_FLAG_STARTED | ST_FC_FLAG_STOPPED);
	emit_txn_wait(&c, 100, 100, dev, 2, 1090, 1500, 1, 2, 0);
	emit_phase(&c, dev, 2, ST_JBD2_END_COMMIT, 1490);
	emit_fsync(&c, 100, 100, dev, 12, 0, 1000, 1600, 0);

	assert(c.num_fsyncs == 1);
	assert(c.fsyncs[0].outcome == FSYNC_OUTCOME_FC_FALLBACK);
	assert(c.fsyncs[0].fc_result == FC_RESULT_FALLBACK);
	assert(c.fsyncs[0].waiter_attached == true);

	assert(c.num_txns == 1);
	assert(c.txns[0].txn_id == 2);
	assert(c.txns[0].num_waiters == 1);
	assert(c.txns[0].waiters[0].has_fsync == true);
	assert(c.txns[0].waiters[0].wait.txn_id == 2);

	correlator_free(&c);
}

static void test_multiple_waiters_sharing_txn(void)
{
	struct correlator c = {};
	uint32_t dev = 0x0700;

	emit_phase(&c, dev, 10, ST_JBD2_START_COMMIT, 2100);
	emit_txn_wait(&c, 200, 201, dev, 10, 2050, 2500, 9, 10, 0);
	emit_txn_wait(&c, 200, 202, dev, 10, 2060, 2510, 9, 10, 0);
	emit_phase(&c, dev, 10, ST_JBD2_END_COMMIT, 2490);
	emit_fsync(&c, 200, 201, dev, 21, 0, 2000, 2600, 0);
	emit_fsync(&c, 200, 202, dev, 22, 0, 2010, 2610, 0);

	assert(c.num_fsyncs == 2);
	assert(c.fsyncs[0].outcome == FSYNC_OUTCOME_TXN_WAIT);
	assert(c.fsyncs[1].outcome == FSYNC_OUTCOME_TXN_WAIT);
	assert(c.num_txns == 1);
	assert(c.txns[0].num_waiters == 2);

	correlator_free(&c);
}

static void test_fc_noop_and_success_and_error(void)
{
	struct correlator c = {};
	uint32_t dev = 0x0700;

	/* 1. FC no-op (early return without start/stop tracepoints) */
	emit_fc(&c, 300, 300, dev, 5, 3010, 3020, 0, 0, -1, 0);
	emit_fsync(&c, 300, 300, dev, 30, 0, 3000, 3030, 0);

	/* 2. FC no-op (started & stopped with nblks == 0) */
	emit_fc(&c, 300, 300, dev, 5, 4010, 4020, 0, 0, 0, ST_FC_FLAG_STARTED | ST_FC_FLAG_STOPPED);
	emit_fsync(&c, 300, 300, dev, 30, 0, 4000, 4030, 0);

	/* 3. Successful FC (started & stopped with nblks > 0) */
	emit_fc(&c, 300, 300, dev, 6, 5010, 5200, 0, 3, 0, ST_FC_FLAG_STARTED | ST_FC_FLAG_STOPPED);
	emit_fsync(&c, 300, 300, dev, 30, 0, 5000, 5210, 0);

	/* 4. FC failure (ret < 0, no txn wait) */
	emit_fc(&c, 300, 300, dev, 7, 6010, 6050, -EIO, 0, 3, ST_FC_FLAG_STARTED | ST_FC_FLAG_STOPPED);
	emit_fsync(&c, 300, 300, dev, 30, 0, 6000, 6060, -EIO);

	assert(c.num_fsyncs == 4);
	assert(c.fsyncs[0].outcome == FSYNC_OUTCOME_FC_NOOP);
	assert(c.fsyncs[0].fc_result == FC_RESULT_NOOP);
	assert(c.fsyncs[1].outcome == FSYNC_OUTCOME_FC_NOOP);
	assert(c.fsyncs[1].fc_result == FC_RESULT_NOOP);
	assert(c.fsyncs[2].outcome == FSYNC_OUTCOME_FAST_COMMIT);
	assert(c.fsyncs[2].fc_result == FC_RESULT_PERFORMED);
	assert(c.fsyncs[3].outcome == FSYNC_OUTCOME_FC_FAILED);
	assert(c.fsyncs[3].fc_result == FC_RESULT_FAILED);
	assert(c.num_txns == 0);

	correlator_free(&c);
}

static void test_exclusive_classification_accounting(void)
{
	struct correlator c = {};
	uint32_t dev = 0x0700;

	/* 1. No-wait fsync */
	emit_fsync(&c, 400, 400, dev, 40, 1, 1000, 1050, 0);
	/* 2. Already-committed wait */
	emit_txn_wait(&c, 400, 400, dev, 1, 2010, 2020, 5, 5, 0);
	emit_fsync(&c, 400, 400, dev, 40, 0, 2000, 2030, 0);
	/* 3. Ambiguous (two waits inside one fsync) */
	emit_txn_wait(&c, 400, 400, dev, 11, 3010, 3020, 10, 11, 0);
	emit_txn_wait(&c, 400, 400, dev, 12, 3030, 3040, 11, 12, 0);
	emit_fsync(&c, 400, 400, dev, 40, 0, 3000, 3050, 0);

	assert(c.num_fsyncs == 3);
	assert(c.fsyncs[0].outcome == FSYNC_OUTCOME_NO_WAIT);
	assert(c.fsyncs[1].outcome == FSYNC_OUTCOME_ALREADY_COMMITTED);
	assert(c.fsyncs[1].waiter_attached == false);
	assert(c.fsyncs[2].outcome == FSYNC_OUTCOME_AMBIGUOUS);
	assert(c.fsyncs[2].waiter_attached == false);

	size_t total_classified = 0;
	for (size_t i = 0; i < c.num_fsyncs; i++) {
		assert(c.fsyncs[i].outcome >= FSYNC_OUTCOME_TXN_WAIT &&
		       c.fsyncs[i].outcome <= FSYNC_OUTCOME_AMBIGUOUS);
		total_classified++;
	}
	assert(total_classified == c.num_fsyncs);

	correlator_free(&c);
}

static void test_fc_disabled_jbd2_wait_and_already_committed(void)
{
	struct correlator c = {};
	uint32_t dev = 0x0700;

	/* 1. Fast Commit disabled (fc_flags == 0): conventional JBD2 wait */
	emit_phase(&c, dev, 15, ST_JBD2_START_COMMIT, 7100);
	emit_fc(&c, 500, 500, dev, 15, 7020, 7500, 0, 0, -1, 0);
	emit_txn_wait(&c, 500, 500, dev, 15, 7030, 7490, 14, 15, 0);
	emit_phase(&c, dev, 15, ST_JBD2_END_COMMIT, 7480);
	emit_fsync(&c, 500, 500, dev, 50, 0, 7000, 7510, 0);

	/* 2. Fast Commit disabled (fc_flags == 0): already-committed transaction */
	emit_fc(&c, 500, 500, dev, 15, 8020, 8040, 0, 0, -1, 0);
	emit_txn_wait(&c, 500, 500, dev, 15, 8025, 8035, 16, 16, 0);
	emit_fsync(&c, 500, 500, dev, 50, 0, 8000, 8050, 0);

	assert(c.num_fsyncs == 2);

	assert(c.fsyncs[0].fc_result == FC_RESULT_NONE);
	assert(c.fsyncs[0].outcome == FSYNC_OUTCOME_TXN_WAIT);
	assert(c.fsyncs[0].waiter_attached == true);
	assert(c.num_txns == 1);
	assert(c.txns[0].txn_id == 15);
	assert(c.txns[0].num_waiters == 1);

	assert(c.fsyncs[1].fc_result == FC_RESULT_NONE);
	assert(c.fsyncs[1].outcome == FSYNC_OUTCOME_ALREADY_COMMITTED);
	assert(c.fsyncs[1].waiter_attached == false);
	assert(c.txns[0].num_waiters == 1);

	correlator_free(&c);
}

int main(void)
{
	test_fc_fallback_waiter_insertion();
	test_multiple_waiters_sharing_txn();
	test_fc_noop_and_success_and_error();
	test_exclusive_classification_accounting();
	test_fc_disabled_jbd2_wait_and_already_committed();
	printf("All Milestone 1 correlator unit tests PASSED.\n");
	return 0;
}
