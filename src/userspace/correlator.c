/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 1: Userspace Correlation Engine
 */
#define _POSIX_C_SOURCE 200809L
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmacros.h>

#include "correlator.h"

static void format_dev(uint32_t dev, char *buf, size_t len)
{
	snprintf(buf, len, "%u:%u", major(dev), minor(dev));
}

/*
 * Find an active (non-completed) transaction for (dev, txn_id), or the most
 * recent completed one whose [start_ns, end_ns] overlaps [wait_start, wait_end].
 */
static struct txn_record *find_txn_for_wait(struct correlator *c, uint32_t dev, uint32_t txn_id,
					     uint64_t wait_start, uint64_t wait_end)
{
	struct txn_record *best = NULL;

	for (size_t i = c->num_txns; i > 0; i--) {
		struct txn_record *t = &c->txns[i - 1];

		if (t->dev != dev || t->txn_id != txn_id)
			continue;

		if (!t->completed)
			return t;

		if (t->has_start && t->has_end) {
			if (wait_start <= t->end_ns && wait_end >= t->start_ns)
				return t;
		} else if (!best) {
			best = t;
		}
	}
	return best;
}

static struct txn_record *get_or_create_txn(struct correlator *c, uint32_t dev,
					    uint32_t txn_id, bool is_start_commit)
{
	uint32_t epoch = 0;

	for (size_t i = c->num_txns; i > 0; i--) {
		struct txn_record *t = &c->txns[i - 1];

		if (t->dev != dev || t->txn_id != txn_id)
			continue;

		if (!t->completed)
			return t;

		epoch = t->epoch + 1;
		break;
	}

	if (!is_start_commit && epoch > 0) {
		for (size_t i = c->num_txns; i > 0; i--) {
			if (c->txns[i - 1].dev == dev && c->txns[i - 1].txn_id == txn_id)
				return &c->txns[i - 1];
		}
	}

	if (c->num_txns >= MAX_TRANSACTIONS) {
		fprintf(stderr, "Warning: transaction table full (%d), dropping new txn record\n",
			MAX_TRANSACTIONS);
		return NULL;
	}

	if (c->num_txns == c->cap_txns) {
		size_t new_cap = c->cap_txns ? c->cap_txns * 2 : 128;
		struct txn_record *tmp = realloc(c->txns, new_cap * sizeof(*tmp));
		if (!tmp)
			return NULL;
		c->txns = tmp;
		c->cap_txns = new_cap;
	}

	struct txn_record *t = &c->txns[c->num_txns++];
	memset(t, 0, sizeof(*t));
	t->dev = dev;
	t->txn_id = txn_id;
	t->epoch = epoch;
	return t;
}

static int add_waiter_to_txn(struct txn_record *t, const struct waiter_record *w)
{
	if (!t)
		return -1;
	if (t->num_waiters == t->cap_waiters) {
		size_t new_cap = t->cap_waiters ? t->cap_waiters * 2 : 8;
		struct waiter_record *tmp = realloc(t->waiters, new_cap * sizeof(*tmp));
		if (!tmp)
			return -1;
		t->waiters = tmp;
		t->cap_waiters = new_cap;
	}
	t->waiters[t->num_waiters++] = *w;
	return 0;
}

static void record_fsync_summary(struct correlator *c, const struct fsync_summary *fs)
{
	if (c->num_fsyncs >= MAX_STANDALONE)
		return;
	if (c->num_fsyncs == c->cap_fsyncs) {
		size_t new_cap = c->cap_fsyncs ? c->cap_fsyncs * 2 : 128;
		struct fsync_summary *tmp = realloc(c->fsyncs, new_cap * sizeof(*tmp));
		if (!tmp)
			return;
		c->fsyncs = tmp;
		c->cap_fsyncs = new_cap;
	}
	c->fsyncs[c->num_fsyncs++] = *fs;
}

static void add_pending_wait(struct correlator *c, const struct st_txn_wait_event *w)
{
	for (size_t i = 0; i < MAX_PENDING_WAITS; i++) {
		if (!c->pending[i].used) {
			c->pending[i].used = true;
			c->pending[i].is_fc = false;
			c->pending[i].wait = *w;
			return;
		}
	}
	fprintf(stderr, "Warning: pending wait buffer full, dropping wait event\n");
}

