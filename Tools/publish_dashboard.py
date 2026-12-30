"""Sign, compress and publish the Solstice SD dashboard. Profile commands are for legacy firmware only."""
import argparse
import base64
import datetime
import hashlib
import hmac
import http.server
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import socket
import shutil
import ssl
import subprocess
import tempfile
import threading
import time
import urllib.error
import urllib.request
import urllib.parse
import zlib

import win32crypt
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

HOST = "solstice-provision.local"
KEY_STORE = Path(os.environ["LOCALAPPDATA"]) / "SolsticeOpenVPN/provisioner.dpapi"
DIRECT = urllib.request.build_opener(urllib.request.ProxyHandler({}))

class NoSettingsRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None  # Never forward private authentication headers to a redirect target.

SETTINGS_HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoSettingsRedirect())

SETTINGS_OPERATIONS = frozenset(("read", "recover", "initial-migrate", "mig-status", "upload-start", "upload-chunk", "upload-finish", "upload-abort", "usb-host-cycle", "daily-restore", "card-list", "card-file"))
MAX_DASHBOARD_PLAIN_BYTES = 1024 * 1024
MAX_DASHBOARD_GZIP_BYTES = 256 * 1024
MAX_DASHBOARD_CHUNK_BYTES = 2800  # Keep base64 JSON under the existing authenticated body limit while staying below the 4096 decoded-byte ceiling.
TRANSIENT_HTTP_CODES = frozenset((408, 429, 500, 502, 503, 504))

def settings_auth_key(profile):
    """Derive a private settings key without printing the connector identity."""
    if not 0 < len(profile) <= 16384 or b"<key>" not in profile:
        raise ValueError("A provisioned inline router profile is required")
    return hmac.new(profile, b"Solstice private settings key v1", hashlib.sha256).digest()


def settings_request_tag(profile, nonce, operation, body=b""):
    """Sign one private settings request without printing the connector identity."""
    if len(nonce) != 16 or operation not in SETTINGS_OPERATIONS or len(body) > 4096:
        raise ValueError("Invalid settings request authentication parameters")
    key = settings_auth_key(profile)
    message = operation.encode("ascii").ljust(16, b"\0") + nonce + hashlib.sha256(body).digest()
    return hmac.new(key, message, hashlib.sha256).digest()

def settings_peer(controller):
    """Normalize an IPv4 controller address with an optional TCP port."""
    parts = str(controller).split(":")
    if len(parts) not in (1, 2):
        raise ValueError("Use an IPv4 address with an optional TCP port")
    address = str(ipaddress.IPv4Address(parts[0]))
    if len(parts) == 1:
        return address
    if not parts[1].isascii() or not parts[1].isdigit() or not 1 <= int(parts[1]) <= 65535:
        raise ValueError("The controller TCP port must be between 1 and 65535")
    return address + ":" + str(int(parts[1]))


def settings_signed_open(controller, profile, operation, body=b""):
    """Send one authenticated private settings request through the connected VPN."""
    peer = settings_peer(controller)
    if operation not in SETTINGS_OPERATIONS:
        raise ValueError("Unsupported private settings operation")
    if operation == "read" and body:
        raise ValueError("A private settings read cannot contain a request body")
    base = "http://" + peer + "/api/v1/settings?private="
    client_nonce = secrets.token_bytes(16)
    with SETTINGS_HTTP.open(base + "challenge&client_nonce=" + client_nonce.hex(), timeout=15) as response:
        challenge = json.loads(response.read(1024))
    nonce = bytes.fromhex(challenge["nonce"])
    proof = bytes.fromhex(challenge["proof"])
    expected = hmac.new(settings_auth_key(profile), b"Solstice private settings server v1" + client_nonce + nonce, hashlib.sha256).digest()
    if len(nonce) != 16 or len(proof) != 32 or not hmac.compare_digest(proof, expected):
        raise ValueError("The controller could not prove its private settings identity")
    tag = settings_request_tag(profile, nonce, operation, body)
    target = "http://" + peer + "/api/v1/diagnostics/command" if operation == "usb-host-cycle" else base + ("file" if operation == "read" else operation)
    if operation == "daily-restore":
        target = "http://" + peer + "/api/v1/diagnostics/storage/daily-recovery"
    reading = operation in ("read", "card-list", "card-file")
    if operation == "card-list":
        cursor = int(body.decode("ascii"))
        if not 0 <= cursor <= 0xFFFFFFFF or str(cursor).encode() != body:
            raise ValueError("Invalid inventory cursor")
        target = "http://" + peer + "/api/v1/diagnostics/storage?owner=1&cursor=" + str(cursor)
    elif operation == "card-file":
        name, offset = body.decode("utf-8").split("\n")
        if not name or len(name.encode("utf-8")) > 120 or any(ord(c) < 32 or c in '/\\:*?"<>|' for c in name) or name.endswith((".", " ")):
            raise ValueError("Expected one card root filename")
        if not offset.isascii() or not offset.isdecimal() or not 0 <= int(offset) <= 0xFFFFFFFF or str(int(offset)) != offset:
            raise ValueError("Invalid card file offset")
        target = "http://" + peer + "/api/v1/diagnostics/storage/file?" + urllib.parse.urlencode({"owner": "1", "name": name, "offset": offset})
    request = urllib.request.Request(
        target,
        data=None if reading else body,
        method="GET" if reading else "POST" if operation in ("usb-host-cycle", "daily-restore") else "PUT",
        headers={"X-Solstice-Settings-Nonce": nonce.hex(),
                 "X-Solstice-Settings-Tag": tag.hex(),
                 "Content-Type": "application/json", "Cache-Control": "no-store"},
    )
    return SETTINGS_HTTP.open(request, timeout=30)


