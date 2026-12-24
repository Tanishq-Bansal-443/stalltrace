/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 2: Cross-Cgroup I/O Causality Instrumentation
 *
 * Target kernel verified against: 7.3.6-200.fc44.x86_64
 *
 * Stage 1 — JBD2 transaction-to-inode correlation:
 *   - fentry/fexit journal_finish_inode_data_buffers(journal_t *journal, transaction_t *commit_transaction)
 *   - fentry/fexit ext4_journal_finish_inode_data_buffers(struct jbd2_inode *jinode)
 *
 * Verified in /sys/kernel/btf/vmlinux (7.3.6-200.fc44.x86_64):
 *   - FUNC 'journal_finish_inode_data_buffers' linkage=static
 *   - FUNC 'ext4_journal_finish_inode_data_buffers' linkage=static
 *   - struct jbd2_inode { transaction_t *i_transaction; ... struct inode *i_vfs_inode; ... }
 *   - struct inode { struct super_block *i_sb; u64 i_ino; struct bdi_writeback *i_wb; ... }
 *   - struct bdi_writeback { struct cgroup_subsys_state *memcg_css; struct cgroup_subsys_state *blkcg_css; ... }
 */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

#include "events_m2.h"

char LICENSE[] SEC("license") = "Dual MIT/GPL";

#define ST_M2_MAX_NEST 4
#define ST_M2_MAX_INODE_SCAN 16

struct m2_txn_frame {
	st_u64 start_ns;
	st_u32 dev;
	st_u32 txn_id;
	st_u32 flags;
	st_u32 inodes_traversed;
	st_u32 raw_flags_count;
	st_u32 pad;
	st_u64 raw_i_flags[ST_M2_MAX_RAW_INODE_FLAGS];
};

struct m2_txn_stack {
	st_u32 depth;
	st_u32 overflow;
	struct m2_txn_frame frames[ST_M2_MAX_NEST];
};

struct m2_inode_frame {
	st_u64 start_ns;
	st_u64 ino;
	st_u64 wb_blkcg_id;
	st_u64 wb_memcg_id;
	st_u64 task_cgroup_id;
	st_u64 raw_i_flags;
	st_u64 dirty_start_page;
	st_u64 dirty_end_page;
	st_u32 fs_dev;
	st_u32 txn_id;
	st_u32 inode_dev;
	st_u32 jinode_tid;
	st_u32 nest_depth;
	st_u32 flags;
};

struct m2_inode_stack {
	st_u32 depth;
	st_u32 overflow;
	struct m2_inode_frame frames[ST_M2_MAX_NEST];
};

struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 2 * 1024 * 1024); /* 2 MiB */
} rb_m2 SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 4096);
	__type(key, st_u64);
	__type(value, struct m2_txn_stack);
} active_jbd2_finish_txn SEC(".maps");

struct m2_bio_meta {
	st_u64 bio_seq;
	st_u64 ino;
	st_u64 wb_blkcg_id;
	st_u64 wb_memcg_id;
	st_u64 bio_blkcg_id;
	st_u64 bi_sector;
	st_u64 submit_ns;
	st_u32 bio_dev;
	st_u32 inode_dev;
	st_u32 bi_size;
	st_u32 flags;
};

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 4096);
	__type(key, st_u64);
	__type(value, struct m2_inode_stack);
} active_ext4_finish_inode SEC(".maps");

struct m2_throtl_inflight {
	st_u64 entry_ns;
	st_u64 tg_ptr;
	st_u64 tg_cgroup_id;
	st_u64 bio_seq;
	st_u64 bi_sector;
	st_u32 dev;
	st_u32 bi_size;
	st_u32 flags;
	st_u32 pad;
};

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 32768);
	__type(key, st_u64); /* (u64)struct bio * */
	__type(value, struct m2_bio_meta);
} bio_inode_map SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 32768);
	__type(key, st_u64); /* (u64)struct bio * */
	__type(value, struct m2_throtl_inflight);
} active_throtl_bio SEC(".maps");

/* Exposed in .bss so userspace reports loss, missing context, and map failures. */
struct st_m2_counters m2_counters = {};
__u64 m2_bio_seq = 0;

static __always_inline st_u32 m2_read_journal_dev(journal_t *journal)
{
	struct block_device *fs_dev;

	if (!journal)
		return 0;

	fs_dev = BPF_CORE_READ(journal, j_fs_dev);
	if (fs_dev)
		return BPF_CORE_READ(fs_dev, bd_dev);

	return BPF_CORE_READ(journal, j_dev, bd_dev);
}

