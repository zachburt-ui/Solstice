"""Private Solstice management. Run from the same Windows account as the installer.
Use the trusted camper LAN for first pairing and private file transfers. HTTP
authentication does not encrypt configuration or backup data on the local link.
"""
from __future__ import annotations
import argparse
import base64
import ctypes
from datetime import datetime, timezone
import hashlib
import hmac
import http.client
import ipaddress
import json
import math
import os
from pathlib import Path
import re
import secrets
import tempfile
import time
from urllib.parse import urlencode

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.kdf.hkdf import HKDF


def _protect(data, decrypt=False):
    """Windows DPAPI, current user only, no password prompts or plaintext fallback."""
    if os.name != 'nt':
        raise RuntimeError('Management key storage requires the Windows installation account.')
    class Blob(ctypes.Structure):
        _fields_ = [('length',ctypes.c_uint32), ('data',ctypes.c_void_p)]
    buf = ctypes.create_string_buffer(data)
    src, dest = Blob(len(data),ctypes.addressof(buf)), Blob()
    crypt = ctypes.WinDLL('crypt32', use_last_error=True)
    process = crypt.CryptUnprotectData if decrypt else crypt.CryptProtectData
    process.argtypes = [ctypes.POINTER(Blob),ctypes.c_void_p,ctypes.c_void_p,ctypes.c_void_p,ctypes.c_void_p,ctypes.c_uint32,ctypes.POINTER(Blob)]
    process.restype = ctypes.c_int
    free = ctypes.WinDLL('kernel32').LocalFree
    free.argtypes, free.restype = [ctypes.c_void_p], ctypes.c_void_p
    try:
        if not process(ctypes.byref(src),None,None,None,None,1,ctypes.byref(dest)):
            raise ctypes.WinError(ctypes.get_last_error())
        return ctypes.string_at(dest.data,dest.length)
    finally:
        ctypes.memset(src.data,0,src.length)
        if dest.data:
            ctypes.memset(dest.data,0,dest.length)
            free(dest.data)


def _new_file(path, data):
    path.parent.mkdir(parents=True,exist_ok=True)
    with path.open('xb') as f:
        try:
            if not data or f.write(data) != len(data):
                raise OSError('Incomplete file write.')
            f.flush()
            os.fsync(f.fileno())
        except BaseException:
            f.close()
            path.unlink(missing_ok=True)
            raise


def key_dir():
    return Path(os.environ['LOCALAPPDATA'])/'Solstice'/'Management'


def owner_key(create=False):
    path = key_dir()/'owner-p256.dpapi'
    if create and not path.exists():
        if (path.parent/'controller-p256.pub').exists():
            raise RuntimeError('Management key missing. Restore the original Windows key before building.')
        private = ec.generate_private_key(ec.SECP256R1())
        secret = private.private_numbers().private_value.to_bytes(32,'big')
        _new_file(path,_protect(secret))
    if not path.is_file() or path.stat().st_size > 8192:
        raise RuntimeError('Management key unavailable for this Windows account.')
    data = _protect(path.read_bytes(),True)
    if len(data)!=32:
        raise RuntimeError('Invalid management key. No replacement was generated.')
    return ec.derive_private_key(int.from_bytes(data,'big'),ec.SECP256R1())


def public_point(key):
    return key.public_key().public_bytes(serialization.Encoding.X962,serialization.PublicFormat.UncompressedPoint)


def stage(text):
    marker = 'SOLSTICE_MANAGEMENT_P256_STAGING_MARKER'
    if text.count(marker)!=1:
        raise RuntimeError('Expected exactly one management key placeholder in staged firmware.')
    return text.replace(marker,public_point(owner_key(create=True)).hex())


def derive(private, point):
    if len(point)!=65 or point[0]!=4:
        raise ValueError('Invalid controller identity.')
    peer = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(),point)
    return HKDF(algorithm=hashes.SHA256(),length=32,salt=b'Solstice management P256 v1',
                info=public_point(private)+point).derive(private.exchange(ec.ECDH(),peer))


def endpoint(controller):
    host,sep,port = controller.partition(':')
    ip = ipaddress.IPv4Address(host)
    if ip.is_multicast or ip.is_unspecified or ip==ipaddress.IPv4Address('255.255.255.255'):
        raise ValueError('Expected a unicast controller address.')
    if sep and (not re.fullmatch('[0-9]{1,5}',port) or not 1<=int(port)<=65535):
        raise ValueError('Invalid controller port.')
    return str(ip),int(port) if sep else 80


def _unhex(value, length):
    if not isinstance(value,str) or not re.fullmatch('[0-9a-f]{%d}'%(2*length),value):
        raise ValueError('Invalid controller challenge field.')
    return bytes.fromhex(value)


def _json(data):
    return json.dumps(data,separators=(',',':'),allow_nan=False).encode()



