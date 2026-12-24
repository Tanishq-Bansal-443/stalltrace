/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 2: Userspace Causality Correlator
 * Stage 1: JBD2 transaction-to-inode correlation.
 */
#define _POSIX_C_SOURCE 200809L
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmacros.h>

#include "correlator_m2.h"

/*
 * Decode raw Linux kernel dev_t ((major << 20) | minor) directly.
 * Do not use glibc major()/minor(), which expects glibc dev_t encoding.
 */
void correlator_m2_format_dev(uint32_t dev, char *buf, size_t len)
{
	snprintf(buf, len, "%u:%u", dev >> 20, dev & ((1U << 20) - 1));
}

static void format_dev(uint32_t dev, char *buf, size_t len)
{
	correlator_m2_format_dev(dev, buf, len);
}

static int push_txn_finish(struct correlator_m2 *c, const struct st_m2_txn_finish_event *e)
{
	if (c->num_txn_finishes == c->cap_txn_finishes) {
		size_t new_cap = c->cap_txn_finishes ? c->cap_txn_finishes * 2 : 128;
		struct st_m2_txn_finish_event *tmp =
			realloc(c->txn_finishes, new_cap * sizeof(*tmp));
		if (!tmp)
			return -1;
		c->txn_finishes = tmp;
		c->cap_txn_finishes = new_cap;
	}
	c->txn_finishes[c->num_txn_finishes++] = *e;
	return 0;
}

static int push_inode_link(struct correlator_m2 *c, const struct m2_txn_inode_link *link)
{
	if (c->num_inode_links == c->cap_inode_links) {
		size_t new_cap = c->cap_inode_links ? c->cap_inode_links * 2 : 256;
		struct m2_txn_inode_link *tmp =
			realloc(c->inode_links, new_cap * sizeof(*tmp));
		if (!tmp)
			return -1;
		c->inode_links = tmp;
		c->cap_inode_links = new_cap;
	}
	c->inode_links[c->num_inode_links++] = *link;
	return 0;
}

static int push_bio_event(struct correlator_m2 *c, const struct st_m2_bio_inode_event *e)
{
	if (c->num_bio_events == c->cap_bio_events) {
		size_t new_cap = c->cap_bio_events ? c->cap_bio_events * 2 : 256;
		struct st_m2_bio_inode_event *tmp =
			realloc(c->bio_events, new_cap * sizeof(*tmp));
		if (!tmp)
			return -1;
		c->bio_events = tmp;
		c->cap_bio_events = new_cap;
	}
	c->bio_events[c->num_bio_events++] = *e;
	return 0;
}

static void handle_bio_inode(struct correlator_m2 *c, const struct st_m2_bio_inode_event *e)
{
	if (e->flags & ST_M2_BIO_FLAG_MISSING_INODE)
		c->bio_missing_inode++;
	if (e->flags & ST_M2_BIO_FLAG_OVERWRITE)
		c->bio_overwrite++;
	if (e->flags & ST_M2_BIO_FLAG_MAP_FAIL)
		c->bio_map_fail++;

	if (push_bio_event(c, e) != 0)
		fprintf(stderr, "Warning: failed to store M2 bio inode event\n");

	if (c->verbose) {
		char bdev[32], idev[32];
		format_dev(e->bio_dev, bdev, sizeof(bdev));
		format_dev(e->inode_dev, idev, sizeof(idev));
		printf("[M2_BIO_INODE] bio=0x%" PRIx64 " seq=%" PRIu64 " prev_seq=%" PRIu64
		       " bdev=%s sector=%" PRIu64 " size=%u idev=%s ino=%" PRIu64
		       " wb_blkcg=%" PRIu64 " bio_blkcg=%" PRIu64 " flags=0x%x\n",
		       e->bio_ptr, e->bio_seq, e->prev_bio_seq, bdev, e->bi_sector,
		       e->bi_size, idev, e->ino, e->wb_blkcg_id, e->bio_blkcg_id, e->flags);
	}
}

static int push_throtl_event(struct correlator_m2 *c, const struct st_m2_throtl_event *e)
{
	if (c->num_throtl_events == c->cap_throtl_events) {
		size_t new_cap = c->cap_throtl_events ? c->cap_throtl_events * 2 : 256;
		struct st_m2_throtl_event *tmp =
			realloc(c->throtl_events, new_cap * sizeof(*tmp));
		if (!tmp)
			return -1;
		c->throtl_events = tmp;
		c->cap_throtl_events = new_cap;
	}
	c->throtl_events[c->num_throtl_events++] = *e;
	return 0;
}

static void handle_throtl_event(struct correlator_m2 *c, const struct st_m2_throtl_event *e)
{
	switch (e->outcome) {
	case ST_M2_THROTL_OUTCOME_POP_TG:
		c->throtl_pop_tg++;
		if (!(e->flags & ST_M2_THROTL_FLAG_HAS_BIO_META))
			c->throtl_unmapped_bio++;
		break;
	case ST_M2_THROTL_OUTCOME_REENQUEUE:
		c->throtl_reenqueue++;
		if (!(e->flags & ST_M2_THROTL_FLAG_HAS_BIO_META))
			c->throtl_unmapped_bio++;
		break;
	case ST_M2_THROTL_OUTCOME_COMPLETE:
		c->throtl_complete_bypass++;
		break;
	case ST_M2_THROTL_OUTCOME_CANCEL_DISK:
		c->throtl_cancel_disk++;
		break;
	case ST_M2_THROTL_OUTCOME_STALE_REUSE:
		c->throtl_stale_reuse++;
		break;
	default:
		break;
	}

	if (push_throtl_event(c, e) != 0)
		fprintf(stderr, "Warning: failed to store M2 throtl event\n");

	if (c->verbose) {
		char devbuf[32];
		format_dev(e->dev, devbuf, sizeof(devbuf));
		printf("[M2_THROTL] outcome=%u dev=%s bio=0x%" PRIx64 " seq=%" PRIu64
		       " tg=0x%" PRIx64 " tg_cg=%" PRIu64 " sector=%" PRIu64 " size=%u"
		       " entry=%" PRIu64 " exit=%" PRIu64 " dur=%.3fms flags=0x%x\n",
		       e->outcome, devbuf, e->bio_ptr, e->bio_seq,
		       e->tg_ptr, e->tg_cgroup_id, e->bi_sector, e->bi_size,
		       e->entry_ns, e->exit_ns,
		       (double)e->duration_ns / 1e6, e->flags);
	}
}

