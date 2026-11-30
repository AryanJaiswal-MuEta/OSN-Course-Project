"""Run on the host; uses only Docker CLI to inject faults into laptop-b."""
import json
import pathlib
import subprocess
import time

ROOT=pathlib.Path(__file__).resolve().parents[1]

def compose(*args,check=True):
    p=subprocess.run(['docker','compose',*args],cwd=ROOT,text=True,capture_output=True,timeout=45)
    if check and p.returncode:raise RuntimeError(p.stdout+p.stderr)
    return p.stdout

def probe(op,jid=0):
    return json.loads(compose('exec','-T','laptop-a','python3','tests/docker/fault_probe.py',op,str(jid)))

def until(fn,predicate,timeout=25):
    end=time.monotonic()+timeout
    while True:
        value=fn()
        if predicate(value):return value
        assert time.monotonic()<end,value
        time.sleep(.3)

def main():
    results=[]
    try:
        job=probe('start')['id']
        first=until(lambda:probe('status',job),lambda x:'RUNNING' in x['status'] and 'checkpoint=0' not in x['status'])
        compose('pause','laptop-b')
        lost=until(lambda:probe('status',job),lambda x:'failures=1' in x['status'] and 'QUEUED' in x['status'])
        compose('unpause','laptop-b')
        final=until(lambda:probe('status',job),lambda x:'COMPLETED' in x['status'],35)
        assert 'failures=1' in final['status'],final
        results.append(dict(name='remote worker frozen: heartbeat death, requeue, rediscovery and checkpoint recovery',passed=True,before=first,lost=lost,after=final))
        print('PASS Docker remote heartbeat failure and recovery',flush=True)
        job=probe('start')['id']
        until(lambda:probe('status',job),lambda x:'RUNNING' in x['status'])
        compose('stop','-t','12','laptop-b')
        final=until(lambda:probe('status',job),lambda x:'COMPLETED' in x['status'])
        assert 'failures=0' in final['status'],final
        results.append(dict(name='remote SIGINT drain finishes active work without retry charge',passed=True,after=final))
        print('PASS Docker remote graceful drain',flush=True)
    finally:
        compose('unpause','laptop-b',check=False)
        compose('start','laptop-b',check=False)
    path=ROOT/'build'/'docker-faults-report.json';path.parent.mkdir(exist_ok=True)
    path.write_text(json.dumps(results,indent=2))

if __name__=='__main__':main()
