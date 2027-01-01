#!/usr/bin/env python3
"""Put the inputs of the kernel image in place without a Mac. All of them are pinned by checksum.

Usage: inputs.py firmware DIRECTORY      Raspberry Pi's files, downloaded
       inputs.py apple DIRECTORY IPSW    the kernel, device tree and trust caches from Apple's IPSW
"""
import ctypes
import hashlib
from pathlib import Path
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/prepare"))
import restore
import sources

BUILD = "26B131"


def firmware(inputs):
    """What sources.runtime() fetches, without the sources of the graphics driver."""
    fetch = sources.fetch

    def needed(out, url, expected):
        if out.is_relative_to(inputs / "firmware") or out.name.startswith("tf-a-"):
            return fetch(out, url, expected)
    sources.fetch = needed
    (inputs / "pydeps").mkdir(parents=True, exist_ok=True)
    (inputs / "pydeps/.ready").touch()
    sources.runtime(inputs, intel=False)


def decompress(blob, size, sha):
    decode = ctypes.CDLL("liblzfse.so.1").lzfse_decode_buffer
    decode.restype = ctypes.c_size_t
    decode.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]
    output = ctypes.create_string_buffer(size + 1)
    if decode(output, len(output), blob, len(blob), None) != size:
        raise ValueError("Unexpected LZFSE data length")
    if hashlib.sha256(output[:size]).hexdigest() != sha:
        raise ValueError("Unexpected unpacked Apple image")
    return output[:size]


def apple(inputs, ipsw):
    restore.decompress = decompress     # restore.py uses macOS's library
    with zipfile.ZipFile(ipsw) as archive, tempfile.TemporaryDirectory() as tmp:
        manifest = restore.identity(archive.read("BuildManifest.plist"), BUILD)
        restore.read_components(archive, manifest, Path(tmp))
        target = inputs / "apple"
        target.mkdir(parents=True, exist_ok=True)
        for file in (Path(tmp) / "inputs/apple").iterdir():
            (target / file.name).write_bytes(file.read_bytes())
    (inputs / "reference.json").write_bytes((ROOT / f"tools/prepare/{BUILD}.json").read_bytes())


if __name__ == "__main__":
    {"firmware": firmware, "apple": apple}[sys.argv[1]](*map(Path, sys.argv[2:]))
