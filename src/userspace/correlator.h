/* SPDX-License-Identifier: GPL-2.0 OR MIT */
#ifndef STALLTRACE_USERSPACE_CORRELATOR_H
#define STALLTRACE_USERSPACE_CORRELATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "events.h"

#define MAX_PENDING_WAITS 4096
#define MAX_TRANSACTIONS  4096
#define MAX_STANDALONE    4096

/* Wraparound-safe 32-bit JBD2 tid_t comparison: a >= b */
static inline bool tid_geq(uint32_t a, uint32_t b)
{
	return (int32_t)(a - b) >= 0;
}

struct waiter_record {
	bool has_fsync;
	struct st_fsync_event fsync;
	struct st_txn_wait_event wait;
	bool already_committed;
	bool ambiguous;
};

struct txn_record {
	uint32_t dev;
	uint32_t txn_id;
	uint32_t epoch;
	bool completed;

	bool has_start;
	bool has_locking;
	bool has_flushing;
	bool has_logging;
	bool has_end;
	bool has_stats;

	uint64_t start_ns;
	uint64_t locking_ns;
	uint64_t flushing_ns;
	uint64_t logging_ns;
	uint64_t end_ns;

	uint32_t t_handle_count;
	uint32_t t_nr_buffers;
	uint8_t  t_synchronous_commit;
	uint8_t  t_need_data_flush;

	struct st_jbd2_stats_event stats;

	struct waiter_record *waiters;
	size_t num_waiters;
	size_t cap_waiters;
};

enum fsync_outcome {
	FSYNC_OUTCOME_TXN_WAIT = 1,
	FSYNC_OUTCOME_FAST_COMMIT,
	FSYNC_OUTCOME_FC_FALLBACK,
	FSYNC_OUTCOME_FC_NOOP,
	FSYNC_OUTCOME_FC_FAILED,
	FSYNC_OUTCOME_FC_INCOMPLETE,
	FSYNC_OUTCOME_ALREADY_COMMITTED,
	FSYNC_OUTCOME_NO_WAIT,
	FSYNC_OUTCOME_AMBIGUOUS,
};

enum fc_exec_result {
	FC_RESULT_NONE = 0,
	FC_RESULT_PERFORMED,
	FC_RESULT_NOOP,
	FC_RESULT_FALLBACK,
	FC_RESULT_FAILED,
	FC_RESULT_ATTEMPTED_INCOMPLETE,
};

struct fsync_summary {
	enum fsync_outcome outcome;
	enum fc_exec_result fc_result;
	struct st_fsync_event fsync;
	bool has_wait;
	struct st_txn_wait_event wait;
	bool has_fc;
	struct st_fast_commit_event fc;
	bool waiter_attached;
};

struct pending_wait_item {
	bool used;
	bool is_fc;
	union {
		struct st_txn_wait_event wait;
		struct st_fast_commit_event fc;
	};
};

struct correlator {
	struct txn_record *txns;
	size_t num_txns;
	size_t cap_txns;

	struct pending_wait_item pending[MAX_PENDING_WAITS];

	struct fsync_summary *fsyncs;
	size_t num_fsyncs;
	size_t cap_fsyncs;

	uint64_t total_events;
	uint64_t unknown_events;
	bool verbose;
};

int correlator_handle_event(void *ctx, void *data, size_t data_sz);
void correlator_print_report(struct correlator *c, uint64_t dropped);
void correlator_free(struct correlator *c);

#endif /* STALLTRACE_USERSPACE_CORRELATOR_H */
