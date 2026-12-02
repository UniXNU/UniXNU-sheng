#!/usr/bin/env python3
"""Synthetic malformed-input regression for the production stock importers."""
import importlib.util
import json
from pathlib import Path
import struct
import tempfile
import unittest
from sheng_stock_audio import Acdb, DAP_STABLE_VOLUME_OVERRIDES, Invalid, Reader, apm, apply_dap_override, backend, make_plan, tdm_config, route_boundaries
from sheng_cs35_firmware import coefficients, controls, firmware, register


def words(*values):
    return struct.pack('<' + 'I' * len(values), *values)


def acdb(chunks):
    data = b''.join(tag + words(len(body)) + body for tag, body in chunks)
    return b'ACDB' + words(1, len(data)) + data


def pool(body):
    return words(len(body)) + body


def text(body, size):
    body = len(body).to_bytes(size, 'little') + body
    return body + bytes(-len(body) % 4)


def metadata():
    control = text(b'AUDIO_STATE', 1) + text(b'', 1) + text(b'', 2) + struct.pack('<HHI', 4, 0, 4)
    return words(0x5f212) + text(b'audio', 1) + text(b'', 2) + words(1) + struct.pack('<HHI', 11, 5, len(control)) + control


def wmfw():
    header = b'WMFW' + words(40) + struct.pack('<HBB', 0x300, 4, 3) + words(8192, 2046, 4096, 0) + bytes(12)
    return header + words(5 << 24, 4) + bytes(4) + words(0xf2 << 24, len(metadata())) + metadata()


def wmdr():
    return b'WMDR' + words(16) + b'\0\0\0\1\0\0\0\4' + struct.pack('<HHIIII', 4, 5, 0x5f223, 0x3010000, 48000, 4) + bytes(4)


