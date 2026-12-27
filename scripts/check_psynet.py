#!/usr/bin/env python3
"""Check a PsyNet 2 server and its STUN listener without creating a room."""
import argparse
import re
import secrets
import socket
import struct


def exchange(host, port, payload, retries=3, timeout=1.5):
    prefix = b"PSYRELAY1|LIST_CHALLENGE|"
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(timeout)
        sock.connect((host, port))
        for _ in range(retries):
            try:
                sock.send(payload)
                reply = sock.recv(2048)
            except OSError:
                continue
            if not reply.startswith(prefix):
                return reply
            token = reply[len(prefix):]
            if not re.fullmatch(rb"[0-9]{1,20}-[0-9]{1,20}", token):
                raise SystemExit("Invalid directory challenge")
            answered_payload = payload + b"|" + token
            for _ in range(retries):
                try:
                    sock.send(answered_payload)
                    return sock.recv(2048)
                except OSError:
                    continue
            return b""
    return b""


def valid_port(value):
    port = int(value)
    if not 1 <= port <= 65535:
        raise argparse.ArgumentTypeError("port must be between 1 and 65535")
    return port


def check(host, port, stun_port, wanted):
    if not exchange(host, port, b"PSYRELAY1|STATS").startswith(b"PSYRELAY1|STATS|"):
        raise SystemExit(f"No answer from {host}:{port}. Check the server and that UDP {port} is open")
    print("Directory reachable")
    reply = exchange(host, port, b"PSYRELAY1|GAMES").decode("utf-8", "replace")
    if not reply.startswith("PSYRELAY1|GAMES|"):
        raise SystemExit("This server is too old. Update it to the current psynet-server")
    served = [entry.split(":")[0] for entry in reply.split("|")[2:]]
    print("Games: " + ", ".join(served))
    for game in wanted or served:
        if game not in served:
            raise SystemExit(f"This server doesn't accept {game}. Add it to PSYNET_GAMES")
        if not exchange(host, port, f"PSYRELAY1|LIST3|{game}".encode()).startswith(
            (b"PSYRELAY1|LIST_END|", b"PSYRELAY1|LOBBY|")
        ):
            raise SystemExit(f"No room list for {game}")
        print(f"{game} room list works")
    request = struct.pack("!HHI", 1, 0, 0x2112A442) + secrets.token_bytes(12)
    reply = exchange(host, stun_port, request)
    if reply[:2] != b"\x01\x01" or reply[4:20] != request[4:] or len(reply) <= 20:
        raise SystemExit(f"No STUN answer on UDP {stun_port}. Check the stun container and that UDP {stun_port} is open")
    print("STUN reachable")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--port", type=valid_port, default=27779)
    parser.add_argument("--stun-port", type=valid_port, default=3478)
    parser.add_argument("--game", action="append", help="fail unless the server accepts this game (repeatable)")
    args = parser.parse_args()
    check(args.host, args.port, args.stun_port, args.game)
