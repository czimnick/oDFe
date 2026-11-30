"""Shared pytest fixtures: the fake in-game API and its TLS certificate.

The end-to-end fixtures that need a game server and game assets live in
e2e/conftest.py.
"""

import datetime
import os
import sys

import pytest

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(TESTS_DIR, 'support'))
sys.path.insert(0, os.path.join(TESTS_DIR, 'fake_api'))

from fakes import FakeApi, FaultProxy  # noqa: E402
from harness import REPO_ROOT, free_port, wait_for  # noqa: E402


@pytest.fixture(scope='session')
def tls_cert(tmp_path_factory):
    """A self signed certificate for localhost; the server verifies it through rs_api_ca."""
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    import ipaddress

    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, 'localhost')])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (x509.CertificateBuilder()
            .subject_name(name).issuer_name(name).public_key(key.public_key())
            .serial_number(x509.random_serial_number())
            .not_valid_before(now - datetime.timedelta(minutes=5))
            .not_valid_after(now + datetime.timedelta(days=1))
            .add_extension(x509.SubjectAlternativeName([
                x509.DNSName('localhost'), x509.IPAddress(ipaddress.ip_address('127.0.0.1'))]), critical=False)
            .sign(key, hashes.SHA256()))
    directory = tmp_path_factory.mktemp('tls')
    cert_path = directory / 'api-cert.pem'
    key_path = directory / 'api-key.pem'
    cert_path.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    key_path.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                           serialization.NoEncryption()))
    return str(cert_path), str(key_path)


@pytest.fixture
def api_factory(tls_cert, tmp_path):
    """Start fake APIs with options; every one is stopped at the end of the test."""
    started = []

    def make(**options):
        api = FakeApi(tls_cert[0], tls_cert[1], tmp_path, **options)
        started.append(api)
        return api

    yield make
    for api in started:
        api.stop()


@pytest.fixture
def api(api_factory):
    """A fake API that approves every server at once."""
    return api_factory()


@pytest.fixture
def fault_proxy_factory(tmp_path):
    started = []

    def make(upstream_port):
        proxy = FaultProxy(upstream_port, tmp_path)
        started.append(proxy)
        return proxy

    yield make
    for proxy in started:
        proxy.stop()