class ImportTests(unittest.TestCase):
    def test_acdb_envelope(self):
        valid = acdb([(b'POOL', pool(words(0)))])
        Acdb(valid)
        for n in range(len(valid)):
            with self.assertRaises(Invalid):
                Acdb(valid[:n])
        with self.assertRaises(Invalid):
            Acdb(acdb([(b'POOL', b'x'), (b'POOL', b'y')]))

    def test_reader_bounds(self):
        for n in (-1, 5, 2**64):
            with self.assertRaises(Invalid):
                Reader(b'1234').take(n)
        with self.assertRaises(Invalid):
            Reader(b'').words(65537)

    def test_dependencies(self):
        def deps(body):
            return Acdb(acdb([(b'POOL', pool(body))])).dependencies(0)
        d, order = deps(words(3, 1, 0, 2, 1, 1, 3, 1, 2))
        self.assertEqual(order, [1, 2, 3])
        for body in (words(0), words(2, 1, 1, 2, 2, 1, 1), words(1, 1, 1, 2),
                     words(2, 1, 0, 1, 0), words(2, 1, 0, 2, 2, 1, 1)):
            with self.assertRaises(Invalid):
                deps(body)

    def test_owners(self):
        body = words(1, 100, 1, 16, 2, 1, 0x100108db, 0x4615)
        db = Acdb(acdb([(b'SGIT', body)]))
        self.assertEqual(db.owners()[0x4615], dict(sg=100, mid=0x100108db, domain=2))
        for n in range(len(body)):
            with self.assertRaises(Invalid):
                Acdb(acdb([(b'SGIT', body[:n])])).owners()
        dup = words(1, 100, 1, 24, 2, 2, 1, 10, 2, 10)
        with self.assertRaises(Invalid):
            Acdb(acdb([(b'SGIT', dup)])).owners()

    def test_tagged_full_key(self):
        # MTKL and MTKT contain a count followed by fixed records. POOL keeps
        # independent length-prefixed key definitions and parameter data.
        p = pool(words(1, 0xa9000000)) + pool(b'abcdef')
        chunks = [(b'POOL', p), (b'MTKL', words(1, 9, 0)), (b'MTKT', words(1, 1, 9, 0)),
                  (b'MTLU', words(1, 1, 4, 0, 0)), (b'MTDE', words(1, 0x4433, 0x0800101b)),
                  (b'MTDO', words(1, 12))]
        db = Acdb(acdb(chunks))
        self.assertEqual(db.tagged(1, 9, {0xa9000000: 4}), [(0x4433, 0x0800101b, b'abcdef')])
        for keys in ({}, {0xa9000000: 3}, {0xa9000000: 4, 1: 0}):
            with self.assertRaises(Invalid):
                db.tagged(1, 9, keys)

    def test_apm_byte_sizes(self):
        for n in range(1, 33):
            data = apm(1, 2, b'a' * n)
            self.assertEqual(len(data), 16 + (n + 7) // 8 * 8)
            self.assertEqual(struct.unpack_from('<I', data, 8)[0], n)
        with self.assertRaises(Invalid):
            apm(0, 2, b'a')
        with self.assertRaises(Invalid):
            make_plan(acdb([(b'GKVT', words(0))]), {})

    def test_firmware_and_metadata(self):
        f = firmware(wmfw())
        self.assertEqual(f['segments'][0]['register'], 0x2800000)
        self.assertEqual(f['controls'][0]['words'], 11)
        self.assertEqual(f['controls'][0]['name'], 'AUDIO_STATE')
        for n in range(len(wmfw())):
            with self.assertRaises(Invalid):
                firmware(wmfw()[:n])
        for offset, value in ((0, 0), (4, 39), (20, 65535), (40, 0xff000001)):
            data = bytearray(wmfw())
            struct.pack_into('<I', data, offset, value)
            with self.assertRaises(Invalid):
                firmware(data)
        with self.assertRaises(Invalid):
            controls(metadata() + b'x')

    def test_memory_windows(self):
        self.assertEqual(register(0x11, 201, 4), 0x2000000 + 600)
        self.assertEqual(register(5, 8191, 4), 0x2807ffc)
        for args in ((5, 8192, 4), (6, 2046, 4), (0x10, 1, 4), (5, 0, 3), (1, 0, 4), (5, -1, 4)):
            with self.assertRaises(Invalid):
                register(*args)

    def test_coefficient_records(self):
        f = firmware(wmfw())
        # Metadata is not the algorithm table. ROM algorithms are legitimate.
        self.assertEqual(coefficients(wmdr(), f)[0]['algorithm'], 0x5f223)
        for n in range(len(wmdr())):
            with self.assertRaises(Invalid):
                coefficients(wmdr()[:n], f)
        for offset, fmt, value in ((16, '<H', 3), (18, '<H', 0x10), (20, '<I', 0), (28, '<I', 44100), (32, '<I', 5)):
            data = bytearray(wmdr())
            struct.pack_into(fmt, data, offset, value)
            with self.assertRaises(Invalid):
                coefficients(data, f)

    def test_xml_rejects_entities(self):
        with self.assertRaises(Invalid):
            backend(b'<!DOCTYPE x []><x/>', b'<x/>')

    def test_backend_distribution_and_gain(self):
        resource = b'<r><out-device><id>PAL_DEVICE_OUT_SPEAKER</id><samplerate>48000</samplerate><bit_width>24</bit_width><channels>4</channels><back_end_name>TDM-LPAIF-RX-SECONDARY</back_end_name><supported_bit_format>PAL_AUDIO_FMT_PCM_S24_LE</supported_bit_format></out-device></r>'
        pairs = zip(('TRL','TLH','TLL','BLH','BLL','BRL'), (0,2,2,3,3,1))
        defaults, active = [], []
        for index, (name, rx) in enumerate(pairs):
            for suffix, value in (('DSP1 Firmware','Protection'),('DSP1 Preload Switch','1'),
                                  ('DSP RX1 Source','ASPRX1'),('DSP RX2 Source','ASPRX2'),
                                  ('ASPRX1 Slot Position',str(rx)),('ASPRX2 Slot Position',str(rx+4)),('Amp Gain','18'),
                                  ('DRE Switch','0'),('PCM Soft Ramp','4ms'),('ASPTX Ref','Ref'),
                                  ('Channel Swap','Off'),('Noise Gate','16245')):
                defaults.append(f'<ctl name="{name} {suffix}" value="{value}"/>')
            for tx in range(1,5):
                src = 'DSP' if tx == 1 and index in (1,2,3,5) else 'Zero'
                slot = (0,1,0,3,0,2)[index]
                defaults += [f'<ctl name="{name} ASP TX{tx} Source" value="{src}"/>',
                             f'<ctl name="{name} ASPTX{tx} Slot Position" value="{slot}"/>']
            active.append(f'<ctl name="{name} PCM Source" value="DSP"/>')
        mixer = ('<mixer>'+''.join(defaults)+'<path name="speaker">'+''.join(active)+'</path></mixer>').encode()
        self.assertEqual(len(backend(resource, mixer)['amps']), 6)
        for bad in (mixer.replace(b'value="18"',b'value="19"',1),
                    mixer.replace(b'Position" value="4"',b'Position" value="3"',1),
                    mixer.replace(b'</mixer>',defaults[0].encode()+b'</mixer>'),
                    mixer.replace(b'value="16245"',b'value="51"',1),
                    mixer.replace(b'value="4ms"',b'value="1ms"',1),
                    mixer.replace(b'</mixer>',b'<ctl name="TRL Delta Select" value="1"/></mixer>'),
                    mixer.replace(b'TLH ASP TX1 Source" value="DSP"',b'TLH ASP TX1 Source" value="Zero"',1)):
            with self.assertRaises(Invalid):
                backend(resource, bad)

    def test_tdm_fields(self):
        values = [0,1,1,1,15,4,32,0,0,1,0]
        form = '<IIHHIHHHHHH'
        data = struct.pack(form, *values)
        self.assertEqual(tdm_config(data)['bit_clock_hz'], 6144000)
        for i in range(len(values)):
            bad = values[:]
            bad[i] ^= 1
            with self.assertRaises(Invalid):
                tdm_config(struct.pack(form, *bad))
        for n in range(len(data)):
            with self.assertRaises(Invalid):
                tdm_config(data[:n])

    def test_selected_route_boundary(self):
        modules = {0x4001:{},0x4615:{},0x4433:dict(mid=0x0700100e)}
        links = [(0x4001,1,0x4615,2),(0x4615,1,0x4433,1),(0x4615,3,0xdead,1)]
        deferred = links[2:]
        cal = {1:[(0x4433,0x08001017,struct.pack('<IHHI',48000,24,4,1)),
                  (0x4433,0x0800106a,struct.pack('<HH',2,0)),
                  (0x4433,0x0800113c,struct.pack('<4I',0,0,4,0)),
                  (0x4474,0x08001024,struct.pack('<IHH4H',48000,24,4,1,2,4,5))]}
        self.assertEqual(route_boundaries(modules,links,deferred,cal,0x4615)['channels'],4)
        for bad_links, bad_deferred in ((links[1:],deferred),
                (links+[(0x4001,3,0x4433,3)],deferred),
                (links,[(0xdead,1,0x4615,1)])):
            with self.assertRaises(Invalid):
                route_boundaries(modules,bad_links,bad_deferred,cal,0x4615)
        for index in range(4):
            bad = {1:cal[1][:]}
            iid,pid,payload=bad[1][index]
            bad[1][index]=(iid,pid,bytes(len(payload)))
            with self.assertRaises(Invalid):
                route_boundaries(modules,links,deferred,bad,0x4615)

    def test_required_runtime_controls(self):
        spec = importlib.util.spec_from_file_location('stock_generate', Path(__file__).with_name('prepare-sheng-stock-audio.py'))
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        controls = [dict(algorithm=alg, name=name, kind=5, bytes=4, flags=flags) for alg, name, flags in
                    ((0x1820d6,'HALO_STATE',7),(0x5f212,'AUDIO_STATE',5),(0x5f212,'ERROR',5),
                     (0x5f224,'ALLOW_ACT_BOOT',3),(0x5f210,'CAL_AMBIENT',3),(0x5f20e,'INP_CND_CH_BAL',3))]
        module.runtime_controls(dict(controls=controls))
        for bad in (controls[:-1], controls+controls[:1],
                    controls[:-1]+[{**controls[-1], 'flags':5}],
                    controls[:-1]+[{**controls[-1], 'kind':6}]):
            with self.assertRaises(Invalid):
                module.runtime_controls(dict(controls=bad))

    def test_generator_disabled_and_hash_failure(self):
        spec = importlib.util.spec_from_file_location('stock_generate', Path(__file__).with_name('prepare-sheng-stock-audio.py'))
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            report = module.generate(None, root / 'out')
            self.assertFalse(report['available'])
            self.assertIn('native_stock_audio = {0}', (root / 'out/ShengStockAudioData.c').read_text())
            (root / 'fake').write_bytes(b'fake')
            item = {'path': 'fake', 'sha256': '0' * 64}
            doc = dict(schema=1, device='sheng', inputs={key: item for key in ('acdb', 'resource', 'mixer', 'firmware', *module.AMPS)})
            (root / 'manifest.json').write_text(json.dumps(doc))
            with self.assertRaisesRegex(Invalid, 'SHA256 mismatch'):
                module.generate(root / 'manifest.json', root / 'out')


    def test_dap_stable_volume_overrides(self):
        self.assertEqual(set(DAP_STABLE_VOLUME_OVERRIDES),
                         {0x10738, 0x1073c, 0x1073d, 0x108e5, 0x108e6, 0x108e7, 0x108e8})
        self.assertTrue(all(v == 0 for v in DAP_STABLE_VOLUME_OVERRIDES.values()))
        applied = {}
        for pid in DAP_STABLE_VOLUME_OVERRIDES:
            out = apply_dap_override(pid, struct.pack('<i', 1), applied)
            self.assertEqual(out, struct.pack('<i', 0))
            self.assertEqual(applied[hex(pid)], dict(stock=1, applied=0))
        self.assertEqual(apply_dap_override(0x10904, struct.pack('<i', 1), applied), struct.pack('<i', 1))
        with self.assertRaises(Invalid):
            apply_dap_override(0x1073c, b'\x01\x00', {})


if __name__ == '__main__':
    unittest.main()
