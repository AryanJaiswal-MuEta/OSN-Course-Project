"""Bounded Linux CLI/cluster stress audit; never edits production code."""
import concurrent.futures
import contextlib
import json
import os
import pathlib
import re
import shutil
import select
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import traceback

import test_scheduler_network as wire

ROOT = pathlib.Path(__file__).resolve().parents[1]
OUT = ROOT / "build" / ("cli-stress-root" if os.geteuid()==0 else "cli-stress")
OUT.mkdir(parents=True,exist_ok=True)
RESULTS = []
LOCK = threading.Lock()


def record(name, ok, **data):
    with LOCK:
        RESULTS.append(dict(name=name, passed=bool(ok), **data))
        print(("PASS " if ok else "FAIL ")+name+" "+json.dumps(data), flush=True)


class CLI:
    def __init__(self, port, user, udp=9999):
        self.cv = threading.Condition()
        self.text = ""
        self.proc = subprocess.Popen([str(ROOT/"build/client"), "127.0.0.1", str(port), "-discovery-port", str(udp), "-user", user],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, bufsize=0)
        self.udp = udp
        self.user = user
        self.thread = threading.Thread(target=self.read, daemon=True)
        self.thread.start()
        self.wait(0, lambda s: "OK\n" in s and "client> " in s, 10)

    def read(self):
        while True:
            buf = os.read(self.proc.stdout.fileno(), 65536)
            if not buf:
                break
            with self.cv:
                self.text += buf.decode(errors="replace")
                self.cv.notify_all()
        with self.cv:
            self.cv.notify_all()

    def wait(self, start, predicate, timeout):
        end = time.monotonic()+timeout
        with self.cv:
            while True:
                text = self.text[start:]
                if predicate(text):
                    return text
                if self.proc.poll() is not None or time.monotonic() >= end:
                    raise TimeoutError(text)
                self.cv.wait(min(.1, end-time.monotonic()))

    def command(self, text, predicate=None, timeout=4):
        if predicate is None:
            predicate = lambda s: "client> " in s and any(line.strip() and not line.strip().startswith("[Event]") for line in s.replace("client> ", "").splitlines())
        with self.cv:
            start = len(self.text)
        self.proc.stdin.write((text+"\n").encode())
        self.proc.stdin.flush()
        return self.wait(start, predicate, timeout)

    def submit(self, path="true", extra="", limit=10):
        text = self.command(f"submit {path} -cores 1 -ram 64 -time {limit} -prio 2 {extra}")
        match = re.search(r"\[Job ID: (\d+)\] OK", text)
        if not match:
            raise AssertionError(text)
        return int(match[1])

    def status(self, jid):
        return self.command(f"status {jid}")

    def close(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.thread.join(timeout=1)
        (OUT/(self.user+".log")).write_text(self.text)
        if not self.proc.stdin.closed:self.proc.stdin.close()
        self.proc.stdout.close()


def rss(pid):
    try:
        return int(re.search(r"VmRSS:\s+(\d+)", pathlib.Path(f"/proc/{pid}/status").read_text())[1])
    except (OSError, TypeError):
        return 0


def uid_tasks():
    total=0
    for p in pathlib.Path('/proc').glob('[0-9]*/status'):
        try:
            text=p.read_text()
            if int(re.search(r'^Uid:\s+(\d+)',text,re.M)[1])==os.getuid():
                total+=int(re.search(r'^Threads:\s+(\d+)',text,re.M)[1])
        except (OSError,TypeError):
            pass
    return total


def cpu_seconds(pid):
    try:
        fields=pathlib.Path(f'/proc/{pid}/stat').read_text().rsplit(')',1)[1].split()
        return (int(fields[11])+int(fields[12]))/os.sysconf('SC_CLK_TCK')
    except OSError:
        return 0


class Cluster:
    def __init__(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="osn_stress_")
        self.dir = pathlib.Path(self.tmp.name)
        self.port = wire.free_port()
        self.udp = wire.free_port(socket.SOCK_DGRAM)
        self.handles = []
        self.workers = []
        self.clients = []
        self.sched = self.spawn("scheduler", [str(ROOT/"build/scheduler"), str(self.port), "PRIORITY", "-discovery-port", str(self.udp)])
        deadline = time.monotonic()+5
        while True:
            try:
                s = self.connect()
                s.close()
                break
            except OSError:
                assert time.monotonic() < deadline
                time.sleep(.03)
        for i in range(4):
            cache = self.dir/f"cache{i}"
            cache.mkdir(mode=0o700)
            proc = self.spawn(f"worker{i}", [str(ROOT/"build/worker"), "-cores", "2", "-ram", "512", "-discovery-port", str(self.udp)],
                              env=dict(os.environ, OSN_CACHE_DIR=str(cache)))
            self.workers.append(proc)
        self.monitor = self.connect()
        wire.send(self.monitor, 15, b"monitor")
        wire.response(self.monitor)
        deadline = time.monotonic()+8
        while self.nodes().count("ALIVE") < 4:
            assert time.monotonic() < deadline
            time.sleep(.05)
        for name in ('sleep_job','output_job','recovery_job'):
            shutil.copyfile(ROOT/('build/release_output' if name=='output_job' else 'build/release_sleep'),self.dir/name)
            (self.dir/name).chmod(0o755)
        shutil.copyfile(ROOT/'build/counter',self.dir/'counter')
        (self.dir/'counter').chmod(0o755)

    def spawn(self, name, cmd, **kwargs):
        stream = open(OUT/(name+".log"), "wb")
        self.handles.append(stream)
        return subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=stream, stderr=subprocess.STDOUT, **kwargs)

    def connect(self):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        s.settimeout(4)
        return s

    def nodes(self):
        wire.send(self.monitor, 16)
        return wire.response(self.monitor)[1]

    def cli(self, name):
        cli = CLI(self.port, name, self.udp)
        self.clients.append(cli)
        return cli

    def idle(self, timeout=30):
        end = time.monotonic()+timeout
        while True:
            nodes = self.nodes()
            if all("jobs=0 reserved=0" in line for line in nodes.splitlines()):
                return nodes
            assert time.monotonic() < end, nodes
            time.sleep(.1)

    def close(self):
        for c in self.clients:
            c.close()
        for proc in self.workers+[self.sched]:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        self.monitor.close()
        for h in self.handles:
            h.close()
        self.tmp.cleanup()


