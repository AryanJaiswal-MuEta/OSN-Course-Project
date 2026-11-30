# OSN Distributed Compute Cluster

This project lets you submit a program and run it on another machine. The scheduler finds a worker with enough resources, sends the executable when needed, and keeps track of its progress. You can check the status, read live output, cancel a job, or move checkpointed work to another worker.

There are three programs:

| Program | What it does |
| --- | --- |
| `scheduler` | Keeps the job queue, chooses workers and tracks jobs. |
| `worker` | Runs the assigned programs and sends back output, progress and results. |
| `client` | Gives you the `client>` prompt for submitting and managing jobs. |

Everything is written in C, using TCP for communication and UDP broadcast to find the scheduler.

## Getting started

You'll need a C11 compiler and Make. Use Linux or WSL Ubuntu; the code also includes macOS support, but a native Mac run is still pending. If you're on Windows, run the programs through WSL.

From the project directory, build all three programs:

```sh
make all
```

The executables will be in `build/`. Keep the scheduler, worker and client on the same project revision so their protocols match.

### Try it on one machine first

Open three terminals in the project directory.

**Terminal 1 - start the scheduler:**

```sh
./build/scheduler 8080 PRIORITY
```

**Terminal 2 - start a worker:**

```sh
sudo ./build/worker -cores 2 -ram 1024
```

Here, the worker offers 2 cores and 1024 MB of RAM. It reduces those values if they exceed the machine's detected capacity. Using `sudo` allows it to run jobs as `nobody`; without sudo, it prints a warning and runs them as your current user.

**Terminal 3 - open the client:**

```sh
./build/client -user aryan
```

You should see `client>`. Try:

```text
nodes
submit ls -cores 1 -ram 64 -time 5 -prio 2
```

The submission returns a job ID. Use that ID in the next commands; for example, if it returns `1`:

```text
status 1
logs 1
```

You can type `help` at any time to see the available commands.

### Run it across two laptops

Build the project on both laptops and connect them to the same LAN or hotspot. Run the scheduler and client on laptop A, and the worker on laptop B, using the commands above. You can also keep a worker running on A.

By default, the worker and client look for the scheduler on UDP port `9999`. Allow that discovery port and the scheduler's TCP port (`8080` in these examples) through your firewall. Some hotspots block communication between connected devices, so check that setting if discovery fails.

You can supply laptop A's IPv4 address as a fallback:

```sh
sudo ./build/worker 192.168.1.10 8080 -cores 2 -ram 1024
./build/client 192.168.1.10 8080 -user aryan
```

Replace `192.168.1.10` with A's actual address. Discovery still runs first: three attempts, each waiting up to two seconds, before using the fallback. If discovery fails at startup and no fallback is available, the program reports an error and exits.

To run separate clusters on the same network, choose a different discovery port and pass `-discovery-port <port>` to all three programs. The scheduler also accepts `FIFO` in place of `PRIORITY`.

## Using the client

### Submit a job

A submission needs an executable path, resource limits and a priority:

```text
submit /absolute/path/to/program -cores 1 -ram 128 -time 10 -prio 2
```

| Flag | Meaning |
| --- | --- |
| `-cores <n>` | Required. Number of cores to reserve. |
| `-ram <MB>` | Required. Memory limit in MB. |
| `-time <sec>` | Required. Time limit in seconds. |
| `-prio <1-3>` | Required. Priority: 1 is highest, 3 is lowest. |
| `-gpu <n>` | Optional. GPU slots to reserve; defaults to 0. |
| `-group <id>` | Optional. Put the job in a numbered group. |
| `-preemptible` | Optional. Allow the scheduler to stop and requeue it for higher-priority work. |
| `-depends-on <ids>` | Optional. Wait for existing jobs or groups, such as `1,g7`. |
| `-every <sec>` | Optional. Create a recurring job. Cannot be combined with dependencies. |

Use positive values for cores, RAM, time, group IDs and intervals. GPU slots may be zero. Put paths containing spaces in quotes. A job runs one executable; the client currently doesn't pass extra arguments or shell expressions to it.

The scheduler must be able to read the file you submit. The client sends its path, not the file itself. Commands such as `ls` and `true` are looked up on the worker. For transferred programs, build a binary that matches the worker's OS and CPU architecture.

### Check progress and manage jobs

| Command | What you get |
| --- | --- |
| `nodes` | Connected workers, available resources, active jobs and load. |
| `status <id>` | Job state, owner, worker, resource usage, checkpoint details and any failure reason. |
| `logs <id>` | The latest output collected so far. |
| `logs <id> -f` | Existing output followed by live output until the job finishes. |
| `cancel <id>` | Cancel a waiting, queued or running job. |
| `migrate <id>` | Stop a running job and restart it using its latest checkpoint. |
| `crons` | Your active recurring-job templates. |
| `cancel-cron <id>` | Stop future runs of a recurring template. |
| `help` | Show command syntax. |
| `quit` or `exit` | Close the client. |

