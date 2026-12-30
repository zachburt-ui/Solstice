"""Upload a retained application through Solstice's existing chunked HTTP updater."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import time
import urllib.request


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    parser.add_argument("--host", default="solstice.local")
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    bins = Path(__file__).resolve().parents[1] / "Firmware Releases"
    version = re.fullmatch(r"Solstice_(v\d+\.\d+(?:\.\d+)?)_.+\.application\.bin", binary.name)
    if not version or binary.parent != bins / version.group(1):
        raise ValueError("Use a retained application under Firmware Releases/<version>")
    stem = str(binary)[:-len(".application.bin")]
    manifest = json.loads(Path(stem + ".manifest.json").read_text(encoding="utf-8-sig"))
    image = binary.read_bytes()
    if hashlib.sha256(image).hexdigest() != manifest["binary_sha256"] or len(image) != manifest["binary_bytes"]:
        raise ValueError("Retained image does not match its manifest")
    info = Path(stem + ".image-info.txt").read_text(encoding="utf-8-sig")
    identity = re.search(r"ELF file SHA256: ([0-9a-f]{64})", info).group(1)
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    base = "http://" + args.host

    def request(path, body=None, token=""):
        data = None if body is None else json.dumps(body).encode()
        req = urllib.request.Request(base + path, data=data, headers={
            "Content-Type": "application/json", "X-Solstice-Update": token,
        })
        with opener.open(req, timeout=10) as response:
            return json.load(response)

    def version(value):
        match = re.fullmatch(r"v(\d+)\.(\d+)\.(\d+)", value)
        if not match:
            raise ValueError("Unrecognized version: " + value)
        return tuple(map(int, match.groups()))

    before = request("/api/v1/health")
    if before.get("board") != "Waveshare ESP32-S3-POE-ETH-8DI-8RO":
        raise ValueError("Unexpected target board")
    if version(manifest["version"]) <= version(before["version"]):
        raise ValueError("This uploader requires a newer retained version")
    print("Uploading", manifest["version"], "over", before["version"], "to", args.host, flush=True)
    token = ""
    finish_requested = False
    try:
        session = request("/api/v1/firmware/start", {"size": len(image)})
        token = session["token"]
        chunk_size = min(int(session["chunk_bytes"]), 4096)
        if chunk_size < 1:
            raise ValueError("Invalid chunk size")
        milestone = 0
        for offset in range(0, len(image), chunk_size):
            chunk = image[offset:offset + chunk_size]
            result = request("/api/v1/firmware/chunk", {
                "offset": offset, "data": base64.b64encode(chunk).decode(),
            }, token)
            if result.get("received") != offset + len(chunk):
                raise ValueError("Chunk acknowledgement mismatch")
            percent = (offset + len(chunk)) * 100 // len(image)
            if percent >= milestone:
                print(str(percent) + "%", flush=True)
                milestone += 10
        finish_requested = True
        result = request("/api/v1/firmware/finish", {}, token)
        if result.get("image_id") != identity:
            raise ValueError("Accepted image identity does not match retained ELF identity")
        print("Image accepted; checking restarted firmware", flush=True)
    except Exception:
        # Once finish is submitted its response may be lost during reboot.
        # Do not abort or automatically repeat an installation in that state.
        if token and not finish_requested:
            try:
                request("/api/v1/firmware/abort", {}, token)
            except Exception as abort_error:
                print("Abort was not confirmed:", abort_error, flush=True)
        raise
    deadline = time.monotonic() + 75
    last_error = None
    while time.monotonic() < deadline:
        time.sleep(2)
        try:
            health = request("/api/v1/health")
            if (health.get("image_id") == identity
                    and health.get("boot_id") != before.get("boot_id")
                    and health.get("version") == manifest["version"]):
                print(json.dumps({key: health.get(key) for key in
                    ("version", "image_id", "boot_id", "uptime_s", "ota", "memory")}), flush=True)
                return
        except Exception as error:
            last_error = str(error)
    raise RuntimeError("Upload accepted, but restarted image not confirmed: " + str(last_error))


if __name__ == "__main__":
    main()