static void handle_txn_finish(struct correlator_m2 *c, const struct st_m2_txn_finish_event *e)
{
	if (e->flags & ST_M2_TXN_FLAG_HAS_FINISH_CB)
		c->txn_has_finish_cb++;
	else
		c->txn_no_finish_cb++;

	if (e->flags & ST_M2_TXN_FLAG_INODE_LIST_EMPTY)
		c->txn_inode_list_empty++;
	else if (!(e->flags & ST_M2_TXN_FLAG_LIST_READ_ERR))
		c->txn_inode_list_nonempty++;

	if (e->flags & ST_M2_TXN_FLAG_INODE_LIST_TRUNC)
		c->txn_inode_list_trunc++;
	if (e->flags & ST_M2_TXN_FLAG_LIST_READ_ERR)
		c->txn_inode_list_read_err++;
	c->txn_inodes_traversed += e->inodes_traversed;

	if (push_txn_finish(c, e) != 0)
		fprintf(stderr, "Warning: failed to store M2 txn finish event\n");

	if (c->verbose) {
		char devbuf[32];
		format_dev(e->dev, devbuf, sizeof(devbuf));
		printf("[M2_TXN_FINISH] dev=%s tid=%u depth=%u start=%" PRIu64 " end=%" PRIu64
		       " dur=%.3fms ret=%d cb=%u list_empty=%u traversed=%u trunc=%u read_err=%u raw_cnt=%u",
		       devbuf, e->txn_id, e->nest_depth, e->start_ns, e->end_ns,
		       (double)e->duration_ns / 1e6, e->ret,
		       (e->flags & ST_M2_TXN_FLAG_HAS_FINISH_CB) ? 1 : 0,
		       (e->flags & ST_M2_TXN_FLAG_INODE_LIST_EMPTY) ? 1 : 0,
		       e->inodes_traversed,
		       (e->flags & ST_M2_TXN_FLAG_INODE_LIST_TRUNC) ? 1 : 0,
		       (e->flags & ST_M2_TXN_FLAG_LIST_READ_ERR) ? 1 : 0,
		       e->raw_flags_count);
		for (uint32_t i = 0; i < e->raw_flags_count && i < ST_M2_MAX_RAW_INODE_FLAGS; i++)
			printf(" iflags[%u]=0x%" PRIx64, i, e->raw_i_flags[i]);
		printf("\n");
	}
}

static void handle_inode_finish(struct correlator_m2 *c, const struct st_m2_inode_finish_event *e)
{
	struct m2_txn_inode_link link = {
		.fs_dev = e->fs_dev,
		.txn_id = e->txn_id,
		.inode_dev = e->inode_dev,
		.jinode_tid = e->jinode_tid,
		.ino = e->ino,
		.wb_blkcg_id = e->wb_blkcg_id,
		.wb_memcg_id = e->wb_memcg_id,
		.task_cgroup_id = e->task_cgroup_id,
		.start_ns = e->start_ns,
		.end_ns = e->end_ns,
		.duration_ns = e->duration_ns,
		.raw_i_flags = e->raw_i_flags,
		.dirty_start_page = e->dirty_start_page,
		.dirty_end_page = e->dirty_end_page,
		.ret = e->ret,
		.flags = e->flags,
		.valid_ctx = true,
	};

	if (e->flags & ST_M2_INODE_FLAG_MISSING_CTX) {
		c->inode_missing_ctx++;
		link.valid_ctx = false;
	}
	if (e->flags & ST_M2_INODE_FLAG_MISSING_INODE) {
		c->inode_missing_inode++;
		link.valid_ctx = false;
	}
	if (e->flags & ST_M2_INODE_FLAG_CTX_OVERFLOW) {
		c->inode_ctx_overflow++;
		link.valid_ctx = false;
	}
	if (e->flags & ST_M2_INODE_FLAG_DEV_MISMATCH) {
		c->inode_dev_mismatch++;
		link.valid_ctx = false;
	}
	if (e->flags & ST_M2_INODE_FLAG_TID_MISMATCH) {
		c->inode_tid_mismatch++;
		link.valid_ctx = false;
	}

	if (push_inode_link(c, &link) != 0)
		fprintf(stderr, "Warning: failed to store M2 inode finish event\n");

	if (c->verbose) {
		char fsdev[32], idev[32];
		format_dev(e->fs_dev, fsdev, sizeof(fsdev));
		format_dev(e->inode_dev, idev, sizeof(idev));
		printf("[M2_INODE_FINISH] fs_dev=%s tid=%u idev=%s ino=%" PRIu64
		       " wb_blkcg=%" PRIu64 " wb_memcg=%" PRIu64 " task_cg=%" PRIu64
		       " start=%" PRIu64 " end=%" PRIu64 " dur=%.3fms ret=%d"
		       " iflags=0x%" PRIx64 " pages=[%" PRIu64 ",%" PRIu64 "]"
		       " flags=0x%x valid=%d\n",
		       fsdev, e->txn_id, idev, e->ino,
		       e->wb_blkcg_id, e->wb_memcg_id, e->task_cgroup_id,
		       e->start_ns, e->end_ns,
		       (double)e->duration_ns / 1e6, e->ret,
		       e->raw_i_flags, e->dirty_start_page, e->dirty_end_page,
		       e->flags, link.valid_ctx ? 1 : 0);
	}
}