static __always_inline st_u64 m2_read_css_cgroup_id(struct cgroup_subsys_state *css)
{
	struct cgroup *cg;
	struct kernfs_node *kn;

	if (!css)
		return 0;

	cg = BPF_CORE_READ(css, cgroup);
	if (!cg)
		return 0;

	kn = BPF_CORE_READ(cg, kn);
	if (!kn)
		return 0;

	return BPF_CORE_READ(kn, id);
}

static __always_inline void m2_emit_throtl(st_u32 outcome, st_u64 bio_ptr,
					   const struct m2_throtl_inflight *in,
					   st_u64 exit_ns, st_u32 extra_flags);

static __always_inline void m2_inspect_txn_inode_list(journal_t *journal,
						      transaction_t *commit_transaction,
						      struct m2_txn_frame *frame)
{
	struct list_head *head;
	struct list_head *cur;
	void *cb;
	st_u32 list_off;

	if (!journal || !commit_transaction) {
		frame->flags |= ST_M2_TXN_FLAG_LIST_READ_ERR;
		__sync_fetch_and_add(&m2_counters.txn_inode_list_read_err, 1);
		return;
	}

	cb = BPF_CORE_READ(journal, j_finish_inode_data_buffers);
	if (cb) {
		frame->flags |= ST_M2_TXN_FLAG_HAS_FINISH_CB;
		__sync_fetch_and_add(&m2_counters.txn_has_finish_cb, 1);
	} else {
		__sync_fetch_and_add(&m2_counters.txn_no_finish_cb, 1);
	}

	head = (struct list_head *)((char *)commit_transaction +
		bpf_core_field_offset(transaction_t, t_inode_list));
	cur = BPF_CORE_READ(head, next);
	if (!cur) {
		frame->flags |= ST_M2_TXN_FLAG_LIST_READ_ERR;
		__sync_fetch_and_add(&m2_counters.txn_inode_list_read_err, 1);
		return;
	}

	if (cur == head) {
		frame->flags |= ST_M2_TXN_FLAG_INODE_LIST_EMPTY | ST_M2_TXN_FLAG_REACHED_LIST_HEAD;
		__sync_fetch_and_add(&m2_counters.txn_inode_list_empty, 1);
		return;
	}

	__sync_fetch_and_add(&m2_counters.txn_inode_list_nonempty, 1);
	list_off = bpf_core_field_offset(struct jbd2_inode, i_list);

	for (int i = 0; i < ST_M2_MAX_INODE_SCAN; i++) {
		if (cur == head) {
			frame->flags |= ST_M2_TXN_FLAG_REACHED_LIST_HEAD;
			break;
		}
		if (!cur) {
			frame->flags |= ST_M2_TXN_FLAG_LIST_READ_ERR;
			__sync_fetch_and_add(&m2_counters.txn_inode_list_read_err, 1);
			break;
		}

		struct jbd2_inode *jinode = (struct jbd2_inode *)((char *)cur - list_off);
		st_u64 raw_flags = BPF_CORE_READ(jinode, i_flags);

		frame->inodes_traversed++;
		if (frame->raw_flags_count < ST_M2_MAX_RAW_INODE_FLAGS) {
			st_u32 ridx = frame->raw_flags_count & (ST_M2_MAX_RAW_INODE_FLAGS - 1);
			frame->raw_i_flags[ridx] = raw_flags;
			frame->raw_flags_count++;
		}

		cur = BPF_CORE_READ(cur, next);
	}

	if (!(frame->flags & ST_M2_TXN_FLAG_REACHED_LIST_HEAD) &&
	    !(frame->flags & ST_M2_TXN_FLAG_LIST_READ_ERR)) {
		if (cur == head) {
			frame->flags |= ST_M2_TXN_FLAG_REACHED_LIST_HEAD;
		} else {
			frame->flags |= ST_M2_TXN_FLAG_INODE_LIST_TRUNC;
			__sync_fetch_and_add(&m2_counters.txn_inode_list_truncated, 1);
		}
	}

	if (frame->inodes_traversed > 0)
		__sync_fetch_and_add(&m2_counters.txn_inodes_traversed, frame->inodes_traversed);
}

