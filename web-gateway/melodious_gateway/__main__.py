"""python -m melodious_gateway: one process, one ASGI worker."""

import logging
import os
import sys

import uvicorn

from .app import create_app
from .config import ConfigError, Settings


def main() -> int:
    if sys.version_info[:2] != (3, 15):
        print("melodious-web-gateway supports Python 3.15.x only", file=sys.stderr)
        return 2
    try:
        settings = Settings.from_env(os.environ)
    except ConfigError as error:
        print(f"configuration error: {error}", file=sys.stderr)
        return 2
    logging.basicConfig(
        level=settings.log_level.upper(),
        format="%(asctime)s %(levelname)s %(name)s: %(message)s",
    )
    uvicorn.run(
        create_app(settings),
        host=settings.listen_host,
        port=settings.listen_port,
        workers=1,
        ws="websockets-sansio",
        ws_max_size=settings.limits.browser_message_max_bytes,
        ws_ping_interval=20.0,
        ws_ping_timeout=20.0,
        ws_per_message_deflate=False,
        proxy_headers=False,
        server_header=False,
        log_level=settings.log_level,
        access_log=False,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