def settings_signed_request(controller, profile, operation, body=b""):
    """Read one bounded reply after mutual challenge verification."""
    with settings_signed_open(controller, profile, operation, body) as response:
        result = response.read(262145)
    if len(result) > 262144:
        raise ValueError("The controller returned an oversized private settings response")
    return result

def card_inventory(controller, profile):
    """Walk all signed inventory pages and retain searchable file metadata."""
    cursor = 0
    files = {}
    while True:
        page = json.loads(settings_signed_request(controller, profile, "card-list", str(cursor).encode()))
        if page.get("scope") != "owner":
            raise ValueError("The controller did not confirm the full owner inventory")
        for entry in page["files"]:
            if entry["name"] in files:
                raise ValueError("The directory changed during the inventory. Read it again.")
            files[entry["name"]] = entry
        if page.get("listing_complete") is True:
            return list(files.values())
        next_cursor = page.get("next_cursor")
        if type(next_cursor) is not int or not cursor < next_cursor <= 0xFFFFFFFF:
            raise ValueError("The controller returned an invalid inventory cursor")
        cursor = next_cursor


def card_backup(controller, profile, name, destination):
    """Save a complete root file at a new local path, rejecting changed sizes or short chunks."""
    with destination.open("xb") as output:
        try:
            offset, total = 0, None
            while total is None or offset < total:
                binding = (name + "\n" + str(offset)).encode("utf-8")
                with settings_signed_open(controller, profile, "card-file", binding) as response:
                    if response.headers.get("X-Solstice-Card-Access") != "owner":
                        raise ValueError("The controller did not confirm owner access to this file")
                    size = int(response.headers["X-File-Size"])
                    start = int(response.headers["X-File-Offset"])
                    data = response.read(16385)
                if not 0 <= offset <= size <= 0xFFFFFFFF or start != offset or (total is not None and size != total) or len(data) != min(16384, size - offset):
                    raise ValueError("The file changed or the controller returned an incomplete chunk")
                output.write(data)
                offset, total = offset + len(data), size
        except BaseException:
            output.close()
            destination.unlink()
            raise
    return offset


