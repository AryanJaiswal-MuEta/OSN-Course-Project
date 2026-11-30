"""Production scheduler transfers and event routing, not a duplicated scheduler."""
import hashlib
import os
import pathlib
import select
import socket
import struct
import subprocess
import threading
import tempfile
import time
import test_scheduler_network as w
WORKER='./build/worker'
CLIENT='./build/client'


def submit(c,path,cores=1,prio=2,deps=None):
    path=str(path).encode()
    payload=struct.pack('!H',5)+b'alice'+struct.pack('!H',len(path))+path
    payload+=struct.pack('!IQIIBIB',cores,64,0,20,prio,0,1)
    if deps is not None:
        payload+=struct.pack('!H',len(deps))+b''.join(struct.pack('!BI',0,x) for x in deps)
    w.send(c,2,payload)
    return w.response(c)[0]


def transfer(worker,jid,expected,hit=False,miss=False):
    key=hashlib.sha256(expected).hexdigest().encode()
    kind,_,body=w.recv(worker)
    restore=None
    if kind==21:
        restore=body[20:]
        kind,_,body=w.recv(worker)
    run=struct.unpack('!I',body[4:8])[0]
    if hit:
        assert kind==25 and body[8:]==key,(kind,body[:100])
        if miss:
            w.send(worker,26,body)
            w.response(worker)
            kind,_,body=w.recv(worker)
        else:
            w.send(worker,36,body[:8]);w.response(worker)
            assert w.assigned(worker,jid)==run
            return run,restore
    assert kind==22,(kind,body[:80])
    job,token,size,n=struct.unpack('!IIQH',body[:18])
    assert job==jid and token==run and size==len(expected) and body[18:]==key and n==64
    received=bytearray()
    while True:
        kind,_,body=w.recv(worker)
        if kind==24:
            assert body==struct.pack('!II',jid,run)
            break
        assert kind==23
        job,token,off=struct.unpack('!IIQ',body[:16])
        assert (job,token,off)==(jid,run,len(received))
        assert len(body)-16<=65536
        received.extend(body[16:])
    assert bytes(received)==expected
    w.send(worker,36,struct.pack('!II',jid,run));w.response(worker)
    assert w.assigned(worker,jid)==run
    return run,restore


def hash_vectors():
    with tempfile.TemporaryDirectory(prefix='osn_sha_') as tmp:
        path=pathlib.Path(tmp)/'data'
        for data in (b'',b'abc',b'a'*1000000,*[os.urandom(n) for n in (1,55,56,63,64,65,119,120,127,128,129,65536,65537)]):
            path.write_bytes(data)
            got=subprocess.check_output(['./build/sha256_driver',str(path)],text=True).strip()
            assert got==hashlib.sha256(data).hexdigest(),len(data)
    print('PASS SHA-256 vectors, padding boundaries, million-byte input and hashlib comparisons')


def cache_dispatch():
    with tempfile.TemporaryDirectory(prefix='osn_artifact_') as tmp,w.server() as (connect,_):
        c=w.login(connect);worker,_=w.worker(connect)
        path=pathlib.Path(tmp)/'program'
        binary=b'#!/bin/sh\necho one\n'+b'#padding\n'*20000
        path.write_bytes(binary)
        jid=submit(c,path);run,_=transfer(worker,jid,binary)
        w.started(worker,jid,run);w.finished(worker,jid,run)
        jid=submit(c,path);run,_=transfer(worker,jid,binary,hit=True)
        w.started(worker,jid,run);w.finished(worker,jid,run)
        jid=submit(c,path);run,_=transfer(worker,jid,binary,hit=True,miss=True)
        w.started(worker,jid,run);w.finished(worker,jid,run)
        assert 'failures=0' in w.status(c,jid)
        # One byte changed => different digest and full transfer, same path.
        binary=binary.replace(b'one',b'two',1);path.write_bytes(binary)
        jid=submit(c,path);run,_=transfer(worker,jid,binary)
        w.started(worker,jid,run)
        state=b'checkpoint-bytes'
        w.send(worker,13,struct.pack('!IIQI',jid,run,1,len(state))+state);w.response(worker)
        # Even if the original disappears, migration uses the prepared snapshot.
        path.unlink()
        w.send(c,19,struct.pack('!I',jid));w.response(c)
        kind,_,_=w.recv(worker);assert kind==10
        w.finished(worker,jid,run,11)
        newrun,restored=transfer(worker,jid,binary,hit=True)
        assert restored==state and newrun!=run
        w.started(worker,jid,newrun);w.finished(worker,jid,newrun)
    print('PASS full transfer, cache hit, same-token miss/retransfer, one-byte change and checkpoint-before-cache migration')


