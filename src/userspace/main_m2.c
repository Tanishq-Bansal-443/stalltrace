/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 2: Combined M1 + M2 Loader & Ring-Buffer Loop
 *
 * Loads both the frozen Milestone 1 BPF skeleton (fsync_jbd2.skel.h) and the
 * Milestone 2 BPF skeleton (m2_causality.skel.h), polls both ring buffers,
 * and prints the frozen M1 report followed by the M2 end-to-end dependency report.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <bpf/libbpf.h>
#include "events_m2.h"
#include "fsync_jbd2.skel.h"
#include "m2_causality.skel.h"
#include "correlator.h"
#include "correlator_m2.h"

static volatile sig_atomic_t exiting = 0;

static void sig_handler(int sig)
{
	(void)sig;
	exiting = 1;
}

static int libbpf_print_fn(enum libbpf_print_level level, const char *format, va_list args)
{
	if (level == LIBBPF_DEBUG)
		return 0;
	return vfprintf(stderr, format, args);
}

static void usage(const char *prog)
{
	fprintf(stderr, "Usage: %s [-d seconds] [-v]\n", prog);
	fprintf(stderr, "  -d <sec>  Run for <sec> seconds then print report and exit\n");
	fprintf(stderr, "  -v        Verbose: print each event as it arrives\n");
}

int main(int argc, char **argv)
{
	struct fsync_jbd2_bpf *skel_m1 = NULL;
	struct m2_causality_bpf *skel_m2 = NULL;
	struct ring_buffer *rb_m1 = NULL;
	struct ring_buffer *rb_m2 = NULL;
	struct correlator corr_m1 = {};
	struct correlator_m2 corr_m2 = {};
	int duration_sec = 0;
	int opt, err = 0;

	while ((opt = getopt(argc, argv, "d:vh")) != -1) {
		switch (opt) {
		case 'd':
			duration_sec = atoi(optarg);
			break;
		case 'v':
			corr_m1.verbose = true;
			corr_m2.verbose = true;
			break;
		case 'h':
		default:
			usage(argv[0]);
			return opt == 'h' ? 0 : 1;
		}
	}

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, sig_handler);
	signal(SIGTERM, sig_handler);

	skel_m1 = fsync_jbd2_bpf__open_and_load();
	if (!skel_m1) {
		fprintf(stderr, "Failed to open/load M1 BPF skeleton: %s\n", strerror(errno));
		return 1;
	}

	skel_m2 = m2_causality_bpf__open_and_load();
	if (!skel_m2) {
		fprintf(stderr, "Failed to open/load M2 BPF skeleton: %s\n", strerror(errno));
		err = -1;
		goto cleanup;
	}

	err = fsync_jbd2_bpf__attach(skel_m1);
	if (err) {
		fprintf(stderr, "Failed to attach M1 BPF programs: %s (%d)\n", strerror(-err), err);
		goto cleanup;
	}

	err = m2_causality_bpf__attach(skel_m2);
	if (err) {
		fprintf(stderr, "Failed to attach M2 BPF programs: %s (%d)\n", strerror(-err), err);
		goto cleanup;
	}

	rb_m1 = ring_buffer__new(bpf_map__fd(skel_m1->maps.rb),
				 correlator_handle_event, &corr_m1, NULL);
	if (!rb_m1) {
		fprintf(stderr, "Failed to create M1 ring buffer: %s\n", strerror(errno));
		err = -1;
		goto cleanup;
	}

	rb_m2 = ring_buffer__new(bpf_map__fd(skel_m2->maps.rb_m2),
				 correlator_m2_handle_event, &corr_m2, NULL);
	if (!rb_m2) {
		fprintf(stderr, "Failed to create M2 ring buffer: %s\n", strerror(errno));
		err = -1;
		goto cleanup;
	}

	printf("StallTrace Milestone 2 (M1+M2) running...%s\n",
	       duration_sec > 0 ? " (timed run)" : " Press Ctrl+C to stop and print report.");
	fflush(stdout);

	struct pollfd fds[2] = {
		{ .fd = ring_buffer__epoll_fd(rb_m1), .events = POLLIN },
		{ .fd = ring_buffer__epoll_fd(rb_m2), .events = POLLIN },
	};
	struct timespec start_ts;
	clock_gettime(CLOCK_MONOTONIC, &start_ts);

	while (!exiting) {
		int n = poll(fds, 2, 100 /* ms */);
		if (n < 0) {
			if (errno == EINTR)
				break;
			fprintf(stderr, "poll() failed: %s\n", strerror(errno));
			err = -1;
			break;
		}
		if (n > 0) {
			if (fds[0].revents & POLLIN) {
				err = ring_buffer__consume(rb_m1);
				if (err < 0) {
					fprintf(stderr, "Error consuming M1 ring buffer: %d\n", err);
					break;
				}
			}
			if (fds[1].revents & POLLIN) {
				err = ring_buffer__consume(rb_m2);
				if (err < 0) {
					fprintf(stderr, "Error consuming M2 ring buffer: %d\n", err);
					break;
				}
			}
			err = 0;
		}

		if (duration_sec > 0) {
			struct timespec now_ts;
			clock_gettime(CLOCK_MONOTONIC, &now_ts);
			if (now_ts.tv_sec - start_ts.tv_sec >= duration_sec)
				break;
		}
	}

	ring_buffer__consume(rb_m1);
	ring_buffer__consume(rb_m2);

	uint64_t m1_dropped = skel_m1->bss ? skel_m1->bss->dropped_events : 0;
	struct st_m2_counters m2_cnt = {};
	if (skel_m2->bss)
		m2_cnt = skel_m2->bss->m2_counters;

	correlator_print_report(&corr_m1, m1_dropped);
	correlator_m2_print_end_to_end(&corr_m2, &corr_m1, &m2_cnt);

cleanup:
	ring_buffer__free(rb_m2);
	ring_buffer__free(rb_m1);
	m2_causality_bpf__destroy(skel_m2);
	fsync_jbd2_bpf__destroy(skel_m1);
	correlator_m2_free(&corr_m2);
	correlator_free(&corr_m1);
	return err ? 1 : 0;
}
