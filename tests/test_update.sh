#!/usr/bin/env bash
# Tests ./psynet against a local copy of the repository.
#   tests/test_update.sh          with stand-ins for docker and python3
#   tests/test_update.sh --real   with Docker. Stops and replaces a running PsyNet server.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
real=0; [ "${1:-}" = --real ] && real=1
cleanup() {
    [ $real = 1 ] && [ -d "$work/server" ] && (cd "$work/server" && docker compose down) || true
    rm -rf "$work"
}
trap cleanup EXIT
export HOME="$work/home" GIT_CONFIG_NOSYSTEM=1
mkdir -p "$HOME"
git config --global user.name test
git config --global user.email test@example.invalid
git config --global core.autocrlf false
git config --global init.defaultBranch main

# The "GitHub" side: this folder's files, released as v2.0.5.
mkdir "$work/origin"
(cd "$repo" && git ls-files -z --cached --others --exclude-standard | xargs -0 cp --parents -t "$work/origin")
cd "$work/origin"
chmod +x psynet
git init -q && git add -A && git update-index --chmod=+x psynet && git commit -qm base && git tag v2.0.5
release() { git -C "$work/origin" commit -qam "$1" && git -C "$work/origin" tag "$1"; }

git clone -q "$work/origin" "$work/server"
cd "$work/server"

if [ $real = 0 ]; then
    mkdir "$work/bin"
    # Fails like Docker would for the broken releases below, and logs what it was asked.
    cat >"$work/bin/docker" <<'STUB'
#!/usr/bin/env bash
echo "$*" >>"$DOCKER_LOG"
case "$*" in
    "compose config --images") echo psynet-directory; echo psynet-stun ;;
    "compose build"*) ! grep -q '^RUN false' docker/Dockerfile.server ;;
    "compose up"*) ! grep -q '^ENTRYPOINT \["false"\]' docker/Dockerfile.server ;;
esac
STUB
    printf '#!/bin/sh\nexit "${CHECK_RESULT:-0}"\n' >"$work/bin/python3"
    chmod +x "$work/bin/"*
    export PATH="$work/bin:$PATH" DOCKER_LOG="$work/docker.log"
    touch "$DOCKER_LOG"
else
    docker compose up -d --build --wait --wait-timeout 90
fi

expect() { # <exit code> <text in the output> <command...>
    local want=$1 text=$2 got=0 out; shift 2
    out=$("$@" 2>&1) || got=$?
    echo "--- $*"; echo "$out" | tail -n 8
    [ "$got" = "$want" ] || { echo "FAIL: exit code $got, wanted $want"; exit 1; }
    [[ "$out" == *"$text"* ]] || { echo "FAIL: no \"$text\" in the output"; exit 1; }
}
at() {
    [ "$(git describe --tags)" = "$1" ] && [ "$(git branch --show-current)" = main ] \
        || { echo "FAIL: at $(git describe --tags), wanted $1"; exit 1; }
    git diff --quiet HEAD -- || { echo "FAIL: files were left changed"; exit 1; }
    if [ $real = 1 ]; then python3 scripts/check_psynet.py 127.0.0.1; fi
}

expect 0 "v2.0.5 is up to date" ./psynet check
expect 0 "v2.0.5 is up to date" ./psynet update

# Tags that aren't plain releases are ignored.
git -C "$work/origin" tag v9.0.0-beta
expect 0 "up to date" ./psynet check

# v2.0.10 is newer than v2.0.9, whatever their order as text.
echo "# a" >>"$work/origin/README.md"; release v2.0.9
echo "# b" >>"$work/origin/README.md"; release v2.0.10
expect 0 "v2.0.10 is available. You have v2.0.5" ./psynet check
expect 0 "Nothing was changed" ./psynet update </dev/null
at v2.0.5

echo "# mine" >>README.md
expect 1 "changed on this server" ./psynet update --yes
git checkout -q README.md

# Settings and bans aren't part of the repository, and must survive.
echo "PSYNET_NAME=Mine" >.env
echo "203.0.113.9" >admin/banned-ips.txt
expect 0 "v2.0.10 is running" ./psynet update --yes
at v2.0.10
grep -q Mine .env && grep -q 203.0.113.9 admin/banned-ips.txt

# A release that can't be built never touches the running server.
cp "$work/origin/docker/Dockerfile.server" "$work/good"
echo "RUN false" >>"$work/origin/docker/Dockerfile.server"; release v2.0.11
[ $real = 1 ] || : >"$DOCKER_LOG"
expect 1 "v2.0.10 is still in use" ./psynet update --yes
at v2.0.10
if [ $real = 0 ] && grep -q "compose up" "$DOCKER_LOG"; then echo "FAIL: restarted after a failed build"; exit 1; fi

# A release that doesn't start is undone, and a major one comes with a warning.
cp "$work/good" "$work/origin/docker/Dockerfile.server"
echo 'ENTRYPOINT ["false"]' >>"$work/origin/docker/Dockerfile.server"; release v3.0.0
expect 1 "This is a major update" ./psynet update --yes
at v2.0.10

cp "$work/good" "$work/origin/docker/Dockerfile.server"; release v3.0.1
if [ $real = 0 ]; then
    CHECK_RESULT=1 expect 1 "v2.0.10 is still in use" ./psynet update --yes
    at v2.0.10
fi
expect 0 "v3.0.1 is running" ./psynet update --yes
at v3.0.1

# History that was rewritten on GitHub is refused.
git -C "$work/origin" checkout -q --orphan other
git -C "$work/origin" commit -qm rewritten; git -C "$work/origin" tag v4.0.0
expect 1 "v3.0.1 is still in use" ./psynet update --yes
at v3.0.1

# The login message can be turned on twice, and off, without harming the file.
echo "export KEEP=1" >"$HOME/.profile"
expect 0 "Done" ./psynet login-message on
expect 0 "Done" ./psynet login-message on
[ "$(grep -c 'psynet login;' "$HOME/.profile")" = 1 ]
(cd / && expect 0 "Usage" bash -c '. "$HOME/.profile" && psynet help')
expect 0 "is off" ./psynet login-message off
[ "$(cat "$HOME/.profile")" = "export KEEP=1" ]

# With no connection, logging in stays quiet.
git remote set-url origin "$work/missing"
expect 1 "Can't reach GitHub" ./psynet check
expect 0 "" ./psynet login
echo "All update tests passed"
