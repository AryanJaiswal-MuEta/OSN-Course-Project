# Release validation - 30 November 2026

Validated on this Windows laptop using Ubuntu WSL and Docker Desktop's Linux engine (Docker 29.8.1, Compose 5.5.1, Ubuntu 24.04 images, x86_64). This is a bounded regression/load/fault run, not a claim of every possible execution path or unlimited load capacity.

## Results

| Check | Observed result |
|---|---|
| `make test test-worker test-worker-discovery test-cli stress-cli` in a clean Docker container | Passed; stress report 26 passed, 0 failed |
| Protocol framing/validation | 1,039,833 assertions; randomized messages, malformed/truncated/boundary cases |
| 64 actual CLI processes, four workers, 256 jobs | All completed; unique job IDs; 19.72 s in this Docker run |
| Four concurrent 8 MiB output programs | 32 MiB total output; all completed and reservations returned to zero; scheduler RSS 3,840 KiB at the sampled point |
| Queue pressure | 1,100 submissions: 1,024 admitted, 76 rejected with QUEUE_FULL |
| Non-reading peer | 10,000 queries; other node queries remained responsive, worst sampled response 17.47 ms |
| Malformed peers | 40 bad connections; scheduler remained responsive |
| Worker loss with eight active jobs | Work recovered; two affected jobs retried; surviving capacity continued processing |
| Two isolated Docker hosts, 32 actual CLI processes, 256 jobs | All completed; 45.34 s in the final normal run |
| Remote heartbeat loss | Pause laptop B, detect death/requeue, unpause, rediscover and resume checkpoint; one failure charged |
| Remote graceful drain | Stop B using SIGINT during active work; job completed with zero failure charge |
| Maximum executable | Exact 64 MiB program transferred to B in 3.96 s end-to-end, then cached redispatch in 3.28 s; worst sampled status reply 12.96 ms |
| AddressSanitizer + UndefinedBehaviorSanitizer | Core, worker and CLI checks passed with instrumented supervisors; no ASan/UBSan diagnostics |

Times and RSS are local observations under concurrent test activity, not throughput/latency guarantees. Stress output tests retain only the scheduler's 64 KiB tail; the 32 MiB figure is generated/forwarded output, not retained memory.

## CLI coverage

Actual `build/client` processes exercise `submit`, `nodes`, `status`, `logs`, `logs -f`, `cancel`, `migrate`, `crons`, `cancel-cron`, `help`, `quit` and `exit`. Checks include required and optional submission flags, dependency IDs/group snapshots, recurring copies, owner access, active/completed logs, terminal footer, Ctrl+C detach, rejected follow recovery, quoted paths, invalid/overflowing/missing/duplicate flags, unknown commands, long input, batched stdin and EOF. Interactive login retries invalid and overlong usernames. Idle state events arrive without status polling.

A fake scheduler closes the connection after receiving a submission without replying. The real client must rediscover and log in again; its next command is `nodes`, and the original submission is not replayed. A malformed reply with an invalid embedded text length is rejected without a sanitizer read violation.

## Feature coverage

Core and wire tests exercise strict FIFO, priority skipping/aging, resource reservation/start acknowledgement, load/cache placement, conditional fair share, priority-1 preemption/holds, queued and running cancellation, dependency failure cascades, group snapshots, heartbeat suspicion/death/recovery, stale worker/run fencing, three-attempt exhaustion, migration stop deadlines, checkpoint ordering, and cron admission/cancellation/full-queue handling.

Real worker tests cover fork/exec success/failure, nonzero exits, signals, sleeping/CPU timeouts, memory/process limits, root privilege drop, stdout/stderr capture, cleanup/reaping, output backpressure, drain and reconnect. Cache tests cover SHA validation, exact-size verification, same-size corruption repair, miss/retransfer, one-byte content changes, LRU, pins, eviction and persistent inventory. Scheduler preparation rejects oversized/invalid files, propagates errors, and supports cancellation during staging.

The two-host setup has no shared executable, job or cache directory. Laptop A runs scheduler/client plus a one-core worker; B has a two-core worker. An executable created only in A is submitted with a two-core request, forcing its transfer and execution on B. Checkpointed migration crosses worker/container boundaries. The full single-container suite separately exercises several workers and slow/malformed protocol peers.

## Fixes made during validation

- Reworked the client parser to require flags, validate complete numeric strings and bounds, reject duplicate/unknown options, and support quoted paths.
- Replaced mixed `poll`/buffered-stdin handling with ordered byte input so batched commands work and EOF exits without spinning.
- Validate scheduler reply lengths and log stream request/job identities. Wait for snapshot bytes/footer, recover from follow errors and detach through the normal event loop.
- Use the existing discovery helper for three two-second discovery attempts before an explicit fallback, and reconnect/re-login without replaying commands. Requests have a bounded reply timeout.
- Include owner identity in status output.
- Exit with a clear startup error when the worker exhausts discovery without any fallback; preserve rediscovery retries after an earlier connection.
- Increase output polling from one 16 KiB chunk per 100 ms to a bounded 256 KiB per job per pass. This removes the roughly 50-second drain delay for an already-exited 8 MiB output job while retaining callback backpressure and fairness.
- Add reproducible Docker topology, actual CLI command/load regressions, remote fault injection, maximum-artifact checks and Linux line-ending rules for shell scripts.

Initial failures were corrected and rerun. In particular, dependent cancellation is expected to produce CANCELLED, checkpoint arrival may precede output delivery, and graceful worker shutdown uses SIGINT rather than SIGTERM. Separate local scheduler tests should run sequentially because job IDs share `/tmp/osn_job_<id>` within one namespace.

## Reproduce

```sh
docker compose up -d --build
docker run --rm --init osn-validation:local make test test-worker test-worker-discovery test-cli stress-cli
docker compose exec -T laptop-a python3 tests/test_client_cli.py --external
docker compose exec -T laptop-a python3 tests/docker/test_large_artifact.py
python3 tests/test_docker_faults.py
docker compose down
```

For sanitizer checks, open a shell in a disposable image, then run:

```sh
make clean
make CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -Werror -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie' \
     LDFLAGS='-fsanitize=address,undefined -no-pie' test test-worker test-cli
```

Workload fixtures intentionally compile without instrumentation so their requested address-space limits remain meaningful; scheduler/worker/client and test supervisors are instrumented. `-fno-pie`/`-no-pie` here are Linux sanitizer-run flags, not production build requirements.

## Validation boundary

One WSL minimum-wait timing assertion for discovery fallback failed transiently; the identical rerun passed without a code change. Its cause was not isolated. Final Docker discovery checks are recorded separately.

No physical second laptop, Wi-Fi hotspot, AP isolation or native macOS was available in this run. Docker checks TCP/UDP between isolated containers on one host, not real radio/network hardware or Mac behavior. There is no multi-hour soak or adversarial security certification. Scheduler restart intentionally loses in-memory jobs, cron templates, logs and checkpoints. An executable must match the worker OS/architecture; content transfer does not provide cross-compilation.

The README contains startup, every command, limits and submission contents. The machine-readable report keeps measured stress/fault/boundary results; raw local logs are under ignored `build/`.