def wait_done(c, ids, timeout=90, expected="COMPLETED"):
    pending = set(ids)
    end = time.monotonic()+timeout
    snapshots = {}
    while pending:
        for jid in list(pending):
            text = c.status(jid)
            snapshots[jid] = text
            if expected in text:
                pending.remove(jid)
            elif any(s in text for s in ("FAILED", "CANCELLED")):
                raise AssertionError(text)
        assert time.monotonic() < end, snapshots
        if pending:
            time.sleep(.15)
    return snapshots


def concurrent_load(cluster):
    start = time.monotonic()
    before = rss(cluster.sched.pid)
    ids = []
    clients = [cluster.cli(f"load{i}") for i in range(64)]
    def run(c):
        jobs = [c.submit() for _ in range(4)]
        wait_done(c, jobs)
        return jobs
    with concurrent.futures.ThreadPoolExecutor(max_workers=32) as pool:
        for batch in pool.map(run, clients):
            ids.extend(batch)
    nodes = cluster.idle()
    record("64 actual CLI processes / 256 jobs", len(ids)==256 and len(set(ids))==256,
           jobs=len(ids), seconds=round(time.monotonic()-start,2), scheduler_rss_before_kib=before,
           scheduler_rss_after_kib=rss(cluster.sched.pid), nodes=nodes)
    for c in clients:
        c.close()
        cluster.clients.remove(c)


def control_and_output(cluster):
    c = cluster.cli("control")
    ids = [c.submit(str(cluster.dir/"sleep_job")) for _ in range(2)]
    end = time.monotonic()+5
    while not all("RUNNING" in c.status(j) for j in ids):
        assert time.monotonic() < end
        time.sleep(.05)
    for jid in ids:
        c.command(f"cancel {jid}")
    wait_done(c, ids, expected="CANCELLED")
    cluster.idle()
    record("cancel concurrent real jobs and release reservations", True, jobs=2)
    ids = [c.submit(str(cluster.dir/"output_job")) for _ in range(4)]
    wait_done(c, ids, timeout=40)
    nodes = cluster.idle()
    record("four simultaneous 8 MiB output jobs", True, bytes_generated=4*8388608,
           scheduler_rss_kib=rss(cluster.sched.pid), nodes=nodes)
    counter = str(cluster.dir/"counter")
    jid = c.submit(counter)
    deadline = time.monotonic()+6
    while True:
        snapshot=c.status(jid)
        if "checkpoint=0" not in snapshot:
            break
        assert "FAILED" not in snapshot,snapshot
        assert time.monotonic() < deadline,snapshot
        time.sleep(.1)
    c.command(f"migrate {jid}")
    result = wait_done(c, [jid], timeout=15)[jid]
    record("migrate via actual CLI and resume checkpoint", "failures=0" in result, status=result)