class Management:
    def __init__(self, controller, private=None, pin=None):
        self.host,self.port = endpoint(controller)
        self.private = private if private is not None else owner_key()
        self.pin = Path(pin) if pin is not None else key_dir()/'controller-p256.pub'

    def _http(self,method,path,data=None,headers=None,limit=262144):
        # Direct sockets only. Never follow redirects or forward signed requests to a proxy.
        conn = http.client.HTTPConnection(self.host,self.port,timeout=18)
        try:
            conn.request(method,path,data,{'Cache-Control':'no-store','Connection':'close',**(headers or {})})
            response = conn.getresponse()
            if response.status not in (200,202) and not (response.status == 201 and path == '/api/v1/diagnostics/storage/restore/start'):  # A new archive returns Created.
                raise RuntimeError('Private operation returned HTTP %d.'%response.status)
            body = response.read(limit+1)
            if len(body)>limit or (response.getheader('Content-Length') is not None and int(response.getheader('Content-Length'))!=len(body)):
                raise ValueError('Invalid private response size.')
            return body,{k.lower():v for k,v in response.getheaders()}
        finally:
            conn.close()

    def _challenge(self,pair=False):
        if not pair and not self.pin.exists():
            raise RuntimeError('Pair the controller on the trusted camper network first.')
        client = secrets.token_bytes(16)
        raw,_ = self._http('GET','/api/v1/settings?private=challenge&client_nonce='+client.hex(),limit=1024)
        result = json.loads(raw)
        point = _unhex(result.get('board_key'),65)
        if self.pin.exists() and not hmac.compare_digest(self.pin.read_bytes(),point):
            raise RuntimeError('Controller identity changed. No private request sent and existing pairing retained.')
        nonce,proof = _unhex(result.get('nonce'),16),_unhex(result.get('proof'),32)
        key = derive(self.private,point)
        expected = hmac.digest(key,b'Solstice private settings server v1'+client+nonce,'sha256')
        if not hmac.compare_digest(proof,expected):
            raise RuntimeError('Controller could not prove its management identity.')
        return nonce,key,point

    def request(self,operation,body=b'',*,pair=False):
        if pair and (operation!='mig-status' or body not in ({}, b'', b'{}')):
            raise ValueError('First pairing permits only an empty status check.')
        raw = body if isinstance(body,bytes) else _json(body)
        if len(raw)>4096:
            raise ValueError('Private request too large.')
        method,path,data = 'PUT','/api/v1/settings?private='+operation,raw
        if operation=='read' and not raw:
            method,path,data = 'GET','/api/v1/settings?private=file',None
        elif operation=='card-list':
            method,path,data = 'GET','/api/v1/diagnostics/storage?owner=1&cursor='+str(int(raw)),None
        elif operation=='card-file':
            name,offset = raw.decode().split('\n')
            method,path,data = 'GET','/api/v1/diagnostics/storage/file?'+urlencode({'owner':1,'name':name,'offset':int(offset)}),None
        elif operation=='usb-host-cycle':
            method,path = 'POST','/api/v1/diagnostics/command'
        elif operation in ('card-maint','restore-start','restore-chunk'):
            suffix = {'card-maint':'maintenance','restore-start':'restore/start','restore-chunk':'restore'}[operation]
            method,path = 'POST','/api/v1/diagnostics/storage/'+suffix
        elif operation=='daily-restore':
            method,path = 'POST','/api/v1/diagnostics/storage/daily-recovery'
        elif operation not in ('recover','initial-migrate','mig-status','upload-start','upload-chunk','upload-finish','upload-abort'):
            raise ValueError('Invalid private operation.')
        nonce,key,point = self._challenge(pair)
        message = operation.encode('ascii').ljust(16,b'\0')+nonce+hashlib.sha256(raw).digest()
        headers = {'X-Solstice-Settings-Nonce':nonce.hex(),'X-Solstice-Settings-Tag':hmac.digest(key,message,'sha256').hex(),'Content-Type':'application/json'}
        reply,meta = self._http(method,path,data,headers)
        if operation=='card-file':
            return reply,meta
        result = json.loads(reply)
        if not isinstance(result,dict) or result.get('error') and operation!='mig-status':
            raise RuntimeError('Controller declined private operation.')
        if pair:
            if result.get('state') not in ('idle','running','saved','failed'):
                raise ValueError('Invalid management status response.')
            if not self.pin.exists():
                _new_file(self.pin,point)
        return result

    def verify(self,pair=False):
        self.request('mig-status',{},pair=pair)
        print('Verified controller management identity and authenticated read-only status.')

    def read(self):
        record = self.request('read')
        if record.get('Format')!=1 or type(record.get('Generation'))!=int or type(record.get('Checksum'))!=int or record.get('Settings',{}).get('VPN profile')!=[]:
            raise ValueError('Invalid management settings response.')
        return record

    def controller_version(self):
        """Read a public firmware version from the existing public snapshot."""
        raw, _ = self._http('GET', '/api/v1/snapshot', limit=262144)
        result = json.loads(raw)
        if not isinstance(result, dict):
            return None
        for key in ('version', 'firmware_version', 'firmware'):
            value = result.get(key)
            if isinstance(value, str) and value:
                return value
        return None

    def settings_backup(self, directory):
        """Write immutable settings JSON and a credential-free integrity manifest."""
        document = self.read()
        created = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
        stem = 'Solstice_Settings_revision%d-%s' % (document['Generation'], created)
        raw = (json.dumps(document, indent=2, ensure_ascii=False) + '\n').encode('utf-8')
        target = Path(directory) / (stem + '.json')
        _new_file(target, raw)
        try:
            version = self.controller_version()
        except Exception:
            version = None
        manifest = {
            'format': 1,
            'created_utc': created,
            'endpoint': '%s:%d' % (self.host, self.port),
            'controller_version': version,
            'generation': document['Generation'],
            'checksum': document['Checksum'],
            'sha256': hashlib.sha256(raw).hexdigest(),
            'settings_file': target.name,
        }
        manifest_path = target.with_suffix('.manifest.json')
        _new_file(manifest_path, (json.dumps(manifest, indent=2) + '\n').encode('utf-8'))
        return target, manifest_path

    def settings_restore(self, backup):
        """Restore only backed-up Settings onto fresh transaction headers."""
        backup = Path(backup)
        raw, document = _settings_json(backup)
        if (not isinstance(document, dict) or type(document.get('Format')) is not int or document['Format'] != 1 or
                type(document.get('Generation')) is not int or type(document.get('Checksum')) is not int or
                not isinstance(document.get('Settings'), dict) or document['Settings'].get('VPN profile') != []):
            raise ValueError('Unsupported settings backup format.')  # Reject an incompatible record before reading or modifying the controller.
        manifest_path = backup.with_suffix('.manifest.json')
        if manifest_path.exists():
            manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
            if (not isinstance(manifest, dict) or manifest.get('format') != 1 or manifest.get('settings_file') != backup.name or
                    manifest.get('generation') != document['Generation'] or
                    manifest.get('checksum') != document['Checksum'] or
                    manifest.get('sha256') != hashlib.sha256(raw).hexdigest()):
                raise ValueError('Settings backup manifest does not match the backup.')
        base = self.read()
        candidate = {
            'Format': base['Format'],
            'Generation': base['Generation'],
            'Checksum': base['Checksum'],
            'Settings': document['Settings'],
        }
        with tempfile.TemporaryDirectory(prefix='solstice-settings-restore-') as directory:  # Keep the private staging file in an owned, automatically removed directory.
            temporary = Path(directory) / 'Settings.json'  # Never overwrite a retained backup.
            _new_file(temporary, (json.dumps(candidate, indent=2, ensure_ascii=False) + '\n').encode('utf-8'))  # Use the same durable exclusive writer.
            return self.write(temporary)  # Preserve authenticated upload, conflict detection and independent saved readback.

    def write(self,path):
        raw, document = _settings_json(path)
        base = self.read()
        if document.get('Settings',{}).get('VPN profile')!=[] or any(document.get(k)!=base[k] for k in ('Format','Generation','Checksum')):
            raise ValueError('Start from a fresh private settings download.')
        start = self.request('upload-start',{'size':len(raw),'sha256':hashlib.sha256(raw).hexdigest()})
        token = _unhex(start['token'],16).hex()
        try:
            step = start['chunk_bytes']
            if type(step)!=int or not 1<=step<=512:
                raise ValueError('Invalid chunk size.')
            for offset in range(0,len(raw),step):
                chunk = raw[offset:offset+step]
                reply = self.request('upload-chunk',{'token':token,'offset':offset,'data':base64.b64encode(chunk).decode()})
                if reply.get('received')!=len(chunk):
                    raise ValueError('Partial settings chunk.')
        except BaseException:
            try:
                self.request('upload-abort',{'token':token})
            except Exception:
                pass
            raise
        try:
            commit = self.request('upload-finish',{'token':token})
            if commit.get('saved') is not True and commit.get('pending') is not True:
                raise ValueError('Missing commit acknowledgement.')
        except Exception as exc:
            raise RuntimeError('Settings outcome is unknown. Read back before retrying.') from exc
        for attempt in range(56 if commit.get('pending') else 1):
            if commit.get('pending'):
                time.sleep(2)
            try:
                updated = self.read()
            except (OSError,RuntimeError,http.client.HTTPException):
                if commit.get('pending'):
                    continue
                raise
            if updated['Generation']==base['Generation']+1 and updated['Settings']==document['Settings']:
                return updated['Generation']
            if updated['Generation']!=base['Generation']:
                break
        raise RuntimeError('Settings readback did not match. Check the controller address and active settings before retrying.')

    def inventory(self):
        cursor = 0
        while True:
            page = self.request('card-list',str(cursor).encode())
            if page.get('scope')!='owner' or not isinstance(page.get('files'),list):
                raise ValueError('Invalid card inventory.')
            yield from page['files']
            if page.get('listing_complete') is True:
                return
            next_cursor = page.get('next_cursor')
            if type(next_cursor)!=int or not cursor<next_cursor<=0xffffffff:
                raise ValueError('Card inventory did not advance.')
            cursor = next_cursor

    def backup(self,name,path):
        if not name or any(c in name for c in '/\\\r\n\0') or name in ('.','..'):
            raise ValueError('Use a root filename.')
        size,offset = None,0
        with path.open('xb') as out:
            try:
                while size is None or offset<size:
                    raw,meta = self.request('card-file',(name+'\n'+str(offset)).encode())
                    total = int(meta['x-file-size'])
                    if meta['x-solstice-card-access']!='owner' or int(meta['x-file-offset'])!=offset or total<offset or (size is not None and size!=total) or len(raw)!=min(16384,total-offset):
                        raise ValueError('Incomplete or changed backup.')
                    size = total
                    out.write(raw)
                    offset += len(raw)
            except BaseException:
                out.close()
                path.unlink(missing_ok=True)
                raise


