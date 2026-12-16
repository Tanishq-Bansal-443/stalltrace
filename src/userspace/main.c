/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 1: Userspace Loader & Ring-Buffer Loop
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <bpf/libbpf.h>
#include "fsync_jbd2.skel.h"
#include "correlator.h"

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
	struct fsync_jbd2_bpf *skel = NULL;
	struct ring_buffer *rb = NULL;
	struct correlator corr = {};
	int duration_sec = 0;
	int opt, err;

	while ((opt = getopt(argc, argv, "d:vh")) != -1) {
		switch (opt) {
		case 'd':
			duration_sec = atoi(optarg);
			break;
		case 'v':
			corr.verbose = true;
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

	skel = fsync_jbd2_bpf__open_and_load();
	if (!skel) {
		fprintf(stderr, "Failed to open and load BPF skeleton: %s\n", strerror(errno));
		return 1;
	}

	err = fsync_jbd2_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to attach BPF programs: %s (%d)\n", strerror(-err), err);
		goto cleanup;
	}

	rb = ring_buffer__new(bpf_map__fd(skel->maps.rb), correlator_handle_event, &corr, NULL);
	if (!rb) {
		fprintf(stderr, "Failed to create ring buffer: %s\n", strerror(errno));
		err = -1;
		goto cleanup;
	}

	printf("StallTrace Milestone 1 running...%s\n",
	       duration_sec > 0 ? " (timed run)" : " Press Ctrl+C to stop and print report.");
	fflush(stdout);

	struct timespec start_ts;
	clock_gettime(CLOCK_MONOTONIC, &start_ts);

	while (!exiting) {
		err = ring_buffer__poll(rb, 100 /* ms */);
		if (err == -EINTR) {
			err = 0;
			break;
		}
		if (err < 0) {
			fprintf(stderr, "Error polling ring buffer: %d\n", err);
			break;
		}
		err = 0;

		if (duration_sec > 0) {
			struct timespec now_ts;
			clock_gettime(CLOCK_MONOTONIC, &now_ts);
			if (now_ts.tv_sec - start_ts.tv_sec >= duration_sec)
				break;
		}
	}

	ring_buffer__consume(rb);

	uint64_t dropped = skel->bss ? skel->bss->dropped_events : 0;
	correlator_print_report(&corr, dropped);

cleanup:
	ring_buffer__free(rb);
	fsync_jbd2_bpf__destroy(skel);
	correlator_free(&corr);
	return err ? 1 : 0;
}
