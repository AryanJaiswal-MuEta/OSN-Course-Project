# Distributed Compute Cluster

## 1. What the project does

This is our OSN course project: a small cluster that runs submitted programs across worker machines. The **scheduler** keeps the queue and chooses a worker, the **worker** runs the program under resource limits, and the **client** provides the commands to submit and manage jobs.

The implementation is in C. Programs communicate over TCP, and workers and clients use UDP broadcast to find the scheduler. The sections below follow the order of the project question.

## 2. Build and start the system

You'll need a C11 compiler (`cc`, GCC or Clang), Make, and a POSIX environment. Use Linux, macOS, or Ubuntu through WSL on Windows. Build the scheduler, worker and client from the same revision.

```sh
make all
```

This creates `scheduler`, `worker` and `client` in the project root, linked to the compiled programs in `build/`. These are the command lines from the question:

```text
./scheduler <port> <FIFO|PRIORITY> [-discovery-port <port>]
./worker [<scheduler_ip> <scheduler_port>] -cores <n> -ram <MB> [-gpu <n>] [-discovery-port <port>]
./client [<scheduler_ip> <scheduler_port>] [-user <username>] [-discovery-port <port>]
```

### Start with three terminals

Open each terminal in the project directory.

**Terminal 1 - scheduler:**

```sh
./scheduler 8080 PRIORITY
```

**Terminal 2 - worker:**

```sh
sudo ./worker -cores 2 -ram 1024
```

**Terminal 3 - client:**

```sh
./client -user aryan
```

At `client>`, try:

```text
nodes
submit ls -cores 1 -ram 64 -time 5 -prio 2
status 1
logs 1
```

Replace `1` with the job ID returned by your submission. `help` shows all commands, and `quit` closes the client.

Using sudo lets the worker run jobs as `nobody`. Without root, it warns and runs jobs as the invoking user for development. Requested cores and RAM are reduced if they exceed detected physical capacity. GPU slots are accounting counters and are not clamped.

### Run across two machines

Build on both machines and join the same LAN or hotspot. Run the scheduler and client on machine A, and the worker on B. A can run a worker too. Allow the scheduler's TCP port and UDP discovery port through the firewall; the discovery port defaults to `9999`.

If broadcast is blocked, provide A's actual IPv4 address as a fallback:

```sh
sudo ./worker 192.168.1.10 8080 -cores 2 -ram 1024
./client 192.168.1.10 8080 -user aryan
```

Discovery still runs first: three attempts, each waiting up to two seconds, before using the supplied fallback. Initial startup fails clearly if neither discovery nor a fallback provides an endpoint. A worker that previously found an endpoint retries rediscovery after losing its connection.

For separate clusters on the same network, pass a different `-discovery-port` to all three programs. After reconnecting, a worker gets a new worker ID; it kills and reaps its old local jobs before registering again. Clients log in again but do not replay unanswered commands, because a submission may already have been accepted.

## 3. Client commands

Leave out `-user` to enter a username at a prompt. Names contain 1-31 ASCII letters, digits, dots, underscores or hyphens. Multiple clients can use the same username and manage the same jobs. Status, output and job controls are checked against that username.

| Command | What it does |
| --- | --- |
| `submit <path> <flags>` | Submit an executable and return its job ID. |
| `nodes` | List worker IDs, states, free/total resources, jobs and load. |
| `status <id>` | Show state, owner, assignment, usage, retries, checkpoint details and diagnosis. |
| `logs <id>` | Show the retained output collected so far. |
| `logs <id> -f` | Show retained output, then follow live output. |
| `cancel <id>` | Cancel a waiting, queued or running job. |
| `migrate <id>` | Stop and restart a running job using its latest checkpoint. |
| `crons` | List your active recurring templates. |
| `cancel-cron <id>` | Stop future copies of a recurring template. |
| `help` | Show command syntax. |
| `quit` or `exit` | Close the client. |

A submission needs four flags:

```text
submit /absolute/path/to/program -cores 1 -ram 128 -time 10 -prio 2
```

| Flag | Meaning |
| --- | --- |
| `-cores <n>` | Required. Cores to reserve. |
| `-ram <MB>` | Required. Memory limit. |
| `-time <sec>` | Required. Time limit. |
| `-prio <1-3>` | Required. Priority 1 is highest. |
| `-gpu <n>` | Optional. GPU slots; defaults to 0. |
| `-group <id>` | Optional. Add the job to a positive numbered group. |
| `-depends-on <ids>` | Optional. Wait for job IDs or group references, such as `1,g7`. |
| `-preemptible` | Optional. Allow higher-priority work to stop and requeue this job. |
| `-every <sec>` | Optional. Create recurring copies; cannot be combined with dependencies. |