def _settings_json(path):
    """Reject repeated keys before either reporting or staging a private file."""
    def unique(pairs):
        result = dict(pairs)
        if len(pairs) != len(result):
            raise ValueError('Duplicate settings key.')
        return result

    raw = Path(path).read_bytes()
    if not 0 < len(raw) <= 262144:
        raise ValueError('Invalid settings file size.')
    return raw, json.loads(raw.decode('utf-8'), object_pairs_hook=unique)


def _redacted_device(device, index):
    """Only show known device types and circuit roles. Preserve private names on restore."""
    kind = device['Type']
    known = ('SmartShunt', 'SmartSolar30', 'JBD', 'PZEM-016', 'PZEM-017', 'TriStar60', 'ProStar40',
             'SunSaverMPPT', 'Renogy', 'AC Charger', 'Generator', 'Inverter', 'JRTH424', 'XY-MD02')
    item = {'index': index, 'type': kind if kind in known else 'Device', 'enabled': device['Enabled']}
    if kind in ('JRTH424', 'XY-MD02'):
        # Keep user-assigned names private and report only the known sensor role and RS485 assignment.
        purpose = device.get('Purpose')
        unit = device.get('Modbus unit')
        if purpose not in ('Cabinet', 'Cabin'):
            raise ValueError(f'Invalid {kind} purpose.')
        if type(unit) is not int or not 1 <= unit <= 247:
            raise ValueError(f'Invalid {kind} Modbus unit.')
        item.update(purpose=purpose, modbus_unit=unit,
                    configured=device['Enabled'], physical_status='not_observed')
        return item
    if kind != 'SmartShunt':
        return item
    role = device.get('Purpose')
    roles = ('Battery bank', 'Camper DC loads', 'Inverter DC', 'Solar branch', 'AC charger DC',
             'DC-DC charger', 'Custom DC branch', 'Additional DC circuit', 'Additional AC circuit')
    if role == 'Inverter AC loads':
        role = 'Inverter DC'
    rating = device.get('Shunt rating (A)', 0)
    direction = device.get('Shunt orientation', 'normal')
    if role not in roles:
        raise ValueError('Invalid SmartShunt purpose.')
    if type(rating) not in (int, float) or not 0 <= rating <= 100000:
        raise ValueError('Invalid SmartShunt rating.')
    if direction not in ('normal', 'reversed'):
        raise ValueError('Invalid SmartShunt orientation.')
    item.update(role=role, shunt_rating_a=rating or None, shunt_orientation=direction)
    return item


