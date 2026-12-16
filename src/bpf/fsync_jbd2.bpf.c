/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 1: fsync-to-JBD2 Transaction Correlation
 *
 * Target kernel verified against: 7.3.6-200.fc44.x86_64
 *
 * Instrumentation points:
 *   1. fentry/fexit ext4_sync_file:
 *      Captures ext4 fsync/fdatasync caller, cgroup ID, (dev, ino), datasync,
 *      inode sync/datasync tid snapshots, duration, and return value.
 *      Note: /proc/kallsyms shows ext4_sync_file.cold on 7.3.6-200.fc44.x86_64;
 *      if a cold error path tail-calls without returning through fexit, the
 *      per-tid entry in active_fsync is overwritten on the next call (BPF_ANY).
 *   2. fentry/fexit jbd2_complete_transaction:
 *      Captures the exact (dev, tid) a caller waits on, j_commit_sequence at
 *      entry/exit (to distinguish already-committed vs waited), wait duration,
 *      and return value.
 *   3. fentry/fexit ext4_fc_commit:
 *      Captures Fast Commit path (dev, commit_tid), duration, and return value.
 *   4. tp_btf/jbd2_{start_commit,commit_locking,commit_flushing,commit_logging,end_commit}:
 *      Captures JBD2 transaction commit lifecycle phases for (dev, t_tid).
 *   5. tp_btf/jbd2_run_stats:
 *      Captures JBD2 transaction_run_stats_s (in jiffies) and block/handle counts.
 */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

#include "events.h"

char LICENSE[] SEC("license") = "Dual MIT/GPL";

struct fsync_inflight {
	st_u64 start_ns;
	st_u64 cgroup_id;
	st_u64 ino;
	st_u32 dev;
	st_u32 i_sync_tid;
	st_u32 i_datasync_tid;
	st_u8  datasync;
	st_u8  pad[3];
};

struct txn_wait_inflight {
	st_u64 start_ns;
	st_u32 dev;
	st_u32 txn_id;
	st_u32 j_commit_seq_entry;
	st_u32 pad;
};

struct fc_inflight {
	st_u64 start_ns;
	st_u32 dev;
	st_u32 txn_id;
	st_s32 nblks;
	st_s32 reason;
	st_u32 fc_flags;
	st_u32 pad;
};

struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 1024 * 1024); /* 1 MiB */
} rb SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, st_u64);
	__type(value, struct fsync_inflight);
} active_fsync SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, st_u64);
	__type(value, struct txn_wait_inflight);
} active_txn_wait SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, st_u64);
	__type(value, struct fc_inflight);
} active_fc SEC(".maps");

/* Exposed in .bss so userspace can detect and report ring-buffer loss. */
__u64 dropped_events = 0;

static __always_inline st_u32 read_journal_dev(journal_t *journal)
{
	struct block_device *fs_dev = BPF_CORE_READ(journal, j_fs_dev);

	if (fs_dev)
		return BPF_CORE_READ(fs_dev, bd_dev);

	return BPF_CORE_READ(journal, j_dev, bd_dev);
}

static __always_inline int emit_jbd2_phase(st_u32 phase, journal_t *journal,
					   transaction_t *transaction)
{
	struct st_jbd2_phase_event *e;
	st_u64 pid_tgid = bpf_get_current_pid_tgid();

	e = bpf_ringbuf_reserve(&rb, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&dropped_events, 1);
		return 0;
	}

	e->type = ST_EVENT_JBD2_PHASE;
	e->phase = phase;
	e->dev = read_journal_dev(journal);
	e->txn_id = BPF_CORE_READ(transaction, t_tid);
	e->pid = (st_u32)(pid_tgid >> 32);
	e->tid = (st_u32)pid_tgid;
	e->ts_ns = bpf_ktime_get_ns();
	e->t_state = BPF_CORE_READ(transaction, t_state);
	e->t_handle_count = (st_u32)BPF_CORE_READ(transaction, t_handle_count.counter);
	e->t_nr_buffers = (st_u32)BPF_CORE_READ(transaction, t_nr_buffers);
	e->t_synchronous_commit = (st_u8)BPF_CORE_READ_BITFIELD_PROBED(transaction, t_synchronous_commit);
	e->t_need_data_flush = BPF_CORE_READ(transaction, t_need_data_flush) ? 1 : 0;
	e->pad[0] = 0;
	e->pad[1] = 0;

	bpf_ringbuf_submit(e, 0);
	return 0;
}

