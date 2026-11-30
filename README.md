# OSN Distributed Compute Cluster

A C/POSIX batch cluster with three programs: a central scheduler, worker nodes that run executables, and an interactive client. Communication uses TCP frames; workers and clients find the scheduler through UDP broadcast.

The scheduler supports FIFO or priority scheduling with aging, resource accounting, load/cache-aware placement, dependencies and groups, fair-share quotas, preemption, recurring jobs, worker-loss recovery, output streaming and cooperative checkpoint migration. Registries and cache inventories use linked lists. Transferred executables use SHA-256 content identities.

## Build

Use Linux, WSL Ubuntu, or macOS with a C11 compiler and Make. Python 3 is needed for tests; Docker is optional for the isolated test setup. Native Windows execution is not supported. The tested release environment is Ubuntu 24.04; macOS code paths still need a run on a Mac.

```sh
make all
```

This produces `build/scheduler`, `build/worker` and `build/client`, plus the scheduler/runner static libraries. No external cryptographic library is required. Build scheduler, worker and client from the same revision because they share the wire protocol.

## Run on two laptops

Connect both laptops to the same LAN/hotspot and allow the chosen TCP port and UDP discovery port. Discovery requires a network that allows broadcast; client/AP isolation can prevent it. Use the same `-discovery-port` for every process in one cluster.

On laptop A, start the scheduler:

```sh
./build/scheduler 8080 PRIORITY
# Or: ./build/scheduler 8080 FIFO -discovery-port 9998
```

On laptop B, start a worker:

```sh
sudo ./build/worker -cores 2 -ram 1024
```

On laptop A, optionally run a local worker, then open the client in another terminal:

```sh
sudo ./build/worker -cores 1 -ram 512
./build/client -user aryan
```

Worker cores/RAM are clamped to detected physical capacity. `-gpu N` advertises logical GPU slots; it does not configure a GPU runtime. Running a worker with sudo enables the required privilege drop to `nobody`. Without root, the worker warns and runs jobs as the invoking user for development.

An explicit IPv4 endpoint is a **fallback** after three discovery attempts of up to two seconds each:

```sh
sudo ./build/worker 192.168.1.10 8080 -cores 2 -ram 1024 -discovery-port 9999
./build/client 192.168.1.10 8080 -user aryan -discovery-port 9999
```

Without discovery or a fallback, startup reports an error and exits after the attempts. A worker that previously found an endpoint retries rediscovery after a lost connection. After disconnection, the client rediscovers/relogs in, and the worker kills/reaps old local jobs before registering again. An unanswered client command has an unknown outcome and is never automatically replayed; check status before resubmitting.

The username is the owner identity, with 1-31 ASCII letters/digits or `_`, `-`, `.`. Omit `-user` to enter it interactively. Multiple sessions with the same username are supported.

## Client commands

A job runs one executable with no extra command-line arguments. Cores and GPUs are scheduler accounting; requesting several cores does not automatically parallelize a program.

```text
submit <path> -cores <n> -ram <MB> -time <sec> -prio <1-3>
    [-gpu <n>] [-group <id>] [-preemptible]
    [-depends-on <id,gID,...> | -every <sec>]
nodes
status <job_id>
logs <job_id> [-f]
cancel <job_id>
migrate <job_id>
crons
cancel-cron <template_id>
help
quit / exit
```

`-cores`, `-ram`, `-time` and `-prio` are required. Priority 1 is highest. Cores/RAM/time/group/interval must be positive, GPU may be zero. Duplicate/unknown flags, missing values, malformed numbers and `-every` with dependencies are rejected. Paths containing spaces can be quoted. These are executable paths, not shell expressions.

```text
submit /absolute/path/hello -cores 1 -ram 128 -time 10 -prio 2
submit true -cores 1 -ram 64 -time 5 -prio 3 -group 7 -preemptible
submit /absolute/path/next -cores 1 -ram 128 -time 10 -prio 1 -depends-on 1,g7
submit /absolute/path/report -cores 1 -ram 128 -time 5 -prio 2 -every 10
status 1
logs 1
logs 1 -f
cancel 1
migrate 2
crons
cancel-cron 1
```

Replace example IDs with returned IDs. Group dependencies snapshot existing group members at submission. Failed/cancelled prerequisites cancel dependent jobs. Cron template IDs are separate from job IDs, start at 1, and cancelling a template stops future copies only. The first copy is injected immediately; later copies may overlap.

`nodes` shows worker state, free/total resources, active jobs and load. `status` shows state, owner, worker/run identity, retry count, telemetry, checkpoint information and a reason. `[Event]` notifications arrive while the client is idle; job events go to the owner's connected sessions. Worker availability events are public.

`logs` returns the latest 64 KiB of combined stdout/stderr. `logs -f` follows live chunks and ends with `-- Job <id> finished --`. Ctrl+C during follow detaches and restores the prompt; Ctrl+C at the normal prompt exits. Pipe input and EOF are supported, with commands processed in order.

## Scheduling, execution and recovery

FIFO keeps head-of-line blocking. PRIORITY skips non-fitting jobs and improves queued priority every 10 seconds, down to 1. Placement prefers idle workers, then cached content, lower normalized load and fewer jobs. Fair share skips a user above 50% of cluster running cores while an eligible competing user is queued; it is not a hard admission cap. Priority-1 work can preempt eligible lower-priority jobs and hold them until the beneficiary starts.

Workers send heartbeats every two seconds. A missed heartbeat marks a worker SUSPECTED; about six seconds without one marks it DEAD. Lost work requeues with a fresh execution token, up to three total worker-loss attempts. Migration and preemption do not consume those attempts. Resources remain reserved until exec/start/stop/session outcomes are confirmed.