int correlator_m2_handle_event(void *ctx, void *data, size_t data_sz)
{
	struct correlator_m2 *c = ctx;
	const struct st_m2_event *ev = data;

	if (data_sz < sizeof(ev->type))
		return 0;

	c->total_events++;

	switch (ev->type) {
	case ST_M2_EVENT_JBD2_TXN_FINISH:
		if (data_sz >= sizeof(ev->txn_finish))
			handle_txn_finish(c, &ev->txn_finish);
		break;
	case ST_M2_EVENT_JBD2_INODE_FINISH:
		if (data_sz >= sizeof(ev->inode_finish))
			handle_inode_finish(c, &ev->inode_finish);
		break;
	case ST_M2_EVENT_BIO_INODE:
		if (data_sz >= sizeof(ev->bio_inode))
			handle_bio_inode(c, &ev->bio_inode);
		break;
	case ST_M2_EVENT_THROTL_INTERVAL:
		if (data_sz >= sizeof(ev->throtl))
			handle_throtl_event(c, &ev->throtl);
		break;
	default:
		c->unknown_events++;
		break;
	}

	return 0;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t ua = *(const uint64_t *)a;
	uint64_t ub = *(const uint64_t *)b;
	return (ua > ub) - (ua < ub);
}

static void print_throtl_latency_dist(const struct correlator_m2 *c)
{
	size_t n = 0;
	for (size_t i = 0; i < c->num_throtl_events; i++) {
		uint32_t out = c->throtl_events[i].outcome;
		if (out == ST_M2_THROTL_OUTCOME_POP_TG ||
		    out == ST_M2_THROTL_OUTCOME_REENQUEUE)
			n++;
	}
	if (n == 0)
		return;

	uint64_t *durs = malloc(n * sizeof(*durs));
	if (!durs)
		return;

	size_t k = 0;
	for (size_t i = 0; i < c->num_throtl_events; i++) {
		uint32_t out = c->throtl_events[i].outcome;
		if (out == ST_M2_THROTL_OUTCOME_POP_TG ||
		    out == ST_M2_THROTL_OUTCOME_REENQUEUE)
			durs[k++] = c->throtl_events[i].duration_ns;
	}
	qsort(durs, k, sizeof(*durs), cmp_u64);

	size_t p50_idx = (k - 1) / 2;
	size_t p95_idx = ((k - 1) * 95) / 100;
	printf("Stage 3 queue wait   : n=%zu min=%.3fms p50=%.3fms p95=%.3fms max=%.3fms\n",
	       k, (double)durs[0] / 1e6, (double)durs[p50_idx] / 1e6,
	       (double)durs[p95_idx] / 1e6, (double)durs[k - 1] / 1e6);
	free(durs);
}

