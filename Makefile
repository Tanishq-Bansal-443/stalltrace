# StallTrace Makefile
#
# Current stage: Repository scaffolding & Milestone 0 preflight.
# Actual eBPF and userspace targets will be added starting in Milestone 1.

BUILD_DIR := build

.PHONY: help check build clean

help:
	@printf 'StallTrace Build Targets\n'
	@printf '  make help   - Show this help message\n'
	@printf '  make check  - Run read-only environment preflight (scripts/check-env.sh)\n'
	@printf '  make build  - Placeholder (tracing implementation begins in Milestone 1)\n'
	@printf '  make clean  - Remove generated files in %s/ (preserving .gitkeep)\n' "$(BUILD_DIR)"

check:
	./scripts/check-env.sh

build:
	@printf 'build: placeholder — no eBPF or userspace sources implemented yet (Milestone 1 pending).\n'

clean:
	@find "$(BUILD_DIR)" -mindepth 1 ! -name '.gitkeep' -delete
	@printf 'Cleaned %s/\n' "$(BUILD_DIR)"
