# syntax=docker/dockerfile:1

ARG PYTHON_IMAGE=python:3.15-slim

FROM ${PYTHON_IMAGE} AS ui-build
ENV PYTHONDONTWRITEBYTECODE=1
WORKDIR /src/web-gateway

COPY web-gateway/melodious_gateway/ /src/web-gateway/melodious_gateway/
COPY web-gateway/ui/ /src/web-gateway/ui/
COPY web-gateway/LICENSE /src/web-gateway/LICENSE
COPY tools/webui-sim/public/ /src/tools/webui-sim/public/
COPY third_party/material-icons/LICENSE /src/third_party/material-icons/LICENSE
COPY LICENSE /src/LICENSE

RUN python -c "import sys; assert sys.version_info[:2] == (3, 15)"     && python -m melodious_gateway.webui stage /staged-ui

FROM ${PYTHON_IMAGE} AS runtime
ARG SOURCE_URL=""
ARG VCS_REF="working-tree"
ARG IMAGE_VERSION="0.1.0-test.1"

LABEL org.opencontainers.image.title="Melodious web gateway"       org.opencontainers.image.description="Optional browser remote with one shared HBus connection to a Harmony Hub"       org.opencontainers.image.authors="donpablo1010"       org.opencontainers.image.source="${SOURCE_URL}"       org.opencontainers.image.revision="${VCS_REF}"       org.opencontainers.image.version="${IMAGE_VERSION}"

ENV PYTHONDONTWRITEBYTECODE=1     PYTHONUNBUFFERED=1     PIP_DISABLE_PIP_VERSION_CHECK=1     LISTEN_HOST=0.0.0.0     LISTEN_PORT=8090     WEB_UI=auto     WEB_UI_DIR=/opt/melodious/ui

WORKDIR /app
COPY web-gateway/requirements.txt /tmp/gateway-requirements.txt
RUN python -m pip install --no-cache-dir --only-binary=:all: -r /tmp/gateway-requirements.txt     && rm /tmp/gateway-requirements.txt

RUN groupadd --gid 10001 gateway     && useradd --uid 10001 --gid 10001 --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin gateway

COPY --from=ui-build /staged-ui/ /opt/melodious/ui/
COPY web-gateway/melodious_gateway/ /app/melodious_gateway/
COPY web-gateway/LICENSE /app/GATEWAY-LICENSE
COPY web-gateway/PROVENANCE.md /app/PROVENANCE.md
COPY LICENSE /app/UPSTREAM-LICENSE

RUN python -c "import sys; from pathlib import Path; from melodious_gateway.webui import load_staged; import fastapi, uvicorn, httpx, websockets; assert sys.version_info[:2] == (3, 15); assert load_staged(Path('/opt/melodious/ui')); print('Python 3.15 dependencies and staged UI verified')"

USER 10001:10001
EXPOSE 8090

HEALTHCHECK --interval=30s --timeout=5s --start-period=20s --retries=3     CMD ["python", "-c", "import urllib.request; urllib.request.urlopen('http://127.0.0.1:8090/healthz', timeout=2).close()"]

ENTRYPOINT ["python", "-m", "melodious_gateway"]