void correlator_m2_print_report(const struct correlator_m2 *c,
				const struct st_m2_counters *bpf_cnt)
{
	size_t valid_links = 0;
	for (size_t i = 0; i < c->num_inode_links; i++) {
		if (c->inode_links[i].valid_ctx)
			valid_links++;
	}

	printf("\n==================== StallTrace Milestone 2 Report ====================\n");
	printf("Total M2 events      : %" PRIu64 "\n", c->total_events);
	printf("Unknown M2 events    : %" PRIu64 "\n", c->unknown_events);
	if (bpf_cnt) {
		printf("Dropped events (BPF) : %" PRIu64 "%s\n", bpf_cnt->dropped_events,
		       bpf_cnt->dropped_events > 0 ? "  [WARNING: INCOMPLETE TRACE]" : "");
		printf("BPF inode errors     : missing_ctx=%" PRIu64 " missing_inode=%" PRIu64
		       " ctx_overflow=%" PRIu64 " cb_overflow=%" PRIu64
		       " map_fail=%" PRIu64 " orphan_exit=%" PRIu64 "\n",
		       bpf_cnt->inode_missing_ctx, bpf_cnt->inode_missing_inode,
		       bpf_cnt->inode_ctx_overflow, bpf_cnt->inode_cb_overflow,
		       bpf_cnt->inode_map_fail, bpf_cnt->inode_orphan_exit);
		printf("BPF txn ctx errors   : overflow=%" PRIu64 " map_fail=%" PRIu64
		       " orphan_exit=%" PRIu64 "\n",
		       bpf_cnt->txn_ctx_overflow, bpf_cnt->txn_map_fail,
		       bpf_cnt->txn_orphan_exit);
	}
	printf("Stage 1 [OBSERVED]   : txn_finishes=%zu inode_finishes=%zu valid_links=%zu\n",
	       c->num_txn_finishes, c->num_inode_links, valid_links);
	printf("Stage 1 list diag    : has_cb=%" PRIu64 " no_cb=%" PRIu64
	       " list_empty=%" PRIu64 " list_nonempty=%" PRIu64
	       " traversed=%" PRIu64 " trunc=%" PRIu64 " read_err=%" PRIu64 "\n",
	       c->txn_has_finish_cb, c->txn_no_finish_cb,
	       c->txn_inode_list_empty, c->txn_inode_list_nonempty,
	       c->txn_inodes_traversed, c->txn_inode_list_trunc,
	       c->txn_inode_list_read_err);
	printf("Stage 1 gaps         : missing_ctx=%" PRIu64 " missing_inode=%" PRIu64
	       " dev_mismatch=%" PRIu64 " tid_mismatch=%" PRIu64 " ctx_overflow=%" PRIu64 "\n",
	       c->inode_missing_ctx, c->inode_missing_inode,
	       c->inode_dev_mismatch, c->inode_tid_mismatch, c->inode_ctx_overflow);
	printf("Stage 2 [OBSERVED]   : bio_submits=%zu\n", c->num_bio_events);
	printf("Stage 2 gaps         : missing_inode=%" PRIu64 " overwrite=%" PRIu64
	       " map_fail=%" PRIu64 "\n",
	       c->bio_missing_inode, c->bio_overwrite, c->bio_map_fail);
	if (bpf_cnt) {
		printf("BPF bio info         : bio_noop_null=%" PRIu64 "\n", bpf_cnt->bio_null);
		printf("BPF bio errors       : missing_inode=%" PRIu64
		       " overwrite=%" PRIu64 " map_fail=%" PRIu64 "\n",
		       bpf_cnt->bio_missing_inode,
		       bpf_cnt->bio_map_overwrite, bpf_cnt->bio_map_fail);
	}
	printf("Stage 3 [OBSERVED]   : pop_tg=%" PRIu64 " reenqueue=%" PRIu64
	       " complete_bypass=%" PRIu64 " cancel_disk=%" PRIu64
	       " stale_reuse=%" PRIu64 " unmapped_bio=%" PRIu64 "\n",
	       c->throtl_pop_tg, c->throtl_reenqueue,
	       c->throtl_complete_bypass, c->throtl_cancel_disk,
	       c->throtl_stale_reuse, c->throtl_unmapped_bio);
	print_throtl_latency_dist(c);
	if (bpf_cnt) {
		printf("BPF throtl counters  : enqueues=%" PRIu64 " enq_mapped=%" PRIu64
		       " tg_pops=%" PRIu64 " top_level_pops=%" PRIu64
		       " pop_unmatched=%" PRIu64 " reenqueue=%" PRIu64
		       " complete_bypass=%" PRIu64 " cancel=%" PRIu64
		       " stale_cleaned=%" PRIu64 " stale_on_submit=%" PRIu64
		       " stale_on_enqueue=%" PRIu64 " map_fail=%" PRIu64 "\n",
		       bpf_cnt->throtl_enqueues, bpf_cnt->throtl_enqueues_mapped,
		       bpf_cnt->throtl_tg_pops, bpf_cnt->throtl_top_level_pops,
		       bpf_cnt->throtl_pop_unmatched, bpf_cnt->throtl_reenqueue,
		       bpf_cnt->throtl_complete_while_queued, bpf_cnt->throtl_cancel_events,
		       bpf_cnt->throtl_stale_cleaned, bpf_cnt->throtl_stale_on_submit,
		       bpf_cnt->throtl_stale_on_enqueue, bpf_cnt->throtl_map_fail);
	}
	printf("=======================================================================\n");
}

static const char *chain_status_str(enum m2_chain_status st)
{
	switch (st) {
	case M2_CHAIN_INCOMPLETE_NO_INODES:   return "INCOMPLETE_NO_INODES";
	case M2_CHAIN_PARTIAL_MISSING_LINKS:  return "PARTIAL_MISSING_LINKS";
	case M2_CHAIN_NO_THROTTLE_OBSERVED:   return "NO_THROTTLE_OBSERVED";
	case M2_CHAIN_CORRELATED_SAME_CGROUP: return "CORRELATED_SAME_CGROUP";
	case M2_CHAIN_CORRELATED_CROSS_CGROUP:return "CORRELATED_CROSS_CGROUP";
	case M2_CHAIN_AMBIGUOUS_OVERLAP:      return "AMBIGUOUS_OVERLAP";
	default:                              return "UNKNOWN";
	}
}

static bool throtl_is_queue_interval(const struct st_m2_throtl_event *te)
{
	return te->outcome == ST_M2_THROTL_OUTCOME_POP_TG ||
	       te->outcome == ST_M2_THROTL_OUTCOME_REENQUEUE;
}

static bool inode_link_has_wait_bounds(const struct m2_txn_inode_link *il)
{
	return il->start_ns > 0 && il->end_ns >= il->start_ns;
}

/*
 * Return true if [te->entry_ns, te->exit_ns] overlaps [il->start_ns, il->end_ns]
 * and store the clamped overlap duration in *overlap_ns.
 */
static bool throtl_overlaps_wait(const struct st_m2_throtl_event *te,
				 const struct m2_txn_inode_link *il,
				 uint64_t *overlap_ns)
{
	if (!inode_link_has_wait_bounds(il))
		return false;
	if (te->exit_ns < te->entry_ns)
		return false;
	if (te->entry_ns > il->end_ns || te->exit_ns < il->start_ns)
		return false;
	if (overlap_ns) {
		uint64_t s = te->entry_ns > il->start_ns ? te->entry_ns : il->start_ns;
		uint64_t e = te->exit_ns < il->end_ns ? te->exit_ns : il->end_ns;
		*overlap_ns = e - s;
	}
	return true;
}

/*
 * Check whether BIO event `be` has any exact (bio_seq, bio_ptr) queue throttle
 * interval overlapping inode wait `il`.
 */