static void add_pending_fc(struct correlator *c, const struct st_fast_commit_event *fc)
{
	for (size_t i = 0; i < MAX_PENDING_WAITS; i++) {
		if (!c->pending[i].used) {
			c->pending[i].used = true;
			c->pending[i].is_fc = true;
			c->pending[i].fc = *fc;
			return;
		}
	}
	fprintf(stderr, "Warning: pending fc buffer full, dropping fast_commit event\n");
}

static void handle_jbd2_phase(struct correlator *c, const struct st_jbd2_phase_event *e)
{
	struct txn_record *t = get_or_create_txn(c, e->dev, e->txn_id,
						 e->phase == ST_JBD2_START_COMMIT);
	if (!t)
		return;

	t->t_handle_count = e->t_handle_count;
	t->t_nr_buffers = e->t_nr_buffers;
	t->t_synchronous_commit = e->t_synchronous_commit;
	t->t_need_data_flush = e->t_need_data_flush;

	switch (e->phase) {
	case ST_JBD2_START_COMMIT:
		t->has_start = true;
		t->start_ns = e->ts_ns;
		break;
	case ST_JBD2_COMMIT_LOCKING:
		t->has_locking = true;
		t->locking_ns = e->ts_ns;
		break;
	case ST_JBD2_COMMIT_FLUSHING:
		t->has_flushing = true;
		t->flushing_ns = e->ts_ns;
		break;
	case ST_JBD2_COMMIT_LOGGING:
		t->has_logging = true;
		t->logging_ns = e->ts_ns;
		break;
	case ST_JBD2_END_COMMIT:
		t->has_end = true;
		t->end_ns = e->ts_ns;
		t->completed = true;
		break;
	default:
		break;
	}

	if (c->verbose) {
		char devbuf[32];
		format_dev(e->dev, devbuf, sizeof(devbuf));
		printf("[PHASE] dev=%s tid=%u phase=%u ts=%" PRIu64 " pid=%u buffers=%u sync=%u\n",
		       devbuf, e->txn_id, e->phase, e->ts_ns, e->pid,
		       e->t_nr_buffers, e->t_synchronous_commit);
	}
}

static void handle_jbd2_stats(struct correlator *c, const struct st_jbd2_stats_event *e)
{
	struct txn_record *t = get_or_create_txn(c, e->dev, e->txn_id, false);
	if (!t)
		return;

	t->has_stats = true;
	t->stats = *e;

	if (c->verbose) {
		char devbuf[32];
		format_dev(e->dev, devbuf, sizeof(devbuf));
		printf("[STATS] dev=%s tid=%u handles=%u blocks=%u logged=%u\n",
		       devbuf, e->txn_id, e->rs_handle_count, e->rs_blocks, e->rs_blocks_logged);
	}
}

static enum fc_exec_result classify_fc_result(const struct st_fast_commit_event *fc, bool has_wait)
{
	bool started = (fc->fc_flags & ST_FC_FLAG_STARTED) != 0;
	bool stopped = (fc->fc_flags & ST_FC_FLAG_STOPPED) != 0;

	if (has_wait) {
		if (!started)
			return FC_RESULT_NONE;
		return FC_RESULT_FALLBACK;
	}
	if (fc->ret < 0)
		return FC_RESULT_FAILED;

	if (!started)
		return FC_RESULT_NOOP;
	if (stopped)
		return (fc->nblks > 0) ? FC_RESULT_PERFORMED : FC_RESULT_NOOP;

	return FC_RESULT_ATTEMPTED_INCOMPLETE;
}