def owner_events():
    with w.server() as (connect,_):
        owner=w.login(connect);same=w.login(connect);other=w.login(connect,b'bob')
        worker,_=w.worker(connect)
        # Consume public worker availability before checking owner-only messages.
        for s in (owner,same,other):
            w.send(s,16);w.response(s)
        jid=submit(owner,'true');run=w.assigned(worker,jid)
        dep=submit(owner,'true',deps=[jid])
        w.started(worker,jid,run)
        w.finished(worker,jid,run)
        dep_run=w.assigned(worker,dep);w.started(worker,dep,dep_run);w.finished(worker,dep,dep_run)
        def events(s):
            result=[]
            # Request barrier doesn't discard asynchronous messages: inspect raw frames.
            w.send(s,16)
            while True:
                kind,request,body=w.recv_raw(s)
                if kind==20:break
                if kind==35:
                    assert request==0
                    result.append(body.decode())
            return result
        a=events(owner);b=events(same);foreign=events(other)
        for label,items in (('owner',a),('same owner',b)):
            joined='\n'.join(items)
            assert f'Job {jid} QUEUED -> RUNNING' in joined,(label,items)
            assert f'Job {jid} RUNNING -> COMPLETED' in joined,(label,items)
            assert f'Job {dep} WAITING -> QUEUED' in joined,(label,items)
        assert not any(x.startswith('Job ') for x in foreign),foreign
        # Stop worker heartbeats but keep TCP open. Idle clients get SUSPECTED/DEAD.
        received=[];deadline=time.monotonic()+9
        while not any('DEAD' in x for x in received):
            assert time.monotonic()<deadline,received
            other.settimeout(max(.1,deadline-time.monotonic()))
            kind,_,body=w.recv_raw(other)
            if kind==35:received.append(body.decode())
        assert any('SUSPECTED' in x for x in received)
    print('PASS async RUNNING/COMPLETED/dependency events, all owner sessions, no job leak, idle worker-state events')


def real_worker_and_cli():
    with tempfile.TemporaryDirectory(prefix='osn_digest_worker_') as tmp,w.server() as (connect,udp):
        tmp=pathlib.Path(tmp);cache=tmp/'cache';cache.mkdir(mode=0o700)
        source=tmp/'program';binary=b'#!/bin/sh\nprintf "artifact-output\\n"\n';source.write_bytes(binary)
        key=hashlib.sha256(binary).hexdigest()
        worker=subprocess.Popen([WORKER,'-cores','2','-ram','512','-discovery-port',str(udp)],
            env=dict(os.environ,OSN_CACHE_DIR=str(cache)),stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,stderr=subprocess.PIPE)
        client=None;output=[]
        try:
            c=w.login(connect);deadline=time.monotonic()+6
            while True:
                w.send(c,16)
                if 'ALIVE' in w.response(c)[1]:break
                assert time.monotonic()<deadline
                time.sleep(.05)
            def done(jid):
                deadline=time.monotonic()+8
                while True:
                    status=w.status(c,jid)
                    assert 'FAILED' not in status,status
                    if 'COMPLETED' in status:return
                    assert time.monotonic()<deadline,status
                    time.sleep(.05)
            jid=submit(c,source);done(jid)
            assert (cache/key).read_bytes()==binary
            # Same-length corrupt cached file must become a miss and be repaired.
            (cache/key).write_bytes(b'X'*len(binary))
            jid=submit(c,source);done(jid)
            assert (cache/key).read_bytes()==binary
            assert 'failures=0' in w.status(c,jid)
            w.send(c,28,struct.pack('!IB',jid,0));w.response(c)
            kind,_,body=w.recv(c);assert kind==30 and body[12:]==b'artifact-output\n'
            kind,_,_=w.recv(c);assert kind==31
            # Actual CLI remains idle after submit; [Event] must arrive without status polling.
            port=c.getpeername()[1]
            client=subprocess.Popen([CLIENT,'127.0.0.1',str(port),'-discovery-port',str(udp),'-user','cli_owner'],
                stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,bufsize=0)
            def read():
                while True:
                    b=os.read(client.stdout.fileno(),65536)
                    if not b:break
                    output.append(b)
            thread=threading.Thread(target=read,daemon=True);thread.start()
            deadline=time.monotonic()+4
            while b'OK' not in b''.join(output):
                assert time.monotonic()<deadline
                time.sleep(.02)
            client.stdin.write(b'submit true -cores 1 -ram 64 -time 5 -prio 2\n');client.stdin.flush()
            deadline=time.monotonic()+6
            while b'RUNNING -> COMPLETED' not in b''.join(output):
                assert time.monotonic()<deadline,b''.join(output)
                time.sleep(.02)
            assert b'[Event]' in b''.join(output)
        finally:
            if client:
                client.terminate();client.wait(timeout=3);client.stdin.close();thread.join(timeout=1);client.stdout.close()
            worker.terminate();worker.wait(timeout=5)
            errors=worker.stderr.read().decode();worker.stderr.close();assert worker.returncode==0,errors
    print('PASS real SHA-verified transfer, same-size corruption miss/repair, output and actual idle CLI Event display')


