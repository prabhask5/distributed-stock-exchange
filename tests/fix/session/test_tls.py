"""§ Gateway: the gateway takes FIX over TLS itself when it is given a certificate."""

import os
import ssl
import subprocess

import pytest

from conftest import BUILD, Exchange
from fixclient import has


@pytest.fixture(scope="module")
def certificate(tmp_path_factory):
    """A certificate for localhost and its key, made for this run."""
    directory = tmp_path_factory.mktemp("tls")
    subprocess.run(
        ["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes"]
        + ["-keyout", str(directory / "key.pem"), "-out", str(directory / "cert.pem"), "-days", "2"]
        + ["-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost"],
        check=True,
        capture_output=True,
    )
    return directory / "cert.pem", directory / "key.pem"


@pytest.fixture(scope="module")
def secured(certificate):
    exchange = Exchange(
        gateway_settings={"DSE_FIX_TLS_CERT": str(certificate[0]), "DSE_FIX_TLS_KEY": str(certificate[1])}
    )
    yield exchange
    exchange.stop()


def test_a_client_that_checks_the_certificate_logs_on_and_trades_over_tls(secured, certificate):
    context = ssl.create_default_context(cafile=str(certificate[0]))
    client = secured.session(secured.trader(), tls=context)
    assert client.socket.version() in ("TLSv1.2", "TLSv1.3")
    client.send("D", [(11, "tls-1"), (55, "TESTA"), (54, 1), (38, 10), (40, 2), (44, "95.00"), (59, 1)])
    has(client.told(), {35: "8", 150: "0", 11: "tls-1", 39: "0"})
    client.send("F", [(41, "tls-1"), (11, "tls-2"), (55, "TESTA"), (54, 1), (38, 10)])
    has(client.told(), {35: "8", 150: "4", 11: "tls-2"})
    client.send("5")
    assert client.receive()[35] == "5"
    client.close()


def test_a_client_that_does_not_speak_tls_is_not_answered(secured):
    client = secured.connect(secured.trader())
    client.logon("FAKEPASSWORD-fix-suite")
    assert client.receive() is None
    client.close()


@pytest.mark.filterwarnings("ignore::DeprecationWarning")
def test_an_old_protocol_version_is_refused(secured, certificate):
    # This client is able to: `openssl s_server` at security level 0 takes it with TLS 1.1.
    context = ssl.create_default_context(cafile=str(certificate[0]))
    context.minimum_version = ssl.TLSVersion.TLSv1
    context.maximum_version = ssl.TLSVersion.TLSv1_1
    context.set_ciphers("DEFAULT:@SECLEVEL=0")
    with pytest.raises((ssl.SSLError, ConnectionError)):
        secured.connect("ANYONE", tls=context)


def test_a_gateway_with_a_certificate_and_no_key_does_not_start(certificate, tmp_path):
    run = subprocess.run(
        [BUILD / "fix-gateway/dse-fix-gateway"],
        env={
            "PATH": os.environ.get("PATH", ""),
            "DSE_DISCOVERY": "127.0.0.1:9",
            "DSE_HEALTH_ADDR": "127.0.0.1:0",
            "DSE_FIX_ADDR": "127.0.0.1:0",
            "DSE_FIX_TLS_CERT": str(certificate[0]),
        },
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert run.returncode != 0
    assert "TLS needs a certificate and its key, and has only one" in run.stdout + run.stderr