Use positive values for cores, RAM, time, groups and intervals. GPU may be zero. Missing, repeated or unknown flags and malformed numbers are rejected. Quote paths containing spaces. A job runs one executable with no extra arguments or shell expressions.

The scheduler must be able to read a submitted local file. The client sends a path, not file contents. Bare commands such as `ls` are looked up on the worker. A transferred binary must match the worker's OS and CPU architecture.

Job state changes appear as `[Event]` messages even while the client is idle. Job events go to the owner's sessions; worker availability events are visible to all connected clients. If a connection drops before a reply arrives, check the existing job's status before resubmitting.

## 4. Scheduler and decision order

The scheduler uses one nonblocking `poll()` loop for connections, timers and cluster state. A background thread prepares executable snapshots; its results return to the main loop. Fresh admission is limited to 1024 pending jobs. Internal recovery requeues are kept even when admission is full.

Each scheduling pass follows the question's order:

1. Consider QUEUED jobs. WAITING jobs stay out until their dependencies complete.
2. Under PRIORITY, improve effective priority every 10 queued seconds, down to 1.
3. Order by submission under FIFO, or effective priority then submission age under PRIORITY.
4. For each job, apply its preemption hold, then the conditional user quota.
5. Find ALIVE workers with enough free cores, RAM and GPU slots. Exclude SUSPECTED, DEAD and DRAINING workers. After migration, prefer a different worker when one qualifies.
6. Choose idle before busy, then cached content, lower CPU load, and fewer jobs. Pending reservations count toward placement. If the preferred worker has the executable cached and its connection is busy, wait for that connection to become writable.
7. If nothing fits, a priority-1 job tries preemption before the next candidate. FIFO stops at its blocked head; PRIORITY can continue to other jobs.
8. After selecting a worker, send saved checkpoint state first, then the executable or cache reference. For transferred files, wait for executable readiness before assignment.

Resources are reserved during transfer and launch. A job becomes RUNNING only after actual exec confirmation. Fresh execution tokens reject stale messages after restarts, migration or worker loss.

Workers send heartbeats every two seconds. A missed heartbeat marks a worker SUSPECTED; about six seconds without one marks it DEAD. Affected jobs go through LOST and requeue, becoming FAILED_PERMANENT after three worker-loss attempts. Preemption and migration do not consume that budget.

## 5. Worker execution and limits

Each job runs in `/tmp/osn_job_<id>`. The worker prepares its files, drops supplementary groups/GID/UID when running as root, applies resource limits, and starts the program using `fork()` and `execvp()`.

Limits include CPU time, address space, a wall-clock timeout and `RLIMIT_NPROC=64`. The process limit is shared per user. The worker samples the job leader's resident memory on Linux and macOS and stops the job if it exceeds the requested RAM. On Linux, the address-space ceiling includes up to 32 MiB of headroom for virtual mappings and allocation granularity. Cores and GPUs are bookkeeping; reserving several cores does not automatically parallelize a program.

Linux telemetry reads `/proc`; macOS uses `proc_pidinfo()`. Status includes live RAM, peak RAM, page faults and CPU time. Failure reasons distinguish setup/exec errors, nonzero exit codes, signals, timeouts and requested stops.

Cancellation kills the execution's process group and reaps it. The worker releases files only after output and the final result have been sent.

## 6. Streaming output

Both stdout and stderr go to the job's `output.log` and stream to the scheduler. The scheduler retains the latest 64 KiB per job.

`logs <id> -f` shows the snapshot and live output until the job finishes, ending with `-- Job <id> finished --`. Ctrl+C while following detaches and restores the prompt. Ctrl+C at the normal prompt exits the client. Slow readers have bounded queues and cannot make the whole cluster wait.

## 7. Logging

Scheduler and worker state changes use the shared `log_line()` helper with `[HH:MM:SS]` timestamps. Worker messages include `[WORKER <id>]` after registration and `[WORKER]` before it. Scheduler messages use `[SCHEDULER]`.

Logs include discovery/fallback, reservations and selection criteria, job transitions, cache transfer/reference/miss handling, checkpoints, recovery and drain start/completion. Client replies and `[Event]` messages are separate from these component logs.

## 8. Dependencies and groups

```text
submit /absolute/path/to/next -cores 1 -ram 128 -time 10 -prio 2 -depends-on 1,g7
```

The job waits until all prerequisites complete. A failed or cancelled prerequisite cancels dependents recursively. Group references capture the existing members at submission time; later additions do not change the dependency. Unknown job or group references are rejected.

## 9. Graceful draining

Type `drain` in the worker terminal or press Ctrl+C/SIGINT. The worker stops receiving new work, keeps sending heartbeats, finishes active jobs, sends remaining output and exits. There is no client drain command. SIGTERM is the immediate abort option.

## 10. Preemption