def _redacted_battery_profile(controller, devices):
    """Export only the non-secret battery profile and bind named sources to saved enabled devices."""
    profile = controller.get('Battery configuration')
    if profile is None:
        return {'battery_chemistry': 'lifepo4', 'battery_capacity_ah': 0.0, 'battery_monitor_id': 'auto'}
    if not isinstance(profile, dict) or set(profile)-{'Charge profiles'} != {'Chemistry', 'Capacity (Ah)', 'Monitor ID'}:
        raise ValueError('Invalid battery configuration.')
    chemistry = profile['Chemistry']
    capacity_text = profile['Capacity (Ah)']
    monitor_id = profile['Monitor ID']
    if type(chemistry) is not str or chemistry not in ('lifepo4', 'flooded', 'agm', 'gel', 'custom'):
        raise ValueError('Invalid battery chemistry.')
    if type(capacity_text) is not str or not re.fullmatch(r'-?[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?', capacity_text):
        raise ValueError('Invalid battery capacity.')
    capacity = float(capacity_text)
    if not math.isfinite(capacity) or not 0 <= capacity <= 100000:
        raise ValueError('Invalid battery capacity.')
    if type(monitor_id) is not str or not monitor_id:
        raise ValueError('Invalid battery monitor ID.')
    if monitor_id not in ('auto', 'voltage_only'):
        if not re.fullmatch(r'[A-Za-z0-9_-]+', monitor_id):
            raise ValueError('Invalid battery monitor ID.')
        selected = next((device for device in devices if device.get('ID') == monitor_id), None)
        allowed = selected and selected.get('Enabled') is True and (selected.get('Type') == 'JBD' or
                  (selected.get('Type') == 'SmartShunt' and selected.get('Purpose') == 'Battery bank'))
        if not allowed:
            raise ValueError('Battery monitor ID is not an enabled JBD or Battery bank SmartShunt.')
    result = {'battery_chemistry': chemistry, 'battery_capacity_ah': capacity, 'battery_monitor_id': monitor_id}
    if 'Charge profiles' not in profile:
        return result
    curves = profile['Charge profiles']
    if not isinstance(curves, dict) or not curves or not set(curves) <= {'lifepo4', 'flooded', 'agm', 'gel', 'custom'}:
        raise ValueError('Invalid battery profile list.')
    public = {}
    fields = ('Maximum (V)', 'Resume (V)', 'Absorption (V)', 'Float (V)', 'Temperature (mV per C)', 'Charged (V)', 'Tail current (A)')
    times = ('Detection (s)', 'Storage interval (days)')
    for name, row in curves.items():
        if not isinstance(row, dict) or set(row) != set(fields+times):
            raise ValueError('Incomplete battery profile.')
        if any(type(row[k]) is not int or not 0 <= row[k] <= 65535 for k in times):
            raise ValueError('Invalid battery profile time.')
        if any(type(row[k]) is not str or not re.fullmatch(r'-?[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?', row[k]) or not math.isfinite(float(row[k])) for k in fields):
            raise ValueError('Invalid battery profile value.')
        maximum, resume, absorption, maintenance, coefficient, charged, tail = map(lambda k: float(row[k]), fields)
        seconds, days = (row[k] for k in times)
        if not (0 < resume < absorption <= maximum <= 327.67 and 0 <= maintenance <= absorption):
            raise ValueError('Invalid battery voltage limits.')
        if (charged or tail or seconds or days) and not (resume < charged <= absorption and tail > 0 and seconds and (not days or name == 'lifepo4')):
            raise ValueError('Invalid full-charge detection settings.')
        public[name] = {key: (float(row[key]) if key in fields else row[key]) for key in fields+times}
    result['charge_profiles'] = public
    return result


