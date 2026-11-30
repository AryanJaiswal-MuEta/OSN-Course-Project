import json
import socket
import struct
import sys
sys.path.insert(0,'tests')
import test_scheduler_network as w

with socket.create_connection(('127.0.0.1',8080),timeout=5) as s:
    w.send(s,15,b'docker_fault');w.response(s)
    if sys.argv[1]=='start':
        user=b'docker_fault';path=b'/opt/osn/build/counter'
        body=struct.pack('!H',len(user))+user+struct.pack('!H',len(path))+path
        body+=struct.pack('!IQIIBIB',2,64,0,20,2,0,1)
        w.send(s,2,body);print(json.dumps(dict(id=w.response(s)[0])))
    else:
        w.send(s,17,struct.pack('!I',int(sys.argv[2])))
        print(json.dumps(dict(status=w.response(s)[1])))