def malformed_commands(cluster):
    c = cluster.cli("invalid")
    cases = [
        ("numeric core suffix", "submit true -cores 1xyz -ram 64 -time 5 -prio 2"),
        ("numeric RAM suffix", "submit true -cores 1 -ram 64xyz -time 5 -prio 2"),
        ("priority overflow", "submit true -cores 1 -ram 64 -time 5 -prio 257"),
        ("missing flag value", "submit true -cores"),
        ("unknown dependency", "submit true -cores 1 -ram 64 -time 5 -prio 2 -depends-on 999999"),
        ("invalid recurring interval", "submit true -cores 1 -ram 64 -time 5 -prio 2 -every 0"),
    ]
    for name, command in cases:
        text = c.command(command)
        record("reject "+name, "[Job ID:" not in text, response=text)
    for command in ("submit", "status", "logs", "cancel", "migrate", "wut"):
        fresh=cluster.cli("missing_"+command)
        try:
            text=fresh.command(command,lambda s: "Usage:" in s or "Unknown command" in s,timeout=.3)
            flushed=True
        except TimeoutError:
            flushed=False
            fresh.proc.send_signal(signal.SIGINT)
            fresh.proc.wait(timeout=2)
            fresh.thread.join(timeout=1)
            text=fresh.text
        record("missing/unknown command does not crash: "+command,
               fresh.proc.poll() in (None,0) and ("Usage:" in text or "Unknown command" in text),
               flushed_while_running=flushed,response=text[-300:])
        fresh.close();cluster.clients.remove(fresh)
    jid = c.submit()
    wait_done(c, [jid])
    text = c.command(f"logs {jid}")
    record("retrieve completed job logs", "[ERROR]" not in text, response=text)
    try:
        text = c.command(f"logs {jid} -f", lambda s: "[ERROR]" in s,timeout=.3)
    except TimeoutError:
        text="error/streaming text buffered without flush"
    recovered = True
    try:
        c.command("nodes", timeout=1)
    except TimeoutError:
        recovered = False
    c.proc.send_signal(signal.SIGINT)
    time.sleep(.2)
    record("failed follow request returns usable CLI", recovered, response=c.text[-800:])
    c.close()
    cluster.clients.remove(c)


def burst_stdin(cluster):
    c = cluster.cli("batch")
    with c.cv:
        start = len(c.text)
    c.proc.stdin.write(b"nodes\nnodes\nquit\n")
    c.proc.stdin.flush()
    try:
        c.proc.wait(timeout=2)
        ok = True
    except subprocess.TimeoutExpired:
        ok = False
    record("multiple commands in one stdin write", ok, response=c.text[start:])
    c.close()
    cluster.clients.remove(c)
    c = cluster.cli("eof")
    before=cpu_seconds(c.proc.pid)
    c.proc.stdin.close()
    try:
        c.proc.wait(timeout=1)
        ok = True
    except subprocess.TimeoutExpired:
        ok = False
    record("stdin pipe EOF exits without spinning", ok,cpu_seconds_after_eof=round(cpu_seconds(c.proc.pid)-before,2))
    c.close()
    cluster.clients.remove(c)


def slow_and_bad_peers(cluster):
    s = cluster.connect()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
    wire.send(s, 15, b"slow")
    wire.response(s)
    packet = struct.pack("!IHHII", 0x47505436, 1, 16, 0, 3)
    def flood():
        try:
            s.sendall(packet*10000)
        except OSError:
            pass
    thread = threading.Thread(target=flood, daemon=True)
    thread.start()
    times = []
    for _ in range(10):
        start = time.monotonic()
        cluster.nodes()
        times.append(time.monotonic()-start)
        time.sleep(.05)
    s.close()
    thread.join(timeout=2)
    record("non-reading peer with 10000 queries does not stall cluster", max(times)<2,
           worst_query_ms=round(max(times)*1000,2))
    for i in range(40):
        with cluster.connect() as s:
            bad = struct.pack("!IHHII", 0 if i%2 else 0x47505436, 9, 65535, 1048577, 1)
            s.sendall(bad)
    record("40 malformed connections leave scheduler responsive", cluster.sched.poll() is None and "ALIVE" in cluster.nodes())


def restart_worker(cluster):
    c = cluster.cli("recovery")
    tasks=uid_tasks()
    path=cluster.dir/'sleep_job'
    ids = [c.submit(str(path),limit=15) for _ in range(8)]
    end = time.monotonic()+8
    while not all("RUNNING" in c.status(j) for j in ids):
        assert time.monotonic() < end
        time.sleep(.05)
    cluster.workers[0].terminate()
    cluster.workers[0].wait(timeout=4)
    try:
        statuses = wait_done(c, ids, timeout=30)
    except Exception as exc:
        diagnostics={p.name:p.read_text() for p in cluster.dir.glob('*.err')}
        record("worker disconnect under load recovers jobs",False,error=str(exc),
               uid_tasks_before=tasks,diagnostics=diagnostics)
        return
    retried = sum("failures=1" in s for s in statuses.values())
    record("worker disconnect under load recovers jobs", retried>0, jobs=8, retried=retried,uid_tasks_before=tasks)
    cluster.idle()