def io_report(document):
    """Allow-list saved I/O facts without exposing credentials or addresses."""
    if (type(document.get('Format')) is not int or document['Format'] != 1 or
            type(document.get('Generation')) is not int or type(document.get('Checksum')) is not int):
        raise ValueError('Invalid settings header.')
    settings = document['Settings']
    config = settings['Controller']
    claims = {}
    unassigned = []
    conflicts = []
    devices = []  # Keep redacted identity and measurement metadata beside the channel map.

    def claim(bank, number, role, high=None):
        maximum = 247 if bank == 'RS485' else 8
        if type(number) is not int or not (int(bank == 'RS485') <= number <= maximum):
            raise ValueError('Invalid ' + bank + ' assignment.')
        if high is not None and type(high) is not bool:
            raise ValueError('Invalid polarity.')
        if not number:
            unassigned.append(bank + ' ' + role)
            return
        key = bank + str(number) if bank != 'RS485' else 'RS485 unit ' + str(number)
        if key in claims:
            conflicts.append(key + ' claimed by ' + claims[key][0]['role'] + ' and ' + role)
        entry = {'role': role}
        if high is not None:
            entry['active'] = 'high' if high else 'low'
        claims.setdefault(key, []).append(entry)

    def input_level(low):
        if type(low) is not bool:
            raise ValueError('Invalid input polarity.')
        return not low

    for role in ('Source B', 'Transfer position A', 'Transfer position B', 'Camper AC'):
        claim('DI', config[role + ' input channel'], role, input_level(config[role + ' input active low']))
    for role in ('Spare input 1', 'Spare input 2'):
        claim('DI', config[role + ' channel'], role)
    for role in ('Transfer assist', 'Camper DC', 'Cabinet fan'):
        claim('RO', config[role + ' output channel'], role, config[role + ' output active high'])
    claim('RO', config.get('Cabin thermostat', {}).get('Heat request output', 0), 'Furnace', True)  # Report the optional relay separately from fan and battery heat.
    claim('RO', config['Spare output channel'], 'Spare')
    claim('RO', config['Water heater output channel'], 'Water heater', config['Default automation output active high'])
    profile = config.get('Transfer hardware', {'Design': 'Unconfirmed', 'Inverter output': 0, 'Line Power output': 0})
    design = profile['Design']
    if design not in ('Unconfirmed', 'Senway B/CENYB', 'Dual contactor'):
        raise ValueError('Unknown transfer hardware.')
    if ('Line Power output' in profile) == ('Shore output' in profile):
        raise ValueError('Expected a single Line Power output assignment.')
    a, b = profile['Inverter output'], profile.get('Line Power output', profile.get('Shore output'))
    if design == 'Dual contactor':
        if not a or not b or config['Transfer assist output channel'] or config['Use camper output voltage feedback'] is not False:
            raise ValueError('Dual contactors require two outputs, both position inputs and no legacy assist.')
        claim('RO', a, 'Inverter contactor', True)
        claim('RO', b, 'Line Power contactor', True)
    elif a or b:
        raise ValueError('A contactor pair requires the dual design.')
    for index, device in enumerate(settings['Devices'], 1):
        if type(device['Enabled']) is not bool:
            raise ValueError('Invalid device state.')
        devices.append(_redacted_device(device, index))  # Keep user labels, keys and addresses private.
        if not device['Enabled']:
            continue
        kind = device['Type']
        if kind not in ('Renogy', 'Inverter', 'AC Charger', 'Generator', 'PZEM-016', 'PZEM-017', 'JRTH424', 'XY-MD02'):
            kind = 'Device'
        role = kind + ' #' + str(index)
        if device['Connection'] == 'Board I/O':
            claim('DI', device['Input channel'], role, input_level(device['Input active low']))
            claim('RO', device['Output channel'], role, device['Output active high'])
        elif device['Connection'] == 'RS485':
            claim('RS485', device['Modbus unit'], role)
    if design == 'Dual contactor':
        required = ['Source B', 'Transfer position A', 'Transfer position B', 'Camper AC']
        if (any(not config[role + ' input channel'] for role in required) or
                not any(d['Enabled'] and d['Connection'] == 'Board I/O' and d['Type'] == 'Inverter' and
                        d['ID'] == 'inverter' and d['Input channel'] for d in settings['Devices'])):
            raise ValueError('Missing transfer feedback.')
    profile = _redacted_battery_profile(config, settings['Devices'])
    return {'generation': document['Generation'], 'basis': 'Saved assignments only', 'design': design,
            'devices': devices, 'channels': dict(sorted(claims.items())), 'unassigned': unassigned, 'conflicts': conflicts,
            **profile}  # Include only the validated battery fields and optional numeric charge profiles.