While following logs, **Ctrl+C stops following and brings back the prompt**. At the normal prompt, Ctrl+C exits the client. Job output includes both stdout and stderr, with the latest 64 KiB retained by the scheduler.

You'll also see `[Event]` messages as jobs change state, even while you're idle. Jobs belong to the username used at login, so open another client with the same username to manage the same jobs. Usernames can contain 1-31 letters, digits, dots, underscores or hyphens. Leave out `-user` if you'd prefer to enter it at a prompt.

### Dependencies and recurring jobs

To wait for job `1` and the current jobs in group `7`:

```text
submit /absolute/path/to/next -cores 1 -ram 128 -time 10 -prio 2 -depends-on 1,g7
```

Group membership is captured when you submit the dependent job. Later additions to that group won't change its dependencies. If a prerequisite fails or is cancelled, its dependent jobs are cancelled too.

To run a program every 10 seconds:

```text
submit /absolute/path/to/report -cores 1 -ram 128 -time 5 -prio 2 -every 10
crons
```

The first copy is created immediately. Later copies can start even if an earlier copy is still running. Recurring templates have their own IDs, separate from job IDs. `cancel-cron` stops future copies; it leaves already-created jobs alone.

### Checkpoint migration

For a program to resume after migration, it needs to save its progress. Read and write a file named `state` inside `OSN_CHECKPOINT_DIR`, using a temporary file followed by rename when publishing an update. The worker checks for changes roughly every 500 ms. Checkpoint files can be up to 512 KiB.

Submit your checkpoint-capable executable, then use `migrate <job_id>` while it is running. If you're following its logs, open another client with the same username to send the migration command. The worker allows two seconds for the program to stop after SIGTERM before using SIGKILL. The saved state is restored before the program starts on its destination worker.

Programs without checkpoint support restart from the beginning. Migration prefers another suitable worker, but can restart on the source worker if no other one qualifies.

## What happens behind the scenes

- **Scheduling:** FIFO follows submission order and waits if the first job cannot fit. PRIORITY can try another fitting job, and queued jobs improve in priority every 10 seconds. Worker selection prefers idle workers, cached executables, lower load and fewer running jobs.
- **Sharing resources:** Fair-share scheduling gives other queued users a turn when one user is using more than half the cluster's total cores for running jobs. Priority-1 jobs can preempt eligible jobs marked `-preemptible`.
- **Worker failures:** Heartbeats arrive every two seconds. A missing worker is first marked SUSPECTED, then DEAD after about six seconds. Affected work is requeued, up to three total worker-loss attempts. Migration and preemption don't use this retry budget.
- **Execution:** Each job gets `/tmp/osn_job_<id>`, CPU/memory/process limits and a wall-clock timeout. Output is forwarded before the final result and cleanup. Cores and GPU slots are accounting values; reserving them doesn't automatically parallelize a program or configure a GPU runtime.
- **Caching:** Readable local executables are identified with SHA-256, transferred when needed, and reused from the worker cache. Missing or damaged cached files are sent again. Executables can be up to 64 MiB; the cache defaults to 512 MiB at `/tmp/osn_cache_<uid>`.

Set `OSN_CACHE_DIR` and `OSN_CACHE_SIZE_MB` before starting a worker to change its cache location or budget. Give workers running on the same machine separate cache directories. Files in use are protected from eviction, so the cache can temporarily exceed its budget.

To shut down a worker gently, type `drain` in its terminal or press Ctrl+C. It stops taking new jobs, finishes current work and exits. SIGTERM is the immediate abort option.

If the connection drops, the client rediscovers the scheduler and logs in again. It doesn't replay unanswered commands, since a submission may already have been accepted. Check the existing job's status before submitting it again. Workers stop and reap old local jobs before reconnecting.

## Rebuild and clean up

To rebuild after changing the code:

```sh
make all
```

To remove generated binaries and object files:

```sh
make clean
```

The scheduler, worker and client build from the source files in this repository. Native macOS and a real two-laptop/hotspot run still need to be checked separately.

## Finding your way around the repo

| Location | Contents |
| --- | --- |
| `src/scheduler/` | Scheduling, job tracking and client/worker coordination. |
| `src/worker/` | Process execution, limits, output, checkpoints and cache. |
| `src/client/` | Interactive commands, events and log following. |
| `src/common/` and `include/` | Shared communication code, models and interfaces. |
| `docs/` | Protocol and client message documentation. |

For the final repository, keep **all of `src/`, `include/`, the Makefile and this README together**, along with the documentation in `docs/`. Generated binaries in `build/`, screenshots and local planning notes don't need to be submitted.

A few practical limits: scheduler jobs, recurring templates, logs and checkpoints are held in memory and are lost on scheduler restart. Worker executable caches remain while their cache directory exists. Login uses a username without a password, so this setup is intended for a trusted course/lab network.

For message formats, see the [protocol guide](docs/protocol.md) and [logs and cron contract](docs/logs-cron-client-contract.md).