When a priority-1 job cannot fit, the scheduler looks for enough running jobs marked `-preemptible` to free every required resource. It selects lower-priority victims first, then newer jobs among equals, and stops once enough can be freed.

Victims are requeued without a failure charge. They remain held until the beneficiary starts, so they cannot immediately take the resources back. Holds are released if the beneficiary or worker becomes ineligible.

## 11. Fair-share quota

If one user holds more than half the cluster's cores in RUNNING jobs while another eligible user is queued and not over quota, further jobs from the first user are skipped. Exactly 50% is allowed. This rule runs before FIFO head blocking or priority selection; it is not a hard admission ceiling. Total capacity includes all workers except DEAD workers.

## 12. Recurring jobs

```text
submit /absolute/path/to/report -cores 1 -ram 128 -time 5 -prio 2 -every 10
crons
cancel-cron 1
```

Replace the template ID with the returned ID. Templates have a separate ID sequence starting at 1. The first job copy is created immediately, and later copies can overlap earlier runs. Copies inherit resources, owner, priority, group and preemptible status.

`cancel-cron` stops future copies and leaves existing jobs alone. A full queue rejects a new template; an existing template keeps its delayed occurrence and catches up gradually. Templates are kept in memory.

## 13. Executable caching

Readable scheduler-local paths containing `/` are snapshotted and identified with SHA-256. The snapshot keeps retries on the same content even if the original file changes. A worker verifies the downloaded bytes, keeps the executable under its content key, and copies it into the job directory before running it.

Later assignments use a cache reference when possible. A missing or corrupted entry requests a full resend on the same execution token, without a retry charge. Bare PATH commands bypass transfer. An unreadable or absent scheduler path falls back to worker-local execution and fails if unavailable there too.

The default cache is `/tmp/osn_cache_<uid>` with a 512 MiB budget. Set `OSN_CACHE_DIR` and `OSN_CACHE_SIZE_MB` before launching a worker to change these. Simultaneous workers on one machine need separate cache directories. LRU eviction protects newly stored and pinned/in-use entries, so the budget may temporarily be exceeded. Inventory is rescanned after restart. Each executable is capped at 64 MiB.

## 14. Checkpoints and migration

A participating program receives `OSN_CHECKPOINT_DIR`. It should read a `state` file there when starting and publish updated state using a temporary file followed by rename. The worker checks for changes roughly every 500 ms; checkpoint state is capped at 512 KiB.

Use `migrate <job_id>` while the job is RUNNING. The worker sends SIGTERM and allows two seconds before SIGKILL, captures the final available checkpoint and confirms the stop. The scheduler restores state before staging the executable and restarting it. The same restore path is used after preemption or worker failure.

If you're following logs, use another client with the same username to request migration. Programs without checkpoint support restart from the beginning; this is cooperative restart, not a snapshot of arbitrary process memory.

## Communication reference

<details>
<summary>TCP framing, message payloads and UDP discovery</summary>

All integer fields are big-endian. `u8`, `u16`, `u32` and `u64` mean 1, 2, 4 and 8 bytes. Text/raw byte fields have no trailing NUL. A length-prefixed string is `u16 length + bytes`.

Every TCP message has this 16-byte header:

| Offset | Field |
| --- | --- |
| 0 | Magic `0x47505436`, u32 |
| 4 | Version `1`, u16 |
| 6 | Message type, u16 |
| 8 | Payload length, u32; maximum 1 MiB |
| 12 | Request ID, u32 |

Client replies echo the request ID. Unsolicited worker traffic/events can use zero. Frames may arrive partially or together; the transport buffers and decodes complete messages. Wire fields are serialized explicitly rather than sending C structs.

The job request payload contains username string, executable-path string, cores:u32, RAM:u64, GPU:u32, time:u32, priority:u8, group:u32 and preemptible:u8. An optional dependency trailer is count:u16 followed by entries of group-flag:u8 and ID:u32.