Each job uses `/tmp/osn_job_<id>`. Workers apply CPU, address-space and process limits plus a wall-clock timeout. macOS uses sampled memory enforcement where address-space limits are ineffective. Stdout/stderr go to `output.log`, then stream to the scheduler before result reporting and cleanup. `RLIMIT_NPROC=64` is a **per-user** budget shared by that user's jobs; run the large CLI stress suite in Docker/root mode so 64 test clients do not consume a non-root worker's own UID budget.

Type `drain` in the worker terminal, or send Ctrl+C/SIGINT, to stop receiving work, finish active jobs and exit. SIGTERM is the immediate abort path. The Docker worker service uses SIGINT for graceful stops.

### Executable transfer and cache

A readable scheduler-local path containing `/` is snapshotted and hashed in a background thread. The scheduler sends the content once, then uses cache references. A missing/corrupt cache reference triggers verified retransmission on the same execution attempt. Assignment waits for the worker's executable-readiness acknowledgement. Bare PATH commands such as `ls` or `true` execute locally on the selected worker. An unavailable scheduler path falls back to worker-local execution and fails if absent there too.

The **scheduler** must be able to read the submitted local file; the client does not upload files. Use binaries built for the worker's OS and CPU architecture. Linux and macOS binaries are not interchangeable.

Each executable is capped at 64 MiB. The worker cache defaults to `/tmp/osn_cache_<uid>` and 512 MiB; configure `OSN_CACHE_DIR` and `OSN_CACHE_SIZE_MB` before starting a worker. Give simultaneous workers on one host distinct cache directories. LRU eviction excludes pinned/in-use entries; a protected entry may temporarily exceed the configured budget. Inventory is scanned and reported after restart.

### Cooperative checkpoints

A participating program receives `OSN_CHECKPOINT_DIR`. It should atomically publish a small `state` file there, and read it on startup to resume. The worker samples changes roughly every 500 ms. The scheduler restores the latest state before binary staging/exec after migration, preemption or worker loss. Migration sends SIGTERM and allows two seconds before SIGKILL. Ordinary executables without checkpoint support restart from the beginning.

```sh
make build/counter
```

Submit the absolute path to `build/counter`, follow its progress, then run `migrate <id>` from another client with the same username. The fixture prints `resume=N` and continues towards 50. Checkpoint state is capped at 512 KiB.

## Tests

Run suites sequentially: separate local scheduler processes can reuse the same `/tmp/osn_job_<id>` paths.

```sh
make test test-worker test-worker-discovery test-cli
sudo make stress-cli
```

Unit, protocol, fixture-peer and real-process tests cover policies, quotas, admission capacity, dependencies, cron, heartbeat rescue, preemption, stop barriers, malformed framing, limits, output backpressure, cache repair/LRU, checkpoint restore, migration, drain and every CLI command. `test-cli` also checks reconnect/re-login without submission replay. Stress checks use actual CLI processes, not just direct protocol messages.

### Docker: isolated two-laptop simulation

Docker Desktop must use Linux containers. These commands work from the repository root on Windows, Linux or macOS with Docker Compose:

```sh
docker compose up -d --build
docker compose exec -T laptop-a python3 tests/test_client_cli.py --external
python3 tests/test_docker_faults.py
```

On Windows the last command can use `python` instead of `python3`. Laptop A contains the scheduler, one 1-core/512-MB worker and client processes. Laptop B contains a 2-core/1024-MB worker. Containers have separate filesystems, process namespaces, caches and network interfaces on a bridge. No shared job/cache volume or host port publishing is used. The test creates an executable only on A, forces it onto B, migrates checkpointed work, exercises all CLI commands, then submits 256 jobs from 32 concurrent CLI processes. Host-side fault injection pauses B until heartbeat loss, resumes it to verify recovery, and stops it with SIGINT to verify draining.

Run the full regression/stress suite in a separate disposable container:

```sh
docker run --rm --init osn-validation:local make test test-worker test-worker-discovery test-cli stress-cli
```

For manual interaction:

```sh
docker compose exec laptop-a ./build/client -user aryan
docker compose exec laptop-a tail -f /tmp/scheduler.log
docker compose logs -f laptop-b
docker compose down
```

These tests simulate two networked machines on **one physical host**. A real two-laptop/hotspot test and a native macOS run remain separate validation steps. See [release validation](docs/release-validation.md) for the measured run and coverage boundaries.

## Repository and submission

- `include/`: shared models, protocol and service interfaces.
- `src/common/`, `src/scheduler/`, `src/worker/`, `src/client/`: production sources.
- `Makefile`: builds all three executables and test targets.
- `tests/`, `tools/`: regression tests, controlled workloads and runner utilities.
- `compose.yaml`, `.dockerignore`, `tests/docker/`: reproducible isolated validation setup.
- `docs/`: integration contracts and implementation/validation notes. Older dated handoffs describe earlier milestones; this README and the latest release report describe the current integration.

For the final team repository, include **all shared headers, all four source directories, the Makefile and README** together. Keep tests and Docker setup so the results are reproducible; they are not runtime dependencies. Do not submit `build/`, `__pycache__/`, local planning notes, screenshots, IDE caches or copied worker job/cache directories. Copying only `include/` and `src/scheduler/` is insufficient for the complete project.

The scheduler's jobs, cron templates, retained logs and checkpoints are in memory and do not survive scheduler restart. Worker executable caches survive worker restart while their directory exists. Login uses username ownership without passwords/TLS; this is a trusted course-lab system, and its process limits/privilege drop are not a general hostile-code sandbox.

Protocol details: [framing and messages](docs/protocol.md), [logs/cron client payloads](docs/logs-cron-client-contract.md), [artifact and owner-event contract](docs/artifact-events-handoff.md).
