"""Run with the path to the compiled aw-ip-ssh test client. Requires Paramiko."""
import base64
import hashlib
import socket
import struct
import subprocess
import sys
import time

import paramiko as ssh


class Camera(ssh.ServerInterface):
    def __init__(self, scenario):
        self.scenario = scenario
        self.users = []
        self.destinations = []

    def get_allowed_auths(self, username):
        self.users.append(username)
        return "keyboard-interactive"

    def check_auth_interactive(self, username, submethods):
        return ssh.InteractiveQuery("Camera", "", ("Password:", False))

    def check_auth_interactive_response(self, responses):
        if self.scenario != "login" and responses == ["dummy"]:
            return ssh.AUTH_SUCCESSFUL
        return ssh.AUTH_FAILED

    def check_channel_direct_tcpip_request(self, chanid, origin, dest):
        self.destinations.append(dest)
        if self.scenario == "forward" and len(self.destinations) == 2:
            return ssh.OPEN_FAILED_ADMINISTRATIVELY_PROHIBITED
        return ssh.OPEN_SUCCEEDED


def receive(channel, size):
    channel.settimeout(3)
    data = b""
    while len(data) < size:
        chunk = channel.recv(size - len(data))
        assert chunk
        data += chunk
    return data


def transfer(server, command, event, scenario):
    assert receive(event, 12) == struct.pack("<III", 12, 3, 77)
    packet = struct.pack("<IIHII", 18, 8, 0x4002, 1, 42)
    event.sendall(struct.pack("<II", 8, 4) + packet[:10])
    assert receive(command, 18) == struct.pack("<IIIHI", 18, 6, 1, 0x1001, 1)
    command.sendall(struct.pack("<IIIQ", 20, 9, 1, 4))
    if scenario == "loss":
        server.close()
    elif scenario != "timeout":
        event.sendall(packet[10:])
        command.sendall(struct.pack("<III", 16, 10, 1) + b"test")
        command.sendall(struct.pack("<III", 12, 12, 1))
        command.sendall(struct.pack("<IIHI", 14, 7, 0x2001, 1))
    if scenario != "loss":
        assert event.recv(1) == command.recv(1) == b""


def run(listener, scenario):
    key = ssh.ECDSAKey.generate()
    digest = hashlib.sha256(key.asbytes()).digest()
    pin = "SHA256:" + base64.b64encode(digest).decode().rstrip("=")
    if scenario == "pin":
        pin = "SHA256:" + "A" * 43
    camera = Camera(scenario)
    args = [sys.argv[1], str(listener.getsockname()[1]), pin, scenario]
    client = subprocess.Popen(args)
    try:
        with ssh.Transport(listener.accept()[0]) as server:
            server.add_server_key(key)
            server.start_server(server=camera)
            assert server.local_cipher == server.remote_cipher == "aes128-ctr"
            if scenario not in ("probe", "pin", "login"):
                command = server.accept(3)
                name = "Studio α 📷" if scenario == "success" else "AlphaWire"
                suffix = name.encode("utf-16-le") + struct.pack("<HI", 0, 0x10000)
                init = receive(command, 24 + len(suffix))
                assert init[:8] == struct.pack("<II", len(init), 1)
                assert init[24:] == suffix
                assert init[8:24] == (bytes(range(16)) if scenario == "success" else b"AlphaWire PTP IP")
                ack = struct.pack("<III", 12, 2, 77)
                command.sendall(ack[:3])
                time.sleep(0.02)
                command.sendall(ack[3:])
                if scenario == "forward":
                    assert command.recv(1) == b""
                else:
                    transfer(server, command, server.accept(3), scenario)
                assert camera.destinations == [("localhost", 15740)] * 2
            assert client.wait(timeout=4) == 0
            if scenario in ("probe", "pin"):
                assert not camera.users and not camera.destinations
            else:
                assert "test" in camera.users
    finally:
        if client.poll() is None:
            client.kill()
            client.wait()
    print("passed", scenario)


with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    listener.listen()
    listener.settimeout(4)
    for scenario in ("probe", "pin", "login", "forward", "success", "loss", "timeout", "reconnect"):
        run(listener, scenario)
