"""Verify modular dashboard builds, portability and overwrite protection offline."""
from pathlib import Path
import gzip
import hashlib
import importlib.machinery
import os
import shutil
import tempfile
import types
import unittest

import sys
PROJECT_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PROJECT_ROOT / 'Tools'))  # Import from the operational tools directory.
from assemble_dashboard import UI, assemble, display_patch, synchronize

ROOT = PROJECT_ROOT
CHANGED_PART_BLOCK = 32
CHANGED_PART_STRIDE = 4
DASHBOARD_TRANSFER_CHUNK = 2800


def _changed_parts(previous, updated):
    """Build an offline copy/literal plan without changing either dashboard file."""
    blocks = {}
    last = len(previous) - CHANGED_PART_BLOCK
    for offset in range(0, max(0, last + 1), CHANGED_PART_STRIDE):
        blocks.setdefault(previous[offset:offset + CHANGED_PART_BLOCK], []).append(offset)
    operations = []
    literal = bytearray()
    cursor = 0
    while cursor < len(updated):
        best = None
        if cursor + CHANGED_PART_BLOCK <= len(updated):
            for source in blocks.get(updated[cursor:cursor + CHANGED_PART_BLOCK], ()):
                length = CHANGED_PART_BLOCK
                while (cursor + length < len(updated) and source + length < len(previous)
                       and updated[cursor + length] == previous[source + length]):
                    length += 1
                if best is None or length > best[1]:
                    best = (source, length)
        if best is None:
            literal.append(updated[cursor])
            cursor += 1
            continue
        if literal:
            operations.append(("literal", bytes(literal)))
            literal.clear()
        operations.append(("copy", best[0], best[1]))
        cursor += best[1]
    if literal:
        operations.append(("literal", bytes(literal)))
    return operations


def _reconstruct_changed_parts(previous, operations):
    """Decode the offline plan against the exact previous dashboard bytes."""
    result = bytearray()
    for operation in operations:
        if operation[0] == "literal":
            result.extend(operation[1])
        else:
            _, offset, length = operation
            result.extend(previous[offset:offset + length])
    return bytes(result)


def _simulate_dashboard_replace(active, target, interrupted_after=None):
    """Model staged 2,800-byte replacement with atomic activation after full receipt."""
    staged = bytearray()
    for offset in range(0, len(target), DASHBOARD_TRANSFER_CHUNK):
        if interrupted_after is not None and offset >= interrupted_after:
            return active, bytes(staged)
        staged.extend(target[offset:offset + DASHBOARD_TRANSFER_CHUNK])
    if hashlib.sha256(staged).digest() != hashlib.sha256(target).digest():
        return active, bytes(staged)
    return bytes(staged), None


class DashboardAssemblyTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("SOLSTICE_TEST_BROWSER"), "Set SOLSTICE_TEST_BROWSER to an installed Chromium browser")
    def test_delayed_history_and_settings(self):
        """Exercise the assembled dashboard with intercepted routes and no controller access."""
        from playwright.sync_api import sync_playwright
        html = assemble(ROOT).decode("utf-8")
        with sync_playwright() as engine:
            browser = engine.chromium.launch(executable_path=os.environ["SOLSTICE_TEST_BROWSER"])
            context = browser.new_context(viewport={"width": 393, "height": 852}, service_workers="block")
            context.route("**/*", lambda r: r.abort())
            seed = context.new_page()
            uri = (ROOT / UI / "Dashboard.html").as_uri()
            seed.route(uri, lambda r: r.fulfill(body=html, content_type="text/html"))
            seed.goto(uri)
            seed.wait_for_function("state && settings.modular_devices")
            fixture = seed.evaluate("({state,settings})")
            seed.close()
            policy = fixture["settings"]
            policy.update(fan_on_c=65, fan_off_c=38)
            snapshot = fixture["state"]
            snapshot.update(version="sim", modular_devices=policy["modular_devices"],
                            history_queries={"daily_summary": True}, history_cache_id="sim")
            pending, writes = [], []

            def answer(route):
                req = route.request
                if req.method != "GET":
                    writes.append(req.post_data_json)
                    route.fulfill(json={**policy, **writes[-1]})
                elif "/api/v1/settings" in req.url:
                    pending.append(route)
                elif req.url.endswith("/?page=settings"):
                    route.fulfill(body=html, content_type="text/html")
                else:
                    route.fulfill(json=snapshot)

            tab = context.new_page()
            tab.set_default_timeout(5000)
            tab.route("https://solstice-test.invalid/**", answer)
            tab.goto("https://solstice-test.invalid/?page=settings", wait_until="domcontentloaded")
            tab.wait_for_function("hasLiveDashboardState && !!dashboardSettingsRead")
            tab.wait_for_timeout(100)
            self.assertEqual(tab.locator("#settingsForm").count(), 0)
            self.assertEqual(len(pending), 1)
            pending.pop().fulfill(json=policy)
            # Start from the original full-width Settings directory.
            tab.locator('.settings-category[data-settings-category="devices"]').click()
            # Fan policy is a direct page in the same equipment list.
            tab.locator('[data-equipment-settings="temperature"]').first.click()
            self.assertEqual(tab.locator("#fan_on_c").input_value(), "65")
            # The shortcut opens the cabinet fan page, whose form owns its own save path.
            tab.evaluate("document.querySelector('#equipmentPolicyForm').requestSubmit()")
            tab.locator("#fan_on_c").fill("66")
            tab.evaluate("document.querySelector('#equipmentPolicyForm').requestSubmit()")
            tab.wait_for_function("settings.fan_on_c===66")
            self.assertEqual(writes, [{"fan_on_c": 66}])
            result = tab.evaluate("""async () => {
              const wait = n => new Promise(resolve => setTimeout(resolve,n)); // Hold replies until the corresponding assertion.
              let commands=0; // Count attempted equipment writes even though the page has no real network.
              window.fetch=async url=>{if(String(url).includes('/commands'))commands++;await wait(10);return new Response('{}',{status:503})}; // Fail both snapshot reads.
              for(const act of [()=>command('generator','automatic',true),()=>relayCommand(1,'on')]){stateLoadError='';const reading=refresh();await act();await reading} // Fail a refresh under each queue.
              stateLoadError=''; // Lay out a healthy History page using the existing fixture.
              let solar=0,battery=0,details=0,releaseSolar,releaseBattery; // Count independent starts while both owners are blocked.
              const graph=dailyGraph;dailyGraph=(...args)=>{details++;return graph(...args)}; // Detect work performed inside closed records.
              const today=historyDayStart(Date.now()/1000),id=configuredSolarHistoryNames()[0]; // Use the actual configured fixture.
              fetchPreparedDaily=async()=>{solar++;await new Promise(r=>releaseSolar=r);return [{epoch:today,controller:id,yield_kwh:0.123,quality:'calculated'}]}; // Hold the daily summary.
              readBatteryPageRows=async()=>{battery++;await new Promise(r=>releaseBattery=r);return [{device:'jbd',metric:'soc',unit:'%',quality:'measured',epoch:today,value:82}]}; // Hold battery readings separately.
              let eventReads=0,holdReads=0; // Count recent events separately from charging intervals. // Count an intentionally cancelled event request followed by a real retry.
              fetchWithTimeout=async(url,options)=>{ // Distinguish the two History endpoints under the intercepted transport.
                if(String(url).includes('/history/charge-holds?')){holdReads++;return {ok:true,json:async()=>({holds:[],ready:true})}} // Supply a valid policy response.
                if(!String(url).includes('/history/events'))throw Error('Unexpected History read '+url); // Reject accidental new requests.
                eventReads++;if(eventReads===1)await new Promise((r,reject)=>options.signal.addEventListener('abort',()=>reject(Error('cancelled'))));return {ok:true,json:async()=>({events:[]})}}; // No HTTP escapes the page.
              document.querySelector('[data-page=history]').click();render(); // A repaint must share both active reads.
              if(solar!==1||battery!==1)throw Error('History serialized or duplicated visible graph reads'); // No timing threshold is needed.
              releaseBattery();await wait(35); // The battery graph can finish first.
              const first=!!document.querySelector('svg[aria-label="history-battery-level"]'); // Check the real graph before releasing solar.
              releaseSolar();await wait(50); // Permit the optional events read to start.
              const closed=details;stopDashboardSharedReads(null,false);await wait(20); // Replacing a cancelled read must remain possible.
              await conceptLoadContext(); // Trigger an immediate same-view retry.
              const panel=document.querySelector('.history-more');panel.open=true;await wait(60); // Lazy records must still open.
              const expanded=details>0&&document.querySelector('.history-more').open; // Verify the restored expansion.
              const plotted=!!document.querySelector('.concept-solar [data-obs-bar-start]'); // Confirm the primary chart still exists.
              return {commands,solar,battery,first,closed,expanded,plotted,eventReads,holdReads}; // Include exact counters on regression.
            }""")
            self.assertEqual(result, dict(commands=0, solar=1, battery=1, first=True, closed=0,
                                          expanded=True, plotted=True, eventReads=2, holdReads=1))
            browser.close()

    @unittest.skipUnless(os.environ.get("SOLSTICE_TEST_BROWSER"), "Edge exercises actual device controls")
    def test_equipment_from_empty_settings(self):
        """Exercise every supported profile without sending a network command or seeding an installation."""
        from playwright.sync_api import sync_playwright
        with sync_playwright() as engine:
            browser = engine.chromium.launch(executable_path=os.environ["SOLSTICE_TEST_BROWSER"])
            try:
                context = browser.new_context(viewport={"width": 1376, "height": 852}, service_workers="block")
                html = assemble(ROOT).decode("utf-8")
                uri = (ROOT / UI / "Dashboard.html").as_uri()
                context.route("**/*", lambda r: r.fulfill(body=html, content_type="text/html") if r.request.url == uri else r.abort())
                tab = context.new_page()
                errors = []
                tab.on("pageerror", lambda error: errors.append(str(error)))
                tab.set_default_timeout(2200)
                tab.goto(uri)
                tab.wait_for_function("state && settings.modular_devices")
                tab.evaluate("""() => {
                    state.controllers=[];state.local_devices=[];state.modular_devices=[];
                    settings.modular_devices=[];settings.generator_installed=false;
                    mock.modular_devices=[];mock.controllers=[];mock.local_devices=[];
                    page='settings';settingsIndexOpen=true;settingsSection='devices';render();
                }""")
                self.assertEqual(tab.locator('.settings-layout.show-index .settings-system-hero').count(),1)
                tab.locator('.settings-category[data-settings-category="devices"]').click()
                choices = tab.evaluate("hardwareDeviceChoices().map(c=>[c.id,c.defaultConnection||c.connection])")
                self.assertEqual(len(choices),13)
                choices.extend([["SmartSolar30","USB"],["ProStar40","Ethernet"]])
                for number, (model, link) in enumerate(choices,1):
                    with self.subTest(model=model, transport=link):
                        self.assertEqual(tab.evaluate("settings.modular_devices.length"),0)
                        tab.set_viewport_size({"width": 393 if number%2 else 1376, "height":852})
                        tab.locator("#addHardware").click()
                        tab.locator(f'[data-choose-device="{model}"]').click()
                        form=tab.locator("#hardwareWizard")
                        if form.locator("#setup_transport").count():
                            form.locator("#setup_transport").select_option(link)
                        self.assertTrue(form.locator("#setup_name").input_value(),model)
                        self.assertEqual(form.locator('input[name="setup_role"]').count(),0)
                        credentials={"address":"192.0.2.34" if link=="Ethernet" else "AA:BB:CC:21:00:01" if link=="Bluetooth LE" else "TEST-01",
                                     "serial":"TEST-01","jbd_hardware_id":"TEST-JBD","jbd_software_version":"71",
                                     "key":"12"*16,"pairing_pin":"045621"}
                        for name,value in credentials.items():
                            field=form.locator('#setup_'+name)
                            if field.count():
                                field.fill(value)
                        if form.locator("select#setup_modbus_unit_id").count():
                            form.locator("select#setup_modbus_unit_id").select_option("1")
                        form.locator('button[type="submit"]').click()
                        self.assertEqual(tab.evaluate("settings.modular_devices.length"),1,tab.evaluate("document.querySelector('#wizardError')?.textContent"))
                        record=tab.evaluate("settings.modular_devices[0]")
                        self.assertEqual(record['type'],model)
                        self.assertTrue(record['role'])
                        self.assertEqual(record.get('transport') or record.get('connection'),link)
                        tab.locator('[data-equipment-detail]').first.click()
                        tab.locator('[data-device-page] #hardwareWizard').wait_for()
                        self.assertEqual(tab.locator('#modal.open').count(),0)
                        self.assertEqual(tab.locator('[data-device-page] details').count(),0)
                        self.assertNotIn("View history",tab.locator('[data-device-page]').inner_text())
                        self.assertFalse(tab.evaluate('document.documentElement.scrollWidth>window.innerWidth+1'))
                        self.assertNotIn("12"*16,tab.locator('[data-device-page]').inner_html())
                        tab.locator("#setup_name").fill("Updated unit")
                        tab.evaluate("refreshDevicePage()")
                        self.assertEqual(tab.locator("#setup_name").input_value(),"Updated unit")
                        commit=tab.locator('[data-device-page] [data-device-save] button')
                        self.assertEqual(commit.count(),1)  # All edits belong to one page-level Save.
                        commit.click()
                        tab.wait_for_function("settings.modular_devices[0].name==='Updated unit'")
                        tab.locator('[data-device-page] [data-device-save]').wait_for(state="hidden")
                        self.assertEqual(tab.locator('#setup_name').input_value(),"Updated unit")
                        tab.locator('.device-page-back').click()  # Reopen the same entry from its directory.
                        tab.locator('[data-equipment-detail]').first.click()
                        tab.locator("#wizardAskRemove").click()
                        tab.locator("#wizardBack").click()
                        self.assertEqual(tab.evaluate("settings.modular_devices.length"),1)
                        tab.locator("#wizardAskRemove").click()
                        tab.locator("#wizardRemove").click()
                        tab.wait_for_function("settings.modular_devices.length===0")
                        self.assertEqual(errors,[])
                        print("PASS",model,link,flush=True)
                    if tab.evaluate("settings.modular_devices.length||document.querySelector('#modal.open')!==null"):
                        break
            finally:
                browser.close()

    def copy(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        shutil.copytree(ROOT / UI / "Dashboard Source", root / UI / "Dashboard Source")
        return root

    def test_packaged_preview(self):
        self.assertFalse(synchronize(ROOT, check=True))
        output = assemble(ROOT)
        self.assertNotIn(b"@include", output)
        self.assertNotIn(b"<script src=", output)
        self.assertNotIn(b'<link rel="stylesheet"', output)
        self.assertLess(output.index(b"solsticeFirstSnapshot"), output.index(b"<style>"))
        self.assertLess(output.index(b"var PREVIEW="), output.index(b"if(PREVIEW)"))
        self.assertIn(b"Simulated UMC-1", output)

    def test_changed_parts_reconstructs_prior_and_working_dashboard(self):
        working = (ROOT / UI / "Dashboard.html").read_bytes()
        prior = b"<!-- previous build -->\n" + working.replace(b'Solstice', b'Previous preview')
        self.assertEqual(working, assemble(ROOT))
        self.assertNotEqual(prior, working)
        operations = _changed_parts(prior, working)
        reconstructed = _reconstruct_changed_parts(prior, operations)
        self.assertEqual(reconstructed, working)
        self.assertEqual(hashlib.sha256(reconstructed).digest(), hashlib.sha256(working).digest())
        copied = sum(operation[2] for operation in operations if operation[0] == "copy")
        literals = sum(len(operation[1]) for operation in operations if operation[0] == "literal")
        self.assertGreater(copied, 0)
        self.assertLess(literals, len(working))

    def test_interrupted_dashboard_replacement_keeps_active_until_exact_retry(self):
        working = (ROOT / UI / "Dashboard.html").read_bytes()
        prior = b"<!-- previous build -->\n" + working.replace(b'Solstice', b'Previous preview')
        previous_gzip = gzip.compress(prior, compresslevel=9, mtime=0)
        target_gzip = gzip.compress(working, compresslevel=9, mtime=0)
        interruption = DASHBOARD_TRANSFER_CHUNK * 2
        active, partial = _simulate_dashboard_replace(previous_gzip, target_gzip, interruption)
        self.assertEqual(active, previous_gzip)
        self.assertIsNotNone(partial)
        self.assertLess(len(partial), len(target_gzip))
        active, staged = _simulate_dashboard_replace(active, target_gzip)
        self.assertIsNone(staged)
        self.assertEqual(active, target_gzip)
        self.assertEqual(gzip.decompress(active), working)
        self.assertEqual(hashlib.sha256(active).hexdigest(), hashlib.sha256(target_gzip).hexdigest())

    def test_regeneration_preserves_edits(self):
        root = self.copy()
        preview = root / UI / "Dashboard.html"
        self.assertTrue(synchronize(root))
        self.assertFalse(synchronize(root))
        original = preview.read_bytes()
        css = root / UI / "Dashboard Source" / "base.css"
        css.write_bytes(b"\xef\xbb\xbf" + css.read_bytes().replace(b"\n", b"\r\n"))
        self.assertEqual(original, assemble(root))
        css.write_bytes(css.read_bytes() + b"/* change */")
        with self.assertRaisesRegex(ValueError, "stale"):
            synchronize(root, check=True)
        self.assertEqual(preview.read_bytes(), original)
        self.assertTrue(synchronize(root))
        self.assertIn(b"/* change */\n", preview.read_bytes())
        preview.write_bytes(b"direct manual edit")
        with self.assertRaisesRegex(ValueError, "edited directly"):
            synchronize(root)
        self.assertEqual(preview.read_bytes(), b"direct manual edit")
        self.assertTrue(synchronize(root, force=True))
        self.assertFalse(synchronize(root, check=True))

    def test_invalid_sources_do_not_replace_preview(self):
        root = self.copy()
        src = root / UI / "Dashboard Source"
        template = src / "dashboard.html"
        original = template.read_text(encoding="utf-8")
        self.assertTrue(synchronize(root))
        preview = root / UI / "Dashboard.html"
        data = preview.read_bytes()
        for bad in ("../escape.js", "not-installed.js", "base.css", "bootstrap.js"):
            with self.subTest(invalid=bad):
                template.write_bytes(original.replace("startup.js", bad).encode("utf-8"))
                with self.assertRaises((OSError, ValueError)):
                    synchronize(root)
                self.assertEqual(preview.read_bytes(), data)
        template.write_bytes(original.encode("utf-8"))
        extra = src / "unused.js"
        extra.write_bytes(b"ignored")
        with self.assertRaisesRegex(ValueError, "Unused"):
            synchronize(root)
        extra.unlink()
        (src / "startup.js").write_bytes(b"</sCript>")
        with self.assertRaisesRegex(ValueError, "closing"):
            synchronize(root)
        self.assertEqual(preview.read_bytes(), data)

    def test_in_place_refresh_preserves_startup_and_replaces_only_changed_view(self):
        before = b'<style>main{color:blue}</style><script>function render(){return "old"} const a=1;</script>'
        after = before.replace(b"old", b"new").replace(b"blue", b"green")
        self.assertEqual(display_patch(before, after), {"styles": ["main{color:green}"], "functions": ['function render(){return "new"}']})
        self.assertIsNone(display_patch(before, after.replace(b"a=1", b"a=2")))

    def test_in_place_refresh_rejects_changed_non_display_helper(self):
        # A helper change must not be reported as an applied display-only patch.
        before = b'''<style>.old{color:red}</style><script>
function render(){return formatMeasurement();}
function formatMeasurement(){return "old";}
</script>'''
        after = before.replace(b'return "old"', b'return "new"')
        self.assertIsNone(display_patch(before, after))


class LiveEditorWatcherTests(unittest.TestCase):
    """Exercise the real watcher loop with a temporary source tree and fake Edge."""

    def _source_tree(self, root):
        """Create the smallest complete dashboard source set accepted by assemble()."""
        source = root / UI / 'Dashboard Source'
        source.mkdir(parents=True)
        (source / 'dashboard.html').write_text('''<style>\n/* @include base.css */\n</style>\n<script id="solstice-startup">\n/* @include startup.js */\n/* @include communications.js */\n/* @include bootstrap.js */\n</script>\n''', encoding='utf-8')
        (source / 'base.css').write_text('main{color:blue;}\n', encoding='utf-8')
        (source / 'startup.js').write_text('var PREVIEW=true; function render(){return "old";}\n', encoding='utf-8')
        (source / 'communications.js').write_text('function liveCommunication(){return true;}\n', encoding='utf-8')
        (source / 'bootstrap.js').write_text('function boot(){return true;}\n', encoding='utf-8')
        return source

    def test_live_watcher_applies_once_preserves_draft_recovers_invalid_edit_and_terminates(self):
        """One style edit, a draft-held code edit, invalid-save recovery and close are bounded."""
        import assemble_dashboard

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = self._source_tree(root)
            ticks = [0]

            def write(path, value):
                """Make each mocked editor save produce a distinct source timestamp."""
                path.write_text(value, encoding='utf-8')
                ticks[0] += 1
                stamp = 1_800_000_000_000_000_000 + ticks[0] * 1_000_000
                os.utime(path, ns=(stamp, stamp))

            class FakePage:
                """Provide only the browser methods used by live_dashboard()."""
                def __init__(self, actions):
                    self.actions = actions
                    self.url = 'http://192.168.50.2/'
                    self.closed = False
                    self.style_patches = 0
                    self.draft_checks = 0
                    self.reloads = 0
                    self.goto_count = 0
                    self.draft_active = True

                def goto(self, url, **kwargs):
                    """Record the initial local navigation without opening a network page."""
                    self.goto_count += 1
                    self.url = url
                    return types.SimpleNamespace(status=200)

                def wait_for_timeout(self, milliseconds):
                    """Apply one deterministic editor event per watcher polling turn."""
                    if self.actions:
                        self.actions.pop(0)()
                    else:
                        self.closed = True

                def is_closed(self):
                    """Expose the owned window termination state."""
                    return self.closed

                def bring_to_front(self):
                    """Match the visible-editor handoff without a native window."""
                    return None

                def evaluate(self, script, argument=None):
                    """Answer style replacement and unsaved-draft guards only."""
                    if argument is not None:
                        self.style_patches += 1
                        return True
                    if 'data-setting-draft' in script or 'settingsTabDrafts' in script:
                        self.draft_checks += 1
                        return self.draft_active
                    return True

                def reload(self, **kwargs):
                    """Count a full reload after a compatible patch is no longer safe."""
                    self.reloads += 1

            page = None
            def style_edit():
                """Change only CSS so the watcher can patch without navigation."""
                write(source / 'base.css', 'main{color:green;}\n')

            def display_edit_while_draft():
                """Change a display function while an owner draft is active."""
                write(source / 'startup.js', 'var PREVIEW=true; function render(){return "draft-safe";}\n')

            def invalid_edit():
                """Model an editor save that temporarily empties a required module."""
                write(source / 'startup.js', '')

            def recovered_edit():
                """Restore valid source while retaining the draft guard."""
                write(source / 'startup.js', 'var PREVIEW=true; function render(){return "recovered";}\n')

            def final_edit():
                """Clear the draft and make one later change eligible for reload."""
                page.draft_active = False
                write(source / 'startup.js', 'var PREVIEW=true; function render(){return "final";}\n')

            actions = [style_edit, display_edit_while_draft, invalid_edit, recovered_edit, final_edit]
            page = FakePage(actions)

            class FakeContext:
                """Contain the fake tab and route registrations for one editor session."""
                def route(self, pattern, handler):
                    """Accept the read-only route registration without invoking it."""
                    return None

                def route_web_socket(self, pattern, handler):
                    """Accept the websocket block used by the local editor."""
                    return None

                def new_page(self):
                    """Return the single owned fake editor tab."""
                    return page

                def unroute_all(self, **kwargs):
                    """Release mocked routes during normal editor shutdown."""
                    return None

            class FakeBrowser:
                """Track browser shutdown so the loop cannot leak an owned window."""
                def __init__(self):
                    self.context = FakeContext()
                    self.closed = False

                def new_context(self, **kwargs):
                    """Return the isolated fake browser context."""
                    return self.context

                def is_connected(self):
                    """Remain connected until the watcher closes the browser."""
                    return not self.closed

                def close(self):
                    """Record the required browser cleanup."""
                    self.closed = True

            browser = FakeBrowser()
            driver_module = types.ModuleType('playwright')
            driver_module.__spec__ = importlib.machinery.ModuleSpec('playwright', loader=None)
            sync_module = types.ModuleType('playwright.sync_api')
            sync_module.__spec__ = importlib.machinery.ModuleSpec('playwright.sync_api', loader=None)

            class FakeDriver:
                """Implement sync_playwright() as a context manager."""
                chromium = types.SimpleNamespace(launch=lambda **kwargs: browser)

                def __enter__(self):
                    """Provide the fake driver to live_dashboard()."""
                    return self

                def __exit__(self, *exc):
                    """Leave cleanup to live_dashboard()'s browser.close()."""
                    return False

            sync_module.sync_playwright = lambda: FakeDriver()
            previous_playwright = sys.modules.get('playwright')
            previous_sync = sys.modules.get('playwright.sync_api')
            sys.modules['playwright'] = driver_module
            sys.modules['playwright.sync_api'] = sync_module
            try:
                assemble_dashboard.live_dashboard(root, '192.168.50.2', 'overview')
            finally:
                if previous_playwright is None:
                    sys.modules.pop('playwright', None)
                else:
                    sys.modules['playwright'] = previous_playwright
                if previous_sync is None:
                    sys.modules.pop('playwright.sync_api', None)
                else:
                    sys.modules['playwright.sync_api'] = previous_sync

            self.assertEqual(page.style_patches, 1, 'one style save must apply once')
            self.assertGreaterEqual(page.draft_checks, 2, 'draft guard must run for compatible edits')
            self.assertEqual(page.reloads, 1, 'only the final edit may reload after draft release')
            self.assertEqual(page.goto_count, 1, 'the watcher must not reopen the tab per edit')
            self.assertTrue(page.closed, 'the fake editor must terminate cleanly')
            self.assertTrue(browser.closed, 'the owned browser must close on termination')


if __name__ == "__main__":
    unittest.main()
