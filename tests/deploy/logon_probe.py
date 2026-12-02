"""A FIX logon with a credential nobody has: the gateway asks the data service and answers
`invalid credentials`. An answer shows that the gateway takes FIX clients and that it and the
data service have found each other.

    logon_probe.py [<host> [<port> <server name> <certificate file>]]

Port 9878 of 127.0.0.1 unless told otherwise. With a server name the connection is TLS: the
name is sent in the handshake (SNI) and the certificate must be the one in the file, for that
name. `scripts/check-image.sh` and the tests under `tests/deploy` run it.
"""

import socket
import ssl
import sys

import simplefix

host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
port = int(sys.argv[2]) if len(sys.argv) > 2 else 9878

message = simplefix.FixMessage()
message.append_pair(8, "FIX.4.4")
message.append_pair(35, "A")
message.append_pair(49, "NOBODY")
message.append_pair(56, "DSE")
message.append_pair(34, 1)
message.append_utc_timestamp(52, precision=3)
message.append_pair(98, 0)
message.append_pair(108, 30)
message.append_pair(553, "NOBODY")
message.append_pair(554, "FAKEPASSWORD-nobody")

with socket.create_connection((host, port), timeout=10) as plain:
    connection = plain
    if len(sys.argv) > 4:
        connection = ssl.create_default_context(cafile=sys.argv[4]).wrap_socket(plain, server_hostname=sys.argv[3])
    connection.sendall(message.encode())
    parser = simplefix.FixParser()
    answer = None
    while answer is None:
        data = connection.recv(4096)
        if not data:
            sys.exit("the gateway closed the connection without an answer")
        parser.append_buffer(data)
        answer = parser.get_message()
if answer.get(35) != b"5" or answer.get(58) != b"invalid credentials":
    sys.exit(f"not the logout that was expected: {answer}")
print("the gateway asked the data service and refused the logon")
