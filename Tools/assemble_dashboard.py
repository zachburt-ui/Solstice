"""Compile the local Solstice dashboard modules into the publishable HTML page.
The SD publisher takes that file, strips preview fixtures, minifies and signs.
"""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import tempfile

DIRECTIVE = re.compile(r"/\* @include ([a-z][a-z0-9-]*\.(css|js)) \*/")
UI = Path("Firmware") / "Dashboard"


def _source(directory: Path, name: str) -> str:
    path = directory / name
    if path.resolve().parent != directory or path.is_symlink():
        raise ValueError(f"Dashboard module must be local: {name}")
    value = path.read_text(encoding="utf-8-sig")  # Treat CRLF and LF checkouts alike.
    if not value.strip() or "\x00" in value:
        raise ValueError(f"Invalid or empty dashboard source: {name}")
    return value


def assemble(root: Path) -> bytes:
    """Expand the order in dashboard.html. Never evaluate source or fetch assets."""
    directory = (root / UI / "Dashboard Source").resolve()
    if not directory.is_relative_to(root.resolve()):
        raise ValueError("Dashboard sources must be inside the project.")
    markup = _source(directory, "dashboard.html")
    output = []
    modules = set()
    kind = None
    for line in markup.splitlines(keepends=True):
        tag = line.strip()
        if tag == "<style>":
            kind = "css"
        elif tag in ('<script id="solstice-startup">', "<script>"):
            kind = "js"
        elif tag in ("</style>", "</script>"):
            kind = None
        include = DIRECTIVE.fullmatch(tag)
        if not include:
            if "@include" in line:
                raise ValueError(f"Malformed dashboard include: {tag}")
            output.append(line)
            continue
        name, suffix = include.groups()
        if suffix != kind or name in modules:
            raise ValueError(f"Misplaced or repeated dashboard module: {name}")
        source = _source(directory, name)
        close = "style" if kind == "css" else "script"
        if "</" + close in source.lower() or "@include" in source:
            raise ValueError(f"Unexpected closing tag or nested include in {name}")
        output.append(source if source.endswith("\n") else source + "\n")
        modules.add(name)
    extra = {p.name for p in directory.iterdir() if p.suffix.lower() in (".js", ".css")} - modules
    if extra or not {"startup.js", "communications.js", "bootstrap.js", "base.css"} <= modules:
        raise ValueError("Incomplete dashboard module list. Check dashboard.html. Unused: " + ", ".join(sorted(extra)))
    return "".join(output).encode("utf-8")


def _write(path: Path, value: bytes) -> None:
    fd, temp = tempfile.mkstemp(dir=path.parent, prefix=".dashboard-")
    try:
        with os.fdopen(fd, "wb") as file:
            file.write(value)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temp, path)
    finally:
        Path(temp).unlink(missing_ok=True)


def synchronize(root: Path, *, check: bool = False, force: bool = False) -> bool:
    """Return True if regenerated. --check is read-only. Preserve unrecognized manual edits."""
    root = root.resolve()
    preview = root / UI / "Dashboard.html"
    receipt = root / UI / "Dashboard.sha256"
    if not preview.resolve().is_relative_to(root) or not receipt.resolve().is_relative_to(root):
        raise ValueError("Dashboard output must be inside the project.")
    data = assemble(root)
    digest = hashlib.sha256(data).hexdigest()
    current = preview.read_text(encoding="utf-8-sig").encode("utf-8") if preview.exists() else None
    previous = receipt.read_text(encoding="utf-8-sig").strip() if receipt.exists() else None
    changed = current != data
    if changed and check:
        raise ValueError("Dashboard is stale. Run python Tools/assemble_dashboard.py to regenerate.")
    if changed and current is not None and not force and hashlib.sha256(current).hexdigest() != previous:
        raise ValueError("Dashboard.html was edited directly. Preserve your changes in Dashboard Source first. "
                         "Use --force on Tools/assemble_dashboard.py only to replace this preview.")
    if changed:
        _write(preview, data)
    if not check and previous != digest:
        _write(receipt, (digest + "\n").encode("ascii"))
    return changed