static void handle_fsync(struct correlator *c, const struct st_fsync_event *e)
{
	struct fsync_summary sum;
	int wait_matches = 0;
	int fc_matches = 0;

	memset(&sum, 0, sizeof(sum));
	sum.fsync = *e;
	sum.fc_result = FC_RESULT_NONE;

	for (size_t i = 0; i < MAX_PENDING_WAITS; i++) {
		struct pending_wait_item *p = &c->pending[i];
		if (!p->used)
			continue;

		if (!p->is_fc) {
			if (p->wait.pid == e->pid && p->wait.tid == e->tid &&
			    p->wait.start_ns >= e->start_ns && p->wait.end_ns <= e->end_ns) {
				sum.has_wait = true;
				sum.wait = p->wait;
				wait_matches++;
				p->used = false;
			}
		} else {
			if (p->fc.pid == e->pid && p->fc.tid == e->tid &&
			    p->fc.start_ns >= e->start_ns && p->fc.end_ns <= e->end_ns) {
				sum.has_fc = true;
				sum.fc = p->fc;
				fc_matches++;
				p->used = false;
			}
		}
	}

	/*
	 * Independent waiter insertion: whenever a unique jbd2_complete_transaction
	 * wait is matched (including FC_FALLBACK), associate it with its transaction
	 * unless it was already committed with no active/overlapping transaction.
	 */
	bool already_committed_wait = false;
	struct txn_record *wait_txn = NULL;
	if (sum.has_wait && wait_matches == 1 && fc_matches <= 1) {
		already_committed_wait = tid_geq(sum.wait.j_commit_seq_entry, sum.wait.txn_id);
		wait_txn = find_txn_for_wait(c, sum.wait.dev, sum.wait.txn_id,
					     sum.wait.start_ns, sum.wait.end_ns);
		if (!already_committed_wait || wait_txn != NULL) {
			if (!wait_txn)
				wait_txn = get_or_create_txn(c, sum.wait.dev, sum.wait.txn_id, false);
			struct waiter_record w = {
				.has_fsync = true,
				.fsync = *e,
				.wait = sum.wait,
				.already_committed = already_committed_wait,
				.ambiguous = false,
			};
			if (add_waiter_to_txn(wait_txn, &w) == 0)
				sum.waiter_attached = true;
		}
	}

	/* Mutually exclusive fsync outcome classification */
	if (sum.has_fc && wait_matches <= 1 && fc_matches <= 1)
		sum.fc_result = classify_fc_result(&sum.fc, sum.has_wait);

	if (wait_matches > 1 || fc_matches > 1) {
		sum.outcome = FSYNC_OUTCOME_AMBIGUOUS;
	} else if (sum.has_fc && sum.fc_result != FC_RESULT_NONE) {
		switch (sum.fc_result) {
		case FC_RESULT_FALLBACK:
			sum.outcome = FSYNC_OUTCOME_FC_FALLBACK;
			break;
		case FC_RESULT_PERFORMED:
			sum.outcome = FSYNC_OUTCOME_FAST_COMMIT;
			break;
		case FC_RESULT_NOOP:
			sum.outcome = FSYNC_OUTCOME_FC_NOOP;
			break;
		case FC_RESULT_FAILED:
			sum.outcome = FSYNC_OUTCOME_FC_FAILED;
			break;
		case FC_RESULT_ATTEMPTED_INCOMPLETE:
		default:
			sum.outcome = FSYNC_OUTCOME_FC_INCOMPLETE;
			break;
		}
	} else if (sum.has_wait) {
		if (already_committed_wait && !sum.waiter_attached)
			sum.outcome = FSYNC_OUTCOME_ALREADY_COMMITTED;
		else
			sum.outcome = FSYNC_OUTCOME_TXN_WAIT;
	} else {
		sum.outcome = FSYNC_OUTCOME_NO_WAIT;
	}

	record_fsync_summary(c, &sum);

	if (c->verbose) {
		char devbuf[32];
		format_dev(e->dev, devbuf, sizeof(devbuf));
		printf("[FSYNC] pid=%u tid=%u comm=%s dev=%s ino=%" PRIu64 " datasync=%u dur=%.3fms ret=%d outcome=%d fc_res=%d\n",
		       e->pid, e->tid, e->comm, devbuf, e->ino, e->datasync,
		       (double)(e->end_ns - e->start_ns) / 1e6, e->ret,
		       sum.outcome, sum.fc_result);
	}
}

