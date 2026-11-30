"""CLI reconnect regression: discover again, log in again, never replay submit."""
import pathlib
import signal
import socket
import struct
import threading
import time
import stress_cli as stress
import test_scheduler_network as w

ROOT=pathlib.Path(__file__).resolve().parents[1]

def main():
    errors=[];seen=[];finished=threading.Event()
    with socket.socket() as tcp,socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as udp:
        tcp.bind(('0.0.0.0',0));tcp.listen();tcp.settimeout(10)
        udp.bind(('0.0.0.0',0));udp.settimeout(.2)
        port=tcp.getsockname()[1];discovery=udp.getsockname()[1]
        def advertise():
            while not finished.is_set():
                try:data,addr=udp.recvfrom(64)
                except socket.timeout:continue
                if len(data)==16:
                    magic,version,kind,_,nonce=struct.unpack('!IBBHQ',data)
                    if (magic,version,kind)==(0x4f53444e,1,1):
                        udp.sendto(struct.pack('!IBBHQ',magic,version,2,port,nonce),addr)
        def reply(peer,req,text=b'OK'):
            w.send(peer,20,struct.pack('!IIH',0,0,len(text))+text,req)
        def serve():
            try:
                for attempt in range(2):
                    peer,_=tcp.accept()
                    with peer:
                        peer.settimeout(10)
                        kind,req,body=w.recv_raw(peer);seen.append(kind);assert kind==15
                        reply(peer,req)
                        kind,req,body=w.recv_raw(peer);seen.append(kind)
                        if attempt==0:assert kind==2
                        else:
                            assert kind==16,seen
                            reply(peer,req,b'reconnected nodes')
                            # Keep connection alive until the test explicitly quits.
                            try:peer.recv(1)
                            except socket.timeout:pass
            except Exception as exc:errors.append(repr(exc))
        advertiser=threading.Thread(target=advertise);server=threading.Thread(target=serve)
        advertiser.start();server.start();c=None
        try:
            c=stress.CLI(port,'reconnect',discovery)
            c.proc.stdin.write(b'submit true -cores 1 -ram 64 -time 5 -prio 2\n');c.proc.stdin.flush()
            c.wait(0,lambda s:s.count("Logged in as 'reconnect'")==2,10)
            assert 'reconnected nodes' in c.command('nodes')
            c.proc.stdin.write(b'quit\n');c.proc.stdin.flush();assert c.proc.wait(timeout=3)==0
            server.join(timeout=3);assert not server.is_alive() and not errors,errors
            assert seen==[15,2,15,16],seen
            print('PASS client rediscovery/re-login, pending submit discarded, next command works; no replay')
        finally:
            if c:c.close()
            finished.set();advertiser.join(timeout=2);server.join(timeout=2)

if __name__=='__main__':main()