SEC("fentry/journal_finish_inode_data_buffers")
int BPF_PROG(fentry_journal_finish_inode_data_buffers,
	     journal_t *journal, transaction_t *commit_transaction)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct m2_txn_stack *stk;
	struct m2_txn_frame frame = {};

	frame.start_ns = bpf_ktime_get_ns();
	frame.dev = m2_read_journal_dev(journal);
	frame.txn_id = commit_transaction ? BPF_CORE_READ(commit_transaction, t_tid) : 0;
	m2_inspect_txn_inode_list(journal, commit_transaction, &frame);

	stk = bpf_map_lookup_elem(&active_jbd2_finish_txn, &pid_tgid);
	if (!stk) {
		struct m2_txn_stack fresh = {};
		fresh.depth = 1;
		fresh.frames[0] = frame;
		if (bpf_map_update_elem(&active_jbd2_finish_txn, &pid_tgid, &fresh, BPF_ANY) != 0)
			__sync_fetch_and_add(&m2_counters.txn_map_fail, 1);
		return 0;
	}

	if (stk->depth < ST_M2_MAX_NEST) {
		st_u32 idx = stk->depth & (ST_M2_MAX_NEST - 1);
		stk->frames[idx] = frame;
		stk->depth++;
	} else {
		stk->overflow++;
		__sync_fetch_and_add(&m2_counters.txn_ctx_overflow, 1);
	}
	return 0;
}

SEC("fexit/journal_finish_inode_data_buffers")
int BPF_PROG(fexit_journal_finish_inode_data_buffers,
	     journal_t *journal, transaction_t *commit_transaction, int ret)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct m2_txn_stack *stk;
	struct st_m2_txn_finish_event *e;
	st_u64 end_ns = bpf_ktime_get_ns();

	stk = bpf_map_lookup_elem(&active_jbd2_finish_txn, &pid_tgid);
	if (!stk) {
		__sync_fetch_and_add(&m2_counters.txn_orphan_exit, 1);
		return 0;
	}

	if (stk->overflow > 0) {
		stk->overflow--;
		return 0;
	}

	if (stk->depth == 0) {
		__sync_fetch_and_add(&m2_counters.txn_orphan_exit, 1);
		bpf_map_delete_elem(&active_jbd2_finish_txn, &pid_tgid);
		return 0;
	}

	st_u32 idx = (stk->depth - 1) & (ST_M2_MAX_NEST - 1);
	struct m2_txn_frame frame = stk->frames[idx];
	st_u32 depth_at_entry = stk->depth;

	stk->depth--;
	if (stk->depth == 0)
		bpf_map_delete_elem(&active_jbd2_finish_txn, &pid_tgid);

	e = bpf_ringbuf_reserve(&rb_m2, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&m2_counters.dropped_events, 1);
		return 0;
	}

	e->type = ST_M2_EVENT_JBD2_TXN_FINISH;
	e->pid = (st_u32)(pid_tgid >> 32);
	e->tid = (st_u32)pid_tgid;
	e->dev = frame.dev;
	e->txn_id = frame.txn_id;
	e->ret = ret;
	e->start_ns = frame.start_ns;
	e->end_ns = end_ns;
	e->duration_ns = end_ns - frame.start_ns;
	e->nest_depth = depth_at_entry;
	e->flags = frame.flags;
	e->inodes_traversed = frame.inodes_traversed;
	e->raw_flags_count = frame.raw_flags_count;
	for (int i = 0; i < ST_M2_MAX_RAW_INODE_FLAGS; i++)
		e->raw_i_flags[i] = frame.raw_i_flags[i];

	bpf_ringbuf_submit(e, 0);
	return 0;
}

