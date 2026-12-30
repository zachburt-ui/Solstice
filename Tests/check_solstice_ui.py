"""Optional offline layout checks for the Solstice preview. Uses an existing Edge or Chrome."""
import argparse
import html
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

PAGES = ("overview", "battery", "controllers", "history", "controls", "settings")
SIZES = ((393, 852), (1440, 1000))
GUARD = """<meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data:; font-src data:; connect-src 'none'; form-action 'none'; base-uri 'none'">
<script>
window.uiCheckErrors = [];
addEventListener('error', event => uiCheckErrors.push(event.message));
addEventListener('unhandledrejection', event => uiCheckErrors.push(String(event.reason)));
window.fetch = () => {uiCheckErrors.push('Unexpected fetch in local preview'); throw Error('Offline only')};
</script>"""
PROBE = """<script>
addEventListener('load', () => setTimeout(() => {
 const tab = new URLSearchParams(location.search).get('page'), issues = window.uiCheckErrors;
 const get = s => document.querySelector(s), all = s => [...document.querySelectorAll(s)];
 const check = (ok, message) => {if (!ok) issues.push(message)};
 const bounds = name => check(document.documentElement.scrollWidth <= innerWidth + 2, name+' exceeds viewport');
 const separate = (a, b) => {
   const x = get(a).getBoundingClientRect(), y = get(b).getBoundingClientRect();
   check(x.width && y.width && (x.right<=y.left+1 || x.bottom<=y.top+1 || y.right<=x.left+1 || y.bottom<=x.top+1), a+' overlaps '+b);
 };
 try {
   check(location.protocol==='file:' && window.PREVIEW===true, 'Local preview mode required');
   check(get('#app .page-heading h1')?.offsetWidth, 'Missing title');
   check(get('#nav [aria-current="page"]')?.dataset.page===tab, 'Wrong selected tab');
   check(all('#nav button[data-page]').length===6, 'Incomplete navigation');
   bounds(tab);
   if(tab==='battery'){
     separate('.battery-hero .gauge-number','.battery-pack-power');
     separate('.battery-pack-power','.reserve-measures');
   }
   if(tab==='controllers') separate('.solar-now','.solar-day');
   if(tab==='controls') separate('.page-heading h1','.controls-jumps');
   if(tab==='history') for (const item of all('.obs-history-tab'))
     check(item.scrollWidth<=item.clientWidth+2,'Clipped tab '+item.textContent);
   if(tab==='overview'){
     get('.map-device[data-device]').click();
     check(get('#modal.open #deviceDetailTitle')?.offsetWidth,'Device details did not open');
     bounds('Device details');
     get('#close').click();
   }
   if(tab==='settings'){
     const buttons=all('.settings-navigation button[data-settings-category]');
     check(buttons.length>0,'Missing settings directory');
     for (const button of buttons){
       const name=button.dataset.settingsCategory;
       button.click();
       check(get('[data-settings-panel="'+name+'"]')?.offsetWidth,'Hidden settings panel '+name);
       bounds('Settings '+name);
     }
   }
 } catch(error) {issues.push(String(error))}
 parent.postMessage({key:tab+'-'+innerWidth,issues},'*');
},500));
</script>"""
WRAPPER = """<!doctype html><meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline'; frame-src file:">
<pre id="report"></pre><script>
const cases = CASES, results = {}, pending = new Map();
addEventListener('message',e=>{
 if(!pending.has(e.source))return;
 const key=pending.get(e.source);
 results[key]=e.data.key===key ? e.data.issues : ['Unexpected viewport '+e.data.key];
 pending.delete(e.source);
 if(pending.size===0)document.querySelector('#report').textContent=JSON.stringify(results);
});
for(const [tab,width,height] of cases){
 const frame=document.createElement('iframe');
 frame.width=width; frame.height=height; frame.src='preview.html?page='+tab;
 document.body.appendChild(frame); pending.set(frame.contentWindow,tab+'-'+width);
}
</script>"""


def installed_browser():
    for key in ("ProgramFiles(x86)", "ProgramFiles", "LOCALAPPDATA"):
        if key in os.environ:
            for path in ("Microsoft/Edge/Application/msedge.exe", "Google/Chrome/Application/chrome.exe"):
                browser = Path(os.environ[key]) / path
                if browser.is_file():
                    return str(browser)
    return next((shutil.which(name) for name in ("msedge", "google-chrome", "chromium", "chromium-browser")
                 if shutil.which(name)), None)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--browser", default=installed_browser(), help="Path to Edge or Chrome")
    parser.add_argument("--dashboard", type=Path, default=Path(__file__).resolve().parents[1] /
                        "Firmware" / "Dashboard" / "Dashboard.html")
    args = parser.parse_args()
    if not args.browser:
        parser.error("No browser found. Specify your existing Edge or Chrome executable with --browser.")
    source = args.dashboard.read_text(encoding="utf-8")
    if 'var PREVIEW=location.protocol==="file:"' not in source or '<head>' not in source:
        parser.error("Use the uncompressed Solstice Dashboard.html.")
    cases = [(tab, w, h) for w, h in SIZES for tab in PAGES]
    with tempfile.TemporaryDirectory(prefix="solstice-ui-", ignore_cleanup_errors=True) as directory:
        temp = Path(directory)
        wrapper = temp / "check.html"
        preview = source.replace("<head>", "<head>" + GUARD, 1).replace("</body>", PROBE + "</body>", 1)
        (temp / "preview.html").write_text(preview, encoding="utf-8")
        wrapper.write_text(WRAPPER.replace("CASES", json.dumps(cases)), encoding="utf-8")
        command = [args.browser, "--headless", "--dump-dom", "--virtual-time-budget=6000",
                   "--no-first-run", "--no-default-browser-check", "--disable-extensions",
                   "--disable-background-networking", "--disable-sync", "--disable-component-update",
                   "--host-resolver-rules=MAP * ~NOTFOUND", "--user-data-dir=" + str(temp / "profile"),
                   wrapper.as_uri()]
        try:
            run = subprocess.run(command, capture_output=True, timeout=60, encoding="utf-8", errors="replace")
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise SystemExit(f"Could not complete the local preview check. {exc}") from exc
        report = re.search(r'<pre id="report">([^<]+)</pre>', run.stdout)
        if run.returncode or not report:
            raise SystemExit("Browser did not complete the preview checks.\n" + run.stderr[-900:])
        results = json.loads(html.unescape(report[1]))
        failures = 0
        for tab, width, _ in cases:
            key = f"{tab}-{width}"
            issues = results.get(key, ["No result"])
            print(key, " / ".join(issues) if issues else "OK")
            failures += bool(issues)
        return int(failures > 0)


if __name__ == "__main__":
    raise SystemExit(main())
