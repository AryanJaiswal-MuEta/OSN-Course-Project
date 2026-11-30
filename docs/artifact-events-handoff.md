# Executable transfer and owner events — 30 November 2026

Both remaining scheduler services are implemented. This branch includes Member 3's latest client from main c95f917 and the simplified logs/cron guide. Build scheduler, worker and client together: the worker now explicitly acknowledges staged executable readiness and the client handles a dedicated event type.

```sh
make all
make test-artifacts-events
make test test-worker
```

## Executable preparation and dispatch

Readable scheduler-local paths containing `/` are snapshotted and hashed with SHA-256 on one background preparation thread. Bare PATH names such as `ls` or `true` bypass transfer. A path that cannot be opened because it is absent/inaccessible falls back to worker-local path execution as allowed by the brief; it can still fail on the worker if absent there. Invalid file types, changing sources, oversized files and preparation errors fail the job explicitly and propagate dependency failure without a worker reservation or retry charge.

The implementation uses a small self-contained SHA-256 module from the operations/padding specified by [NIST FIPS 180-4](https://csrc.nist.gov/pubs/fips/180-4/upd1/final). Known vectors, padding boundaries, million-byte input and random binary files are checked against Python hashlib. Content hashing is the explicitly authorized exception to the earlier no-hash instruction; registries and inventory remain linked lists, with no hash tables.

The scheduler keeps an unlinked private file descriptor for each prepared job's snapshot. Digest and transfer bytes refer to that same snapshot, so editing/deleting the original after preparation does not change a retry/migration's binary. Each new submission/cron copy gets its own preparation, so a changed file at the same path gets a new digest. Snapshots are released after terminal states and on shutdown. Executables are capped at 64 MiB, matching the existing worker limit; snapshots use temporary disk storage and are not persisted after scheduler restart. Large source reads/hashing happen off the poll thread; output transfer queues only one bounded 64 KiB chunk per worker readiness pass.

Preparation is a temporary scheduling barrier, not a fake public job state. FIFO retains head blocking during preparation; PRIORITY may select other ready jobs. Hash identity is set before placement, enabling existing idle/cache/load/job-count ranking. Resources are reserved before staging, remain reserved until confirmed exec/stop/session loss, and are never charged twice. The snapshot thread publishes only preparation results; all domain state/accounting remains on the scheduler event-loop thread.

Dispatch order:

1. JOB_RESTORE if a checkpoint exists; even an empty published state is restored.
2. On a known cache hit, EXEC_REFERENCE. Otherwise EXEC_BEGIN, ordered EXEC_CHUNK frames, then EXEC_END.
3. Wait for worker EXEC_READY before sending JOB_ASSIGN.
4. Worker confirms actual exec using JOB_ACCEPTED; only then does the job become RUNNING.

On EXEC_MISS, stale inventory is removed and the same snapshot is fully retransferred on the **same job/run token**. This does not consume a failure attempt. One retransfer is allowed per staging attempt; malformed or repeated miss messages are rejected. Unacknowledged staging uses the existing dispatch timeout/session-fencing policy. Cancel during staging sends JOB_STOP; resources are released only after the worker confirms no execution or the old session is fenced.

The scheduler uses 64 lowercase SHA hex characters as the content identity/filename. Worker download completion hashes the received bytes before publishing the cache entry. Cache references revalidate their bytes as well, so missing or same-size damaged files become misses. Transferred bytes are copied into each job's own directory; cache entries remain pinned according to existing worker rules. Older non-digest opaque identities used by fixtures remain accepted for compatibility, but the production scheduler always supplies SHA identities for transferred files. No authentication or hostile-peer security guarantee is implied by content hashing.

Worker download hashing is incremental with received chunks; completion finalizes the digest instead of rereading a large download twice. Reference validation reads the local cached file and remains bounded by the 64 MiB executable limit.

## Protocol additions

All existing message numbers/layouts are retained. Fields below use the current big-endian framing.

| Type | Name | Direction / payload |
|---|---|---|
| 35 | CLIENT_EVENT | Scheduler → logged-in client; UTF-8/plain text bytes only, no NUL, request_id=0 |
| 36 | EXEC_READY | Worker → scheduler; job_id:u32 + run_id:u32 (8 bytes) |

Worker sends EXEC_READY after a verified EXEC_END or successful EXEC_REFERENCE pin. On a cache miss it sends EXEC_MISS instead. Scheduler must not send JOB_ASSIGN before this acknowledgement; this closes the race where assignment could arrive before the miss/retransfer response. Existing begin/chunk/end/reference/miss layouts are unchanged. Deploy the updated worker and scheduler together.

## Async events and the client

The existing core log callback now also records state messages for deferred socket delivery; core callbacks do not mutate state recursively or send synchronously to sockets. Request replies are queued before events generated by that command. On the next scheduling pass, bounded nonblocking transport queues deliver CLIENT_EVENT to every connected session whose username matches the job owner. Other users never receive that job's transition/diagnosis. Disconnected users receive no replay; use status after reconnect.

Events cover submission and job state transitions including RUNNING, COMPLETED, FAILED, CANCELLED, WAITING → QUEUED, LOST/requeue and permanent failure. Detailed checkpoint/quota/debug logs remain scheduler-only to avoid flooding the client. Worker registration and availability transitions (including SUSPECTED, recovery and DEAD) go to all logged-in clients, consistent with the public nodes command. This routing rule is explicit; worker availability is not private owner-job data.

The current client handles CLIENT_EVENT with its existing `[Event]` rendering and restores the prompt when not following logs. Worker JOB_COMPLETE/JOB_FAILED retain their binary result payloads; they are not repurposed for text events. Slow client queues are bounded: an overflow disconnects that client without blocking worker execution or other clients. Logs/follow subscription and footer behavior is unchanged. Member 3 only needs this client's added CLIENT_EVENT case if integrating into another client revision.

## Verification and final integration

New production-scheduler tests cover full transfer, cache reference, deliberate miss/retransfer, one-byte source changes, checkpoint-before-cache migration and reuse after the original source disappears. Actual worker tests check SHA-verified bytes, same-size cache damage repair, output and actual idle CLI event display. Owner tests check multiple sessions, no cross-user job event leaks, dependency release and idle worker suspicion/death. An 8 MiB transfer continues servicing status queries and heartbeats. Oversized-file errors and cancellation during staging preserve accounting and dependency behavior.

`make test` includes these new checks alongside the scheduler, shared protocol and cron/log tests. `make test-worker` retains worker limits/cache/checkpoint/drain/reconnect tests. Focused cache tests reject first-download digest mismatches and damaged same-size references. Normal/root Linux and AddressSanitizer/UndefinedBehaviorSanitizer checks are run for this slice; source support for macOS is retained, but a Mac run and real separate-machine/hotspot validation remain release gates. This patch does not claim those unperformed platform checks are complete.

Verified on WSL Ubuntu: `make test test-worker`, root runs of test_artifacts_events.py, and focused instrumented scheduler/worker/cache binaries. Cache regressions now have 62 checks. The final 8 MiB transfer probe measured roughly 1–4 ms for concurrent query replies on this machine; this is a local observation, not a performance guarantee. Scheduler startup now binds UDP discovery before exposing its listening TCP port, closing a startup race caught by the full suite.

Files in the final team repository must include the shared SHA header/source, protocol additions, worker readiness/verification changes, scheduler artifacts/events files, model/scheduler gating changes, client event case, Makefile and tests. Copying only network.c would omit required compilation and protocol dependencies.