def _live_source(root: Path) -> str:
    """Always take telemetry from the controller, even when running from local source."""
    page, count = re.subn(r"(?m)^var PREVIEW=[^;\r\n]+;", "const PREVIEW=false;", assemble(root).decode())
    if count != 1:
        raise ValueError("Expected one preview declaration")
    page = page.replace("<style>", "<style data-solstice-live>", 1)  # Leave styles inserted by the runtime alone.
    return page.replace("</body>", '<div style="position:fixed;right:8px;bottom:4px;pointer-events:none;z-index:9999;background:#111;color:#8effdb;padding:3px 9px;border-radius:10px;font:12px system-ui">Live edit · Read only</div></body>')


def display_patch(before: bytes, after: bytes) -> dict | None:
    """Only reapply stylesheet and existing top-level display function bodies."""
    import json
    import subprocess
    tag = re.compile(r"<(style|script)\b[^>]*>(.*?)</\1>", re.S | re.I)
    old, new = before.decode(), after.decode()
    if tag.sub("", old) != tag.sub("", new):
        return None
    def separate(html):
        blocks = tag.findall(html)
        return [v for k, v in blocks if k == "style"], [v for k, v in blocks if k == "script"]
    old_styles, old_code = separate(old)
    styles, code = separate(new)
    if len(styles) != len(old_styles) or len(code) != len(old_code):
        return None
    functions = []
    if code != old_code:
        parser = r"""
        const acorn=require('acorn'),fs=require('fs'); // Parse without running either revision.
        const [before,after]=JSON.parse(fs.readFileSync(0,'utf8')); // Use the matching signed file contents only.
        const changes=[]; // Leave startup declarations and non-rendering code alone.
        function split(src){ // Classify declarations by syntax rather than matching braces inside strings.
          return acorn.parse(src,{ecmaVersion:'latest'}).body.map(item=>{ // Inspect top-level declarations only.
            const name=item.type==='FunctionDeclaration'&&item.id.name; // Keep functions bound by the running script.
            const display=name&&/^(?:render|draw|chart|concept|obs|insight|solarHistoryPicker|sectionTitle|historyPeriodBar|historyTabs|solsticeDeviceKey)|(?:View|Markup|Panel|Label|Caption|Icon)$/.test(name); // Limit automatic updates to presentation.
            return [src.slice(item.start,display?item.body.start:item.end),display?src.slice(item.start,item.end):null]; // The function signature must match.
          }); // Do not execute new initialization.
        } // End syntax inspection.
        for(let i=0;i<before.length;i++){ // Check all blocks before applying any change.
          if(before[i]===after[i])continue; // Unchanged scripts keep all listeners and state.
          const a=split(before[i]),b=split(after[i]); // Match the same declarations in the same order.
          if(a.length!==b.length||b.some((v,k)=>v[0]!==a[k][0]))process.exit(3); // Changes to structure need a fresh page.
          b.forEach((v,k)=>{if(v[1]!==a[k][1])changes.push(v[1])}); // Replace only changed display functions.
        } // Changes are supplied to the attached page in one operation.
        process.stdout.write(JSON.stringify(changes)); // No live readings or secrets enter the parser.
        """
        env = os.environ.copy()  # Keep this optional parser local to the child process.
        modules = Path(env.get("LOCALAPPDATA", str(Path.home()))) / "Solstice" / "BuildTools" / "DashboardParser" / "node_modules"
        if modules.is_dir():
            env["NODE_PATH"] = os.pathsep.join(filter(None, (str(modules), env.get("NODE_PATH"))))
        result = subprocess.run(["node", "-e", parser], env=env, input=json.dumps([old_code, code]).encode(),
                                capture_output=True, timeout=12)
        if result.returncode == 3:
            return None
        if result.returncode:
            raise ValueError("Could not parse the UI update. Check Node and Acorn.")
        functions = json.loads(result.stdout)
    return {"styles": styles if styles != old_styles else [], "functions": functions}


