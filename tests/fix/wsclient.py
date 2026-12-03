"""A WebSocket client for the suites (RFC 6455), with only what they need: the handshake,
text frames out, and JSON messages in."""

import base64
import json
import os
import socket
import struct


class WebSocket:
    def __init__(self, port, headers=None, host="127.0.0.1", path="/api/v1/ws"):
        self.socket = socket.create_connection((host, port), timeout=10)
        key = base64.b64encode(os.urandom(16)).decode()
        request = (
            f"GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            f"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: {key}\r\n"
        )
        for name, value in (headers or {}).items():
            request += f"{name}: {value}\r\n"
        self.socket.sendall((request + "\r\n").encode())
        head = b""
        while not head.endswith(b"\r\n\r\n"):
            byte = self.socket.recv(1)
            if not byte:
                break
            head += byte
        self.status = int(head.split(b" ", 2)[1]) if head else 0
        self.closed = False

    def send(self, message):
        """Sends `message` (a dict, or text as it is) as one text frame."""
        payload = (message if isinstance(message, str) else json.dumps(message)).encode()
        mask = os.urandom(4)
        if len(payload) < 126:
            header = struct.pack("!BB", 0x81, 0x80 | len(payload))
        elif len(payload) < 65536:
            header = struct.pack("!BBH", 0x81, 0x80 | 126, len(payload))
        else:
            header = struct.pack("!BBQ", 0x81, 0x80 | 127, len(payload))
        self.socket.sendall(header + mask + bytes(byte ^ mask[i % 4] for i, byte in enumerate(payload)))

    def _read(self, count):
        data = b""
        while len(data) < count:
            chunk = self.socket.recv(count - len(data))
            if not chunk:
                raise ConnectionError("closed")
            data += chunk
        return data

    def receive(self, timeout=10):
        """The next message as a dict; None when the server closed the connection or nothing
        came in `timeout`."""
        self.socket.settimeout(timeout)
        try:
            while True:
                first, second = self._read(2)
                length = second & 0x7F
                if length == 126:
                    (length,) = struct.unpack("!H", self._read(2))
                elif length == 127:
                    (length,) = struct.unpack("!Q", self._read(8))
                payload = self._read(length)
                if first & 0x0F == 0x8:
                    self.closed = True
                    return None
                if first & 0x0F == 0x1:
                    return json.loads(payload)
        except (socket.timeout, ConnectionError):
            return None

    def until(self, wanted, timeout=10):
        """The next message that `wanted` holds of; the ones before it are passed over."""
        while True:
            message = self.receive(timeout)
            if message is None or wanted(message):
                return message

    def close(self):
        self.socket.close()
