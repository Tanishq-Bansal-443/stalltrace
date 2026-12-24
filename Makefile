# StallTrace Makefile
#
# Milestone 1: fsync-to-JBD2 Transaction Correlation

BUILD_DIR := build
SRC_BPF   := src/bpf/fsync_jbd2.bpf.c
SRC_USER  := src/userspace/main.c
SRC_CORR  := src/userspace/correlator.c
SRC_BENCH := tests/fsync_bench.c
SRC_TEST  := tests/test_correlator.c
VMLINUX_H := $(BUILD_DIR)/vmlinux.h
BPF_OBJ   := $(BUILD_DIR)/fsync_jbd2.bpf.o
SKEL_H    := $(BUILD_DIR)/fsync_jbd2.skel.h
BIN       := $(BUILD_DIR)/stalltrace
BENCH_BIN := $(BUILD_DIR)/fsync_bench
TEST_BIN  := $(BUILD_DIR)/test_correlator

SRC_BPF_M2  := src/bpf/m2_causality.bpf.c
SRC_USER_M2 := src/userspace/main_m2.c
SRC_CORR_M2 := src/userspace/correlator_m2.c
SRC_TEST_M2 := tests/test_correlator_m2.c
BPF_OBJ_M2  := $(BUILD_DIR)/m2_causality.bpf.o
SKEL_H_M2   := $(BUILD_DIR)/m2_causality.skel.h
BIN_M2      := $(BUILD_DIR)/stalltrace_m2
TEST_BIN_M2 := $(BUILD_DIR)/test_correlator_m2

CLANG     ?= clang
BPFTOOL   ?= bpftool
CC        ?= gcc

ARCH := $(shell uname -m | sed 's/x86_64/x86/' | sed 's/aarch64/arm64/')

LIBBPF_CFLAGS := $(shell pkg-config --cflags libbpf)
LIBBPF_LIBS   := $(shell pkg-config --libs libbpf)

BPF_CFLAGS := -g -O2 -target bpf -D__TARGET_ARCH_$(ARCH) \
              -Wall -Wextra -Werror \
              -Wno-missing-declarations -Wno-unused-parameter \
              -I$(BUILD_DIR) -Isrc/common

USER_CFLAGS := -g -O2 -Wall -Wextra -Werror \
               -I$(BUILD_DIR) -Isrc/common $(LIBBPF_CFLAGS)
USER_LDFLAGS := $(LIBBPF_LIBS) -lelf -lz

.PHONY: help check build test clean

help:
	@printf 'StallTrace Build Targets\n'
	@printf '  make help   - Show this help message\n'
	@printf '  make check  - Run read-only environment preflight (scripts/check-env.sh)\n'
	@printf '  make build  - Build vmlinux.h, eBPF object, skeleton, and stalltrace binary\n'
	@printf '  make clean  - Remove generated files in %s/ (preserving .gitkeep)\n' "$(BUILD_DIR)"

check:
	./scripts/check-env.sh

build: $(BIN) $(BENCH_BIN) $(TEST_BIN) $(BIN_M2) $(TEST_BIN_M2)

test: $(TEST_BIN) $(TEST_BIN_M2)
	./$(TEST_BIN)
	./$(TEST_BIN_M2)

$(VMLINUX_H): /sys/kernel/btf/vmlinux
	@mkdir -p $(BUILD_DIR)
	$(BPFTOOL) btf dump file $< format c > $@

$(BPF_OBJ): $(SRC_BPF) $(VMLINUX_H) src/common/events.h
	@mkdir -p $(BUILD_DIR)
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@

$(SKEL_H): $(BPF_OBJ)
	$(BPFTOOL) gen skeleton $< > $@

$(BIN): $(SRC_USER) $(SRC_CORR) $(SKEL_H) src/common/events.h src/userspace/correlator.h
	$(CC) $(USER_CFLAGS) $(SRC_USER) $(SRC_CORR) -o $@ $(USER_LDFLAGS)

$(BENCH_BIN): $(SRC_BENCH)
	@mkdir -p $(BUILD_DIR)
	$(CC) -g -O2 -Wall -Wextra -Werror $< -o $@ -lpthread

$(TEST_BIN): $(SRC_TEST) $(SRC_CORR) src/userspace/correlator.h src/common/events.h
	@mkdir -p $(BUILD_DIR)
	$(CC) -g -O2 -Wall -Wextra -Werror -Isrc/common -Isrc/userspace $(SRC_TEST) $(SRC_CORR) -o $@

$(BPF_OBJ_M2): $(SRC_BPF_M2) $(VMLINUX_H) src/common/events_m2.h
	@mkdir -p $(BUILD_DIR)
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@

$(SKEL_H_M2): $(BPF_OBJ_M2)
	$(BPFTOOL) gen skeleton $< > $@

$(BIN_M2): $(SRC_USER_M2) $(SRC_CORR_M2) $(SRC_CORR) $(SKEL_H) $(SKEL_H_M2) \
           src/common/events.h src/common/events_m2.h \
           src/userspace/correlator.h src/userspace/correlator_m2.h
	$(CC) $(USER_CFLAGS) -Isrc/userspace $(SRC_USER_M2) $(SRC_CORR_M2) $(SRC_CORR) -o $@ $(USER_LDFLAGS)

$(TEST_BIN_M2): $(SRC_TEST_M2) $(SRC_CORR_M2) $(SRC_CORR) \
                src/userspace/correlator_m2.h src/userspace/correlator.h \
                src/common/events_m2.h src/common/events.h
	@mkdir -p $(BUILD_DIR)
	$(CC) -g -O2 -Wall -Wextra -Werror -Isrc/common -Isrc/userspace $(SRC_TEST_M2) $(SRC_CORR_M2) $(SRC_CORR) -o $@

clean:
	@find "$(BUILD_DIR)" -mindepth 1 ! -name '.gitkeep' -delete
	@printf 'Cleaned %s/\n' "$(BUILD_DIR)"
