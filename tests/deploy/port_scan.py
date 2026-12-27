"""Every TCP port of a host that takes a connection, in order, on one line.

    port_scan.py [<host>]

127.0.0.1 unless told otherwise. `tests/deploy/swarm-test.sh` runs it on the host, before the
exchange is deployed and after, from a container on the host's network: what a visitor from
outside the deployment's network can reach (§ Security).
"""

import errno
import selectors
import socket
import sys

host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
open_ports = []
AT_ONCE = 1024

selector = selectors.DefaultSelector()
ports = iter(range(1, 65536))


def start(port):
    connection = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    connection.setblocking(False)
    result = connection.connect_ex((host, port))
    if result == 0:
        open_ports.append(port)
        connection.close()
    elif result in (errno.EINPROGRESS, errno.EWOULDBLOCK):
        selector.register(connection, selectors.EVENT_WRITE, port)
    else:
        connection.close()


def more():
    for port in ports:
        start(port)
        if len(selector.get_map()) >= AT_ONCE:
            return


more()
while selector.get_map():
    events = selector.select(timeout=2)
    if not events:
        # What has not answered in two seconds is filtered: not open.
        for key in list(selector.get_map().values()):
            selector.unregister(key.fileobj)
            key.fileobj.close()
    for key, _ in events:
        connection = key.fileobj
        if connection.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR) == 0:
            open_ports.append(key.data)
        selector.unregister(connection)
        connection.close()
    more()

print(" ".join(str(port) for port in sorted(open_ports)))