def decode_settings_document(data):
    """Reject ambiguous JSON and malformed settings metadata without exposing values."""
    if not 0 < len(data) <= 262144:
        raise ValueError("The settings document is empty or too large")
    def unique_object(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError("The settings document contains a duplicate field")
            result[key] = value
        return result
    def invalid_constant(_):
        raise ValueError("The settings document contains an invalid number")
    document = json.loads(data, object_pairs_hook=unique_object, parse_constant=invalid_constant)
    if not isinstance(document, dict) or set(document) != {"Format", "Generation", "Checksum", "Settings"} or type(document["Format"]) is not int or document["Format"] != 1 or type(document["Generation"]) is not int or not 0 < document["Generation"] <= 0xffffffff or type(document["Checksum"]) is not int or not 0 <= document["Checksum"] <= 0xffffffff or not isinstance(document["Settings"], dict):
        raise ValueError("The settings document has invalid version information")
    return document


def settings_read(controller, profile_path):
    """Read the current private settings document without printing its contents."""
    profile = profile_path.read_bytes()
    result = settings_signed_request(controller, profile, "read")
    decode_settings_document(result)
    return result


def settings_write(controller, profile_path, edited_file):
    """Save a complete edited private file and verify the controller's readback."""
    profile = profile_path.read_bytes()
    data = edited_file.read_bytes()
    candidate = decode_settings_document(data)
    if candidate["Generation"] == 0xffffffff:
        raise ValueError("The settings generation cannot be incremented")
    lines = candidate["Settings"].get("VPN profile")
    if not isinstance(lines, list) or not lines or any(not isinstance(line, str) or "\n" in line or "\0" in line for line in lines):
        raise ValueError("A complete VPN profile is required for verified remote access")
    next_profile = "\n".join(lines).encode("utf-8")
    if not 0 < len(next_profile) <= 16384 or any(part not in next_profile for part in (b"<ca>", b"<cert>", b"<key>", b"remote-cert-tls server")):
        raise ValueError("A complete VPN profile is required for verified remote access")
    def request(operation, value):
        body = json.dumps(value, separators=(",", ":"), ensure_ascii=True).encode("ascii")
        return json.loads(settings_signed_request(controller, profile, operation, body))
    started = request("upload-start", {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()})
    token, chunk_size = started.get("token"), started.get("chunk_bytes")
    if not isinstance(token, str) or len(token) != 32 or any(c not in "0123456789abcdef" for c in token) or chunk_size != 512:
        raise ValueError("The controller returned invalid upload details")
    submitted = False
    try:
        for offset in range(0, len(data), chunk_size):
            chunk = data[offset:offset + chunk_size]
            reply = request("upload-chunk", {"token": token, "offset": offset, "data": base64.b64encode(chunk).decode("ascii")})
            if reply.get("received") != len(chunk):
                raise ValueError("The controller did not acknowledge the complete settings chunk")
        submitted = True
        try:
            reply = request("upload-finish", {"token": token})
        except urllib.error.HTTPError as error:
            raise RuntimeError("The controller returned an error after submission, so the save outcome is unknown. Read the current settings before retrying.") from error
        except (TimeoutError, OSError, urllib.error.URLError) as error:
            raise RuntimeError("The save outcome is unknown because the connection was lost after submission. Read the current settings before retrying.") from error
        except (ValueError, UnicodeError) as error:
            raise RuntimeError("The controller returned an invalid response after submission, so the save outcome is unknown. Read the current settings before retrying.") from error
        if isinstance(reply, dict) and reply.get("pending") is True and reply.get("network") in ("ethernet", "wifi", "vpn", "combined"):
            endpoints = [controller]
            wired = candidate["Settings"].get("Wired network", {})
            try:
                requested_ip = str(ipaddress.IPv4Address(wired.get("IP address", "")))
                if requested_ip not in endpoints:
                    endpoints.append(requested_ip)
            except (TypeError, ValueError):
                pass  # DHCP trials remain observable through the original private route.
            deadline = time.monotonic() + 180
            while time.monotonic() < deadline:
                for endpoint in endpoints:
                    try:
                        observed = decode_settings_document(settings_signed_request(endpoint, next_profile, "read"))
                        if observed.get("Generation") == candidate["Generation"] + 1 and observed.get("Settings") == candidate["Settings"]:
                            return observed["Generation"]  # A completed trial is confirmed by the full saved-file readback.
                    except (TimeoutError, OSError, urllib.error.URLError, ValueError, UnicodeError):
                        pass  # The old or new route may be temporarily unavailable during the trial.
                time.sleep(2)
            raise RuntimeError("The network trial was submitted, but the saved file could not be confirmed. Read the current settings before retrying.")
        if not isinstance(reply, dict) or reply.get("saved") is not True or reply.get("generation") != candidate["Generation"] + 1:
            raise RuntimeError("The controller did not confirm the save outcome. Read the current settings before retrying.")
    finally:
        if not submitted:
            try:
                request("upload-abort", {"token": token})
            except Exception:
                pass  # A lost connection leaves the bounded upload to expire on the controller.
    try:
        saved = decode_settings_document(settings_signed_request(controller, next_profile, "read"))
    except (TimeoutError, OSError, urllib.error.URLError) as error:
        raise RuntimeError("The controller reported the save, but readback was unavailable. Read the current settings before retrying.") from error
    except (ValueError, UnicodeError) as error:
        raise RuntimeError("The controller reported the save, but its readback was invalid. Read the current settings before retrying.") from error
    if saved.get("Generation") != candidate["Generation"] + 1 or saved.get("Settings") != candidate["Settings"]:
        raise ValueError("The saved settings did not match the edited file")
    return saved["Generation"]


def dashboard_esbuild_path(explicit):
    """Resolve the pinned local esbuild CLI without silently changing the dashboard bytes."""
    if explicit:
        candidate = Path(explicit)
    else:
        local_app_data = os.environ.get("LOCALAPPDATA")
        if not local_app_data:
            raise ValueError("LOCALAPPDATA is unavailable; pass --esbuild PATH to the esbuild CLI")
        candidate = Path(local_app_data) / "Solstice/BuildTools/node_modules/esbuild/bin/esbuild"
    if not candidate.is_file():
        raise ValueError("esbuild was not found; install the pinned package or pass --esbuild PATH to a portable esbuild CLI")
    return candidate


def esbuild_transform(source, loader, esbuild, *, live=False):
    """Minify one embedded CSS or JavaScript block while retaining JavaScript identifiers and globals."""
    command = [str(esbuild), "--loader=" + loader, "--minify-whitespace", "--minify-syntax", "--minify-identifiers=false"]
    if live and loader == "js":
        command.append("--define:PREVIEW=false")  # Drop fixture branches in scripts compiled separately from the declaration.
    if esbuild.suffix.lower() not in (".exe", ".cmd", ".bat"):
        node = shutil.which("node")
        if not node:
            raise ValueError("The configured esbuild JavaScript CLI needs Node.js; pass a portable esbuild executable with --esbuild")
        command.insert(0, node)
    try:
        completed = subprocess.run(command, input=source.encode("utf-8"), stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    except OSError as error:
        raise ValueError("The configured esbuild CLI could not be started") from error
    if completed.returncode != 0:
        raise ValueError("esbuild could not minify the dashboard " + loader + " block: " + completed.stderr.decode("utf-8", "replace")[:400])
    return completed.stdout.decode("utf-8")


def minify_dashboard_html(path, esbuild, *, live=False):
    """Minify embedded style and script blocks without changing the HTML entry-point names."""
    source = path.read_text(encoding="utf-8")
    if live:
        source, count = re.subn(r"(?m)^var PREVIEW=[^;\r\n]+;", "const PREVIEW=false;", source)
        if count != 1:
            raise ValueError("Expected exactly one dashboard preview-mode declaration")
    style_count = 0
    script_count = 0

    def replace_style(match):
        nonlocal style_count
        style_count += 1
        return match.group(1) + esbuild_transform(match.group(2), "css", esbuild) + match.group(3)

    def replace_script(match):
        nonlocal script_count
        script_count += 1
        return match.group(1) + esbuild_transform(match.group(2), "js", esbuild, live=live) + match.group(3)

    styled = re.sub(r"(<style\b[^>]*>)([\s\S]*?)(</style>)", replace_style, source, flags=re.IGNORECASE)
    minified = re.sub(r"(<script\b(?![^>]*\bsrc=)[^>]*>)([\s\S]*?)(</script>)", replace_script, styled, flags=re.IGNORECASE)
    if not style_count or not script_count:
        raise ValueError("The dashboard must contain at least one inline style and script block")
    result = minified.encode("utf-8")
    if not result or len(result) > MAX_DASHBOARD_PLAIN_BYTES:
        raise ValueError("The minified dashboard exceeds the 1 MiB plain-byte limit")
    return result


def deterministic_dashboard_gzip(plain):
    """Build a deterministic gzip stream with a fixed ten-byte header and no optional fields."""
    if not plain or len(plain) > MAX_DASHBOARD_PLAIN_BYTES:
        raise ValueError("The dashboard plain body is empty or exceeds the 1 MiB limit")
    compressor = zlib.compressobj(9, zlib.DEFLATED, -15, 8, zlib.Z_DEFAULT_STRATEGY)
    raw_deflate = compressor.compress(plain) + compressor.flush()
    header = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03"
    trailer = zlib.crc32(plain).to_bytes(4, "little") + (len(plain) & 0xffffffff).to_bytes(4, "little")
    packed = header + raw_deflate + trailer
    if len(packed) > MAX_DASHBOARD_GZIP_BYTES or __import__("gzip").decompress(packed) != plain:
        raise ValueError("The deterministic dashboard gzip is invalid or exceeds the 256 KiB limit")
    return packed


def dashboard_transient(error):
    """Retry only transport failures and explicitly transient HTTP statuses."""
    if isinstance(error, urllib.error.HTTPError):
        return error.code in TRANSIENT_HTTP_CODES
    return isinstance(error, (TimeoutError, OSError, urllib.error.URLError))


def dashboard_signed_request(controller, private_key, body):
    """Challenge and sign one UI-only dashboard write with the local DPAPI identity."""
    peer = settings_peer(controller)
    challenge_url = "http://" + peer + "/api/v1/dashboard/challenge"
    with SETTINGS_HTTP.open(urllib.request.Request(challenge_url, method="GET", headers={"Cache-Control": "no-store"}), timeout=15) as response:
        if response.status != 200:
            raise urllib.error.HTTPError(challenge_url, response.status, "Dashboard challenge failed", response.headers, None)
        challenge = json.loads(response.read(1024))
    nonce_ascii = challenge.get("nonce") if isinstance(challenge, dict) else None
    if not isinstance(nonce_ascii, str) or len(nonce_ascii) != 32 or any(c not in "0123456789abcdefABCDEF" for c in nonce_ascii):
        raise ValueError("The controller returned an invalid dashboard challenge nonce")
    message = b"Solstice dashboard v1\n" + nonce_ascii.encode("ascii") + b"\n" + body
    tag = private_key.sign(message, ec.ECDSA(hashes.SHA256())).hex()
    target = "http://" + peer + "/api/v1/settings?private=dashboard-write"
    request = urllib.request.Request(target, data=body, method="PUT", headers={"X-Solstice-Settings-Nonce": nonce_ascii, "X-Solstice-Settings-Tag": tag, "Content-Type": "application/json", "Cache-Control": "no-store"})
    with SETTINGS_HTTP.open(request, timeout=30) as response:
        if response.status != 200:
            raise urllib.error.HTTPError(target, response.status, "Dashboard write failed", response.headers, None)
        result = json.loads(response.read(4096))
    return result


def dashboard_chunk_body(digest, total, offset, chunk):
    """Encode one bounded compressed dashboard chunk exactly as the direct publisher does."""
    body = json.dumps({"sha256": digest, "total": total, "offset": offset, "data": base64.b64encode(chunk).decode("ascii")}, separators=(",", ":"), ensure_ascii=True).encode("ascii")
    if len(chunk) > MAX_DASHBOARD_CHUNK_BYTES or len(body) > 4096:
        raise ValueError("The dashboard chunk exceeds the authenticated request limit")
    return body


def dashboard_chunk_request(controller, private_key, digest, total, offset, chunk, final):
    """Submit one exact compressed chunk, retrying only the same offset after a transient failure."""
    body = dashboard_chunk_body(digest, total, offset, chunk)
    for attempt in range(4):
        try:
            reply = dashboard_signed_request(controller, private_key, body)
            if not isinstance(reply, dict) or reply.get("received") != offset + len(chunk) or final and reply.get("sha256") != digest:
                raise ValueError("The controller did not acknowledge the exact dashboard offset")
            return reply
        except Exception as error:
            if not dashboard_transient(error) or attempt == 3:
                raise
            time.sleep(0.25 * (attempt + 1))
    raise RuntimeError("The dashboard chunk was not accepted")


def dashboard_publish(controller, dashboard_path, esbuild):
    """Minify, deterministically compress, publish, and read back one UI-only dashboard asset."""
    private_pem, _ = identity(False)
    private_key = serialization.load_pem_private_key(private_pem, password=None)
    plain = minify_dashboard_html(dashboard_path, esbuild, live=True)
    packed = deterministic_dashboard_gzip(plain)
    digest = hashlib.sha256(packed).hexdigest()
    offsets = list(range(0, len(packed), MAX_DASHBOARD_CHUNK_BYTES))
    for index, offset in enumerate(offsets):
        dashboard_chunk_request(controller, private_key, digest, len(packed), offset, packed[offset:offset + MAX_DASHBOARD_CHUNK_BYTES], index == len(offsets) - 1)
        if index == 0 or (index + 1) % 5 == 0 or index + 1 == len(offsets):
            print(f"Dashboard {index + 1}/{len(offsets)} chunks acknowledged", flush=True)
    fetched = fetch_dashboard_gzip(controller)
    if hashlib.sha256(fetched).hexdigest() != digest or __import__("gzip").decompress(fetched) != plain:
        raise RuntimeError("The served dashboard gzip did not match the published local bytes")
    print("Dashboard published and verified:", len(plain), "plain bytes,", len(packed), "gzip bytes", flush=True)


def dashboard_package(controller, dashboard_path, output, esbuild):
    """Create an offline signed dashboard package bound to the controller's current gzip digest."""
    private_pem, _ = identity(False)
    private_key = serialization.load_pem_private_key(private_pem, password=None)
    base = hashlib.sha256(fetch_dashboard_gzip(controller)).hexdigest()
    plain = minify_dashboard_html(dashboard_path, esbuild, live=True)
    packed = deterministic_dashboard_gzip(plain)
    digest = hashlib.sha256(packed).hexdigest()
    chunks = []
    for offset in range(0, len(packed), MAX_DASHBOARD_CHUNK_BYTES):
        body = dashboard_chunk_body(digest, len(packed), offset, packed[offset:offset + MAX_DASHBOARD_CHUNK_BYTES])
        message = b"Solstice dashboard package v1\n" + base.encode("ascii") + b"\n" + body
        signature = private_key.sign(message, ec.ECDSA(hashes.SHA256())).hex()
        chunks.append({"body": body.decode("utf-8"), "signature": signature})
    envelope = {"format": "solstice-dashboard-v1", "base": base, "sha256": digest, "total": len(packed), "chunks": chunks}
    encoded = json.dumps(envelope, separators=(",", ":"), ensure_ascii=True).encode("utf-8")
    with output.open("xb") as stream:
        stream.write(encoded)
        stream.write(b"\n")
    print("Dashboard package saved:", len(chunks), "chunks,", len(packed), "gzip bytes", flush=True)


def fetch_dashboard_gzip(controller):
    """Fetch the served gzip representation over the same controller route for byte/hash verification."""
    peer = settings_peer(controller)
    request = urllib.request.Request("http://" + peer + "/", headers={"Accept-Encoding": "gzip", "Cache-Control": "no-cache"})
    with DIRECT.open(request, timeout=30) as response:
        if response.headers.get("Content-Encoding", "").lower() != "gzip":
            raise RuntimeError("The controller did not serve the dashboard as gzip")
        data = response.read(MAX_DASHBOARD_GZIP_BYTES + 1)
    if len(data) > MAX_DASHBOARD_GZIP_BYTES:
        raise RuntimeError("The served dashboard gzip exceeds the 256 KiB limit")
    return data

def identity(create):
    if create and not KEY_STORE.exists():
        key = ec.generate_private_key(ec.SECP256R1())
        name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, HOST)])
        now = datetime.datetime.now(datetime.timezone.utc)
        cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
                .serial_number(x509.random_serial_number()).not_valid_before(now-datetime.timedelta(days=1))
                .not_valid_after(now+datetime.timedelta(days=3650))
                .add_extension(x509.SubjectAlternativeName([x509.DNSName(HOST)]), critical=False)
                .add_extension(x509.BasicConstraints(ca=True,path_length=0),critical=True)
                .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]),critical=False)
                .sign(key,hashes.SHA256()))
        pem = key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption())
        protected = win32crypt.CryptProtectData(pem+cert.public_bytes(serialization.Encoding.PEM),"Solstice local provisioner",None,None,None,1)
        KEY_STORE.parent.mkdir(parents=True,exist_ok=True)
        with KEY_STORE.open("xb") as output:
            output.write(protected)
    data = win32crypt.CryptUnprotectData(KEY_STORE.read_bytes(),None,None,None,1)[1]
    prefix,marker,rest=data.partition(b"-----BEGIN CERTIFICATE-----")
    if not marker:
        raise ValueError("Invalid local provisioning identity")
    return prefix,marker+rest

