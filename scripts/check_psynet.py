#!/usr/bin/env python3
"""Check a PsyNet 2 server and its STUN listener without creating a room."""
import argparse
import re
import secrets
import socket
import struct


def exchange(host, port, payload):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(3)
        sock.connect((host, port))
        sock.send(payload)
        try:
            reply = sock.recv(2048)
            prefix = b"PSYRELAY1|LIST_CHALLENGE|"
            if reply.startswith(prefix):
                token = reply[len(prefix):]
                if not re.fullmatch(rb"[0-9]{1,20}-[0-9]{1,20}", token):
                    raise SystemExit("Invalid directory challenge")
                sock.send(payload + b"|" + token)
                reply = sock.recv(2048)
            return reply
        except OSError:
            return b""


def check(host, port, wanted):
    if not exchange(host, port, b"PSYRELAY1|STATS").startswith(b"PSYRELAY1|STATS|"):
        raise SystemExit(f"No answer from {host}:{port}. Check the server and that UDP {port} is open")
    print("Directory reachable")
    reply = exchange(host, port, b"PSYRELAY1|GAMES").decode("utf-8", "replace")
    if not reply.startswith("PSYRELAY1|GAMES|"):
        raise SystemExit("This server is older than psynet-server 1.0 and lists only Psychonauts rooms")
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
    reply = exchange(host, 3478, request)
    if reply[:2] != b"\x01\x01" or reply[4:20] != request[4:] or len(reply) <= 20:
        raise SystemExit("No STUN answer. Check the stun container and that UDP 3478 is open")
    print("STUN reachable")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--port", type=int, default=27779)
    parser.add_argument("--game", action="append", help="fail unless the server accepts this game (repeatable)")
    args = parser.parse_args()
    check(args.host, args.port, args.game)
