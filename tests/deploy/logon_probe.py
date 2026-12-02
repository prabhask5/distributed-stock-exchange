"""A FIX logon with a credential nobody has, against 127.0.0.1:9878: the gateway asks the data
service and answers `invalid credentials`. An answer shows that the gateway takes FIX clients
and that it and the data service have found each other; `scripts/check-image.sh` runs it
beside the all-in-one container."""

import socket
import sys

import simplefix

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

with socket.create_connection(("127.0.0.1", 9878), timeout=10) as connection:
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
