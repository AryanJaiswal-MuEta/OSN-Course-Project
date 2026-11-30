"""Actual interactive CLI command regressions, optionally against the Docker pair."""
import argparse
import concurrent.futures
import json
import os
import pathlib
import re
import shutil
import signal
import subprocess
import tempfile
import time

import stress_cli as stress

ROOT=pathlib.Path(__file__).resolve().parents[1]

def until(fn,predicate,timeout=15):
    end=time.monotonic()+timeout
    while True:
        text=fn()
        if predicate(text):return text
        assert time.monotonic()<end,text
        time.sleep(.08)

def run(cli,tmp,external=False):
    c=cli('commands')
    def done(jid,state='COMPLETED',timeout=15):
        return until(lambda:c.status(jid),lambda s:state in s,timeout)
    def submit(name='hello_job',extra='',limit=10):
        return c.submit('"'+str(tmp/name)+'"',extra,limit)
    assert 'depends-on' in c.command('help')
    assert 'ALIVE' in c.command('nodes')
    # Username prompt aur batched stdin ek hi pipe mein: invalid line ke baad recovery.
    udp=9999 if external else c.udp
    prompted=subprocess.run([str(ROOT/'build/client'),'-discovery-port',str(udp)],
        input='bad/name\n'+'x'*300+'\nprompt_user\nnodes\nquit\n',text=True,capture_output=True,timeout=10)
    assert prompted.returncode==0 and prompted.stdout.count('Invalid username')==2 and 'ALIVE' in prompted.stdout,prompted.stdout
    stress.record('interactive username retries invalid/overlong input and processes piped commands',True)
    invalid=['submit','status','logs','cancel','migrate','cancel-cron','unknown','nodes extra','crons extra',
        'status 1x','cancel -1','migrate 0','logs 1 -bad','logs 1 -f extra','cancel-cron 4294967296',
        'submit true','submit true -cores 1 -ram 64 -time 5',
        'submit true -cores 1 -cores 2 -ram 64 -time 5 -prio 2',
        'submit true -cores 1 -ram 64 -time 5 -prio 257',
        'submit true -cores 1x -ram 64 -time 5 -prio 2',
        'submit true -cores 1 -ram 18446744073709551616 -time 5 -prio 2',
        'submit true -cores 1 -ram 64 -time 5 -prio 2 -every 0',
        'submit true -cores 1 -ram 64 -time 5 -prio 2 -depends-on 1,,2',
        'submit true -cores 1 -ram 64 -time 5 -prio 2 -depends-on 1,',
        'submit true -cores 1 -ram 64 -time 5 -prio 2 -depends-on g0',
        'submit true -cores 1 -ram 64 -time 5 -prio 2 -depends-on 1 -every 2',
        'submit true -cores 1 -ram 64 -time 5 -prio 2 -unknown 1',
        'submit "unfinished']
    for cmd in invalid:assert '[ERROR]' in c.command(cmd),cmd
    assert 'Input too long' in c.command('x'*5000)
    assert 'ALIVE' in c.command('nodes')
    stress.record('strict CLI flags, bounds, missing arguments, quotes and overlong input',True,cases=len(invalid)+2)
    jid=submit('hello world',extra='-gpu 0 -group 70 -preemptible');assert 'user=commands' in done(jid)
    logs=c.command(f'logs {jid}')
    assert 'hello uid=' in logs and 'process_limit=64' in logs and 'finished --' in logs,logs
    if os.geteuid()==0:assert 'uid=65534' in logs,logs
    stress.record('quoted executable path, optional submit flags, limits, privilege drop and completed logs',True)
    jid=submit('fail_job');assert 'Exited with code 7' in done(jid,'FAILED')
    jid=submit('limit_job',limit=1);text=done(jid,'FAILED')
    assert 'timeout' in text.lower() or 'signal' in text.lower(),text
    jid=c.submit('/definitely/not/an/osn/program');done(jid,'FAILED')
    stress.record('failed executable, nonzero exit and CPU/wall timeout reach FAILED',True)
    parent=submit('counter',extra='-group 71')
    child=submit(extra=f'-depends-on {parent},g71')
    assert 'WAITING' in c.status(child)
    done(parent);done(child)
    stress.record('CLI dependency job/group snapshot waits then runs',True)
    parent=submit('counter',extra='-group 72')
    child=submit(extra=f'-depends-on {parent}')
    c.command(f'cancel {parent}');done(parent,'CANCELLED');done(child,'CANCELLED')
    stress.record('CLI cancel and dependency failure cascade',True)
    jid=submit('counter');until(lambda:c.status(jid),lambda s:'RUNNING' in s and 'checkpoint=0' not in s)
    first=c.status(jid);assert '[ERROR]' not in c.command(f'migrate {jid}')
    final=done(jid);assert 'failures=0' in final and re.search(r'run=(\d+)',first)[1]!=re.search(r'run=(\d+)',final)[1]
    logs=c.command(f'logs {jid}');assert len(re.findall('resume=',logs))>=2,logs
    stress.record('CLI migrate restores checkpoint with fresh run and no retry charge',True,status=final.strip())
    jid=submit('counter');until(lambda:c.status(jid),lambda s:'checkpoint=0' not in s)
    until(lambda:c.command(f'logs {jid}'),lambda s:'resume=' in s,3)
    c.command(f'logs {jid} -f',lambda s:'Following logs' in s)
    c.proc.send_signal(signal.SIGINT)
    c.wait(0,lambda s:'Detached from log stream' in s and 'Unfollowed' in s,3)
    assert 'ALIVE' in c.command('nodes')
    c.command(f'cancel {jid}');done(jid,'CANCELLED')
    assert '[ERROR]' in c.command('logs 2147483647 -f')
    assert 'ALIVE' in c.command('nodes')
    stress.record('active logs snapshot, live follow, Ctrl+C detach and invalid-follow recovery',True)
    jid=submit('counter')
    out=c.command(f'logs {jid} -f',lambda s:f'-- Job {jid} finished --' in s,10)
    assert 'progress=50' in out and 'client> ' in out,out[-300:]
    stress.record('live follow streams until completion footer and restores prompt',True)
    text=c.command(f'submit "{tmp/"hello_job"}" -cores 1 -ram 64 -time 5 -prio 2 -every 1 -group 73 -preemptible -gpu 0')
    cron=int(re.search(r'\[Cron ID: (\d+)\]',text)[1])
    until(lambda:c.command('crons'),lambda s:bool(re.search(r'runs=[2-9]',s)),5)
    assert 'Cron cancelled' in c.command(f'cancel-cron {cron}')
    assert 'No active crons' in c.command('crons')
    assert '[ERROR]' in c.command(f'cancel-cron {cron}')
    assert '[ERROR]' in c.command('cancel-cron 2147483647')
    stress.record('recurring submit/list/cancel, overlapping interval and repeat/unknown cancellation errors',True)
    other=cli('other_owner')
    assert '[ERROR]' in other.command(f'logs {jid}')
    assert '[ERROR]' in other.command(f'cancel {jid}')
    stress.record('another CLI user cannot read logs or cancel owner jobs',True)
    if external:
        # Only laptop-a has this path. Requiring two cores forces laptop-b.
        jid=c.command(f'submit "{tmp/"hello_job"}" -cores 2 -ram 64 -time 5 -prio 2')
        job=int(re.search(r'\[Job ID: (\d+)\]',jid)[1]);done(job)
        assert 'uid=65534' in c.command(f'logs {job}')
        stress.record('scheduler-only local executable transfers to isolated remote laptop-b',True,job=job)
        clients=[cli(f'docker_load{i}') for i in range(32)]
        began=time.monotonic()
        def batch(client):
            jobs=[client.submit() for _ in range(8)]
            stress.wait_done(client,jobs)
            return jobs
        with concurrent.futures.ThreadPoolExecutor(max_workers=32) as pool:
            jobs=[j for ids in pool.map(batch,clients) for j in ids]
        assert len(jobs)==len(set(jobs))==256
        stress.record('Docker two-host cluster: 32 actual CLI processes, 256 jobs',True,seconds=round(time.monotonic()-began,2))
    for name in ('exit','quit'):
        q=cli('exit_'+name);q.proc.stdin.write((name+'\n').encode());q.proc.stdin.flush();assert q.proc.wait(timeout=3)==0
    stress.record('exit and quit close CLI cleanly',True)