static bool bio_has_overlapping_throtl(const struct correlator_m2 *c,
				       const struct st_m2_bio_inode_event *be,
				       const struct m2_txn_inode_link *il)
{
	if (be->bio_seq == 0)
		return false;
	for (size_t t = 0; t < c->num_throtl_events; t++) {
		const struct st_m2_throtl_event *te = &c->throtl_events[t];
		if (!throtl_is_queue_interval(te))
			continue;
		if (te->bio_seq != be->bio_seq || te->bio_ptr != be->bio_ptr)
			continue;
		if (throtl_overlaps_wait(te, il, NULL))
			return true;
	}
	return false;
}

/*
 * Temporal classification of BIO submission `be` relative to inode wait `il`:
 *   1 = submitted during [il->start_ns, il->end_ns]
 *   2 = submitted before il->start_ns, but has an overlapping throttle interval (in-flight)
 *   0 = excluded (before wait without observed overlap, or after wait, or missing bounds)
 */
enum m2_bio_temporal_class {
	M2_BIO_TEMP_MISSING_BOUNDS = -3,
	M2_BIO_TEMP_AFTER_WAIT     = -2,
	M2_BIO_TEMP_BEFORE_WAIT    = -1,
	M2_BIO_TEMP_DURING_WAIT    =  1,
	M2_BIO_TEMP_INFLIGHT_OVLP  =  2,
};

static enum m2_bio_temporal_class classify_bio_for_wait(const struct correlator_m2 *c,
							const struct st_m2_bio_inode_event *be,
							const struct m2_txn_inode_link *il)
{
	if (!inode_link_has_wait_bounds(il))
		return M2_BIO_TEMP_MISSING_BOUNDS;
	if (be->submit_ns > il->end_ns)
		return M2_BIO_TEMP_AFTER_WAIT;
	if (be->submit_ns >= il->start_ns)
		return M2_BIO_TEMP_DURING_WAIT;
	if (bio_has_overlapping_throtl(c, be, il))
		return M2_BIO_TEMP_INFLIGHT_OVLP;
	return M2_BIO_TEMP_BEFORE_WAIT;
}

/*
 * Internal helper that evaluates one transaction and optionally records
 * per-BIO and per-throttle membership masks for deduplication and run-wide
 * reconciliation.
 */
static int evaluate_txn(const struct correlator_m2 *c,
			const struct txn_record *txn,
			struct m2_txn_chain_summary *out,
			uint8_t *bio_matched_mask,
			uint8_t *throtl_overlap_mask)
{
	bool *bio_seen = NULL;
	bool *throtl_seen = NULL;
	bool *throtl_nonov_seen = NULL;
	bool *bypass_seen = NULL;

	if (!c || !txn || !out)
		return -1;

	memset(out, 0, sizeof(*out));
	out->dev = txn->dev;
	out->txn_id = txn->txn_id;
	out->epoch = txn->epoch;
	out->num_waiters = txn->num_waiters;

	for (size_t j = 0; j < txn->num_waiters; j++) {
		if (txn->waiters[j].has_fsync && txn->waiters[j].fsync.cgroup_id != 0) {
			out->waiter_cgroup_id = txn->waiters[j].fsync.cgroup_id;
			break;
		}
	}

	if (c->num_bio_events > 0) {
		bio_seen = calloc(c->num_bio_events, sizeof(*bio_seen));
		if (!bio_seen)
			return -1;
	}
	if (c->num_throtl_events > 0) {
		throtl_seen = calloc(c->num_throtl_events, sizeof(*throtl_seen));
		throtl_nonov_seen = calloc(c->num_throtl_events, sizeof(*throtl_nonov_seen));
		bypass_seen = calloc(c->num_throtl_events, sizeof(*bypass_seen));
		if (!throtl_seen || !throtl_nonov_seen || !bypass_seen) {
			free(bio_seen);
			free(throtl_seen);
			free(throtl_nonov_seen);
			free(bypass_seen);
			return -1;
		}
	}

	for (size_t i = 0; i < c->num_inode_links; i++) {
		const struct m2_txn_inode_link *il = &c->inode_links[i];

		if (il->fs_dev != txn->dev || il->txn_id != txn->txn_id)
			continue;

		/* Reject links whose Stage 1 context was missing, overflowed, or mismatched. */
		if (!il->valid_ctx) {
			out->num_invalid_inodes++;
			continue;
		}

		out->num_valid_inodes++;
		if (out->waiter_cgroup_id != 0 && il->wb_blkcg_id != 0 &&
		    il->wb_blkcg_id != out->waiter_cgroup_id) {
			out->cross_cgroup_inode = true;
		}

		if (!inode_link_has_wait_bounds(il)) {
			out->num_missing_wait_bounds++;
			continue;
		}

		/* Correlate Stage 2 BIO submissions for this exact (inode_dev, ino) with wait bounds. */
		for (size_t b = 0; b < c->num_bio_events; b++) {
			const struct st_m2_bio_inode_event *be = &c->bio_events[b];
			enum m2_bio_temporal_class tc;

			if (be->flags & ST_M2_BIO_FLAG_MISSING_INODE)
				continue;
			if (be->inode_dev != il->inode_dev || be->ino != il->ino)
				continue;

			tc = classify_bio_for_wait(c, be, il);
			if (tc == M2_BIO_TEMP_BEFORE_WAIT) {
				out->num_bio_before_wait++;
				continue;
			}
			if (tc == M2_BIO_TEMP_AFTER_WAIT) {
				out->num_bio_after_wait++;
				continue;
			}
			if (tc == M2_BIO_TEMP_MISSING_BOUNDS)
				continue;

			if (!bio_seen[b]) {
				bio_seen[b] = true;
				out->num_matched_bios++;
				if (bio_matched_mask)
					bio_matched_mask[b] = 1;
			}

			/* Exact (bio_seq, bio_ptr) join to Stage 3 throttle intervals. */
			for (size_t t = 0; t < c->num_throtl_events; t++) {
				const struct st_m2_throtl_event *te = &c->throtl_events[t];
				uint64_t ov_ns = 0;

				if (te->outcome == ST_M2_THROTL_OUTCOME_CANCEL_DISK ||
				    te->outcome == ST_M2_THROTL_OUTCOME_STALE_REUSE)
					continue;
				if (te->bio_seq == 0 || te->bio_seq != be->bio_seq)
					continue;
				if (te->bio_ptr != be->bio_ptr)
					continue;

				if (te->outcome == ST_M2_THROTL_OUTCOME_COMPLETE) {
					if (!bypass_seen[t]) {
						bypass_seen[t] = true;
						out->num_throtl_complete_bypass++;
					}
					continue;
				}

				if (!throtl_overlaps_wait(te, il, &ov_ns)) {
					if (!throtl_nonov_seen[t]) {
						throtl_nonov_seen[t] = true;
						out->num_throtl_non_overlap++;
					}
					continue;
				}

				/* Deduplicate within this txn summary even if inode repeats in il list. */
				if (throtl_seen[t])
					continue;
				throtl_seen[t] = true;
				if (throtl_overlap_mask)
					throtl_overlap_mask[t] = 1;

				out->has_wait_overlap = true;
				out->num_throtl_intervals++;
				out->total_throtl_ns += te->duration_ns;
				out->total_overlap_ns += ov_ns;
				if (ov_ns > out->max_overlap_ns)
					out->max_overlap_ns = ov_ns;
				if (te->duration_ns > out->max_throtl_ns) {
					out->max_throtl_ns = te->duration_ns;
					out->throtl_ino = il->ino;
					out->throtl_cgroup_id = te->tg_cgroup_id ?
						te->tg_cgroup_id : il->wb_blkcg_id;
				}
				if (out->waiter_cgroup_id != 0 && te->tg_cgroup_id != 0 &&
				    te->tg_cgroup_id != out->waiter_cgroup_id) {
					out->cross_cgroup_throtl = true;
				}
			}
		}
	}

	/* Don't count a non-overlapping throttle event if the same event overlapped another il in txn. */
	if (throtl_seen && throtl_nonov_seen) {
		for (size_t t = 0; t < c->num_throtl_events; t++) {
			if (throtl_seen[t] && throtl_nonov_seen[t] && out->num_throtl_non_overlap > 0)
				out->num_throtl_non_overlap--;
		}
	}

	free(bio_seen);
	free(throtl_seen);
	free(throtl_nonov_seen);
	free(bypass_seen);

	if (out->num_valid_inodes == 0) {
		out->status = M2_CHAIN_INCOMPLETE_NO_INODES;
	} else if (out->num_matched_bios == 0) {
		out->status = M2_CHAIN_PARTIAL_MISSING_LINKS;
	} else if (out->num_throtl_intervals == 0) {
		out->status = M2_CHAIN_NO_THROTTLE_OBSERVED;
	} else if (out->cross_cgroup_inode || out->cross_cgroup_throtl) {
		out->status = M2_CHAIN_CORRELATED_CROSS_CGROUP;
	} else {
		out->status = M2_CHAIN_CORRELATED_SAME_CGROUP;
	}

	return 0;
}