int correlator_handle_event(void *ctx, void *data, size_t data_sz)
{
	struct correlator *c = ctx;
	const struct st_event *ev = data;

	if (data_sz < sizeof(ev->type))
		return 0;

	c->total_events++;

	switch (ev->type) {
	case ST_EVENT_FSYNC:
		if (data_sz >= sizeof(ev->fsync))
			handle_fsync(c, &ev->fsync);
		break;
	case ST_EVENT_TXN_WAIT:
		if (data_sz >= sizeof(ev->txn_wait)) {
			add_pending_wait(c, &ev->txn_wait);
			if (c->verbose) {
				char devbuf[32];
				format_dev(ev->txn_wait.dev, devbuf, sizeof(devbuf));
				printf("[TXN_WAIT] pid=%u tid=%u dev=%s tid=%u dur=%.3fms ret=%d seq_in=%u seq_out=%u\n",
				       ev->txn_wait.pid, ev->txn_wait.tid, devbuf,
				       ev->txn_wait.txn_id,
				       (double)ev->txn_wait.duration_ns / 1e6,
				       ev->txn_wait.ret,
				       ev->txn_wait.j_commit_seq_entry,
				       ev->txn_wait.j_commit_seq_exit);
			}
		}
		break;
	case ST_EVENT_FAST_COMMIT:
		if (data_sz >= sizeof(ev->fast_commit)) {
			add_pending_fc(c, &ev->fast_commit);
			if (c->verbose) {
				char devbuf[32];
				format_dev(ev->fast_commit.dev, devbuf, sizeof(devbuf));
				printf("[FAST_COMMIT] pid=%u tid=%u dev=%s tid=%u dur=%.3fms ret=%d nblks=%d reason=%d flags=0x%x\n",
				       ev->fast_commit.pid, ev->fast_commit.tid, devbuf,
				       ev->fast_commit.txn_id,
				       (double)ev->fast_commit.duration_ns / 1e6,
				       ev->fast_commit.ret,
				       ev->fast_commit.nblks,
				       ev->fast_commit.reason,
				       ev->fast_commit.fc_flags);
			}
		}
		break;
	case ST_EVENT_JBD2_PHASE:
		if (data_sz >= sizeof(ev->jbd2_phase))
			handle_jbd2_phase(c, &ev->jbd2_phase);
		break;
	case ST_EVENT_JBD2_STATS:
		if (data_sz >= sizeof(ev->jbd2_stats))
			handle_jbd2_stats(c, &ev->jbd2_stats);
		break;
	default:
		c->unknown_events++;
		break;
	}

	return 0;
}

static void flush_unmatched_pending(struct correlator *c)
{
	size_t unmatched_w = 0, unmatched_fc = 0;

	for (size_t i = 0; i < MAX_PENDING_WAITS; i++) {
		struct pending_wait_item *p = &c->pending[i];
		if (!p->used)
			continue;
		if (!p->is_fc) {
			unmatched_w++;
			struct txn_record *t = find_txn_for_wait(c, p->wait.dev, p->wait.txn_id,
								  p->wait.start_ns, p->wait.end_ns);
			if (t) {
				struct waiter_record w = {
					.has_fsync = false,
					.wait = p->wait,
					.already_committed = tid_geq(p->wait.j_commit_seq_entry, p->wait.txn_id),
					.ambiguous = false,
				};
				add_waiter_to_txn(t, &w);
			}
		} else {
			unmatched_fc++;
		}
	}

	if (unmatched_w > 0 || unmatched_fc > 0) {
		printf("\n--- Unmatched Pending Events (no enclosing ext4_sync_file) ---\n");
		printf("  Unmatched jbd2_complete_transaction: %zu\n", unmatched_w);
		printf("  Unmatched ext4_fc_commit:            %zu\n", unmatched_fc);
	}
}

