"""A FIX 4.4 client for the suites, on simplefix: it numbers what it sends,
and gives what it receives as a dictionary of tag to text."""

import socket
import time

import simplefix

SOH = b"\x01"


def open_day():
    """The `continuous_seconds` of a market that is open for as long as a test runs: its day is half
    over now (tests/fakes/open-day.sh says why one of 24 hours will not do)."""
    now = int(time.time())
    return 2 * now // (2 * (now // 86000) + 1) - 3


def short_day(about):
    """As `open_day`, of a day of about so many seconds that is about half over: the next
    phase can be waited for."""
    now = int(time.time())
    return next(day for day in range(about, 2 * about) if 0.4 < now % day / day < 0.6) - 3


class Message(dict):
    """A message as {tag: text}, the first of a repeated tag; `pairs` has them all in order."""

    def __init__(self, pairs):
        super().__init__()
        self.pairs = [(int(tag), value.decode()) for tag, value in pairs]
        for tag, value in self.pairs:
            self.setdefault(tag, value)

    def entries(self, first):
        """The entries of a repeating group whose first field is `first`, each as {tag: text},
        up to the trailer."""
        groups = []
        for tag, value in self.pairs:
            if tag == first:
                groups.append({})
            if groups and tag != 10:
                groups[-1][tag] = value
        return groups


class Client:
    def __init__(self, port, sender, target="DSE", tls=None, host="127.0.0.1"):
        """`tls`: an `ssl.SSLContext` to connect with, to a gateway that takes FIX over TLS."""
        self.socket = socket.create_connection((host, port), timeout=10)
        if tls is not None:
            self.socket = tls.wrap_socket(self.socket, server_hostname="localhost")
        self.sender = sender
        self.target = target
        self.sequence = 0
        self.parser = simplefix.FixParser()

    def close(self):
        self.socket.close()

    def message(self, message_type, fields=(), sequence=None, begin="FIX.4.4", extra_header=()):
        """The bytes of a message; `fields` are (tag, value) pairs of its body."""
        if sequence is None:
            self.sequence += 1
            sequence = self.sequence
        message = simplefix.FixMessage()
        message.append_pair(8, begin)
        message.append_pair(35, message_type)
        message.append_pair(49, self.sender)
        message.append_pair(56, self.target)
        message.append_pair(34, sequence)
        message.append_utc_timestamp(52, precision=3)
        for tag, value in extra_header:
            message.append_pair(tag, value)
        for tag, value in fields:
            message.append_pair(tag, value)
        return message.encode()

    def send(self, message_type, fields=(), **how):
        self.socket.sendall(self.message(message_type, fields, **how))

    def send_raw(self, data):
        self.socket.sendall(data)

    def logon(self, password, heartbeat=30, username=None, extra=()):
        fields = [(98, 0), (108, heartbeat)]
        if username is not False:
            fields.append((553, username or self.sender))
        if password is not None:
            fields.append((554, password))
        self.send("A", fields + list(extra))

    def receive(self, timeout=10):
        """The next message as {tag: text} (the first of a repeated tag), or
        None when the connection has ended or nothing came in `timeout`."""
        self.socket.settimeout(timeout)
        while True:
            message = self.parser.get_message()
            if message is not None:
                return Message(message.pairs)
            try:
                data = self.socket.recv(4096)
            except (socket.timeout, ConnectionError):
                return None
            if not data:
                return None
            self.parser.append_buffer(data)

    def told(self, timeout=10):
        """The next message that is not a heartbeat or a test request."""
        while True:
            message = self.receive(timeout)
            if message is None or message[35] not in ("0", "1"):
                return message

    def ended(self, timeout=10):
        """Whether the gateway closes the connection without another message."""
        return self.receive(timeout) is None


def has(message, expected):
    """Asserts that `message` has every field of `expected` with its value."""
    assert message is not None, "no message"
    got = {tag: message.get(tag) for tag in expected}
    assert got == expected, message