def stage_transfer_position_swap(source, base_path, corrected_path):
    """Bind a single reviewed input exchange to its original verified SD generation."""
    _, base = _settings_json(base_path)
    _, corrected = _settings_json(corrected_path)
    for document in (base, corrected):
        report = io_report(document)
        hardware = document['Settings']['Controller']['Transfer hardware']
        if report['design'] != 'Dual contactor' or report['conflicts'] or hardware.get('Keep off on restart') is not True:
            raise ValueError('A stopped dual contactor installation with unique assignments is required.')
    generation, checksum = base['Generation'], base['Checksum']
    if not 0 < generation < 0xffffffff or not 0 <= checksum <= 0xffffffff:
        raise ValueError('Invalid base identity for the transfer position correction.')
    a, b = 'Transfer position A input channel', 'Transfer position B input channel'
    config = base['Settings']['Controller']
    old_a, old_b = config[a], config[b]
    config[a], config[b] = old_b, old_a
    if json.dumps(base, sort_keys=True, allow_nan=False) != json.dumps(corrected, sort_keys=True, allow_nan=False):
        raise ValueError('The review must exchange only the two transfer position inputs.')
    marker = 'constexpr uint32_t positionSwap[] = {0, 0, 0, 0};'
    if source.count(marker) != 1:
        raise ValueError('Expected exactly one transfer position staging marker.')
    return source.replace(marker, 'constexpr uint32_t positionSwap[] = {%dU, %dU, %dU, %dU};' %
                          (generation, checksum, old_a, old_b))


def prepare_dual(document, inverter, line_power, charger):
    """Stage a private review copy from an old board map without contacting hardware."""
    import copy
    before = io_report(document)
    if before['design'] != 'Unconfirmed' or before['conflicts']:
        raise ValueError('Start with an unambiguous, unconverted backup.')
    if any(type(ch) is not int or not 1 <= ch <= 8 for ch in (inverter, line_power, charger)):
        raise ValueError('Choose outputs 1 to 8.')
    candidate = copy.deepcopy(document)
    settings = candidate['Settings']
    controller = settings['Controller']
    loads = [d for d in settings['Devices'] if d['ID'] == 'ac_charger' and d['Enabled']
             and d['Type'] == 'AC Charger' and d['Connection'] == 'Board I/O']
    if len(loads) != 1 or loads[0]['Manual mode'] != -1 or loads[0]['Output active high'] is not True:
        raise ValueError('Confirm one active-high board charger set to Off.')
    if (controller['Transfer assist output channel'] != inverter or
            controller['Transfer assist output active high'] is not True or
            loads[0]['Output channel'] != line_power or controller['Spare output channel'] != charger):
        raise ValueError('The old assist, charger and spare do not match the requested conversion.')
    if any(d['Enabled'] and d['Type'] == 'Generator' and d.get('Output channel') for d in settings['Devices']):
        raise ValueError('The generator still has a physical output.')
    controller['Transfer hardware'] = {'Design': 'Dual contactor', 'Inverter output': inverter, 'Line Power output': line_power}
    controller['Transfer assist output channel'] = 0
    controller['Use camper output voltage feedback'] = False
    controller['Spare output channel'] = 0
    controller['Generator automatic enabled'] = False
    loads[0]['Output channel'] = charger
    if io_report(candidate)['conflicts']:
        raise ValueError('Duplicate wiring after conversion.')
    return candidate


_TRANSFER_ROLES = ('inverter', 'line_power', 'output', 'inverter_contact', 'line_power_contact')