def deliver(controller, profile):
    peer=str(ipaddress.IPv4Address(controller))
    data=profile.read_bytes()
    if not 0<len(data)<=16384 or any(item not in data for item in (b"<ca>",b"<cert>",b"<key>",b"remote-cert-tls server")):
        raise ValueError("Select the router's inline OpenVPN profile")
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as probe:
        probe.connect((peer,80)); address=probe.getsockname()[0]
    key,cert=identity(False)
    tls=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version=ssl.TLSVersion.TLSv1_2
    password=secrets.token_bytes(32).hex().encode()
    with tempfile.TemporaryDirectory() as temporary:
        pair=Path(temporary)/"server.pem"
        secret=serialization.load_pem_private_key(key,None)
        pair.write_bytes(cert+secret.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.BestAvailableEncryption(password)))
        tls.load_cert_chain(str(pair),password=password)
    token=secrets.token_hex(32)
    served=threading.Event()
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self,*args):
            pass  # Never log the one-time request or profile.
        def do_GET(self):
            if served.is_set() or self.client_address[0]!=peer or not hmac.compare_digest(self.path,"/"+token):
                self.send_error(403); return
            # A fresh ESP32 secure-client read can return -1 between TLS records.
            # Deliver the headers and this bounded inline profile in one TLS write.
            headers = f"HTTP/1.0 200 OK\r\nContent-Length: {len(data)}\r\nConnection: close\r\n\r\n".encode("ascii")
            self.wfile.write(headers + data)
            self.wfile.flush()
            served.set()
    class Receiver(http.server.HTTPServer):
        def verify_request(self,request,client_address):
            return client_address[0]==peer
        def get_request(self):
            raw,remote=super().get_request()
            try:
                if remote[0]!=peer: raise OSError("Unexpected source")
                raw.settimeout(8)
                return tls.wrap_socket(raw,server_side=True),remote
            except BaseException:
                raw.close();raise
    with Receiver((address,0),Handler) as server:
        server.timeout=1
        def serve():
            until=time.monotonic()+55
            while not served.is_set() and time.monotonic()<until:
                server.handle_request()
        thread=threading.Thread(target=serve,daemon=True);thread.start()
        body=(str(server.server_port)+" "+token).encode()
        req=urllib.request.Request("http://"+peer+"/api/v1/network/vpn/provision",data=body,method="POST",headers={"Content-Type":"text/plain","Origin":"http://"+peer})
        with DIRECT.open(req,timeout=10) as response:
            if response.status!=202: raise ValueError("The controller did not accept the provisioning request")
        if not served.wait(55): raise TimeoutError("The controller did not complete the private HTTPS download")
        import json
        for _ in range(15):
            with DIRECT.open("http://"+peer+"/api/v1/health",timeout=6) as response:
                if json.load(response).get("vpn",{}).get("profile_installed") is True:
                    print("Controller confirmed its router profile was stored.");return
            time.sleep(1)
        raise TimeoutError("Profile transfer completed but storage was not confirmed")

