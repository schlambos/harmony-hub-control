#!/bin/sh
# Run the web gateway's tests in a throwaway python:3.15-slim container.
# Nothing is installed on the host: the repository is mounted read-only (the
# UI tests read the web app's sources in tools/webui-sim/) and the pinned
# dependencies go into a virtualenv inside the container.
#
#   sh web-gateway/scripts/test-in-docker.sh            # all tests
#   sh web-gateway/scripts/test-in-docker.sh -k holds   # extra pytest arguments
#
# PYTHON_IMAGE overrides the image; PIP_CACHE (a host directory) speeds up reruns.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
REPO=$(CDPATH= cd -- "$HERE/.." && pwd)
IMAGE=${PYTHON_IMAGE:-python:3.15-slim}
CACHE_ARGS=""
if [ -n "${PIP_CACHE:-}" ]; then
  mkdir -p "$PIP_CACHE"
  CACHE_ARGS="-v $PIP_CACHE:/pip-cache -e PIP_CACHE_DIR=/pip-cache"
fi
# shellcheck disable=SC2086
exec docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 \
  $CACHE_ARGS -v "$REPO:/repo:ro" -w /repo/web-gateway "$IMAGE" sh -c '
    python -m venv /tmp/venv &&
    /tmp/venv/bin/pip install -q --disable-pip-version-check --only-binary=:all: -r requirements-test.txt &&
    /tmp/venv/bin/python -VV &&
    /tmp/venv/bin/python -m pytest "$@"' sh "$@"