def _transfer_window(capture):
    """Validate one controller trace without filling in missing samples."""
    boot, trace = capture.get('boot_id'), capture.get('transfer')
    if not isinstance(boot, str) or not boot or not isinstance(trace, dict) or trace.get('dual') is not True:
        raise ValueError('Expected one dual transfer timing capture with a boot ID.')
    events = trace.get('events')
    if not isinstance(events, list) or not events or len(events) > 32:
        raise ValueError('Missing or invalid transfer event window.')
    overwritten = trace.get('overwritten')
    if type(overwritten) is not int or overwritten < 0:
        raise ValueError('Invalid recorder history count.')
    if overwritten:
        # Never reconstruct a partial transition from the overwritten prefix.
        first = next((i for i, e in enumerate(events) if e.get('event') == 'requested'), len(events))
        events = events[first:]
    # Translate earlier captures on a copy, retaining the original timestamps and evidence.
    events = [dict(event) for event in events]
    previous = -1
    for event in events:
        for earlier, current in (('shore', 'line_power'), ('shore_contact', 'line_power_contact')):
            if earlier in event:
                if current in event and event[current] != event[earlier]:
                    raise ValueError('Conflicting Line Power feedback.')
                event[current] = event.pop(earlier)
        if event.get('target') == 'shore':
            event['target'] = 'line_power'
        at, kind = event.get('at_us'), event.get('event')
        if type(at) is not int or at < 0 or at < previous:
            raise ValueError('Invalid or out-of-order transfer timestamp.')
        previous = at
        if kind in ('raw', 'qualified'):
            gap = event.get('gap_us')
            if type(gap) is not int or gap < 0 or gap > at:
                raise ValueError('Invalid input sample interval.')
            values = tuple(event[name] for name in _TRANSFER_ROLES)
            if any(v is not None and (type(v) is not int or v not in (0, 1)) for v in values):
                raise ValueError('Invalid transfer indication.')
        elif kind not in ('requested', 'driver_confirmed', 'driver_failed') or event.get('target') not in ('off', 'line_power', 'inverter'):
            raise ValueError('Invalid transfer driver event.')
    return boot, overwritten, events


def pickup_report(capture):
    """Describe requests and observed inputs without assuming that either contactor moved."""
    boot, overwritten, events = _transfer_window(capture)
    attempts, levels = [], {}
    attempt = phase = pending = None
    for event in events:
        at, kind = event['at_us'], event['event']
        if kind in ('raw', 'qualified'):
            snapshot = {key: event[key] for key in _TRANSFER_ROLES}
            levels[kind] = dict(at_us=at, **snapshot)
            if phase is not None:
                phase['samples'].append(dict(kind=kind, after_request_us=at-phase['request_us'],
                                             gap_us=event['gap_us'], **snapshot))
            continue
        target = event['target']
        if kind == 'requested':
            if pending is not None:
                raise ValueError('Missing relay readback.')
            phase = dict(target=target, request_us=at, readback=None, samples=[])
            pending = target
            if target != 'off':
                attempt = dict(last_inputs_before_request=levels.copy(), pickup=phase, releases=[])
                attempts.append(attempt)
            elif attempt is not None:
                phase['after_pickup_request_us'] = at - attempt['pickup']['request_us']
                attempt['releases'].append(phase)
            continue
        if pending != target:
            raise ValueError('Relay readback does not match the request.')
        phase['readback'] = dict(result=kind, after_request_us=at-phase['request_us'])
        pending = None
    return dict(boot_id=boot, overwritten_before_window=overwritten, observed_requests=attempts)


def transfer_report(capture):
    """Measure a complete handover only when the source, contact and output agree."""
    boot, overwritten, events = _transfer_window(capture)
    samples, transfers = {}, []
    request = driver = outgoing = released = incoming = None
    for event in events:
        at, kind = event['at_us'], event['event']
        if kind in ('raw', 'qualified'):
            if not event['gap_us'] and (outgoing or incoming is not None):
                raise ValueError('Initial input sample cannot prove a transition.')
            values = tuple(event[name] for name in _TRANSFER_ROLES)
            if values[3:] == (1, 1):
                raise ValueError('Both contactors indicated closed.')
            samples[kind] = values
            if released is not None and incoming is None and values[2:] != (0, 0, 0):
                released = None  # A new open interval must begin after any interruption.
            if kind != 'qualified' or values != samples.get('raw') or None in values or request is not None:
                continue
            if driver == 'off' and outgoing and values[2:] == (0, 0, 0):
                if released is None:
                    released = at  # First matching sampled release, independent of driver acknowledgement.
            elif driver in ('line_power', 'inverter'):
                expected = (1, 1, 0) if driver == 'inverter' else (1, 0, 1)
                if values[2:] != expected or not values[_TRANSFER_ROLES.index(driver)]:
                    continue
                if incoming is not None and outgoing != driver and released is not None:
                    transfers.append(dict(source=outgoing, destination=driver, release_us=released-off_at,
                                          open_to_request_us=incoming-released, pickup_us=at-incoming))
                outgoing, released, incoming = driver, None, None
            continue
        target = event.get('target')
        if kind == 'driver_failed':
            raise ValueError('Failed or unknown transfer driver event.')
        if kind == 'requested':
            if request is not None:
                raise ValueError('Missing relay readback.')
            request = target
            if target == 'off':
                if incoming is not None or driver == 'off':
                    outgoing = None  # Cancellation or a repeated stop cannot prove a changeover.
                off_at, released, incoming = at, None, None
            elif outgoing:
                if driver != 'off' or released is None:
                    raise ValueError('No confirmed release before the incoming request.')
                incoming = at
        else:
            if request != target:
                raise ValueError('Relay readback does not match the request.')
            driver, request = target, None
    if request is not None or incoming is not None or not transfers:
        raise ValueError('No complete transfer with matching source, contact and output evidence.')
    return dict(boot_id=boot, overwritten_before_window=overwritten, observed_transfers=transfers)