def apply_display_patch(page, patch: dict) -> bool:
    """Keep the existing document, chart data, selection, and unsaved settings."""
    return page.evaluate("""({styles, functions}) => { // Update only the attached controller page.
        if (document.hidden || typeof render!=='function' || typeof state==='undefined' || !state) return false; // Wait for the real dashboard.
        if (controlCommandPending || firmwareUpload.active || settingsTabDrafts.size || document.querySelector('[data-setting-draft],dialog[open],.modal.open,input:focus,textarea:focus,select:focus')) return false; // Wait for edits to finish.
        if (Array.from(document.querySelectorAll('input,textarea')).some(e=>e.type==='file'?e.files.length:e.dataset.relayNameInput!==undefined&&e.value!==e.defaultValue)) return false; // Protect unsubmitted names and selected update files.
        const nodes=document.querySelectorAll('head style:not([id])'); // Only replace the signed theme blocks.
        if(styles.length && nodes.length!==styles.length)return false; // Never apply a partial theme.
        const y=window.scrollY,x=window.scrollX; // Keep the current reading position.
        if(functions.length){ // Modify existing display functions, never rerun initializers.
          const script=document.createElement('script'); // The caller already verified the local signature target against the card.
          script.textContent=functions.join('\\n');document.head.appendChild(script);script.remove(); // Avoid accumulating source elements.
          views.controls=controlsView;render(); // The other view entries already resolve their renderer at call time.
        } // The current page, selection and readings stay in memory.
        styles.forEach((s,i)=>{if(nodes[i].textContent!==s)nodes[i].textContent=s}); // Preserve all nodes for style edits.
        window.scrollTo({top:y,left:x,behavior:'instant'});return true; // No document navigation.
    }""", patch)


def watch_installed(root, address, page, page_name):
    """Watch a normal Edge tab, with no local HTML override or automatic writes."""
    import json
    import time
    import urllib.request
    import publish_dashboard as publisher
    origin = "http://" + address
    path = root / UI / "Dashboard.html"
    receipt = path.with_suffix(".sha256")
    stamp = receipt.stat().st_mtime_ns
    tool = publisher.dashboard_esbuild_path(None)
    def local_copy():
        content = publisher.minify_dashboard_html(path, tool, live=True)
        return content, hashlib.sha256(publisher.deterministic_dashboard_gzip(content)).hexdigest()
    actual = page.goto(origin + "/?page=" + page_name, wait_until="domcontentloaded", timeout=45000)
    current, digest = local_copy()
    if not actual or actual.status != 200 or actual.body() != current:
        raise ValueError("Served page differs from Dashboard.html. Use the matching installed revision.")
    page.bring_to_front()
    print("Attached to the verified controller page", digest, flush=True)
    pending, check_at = None, 0
    while not page.is_closed():
        page.wait_for_timeout(500)
        if page.is_closed() or not page.url.startswith(origin + "/"):
            return
        updated = receipt.stat().st_mtime_ns
        if updated != stamp:
            stamp, pending = updated, None
            try:
                content, target = local_copy()
                if content != current:
                    patch = display_patch(current, content)
                    if patch is None:
                        print("Startup or program logic changed. Open the published revision in a fresh tab.", flush=True)
                    else:
                        pending = (content, target, patch)
                        check_at = 0
            except (OSError, ValueError) as error:
                print("Keeping the current page:", error, flush=True)
        if pending is None or time.monotonic() < check_at:
            continue
        content, target, patch = pending
        check_at = time.monotonic() + 3
        try:
            request = urllib.request.Request(origin + "/api/v1/dashboard/identity", headers={"Cache-Control":"no-cache"})
            with publisher.DIRECT.open(request, timeout=5) as reply:
                if json.load(reply).get("sha256") != target:
                    continue
            if hashlib.sha256(publisher.fetch_dashboard_gzip(address)).hexdigest() != target:
                continue
            if apply_display_patch(page, patch):
                current, pending = content, None
                print("Applied verified display changes in place", target, flush=True)
        except (OSError, ValueError, RuntimeError):
            continue  # Leave the current screen intact during an interrupted publication.