/*
 * Build a per-transaction end-to-end chain summary connecting frozen M1
 * txn_record -> Stage 1 (valid_ctx, fs_dev, txn_id, wait bounds) ->
 * Stage 2 (inode_dev, ino, temporal match) ->
 * Stage 3 (exact bio_seq + bio_ptr match AND wait-interval overlap).
 *
 * Single-transaction calls cannot detect cross-transaction sharing; call
 * correlator_m2_reconcile() or correlator_m2_print_end_to_end() for run-wide
 * uniqueness/ambiguity reconciliation.
 */
int correlator_m2_summarize_txn(const struct correlator_m2 *c,
				const struct txn_record *txn,
				struct m2_txn_chain_summary *out)
{
	return evaluate_txn(c, txn, out, NULL, NULL);
}

int correlator_m2_reconcile(const struct correlator_m2 *c,
			    const struct correlator *m1,
			    struct m2_reconciliation *out)
{
	size_t *bio_txn_hits = NULL;
	size_t *throtl_txn_hits = NULL;
	uint8_t *bio_mask = NULL;
	uint8_t *throtl_mask = NULL;
	int rc = 0;

	if (!c || !m1 || !out)
		return -1;

	memset(out, 0, sizeof(*out));
	out->total_bio_submits = c->num_bio_events;
	for (size_t b = 0; b < c->num_bio_events; b++) {
		if (c->bio_events[b].flags & ST_M2_BIO_FLAG_MISSING_INODE)
			out->bio_missing_inode++;
	}
	for (size_t t = 0; t < c->num_throtl_events; t++) {
		if (throtl_is_queue_interval(&c->throtl_events[t]))
			out->total_throtl_intervals++;
	}

	if (c->num_bio_events > 0) {
		bio_txn_hits = calloc(c->num_bio_events, sizeof(*bio_txn_hits));
		bio_mask = calloc(c->num_bio_events, sizeof(*bio_mask));
		if (!bio_txn_hits || !bio_mask) {
			rc = -1;
			goto out_free;
		}
	}
	if (c->num_throtl_events > 0) {
		throtl_txn_hits = calloc(c->num_throtl_events, sizeof(*throtl_txn_hits));
		throtl_mask = calloc(c->num_throtl_events, sizeof(*throtl_mask));
		if (!throtl_txn_hits || !throtl_mask) {
			rc = -1;
			goto out_free;
		}
	}

