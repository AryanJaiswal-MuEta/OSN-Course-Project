# Member 3: connecting the client to logs and cron

Scheduler handlers are ready. Update `src/client/main.c` using the messages below. Keep the existing TCP framing and request IDs. All integers are big-endian: u8 = 1 byte, u32 = 4 bytes, u64 = 8 bytes. Output/text has no trailing NUL.

## Messages to send

| Client action | Message type | Payload |
|---|---|---|
| `logs 5` | LOGS_QUERY (28) | job ID u32, follow u8=0 |
| `logs 5 -f` | LOGS_QUERY (28) | job ID u32, follow u8=1 |
| Ctrl+C while following | LOGS_UNFOLLOW (29) | followed job ID u32 |
| `submit ... -every 10` | CRON_SUBMIT (32) | interval u32=10, then your normal JOB_SUBMIT payload |
| `crons` | CRONS_QUERY (33) | empty |
| `cancel-cron 2` | CRON_CANCEL (34) | cron ID u32=2 |

Example payload for `logs 5 -f`:

```c
unsigned char buf[5];
put32(buf,5);
buf[4]=1;
// Queue LOGS_QUERY with buf and sizeof(buf).
```

## Replies to handle

**SCHED_REPLY (20):** your existing format: error u32, ID u32, text length u16, text bytes. Validate that the text length equals `payload_len-10`. On error, print it and restore the prompt. A rejected follow request must not leave follow mode enabled.

**LOGS_DATA (30):** job ID u32 + run ID u64 + raw output. Output begins at byte **12**:

```c
if(msg->payload_len<12) return -1;
fwrite(msg->payload+12,1,msg->payload_len-12,stdout);
fflush(stdout);
```

**LOGS_END (31):** job ID u32 + final state u32 + footer text. Validate at least 8 bytes, then print text from byte **8** with a newline. Clear follow mode and show `client> `. Footer example: `-- Job 5 finished --`.

Use these new handlers, not the old worker JOB_OUTPUT decoder.

## Logs flow

1. Send the query. Enable follow mode only after the success reply.
2. Reply text includes `bytes=N terminal=T`. The scheduler sends N initial output bytes in LOGS_DATA chunks, up to the latest 64 KiB. N=0 means no initial chunks.
3. For normal `logs`, show the prompt after N bytes. If T=1, wait for LOGS_END instead; it follows the snapshot.
4. For `logs -f`, continue displaying LOGS_DATA until LOGS_END or Ctrl+C.
5. Ctrl+C sends LOGS_UNFOLLOW and returns to the prompt without exiting. Do socket work in the main loop, not inside the signal handler.

Live frames keep the original follow request ID. Ignore late frames belonging to an old request after detaching. One connection follows one job at a time. Keep following the job ID across retries/migration even if its run ID changes. Ownership checks happen on the scheduler.

## Cron flow

- Validate `-every` as a positive u32 number of seconds. Reject combining it with `-depends-on`.
- Keep the normal submit payload and all flags, including group, GPU, priority and preemptible. Prefix it with the 4-byte interval, then send CRON_SUBMIT instead of JOB_SUBMIT.
- Success returns a **cron ID**, not a job ID. Print reply text such as `Cron 1 created; first Job 7; every 10 seconds` without adding a Job ID label.
- The first copy is admitted immediately. Later copies are admitted every interval even if older copies are running.
- `crons` returns active templates as reply text: ID, interval, runs, user, command and flags. Print that text.
- `cancel-cron` stops future copies only. Existing jobs stay unchanged. Unknown/already-cancelled IDs give clear errors.
- A full queue rejects a new cron. Existing crons retain delayed occurrences and catch up gradually when space returns. Templates reset on scheduler restart.

## Quick checks after wiring

```text
submit <program> -cores 1 -ram 64 -time 30 -prio 2
logs <job_id>
logs <job_id> -f
# Ctrl+C should detach and keep the client open.
submit <program> -cores 1 -ram 64 -time 30 -prio 2 -every 2
crons
cancel-cron <cron_id>
```

Run `make all test test-worker` too. Scheduler-side tests pass on Linux, including root and sanitizer checks. Please test the client on your Mac after wiring it.

This update covers logs/follow and cron. General async Event updates and executable-transfer/content-verification coordination are separate work.
