"""Small helpers shared by the pytest fixtures: paths, free ports, polling."""

import os
import socket
import time

SUPPORT_DIR = os.path.dirname(os.path.abspath(__file__))
TESTS_DIR = os.path.dirname(SUPPORT_DIR)
REPO_ROOT = os.path.dirname(TESTS_DIR)


def free_port(kind='tcp'):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM if kind == 'udp' else socket.SOCK_STREAM)
    sock.bind(('127.0.0.1', 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


def wait_for(predicate, timeout, interval=0.1):
    """Poll `predicate` until it returns something truthy; return that value or None on timeout."""
    deadline = time.monotonic() + timeout
    while True:
        value = predicate()
        if value:
            return value
        if time.monotonic() >= deadline:
            return None
        time.sleep(interval)
