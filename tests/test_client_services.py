import socket
import struct
import time
import os
import pathlib
import signal
import subprocess
import tempfile
import test_scheduler_network as w


def logs(s,jid,follow=False,request=10,legacy=False):
    w.send(s,27 if legacy else 28,struct.pack('!IB',jid,follow),request)
    return w.response(s)


def data(s,jid,expected,request=10):
    kind,req,body=w.recv(s)
    assert kind==30 and req==request and struct.unpack('!I',body[:4])[0]==jid
    assert body[12:]==expected,(len(body),body[:64])


def end(s,jid,request=10):
    kind,req,body=w.recv(s)
    assert kind==31 and req==request and struct.unpack('!I',body[:4])[0]==jid
    assert body[8:]==f'-- Job {jid} finished --'.encode()


def log_flow():
    with w.server() as (connect,_):
        owner=w.login(connect)
        follower=w.login(connect)
        other=w.login(connect,b'bob')
        worker,_=w.worker(connect)
        jid=w.submit(owner);run=w.assigned(worker,jid);w.started(worker,jid,run)
        first=b'before\x00\xff\n'
        w.send(worker,27,struct.pack('!IIQ',jid,run,0)+first)
        # Same socket heartbeat barrier ensures output has been ingested.
        w.send(worker,12);w.response(worker)
        w.send(other,28,struct.pack('!IB',jid,1));w.response(other,11)
        logs(owner,jid,True);data(owner,jid,first)
        logs(follower,jid,True,request=20);data(follower,jid,first,20)
        second=b'live\n'
        w.send(worker,27,struct.pack('!IIQ',jid,run,len(first))+second)
        data(owner,jid,second);data(follower,jid,second,20)
        w.send(follower,29,struct.pack('!I',jid));w.response(follower)
        w.finished(worker,jid,run)
        end(owner,jid)
        # Unfollowed connection receives no footer and remains usable.
        assert 'COMPLETED' in w.status(follower,jid)
        logs(owner,jid,False,legacy=True);data(owner,jid,first+second);end(owner,jid)
        w.send(owner,28,struct.pack('!IB',jid,2));w.response(owner,1)
        w.send(owner,29,b'bad');w.response(owner,1)
    print('PASS binary snapshot, live follow, multiple owner sessions, unsubscribe, completion footer, access checks')


def retained_tail():
    with w.server() as (connect,_):
        c=w.login(connect);worker,_=w.worker(connect)
        jid=w.submit(c);run=w.assigned(worker,jid);w.started(worker,jid,run)
        for i in range(6):
            chunk=bytes([i])*16384
            w.send(worker,27,struct.pack('!IIQ',jid,run,i*16384)+chunk)
        w.finished(worker,jid,run)
        logs(c,jid)
        for i in range(2,6):data(c,jid,bytes([i])*16384)
        end(c,jid)
    print('PASS logs returns latest 64 KiB in bounded chunks')


def cron_body(every=1,dep=False):
    user=b'alice';path=b'true'
    payload=struct.pack('!I',every)+struct.pack('!H',len(user))+user+struct.pack('!H',len(path))+path
    payload+=struct.pack('!IQIIBIB',1,64,1,30,3,7,1)
    if dep:payload+=struct.pack('!HBI',1,0,1)
    return payload