def main():
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument('--controller',help='IPv4 address of your own controller')
    opts = arg.add_mutually_exclusive_group(required=True)
    for mode in ('pair','verify','card-list','recover','initial-migrate','mig-status','usb-host-cycle'):
        opts.add_argument('--'+mode,action='store_true')
    for mode in ('settings-read','settings-write','daily-restore'):
        opts.add_argument('--'+mode,type=Path)
    opts.add_argument('--settings-backup', type=Path, metavar='DIRECTORY', help='Save an immutable private settings backup and manifest.')
    opts.add_argument('--settings-restore', type=Path, metavar='BACKUP', help='Restore Settings from one checked private backup.')
    opts.add_argument('--io-report', type=Path, help='Read a private backup offline and print the redacted I/O map.')
    opts.add_argument('--pickup-report', type=Path, help='Inspect individual contactor requests and input samples offline.')
    opts.add_argument('--transfer-report', type=Path, help='Measure a saved transfer timing response offline.')
    opts.add_argument('--card-file',nargs=2,metavar=('NAME','OUTPUT'))
    opts.add_argument('--stage-dual', nargs=5, metavar=('BACKUP', 'NEW_PRIVATE_FILE', 'INVERTER_RO', 'LINE_POWER_RO', 'CHARGER_RO'),
                      help='Create an offline conversion candidate only. Never uploads or overwrites a file.')
    args = arg.parse_args()
    if args.transfer_report or args.pickup_report:
        try:
            report = pickup_report if args.pickup_report else transfer_report
            path = args.pickup_report or args.transfer_report
            print(json.dumps(report(json.loads(path.read_text(encoding='utf-8-sig'))), indent=2))
        except (OSError, AttributeError, KeyError, TypeError, ValueError) as error:
            arg.error(str(error))
        return
    if args.stage_dual:
        source, target, *outputs = args.stage_dual
        _, document = _settings_json(source)
        candidate = prepare_dual(document, *map(int, outputs))
        _new_file(Path(target), (json.dumps(candidate, indent=2, ensure_ascii=False) + '\n').encode())
        print('Private review copy saved. Nothing sent to the controller.')
        return
    if args.io_report:
        _, document = _settings_json(args.io_report)
        report = io_report(document)
        print(json.dumps(report, indent=2))
        if report['conflicts']:
            raise SystemExit(2)
        return
    if not args.controller:
        arg.error('Provide --controller with your own controller address.')
    client = Management(args.controller)
    if args.pair or args.verify:
        for attempt in range(4):
            try:
                client.verify(pair=args.pair)
                break
            except (OSError,http.client.HTTPException,RuntimeError) as exc:
                if attempt==3 or (isinstance(exc,RuntimeError) and str(exc)!='Private operation returned HTTP 503.'):
                    raise
                time.sleep(2+attempt)
    elif args.settings_read:
        _new_file(args.settings_read,(json.dumps(client.read(),indent=2,ensure_ascii=False)+'\n').encode())
        print('Private backup written. Protect this file as it contains credentials.')
    elif args.settings_backup:
        settings, manifest = client.settings_backup(args.settings_backup)
        print(json.dumps({'settings': str(settings), 'manifest': str(manifest)}))
    elif args.settings_restore:
        print('Verified settings revision', client.settings_restore(args.settings_restore))
    elif args.settings_write:
        print('Verified settings revision',client.write(args.settings_write)) # Report the settings counter independently of firmware version.
    elif args.card_list:
        for item in client.inventory():
            print(json.dumps(item))
    elif args.card_file:
        client.backup(args.card_file[0],Path(args.card_file[1]))
    elif args.usb_host_cycle:
        print(client.request('usb-host-cycle',{'command':'usb host cycle'}).get('accepted'))
    elif args.daily_restore:
        print(client.request('daily-restore',args.daily_restore.read_bytes()).get('saved'))
    else:
        name = 'recover' if args.recover else 'initial-migrate' if args.initial_migrate else 'mig-status'
        result = client.request(name,{})
        print({k:v for k,v in result.items() if k in ('pending','restored','state','restart_scheduled')})


if __name__=='__main__':
    try:
        main()
    except Exception as exc:
        raise SystemExit('Management failed: '+str(exc)) from None