SEC("fentry/ext4_journal_finish_inode_data_buffers")
int BPF_PROG(fentry_ext4_journal_finish_inode_data_buffers, struct jbd2_inode *jinode)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct m2_txn_stack *txn_stk;
	struct m2_inode_stack *inode_stk;
	struct m2_inode_frame frame = {};

	frame.start_ns = bpf_ktime_get_ns();
	frame.task_cgroup_id = bpf_get_current_cgroup_id();

	txn_stk = bpf_map_lookup_elem(&active_jbd2_finish_txn, &pid_tgid);
	if (txn_stk && txn_stk->depth > 0) {
		st_u32 tidx = (txn_stk->depth - 1) & (ST_M2_MAX_NEST - 1);
		frame.fs_dev = txn_stk->frames[tidx].dev;
		frame.txn_id = txn_stk->frames[tidx].txn_id;
		frame.nest_depth = txn_stk->depth;
		if (txn_stk->overflow > 0)
			frame.flags |= ST_M2_INODE_FLAG_CTX_OVERFLOW;
	} else {
		frame.flags |= ST_M2_INODE_FLAG_MISSING_CTX;
		__sync_fetch_and_add(&m2_counters.inode_missing_ctx, 1);
	}

	if (jinode) {
		transaction_t *itxn = BPF_CORE_READ(jinode, i_transaction);
		struct inode *inode = BPF_CORE_READ(jinode, i_vfs_inode);

		/*
		 * Capture raw wait flags and dirty page range verified in
		 * 7.3.6-200.fc44.x86_64 BTF (jbd2_inode.{i_flags,i_dirty_start_page,
		 * i_dirty_end_page}). JI_WAIT_DATA bit position is not hardcoded.
		 * Note: ext4_journal_finish_inode_data_buffers() waits on folio
		 * writeback bits via filemap_fdatawait_range(), not on a single
		 * transaction-tagged struct bio *.
		 */
		frame.raw_i_flags = BPF_CORE_READ(jinode, i_flags);
		frame.dirty_start_page = BPF_CORE_READ(jinode, i_dirty_start_page);
		frame.dirty_end_page = BPF_CORE_READ(jinode, i_dirty_end_page);

		if (itxn)
			frame.jinode_tid = BPF_CORE_READ(itxn, t_tid);

		if (inode) {
			struct bdi_writeback *wb = BPF_CORE_READ(inode, i_wb);

			frame.ino = BPF_CORE_READ(inode, i_ino);
			frame.inode_dev = BPF_CORE_READ(inode, i_sb, s_dev);

			if (wb) {
				struct cgroup_subsys_state *blkcg_css = BPF_CORE_READ(wb, blkcg_css);
				struct cgroup_subsys_state *memcg_css = BPF_CORE_READ(wb, memcg_css);

				frame.wb_blkcg_id = m2_read_css_cgroup_id(blkcg_css);
				if (frame.wb_blkcg_id)
					frame.flags |= ST_M2_INODE_FLAG_HAS_WB_BLKCG;

				frame.wb_memcg_id = m2_read_css_cgroup_id(memcg_css);
				if (frame.wb_memcg_id)
					frame.flags |= ST_M2_INODE_FLAG_HAS_WB_MEMCG;
			}

			if (!(frame.flags & ST_M2_INODE_FLAG_MISSING_CTX) &&
			    frame.inode_dev != frame.fs_dev)
				frame.flags |= ST_M2_INODE_FLAG_DEV_MISMATCH;
		} else {
			frame.flags |= ST_M2_INODE_FLAG_MISSING_INODE;
			__sync_fetch_and_add(&m2_counters.inode_missing_inode, 1);
		}
	} else {
		frame.flags |= ST_M2_INODE_FLAG_MISSING_INODE;
		__sync_fetch_and_add(&m2_counters.inode_missing_inode, 1);
	}

	if (!(frame.flags & ST_M2_INODE_FLAG_MISSING_CTX) &&
	    frame.jinode_tid != 0 && frame.jinode_tid != frame.txn_id)
		frame.flags |= ST_M2_INODE_FLAG_TID_MISMATCH;

	inode_stk = bpf_map_lookup_elem(&active_ext4_finish_inode, &pid_tgid);
	if (!inode_stk) {
		struct m2_inode_stack fresh = {};
		fresh.depth = 1;
		fresh.frames[0] = frame;
		if (bpf_map_update_elem(&active_ext4_finish_inode, &pid_tgid, &fresh, BPF_ANY) != 0)
			__sync_fetch_and_add(&m2_counters.inode_map_fail, 1);
		return 0;
	}

	if (inode_stk->depth < ST_M2_MAX_NEST) {
		st_u32 idx = inode_stk->depth & (ST_M2_MAX_NEST - 1);
		inode_stk->frames[idx] = frame;
		inode_stk->depth++;
	} else {
		inode_stk->overflow++;
		__sync_fetch_and_add(&m2_counters.inode_cb_overflow, 1);
	}
	return 0;
}