SEC("fentry/ext4_sync_file")
int BPF_PROG(fentry_ext4_sync_file, struct file *file, loff_t start, loff_t end, int datasync)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct inode *inode = BPF_CORE_READ(file, f_inode);
	struct fsync_inflight val = {};

	if (!inode)
		return 0;

	val.start_ns = bpf_ktime_get_ns();
	val.cgroup_id = bpf_get_current_cgroup_id();
	val.ino = BPF_CORE_READ(inode, i_ino);
	val.dev = BPF_CORE_READ(inode, i_sb, s_dev);
	val.datasync = datasync ? 1 : 0;

	/* container_of(inode, struct ext4_inode_info, vfs_inode) */
	{
		const struct ext4_inode_info *ei = (const struct ext4_inode_info *)
			((const char *)inode - bpf_core_field_offset(struct ext4_inode_info, vfs_inode));
		val.i_sync_tid = BPF_CORE_READ(ei, i_sync_tid);
		val.i_datasync_tid = BPF_CORE_READ(ei, i_datasync_tid);
	}

	bpf_map_update_elem(&active_fsync, &pid_tgid, &val, BPF_ANY);
	return 0;
}

SEC("fexit/ext4_sync_file")
int BPF_PROG(fexit_ext4_sync_file, struct file *file, loff_t start, loff_t end, int datasync, int ret)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct fsync_inflight *val;
	struct st_fsync_event *e;

	val = bpf_map_lookup_elem(&active_fsync, &pid_tgid);
	if (!val)
		return 0;

	e = bpf_ringbuf_reserve(&rb, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&dropped_events, 1);
		bpf_map_delete_elem(&active_fsync, &pid_tgid);
		return 0;
	}

	e->type = ST_EVENT_FSYNC;
	e->pid = (st_u32)(pid_tgid >> 32);
	e->tid = (st_u32)pid_tgid;
	e->dev = val->dev;
	e->cgroup_id = val->cgroup_id;
	e->ino = val->ino;
	e->start_ns = val->start_ns;
	e->end_ns = bpf_ktime_get_ns();
	e->ret = ret;
	e->i_sync_tid = val->i_sync_tid;
	e->i_datasync_tid = val->i_datasync_tid;
	e->datasync = val->datasync;
	e->pad[0] = 0;
	e->pad[1] = 0;
	e->pad[2] = 0;
	bpf_get_current_comm(e->comm, sizeof(e->comm));

	bpf_ringbuf_submit(e, 0);
	bpf_map_delete_elem(&active_fsync, &pid_tgid);
	return 0;
}

SEC("fentry/jbd2_complete_transaction")
int BPF_PROG(fentry_jbd2_complete_transaction, journal_t *journal, tid_t tid)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct txn_wait_inflight val = {};

	val.start_ns = bpf_ktime_get_ns();
	val.dev = read_journal_dev(journal);
	val.txn_id = tid;
	val.j_commit_seq_entry = BPF_CORE_READ(journal, j_commit_sequence);

	bpf_map_update_elem(&active_txn_wait, &pid_tgid, &val, BPF_ANY);
	return 0;
}

SEC("fexit/jbd2_complete_transaction")
int BPF_PROG(fexit_jbd2_complete_transaction, journal_t *journal, tid_t tid, int ret)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct txn_wait_inflight *val;
	struct st_txn_wait_event *e;
	st_u64 end_ns;

	val = bpf_map_lookup_elem(&active_txn_wait, &pid_tgid);
	if (!val)
		return 0;

	end_ns = bpf_ktime_get_ns();

	e = bpf_ringbuf_reserve(&rb, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&dropped_events, 1);
		bpf_map_delete_elem(&active_txn_wait, &pid_tgid);
		return 0;
	}

	e->type = ST_EVENT_TXN_WAIT;
	e->pid = (st_u32)(pid_tgid >> 32);
	e->tid = (st_u32)pid_tgid;
	e->dev = val->dev;
	e->txn_id = val->txn_id;
	e->ret = ret;
	e->start_ns = val->start_ns;
	e->end_ns = end_ns;
	e->duration_ns = end_ns - val->start_ns;
	e->j_commit_seq_entry = val->j_commit_seq_entry;
	e->j_commit_seq_exit = BPF_CORE_READ(journal, j_commit_sequence);

	bpf_ringbuf_submit(e, 0);
	bpf_map_delete_elem(&active_txn_wait, &pid_tgid);
	return 0;
}

SEC("fentry/ext4_fc_commit")
int BPF_PROG(fentry_ext4_fc_commit, journal_t *journal, tid_t commit_tid)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct fc_inflight val = {};

	val.start_ns = bpf_ktime_get_ns();
	val.dev = read_journal_dev(journal);
	val.txn_id = commit_tid;
	val.nblks = 0;
	val.reason = -1;
	val.fc_flags = 0;

	bpf_map_update_elem(&active_fc, &pid_tgid, &val, BPF_ANY);
	return 0;
}

/*
 * Verified in 7.3.6-200.fc44.x86_64 BTF:
 *   btf_trace_ext4_fc_commit_start(void *, struct super_block *sb, tid_t commit_tid)
 */
SEC("tp_btf/ext4_fc_commit_start")
int BPF_PROG(tp_ext4_fc_commit_start, struct super_block *sb, tid_t commit_tid)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct fc_inflight *val;
	st_u32 dev;

	val = bpf_map_lookup_elem(&active_fc, &pid_tgid);
	if (!val)
		return 0;

	dev = BPF_CORE_READ(sb, s_dev);
	if (val->dev == dev && val->txn_id == commit_tid)
		val->fc_flags |= ST_FC_FLAG_STARTED;

	return 0;
}

