# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only checks for the PC-side files used by guided updates and Connect."""

from __future__ import annotations

import hashlib
from pathlib import Path

from . import update

INCOMPLETE = (
    "The PC app has missing or damaged OpenDJI files. "
    "Download the latest release and extract the entire ZIP into a new folder."
)

# Check files, not just directories. Never import or run a helper to test for it.
REQUIRED = (
    "tools/root/vendor_push.py",
    "tools/duml/duml/__init__.py",
    "tools/duml/duml/client.py",
    "tools/duml/duml/transport.py",
    "tools/duml/duml/frame.py",
    "tools/duml/duml/payload.py",
)


def complete(root: str | Path, layout: update.Layout | None = None) -> bool:
    """Fail closed on an unresolved path. A Portable app must ship its own files."""
    if not root:  # Path("") would silently select the current working directory.
        return False
    try:
        folder = Path(root).resolve(strict=True)
        layout = layout or update.detect_layout()
        manifest = None
        if layout.kind == "portable":
            # A local, unlisted copy must not mask a broken release. This is a
            # consistency check, not a substitute for the updater's signature check.
            if folder != (layout.target / "opendji").resolve(strict=True):
                return False
            listing = layout.target / update.FILES_NAME
            if not listing.is_file() or listing.is_symlink():
                return False
            manifest = update.parse_files(listing.read_text(encoding="utf-8"))
        for rel in REQUIRED:
            path = folder / rel
            if not path.is_file() or path.resolve(strict=True) != path:
                return False
            if not 0 < path.stat().st_size <= 4 * 1024 * 1024:
                return False
            if manifest is not None:
                expected = manifest.get("opendji/" + rel)
                if not expected or hashlib.sha256(path.read_bytes()).hexdigest() != expected:
                    return False
    except (OSError, ValueError, RuntimeError, update.UpdateError):
        return False
    return True