def live_dashboard(root: Path, address: str, page_name: str = "overview", *, installed: bool = False) -> None:
    """Run an isolated Edge view with local HTML and direct read-only telemetry."""
    import ipaddress
    import importlib.util
    import sys
    # Prefer the active environment, then the laptop's project-specific tool installation.
    if importlib.util.find_spec("playwright") is None and os.environ.get("LOCALAPPDATA"):
        sys.path.append(str(Path(os.environ["LOCALAPPDATA"]) / "Solstice" / "BuildTools"))
    from urllib.parse import parse_qsl, urlsplit
    try:
        from playwright.sync_api import sync_playwright
    except ImportError as exc:
        raise ValueError("Live editing requires Python Playwright and Microsoft Edge.") from exc
    ip = ipaddress.IPv4Address(address)
    if not any(ip in ipaddress.ip_network(cidr) for cidr in ("192.168.0.0/16", "10.0.0.0/8", "172.16.0.0/12")):
        raise ValueError("Use a private controller IPv4 address.")
    origin = f"http://{ip}"
    terminals = page_name == "terminals"
    if terminals:
        if installed:
            raise ValueError("The Terminals shortcut is for the read-only local editor.")
        page_name = "controls"
    allowed = {"/api/v1/" + name for name in (
        "health", "snapshot", "settings", "devices", "events", "control-readings",
        "history/daily", "history/events", "history/charge-holds", "history-blocks", "trends",
        "dashboard/identity", "charger-preset", "charger-voltage",
    )}
    # A reader belongs only to the session that received its creation response.
    readers = {"/api/v1/trends": set(), "/api/v1/history-blocks": set()}

    def serve(route):
        request = route.request
        url = urlsplit(request.url)
        if request.method != "GET" or url.scheme != "http" or url.netloc != str(ip):
            return route.abort()
        display_route = (url.path == "/" and (not url.query or re.fullmatch(r"page=[a-z-]+", url.query))) or (url.path == "/health" and (not url.query or re.fullmatch(r"report=[a-z-]+(?:&cursor=[0-9]{1,10})?", url.query)))  # Keep diagnostic navigation on the same local read-only source.
        if display_route and request.is_navigation_request():
            return route.fulfill(content_type="text/html; charset=utf-8", body=source,
                                 headers={"Content-Security-Policy": "connect-src 'self'; form-action 'none'; object-src 'none'; frame-src 'none'"})
        if url.path not in allowed and not (url.path == "/" and url.query == "overview_state=1"):
            return route.abort()
        fields = parse_qsl(url.query, keep_blank_values=True)
        params = {k.lower(): v for k, v in fields}
        if "private" in params or len(params) != len(fields):
            return route.abort()
        owned = readers.get(url.path)
        cleanup = {"release", "cancel_job_id", "release_job_id"}.intersection(params)
        reader_id = params.get("id" if url.path.endswith("/history-blocks") else "job_id")
        if cleanup:
            if url.path == "/api/v1/trends" and len(fields) == 1 and "release" not in params:
                reader_id = fields[0][1]
            elif url.path != "/api/v1/history-blocks" or set(params) != {"id", "release"} or params["release"] != "1":
                return route.abort()
        if owned is not None and reader_id is not None and reader_id not in owned:
            return route.abort()  # Never claim or stop a different browser's reader.
        try:
            response = route.fetch(max_redirects=0, timeout=18000)
        except Exception:
            return route.abort()  # Let the dashboard's normal read retry handle a missing controller.
        try:
            if 300 <= response.status < 400:
                return route.abort()
            if owned is not None:
                if cleanup and response.status != 503:
                    owned.discard(reader_id)
                elif not cleanup and url.path == "/api/v1/trends" and reader_id is None and response.status == 202:
                    job_id = response.json().get("job_id")
                    if type(job_id) is int and 0 < job_id <= 0xFFFFFFFF:
                        owned.add(str(job_id))
                elif not cleanup and url.path == "/api/v1/history-blocks" and response.status == 200:
                    block_id = response.headers.get("x-history-id", "")
                    if response.headers.get("x-history-complete") == "1":
                        owned.discard(block_id)
                    elif reader_id is None and block_id.isdecimal():
                        owned.add(block_id)
            return route.fulfill(response=response)
        finally:
            response.dispose()

    def stamp():
        return sorted((f.name, f.stat().st_mtime_ns) for f in (root / UI / "Dashboard Source").iterdir() if f.is_file())

    styles = re.compile(r"<style data-solstice-live>(.*?)</style>", re.S | re.I)
    last, source = stamp(), _live_source(root)
    with sync_playwright() as driver:
        browser = driver.chromium.launch(channel="msedge", headless=False)
        context = browser.new_context(service_workers="block", no_viewport=True)
        if installed:
            try:
                watch_installed(root, str(ip), context.new_page(), page_name)
            finally:
                browser.close()
            return
        context.route("**/*", serve)
        context.route_web_socket("**/*", lambda ws: ws.close())
        page = context.new_page()
        url = origin if page_name == "overview" else f"{origin}/?page={page_name}"
        def open_terminals():
            # Use the regular section selector and report only the displayed channel counts.
            tab = page.locator('.control-tabs [data-control-section="terminals"]')
            tab.wait_for(state="visible", timeout=20000)  # Read the current control section after initial navigation.
            if tab.get_attribute("aria-pressed") != "true":
                tab.press("Enter", timeout=15000)  # Follow the native tab action even if telemetry moves the button.
            page.locator('[data-input-channel]').first.wait_for(timeout=20000)
            inputs = page.locator('[data-input-channel]').count()
            outputs = page.locator('[data-terminal-output]').count()
            print(f"Read-only Terminals draft: {inputs} inputs, {outputs} relay readbacks.", flush=True)

        page.goto(url, wait_until="domcontentloaded")
        if terminals:
            open_terminals()
        try:
            while not page.is_closed():
                try:
                    page.wait_for_timeout(400)
                except Exception:
                    if not page.is_closed():
                        raise
                    break
                if page.is_closed():
                    break  # A closed editor owns no pending refresh.
                current = stamp()
                if current == last:
                    continue
                try:
                    draft = _live_source(root)
                except (OSError, ValueError) as problem:
                    print(f"Keeping last valid page: {problem}")
                    last = current
                    continue
                if styles.sub("", source) == styles.sub("", draft) and page.evaluate("""css => { // Refresh only style blocks.
                    const nodes = document.querySelectorAll('style[data-solstice-live]'); // Match the assembled document order.
                    if (nodes.length !== css.length) return false; // Avoid a partial replacement.
                    nodes.forEach((node,i) => {if(node.textContent!==css[i])node.textContent=css[i]}); // Preserve charts and inputs.
                    return true; // No reload or controller write.
                }""", styles.findall(draft)):
                    source = draft
                else:
                    if page.evaluate("""()=>!!document.querySelector('[data-setting-draft],dialog[open],.modal.open,input:focus,textarea:focus,select:focus') || (typeof settingsTabDrafts!=='undefined' && settingsTabDrafts.size>0)"""):
                        print("Local changes ready. Reload after finishing your edits.")
                        source, last = draft, current
                        continue
                    source = draft
                    reopen_terminals = terminals and page.locator('.control-tabs [data-control-section="terminals"][aria-pressed="true"]').count()
                    page.reload(wait_until="domcontentloaded")
                    if reopen_terminals:
                        open_terminals()
                last = current
        finally:
            if browser.is_connected():
                context.unroute_all(behavior="wait")  # Let pending read handlers release their responses.
                browser.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project-root", type=Path, default=Path(__file__).resolve().parents[1])
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Fail if the dashboard differs from its source modules.")
    mode.add_argument("--force", action="store_true", help="Replace direct edits to the generated dashboard.")
    mode.add_argument("--installed", metavar="PRIVATE_IP", help="Show the real SD dashboard in Edge and apply verified presentation updates in place.")
    mode.add_argument("--live", metavar="PRIVATE_IP", help="Watch local dashboard edits in read-only Edge with real telemetry.")
    parser.add_argument("--page", choices=("overview", "battery", "controllers", "history", "controls", "terminals", "settings"), default="overview", help="Initial tab for the visible live editor.")
    args = parser.parse_args()
    try:
        if args.live or args.installed:
            live_dashboard(args.project_root.resolve(), args.installed or args.live, args.page, installed=bool(args.installed))
            raise SystemExit(0)
        changed = synchronize(args.project_root, check=args.check, force=args.force)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"Dashboard assembly failed: {exc}\n")
    print("Dashboard rebuilt." if changed else "Dashboard matches its sources.")
