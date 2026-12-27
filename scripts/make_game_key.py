#!/usr/bin/env python3
"""Makes the key pair that a game's official releases prove themselves with.

    python scripts/make_game_key.py mygame --repo someone/mygame

The private key goes straight into that repository's GitHub Actions secret PSYNET_RELEASE_KEY, with
GitHub's own tool (gh) if you have it, and otherwise through your clipboard. It's never shown or saved
to a file, so run this again if something goes wrong. The public key is printed, and goes into
games.json and include/psynet/game_registry.h here.

To replace a key, use --number 2, then 3, and so on. CONTRIBUTING.md has the whole order.
"""
from __future__ import annotations

import argparse
import hashlib
import re
import secrets
import shutil
import subprocess
import sys

SECRET = "PSYNET_RELEASE_KEY"

# Ed25519 (RFC 8032), only as much as a public key needs
P = 2**255 - 19
D = -121665 * pow(121666, P - 2, P) % P


def add(a: tuple[int, int, int, int], b: tuple[int, int, int, int]) -> tuple[int, int, int, int]:
    e, f = (a[1] - a[0]) * (b[1] - b[0]) % P, (a[1] + a[0]) * (b[1] + b[0]) % P
    g, h = 2 * a[3] * b[3] * D % P, 2 * a[2] * b[2] % P
    w, x, y, z = f - e, h - g, h + g, f + e
    return w * x % P, y * z % P, x * y % P, w * z % P


def base_point() -> tuple[int, int, int, int]:
    y = 4 * pow(5, P - 2, P) % P
    xx = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    x = pow(xx, (P + 3) // 8, P)
    if (x * x - xx) % P:
        x = x * pow(2, (P - 1) // 4, P) % P
    if x & 1:
        x = P - x
    return x, y, 1, x * y % P


def public_key(private: bytes) -> str:
    digest = bytearray(hashlib.sha512(private).digest()[:32])
    digest[0] &= 248
    digest[31] = digest[31] & 63 | 64
    scalar = int.from_bytes(digest, "little")
    point, total = base_point(), (0, 1, 1, 0)
    while scalar:
        if scalar & 1:
            total = add(total, point)
        point = add(point, point)
        scalar >>= 1
    inverse = pow(total[2], P - 2, P)
    x, y = total[0] * inverse % P, total[1] * inverse % P
    return (y | (x & 1) << 255).to_bytes(32, "little").hex()


def self_check() -> None:
    """The first two examples in RFC 8032, 7.1"""
    for private, public in (
        ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
         "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"),
        ("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
         "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"),
    ):
        if public_key(bytes.fromhex(private)) != public:
            raise SystemExit("This Python works out keys wrongly, so nothing was made")


def clipboard() -> list[str] | None:
    for command in (["clip"], ["pbcopy"], ["wl-copy"], ["xclip", "-selection", "clipboard"]):
        if shutil.which(command[0]):
            return command
    return None


def store(repo: str, value: str) -> None:
    gh = shutil.which("gh")
    if gh:
        done = subprocess.run([gh, "secret", "set", SECRET, "--repo", repo], input=value, text=True)
        if done.returncode == 0:
            print(f"The private key is now the secret {SECRET} in {repo}.")
            return
        print("gh couldn't save it, so use your browser instead.\n")
    copy = clipboard()
    if not copy or not sys.stdin.isatty():
        raise SystemExit("Install gh (https://cli.github.com), run gh auth login, and try again. Nothing was made")
    subprocess.run(copy, input=value, text=True, check=True)
    print(f"""The private key is on your clipboard. Don't paste it anywhere but here:

  1. Open https://github.com/{repo}/settings/secrets/actions/new
  2. Name:   {SECRET}
  3. Secret: paste it
  4. Choose Add secret
""")
    try:
        input("Then press Enter here to clear your clipboard. ")
    finally:
        subprocess.run(copy, input=" ", text=True, check=False)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("game", help="the game's ID in games.json")
    parser.add_argument("--repo", help="the game's GitHub repository, such as someone/mygame")
    parser.add_argument("--number", type=int, default=1, help="1 for the first key, and one more for each new one")
    parser.add_argument("--check", action="store_true", help="only check that keys are worked out right")
    args = parser.parse_args()
    self_check()
    if args.check:
        print("Keys are worked out right")
        return
    if not re.fullmatch(r"[a-z0-9_-]{1,16}", args.game):
        parser.error("the game's ID has 1 to 16 of a-z, 0-9, - and _")
    if not args.repo or not re.fullmatch(r"[A-Za-z0-9-]{1,39}/[A-Za-z0-9._-]{1,100}", args.repo):
        parser.error("--repo needs an owner and a name, such as someone/mygame")
    if not 1 <= args.number <= 65535:
        parser.error("--number goes from 1 to 65535")
    private = secrets.token_bytes(32)
    public = public_key(private)
    store(args.repo, f"{args.number}:{private.hex()}")
    print(f"""
The public key isn't a secret. It goes into two files of psynet-server:

games.json, in the entry of {args.game}:
      "release_keys": [{{"number": {args.number}, "public_key": "{public}"}}]

include/psynet/game_registry.h, in kGameKeys:
    {{"{args.game}", {args.number}, "{public}"}},""")


if __name__ == "__main__":
    main()