SEC("fexit/ext4_journal_finish_inode_data_buffers")
int BPF_PROG(fexit_ext4_journal_finish_inode_data_buffers, struct jbd2_inode *jinode, int ret)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct m2_inode_stack *inode_stk;
	struct st_m2_inode_finish_event *e;
	st_u64 end_ns = bpf_ktime_get_ns();

	inode_stk = bpf_map_lookup_elem(&active_ext4_finish_inode, &pid_tgid);
	if (!inode_stk) {
		__sync_fetch_and_add(&m2_counters.inode_orphan_exit, 1);
		return 0;
	}

	if (inode_stk->overflow > 0) {
		inode_stk->overflow--;
		return 0;
	}

	if (inode_stk->depth == 0) {
		__sync_fetch_and_add(&m2_counters.inode_orphan_exit, 1);
		bpf_map_delete_elem(&active_ext4_finish_inode, &pid_tgid);
		return 0;
	}

	st_u32 idx = (inode_stk->depth - 1) & (ST_M2_MAX_NEST - 1);
	struct m2_inode_frame frame = inode_stk->frames[idx];

	inode_stk->depth--;
	if (inode_stk->depth == 0)
		bpf_map_delete_elem(&active_ext4_finish_inode, &pid_tgid);

	e = bpf_ringbuf_reserve(&rb_m2, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&m2_counters.dropped_events, 1);
		return 0;
	}

	e->type = ST_M2_EVENT_JBD2_INODE_FINISH;
	e->pid = (st_u32)(pid_tgid >> 32);
	e->tid = (st_u32)pid_tgid;
	e->fs_dev = frame.fs_dev;
	e->txn_id = frame.txn_id;
	e->inode_dev = frame.inode_dev;
	e->jinode_tid = frame.jinode_tid;
	e->ret = ret;
	e->ino = frame.ino;
	e->wb_blkcg_id = frame.wb_blkcg_id;
	e->wb_memcg_id = frame.wb_memcg_id;
	e->task_cgroup_id = frame.task_cgroup_id;
	e->start_ns = frame.start_ns;
	e->end_ns = end_ns;
	e->duration_ns = end_ns - frame.start_ns;
	e->raw_i_flags = frame.raw_i_flags;
	e->dirty_start_page = frame.dirty_start_page;
	e->dirty_end_page = frame.dirty_end_page;
	e->nest_depth = frame.nest_depth;
	e->flags = frame.flags;

	bpf_ringbuf_submit(e, 0);
	return 0;
}

/*
 * Stage 2 — ext4 BIO-to-inode correlation.
 *
 * Verified in /sys/kernel/btf/vmlinux (7.3.6-200.fc44.x86_64):
 *   - FUNC 'ext4_io_submit' void (struct ext4_io_submit *io) linkage=static
 *   - struct ext4_io_submit { struct writeback_control *io_wbc; struct bio *io_bio;
 *                             ext4_io_end_t *io_end; sector_t io_next_block; }
 *   - struct ext4_io_end { ... struct inode *inode; struct bio *bio; ... }
 *
 * Limitations:
 *   - Only covers buffered-writeback BIOs submitted through ext4_io_submit().
 *     Direct I/O, metadata/journal I/O, and other submission paths bypass it.
 *   - BIO splitting, cloning, or remapping on stacked devices (dm/md/loop/LUKS)
 *     can create child BIOs with different struct bio pointers than recorded here.
 *   - bio_inode_map tracks the latest monotonic bio_seq per pointer to expose
 *     BIO pointer reuse when completion/cancellation cleanup is delayed or missed.
 */
