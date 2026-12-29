#!/usr/bin/env python3
"""PsyNet 2 server administration helper (stdlib-only).

Manages live hot-reloaded IP banlists and username/room blocklists in
admin/, and shows the live rooms of each game on a server.

Examples:
    python3 scripts/psynet_admin.py ban-ip 203.0.113.42 "griefing"
    python3 scripts/psynet_admin.py unban-ip 203.0.113.42
    python3 scripts/psynet_admin.py block-name badword
    python3 scripts/psynet_admin.py list
    python3 scripts/psynet_admin.py status
    python3 scripts/psynet_admin.py status relay.example.com:27779
"""

from __future__ import annotations

import argparse
import datetime
import ipaddress
import os
import re
import stat
import tempfile
import socket
import sys
import unicodedata
from pathlib import Path

DEFAULT_PORT = 27779
UDP_TIMEOUT_SEC = 2.0


def default_admin_dir() -> Path:
    if directory := os.environ.get("PSYNET_ADMIN_DIR"):
        return Path(directory).expanduser().resolve()
    return Path(__file__).resolve().parent.parent / "admin"


def write_policy(path: Path, lines: list[str]) -> None:
    # The container runs as its own user, so it needs read access to these files.
    mode = stat.S_IMODE(path.stat().st_mode) if path.exists() else 0o644
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                                     dir=path.parent, delete=False) as stream:
        temporary = Path(stream.name)
        try:
            os.chmod(temporary, mode)
            stream.writelines(line + "\n" for line in lines)
        except BaseException:
            stream.close()
            temporary.unlink(missing_ok=True)
            raise
    try:
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def plain(text: str) -> str:
    """Leaves out control characters, so a server's names can't change what the terminal shows."""
    return "".join(c for c in text if c.isprintable())


def parse_ban(text: str) -> str:
    """An IPv4 address, or a range such as 203.0.113.0/24. Raises ValueError for anything else."""
    text = text.strip()
    if "/" not in text:
        return str(ipaddress.IPv4Address(text))
    network = ipaddress.IPv4Network(text, strict=False)
    if network.prefixlen < 8:
        raise ValueError("range too large")
    return str(network)


def parse_ip_line(line: str) -> str:
    body = line.split("#", 1)[0].strip()
    if not body:
        return ""
    entry = body.split()[0]
    try:
        return parse_ban(entry)  # the way the server reads it, so 203.0.113.42/24 matches 203.0.113.0/24
    except ValueError:
        return entry


def read_lines(path: Path) -> list[str]:
    if not path.exists():
        return []
    return path.read_text(encoding="utf-8", errors="replace").splitlines()


def cmd_ban_ip(admin_dir: Path, ip_raw: str, reason_parts: list[str]) -> int:
    try:
        ip = parse_ban(ip_raw)
    except ValueError:
        print(f"Error: '{ip_raw}' is not an IPv4 address or a range such as 203.0.113.0/24.", file=sys.stderr)
        return 1

    admin_dir.mkdir(parents=True, exist_ok=True)
    ban_file = admin_dir / "banned-ips.txt"
    existing = read_lines(ban_file)
    for line in existing:
        if parse_ip_line(line) == ip:
            print(f"IP {ip} is already in {ban_file}.")
            return 0

    reason = " ".join(" ".join(reason_parts).split())[:160]
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")
    entry = f"{ip} # {reason} ({stamp})" if reason else f"{ip} # added {stamp}"

    write_policy(ban_file, [*existing, entry])

    print(f"Banned {ip} in {ban_file} (relay hot-reloads within 5 seconds).")
    return 0


def cmd_unban_ip(admin_dir: Path, ip_raw: str) -> int:
    target = ip_raw.strip()
    try:
        target = parse_ban(target)
    except ValueError:
        pass

    ban_file = admin_dir / "banned-ips.txt"
    if not ban_file.exists():
        print(f"No banlist file found at {ban_file}.")
        return 1

    lines = read_lines(ban_file)
    kept: list[str] = []
    removed = 0
    for line in lines:
        if parse_ip_line(line) == target:
            removed += 1
        else:
            kept.append(line)

    if removed == 0:
        print(f"IP {target} was not found in {ban_file}.")
        return 1

    write_policy(ban_file, kept)
    print(f"Unbanned {target} ({removed} entry removed; relay hot-reloads within 5 seconds).")
    return 0