	for (size_t i = 0; i < m1->num_txns; i++) {
		const struct txn_record *txn = &m1->txns[i];
		struct m2_txn_chain_summary sum;

		if (txn->num_waiters == 0)
			continue;

		if (bio_mask)
			memset(bio_mask, 0, c->num_bio_events * sizeof(*bio_mask));
		if (throtl_mask)
			memset(throtl_mask, 0, c->num_throtl_events * sizeof(*throtl_mask));

		if (evaluate_txn(c, txn, &sum, bio_mask, throtl_mask) != 0) {
			rc = -1;
			goto out_free;
		}

		for (size_t b = 0; b < c->num_bio_events; b++) {
			if (bio_mask[b])
				bio_txn_hits[b]++;
		}
		for (size_t t = 0; t < c->num_throtl_events; t++) {
			if (throtl_mask[t])
				throtl_txn_hits[t]++;
		}
	}

	for (size_t b = 0; b < c->num_bio_events; b++) {
		if (bio_txn_hits[b] == 0)
			out->bio_unassigned++;
		else if (bio_txn_hits[b] == 1)
			out->bio_unique_txn++;
		else
			out->bio_shared_ambiguous++;
	}

	for (size_t t = 0; t < c->num_throtl_events; t++) {
		if (!throtl_is_queue_interval(&c->throtl_events[t]))
			continue;
		if (throtl_txn_hits[t] == 0)
			out->throtl_unassigned++;
		else if (throtl_txn_hits[t] == 1)
			out->throtl_unique_txn++;
		else
			out->throtl_shared_ambiguous++;
	}

out_free:
	free(bio_txn_hits);
	free(throtl_txn_hits);
	free(bio_mask);
	free(throtl_mask);
	return rc;
}