def malformed_server_reply():
    binary = ROOT/"build/client_stress_asan"
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(10)
        proc = subprocess.Popen([str(binary), "127.0.0.1", str(listener.getsockname()[1]), "-user", "asan"],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            peer, _ = listener.accept()
            with peer:
                peer.settimeout(3)
                header = wire_read(peer,16)
                size = struct.unpack("!IHHII", header)[3]
                wire_read(peer,size)
                # Declared string extends past the actual message's allocation.
                payload = struct.pack("!IIH", 1, 0, 65535)
                peer.sendall(struct.pack("!IHHII", 0x47505436, 1, 20, len(payload), 1)+payload)
                alive=False
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    alive=True
                    proc.terminate()
                out, err = proc.communicate(timeout=3)
                (OUT/"client-asan.log").write_bytes(err)
                record("reject inconsistent scheduler reply text length", b"Malformed scheduler reply" in out+err and b"ERROR: AddressSanitizer" not in err,
                       returncode=proc.returncode,remained_connected=alive,
                       sanitizer_error_observed=b"ERROR: AddressSanitizer" in err,
                       response=out.decode(errors='replace')[-300:],
                       sanitizer=err.decode(errors="replace")[:1800])
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.communicate()


def wire_read(s,n):
    data=b""
    while len(data)<n:
        part=s.recv(n-len(data))
        if not part:
            raise EOFError()
        data+=part
    return data


def queue_capacity():
    with wire.server() as (connect,udp):
        probe=connect(); port=probe.getpeername()[1]; probe.close()
        c=CLI(port,'queue_capacity',udp)
        accepted=rejected=0
        try:
            for _ in range(1100):
                text=c.command('submit true -cores 1 -ram 64 -time 5 -prio 2')
                if '[Job ID:' in text: accepted+=1
                elif 'QUEUE_FULL' in text: rejected+=1
                else: raise AssertionError(text)
            record('1100 CLI submissions enforce 1024 pending capacity',accepted==1024 and rejected==76,
                   accepted=accepted,rejected=rejected,first_job=c.status(1))
        finally:
            c.close()


def discovery_first():
    with socket.socket() as tcp,socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as udp:
        tcp.bind(('127.0.0.1',0));tcp.listen();tcp.settimeout(9)
        udp.bind(('0.0.0.0',0));udp.settimeout(.2)
        p=subprocess.Popen([str(ROOT/'build/client'),'127.0.0.1',str(tcp.getsockname()[1]),
                            '-user','discovery','-discovery-port',str(udp.getsockname()[1])],
                           stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        try:
            peer,_=tcp.accept();peer.close()
            try:
                data,_=udp.recvfrom(64); discovered=bool(data)
            except socket.timeout:
                discovered=False
            record('client attempts discovery before supplied fallback',discovered)
        finally:
            if p.poll() is None:p.terminate()
            p.communicate(timeout=3)


def main():
    began=time.monotonic()
    subprocess.run(['make','all','build/counter','build/release_job','build/release_output','build/release_sleep'],cwd=ROOT,check=True)
    binary=ROOT/'build/client_stress_asan'
    sources=[ROOT/p for p in ('src/client/main.c','src/common/protocol.c','src/common/transport.c',
                              'src/common/discovery.c','src/common/logging.c','src/worker/discovery.c')]
    if not binary.exists() or any(p.stat().st_mtime>binary.stat().st_mtime for p in sources):
        subprocess.run(['cc','-Iinclude','-D_POSIX_C_SOURCE=200809L','-D_DEFAULT_SOURCE','-std=c11',
                        '-g','-fsanitize=address,undefined','-fno-omit-frame-pointer','-fno-pie','-no-pie',
                        *map(str,sources),'-o',str(binary)],cwd=ROOT,check=True)
    cluster=None
    try:
        cluster=Cluster()
        for fn in (concurrent_load,control_and_output,malformed_commands,burst_stdin,slow_and_bad_peers,restart_worker):
            try:
                fn(cluster)
            except Exception as exc:
                record(fn.__name__+" harness/functional error",False,error=str(exc),traceback=traceback.format_exc())
    finally:
        if cluster:
            cluster.close()
    for fn in (queue_capacity,discovery_first,malformed_server_reply):
        try:
            fn()
        except Exception as exc:
            record(fn.__name__+' test error',False,error=str(exc))
    report=dict(
                platform=subprocess.check_output(["uname","-a"],text=True).strip(),
                elapsed_seconds=round(time.monotonic()-began,2),results=RESULTS,
                passed=sum(r["passed"] for r in RESULTS),failed=sum(not r["passed"] for r in RESULTS))
    (OUT/"report.json").write_text(json.dumps(report,indent=2))
    print("REPORT",json.dumps({k:v for k,v in report.items() if k!="results"}),flush=True)
    return 1 if report['failed'] else 0


if __name__=="__main__":
    raise SystemExit(main())