def cmd_block_name(admin_dir: Path, word_parts: list[str]) -> int:
    word = " ".join(word_parts).strip()
    ascii_alnum = sum(ch.isascii() and ch.isalnum() for ch in unicodedata.normalize("NFKD", word))
    if len(word) < 2 or len(word) > 100 or word.startswith("#") or not word.isprintable() or ascii_alnum < 2:
        print(
            "Error: enter 2 to 100 printable characters with at least 2 Latin/ASCII letters or digits and no leading #.",
            file=sys.stderr,
        )
        return 1

    admin_dir.mkdir(parents=True, exist_ok=True)
    block_file = admin_dir / "blocked-names.txt"
    existing = read_lines(block_file)
    lower_existing = {
        line.strip().lower()
        for line in existing
        if line.strip() and not line.lstrip().startswith("#")
    }
    if word.lower() in lower_existing:
        print(f"'{word}' is already in {block_file}.")
        return 0

    write_policy(block_file, [*existing, word])

    print(f"Added '{word}' to {block_file} (relay hot-reloads within 5 seconds).")
    return 0


def cmd_unblock_name(admin_dir: Path, word_parts: list[str]) -> int:
    word = " ".join(word_parts).strip()
    if not word:
        print("Error: specify a word or phrase to unblock.", file=sys.stderr)
        return 1

    block_file = admin_dir / "blocked-names.txt"
    if not block_file.exists():
        print(f"No blocklist file found at {block_file}.")
        return 1

    target = word.lower()
    lines = read_lines(block_file)
    kept: list[str] = []
    removed = 0
    for line in lines:
        stripped = line.strip()
        if stripped and not stripped.startswith("#") and stripped.lower() == target:
            removed += 1
        else:
            kept.append(line)

    if removed == 0:
        print(f"'{word}' was not found in {block_file}.")
        return 1

    write_policy(block_file, kept)
    print(f"Removed '{word}' from {block_file} ({removed} entry removed; relay hot-reloads within 5 seconds).")
    return 0


def parse_room_code_line(line: str) -> str:
    body = line.split("#", 1)[0].strip()
    if not body:
        return ""
    return body.split()[0]


def cmd_close_room(admin_dir: Path, code_raw: str, reason_parts: list[str]) -> int:
    code = code_raw.strip()
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", code):
        print(f"Error: '{code_raw}' is not a valid room code (1-32 ASCII letters, digits, '_' or '-').", file=sys.stderr)
        return 1

    admin_dir.mkdir(parents=True, exist_ok=True)
    closed_file = admin_dir / "closed-rooms.txt"
    existing = read_lines(closed_file)
    for line in existing:
        if parse_room_code_line(line) == code:
            print(f"Room {code} is already in {closed_file}.")
            return 0

    reason = " ".join(" ".join(reason_parts).split())[:160]
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")
    entry = f"{code} # {reason} ({stamp})" if reason else f"{code} # closed {stamp}"

    write_policy(closed_file, [*existing, entry])
    print(f"Closed room {code} in {closed_file} (relay hot-reloads within 5 seconds).")
    return 0


def cmd_reopen_room(admin_dir: Path, code_raw: str) -> int:
    code = code_raw.strip()
    closed_file = admin_dir / "closed-rooms.txt"
    if not closed_file.exists():
        print(f"No closed-rooms file found at {closed_file}.")
        return 0

    existing = read_lines(closed_file)
    kept = [line for line in existing if parse_room_code_line(line) != code]
    removed = len(existing) - len(kept)
    if removed == 0:
        print(f"Room {code} was not found in {closed_file}.")
        return 0

    write_policy(closed_file, kept)
    print(f"Reopened room {code} in {closed_file} ({removed} entry removed; relay hot-reloads within 5 seconds).")
    return 0


def cmd_list(admin_dir: Path) -> int:
    ban_file = admin_dir / "banned-ips.txt"
    block_file = admin_dir / "blocked-names.txt"
    closed_file = admin_dir / "closed-rooms.txt"

    bans = [line.strip() for line in read_lines(ban_file) if parse_ip_line(line)]
    blocks = [
        line.strip()
        for line in read_lines(block_file)
        if line.strip() and not line.lstrip().startswith("#")
    ]
    closed = [line.strip() for line in read_lines(closed_file) if parse_room_code_line(line)]

    print(f"Banned IPs ({len(bans)}) [{ban_file}]:")
    if bans:
        for entry in bans:
            print(f"  - {entry}")
    else:
        print("  (none)")

    print()
    print(f"Blocked Names ({len(blocks)}) [{block_file}]:")
    if blocks:
        for entry in blocks:
            print(f"  - {entry}")
    else:
        print("  (none)")

    print()
    print(f"Closed Rooms ({len(closed)}) [{closed_file}]:")
    if closed:
        for entry in closed:
            print(f"  - {entry}")
    else:
        print("  (none)")
    return 0


