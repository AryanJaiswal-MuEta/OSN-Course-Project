CC = cc
AR = ar
CPPFLAGS = -Iinclude -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -Werror -g
LDFLAGS =

CORE = build/registry.o build/lifecycle.o build/loop.o build/service.o build/dispatch.o build/policy.o build/dependencies.o build/quotas.o build/placement.o build/preemption.o build/recovery.o build/output.o build/cron.o
HEADERS = include/model.h include/scheduler.h include/scheduler_loop.h include/scheduler_service.h include/scheduler_cron.h
COMMON = build/protocol.o build/transport.o build/discovery.o build/logging.o build/sha256.o
COMMON_HEADERS = include/protocol.h include/transport.h include/discovery.h include/logging.h include/sha256.h
RUNNER = build/worker_runner.o build/worker_files.o build/worker_platform.o
RUN_HEADERS = include/model.h include/runner.h include/worker_config.h include/worker_loop.h include/worker_discovery.h include/worker_cache.h include/sha256.h include/discovery.h src/worker/internal.h src/worker/node.h

.PHONY: all clean
all: scheduler worker client

scheduler worker client: %: build/%
	ln -sf build/$@ $@

build:
	mkdir -p build

build/protocol.o: src/common/protocol.c include/protocol.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/transport.o: src/common/transport.c include/transport.h include/protocol.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/discovery.o: src/common/discovery.c include/discovery.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/logging.o: src/common/logging.c include/logging.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/sha256.o: src/common/sha256.c include/sha256.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/%.o: src/scheduler/%.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/libscheduler.a: $(CORE) Makefile
	rm -f $@
	$(AR) rcs $@ $(CORE)

build/worker_%.o: src/worker/%.c $(RUN_HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/librunner.a: $(RUNNER) Makefile
	rm -f $@
	$(AR) rcs $@ $(RUNNER)

build/scheduler: src/scheduler/main.c src/scheduler/network.c src/scheduler/client_services.c src/scheduler/artifacts.c src/scheduler/events.c src/scheduler/artifacts.h src/scheduler/server.h build/libscheduler.a $(COMMON) $(HEADERS) $(COMMON_HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) src/scheduler/main.c src/scheduler/network.c src/scheduler/client_services.c src/scheduler/artifacts.c src/scheduler/events.c build/libscheduler.a $(COMMON) $(LDFLAGS) -pthread -o $@

build/worker: src/worker/main.c build/worker_config.o build/worker_loop.o build/worker_discovery.o build/worker_network.o build/worker_cache.o build/librunner.a $(COMMON) $(RUN_HEADERS) $(COMMON_HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< build/worker_config.o build/worker_loop.o build/worker_discovery.o build/worker_network.o build/worker_cache.o build/librunner.a $(COMMON) $(LDFLAGS) -pthread -o $@

build/client: src/client/main.c build/worker_discovery.o include/worker_discovery.h $(COMMON) $(COMMON_HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< build/worker_discovery.o $(COMMON) $(LDFLAGS) -pthread -o $@

clean:
	rm -f scheduler worker client
	rm -rf build
