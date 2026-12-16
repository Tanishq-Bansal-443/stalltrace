/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * StallTrace — Milestone 1 Controlled fsync/fdatasync Benchmark
 *
 * Exercises:
 *   1. Repeated write + fsync()
 *   2. Repeated write + fdatasync() (in-place overwrite vs append)
 *   3. Back-to-back fsync() with no intervening writes (already-committed / no-wait)
 *   4. Concurrent multi-threaded fsync() callers sharing one ext4 filesystem
 *
 * Usage: ./build/fsync_bench <ext4_dir>
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct worker_arg {
	const char *dir;
	int id;
	int iters;
};

static void *concurrent_worker(void *arg)
{
	struct worker_arg *w = arg;
	char path[512];
	char buf[4096];

	snprintf(path, sizeof(path), "%s/worker_%d.dat", w->dir, w->id);
	memset(buf, 'A' + w->id, sizeof(buf));

	int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
	if (fd < 0) {
		perror("open worker file");
		return NULL;
	}

	for (int i = 0; i < w->iters; i++) {
		if (pwrite(fd, buf, sizeof(buf), (off_t)i * sizeof(buf)) < 0) {
			perror("pwrite");
			break;
		}
		if (fsync(fd) < 0) {
			perror("fsync");
			break;
		}
	}

	close(fd);
	return NULL;
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "Usage: %s <ext4_directory>\n", argv[0]);
		return 1;
	}

	const char *dir = argv[1];
	char path[512];
	char buf[4096];
	memset(buf, 'S', sizeof(buf));

	snprintf(path, sizeof(path), "%s/seq_test.dat", dir);
	int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
	if (fd < 0) {
		perror("open seq_test.dat");
		return 1;
	}

	printf("[1/4] Repeated write + fsync (5 iterations)...\n");
	for (int i = 0; i < 5; i++) {
		if (write(fd, buf, sizeof(buf)) != sizeof(buf)) {
			perror("write");
			close(fd);
			return 1;
		}
		if (fsync(fd) < 0) {
			perror("fsync");
			close(fd);
			return 1;
		}
	}

	printf("[2/4] In-place overwrite + fdatasync (5 iterations)...\n");
	for (int i = 0; i < 5; i++) {
		buf[0] = (char)('0' + i);
		if (pwrite(fd, buf, sizeof(buf), 0) != sizeof(buf)) {
			perror("pwrite");
			close(fd);
			return 1;
		}
		if (fdatasync(fd) < 0) {
			perror("fdatasync");
			close(fd);
			return 1;
		}
	}

	printf("[3/4] Back-to-back fsync with no writes (5 iterations)...\n");
	for (int i = 0; i < 5; i++) {
		if (fsync(fd) < 0) {
			perror("fsync clean");
			close(fd);
			return 1;
		}
	}
	close(fd);

	printf("[4/4] Concurrent fsync callers (4 threads x 5 iterations)...\n");
	pthread_t tids[4];
	struct worker_arg args[4];
	for (int i = 0; i < 4; i++) {
		args[i].dir = dir;
		args[i].id = i;
		args[i].iters = 5;
		if (pthread_create(&tids[i], NULL, concurrent_worker, &args[i]) != 0) {
			perror("pthread_create");
			return 1;
		}
	}
	for (int i = 0; i < 4; i++)
		pthread_join(tids[i], NULL);

	printf("Benchmark complete.\n");
	return 0;
}