UDP_RETRIES = 3


def parse_host_port(target: str) -> tuple[str, int]:
    if target.startswith("["):
        raise ValueError("IPv6 targets are not supported (server is IPv4-only)")
    if ":" in target:
        host, port_s = target.rsplit(":", 1)
        try:
            port = int(port_s)
        except ValueError as exc:
            raise ValueError(f"invalid port '{port_s}'") from exc
        if not 1 <= port <= 65535:
            raise ValueError(f"port {port} out of range (1-65535)")
        return host or "127.0.0.1", port
    return target or "127.0.0.1", DEFAULT_PORT


def send_and_recv(sock: socket.socket, payload: bytes, retries: int = UDP_RETRIES) -> bytes:
    for _ in range(retries):
        try:
            sock.send(payload)
            return sock.recv(4096)
        except OSError:
            continue
    return b""


def query_list(sock: socket.socket, command: str) -> list[dict[str, str]]:
    base_request = f"PSYRELAY1|{command}".encode("utf-8")
    best_rooms: list[dict[str, str]] = []
    for _ in range(UDP_RETRIES):
        rooms: list[dict[str, str]] = []
        seen_codes: set[str] = set()
        request = base_request
        answered_challenge = False
        need_send = True
        complete = False
        while True:
            if need_send:
                try:
                    sock.send(request)
                except OSError:
                    break
                need_send = False
            try:
                data = sock.recv(4096)
            except OSError:
                break
            text = plain(data.decode("utf-8", errors="replace"))
            parts = text.split("|")
            if len(parts) < 2 or parts[0] != "PSYRELAY1":
                continue
            if not answered_challenge and len(parts) == 3 and parts[1] == "LIST_CHALLENGE":
                if re.fullmatch(r"[0-9]{1,20}-[0-9]{1,20}", parts[2]):
                    request = f"PSYRELAY1|{command}|{parts[2]}".encode("ascii")
                    answered_challenge = True
                    need_send = True
                    continue
                break
            if parts[1] == "LOBBY" and len(parts) >= 12:
                if parts[2] not in seen_codes:
                    seen_codes.add(parts[2])
                    rooms.append(
                        {
                            "code": parts[2],
                            "players": parts[5],
                            "max_players": parts[6],
                            "gamemode": parts[7],
                            "level": parts[8],
                            "host": parts[9],
                            "password": "yes" if parts[10] == "1" else "no",
                            "name": parts[11],
                            "version": parts[12] if len(parts) > 12 else "",
                        }
                    )
            elif parts[1] == "LIST_END":
                expected = int(parts[2]) if len(parts) >= 3 and parts[2].isdigit() else None
                if expected is None or len(rooms) == expected:
                    complete = True
                break
        if complete:
            return rooms
        if len(rooms) > len(best_rooms):
            best_rooms = rooms
    return best_rooms


def query_games(sock: socket.socket) -> list[list[str]]:
    """Returns [game, public rooms, all rooms, room limit] for each game, or [] if there was no answer."""
    request = b"PSYRELAY1|GAMES"
    for _ in range(2):
        data = send_and_recv(sock, request)
        if not data:
            break
        parts = plain(data.decode("utf-8", errors="replace")).split("|")
        if parts[:2] == ["PSYRELAY1", "GAMES"]:
            return [fields for entry in parts[2:] if len(fields := entry.split(":")) == 4]
        if parts[:2] != ["PSYRELAY1", "LIST_CHALLENGE"] or len(parts) != 3:
            break
        if not re.fullmatch(r"[0-9]{1,20}-[0-9]{1,20}", parts[2]):
            break
        request = f"PSYRELAY1|GAMES|{parts[2]}".encode("ascii")
    return []


def format_uptime(sec: int) -> str:
    days, rem = divmod(max(0, sec), 86400)
    hours, rem = divmod(rem, 3600)
    mins, secs = divmod(rem, 60)
    if days:
        return f"{days}d {hours}h {mins}m {secs}s"
    if hours:
        return f"{hours}h {mins}m {secs}s"
    return f"{mins}m {secs}s"


