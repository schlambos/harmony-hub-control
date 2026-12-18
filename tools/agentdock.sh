#!/bin/sh
# agentdock: run this repo's Docker flows in a rootless Docker slot on unRAID.
#
# Each slot is one non-root user (agentdockN) on unRAID with its own rootless
# Docker daemon. This wrapper is the only way agents reach it: rsync the
# worktree to the slot, run the repo's own scripts there over SSH, pull the
# results back. The production daemon on unRAID is never contacted.
#
#   AGENTDOCK_SLOT=1 tools/agentdock.sh sync
#   AGENTDOCK_SLOT=1 tools/agentdock.sh run -- tools/hub-emu/run.sh
#   AGENTDOCK_SLOT=1 tools/agentdock.sh pull build/kernel6-sprint1/out
#   AGENTDOCK_SLOT=1 tools/agentdock.sh df
#   AGENTDOCK_SLOT=1 tools/agentdock.sh clean
#   AGENTDOCK_SLOT=1 tools/agentdock.sh tunnel
#   AGENTDOCK_SLOT=1 tools/agentdock.sh commit
#
# Slot, host and key can be overridden: AGENTDOCK_SLOT (default 1),
# AGENTDOCK_HOST (default unraid.local), AGENTDOCK_KEY (default
# ~/.ssh/agentdockN_ed25519).
set -eu

SLOT=${AGENTDOCK_SLOT:-1}
HOST=${AGENTDOCK_HOST:-unraid.local}
USER=agentdock$SLOT
KEY=${AGENTDOCK_KEY:-$HOME/.ssh/agentdock${SLOT}_ed25519}
REMOTE_HOME=/mnt/app_data/agentdock/$USER
SOCK=$REMOTE_HOME/run/docker.sock
WT=$(basename "$(pwd)")
REMOTE_WORK=$REMOTE_HOME/work/$WT

SSH="ssh -i $KEY -o IdentitiesOnly=yes $USER@$HOST"
RSYNC_SSH="ssh -i $KEY -o IdentitiesOnly=yes"

remote_env() {
    echo "export HOME=$REMOTE_HOME DOCKER_HOST=unix://$SOCK PATH=$REMOTE_HOME/tools/shims:$REMOTE_HOME/tools/bun-bin:$REMOTE_HOME/tools/node/bin:$REMOTE_HOME/tools/zig:\$PATH OFFICIAL_ZIG=$REMOTE_HOME/tools/zig/zig DL=${DL:-$REMOTE_HOME/kbuild6} BACKUP=${BACKUP:-$REMOTE_HOME/backup} HUB1_BACKUP=${HUB1_BACKUP:-$REMOTE_HOME/hub1-backup} STOCK_ROOTFS_DIR=${STOCK_ROOTFS_DIR:-$REMOTE_HOME/rootfs-pristine} HUBVM_CACHE=${HUBVM_CACHE:-$REMOTE_HOME/hubvm-cache};"
}

cmd=${1:-}
case "$cmd" in
sync)
    # .git is excluded: a worktree's .git file names an absolute Mac path.
    # Use commit (below) when a flow needs a real git repo on the slot.
    $SSH "mkdir -p $REMOTE_WORK"
    rsync -a --delete -e "$RSYNC_SSH" \
        --exclude .git --exclude node_modules --exclude build/zig-cache \
        ./ "$USER@$HOST:$REMOTE_WORK/"
    # Git-ignored inputs the flows need, when present locally (see SETUP notes):
    # re/rootfs-pristine is git-ignored: inside the repo, or beside the
    # worktree at ../re (the workspace layout engine-boot also checks).
    for src in re/rootfs-pristine ../re/rootfs-pristine; do
        if [ -e "$src" ]; then
            rsync -a -e "$RSYNC_SSH" "$src/" "$USER@$HOST:$REMOTE_HOME/rootfs-pristine/"
            break
        fi
    done
    [ -e "$HOME/kbuild6" ] && rsync -a -e "$RSYNC_SSH" "$HOME/kbuild6/" "$USER@$HOST:$REMOTE_HOME/kbuild6/"
    ;;
commit)
    BARE=$REMOTE_HOME/git/$WT.git
    $SSH "mkdir -p $BARE && git init --bare -q $BARE || true"
    BR=$(git branch --show-current); [ -n "$BR" ] || BR=agentdock-head
    GIT_SSH_COMMAND="ssh -i $KEY -o IdentitiesOnly=yes" git push -q "ssh://$USER@$HOST$BARE" "HEAD:refs/heads/$BR"
    $SSH "git -C $BARE symbolic-ref HEAD refs/heads/$BR"
    ;;
run)
    shift
    [ "${1:-}" = "--" ] && shift
    $SSH "cd $REMOTE_WORK && $(remote_env) $*"
    ;;
pull)
    [ -n "${2:-}" ] || { echo "usage: agentdock.sh pull <path-in-worktree>" >&2; exit 2; }
    rsync -a -e "$RSYNC_SSH" "$USER@$HOST:$REMOTE_WORK/$2" "$2"
    ;;
df)
    $SSH "df -h /mnt/app_data; HOME=$REMOTE_HOME DOCKER_HOST=unix://$SOCK docker system df"
    ;;
clean)
    # This slot's daemon only: safe by construction, never production.
    $SSH "HOME=$REMOTE_HOME DOCKER_HOST=unix://$SOCK docker system prune -af --volumes"
    ;;
tunnel)
    ssh -i "$KEY" -o IdentitiesOnly=yes -N \
        -L 8788:127.0.0.1:8788 -L 8789:127.0.0.1:8789 "$USER@$HOST"
    ;;
*)
    echo "usage: AGENTDOCK_SLOT=N $0 {sync|commit|run -- <command>|pull <path>|df|clean|tunnel}" >&2
    exit 2
    ;;
esac