def main():
    parser=argparse.ArgumentParser();parser.add_argument('--external',action='store_true');args=parser.parse_args()
    cluster=None;clients=[]
    try:
        if args.external:
            def cli(name):
                c=stress.CLI(8080,name);clients.append(c);return c
            until(lambda:cli_nodes(),lambda s:s.count('ALIVE')==2,15)
        else:
            cluster=stress.Cluster();cli=cluster.cli
        with tempfile.TemporaryDirectory(prefix='osn_cli_commands_') as directory:
            tmp=pathlib.Path(directory)
            for name in ('hello_job','hello world','sleep_job','fail_job','limit_job','output_job'):
                mode={'sleep_job':'sleep','fail_job':'fail','limit_job':'limit','output_job':'output'}.get(name)
                shutil.copyfile(ROOT/('build/release_'+mode if mode else 'build/release_job'),tmp/name);(tmp/name).chmod(0o755)
            shutil.copyfile(ROOT/'build/counter',tmp/'counter');(tmp/'counter').chmod(0o755)
            run(cli,tmp,args.external)
        for argv in (['-user','x'*32],['-user','bad/name'],['-discovery-port','65536'],['127.0.0.1','12x'],['-bad']):
            p=subprocess.run([str(ROOT/'build/client'),*argv],capture_output=True,timeout=2);assert p.returncode!=0
        stress.record('startup rejects invalid username/port and unknown flags',True)
        (stress.OUT/'commands-report.json').write_text(json.dumps(stress.RESULTS,indent=2))
    finally:
        for c in clients:c.close()
        if cluster:cluster.close()

def cli_nodes():
    import test_scheduler_network as w
    import socket
    with socket.create_connection(('127.0.0.1',8080),timeout=3) as s:
        w.send(s,15,b'probe');w.response(s);w.send(s,16);return w.response(s)[1]

if __name__=='__main__':main()