| Type | Message | Payload |
| --- | --- | --- |
| 1 | WORKER_REGISTER | cores:u32, RAM:u64, GPU:u32, worker-name string |
| 2 | JOB_SUBMIT | Job request described above |
| 3 | JOB_ASSIGN | job:u32, run:u32, cores:u32, RAM:u64, GPU:u32, time:u32, path string, inline-state-size:u32 and bytes; production sends state separately and this size is zero |
| 4 | JOB_ACCEPTED | job:u32, run:u32; confirms actual exec |
| 5 / 6 | JOB_COMPLETE / JOB_FAILED | job:u32, run:u32, peak-RAM:u64, faults:u64, CPU-ms:u64, reason string |
| 7 | ERROR | Reserved legacy error type; production request errors use SCHED_REPLY |
| 8 | WORKER_READY | assigned worker ID:u32 |
| 9 | WORKER_HEARTBEAT | load:u32 in hundredths of a percent, count:u32, then job:u32, run:u32, RAM:u64, peak:u64, faults:u64, CPU-ms:u64 per active job |
| 10 | JOB_STOP | job:u32, run:u32, intent:u8; 1=cancel, 2=preempt, 3=migrate |
| 11 | JOB_STOPPED | Same payload layout as JOB_FAILED |
| 12 | WORKER_DRAIN | Empty |
| 13 | JOB_CHECKPOINT | job:u32, run:u32, sequence:u64, size:u32, state bytes |
| 14 | WORKER_CACHE | present:u8, content-key bytes |
| 15 | CLIENT_LOGIN | Username bytes |
| 16 | NODES_QUERY | Empty |
| 17 / 18 / 19 | STATUS_QUERY / JOB_CANCEL / JOB_MIGRATE | job ID:u32 |
| 20 | SCHED_REPLY | error:u32, ID:u32, text string |
| 21 | JOB_RESTORE | job:u32, run:u32, lifetime-checkpoint-number:u64, size:u32, state bytes |
| 22 | EXEC_BEGIN | job:u32, run:u32, binary-size:u64, content-key string |
| 23 | EXEC_CHUNK | job:u32, run:u32, offset:u64, at most 64 KiB of bytes |
| 24 | EXEC_END | job:u32, run:u32 |
| 25 / 26 | EXEC_REFERENCE / EXEC_MISS | job:u32, run:u32, content-key bytes |
| 27 | JOB_OUTPUT | job:u32, run:u32, offset:u64, at most 16 KiB of output |
| 28 | LOGS_QUERY | job:u32, follow:u8 |
| 29 | LOGS_UNFOLLOW | job:u32 |
| 30 | LOGS_DATA | job:u32, run:u64, output bytes starting at offset 12 |
| 31 | LOGS_END | job:u32, final-state:u32, footer bytes starting at offset 8 |
| 32 | CRON_SUBMIT | interval:u32 followed by a normal job request |
| 33 | CRONS_QUERY | Empty |
| 34 | CRON_CANCEL | template ID:u32 |
| 35 | CLIENT_EVENT | Plain event text; request ID zero |
| 36 | EXEC_READY | job:u32, run:u32; verified executable is ready for assignment |

SCHED_REPLY error codes come from `enum sched_err` in `include/scheduler.h`: OK=0, BAD_INPUT=1, NO_MEMORY=2, NOT_FOUND=3, BAD_STATE=4, NO_RESOURCE=5, QUEUE_FULL=6, STALE_RUN=7, BUSY=8, ID_LIMIT=9, BUFFER_SMALL=10 and FORBIDDEN=11.

For logs, the first reply includes `bytes=N terminal=T`. The client consumes N snapshot bytes; if terminal, it also waits for LOGS_END. Follow frames retain the original request ID and continue across execution changes. Late frames from an old subscription are ignored after detach. Ctrl+C queues LOGS_UNFOLLOW from the normal event loop.

Dispatch sends JOB_RESTORE first when state exists, then EXEC_REFERENCE or EXEC_BEGIN/CHUNK/END. EXEC_READY gates JOB_ASSIGN. EXEC_MISS removes stale inventory and allows one full resend on the same job/run token. JOB_ACCEPTED confirms exec separately.

UDP discovery uses a fixed 16-byte packet: magic `0x4f53444e`:u32, version `1`:u8, kind:u8, TCP-port:u16, nonce:u64. Kind 1 is a request with port zero; kind 2 is a response with the scheduler's port and the matching nonce. The response's source IP supplies the scheduler address. A new random nonce is used for each attempt.

The shared declarations in `include/protocol.h`, `include/discovery.h` and `include/model.h` define the message and state values.

</details>

## Repository contents and final checks

```text
Makefile
README.md
include/       shared models, protocol and interfaces
src/common/    framing, transport, discovery, logging and SHA-256
src/scheduler/ scheduling, registries, services and dispatch
src/worker/    execution, limits, telemetry, cache and checkpoints
src/client/    interactive commands, events and output following
```

Copy `src/`, `include/`, `Makefile` and `README.md` together into the final repository. Rebuild with `make all`, and remove generated executables/object files with `make clean`.

The repository is a source-only package. It does not require Python, Docker or the development test harness to build or run. The standalone handoff documents have been consolidated here. Build outputs, test artifacts, editor settings, screenshots and local planning notes are not part of the submission.

Linux/WSL and isolated Linux-container checks are recorded outside the repository. A native Mac run and a physical two-machine personal-hotspot run still need to be completed by the team. Check the course portal for the submission destination, any required archive/report format, AI-use declaration policy and cutoff time; the supplied question screenshots do not define those administrative details.

Jobs, templates, retained logs and checkpoints are kept in scheduler memory and do not survive its restart. Worker executable caches remain while their directory exists. Username login has no password or TLS; use a trusted course/lab network.
