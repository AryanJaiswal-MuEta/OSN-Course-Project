"""64 MiB artifact boundary and cached redispatch across isolated Docker hosts."""
import hashlib
import json
import pathlib
import re
import sys
import tempfile
import time
sys.path.insert(0,'tests')
import stress_cli as stress

c=stress.CLI(8080,'large_artifact')
try:
    with tempfile.TemporaryDirectory(prefix='osn_large_') as directory:
        source=pathlib.Path(directory)/'program'
        source.write_bytes((stress.ROOT/'build/release_job').read_bytes())
        with source.open('ab') as f:f.truncate(64*1024*1024)
        source.chmod(0o755)
        digest=hashlib.sha256(source.read_bytes()).hexdigest()
        runs=[];worst=0
        for attempt in range(2):
            began=time.monotonic()
            reply=c.command(f'submit {source} -cores 2 -ram 64 -time 5 -prio 2')
            jid=int(re.search(r'\[Job ID: (\d+)\]',reply)[1])
            end=time.monotonic()+60
            while True:
                start=time.monotonic();status=c.status(jid)
                worst=max(worst,time.monotonic()-start)
                assert 'FAILED' not in status,status
                if 'COMPLETED' in status:break
                assert time.monotonic()<end,status
                time.sleep(.1)
            assert 'hello uid=65534' in c.command(f'logs {jid}')
            runs.append(dict(id=jid,seconds=round(time.monotonic()-began,2),status=status.strip()))
        scheduler_log=pathlib.Path('/tmp/scheduler.log').read_text()
        assert f'Job {runs[1]["id"]} cache reference' in scheduler_log
        report=dict(bytes=source.stat().st_size,sha256=digest,runs=runs,worst_status_ms=round(worst*1000,2),passed=True)
        path=stress.ROOT/'build'/'large-artifact-report.json';path.write_text(json.dumps(report,indent=2))
        print('PASS Docker 64 MiB boundary transfer and cached redispatch '+json.dumps(report),flush=True)
finally:c.close()