SEC("fentry/ext4_io_submit")
int BPF_PROG(fentry_ext4_io_submit, struct ext4_io_submit *io)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct bio *bio;
	struct ext4_io_end *io_end;
	struct inode *inode = NULL;
	struct m2_bio_meta meta = {};
	struct m2_bio_meta *existing;
	struct st_m2_bio_inode_event *e;
	st_u64 bio_ptr = 0;
	st_u64 prev_seq = 0;
	st_u64 now = bpf_ktime_get_ns();

	if (!io) {
		__sync_fetch_and_add(&m2_counters.bio_null, 1);
		return 0;
	}

	bio = BPF_CORE_READ(io, io_bio);
	if (!bio) {
		__sync_fetch_and_add(&m2_counters.bio_null, 1);
		return 0;
	}

	bio_ptr = (st_u64)bio;
	meta.bio_seq = __sync_fetch_and_add(&m2_bio_seq, 1) + 1;
	meta.submit_ns = now;
	meta.bio_dev = BPF_CORE_READ(bio, bi_bdev, bd_dev);
	meta.bi_sector = BPF_CORE_READ(bio, bi_iter.bi_sector);
	meta.bi_size = BPF_CORE_READ(bio, bi_iter.bi_size);

	{
		struct blkcg_gq *blkg = BPF_CORE_READ(bio, bi_blkg);
		if (blkg) {
			struct blkcg *blkcg = BPF_CORE_READ(blkg, blkcg);
			if (blkcg) {
				struct cgroup *cg = BPF_CORE_READ(blkcg, css.cgroup);
				if (cg) {
					meta.bio_blkcg_id = BPF_CORE_READ(cg, kn, id);
					if (meta.bio_blkcg_id)
						meta.flags |= ST_M2_BIO_FLAG_HAS_BIO_BLKG;
				}
			}
		}
	}

	io_end = BPF_CORE_READ(io, io_end);
	if (io_end)
		inode = BPF_CORE_READ(io_end, inode);

	if (inode) {
		struct bdi_writeback *wb = BPF_CORE_READ(inode, i_wb);

		meta.ino = BPF_CORE_READ(inode, i_ino);
		meta.inode_dev = BPF_CORE_READ(inode, i_sb, s_dev);

		if (wb) {
			struct cgroup_subsys_state *blkcg_css = BPF_CORE_READ(wb, blkcg_css);
			struct cgroup_subsys_state *memcg_css = BPF_CORE_READ(wb, memcg_css);

			meta.wb_blkcg_id = m2_read_css_cgroup_id(blkcg_css);
			if (meta.wb_blkcg_id)
				meta.flags |= ST_M2_BIO_FLAG_HAS_WB_BLKCG;

			meta.wb_memcg_id = m2_read_css_cgroup_id(memcg_css);
			if (meta.wb_memcg_id)
				meta.flags |= ST_M2_BIO_FLAG_HAS_WB_MEMCG;
		}
	} else {
		meta.flags |= ST_M2_BIO_FLAG_MISSING_INODE;
		__sync_fetch_and_add(&m2_counters.bio_missing_inode, 1);
	}

	existing = bpf_map_lookup_elem(&bio_inode_map, &bio_ptr);
	if (existing) {
		struct m2_throtl_inflight *stale_th;

		prev_seq = existing->bio_seq;
		meta.flags |= ST_M2_BIO_FLAG_OVERWRITE;
		__sync_fetch_and_add(&m2_counters.bio_map_overwrite, 1);

		/* Invalidate any stale throttle entry for the reused BIO pointer. */
		stale_th = bpf_map_lookup_elem(&active_throtl_bio, &bio_ptr);
		if (stale_th) {
			struct m2_throtl_inflight snap = *stale_th;
			bpf_map_delete_elem(&active_throtl_bio, &bio_ptr);
			__sync_fetch_and_add(&m2_counters.throtl_stale_on_submit, 1);
			m2_emit_throtl(ST_M2_THROTL_OUTCOME_STALE_REUSE, bio_ptr, &snap, now, 0);
		}
	}

	if (bpf_map_update_elem(&bio_inode_map, &bio_ptr, &meta, BPF_ANY) != 0) {
		meta.flags |= ST_M2_BIO_FLAG_MAP_FAIL;
		__sync_fetch_and_add(&m2_counters.bio_map_fail, 1);
	}

	e = bpf_ringbuf_reserve(&rb_m2, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&m2_counters.dropped_events, 1);
		return 0;
	}

	e->type = ST_M2_EVENT_BIO_INODE;
	e->pid = (st_u32)(pid_tgid >> 32);
	e->tid = (st_u32)pid_tgid;
	e->bio_dev = meta.bio_dev;
	e->inode_dev = meta.inode_dev;
	e->bi_size = meta.bi_size;
	e->bio_ptr = bio_ptr;
	e->bio_seq = meta.bio_seq;
	e->prev_bio_seq = prev_seq;
	e->bi_sector = meta.bi_sector;
	e->ino = meta.ino;
	e->wb_blkcg_id = meta.wb_blkcg_id;
	e->wb_memcg_id = meta.wb_memcg_id;
	e->bio_blkcg_id = meta.bio_blkcg_id;
	e->submit_ns = meta.submit_ns;
	e->flags = meta.flags;
	e->pad = 0;

	bpf_ringbuf_submit(e, 0);
	return 0;
}

/*
 * Stage 3 — blk-throttle queue lifecycle.
 *
 * Verified in /sys/kernel/btf/vmlinux (7.3.6-200.fc44.x86_64):
 *   - FUNC 'throtl_add_bio_tg' void (struct bio *bio, struct throtl_qnode *qn, struct throtl_grp *tg)
 *   - FUNC 'throtl_pop_queued' struct bio *(struct throtl_service_queue *sq, struct throtl_grp **tg_to_put, bool rw)
 *   - FUNC 'ext4_end_bio' void (struct bio *bio) [completion hook; verified 30/30 match vs 0 unmatched on loop0]
 *   - FUNC 'blk_throtl_cancel_bios' void (struct gendisk *disk)
 *
 * Key invariants:
 *   - Preserve sq->parent_sq != NULL in throtl_pop_queued to distinguish TG queue
 *     pops from top-level service-queue pops (avoid double-counting).
 *   - On hierarchical re-enqueue (bio already in active_throtl_bio), close the
 *     previous interval with OUTCOME_REENQUEUE before recording the new entry.
 *   - On ext4_end_bio, close any lingering active throttle interval as
 *     OUTCOME_COMPLETE and clean up both active_throtl_bio and bio_inode_map.
 *   - On blk_throtl_cancel_bios(disk), emit OUTCOME_CANCEL_DISK so userspace
 *     cleans up open intervals for that device.
 */
