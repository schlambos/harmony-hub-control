"""Build disposable MPK1 fixtures for the full-system test."""

import json
from pathlib import Path
import struct
import sys


out = Path(sys.argv[1])
manifest = json.loads((Path(__file__).parent / "fixtures/lan-dimmer.json").read_text())
row_manifest = json.loads((Path(__file__).parent / "fixtures/row-commands.json").read_text())
worker = (out / "fixture-worker").read_bytes()


def package(path, executable, metadata):
    encoded = json.dumps(metadata, separators=(",", ":")).encode()
    (out / path).write_bytes(b"MPK1" + struct.pack(">I", len(encoded)) + encoded + executable)


package("valid.mpk", worker, manifest)
package("row-commands.mpk", worker, row_manifest)
package("manifest-bad.mpk", worker, {**manifest, "id": "not-namespaced"})
package("architecture-bad.mpk", b"\x00" * len(worker), manifest)
package("oversize.mpk", b"\x00" * (256 * 1024), manifest)
package("update.mpk", worker, {**manifest, "version": "1.0.1"})
package("no-hello.mpk", (out / "fixture-no-hello").read_bytes(), {**manifest, "version": "1.0.2"})