def cron_flow():
    with w.server() as (connect,_):
        c=w.login(connect);other=w.login(connect,b'bob')
        w.send(c,32,cron_body(0));w.response(c,1)
        w.send(c,32,cron_body(dep=True));w.response(c,1)
        w.send(c,32,cron_body());cid,_=w.response(c)
        assert cid==1
        assert 'QUEUED' in w.status(c,1)
        deadline=time.monotonic()+4
        while True:
            w.send(c,33);text=w.response(c)[1]
            assert 'id=1 every=1' in text and 'prio=3 group=7 preemptible=1' in text and 'gpu=1' in text
            runs=int(text.split('runs=')[1].split()[0])
            if runs>=2:break
            assert time.monotonic()<deadline
            time.sleep(.1)
        # No worker: prior copies remain queued yet new copies still get admitted.
        assert 'QUEUED' in w.status(c,2)
        w.send(other,33);assert w.response(other)[1]=='No active crons'
        w.send(other,34,struct.pack('!I',cid));w.response(other,11)
        w.send(c,34,struct.pack('!I',cid));w.response(c)
        w.send(c,34,struct.pack('!I',cid));assert 'already cancelled' in w.response(c,4)[1]
        w.send(c,34,struct.pack('!I',9999));assert 'Unknown cron' in w.response(c,3)[1]
        w.send(c,33);assert w.response(c)[1]=='No active crons'
        assert 'QUEUED' in w.status(c,1)
    print('PASS cron immediate/due overlapping copies, inherited flags, owner list/cancel and errors')


def failure_footer():
    with w.server() as (connect,_):
        c=w.login(connect)
        # Waiting/queued cancellation must end follow even without a worker report.
        jid=w.submit(c)
        logs(c,jid,True)
        cancel=w.login(connect)
        w.send(cancel,18,struct.pack('!I',jid));w.response(cancel)
        end(c,jid)
    print('PASS cancellation ends a queued-job log subscription')


def slow_follower():
    with w.server() as (connect,_):
        owner=w.login(connect);worker,_=w.worker(connect)
        slow=w.login(connect);slow.setsockopt(socket.SOL_SOCKET,socket.SO_RCVBUF,1024)
        jid=w.submit(owner);run=w.assigned(worker,jid);w.started(worker,jid,run)
        logs(slow,jid,True)
        # This follower never reads its live stream. Its bounded queue must
        # not stall worker output ingestion or independent status requests.
        chunk=b'x'*16384
        for i in range(512):
            w.send(worker,27,struct.pack('!IIQ',jid,run,i*len(chunk))+chunk)
        w.finished(worker,jid,run)
        assert 'COMPLETED' in w.status(owner,jid)
        w.send(owner,16);assert 'ALIVE' in w.response(owner)[1]
    print('PASS non-reading follower cannot block 8 MiB worker output/completion/status')


def actual_worker():
    with w.server() as (connect,udp),tempfile.TemporaryDirectory(prefix='osn_logs_cron_') as cache:
        proc=subprocess.Popen(['./build/worker','-cores','2','-ram','512','-discovery-port',str(udp)],
             env=dict(os.environ,OSN_CACHE_DIR=cache),stdin=subprocess.DEVNULL,
             stdout=subprocess.DEVNULL,stderr=subprocess.PIPE)
        try:
            c=w.login(connect)
            deadline=time.monotonic()+6
            while True:
                w.send(c,16)
                if 'ALIVE' in w.response(c)[1]:break
                assert time.monotonic()<deadline
                time.sleep(.05)
            path=str(pathlib.Path('build/counter').resolve()).encode()
            payload=struct.pack('!I',1)+struct.pack('!H',5)+b'alice'+struct.pack('!H',len(path))+path
            payload+=struct.pack('!IQIIBIB',1,64,0,15,2,0,1)
            w.send(c,32,payload);cid,_=w.response(c)
            logs(c,1,True)
            received=b''
            while True:
                kind,_,body=w.recv(c)
                if kind==30:received+=body[12:]
                elif kind==31:break
                else:raise AssertionError(kind)
            assert b'resume=0' in received and b'progress=50' in received
            w.send(c,34,struct.pack('!I',cid));w.response(c)
            w.send(c,33);assert w.response(c)[1]=='No active crons'
            proc.send_signal(signal.SIGINT);proc.wait(timeout=12)
        finally:
            if proc.poll() is None:proc.terminate();proc.wait(timeout=5)
            errors=proc.stderr.read().decode();proc.stderr.close()
            assert proc.returncode==0,errors
    print('PASS real worker recurring copies + live output/footer and cancel-cron')


if __name__=='__main__':
    log_flow();retained_tail();cron_flow();failure_footer();slow_follower();actual_worker()