static __always_inline st_u64 m2_read_tg_cgroup_id(struct throtl_grp *tg)
{
	struct blkcg_gq *blkg;
	struct blkcg *blkcg;
	struct cgroup *cg;

	if (!tg)
		return 0;

	blkg = BPF_CORE_READ(tg, pd.blkg);
	if (!blkg)
		return 0;

	blkcg = BPF_CORE_READ(blkg, blkcg);
	if (!blkcg)
		return 0;

	cg = BPF_CORE_READ(blkcg, css.cgroup);
	if (!cg)
		return 0;

	return BPF_CORE_READ(cg, kn, id);
}

static __always_inline void m2_emit_throtl(st_u32 outcome, st_u64 bio_ptr,
					   const struct m2_throtl_inflight *in,
					   st_u64 exit_ns, st_u32 extra_flags)
{
	struct st_m2_throtl_event *e;

	e = bpf_ringbuf_reserve(&rb_m2, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&m2_counters.dropped_events, 1);
		return;
	}

	e->type = ST_M2_EVENT_THROTL_INTERVAL;
	e->outcome = outcome;
	e->dev = in->dev;
	e->bi_size = in->bi_size;
	e->bio_ptr = bio_ptr;
	e->bio_seq = in->bio_seq;
	e->tg_ptr = in->tg_ptr;
	e->tg_cgroup_id = in->tg_cgroup_id;
	e->bi_sector = in->bi_sector;
	e->entry_ns = in->entry_ns;
	e->exit_ns = exit_ns;
	e->duration_ns = exit_ns >= in->entry_ns ? (exit_ns - in->entry_ns) : 0;
	e->flags = in->flags | extra_flags;
	e->pad = 0;

	bpf_ringbuf_submit(e, 0);
}

SEC("fentry/throtl_add_bio_tg")
int BPF_PROG(fentry_throtl_add_bio_tg, struct bio *bio, struct throtl_qnode *qn,
	     struct throtl_grp *tg)
{
	struct m2_throtl_inflight *existing;
	struct m2_throtl_inflight val = {};
	struct m2_bio_meta *meta;
	st_u64 bio_ptr;
	st_u64 now;

	if (!bio)
		return 0;

	bio_ptr = (st_u64)bio;
	now = bpf_ktime_get_ns();
	__sync_fetch_and_add(&m2_counters.throtl_enqueues, 1);

	meta = bpf_map_lookup_elem(&bio_inode_map, &bio_ptr);
	if (meta) {
		val.bio_seq = meta->bio_seq;
		val.flags |= ST_M2_THROTL_FLAG_HAS_BIO_META;
		__sync_fetch_and_add(&m2_counters.throtl_enqueues_mapped, 1);
	}

	existing = bpf_map_lookup_elem(&active_throtl_bio, &bio_ptr);
	if (existing) {
		struct m2_throtl_inflight prev = *existing;
		/*
		 * Only classify as hierarchical re-enqueue when both entries carry
		 * the same non-zero bio_seq. A pointer match with a different or
		 * missing bio_seq is treated as stale state from BIO pointer reuse.
		 */
		if (prev.bio_seq != 0 && val.bio_seq != 0 && prev.bio_seq == val.bio_seq) {
			__sync_fetch_and_add(&m2_counters.throtl_reenqueue, 1);
			m2_emit_throtl(ST_M2_THROTL_OUTCOME_REENQUEUE, bio_ptr, &prev, now, 0);
		} else {
			__sync_fetch_and_add(&m2_counters.throtl_stale_on_enqueue, 1);
			m2_emit_throtl(ST_M2_THROTL_OUTCOME_STALE_REUSE, bio_ptr, &prev, now, 0);
		}
	}

	val.entry_ns = now;
	val.tg_ptr = (st_u64)tg;
	val.tg_cgroup_id = m2_read_tg_cgroup_id(tg);
	if (val.tg_cgroup_id)
		val.flags |= ST_M2_THROTL_FLAG_HAS_TG_CG;

	val.dev = BPF_CORE_READ(bio, bi_bdev, bd_dev);
	val.bi_sector = BPF_CORE_READ(bio, bi_iter.bi_sector);
	val.bi_size = BPF_CORE_READ(bio, bi_iter.bi_size);

	if (bpf_map_update_elem(&active_throtl_bio, &bio_ptr, &val, BPF_ANY) != 0)
		__sync_fetch_and_add(&m2_counters.throtl_map_fail, 1);