def large_transfer_responsiveness():
    with tempfile.TemporaryDirectory(prefix='osn_large_artifact_') as tmp,w.server() as (connect,_):
        c=w.login(connect);worker,_=w.worker(connect);monitor=w.login(connect,b'monitor')
        source=pathlib.Path(tmp)/'large';binary=b'\x5a'*(8*1024*1024);source.write_bytes(binary)
        jid=submit(c,source)
        kind,_,body=w.recv(worker);assert kind==22
        run=struct.unpack('!I',body[4:8])[0]
        received=bytearray();worst=0
        while True:
            kind,_,body=w.recv(worker)
            if kind==24:break
            assert kind==23
            received.extend(body[16:])
            if len(received)%(1024*1024)==0:
                start=time.monotonic();w.send(monitor,16);w.response(monitor);worst=max(worst,time.monotonic()-start)
                w.send(worker,9,struct.pack('!II',0,0))
        assert received==binary and worst<1,worst
        # Heartbeats have no reply; readiness gets one ordinary reply.
        w.send(worker,36,struct.pack('!II',jid,run));w.response(worker)
        assert w.assigned(worker,jid)==run
        w.started(worker,jid,run);w.finished(worker,jid,run)
    print(f'PASS 8 MiB bounded transfer with concurrent query/heartbeat handling (worst query {worst*1000:.1f} ms)')


def preparation_failure_and_cancel():
    with tempfile.TemporaryDirectory(prefix='osn_artifact_error_') as tmp,w.server() as (connect,_):
        c=w.login(connect);worker,_=w.worker(connect)
        large=pathlib.Path(tmp)/'too-large'
        with large.open('wb') as fp:fp.truncate(64*1024*1024+1)
        jid=submit(c,large);dep=submit(c,'true',deps=[jid])
        deadline=time.monotonic()+5
        while True:
            status=w.status(c,jid)
            if 'FAILED' in status:break
            assert time.monotonic()<deadline,status
            time.sleep(.02)
        assert 'CANCELLED' in w.status(c,dep)
        w.send(c,16);assert 'cores=4/4' in w.response(c)[1]
        source=pathlib.Path(tmp)/'cancel-source';source.write_bytes(b'z'*(2*1024*1024))
        jid=submit(c,source)
        kind,_,body=w.recv(worker);assert kind==22
        run=struct.unpack('!I',body[4:8])[0]
        w.send(c,18,struct.pack('!I',jid));w.response(c)
        while True:
            kind,_,body=w.recv(worker)
            assert kind!=3,'cancelled staging was executed'
            if kind==10:break
            assert kind in (23,24)
        w.finished(worker,jid,run,11)
        assert 'CANCELLED' in w.status(c,jid) and 'failures=0' in w.status(c,jid)
        w.send(c,16);assert 'cores=4/4' in w.response(c)[1]
    print('PASS preparation failure cascades/releases admission; staging cancellation waits for stopped acknowledgement')


if __name__=='__main__':
    hash_vectors();cache_dispatch();owner_events();real_worker_and_cli();large_transfer_responsiveness();preparation_failure_and_cancel()