def cmd_status(target: str) -> int:
    try:
        host, port = parse_host_port(target)
    except ValueError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    try:
        ip = socket.gethostbyname(host)
    except OSError as exc:
        print(f"Error: could not resolve '{host}': {exc}", file=sys.stderr)
        return 1

    addr = (ip, port)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(UDP_TIMEOUT_SEC)
        sock.connect(addr)
        data = send_and_recv(sock, b"PSYRELAY1|STATS")
        if not data:
            print(f"Error: no response from {host} ({ip}:{port}).", file=sys.stderr)
            return 1

        reply = plain(data.decode("utf-8", errors="replace"))
        parts = reply.split("|")
        if len(parts) < 9 or parts[0] != "PSYRELAY1" or parts[1] != "STATS":
            print(f"Unexpected STATS reply: {reply}")
            return 1

        uptime_sec = int(parts[2]) if parts[2].isdigit() else 0
        public_rooms = parts[3]
        total_rooms = parts[4]
        active_routes = parts[5]
        relayed_pkts = parts[6]
        max_rooms = parts[7]
        server_label = parts[8] or "(unnamed)"
        motd = parts[9] if len(parts) >= 10 else ""

        print(f"Relay: {server_label} ({ip}:{port})")
        if motd:
            print(f"MOTD:  {motd}")
        print(
            f"Stats: uptime={format_uptime(uptime_sec)} | "
            f"rooms={public_rooms} public / {total_rooms} total (max {max_rooms}) | "
            f"relayed_routes={active_routes} | relayed_packets={relayed_pkts}"
        )

        games = query_games(sock)
        if not games:
            print("Error: the server didn't send its game list. Update it to the current psynet-server.", file=sys.stderr)
            return 1
        for game, listed, total, limit in games:
            print(f"\n{game}: {listed} public / {total} total (max {limit})")
            for r in query_list(sock, f"LIST3|{game}"):
                pw = " [PW]" if r["password"] == "yes" else ""
                version = f" | Version: {r['version']}" if r["version"] else ""
                print(
                    f"  - {r['code']} | {r['name']}{pw} | "
                    f"Host: {r['host']} | {r['players']}/{r['max_players']} | "
                    f"Mode: {r['gamemode']} | Level: {r['level']}{version}"
                )
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="PsyNet 2 relay server admin helper (stdlib-only)."
    )
    parser.add_argument(
        "--admin-dir",
        type=Path,
        default=default_admin_dir(),
        help="Path to admin banlist/blocklist directory (default: admin).",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_ban = sub.add_parser("ban-ip", help="Append an IP address to banned-ips.txt")
    p_ban.add_argument("ip", help="IPv4 address or range to ban, such as 203.0.113.42 or 203.0.113.0/24")
    p_ban.add_argument("reason", nargs="*", help="Optional reason comment")

    p_unban = sub.add_parser("unban-ip", help="Remove an IP address from banned-ips.txt")
    p_unban.add_argument("ip", help="IPv4 address or range to unban")

    p_block = sub.add_parser("block-name", help="Append a word or phrase to blocked-names.txt")
    p_block.add_argument("word", nargs="+", help="Word or phrase to block in room/host names")

    p_unblock = sub.add_parser("unblock-name", help="Remove a word or phrase from blocked-names.txt")
    p_unblock.add_argument("word", nargs="+", help="Word or phrase to remove from blocked-names.txt")

    p_close = sub.add_parser("close-room", help="Close a room code and block it from re-registering")
    p_close.add_argument("code", help="Room code to close (1-32 ASCII letters, digits, '_' or '-')")
    p_close.add_argument("reason", nargs="*", help="Optional reason comment")

    p_reopen = sub.add_parser("reopen-room", help="Remove a room code from closed-rooms.txt")
    p_reopen.add_argument("code", help="Room code to reopen")

    sub.add_parser("list", help="Show all banned IPs, blocked names, and closed rooms")

    p_status = sub.add_parser("status", help="Show live stats and public rooms for each game")
    p_status.add_argument(
        "host",
        nargs="?",
        default="127.0.0.1",
        help="Relay host or host:port (default: 127.0.0.1:27779)",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.command == "ban-ip":
        return cmd_ban_ip(args.admin_dir, args.ip, args.reason)
    if args.command == "unban-ip":
        return cmd_unban_ip(args.admin_dir, args.ip)
    if args.command == "block-name":
        return cmd_block_name(args.admin_dir, args.word)
    if args.command == "unblock-name":
        return cmd_unblock_name(args.admin_dir, args.word)
    if args.command == "close-room":
        return cmd_close_room(args.admin_dir, args.code, args.reason)
    if args.command == "reopen-room":
        return cmd_reopen_room(args.admin_dir, args.code)
    if args.command == "list":
        return cmd_list(args.admin_dir)
    if args.command == "status":
        return cmd_status(args.host)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
