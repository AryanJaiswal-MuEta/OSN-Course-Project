# Scheduler logs and cron services — 29 November 2026

Implemented scheduler-side only. Member 3 should update src/client/main.c using the messages below. Existing framing (16-byte header, big-endian fields) and message numbers 1–27 are unchanged. The old client still needs receive/render/unsubscribe and cron command changes; a successful scheduler test is not proof those CLI commands are already integrated.

## Client wire contract

| Type | Name | Payload |
|---|---|---|
| 28 | LOGS_QUERY | job_id:u32, follow:u8 (0 snapshot, 1 follow) |
| 29 | LOGS_UNFOLLOW | job_id:u32 |
| 30 | LOGS_DATA | job_id:u32, run_id:u64, raw output bytes (0–16384 per frame) |
| 31 | LOGS_END | job_id:u32, terminal_job_state:u32, raw footer text |
| 32 | CRON_SUBMIT | every_seconds:u32, followed by the normal JOB_SUBMIT payload |
| 33 | CRONS_QUERY | empty |
| 34 | CRON_CANCEL | cron_id:u32 |

Every response uses the request ID of its originating request. Live LOGS_DATA and LOGS_END keep the original follow request ID. Worker JOB_OUTPUT (27) remains job:u32, run:u32, offset:u64, bytes; do not decode client LOGS_DATA using the worker layout.

### Logs commands

`logs <id>` sends type 28 with follow=0. `logs <id> -f` sends follow=1. Scheduler checks the logged-in owner. Rejected requests return SCHED_REPLY (20) with a nonzero sched_err; keep/reset the prompt and follow_mode after errors.

Successful requests first receive SCHED_REPLY with err=0, id=job ID and text `Logs snapshot bytes=N terminal=T` or `Following logs bytes=N terminal=T`. Then LOGS_DATA frames contain the retained tail, oldest byte first, at most 64 KiB total. Count N bytes across these initial frames to detect snapshot completion while a job is active. Zero bytes means no initial data frames. A terminal job also sends LOGS_END immediately; an active snapshot does not create a subscription or wait for a footer.

For follow=1, future worker output is forwarded after the initial snapshot without duplicates. Multiple same-owner connections can follow independently. One subscription per connection; a new logs request replaces the old subscription after validation. Rejected requests do not silently replace an existing subscription. Job retry/migration keeps following the same job ID; run_id may change. The retained tail can span attempts, so do not interpret it as a single-run offset range.

LOGS_DATA bytes are binary-safe: use fwrite(payload+12,1,payload_len-12,stdout), not `%s`. Validate lengths before reading any fields. LOGS_END footer is `-- Job <id> finished --` (without NUL or newline); display it with a newline, clear follow_mode, and restore the prompt. COMPLETED, FAILED, CANCELLED and FAILED_PERMANENT end a follow; transient LOST/requeue/migration do not. Cancellation of a queued/waiting job and dependency cascades also trigger completion checks.

Ctrl+C while following must queue LOGS_UNFOLLOW (29), clear local follow mode and continue the client. Its success reply is `Unfollowed`. Bytes already queued before unfollow may still arrive; use request IDs to discard old stream frames locally. A disconnected follower loses its subscription. Slow follower queues remain bounded by shared transport; a follower exceeding that bound is disconnected without stopping job execution or other clients.

Compatibility: the scheduler also accepts the old client's type 27 with exactly five bytes as a logs request. Responses are still LOGS_DATA/LOGS_END, not worker JOB_OUTPUT. The old receive handler will not render them until updated. This alias is not permission for client sockets to submit worker output.

### Cron commands

For `submit ... -every S`, validate a strictly positive u32 number and send CRON_SUBMIT (32), prefixing S to the ordinary submit payload. Keep user/path/resources/time/prio/group/preemptible as normal. Do not combine -every and -depends-on. A nonzero dependency trailer is rejected by the scheduler as well; an empty count=0 trailer is equivalent to no dependencies.

Success uses SCHED_REPLY: id is the **cron template ID**, not a job ID. Text is `Cron C created; first Job J; every S seconds`. Display this as a cron result, not `[Job ID: C]`. Separate template IDs start at 1 and ordinary job IDs retain their own sequence. The first copy is injected immediately during acceptance; no wait for the next tick.

`crons` sends CRONS_QUERY (33). Reply text lists the logged-in user's active templates, one per line: id, every, runs, user, command and inherited resource/policy flags. Empty result is `No active crons`. The response is capped at 30,000 text bytes; oversized lists return S_BUFFER_SMALL rather than a partial/incorrect list. Only active templates are listed; cancelled records stay available for clear duplicate-cancel errors.

`cancel-cron C` sends CRON_CANCEL (34) with C:u32. Success stops future injections only, preserving queued/running/completed copies. Unknown ID gives S_NOT_FOUND (3), `Unknown cron`; already cancelled gives S_BAD_STATE (4), `Cron already cancelled`; another owner's template gives S_FORBIDDEN (11).

Copies use the normal admission/service path. They may overlap running earlier copies. Scheduler ticks once per second, admitting at most one due copy per template per pass and 64 total. The scan rotates to avoid starving later templates. If the pending queue is full, the due time is preserved and a delay is logged once until a successful injection. Delayed occurrences catch up gradually on later ticks, not in an unbounded loop; they are not silently dropped. A new cron whose first copy cannot be admitted is rejected atomically and consumes no cron ID. Template records are capped at 1024 per scheduler lifetime, including cancelled records; state is in memory, not persisted across scheduler restarts.

Each admitted occurrence emits the shared scheduler log `Cron C injected Job J (run #N)`. This is currently a scheduler terminal log; it is not a new asynchronous client-event frame. General owner-event delivery remains separate work. Copy requirements preserve the user, -preemptible, -group, -gpu and -prio fields. Runtime, admission, quotas, dependencies and resources are owned by the same core as ordinary jobs.

## C APIs and validation

`include/scheduler_cron.h` exposes sched_crons_init/free, sched_cron_add, sched_crons_tick and owner-checked sched_cron_cancel. The production server owns the template list and releases it on shutdown. `client_services.c` implements client output/list/cancel handlers; network.c feeds live worker output and checks terminal transitions. No hashes were added; executable transfer and SHA identity are outside this patch.

Checks: `make all test test-worker`; new test_cron covers overlap, inherited flags, ID/owner/error behavior, full-queue deferral and rotating-budget fairness. test_client_services.py covers snapshots/live chunks/64 KiB retention, binary output, multiple owner sessions, unsubscribe, unauthorized access, queued cancellation footers, cron wire handlers, and real worker recurring execution/live output. Existing regression tests remain enabled; shared test casts overwritten by the last sync were restored.

Verified on WSL Linux: 1,120 cron checks, protocol/real-worker service tests, an 8 MiB stream to a non-reading follower without blocking completion/status, and focused AddressSanitizer/UndefinedBehaviorSanitizer runs. macOS and separate-machine validation still require the team's machines.