/*
 * Verified in 7.3.6-200.fc44.x86_64 BTF:
 *   btf_trace_ext4_fc_commit_stop(void *, struct super_block *sb, int nblks, int reason, tid_t commit_tid)
 */
SEC("tp_btf/ext4_fc_commit_stop")
int BPF_PROG(tp_ext4_fc_commit_stop, struct super_block *sb, int nblks, int reason, tid_t commit_tid)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct fc_inflight *val;
	st_u32 dev;

	val = bpf_map_lookup_elem(&active_fc, &pid_tgid);
	if (!val)
		return 0;

	dev = BPF_CORE_READ(sb, s_dev);
	if (val->dev == dev && val->txn_id == commit_tid) {
		val->fc_flags |= ST_FC_FLAG_STOPPED;
		val->nblks = nblks;
		val->reason = reason;
	}

	return 0;
}

SEC("fexit/ext4_fc_commit")
int BPF_PROG(fexit_ext4_fc_commit, journal_t *journal, tid_t commit_tid, int ret)
{
	st_u64 pid_tgid = bpf_get_current_pid_tgid();
	struct fc_inflight *val;
	struct st_fast_commit_event *e;
	st_u64 end_ns;

	val = bpf_map_lookup_elem(&active_fc, &pid_tgid);
	if (!val)
		return 0;

	end_ns = bpf_ktime_get_ns();

	e = bpf_ringbuf_reserve(&rb, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&dropped_events, 1);
		bpf_map_delete_elem(&active_fc, &pid_tgid);
		return 0;
	}

	e->type = ST_EVENT_FAST_COMMIT;
	e->pid = (st_u32)(pid_tgid >> 32);
	e->tid = (st_u32)pid_tgid;
	e->dev = val->dev;
	e->txn_id = val->txn_id;
	e->ret = ret;
	e->start_ns = val->start_ns;
	e->end_ns = end_ns;
	e->duration_ns = end_ns - val->start_ns;
	e->nblks = val->nblks;
	e->reason = val->reason;
	e->fc_flags = val->fc_flags;
	e->pad = 0;

	bpf_ringbuf_submit(e, 0);
	bpf_map_delete_elem(&active_fc, &pid_tgid);
	return 0;
}

SEC("tp_btf/jbd2_start_commit")
int BPF_PROG(tp_jbd2_start_commit, journal_t *journal, transaction_t *transaction)
{
	return emit_jbd2_phase(ST_JBD2_START_COMMIT, journal, transaction);
}

SEC("tp_btf/jbd2_commit_locking")
int BPF_PROG(tp_jbd2_commit_locking, journal_t *journal, transaction_t *transaction)
{
	return emit_jbd2_phase(ST_JBD2_COMMIT_LOCKING, journal, transaction);
}

SEC("tp_btf/jbd2_commit_flushing")
int BPF_PROG(tp_jbd2_commit_flushing, journal_t *journal, transaction_t *transaction)
{
	return emit_jbd2_phase(ST_JBD2_COMMIT_FLUSHING, journal, transaction);
}

SEC("tp_btf/jbd2_commit_logging")
int BPF_PROG(tp_jbd2_commit_logging, journal_t *journal, transaction_t *transaction)
{
	return emit_jbd2_phase(ST_JBD2_COMMIT_LOGGING, journal, transaction);
}

SEC("tp_btf/jbd2_end_commit")
int BPF_PROG(tp_jbd2_end_commit, journal_t *journal, transaction_t *transaction)
{
	return emit_jbd2_phase(ST_JBD2_END_COMMIT, journal, transaction);
}

SEC("tp_btf/jbd2_run_stats")
int BPF_PROG(tp_jbd2_run_stats, dev_t dev, tid_t tid, struct transaction_run_stats_s *stats)
{
	struct st_jbd2_stats_event *e;

	e = bpf_ringbuf_reserve(&rb, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&dropped_events, 1);
		return 0;
	}

	e->type = ST_EVENT_JBD2_STATS;
	e->dev = dev;
	e->txn_id = tid;
	e->pad = 0;
	e->ts_ns = bpf_ktime_get_ns();
	e->rs_wait = BPF_CORE_READ(stats, rs_wait);
	e->rs_request_delay = BPF_CORE_READ(stats, rs_request_delay);
	e->rs_running = BPF_CORE_READ(stats, rs_running);
	e->rs_locked = BPF_CORE_READ(stats, rs_locked);
	e->rs_flushing = BPF_CORE_READ(stats, rs_flushing);
	e->rs_logging = BPF_CORE_READ(stats, rs_logging);
	e->rs_handle_count = BPF_CORE_READ(stats, rs_handle_count);
	e->rs_blocks = BPF_CORE_READ(stats, rs_blocks);
	e->rs_blocks_logged = BPF_CORE_READ(stats, rs_blocks_logged);
	e->pad2 = 0;

	bpf_ringbuf_submit(e, 0);
	return 0;
}