if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    group=cli.add_mutually_exclusive_group(required=True)
    group.add_argument("--public-header",type=Path)
    group.add_argument("--controller", help="Controller IPv4 address; private settings also accept IPv4:port")
    cli.add_argument("--profile",type=Path)
    settings_action = cli.add_mutually_exclusive_group()
    settings_action.add_argument("--settings-read", type=Path, help="Save a private settings copy to a new file")
    settings_action.add_argument("--settings-write", type=Path, help="Save an edited settings file and verify readback")
    settings_action.add_argument("--settings-recover", action="store_true", help="Restore a missing card settings file from its verified recovery copy")
    settings_action.add_argument("--settings-migrate", action="store_true", help="Explicitly migrate the existing legacy settings to the card")
    settings_action.add_argument("--usb-host-cycle", action="store_true", help="Request an authenticated idle USB root-port restart")
    settings_action.add_argument("--card-inventory", type=Path, help="Save the full authenticated card root listing to a new JSON file")
    settings_action.add_argument("--card-backup", metavar="NAME", help="Download one named card root file with authenticated chunk reads")
    settings_action.add_argument("--dashboard", type=Path, help="Publish a minified UI-only dashboard from an HTML source without rebooting")
    settings_action.add_argument("--dashboard-package", type=Path, help="Create an offline signed dashboard package from an HTML source")
    cli.add_argument("--esbuild", type=Path, help="Optional portable esbuild CLI path; otherwise use the pinned local BuildTools copy")
    cli.add_argument("--output", type=Path, help="New local path for --card-backup or --dashboard-package")
    args=cli.parse_args()
    if args.card_backup is not None and (not args.card_backup or args.output is None):
        cli.error("--card-backup NAME requires --output NEW_FILE")
    if args.dashboard_package is not None and (args.output is None or args.output.suffix.lower() != ".solstice"):
        cli.error("--dashboard-package PATH requires --output NEW_FILE.solstice")
    if args.output is not None and args.card_backup is None and args.dashboard_package is None:
        cli.error("--output requires --card-backup NAME or --dashboard-package PATH")
    if args.public_header:
        if args.settings_read or args.settings_write or args.settings_recover or args.settings_migrate or args.usb_host_cycle or args.card_inventory or args.card_backup or args.dashboard or args.dashboard_package:
            cli.error("Private settings actions require --controller; --profile is only required for private settings actions")
        _,cert=identity(True)
        args.public_header.write_bytes(b'#pragma once\n#define SOLSTICE_NETWORK_PROVISIONER 1\nstatic const char SOLSTICE_PROVISIONER_CA[] = R"PEM('+cert+b')PEM";\n')
    elif args.profile and args.card_inventory:
        files = card_inventory(args.controller, args.profile.read_bytes())
        with args.card_inventory.open("x", encoding="utf-8") as output:
            json.dump(files, output, indent=2)
            output.write("\n")
        print("Saved card inventory:", len(files), "entries")
    elif args.profile and args.card_backup:
        print("Saved card backup:", card_backup(args.controller, args.profile.read_bytes(), args.card_backup, args.output), "bytes")
    elif args.profile and args.usb_host_cycle:
        result = json.loads(settings_signed_request(args.controller, args.profile.read_bytes(), "usb-host-cycle", b'{"command":"usb host cycle"}'))
        if result.get("accepted") is not True:
            raise RuntimeError("The controller did not accept the USB host restart")
        print("USB host restart requested; check controller diagnostics for its completed result.")
    elif args.profile and args.settings_read:
        data = settings_read(args.controller, args.profile)
        with args.settings_read.open("xb") as output:
            output.write(data)
        print("Private settings copy saved. It contains credentials; keep it private.")
    elif args.profile and args.settings_write:
        generation = settings_write(args.controller, args.profile, args.settings_write)
        print("Settings saved and verified at generation", generation)
    elif args.profile and args.settings_migrate:
        profile = args.profile.read_bytes()
        with DIRECT.open("http://" + settings_peer(args.controller) + "/api/v1/health", timeout=10) as response:
            before_boot = json.load(response).get("boot_id")
        result = json.loads(settings_signed_request(args.controller, profile, "initial-migrate", b"{}"))
        if result.get("pending") is not True:
            raise RuntimeError("The controller did not start the initial settings migration")
        print("Settings migration started; waiting for the worker result.", flush=True)
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline:
            time.sleep(1)
            try:
                status = json.loads(settings_signed_request(args.controller, profile, "mig-status", b"{}"))
            except urllib.error.HTTPError as error:
                if error.code != 503:
                    raise
                continue
            except (TimeoutError, OSError, urllib.error.URLError):
                try:
                    with DIRECT.open("http://" + settings_peer(args.controller) + "/api/v1/health", timeout=5) as response:
                        health = json.load(response)
                    storage = health.get("settings_storage", {})
                    if before_boot and health.get("boot_id") != before_boot and storage.get("settings_active") is True and storage.get("generation"):
                        print("Controller restarted with its SD settings active; verify device records separately.")
                        break
                except (TimeoutError, OSError, urllib.error.URLError, ValueError):
                    pass
                continue
            if status.get("state") == "saved":
                print("Settings saved; worker stack remaining:", status.get("stack_free_bytes"), "bytes. Controller restart follows.")
                break
            if status.get("state") == "failed":
                raise RuntimeError("Settings migration failed: " + str(status.get("error") or "no detail available"))
            if status.get("state") == "idle":
                with DIRECT.open("http://" + settings_peer(args.controller) + "/api/v1/health", timeout=5) as response:
                    health = json.load(response)
                storage = health.get("settings_storage", {})
                if before_boot and health.get("boot_id") != before_boot and storage.get("settings_active") is True and storage.get("generation"):
                    print("Controller restarted with its SD settings active; verify device records separately.")
                    break
        else:
            raise TimeoutError("Migration outcome is not confirmed; check the controller before retrying")
    elif args.profile and args.settings_recover:
        result = json.loads(settings_signed_request(args.controller, args.profile.read_bytes(), "recover", b"{}"))
        if result.get("restored") is not True or result.get("restart_required") is not True:
            raise RuntimeError("The controller did not confirm settings recovery")
        print("Settings restored to the card; restart is required before controls resume.")
    elif args.dashboard:
        dashboard_publish(args.controller, args.dashboard, dashboard_esbuild_path(args.esbuild))
    elif args.dashboard_package:
        dashboard_package(args.controller, args.dashboard_package, args.output, dashboard_esbuild_path(args.esbuild))
    elif args.profile:
        deliver(args.controller,args.profile)
    else: cli.error("--profile is required when delivering")