void correlator_print_report(struct correlator *c, uint64_t dropped)
{
	size_t n_txn_wait = 0, n_fc = 0, n_fc_fb = 0, n_fc_noop = 0;
	size_t n_fc_fail = 0, n_fc_inc = 0, n_already = 0, n_nowait = 0, n_ambig = 0;
	char devbuf[32];

	for (size_t i = 0; i < c->num_fsyncs; i++) {
		switch (c->fsyncs[i].outcome) {
		case FSYNC_OUTCOME_TXN_WAIT:          n_txn_wait++; break;
		case FSYNC_OUTCOME_FAST_COMMIT:       n_fc++; break;
		case FSYNC_OUTCOME_FC_FALLBACK:       n_fc_fb++; break;
		case FSYNC_OUTCOME_FC_NOOP:           n_fc_noop++; break;
		case FSYNC_OUTCOME_FC_FAILED:         n_fc_fail++; break;
		case FSYNC_OUTCOME_FC_INCOMPLETE:     n_fc_inc++; break;
		case FSYNC_OUTCOME_ALREADY_COMMITTED: n_already++; break;
		case FSYNC_OUTCOME_NO_WAIT:           n_nowait++; break;
		case FSYNC_OUTCOME_AMBIGUOUS:         n_ambig++; break;
		}
	}

	printf("\n==================== StallTrace Milestone 1 Report ====================\n");
	printf("Total ringbuf events : %" PRIu64 "\n", c->total_events);
	printf("Dropped events (BPF) : %" PRIu64 "%s\n", dropped,
	       dropped > 0 ? "  [WARNING: INCOMPLETE TRACE]" : "");
	printf("Unknown events       : %" PRIu64 "\n", c->unknown_events);
	printf("Observed fsyncs      : %zu\n", c->num_fsyncs);
	printf("  - Full JBD2 wait   : %zu\n", n_txn_wait);
	printf("  - Fast Commit (perf): %zu\n", n_fc);
	printf("  - FC -> JBD2 fallb : %zu\n", n_fc_fb);
	printf("  - FC no-op         : %zu\n", n_fc_noop);
	printf("  - FC failed        : %zu\n", n_fc_fail);
	printf("  - FC incomplete    : %zu\n", n_fc_inc);
	printf("  - Already committed: %zu\n", n_already);
	printf("  - No txn wait      : %zu\n", n_nowait);
	printf("  - Ambiguous        : %zu\n", n_ambig);

	printf("\n--- Per-Transaction Diagnostic Summary (%zu transactions) ---\n", c->num_txns);
	for (size_t i = 0; i < c->num_txns; i++) {
		struct txn_record *t = &c->txns[i];
		format_dev(t->dev, devbuf, sizeof(devbuf));
		printf("\nTxn (dev=%s, tid=%u, epoch=%u):\n", devbuf, t->txn_id, t->epoch);
		printf("  Lifecycle [OBSERVED]: start=%s locking=%s flushing=%s logging=%s end=%s\n",
		       t->has_start ? "yes" : "NO",
		       t->has_locking ? "yes" : "NO",
		       t->has_flushing ? "yes" : "NO",
		       t->has_logging ? "yes" : "NO",
		       t->has_end ? "yes" : "NO");
		if (t->has_start && t->has_end) {
			printf("  Commit total: %.3f ms", (double)(t->end_ns - t->start_ns) / 1e6);
			if (t->has_locking && t->has_flushing)
				printf(" | lock->flush: %.3f ms", (double)(t->flushing_ns - t->locking_ns) / 1e6);
			if (t->has_flushing && t->has_logging)
				printf(" | flush->log: %.3f ms", (double)(t->logging_ns - t->flushing_ns) / 1e6);
			if (t->has_logging && t->has_end)
				printf(" | log->end: %.3f ms", (double)(t->end_ns - t->logging_ns) / 1e6);
			printf("\n");
		}
		if (t->has_stats) {
			printf("  JBD2 stats: handles=%u blocks=%u logged=%u (jiffies: wait=%" PRIu64 " flush=%" PRIu64 " log=%" PRIu64 ")\n",
			       t->stats.rs_handle_count, t->stats.rs_blocks, t->stats.rs_blocks_logged,
			       t->stats.rs_wait, t->stats.rs_flushing, t->stats.rs_logging);
		}
		printf("  Waiters (%zu):\n", t->num_waiters);
		for (size_t j = 0; j < t->num_waiters; j++) {
			struct waiter_record *w = &t->waiters[j];
			if (w->has_fsync) {
				printf("    - pid=%u tid=%u comm=%-15s cgroup=%" PRIu64 " ino=%" PRIu64
				       " datasync=%u fsync=%.3fms txn_wait=%.3fms wait_ret=%d fsync_ret=%d%s\n",
				       w->fsync.pid, w->fsync.tid, w->fsync.comm,
				       w->fsync.cgroup_id, w->fsync.ino, w->fsync.datasync,
				       (double)(w->fsync.end_ns - w->fsync.start_ns) / 1e6,
				       (double)w->wait.duration_ns / 1e6,
				       w->wait.ret, w->fsync.ret,
				       w->already_committed ? " [ALREADY_COMMITTED]" : "");
			} else {
				printf("    - pid=%u tid=%u [NO_EXT4_FSYNC] txn_wait=%.3fms wait_ret=%d\n",
				       w->wait.pid, w->wait.tid,
				       (double)w->wait.duration_ns / 1e6, w->wait.ret);
			}
		}
	}

	if (n_fc > 0 || n_fc_fb > 0 || n_fc_noop > 0 || n_fc_fail > 0 ||
	    n_fc_inc > 0 || n_already > 0 || n_nowait > 0 || n_ambig > 0) {
		printf("\n--- Non-Standard / Fast-Commit / Already-Committed fsyncs ---\n");
		for (size_t i = 0; i < c->num_fsyncs; i++) {
			struct fsync_summary *fs = &c->fsyncs[i];
			if (fs->outcome == FSYNC_OUTCOME_TXN_WAIT)
				continue;
			format_dev(fs->fsync.dev, devbuf, sizeof(devbuf));
			const char *label = "UNKNOWN";
			switch (fs->outcome) {
			case FSYNC_OUTCOME_FAST_COMMIT:       label = "FAST_COMMIT"; break;
			case FSYNC_OUTCOME_FC_FALLBACK:       label = "FC_FALLBACK"; break;
			case FSYNC_OUTCOME_FC_NOOP:           label = "FC_NOOP"; break;
			case FSYNC_OUTCOME_FC_FAILED:         label = "FC_FAILED"; break;
			case FSYNC_OUTCOME_FC_INCOMPLETE:     label = "FC_INCOMPLETE"; break;
			case FSYNC_OUTCOME_ALREADY_COMMITTED: label = "ALREADY_COMMITTED"; break;
			case FSYNC_OUTCOME_NO_WAIT:           label = "NO_TXN_WAIT"; break;
			case FSYNC_OUTCOME_AMBIGUOUS:         label = "AMBIGUOUS"; break;
			default: break;
			}
			printf("  [%s] pid=%u comm=%s dev=%s ino=%" PRIu64 " datasync=%u fsync=%.3fms ret=%d",
			       label, fs->fsync.pid, fs->fsync.comm, devbuf, fs->fsync.ino,
			       fs->fsync.datasync,
			       (double)(fs->fsync.end_ns - fs->fsync.start_ns) / 1e6,
			       fs->fsync.ret);
			if (fs->has_fc)
				printf(" fc_tid=%u fc_dur=%.3fms fc_ret=%d nblks=%d reason=%d",
				       fs->fc.txn_id, (double)fs->fc.duration_ns / 1e6,
				       fs->fc.ret, fs->fc.nblks, fs->fc.reason);
			if (fs->has_wait)
				printf(" wait_tid=%u wait_dur=%.3fms wait_ret=%d",
				       fs->wait.txn_id, (double)fs->wait.duration_ns / 1e6, fs->wait.ret);
			printf("\n");
		}
	}

	flush_unmatched_pending(c);
	printf("=======================================================================\n");
}

void correlator_free(struct correlator *c)
{
	for (size_t i = 0; i < c->num_txns; i++)
		free(c->txns[i].waiters);
	free(c->txns);
	free(c->fsyncs);
}