	return 0;
}

SEC("fexit/throtl_pop_queued")
int BPF_PROG(fexit_throtl_pop_queued, struct throtl_service_queue *sq,
	     struct throtl_grp **tg_to_put, bool rw, struct bio *ret)
{
	struct m2_throtl_inflight *in;
	st_u64 bio_ptr;
	st_u64 now;
	st_u32 extra_flags = 0;

	if (!ret || !sq)
		return 0;

	/* Preserve the sq->parent_sq != NULL filter: distinguish TG pops from top-level SQ pops. */
	if (!BPF_CORE_READ(sq, parent_sq)) {
		__sync_fetch_and_add(&m2_counters.throtl_top_level_pops, 1);
		return 0;
	}

	__sync_fetch_and_add(&m2_counters.throtl_tg_pops, 1);
	extra_flags |= ST_M2_THROTL_FLAG_SQ_HAS_PAR;
	if (rw)
		extra_flags |= ST_M2_THROTL_FLAG_RW_WRITE;

	bio_ptr = (st_u64)ret;
	now = bpf_ktime_get_ns();

	in = bpf_map_lookup_elem(&active_throtl_bio, &bio_ptr);
	if (!in) {
		__sync_fetch_and_add(&m2_counters.throtl_pop_unmatched, 1);
		return 0;
	}

	struct m2_throtl_inflight snap = *in;
	bpf_map_delete_elem(&active_throtl_bio, &bio_ptr);
	m2_emit_throtl(ST_M2_THROTL_OUTCOME_POP_TG, bio_ptr, &snap, now, extra_flags);
	return 0;
}

/*
 * Completion hook: fentry/ext4_end_bio (replaces tp_btf/block_bio_complete).
 *
 * Verified in /sys/kernel/btf/vmlinux (7.3.6-200.fc44.x86_64):
 *   - FUNC 'ext4_end_bio' [static]: void (struct bio *bio)
 * Empirically verified on loop0 via bpftrace: 30/30 exact bio_ptr matches
 * against ext4_io_submit() with 0 unmatched events (whereas
 * tp_btf/block_bio_complete cleaned 0 entries on loop0).
 * Single completion hook avoids double-closing one BIO lifetime.
 */
SEC("fentry/ext4_end_bio")
int BPF_PROG(fentry_ext4_end_bio, struct bio *bio)
{
	struct m2_throtl_inflight *in;
	st_u64 bio_ptr;
	st_u64 now;

	if (!bio)
		return 0;

	bio_ptr = (st_u64)bio;
	now = bpf_ktime_get_ns();

	in = bpf_map_lookup_elem(&active_throtl_bio, &bio_ptr);
	if (in) {
		struct m2_throtl_inflight snap = *in;
		bpf_map_delete_elem(&active_throtl_bio, &bio_ptr);
		__sync_fetch_and_add(&m2_counters.throtl_complete_while_queued, 1);
		m2_emit_throtl(ST_M2_THROTL_OUTCOME_COMPLETE, bio_ptr, &snap, now, 0);
	}

	if (bpf_map_delete_elem(&bio_inode_map, &bio_ptr) == 0)
		__sync_fetch_and_add(&m2_counters.throtl_stale_cleaned, 1);

	return 0;
}

SEC("fentry/blk_throtl_cancel_bios")
int BPF_PROG(fentry_blk_throtl_cancel_bios, struct gendisk *disk)
{
	struct st_m2_throtl_event *e;
	st_u32 dev = 0;

	__sync_fetch_and_add(&m2_counters.throtl_cancel_events, 1);

	if (disk) {
		st_u32 major = (st_u32)BPF_CORE_READ(disk, major);
		st_u32 minor = (st_u32)BPF_CORE_READ(disk, first_minor);
		dev = (major << 20) | (minor & ((1U << 20) - 1));
	}

	e = bpf_ringbuf_reserve(&rb_m2, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&m2_counters.dropped_events, 1);
		return 0;
	}

	e->type = ST_M2_EVENT_THROTL_INTERVAL;
	e->outcome = ST_M2_THROTL_OUTCOME_CANCEL_DISK;
	e->dev = dev;
	e->bi_size = 0;
	e->bio_ptr = 0;
	e->bio_seq = 0;
	e->tg_ptr = 0;
	e->tg_cgroup_id = 0;
	e->bi_sector = 0;
	e->entry_ns = 0;
	e->exit_ns = bpf_ktime_get_ns();
	e->duration_ns = 0;
	e->flags = 0;
	e->pad = 0;

	bpf_ringbuf_submit(e, 0);
	return 0;
}
