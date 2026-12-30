"""Offline regression tests for the Windows management client. All identity data is synthetic."""
import base64
import hashlib
import hmac
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from urllib.parse import parse_qs, urlsplit

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec

import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'Tools'))  # Import from the operational tools directory.
import solstice_management as api


def point(private):
    return private.public_key().public_bytes(
        serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)


class ManagementTests(unittest.TestCase):
    def test_tasks_delivery_warnings_use_fake_inputs_without_status_reads(self):
        """The task reporter warns on an uninstalled deployment but ignores source-only evidence."""
        powershell = shutil.which('powershell.exe')
        if not powershell:
            self.skipTest('Windows PowerShell is unavailable')
        script = Path(__file__).resolve().parents[1] / 'Solstice.ps1'
        command = """
. '{script}' | Out-Null
$deployment = Get-SolsticeCompletedDeliveryWarning -Title 'Installed transfer release' -Result 'Physical transfer remains outstanding.'
$source = Get-SolsticeCompletedDeliveryWarning -Title 'Controller source review' -Result 'No live write.'
$offline = @(Get-SolsticeDeliveryWarnings -Running $null -Retained 'v4.0.5' -Recorded 'v4.0.0' -RouteName 'VPN')
if (!$deployment -or $source -or $offline.Count -ne 1 -or $offline[0] -notmatch 'unverified') {{ throw 'Delivery warning regression.' }}
""".format(script=str(script).replace("'", "''"))
        result = subprocess.run([powershell, '-NoProfile', '-NonInteractive', '-Command', command],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_offline_transfer_timing(self):
        for source, destination in [('line_power', 'inverter'), ('inverter', 'line_power')]:
            events = []
            def write(at, target):
                events.extend([dict(event='requested', at_us=at, target=target),
                               dict(event='driver_confirmed', at_us=at + 80, target=target)])
            def position(at, side):
                for kind, delay in [('raw', 0), ('qualified', 100000)]:
                    events.append(dict(event=kind, at_us=at+delay, gap_us=50000, inverter=1, line_power=1,
                                       output=int(side is not None), inverter_contact=int(side=='inverter'),
                                       line_power_contact=int(side=='line_power')))
            write(100000, source)
            position(180000, source)
            write(600000, 'off')
            position(800000, None)
            write(1900000, destination)
            position(1980000, destination)
            capture = dict(boot_id='one', transfer=dict(dual=True, overwritten=0, events=events))
            expected = dict(source=source, destination=destination, release_us=300000,
                            open_to_request_us=1000000, pickup_us=180000)
            self.assertEqual(api.transfer_report(capture)['observed_transfers'], [expected])
            wrapped = dict(boot_id='one', transfer=dict(dual=True, overwritten=8, events=events[1:]))
            with self.assertRaises(ValueError):
                api.transfer_report(wrapped)  # The beginning of this specific transfer was overwritten.
            wrapped['transfer']['events'] = events
            self.assertEqual(api.transfer_report(wrapped)['observed_transfers'], [expected])
            for index, change in [(7, dict(gap_us=0)), (7, dict(output=None)), (6, dict(output=1)), (8, dict(at_us=1)),
                                  (9, dict(event='driver_failed')), (9, dict(target='off')),
                                  (10, dict(line_power_contact=1, inverter_contact=1)), (11, dict(output=0))]:
                changed = events.copy()
                changed[index] = dict(events[index], **change)
                with self.assertRaises(ValueError):
                    api.transfer_report(dict(boot_id='one', transfer=dict(dual=True, overwritten=0, events=changed)))
            capture['transfer']['events'] = events[:-1]
            with self.assertRaises(ValueError):
                api.transfer_report(capture)
            with self.assertRaises(ValueError):
                api.transfer_report(dict(transfer=capture['transfer']))

    def test_pickup_report_separates_attempts_from_release(self):
        def inputs(at, kind, contact=None, output=0):
            return dict(at_us=at, event=kind, gap_us=10, inverter=1, line_power=1, output=output,
                        inverter_contact=int(contact == 'inverter'), line_power_contact=int(contact == 'line_power'))

        def driver(at, kind, side):
            return dict(at_us=at, event=kind, target=side)

        events = [inputs(100, 'raw'), inputs(150, 'qualified'), driver(200, 'requested', 'inverter'),
                  driver(210, 'driver_confirmed', 'inverter'), driver(1200, 'requested', 'off'),
                  driver(1210, 'driver_confirmed', 'off'), inputs(1250, 'raw', 'inverter', 1),
                  inputs(1300, 'raw'), driver(1600, 'requested', 'line_power'),
                  driver(1615, 'driver_confirmed', 'line_power'), inputs(1700, 'raw', 'line_power'),
                  inputs(1710, 'qualified', 'line_power', None), inputs(1750, 'raw', 'line_power', 1),
                  inputs(1800, 'qualified', 'line_power', 1)]
        trace = dict(boot_id='test', transfer=dict(dual=True, overwritten=0, events=events))
        first, second = api.pickup_report(trace)['observed_requests']
        self.assertEqual(first['last_inputs_before_request']['raw']['at_us'], 100)
        self.assertEqual(first['pickup']['readback']['after_request_us'], 10)
        self.assertEqual(first['pickup']['samples'], [])  # A later manual movement cannot confirm this command.
        self.assertEqual(first['releases'][0]['after_pickup_request_us'], 1000)
        self.assertEqual(first['releases'][0]['samples'][0]['after_request_us'], 50)
        self.assertEqual(second['last_inputs_before_request']['raw']['at_us'], 1300)
        self.assertEqual(second['pickup']['target'], 'line_power')
        self.assertEqual(second['releases'], [])
        samples = second['pickup']['samples']
        self.assertEqual([v['output'] for v in samples], [0, None, 1, 1])
        self.assertEqual([v['after_request_us'] for v in samples], [100, 110, 150, 200])
        self.assertTrue(all(v['gap_us'] == 10 for v in samples))
        with self.assertRaises(ValueError):
            api.transfer_report(trace)  # One confirmed side is not a complete changeover.

    def test_pickup_report_handles_incomplete_and_failed_drivers(self):
        events = [dict(at_us=1, event='driver_confirmed', target='line_power'),
                  dict(at_us=2, event='requested', target='off'),
                  dict(at_us=3, event='driver_confirmed', target='off'),
                  dict(at_us=4, event='requested', target='inverter')]
        trace = dict(boot_id='test', transfer=dict(dual=True, overwritten=7, events=events))
        attempt, = api.pickup_report(trace)['observed_requests']
        self.assertIsNone(attempt['pickup']['readback'])
        self.assertEqual(attempt['last_inputs_before_request'], {})
        events.append(dict(at_us=5, event='driver_failed', target='inverter'))
        attempt, = api.pickup_report(trace)['observed_requests']
        self.assertEqual(attempt['pickup']['readback']['result'], 'driver_failed')
        events[-1]['target'] = 'line_power'
        with self.assertRaises(ValueError):
            api.pickup_report(trace)
        events[-1] = dict(at_us=5, event='requested', target='off')
        with self.assertRaisesRegex(ValueError, 'Missing relay readback'):
            api.pickup_report(trace)
        trace['transfer']['events'] = events[:1]
        self.assertEqual(api.pickup_report(trace)['observed_requests'], [])

    def test_offline_transfer_conversion(self):
        c = {'Spare output channel': 8, 'Spare input 1 channel': 0, 'Spare input 2 channel': 0,
             'Use camper output voltage feedback': True, 'Generator automatic enabled': True,
             'Default automation output active high': True, 'Water heater output channel': 0}
        for ch, role in enumerate(['Source B', 'Camper AC', 'Transfer position A', 'Transfer position B'], 2):
            c[role + ' input channel'] = ch
            c[role + ' input active low'] = ch != 5
        for ch, role in [(2, 'Transfer assist'), (4, 'Camper DC'), (5, 'Cabinet fan')]:
            c[role + ' output channel'] = ch
            c[role + ' output active high'] = True
        ds = [dict(zip(('ID', 'Type', 'Input channel', 'Output channel'), row))
              for row in [('inverter', 'Inverter', 1, 1), ('ac_charger', 'AC Charger', 0, 3)]]
        for d in ds:
            d.update({'Enabled': True, 'Connection': 'Board I/O', 'Output active high': True,
                      'Manual mode': -1, 'Input active low': True, 'Name': 'secret', 'Encryption key': 'secret'})
        data = {'Format': 1, 'Generation': 100, 'Checksum': 10, 'Settings': {'Controller': c, 'Devices': ds}}
        out = api.prepare_dual(data, 2, 3, 8)
        self.assertEqual(ds[1]['Output channel'], 3)
        report = api.io_report(out)
        self.assertNotIn('secret', json.dumps(report))
        self.assertEqual(report['channels']['DI5'][0]['active'], 'high')
        self.assertEqual(report['channels']['RO3'][0]['role'], 'Line Power contactor')
        self.assertIn('AC Charger', report['channels']['RO8'][0]['role'])
        self.assertEqual(report['conflicts'], [])
        self.assertEqual(report['battery_chemistry'], 'lifepo4')
        self.assertEqual(report['battery_capacity_ah'], 0.0)
        self.assertEqual(report['battery_monitor_id'], 'auto')
        with tempfile.TemporaryDirectory() as folder:
            original, corrected = Path(folder)/'base.json', Path(folder)/'review.json'
            controller = out['Settings']['Controller']
            controller['Transfer hardware']['Keep off on restart'] = True
            original.write_text(json.dumps(out), encoding='utf-8')
            controller['Transfer position A input channel'] = 5
            controller['Transfer position B input channel'] = 4
            corrected.write_text(json.dumps(out), encoding='utf-8')
            sketch = (Path(__file__).resolve().parents[1]/'Firmware'/'Flash_Logging.ino').read_text(encoding='utf-8')
            result = api.stage_transfer_position_swap(sketch, original, corrected)
            self.assertEqual(result, sketch.replace('positionSwap[] = {0, 0, 0, 0}', 'positionSwap[] = {100U, 10U, 4U, 5U}'))
            self.assertRaises(ValueError, api.stage_transfer_position_swap, sketch, original, original)
            controller['Transfer hardware']['Keep off on restart'] = False
            corrected.write_text(json.dumps(out), encoding='utf-8')
            self.assertRaises(ValueError, api.stage_transfer_position_swap, sketch, original, corrected)
            controller['Transfer hardware']['Keep off on restart'] = True
            controller['Transfer position A input active low'] = False
            corrected.write_text(json.dumps(out), encoding='utf-8')
            self.assertRaises(ValueError, api.stage_transfer_position_swap, sketch, original, corrected)
        self.assertRaises(ValueError, api.prepare_dual, data, 3, 2, 8)
        c['Cabinet fan output channel'] = 3
        self.assertRaises(ValueError, api.prepare_dual, data, 2, 3, 8)
        c['Cabinet fan output channel'] = 5
        c['Camper AC input channel'] = 0
        self.assertRaises(ValueError, api.prepare_dual, data, 2, 3, 8)
        c['Camper AC input channel'] = 3
        ds.extend([{'Enabled': True, 'Type': 'PZEM-017', 'Connection': 'RS485', 'Modbus unit': 2},
                   {'Enabled': True, 'Type': 'JRTH424', 'Purpose': 'Cabinet', 'Connection': 'RS485', 'Modbus unit': 2}])
        self.assertIn('RS485 unit 2', api.io_report(data)['conflicts'][0])

    def test_redacted_io_report_keeps_independent_shunt_metadata(self):
        controller = {'Spare output channel': 8, 'Spare input 1 channel': 0, 'Spare input 2 channel': 0,
                      'Use camper output voltage feedback': True, 'Generator automatic enabled': True,
                      'Default automation output active high': True, 'Water heater output channel': 0}
        for channel, role in enumerate(['Source B', 'Camper AC', 'Transfer position A', 'Transfer position B'], 2):
            controller[role + ' input channel'] = channel
            controller[role + ' input active low'] = True
        for channel, role in [(2, 'Transfer assist'), (4, 'Camper DC'), (5, 'Cabinet fan')]:
            controller[role + ' output channel'] = channel
            controller[role + ' output active high'] = True
        controller['Battery configuration'] = {'Chemistry': 'custom', 'Capacity (Ah)': '460.5', 'Monitor ID': 'house_shunt'}
        devices = [
            {'ID': 'inverter', 'Type': 'Inverter', 'Enabled': True, 'Connection': 'Board I/O',
             'Input channel': 1, 'Output channel': 1, 'Input active low': True, 'Output active high': True,
             'Name': 'Inverter', 'Encryption key': 'do-not-export'},
            {'ID': 'house_shunt', 'Type': 'SmartShunt', 'Enabled': True, 'Connection': 'Bluetooth LE',
             'Name': 'House bank shunt', 'Purpose': 'Battery bank',
             'Shunt rating (A)': 0, 'Shunt orientation': 'normal', 'Address': 'AA:BB:CC:DD:EE:01',
             'Encryption key': 'private-house-key'},
            {'ID': 'inverter_shunt', 'Type': 'SmartShunt', 'Enabled': True, 'Connection': 'Bluetooth LE',
             'Name': 'Inverter shunt', 'Purpose': 'Inverter AC loads',
             'Shunt rating (A)': 100, 'Shunt orientation': 'reversed', 'Address': 'AA:BB:CC:DD:EE:02',
             'Encryption key': 'private-inverter-key'},
            {'Enabled': True, 'ID': 'jbd-2', 'Name': 'Auxiliary pack', 'Type': 'JBD',
             'Purpose': 'Auxiliary battery', 'Icon': 'battery', 'Connection': 'Bluetooth LE',
             'Address': 'AA:BB:CC:DD:EE:03', 'Encryption key': 'private-jbd-key',
             'Pairing PIN': '', 'Serial': '', 'Modbus unit': 1, 'Manual mode': 0,
             'Display order': 2, 'JBD hardware identity': 'PACK-B', 'JBD software version': 43},
        ]
        document = {'Format': 1, 'Generation': 101, 'Checksum': 11,
                    'Settings': {'Controller': controller, 'Devices': devices}}
        report = api.io_report(document)
        self.assertEqual(report['devices'][1]['role'], 'Battery bank')
        self.assertEqual(report['devices'][2]['role'], 'Inverter DC')
        self.assertIsNone(report['devices'][1]['shunt_rating_a'])
        self.assertEqual(report['devices'][1]['shunt_orientation'], 'normal')
        self.assertEqual(report['devices'][2]['shunt_rating_a'], 100)
        self.assertEqual(report['devices'][2]['shunt_orientation'], 'reversed')
        self.assertEqual(report['battery_chemistry'], 'custom')
        self.assertEqual(report['battery_capacity_ah'], 460.5)
        self.assertEqual(report['battery_monitor_id'], 'house_shunt')
        self.assertEqual(report['devices'][3], {'index': 4, 'type': 'JBD', 'enabled': True})
        self.assertNotIn('private-house-key', json.dumps(report))
        self.assertNotIn('AA:BB:CC:DD:EE:01', json.dumps(report))
        self.assertNotIn('House bank shunt', json.dumps(report))
        self.assertNotIn('private-jbd-key', json.dumps(report))
        self.assertNotIn('AA:BB:CC:DD:EE:03', json.dumps(report))
        self.assertNotIn('PACK-B', json.dumps(report))
        devices[2]['Shunt orientation'] = 'sideways'
        with self.assertRaises(ValueError):
            api.io_report(document)
        devices[2]['Shunt orientation'] = 'reversed'
        controller['Battery configuration']['Monitor ID'] = 'inverter_shunt'
        with self.assertRaisesRegex(ValueError, 'Battery monitor ID'):
            api.io_report(document)
        controller['Battery configuration']['Monitor ID'] = 'house_shunt'
        devices[1]['Purpose'] = 'Unassigned shunt'
        with self.assertRaisesRegex(ValueError, 'SmartShunt purpose'):
            api.io_report(document)

    def test_redacted_io_report_exports_jrth_identity_and_keeps_pzem_units(self):
        # Keep this fixture limited to saved assignments; no live sensor state is present.
        controller = {'Spare output channel': 8, 'Spare input 1 channel': 0, 'Spare input 2 channel': 0,
                      'Use camper output voltage feedback': True, 'Generator automatic enabled': True,
                      'Default automation output active high': True, 'Water heater output channel': 0}
        for channel, role in enumerate(['Source B', 'Camper AC', 'Transfer position A', 'Transfer position B'], 2):
            controller[role + ' input channel'] = channel
            controller[role + ' input active low'] = True
        for channel, role in [(2, 'Transfer assist'), (4, 'Camper DC'), (5, 'Cabinet fan')]:
            controller[role + ' output channel'] = channel
            controller[role + ' output active high'] = True
        devices = [
            {'ID': 'inverter', 'Type': 'Inverter', 'Enabled': True, 'Connection': 'Board I/O',
             'Input channel': 1, 'Output channel': 1, 'Input active low': True, 'Output active high': True},
            {'ID': 'ac_meter', 'Type': 'PZEM-016', 'Enabled': True, 'Connection': 'RS485',
             'Modbus unit': 1, 'Name': 'Line Power meter', 'Purpose': 'Line Power'},
            {'ID': 'dc_meter', 'Type': 'PZEM-017', 'Enabled': True, 'Connection': 'RS485',
             'Modbus unit': 2, 'Name': 'DC meter', 'Purpose': 'Camper DC loads'},
            {'ID': 'cabinet_sensor', 'Type': 'JRTH424', 'Enabled': True, 'Connection': 'RS485',
             'Modbus unit': 3, 'Name': 'Cabinet air', 'Purpose': 'Cabinet',
             'Address': 'private-address', 'Encryption key': 'private-key'},
            {'ID': 'cabin_sensor', 'Type': 'JRTH424', 'Enabled': True, 'Connection': 'RS485',
             'Modbus unit': 4, 'Name': 'Cabin air', 'Purpose': 'Cabin',
             'Address': 'private-address-2', 'Encryption key': 'private-key-2'},
        ]
        document = {'Format': 1, 'Generation': 102, 'Checksum': 12,
                    'Settings': {'Controller': controller, 'Devices': devices}}
        report = api.io_report(document)
        cabinet, cabin = report['devices'][3:5]
        self.assertEqual((cabinet['purpose'], cabinet['modbus_unit']), ('Cabinet', 3))
        self.assertEqual((cabin['purpose'], cabin['modbus_unit']), ('Cabin', 4))
        self.assertTrue(cabinet['configured'])
        self.assertEqual(cabinet['physical_status'], 'not_observed')
        self.assertEqual(report['channels']['RS485 unit 1'][0]['role'], 'PZEM-016 #2')
        self.assertEqual(report['channels']['RS485 unit 2'][0]['role'], 'PZEM-017 #3')
        self.assertEqual(report['channels']['RS485 unit 3'][0]['role'], 'JRTH424 #4')
        self.assertEqual(report['channels']['RS485 unit 4'][0]['role'], 'JRTH424 #5')
        self.assertEqual(report['conflicts'], [])
        redacted = json.dumps(report)
        self.assertNotIn('Cabin air', redacted)
        self.assertNotIn('Cabinet air', redacted)
        self.assertNotIn('private-address', redacted)
        self.assertNotIn('private-key', redacted)
        for device in devices[3:5]:
            device['Type'] = 'XY-MD02'
        updated = api.io_report(document)
        self.assertEqual(updated['channels']['RS485 unit 3'][0]['role'], 'XY-MD02 #4')
        self.assertEqual(updated['channels']['RS485 unit 4'][0]['role'], 'XY-MD02 #5')
        self.assertNotIn('private-key', json.dumps(updated))
        for device in devices[3:5]:
            device['Type'] = 'JRTH424'

        # Disabled configuration remains visible but does not reserve a physical bus unit.
        devices[3]['Enabled'] = False
        disabled = api.io_report(document)['devices'][3]
        self.assertFalse(disabled['configured'])
        self.assertNotIn('RS485 unit 3', api.io_report(document)['channels'])
        devices[3]['Enabled'] = True

        # Reusing the DC meter's owner proves the shared bus conflict is retained.
        devices[4]['Modbus unit'] = 2
        conflict = api.io_report(document)['conflicts']
        self.assertTrue(any('RS485 unit 2' in entry and 'PZEM-017 #3' in entry and 'JRTH424 #5' in entry
                            for entry in conflict))
        self.assertEqual(document['Settings']['Devices'][1]['Modbus unit'], 1)
        self.assertEqual(document['Settings']['Devices'][2]['Modbus unit'], 2)

        # A missing physical-purpose value must not be silently relabeled.
        devices[4]['Modbus unit'] = 4
        devices[4]['Purpose'] = 'Garage'
        with self.assertRaisesRegex(ValueError, 'JRTH424 purpose'):
            api.io_report(document)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        # Never contact a physical controller, use the real Windows account or read its keys.
        for target, attribute, options in [
            (api, 'key_dir', {'return_value': self.root}),
            (api.http.client, 'HTTPConnection', {'side_effect': AssertionError('Unexpected network call')}),
            (api, '_protect', {'side_effect': AssertionError('Unexpected Windows credential access')}),
        ]:
            context = patch.object(target, attribute, **options)
            context.start()
            self.addCleanup(context.stop)
        self.private = ec.generate_private_key(ec.SECP256R1())
        self.board = ec.generate_private_key(ec.SECP256R1())
        self.client = api.Management('192.0.2.2:8080', self.private)
        self.pin = self.root / 'controller-p256.pub'
        self.sealed = self.root / 'owner-p256.dpapi'
        self.marker = 'SOLSTICE_MANAGEMENT_P256_STAGING_MARKER'
        # Reproduce the firmware's HKDF extract and one expansion block from the board side.
        shared = self.board.exchange(ec.ECDH(), self.private.public_key())
        prk = hmac.digest(b'Solstice management P256 v1', shared, 'sha256')
        self.key = hmac.digest(prk, point(self.private) + point(self.board) + b'\x01', 'sha256')

    def test_protected_owner_reused_and_only_public_point_staged(self):
        protected = {}
        def windows(data, decrypt=False):
            if decrypt:
                return protected[data]
            protected[b'opaque Windows credential'] = data
            return b'opaque Windows credential'
        with patch.object(api, '_protect', side_effect=windows):
            staged = api.stage('start ' + self.marker + ' end')
            self.assertEqual(self.sealed.read_bytes(), b'opaque Windows credential')
            private = api.owner_key()
            self.assertEqual(staged, 'start ' + point(private).hex() + ' end')
            with patch.object(api.ec, 'generate_private_key', side_effect=AssertionError('Key rotation')):
                self.assertEqual(api.stage(self.marker), point(private).hex())
            for bad in ('missing', self.marker * 2):
                with self.assertRaises(RuntimeError):
                    api.stage(bad)

    def test_missing_or_damaged_owner_is_never_silently_replaced(self):
        with self.assertRaises(RuntimeError):
            api.owner_key()
        self.pin.write_bytes(point(self.board))
        with self.assertRaises(RuntimeError):
            api.owner_key(create=True)
        self.assertFalse(self.sealed.exists())
        self.sealed.write_bytes(b'unreadable')
        for data in (b'', b'partial', bytes(33)):
            with patch.object(api, '_protect', return_value=data), self.assertRaises(RuntimeError):
                api.owner_key(create=True)
            self.assertEqual(self.sealed.read_bytes(), b'unreadable')
        with patch.object(api, '_protect', side_effect=OSError('Wrong Windows account')), self.assertRaises(OSError):
            api.owner_key(create=True)
        self.assertEqual(self.pin.read_bytes(), point(self.board))

    def test_endpoint_is_only_numeric_ipv4_with_optional_port(self):
        self.assertEqual(api.endpoint('192.0.2.1:8080'), ('192.0.2.1', 8080))
        self.assertEqual(api.endpoint('192.0.2.1'), ('192.0.2.1', 80))
        for address in ('host', 'u@192.0.2.1', '0.0.0.0', '224.1.0.1', '255.255.255.255',
                        '192.0.2.1:', '192.0.2.1:0', '192.0.2.1:65536', '192.0.2.1:80/path'):
            with self.subTest(address=address), self.assertRaises(ValueError):
                api.endpoint(address)

    def challenge(self, method, path, *, limit, nonce=bytes(range(16)), **changes):
        self.assertEqual(method, 'GET')
        self.assertEqual(urlsplit(path).path, '/api/v1/settings')
        query = parse_qs(urlsplit(path).query)
        self.assertEqual(query['private'], ['challenge'])
        client = bytes.fromhex(query['client_nonce'][0])
        self.assertEqual(len(client), 16)
        proof = hmac.digest(self.key, b'Solstice private settings server v1' + client + nonce, 'sha256')
        reply = dict(board_key=point(self.board).hex(), nonce=nonce.hex(), proof=proof.hex())
        reply.update(changes)
        return json.dumps(reply).encode(), {}

    def test_pairing_requires_authenticated_status_before_pinning(self):
        with patch.object(self.client, '_http') as http:
            with self.assertRaises(RuntimeError):
                self.client.request('read')
            with self.assertRaises(ValueError):
                self.client.request('recover', {}, pair=True)
            http.assert_not_called()
        def transport(method, path, data=None, headers=None, **options):
            self.assertFalse(self.pin.exists())
            if headers is None:
                return self.challenge(method, path, **options)
            self.assertEqual((method, path, data), ('PUT', '/api/v1/settings?private=mig-status', b'{}'))
            return reply, {}
        with patch.object(self.client, '_http', side_effect=transport):
            reply = b'{"state":"unrecognized"}'
            with self.assertRaises(ValueError):
                self.client.request('mig-status', {}, pair=True)
            self.assertFalse(self.pin.exists())
            reply = b'{"state":"idle"}'
            self.client.request('mig-status', {}, pair=True)
        self.assertEqual(self.pin.read_bytes(), point(self.board))

    def test_changed_or_invalid_pin_prevents_even_explicit_repair(self):
        for bad_pin in (b'', b'short', point(self.private)):
            self.pin.write_bytes(bad_pin)
            with patch.object(self.client, '_http', side_effect=self.challenge) as http:
                for pair in (True, False):
                    with self.assertRaises(RuntimeError):
                        self.client.request('mig-status', {}, pair=pair)
                self.assertEqual(http.call_count, 2)
            self.assertEqual(self.pin.read_bytes(), bad_pin)

    def test_impostor_never_receives_payload_or_creates_pin(self):
        for fields in ({'board_key': '04' + '00' * 64}, {'board_key': '04'},
                       {'proof': '00' * 32}, {'proof': 'zz' * 32}, {'nonce': b'bad'}):
            def broken(*args, **kwargs):
                return self.challenge(*args, **kwargs, **fields)
            with self.subTest(fields=list(fields)), patch.object(self.client, '_http', side_effect=broken) as http:
                with self.assertRaises((ValueError, RuntimeError)):
                    self.client.request('mig-status', {}, pair=True)
                self.assertFalse(self.pin.exists())
                self.pin.write_bytes(point(self.board))
                with self.assertRaises((ValueError, RuntimeError)):
                    self.client.request('upload-chunk', {'data': 'private-test'})
                self.assertEqual(http.call_count, 2)
                self.assertEqual(self.pin.read_bytes(), point(self.board))
                self.pin.unlink()

    def test_every_tag_binds_operation_new_nonce_and_exact_bytes(self):
        self.pin.write_bytes(point(self.board))
        self.assertEqual(api.derive(self.private, self.pin.read_bytes()), self.key)
        storage = '/api/v1/diagnostics/storage'
        requests = [
            ('read', b'', 'GET', '/api/v1/settings?private=file'),
            ('card-list', b'17', 'GET', storage + '?owner=1&cursor=17'),
            ('card-file', b'a b.txt\n42', 'GET', storage + '/file?owner=1&name=a+b.txt&offset=42'),
            ('usb-host-cycle', b'{}', 'POST', '/api/v1/diagnostics/command'),
            ('daily-restore', b'{}', 'POST', storage + '/daily-recovery'),
        ]
        for operation in ('recover', 'initial-migrate', 'mig-status', 'upload-start',
                          'upload-chunk', 'upload-abort', 'upload-finish'):
            requests.append((operation, b'{"a": 1}', 'PUT', '/api/v1/settings?private=' + operation))
        for number, (operation, body, verb, uri) in enumerate(requests, 1):
            nonce = number.to_bytes(16, 'little')
            def transport(method, path, data=None, headers=None, **options):
                if headers is None:
                    return self.challenge(method, path, nonce=nonce, **options)
                self.assertEqual((method, path, data), (verb, uri, None if verb == 'GET' else body))
                message = operation.encode().ljust(16, b'\0') + nonce + hashlib.sha256(body).digest()
                self.assertEqual(headers['X-Solstice-Settings-Nonce'], nonce.hex())
                self.assertEqual(headers['X-Solstice-Settings-Tag'], hmac.digest(self.key, message, 'sha256').hex())
                return b'{}', {}
            with self.subTest(operation=operation), patch.object(self.client, '_http', side_effect=transport) as http:
                self.client.request(operation, body)
                self.assertEqual(http.call_count, 2)
        with patch.object(self.client, '_http') as http:
            for op, payload in [('unknown', b''), ('read', b'nonempty'), ('upload-chunk', bytes(4097))]:
                with self.assertRaises(ValueError):
                    self.client.request(op, payload)
            http.assert_not_called()

    def test_backup_checks_each_chunk_and_removes_incomplete_files(self):
        payload = bytes(range(256)) * 90
        dst = self.root / 'backup'
        def chunk(operation, binding):
            self.assertEqual(operation, 'card-file')
            name, off = binding.decode().split('\n')
            self.assertEqual(name, 'example.csv')
            n = int(off)
            raw = payload[n:n+16384]
            meta = {'x-file-offset': str(n), 'x-file-size': str(len(payload)), 'x-solstice-card-access': 'owner'}
            if n:
                if failure == 'short':
                    raw = raw[:-1]
                elif failure:
                    meta[failure] = '0'
            return raw, meta
        with patch.object(self.client, 'request', side_effect=chunk):
            for failure in ('short', 'x-file-size', 'x-file-offset', 'x-solstice-card-access'):
                with self.assertRaises(ValueError):
                    self.client.backup('example.csv', dst)
                self.assertFalse(dst.exists())
            failure = None
            self.client.backup('example.csv', dst)
            with self.assertRaises(FileExistsError):
                self.client.backup('example.csv', dst)
            self.assertEqual(dst.read_bytes(), payload)
            with self.assertRaises(ValueError):
                self.client.backup('../private/key', dst)

    def test_settings_backup_is_immutable_and_manifest_has_no_credentials(self):
        document = {'Format': 1, 'Generation': 12, 'Checksum': 34,
                    'Settings': {'VPN profile': [], 'secret': 'private-value'}}
        fixed = api.datetime(2026, 12, 26, tzinfo=api.timezone.utc)
        clock = type('FixedDateTime', (), {'now': staticmethod(lambda tz: fixed)})
        with patch.object(self.client, 'read', return_value=document), \
             patch.object(self.client, 'controller_version', return_value='v4.0.0'), \
             patch.object(api, 'datetime', clock):
            settings, manifest = self.client.settings_backup(self.root / 'retained')
        self.assertTrue(settings.exists())
        self.assertTrue(manifest.exists())
        metadata = json.loads(manifest.read_text())
        self.assertEqual(metadata['generation'], 12)
        self.assertEqual(metadata['controller_version'], 'v4.0.0')
        self.assertNotIn('private-value', manifest.read_text())
        with patch.object(self.client, 'read', return_value=document), \
             patch.object(self.client, 'controller_version', return_value='v4.0.0'), \
             patch.object(api, 'datetime', clock), \
             self.assertRaises(FileExistsError):
            self.client.settings_backup(self.root / 'retained')

    def test_settings_restore_rebases_headers_and_checks_manifest(self):
        old = {'Format': 1, 'Generation': 2, 'Checksum': 7,
               'Settings': {'VPN profile': [], 'mode': 'old', 'secret': 'private',
                            'Controller': {'Battery configuration': {'Chemistry': 'agm', 'Capacity (Ah)': '460.5',
                                                                     'Monitor ID': 'bank-shunt'}},
                            'Devices': [{'ID': 'bank-shunt', 'Type': 'SmartShunt', 'Name': 'Bank meter',
                                         'Purpose': 'Battery bank',
                                         'Shunt rating (A)': 460, 'Shunt orientation': 'normal',
                                         'Encryption key': 'preserve-this-private-field'},
                                        {'ID': 'solar-branch', 'Type': 'SmartShunt', 'Name': 'Solar branch meter',
                                         'Purpose': 'Solar branch',
                                         'Shunt rating (A)': 80, 'Shunt orientation': 'reversed',
                                         'Encryption key': 'preserve-this-second-private-field'},
                                        {'Enabled': True, 'ID': 'jbd', 'Name': 'House BMS', 'Type': 'JBD',
                                         'Purpose': 'House battery', 'Icon': 'battery', 'Connection': 'Bluetooth LE',
                                         'Address': 'AA:BB:CC:DD:EE:11', 'Encryption key': 'private-jbd-key',
                                         'Pairing PIN': '', 'Serial': '', 'Modbus unit': 1, 'Manual mode': 0,
                                         'Display order': 0, 'JBD hardware identity': 'PACK-A',
                                         'JBD software version': 42},
                                        {'Enabled': True, 'ID': 'jbd-2', 'Name': 'Aux BMS', 'Type': 'JBD',
                                         'Purpose': 'Auxiliary battery', 'Icon': 'battery', 'Connection': 'Bluetooth LE',
                                         'Address': 'AA:BB:CC:DD:EE:12', 'Encryption key': 'fixture',
                                         'Pairing PIN': '', 'Serial': '', 'Modbus unit': 1, 'Manual mode': -1,
                                         'Display order': 1, 'JBD hardware identity': 'PACK-B',
                                         'JBD software version': 43}]}}
        backup = self.root / 'retained.json'
        fresh = {'Format': 1, 'Generation': 9, 'Checksum': 11,
                 'Settings': {'VPN profile': [], 'mode': 'current'}}
        captured = {}
        def guarded_write(path):
            captured['candidate'] = json.loads(path.read_text())
            return 10
        bank, branch, primary, peer = old['Settings']['Devices']
        for count in (0, 1, 2, 4, 8, 9, 12):
            with self.subTest(packs=count):
                packs = [dict(peer if i else primary, **{
                    'ID': f'jbd-{i+1}' if i else 'jbd', 'Name': f'Battery {i+1}',
                    'Address': f'AA:BB:CC:DD:EE:{i+17:02X}', 'Display order': i,
                    'JBD hardware identity': f'PACK-{i+1}', 'JBD software version': 42+i,
                    'Encryption key': f'private-key-{i+1}'}) for i in range(count)]
                old['Settings']['Devices'] = [bank, branch, *reversed(packs)]
                profile = old['Settings']['Controller']['Battery configuration']
                profile['Monitor ID'] = packs[-1]['ID'] if count else bank['ID']
                backup.write_text(json.dumps(old), encoding='utf-8')
                manifest = {'format': 1, 'settings_file': backup.name, 'generation': 2, 'checksum': 7,
                            'sha256': hashlib.sha256(backup.read_bytes()).hexdigest()}
                backup.with_suffix('.manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
                with patch.object(self.client, 'read', return_value=fresh), \
                     patch.object(self.client, 'write', side_effect=guarded_write):
                    self.assertEqual(self.client.settings_restore(backup), 10)
                candidate = captured['candidate']
                self.assertEqual((candidate['Format'], candidate['Generation'], candidate['Checksum']), (1, 9, 11))
                self.assertEqual(candidate['Settings'], old['Settings'])
                restored = candidate['Settings']['Devices']
                self.assertEqual([(d['Purpose'], d['Shunt rating (A)'], d['Shunt orientation'])
                                  for d in restored[:2]], [('Battery bank', 460, 'normal'), ('Solar branch', 80, 'reversed')])
                self.assertEqual(restored[2:], list(reversed(packs)))
                self.assertEqual(candidate['Settings']['Controller']['Battery configuration'], profile)
        manifest['sha256'] = '0' * 64
        backup.with_suffix('.manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'manifest'):
            self.client.settings_restore(backup)
        backup.with_suffix('.manifest.json').unlink()  # Legacy settings-read files have no sidecar.
        with patch.object(self.client, 'read', return_value=fresh), \
             patch.object(self.client, 'write', side_effect=guarded_write):
            self.assertEqual(self.client.settings_restore(backup), 10)  # Keep legacy restore behind the same guarded transaction.

    def test_private_write_checks_generation_chunks_finish_and_readback(self):
        path = self.root / 'private.json'
        old = {'Format': 1, 'Generation': 2, 'Checksum': 7, 'Settings': {'VPN profile': [], 'mode': 'old'}}
        candidate = dict(old, Settings={'VPN profile': [], 'mode': 'x' * 1100})
        token = '42' * 16
        def request(operation, body=None):
            operations.append(operation)
            if operation == 'read':
                if len(operations) == 1:
                    return old
                return dict(candidate if issue != 'mismatch' else old, Generation=3, Checksum=8)
            if operation == 'upload-start':
                self.assertEqual(body, {'size': len(raw), 'sha256': hashlib.sha256(raw).hexdigest()})
                return {'token': token, 'chunk_bytes': 512}
            self.assertEqual(body['token'], token)
            if operation == 'upload-chunk':
                self.assertEqual(body['offset'], len(received))
                chunk = base64.b64decode(body['data'], validate=True)
                received.extend(chunk)
                return {'received': len(chunk) if issue != 'short' else 0}
            if operation == 'upload-abort':
                return {}
            self.assertEqual(operation, 'upload-finish')
            self.assertEqual(bytes(received), raw)
            if issue == 'uncertain':
                raise TimeoutError('Lost response')
            return {'saved': True, 'generation': 3}
        with patch.object(self.client, 'request', side_effect=request):
            for issue in ('legacy', 'stale', 'short', 'uncertain', 'mismatch', None):
                operations, received = [], bytearray()
                doc = dict(candidate)
                if issue == 'stale':
                    doc['Generation'] = 1
                if issue == 'legacy':
                    doc['Settings'] = {'VPN profile': ['retired']}
                raw = json.dumps(doc).encode()
                path.write_bytes(raw)
                if issue in ('legacy', 'stale', 'short'):
                    with self.assertRaises(ValueError):
                        self.client.write(path)
                    if issue == 'short':
                        self.assertEqual(operations[-1], 'upload-abort')
                    else:
                        self.assertNotIn('upload-start', operations)
                elif issue:
                    with self.assertRaises(RuntimeError):
                        self.client.write(path)
                    self.assertNotIn('upload-abort', operations)
                    self.assertEqual(operations.count('upload-finish'), 1)
                else:
                    self.assertEqual(self.client.write(path), 3)
                    self.assertEqual(operations[-2:], ['upload-finish', 'read'])

    def test_dashboard_package_is_bound_signed_chunked_and_exclusive(self):
        import publish_dashboard as publisher
        payload = b"".join(hashlib.sha256(str(i).encode()).digest() for i in range(280))
        private = ec.generate_private_key(ec.SECP256R1())
        private_pem = private.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption())
        prior = publisher.deterministic_dashboard_gzip(b'prior-dashboard')
        source = self.root / 'Dashboard.html'
        source.write_text('<html><style>unused</style><script>unused()</script></html>', encoding='utf-8')
        output = self.root / 'dashboard.solstice'
        with patch.object(publisher, 'identity', return_value=(private_pem, b'')), \
             patch.object(publisher, 'fetch_dashboard_gzip', return_value=prior), \
             patch.object(publisher, 'minify_dashboard_html', return_value=payload):
            publisher.dashboard_package('192.0.2.2', source, output, None)
            with self.assertRaises(FileExistsError):
                publisher.dashboard_package('192.0.2.2', source, output, None)
        envelope = json.loads(output.read_text(encoding='utf-8'))
        self.assertEqual(set(envelope), {'format', 'base', 'sha256', 'total', 'chunks'})
        self.assertEqual(envelope['format'], 'solstice-dashboard-v1')
        self.assertEqual(envelope['base'], hashlib.sha256(prior).hexdigest())
        expected = publisher.deterministic_dashboard_gzip(payload)
        self.assertEqual(envelope['sha256'], hashlib.sha256(expected).hexdigest())
        self.assertEqual(envelope['total'], len(expected))
        self.assertGreater(len(envelope['chunks']), 1)
        rebuilt = bytearray()
        for chunk in envelope['chunks']:
            body = chunk['body'].encode('utf-8')
            fields = json.loads(body)
            self.assertEqual(set(fields), {'sha256', 'total', 'offset', 'data'})
            self.assertEqual(fields['sha256'], envelope['sha256'])
            self.assertEqual(fields['total'], envelope['total'])
            private.public_key().verify(bytes.fromhex(chunk['signature']), b'Solstice dashboard package v1\n' + envelope['base'].encode('ascii') + b'\n' + body, ec.ECDSA(publisher.hashes.SHA256()))
            data = base64.b64decode(fields['data'], validate=True)
            self.assertEqual(fields['offset'], len(rebuilt))
            rebuilt.extend(data)
            self.assertLessEqual(len(body), 4096)
        self.assertEqual(bytes(rebuilt), expected)


if __name__ == '__main__':
    unittest.main()