void correlator_m2_print_end_to_end(const struct correlator_m2 *c,
				    const struct correlator *m1,
				    const struct st_m2_counters *bpf_cnt)
{
	char devbuf[32];
	size_t n_cross = 0, n_same = 0, n_ambig = 0, n_nothrotl = 0, n_partial = 0, n_noino = 0;
	struct m2_reconciliation rec = {};
	size_t *bio_txn_hits = NULL;
	size_t *throtl_txn_hits = NULL;
	uint8_t *bio_mask = NULL;
	uint8_t *throtl_mask = NULL;

	correlator_m2_print_report(c, bpf_cnt);

	if (!m1)
		return;

	correlator_m2_reconcile(c, m1, &rec);

	if (c->num_bio_events > 0) {
		bio_txn_hits = calloc(c->num_bio_events, sizeof(*bio_txn_hits));
		bio_mask = calloc(c->num_bio_events, sizeof(*bio_mask));
	}
	if (c->num_throtl_events > 0) {
		throtl_txn_hits = calloc(c->num_throtl_events, sizeof(*throtl_txn_hits));
		throtl_mask = calloc(c->num_throtl_events, sizeof(*throtl_mask));
	}

	/* First pass: compute run-wide txn hit counts per unique BIO and throttle event. */
	if (bio_txn_hits && bio_mask && throtl_txn_hits && throtl_mask) {
		for (size_t i = 0; i < m1->num_txns; i++) {
			const struct txn_record *txn = &m1->txns[i];
			struct m2_txn_chain_summary sum;

			if (txn->num_waiters == 0)
				continue;
			memset(bio_mask, 0, c->num_bio_events * sizeof(*bio_mask));
			memset(throtl_mask, 0, c->num_throtl_events * sizeof(*throtl_mask));
			if (evaluate_txn(c, txn, &sum, bio_mask, throtl_mask) != 0)
				continue;
			for (size_t b = 0; b < c->num_bio_events; b++)
				if (bio_mask[b])
					bio_txn_hits[b]++;
			for (size_t t = 0; t < c->num_throtl_events; t++)
				if (throtl_mask[t])
					throtl_txn_hits[t]++;
		}
	}

	printf("\n=============== End-to-End Dependency Chains (M1 + M2) ================\n");
	printf("Run-wide reconciliation [OBSERVED/CORRELATED]:\n");
	printf("  Unique BIO submits      : total=%zu unique_txn=%zu shared_ambig=%zu unassigned=%zu (missing_inode=%zu)\n",
	       rec.total_bio_submits, rec.bio_unique_txn, rec.bio_shared_ambiguous,
	       rec.bio_unassigned, rec.bio_missing_inode);
	printf("  Unique throttle intvls  : total=%zu unique_txn=%zu shared_ambig=%zu unassigned=%zu\n",
	       rec.total_throtl_intervals, rec.throtl_unique_txn, rec.throtl_shared_ambiguous,
	       rec.throtl_unassigned);
	if (rec.total_throtl_intervals != rec.throtl_unique_txn + rec.throtl_shared_ambiguous + rec.throtl_unassigned ||
	    rec.total_bio_submits != rec.bio_unique_txn + rec.bio_shared_ambiguous + rec.bio_unassigned) {
		printf("  [UNKNOWN] Reconciliation mismatch detected!\n");
	}
	printf("  Note: ext4_journal_finish_inode_data_buffers() waits on inode folio writeback\n"
	       "        (no txn_id tag on struct bio); multi-txn overlapping BIOs/intervals are\n"
	       "        explicitly classified AMBIGUOUS_OVERLAP rather than double-counted as unique.\n");

	for (size_t i = 0; i < m1->num_txns; i++) {
		const struct txn_record *txn = &m1->txns[i];
		struct m2_txn_chain_summary sum;

		if (txn->num_waiters == 0)
			continue;
		if (bio_mask)
			memset(bio_mask, 0, c->num_bio_events * sizeof(*bio_mask));
		if (throtl_mask)
			memset(throtl_mask, 0, c->num_throtl_events * sizeof(*throtl_mask));
		if (evaluate_txn(c, txn, &sum, bio_mask, throtl_mask) != 0)
			continue;

		if (bio_txn_hits && bio_mask) {
			for (size_t b = 0; b < c->num_bio_events; b++) {
				if (!bio_mask[b])
					continue;
				if (bio_txn_hits[b] == 1)
					sum.num_unique_bios++;
				else if (bio_txn_hits[b] > 1) {
					sum.num_shared_bios++;
					sum.has_shared_ambiguous = true;
				}
			}
		}
		if (throtl_txn_hits && throtl_mask) {
			for (size_t t = 0; t < c->num_throtl_events; t++) {
				if (!throtl_mask[t])
					continue;
				if (throtl_txn_hits[t] == 1)
					sum.num_unique_throtl_intervals++;
				else if (throtl_txn_hits[t] > 1) {
					sum.num_shared_throtl_intervals++;
					sum.has_shared_ambiguous = true;
				}
			}
		}

		if (sum.has_wait_overlap && sum.has_shared_ambiguous)
			sum.status = M2_CHAIN_AMBIGUOUS_OVERLAP;

		switch (sum.status) {
		case M2_CHAIN_CORRELATED_CROSS_CGROUP: n_cross++; break;
		case M2_CHAIN_CORRELATED_SAME_CGROUP:  n_same++; break;
		case M2_CHAIN_AMBIGUOUS_OVERLAP:       n_ambig++; break;
		case M2_CHAIN_NO_THROTTLE_OBSERVED:    n_nothrotl++; break;
		case M2_CHAIN_PARTIAL_MISSING_LINKS:   n_partial++; break;
		case M2_CHAIN_INCOMPLETE_NO_INODES:    n_noino++; break;
		}

		format_dev(sum.dev, devbuf, sizeof(devbuf));
		printf("\nTxn (dev=%s, tid=%u, epoch=%u) -> %s\n",
		       devbuf, sum.txn_id, sum.epoch, chain_status_str(sum.status));
		printf("  [OBSERVED]   waiters=%zu waiter_cg=%" PRIu64
		       " valid_inodes=%zu invalid_inodes=%zu missing_wait_bounds=%zu\n",
		       sum.num_waiters, sum.waiter_cgroup_id,
		       sum.num_valid_inodes, sum.num_invalid_inodes,
		       sum.num_missing_wait_bounds);
		printf("  [CORRELATED] matched_bios=%zu (unique=%zu shared=%zu)"
		       " rejected_before=%zu rejected_after=%zu\n",
		       sum.num_matched_bios, sum.num_unique_bios, sum.num_shared_bios,
		       sum.num_bio_before_wait, sum.num_bio_after_wait);
		printf("  [CORRELATED] overlap_intervals=%zu (unique=%zu shared=%zu)"
		       " non_overlap=%zu complete_bypass=%zu\n",
		       sum.num_throtl_intervals, sum.num_unique_throtl_intervals,
		       sum.num_shared_throtl_intervals, sum.num_throtl_non_overlap,
		       sum.num_throtl_complete_bypass);
		if (sum.num_throtl_intervals > 0) {
			printf("  [OBSERVED]   overlap_sum=%.3fms overlap_max=%.3fms"
			       " full_throtl_sum=%.3fms full_throtl_max=%.3fms"
			       " throtl_ino=%" PRIu64 " throtl_cg=%" PRIu64 "\n",
			       (double)sum.total_overlap_ns / 1e6,
			       (double)sum.max_overlap_ns / 1e6,
			       (double)sum.total_throtl_ns / 1e6,
			       (double)sum.max_throtl_ns / 1e6,
			       sum.throtl_ino, sum.throtl_cgroup_id);
		}
		if (sum.status == M2_CHAIN_AMBIGUOUS_OVERLAP) {
			printf("  [AMBIGUOUS]  Wait-overlapping BIO/throttle intervals are shared across >= 2 txns;\n"
			       "               exact per-txn BIO ownership is not proven without txn_id on struct bio.\n");
		} else if (sum.status == M2_CHAIN_CORRELATED_CROSS_CGROUP) {
			printf("  [INFERRED]   Cross-cgroup wait-overlapping throttle correlation on this txn\n"
			       "               (BIO-to-wait ownership inferred from inode+overlap, not directly tagged).\n");
		} else if (sum.status == M2_CHAIN_PARTIAL_MISSING_LINKS ||
			   sum.status == M2_CHAIN_INCOMPLETE_NO_INODES) {
			printf("  [UNKNOWN]    Missing link(s); no causal link asserted.\n");
		}
	}

	free(bio_txn_hits);
	free(throtl_txn_hits);
	free(bio_mask);
	free(throtl_mask);

	printf("\nChain summary: correlated_cross_cg=%zu correlated_same_cg=%zu"
	       " ambiguous_overlap=%zu no_throtl=%zu partial=%zu no_inodes=%zu\n",
	       n_cross, n_same, n_ambig, n_nothrotl, n_partial, n_noino);
	printf("=======================================================================\n");
}

void correlator_m2_free(struct correlator_m2 *c)
{
	free(c->txn_finishes);
	free(c->inode_links);
	free(c->bio_events);
	free(c->throtl_events);
	memset(c, 0, sizeof(*c));
}
