#!/usr/bin/env python3
"""Checked stock ACDB import. No device I/O, downloads or proprietary source data.

Schema references: AudioReach graphservices 7e4e1dc2 (BuildSubgraphDataRsp,
AcdbGetSubgraphConnectionData, AcdbFindModuleCKV) and engine d416046c.
Input bytes remain local; APM headers are generated rather than copying the
ACDB's 12-byte storage headers. Every offset is relative to its owning chunk.
"""
import hashlib
import struct
import xml.etree.ElementTree as ET
from pathlib import Path


class Invalid(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise Invalid(message)


class Reader:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def take(self, size):
        require(0 <= size <= len(self.data) - self.pos, 'truncated record')
        data = self.data[self.pos:self.pos + size]
        self.pos += size
        return data

    def words(self, count=1):
        require(0 <= count <= 65536, 'excessive count')
        return struct.unpack('<' + 'I' * count, self.take(4 * count))

    def done(self):
        require(self.pos == len(self.data), 'unconsumed bytes')


def sha(data):
    return hashlib.sha256(data).hexdigest()


def apm(iid, pid, data):
    require(iid and pid and data, 'invalid APM parameter')
    return struct.pack('<4I', iid, pid, len(data), 0) + data + bytes(-len(data) % 8)


class Acdb:
    def __init__(self, data):
        require(12 <= len(data) <= 16 * 1024 * 1024, 'ACDB size')
        r = Reader(data)
        require(r.take(4) == b'ACDB', 'ACDB magic')
        self.version, size = r.words(2)
        require(size == len(data) - 12, 'ACDB envelope size')
        self.chunks = {}
        while r.pos < len(data):
            tag, size = r.take(4), r.words()[0]
            require(tag not in self.chunks, 'duplicate chunk')
            self.chunks[tag] = r.take(size)
        r.done()

    def at(self, tag, offset=0):
        require(tag in self.chunks, 'missing ' + repr(tag))
        chunk = self.chunks[tag]
        require(0 <= offset < len(chunk), 'chunk offset ' + repr(tag))
        return Reader(chunk[offset:])

    def rows(self, tag, offset, stride):
        r = self.at(tag, offset)
        count, = r.words()
        require(count <= 65536, 'table count')
        return [r.words(stride) for _ in range(count)]

    def pool(self, offset):
        r = self.at(b'POOL', offset)
        return r.take(r.words()[0])

    def graphs(self):
        r, graphs = self.at(b'GKVT'), []
        count, = r.words()
        require(count <= 65536, 'graph table count')
        for _ in range(count):
            nk, entries = r.words(2)
            require(0 < nk <= 32 and entries <= 65536, 'graph key count')
            for _ in range(entries):
                keys, offset = r.words(nk), r.words()[0]
                require(len(set(keys)) == nk, 'duplicate graph key')
                lut = self.at(b'GKVL', offset)
                key_count, rows = lut.words(2)
                require(key_count == nk and rows <= 65536, 'graph LUT')
                for _ in range(rows):
                    values, dep, prop = lut.words(nk), *lut.words(2)
                    require(len(graphs) < 65536, 'total graph row count')
                    graphs.append((dict(zip(keys, values)), dep, prop))
        r.done()
        return graphs

    def owners(self):
        r, result = self.at(b'SGIT'), {}
        count, = r.words()
        require(count <= 65536, 'SGIT count')
        for _ in range(count):
            sg, processors, size = r.words(3)
            require(0 < processors <= 8, 'SGIT processor count')
            entry = Reader(r.take(size))
            for _ in range(processors):
                domain, modules = entry.words(2)
                for _ in range(modules):
                    mid, iid = entry.words(2)
                    require(iid and mid and iid not in result, 'SGIT duplicate instance')
                    result[iid] = dict(sg=sg, mid=mid, domain=domain)
            entry.done()
        r.done()
        return result

    def tagged(self, sg, tag, keys):
        key_rows = [off for t, off in self.rows(b'MTKL', 0, 2) if t == tag]
        require(len(key_rows) == 1, 'tag key definition')
        k = Reader(self.pool(key_rows[0]))
        ids = k.words(k.words()[0])
        k.done()
        require(0 < len(ids) <= 32 and tuple(sorted(keys)) == ids, 'full TKV required')
        offsets = [off for s, t, off in self.rows(b'MTKT', 0, 3) if s == sg and t == tag]
        require(len(offsets) == 1, 'tag lookup identity')
        r = self.at(b'MTLU', offsets[0])
        nk, count = r.words(2)
        require(nk == len(ids) and count <= 65536, 'tag LUT count')
        matches = []
        for _ in range(count):
            values, definition, offsets = r.words(nk), *r.words(2)
            if values == tuple(keys[x] for x in ids):
                defs, dots = self.rows(b'MTDE', definition, 2), self.rows(b'MTDO', offsets, 1)
                require(len(defs) == len(dots), 'tag DEF/DOT count')
                matches.append([(iid, pid, self.pool(off)) for (iid, pid), (off,) in zip(defs, dots)])
        require(len(matches) == 1, 'TKV must match exactly one entry')
        return matches[0]

    def dependencies(self, offset):
        r, deps = Reader(self.pool(offset)), {}
        count, = r.words()
        require(0 < count <= 32, 'subgraph count')
        for _ in range(count):
            sg, n = r.words(2)
            require(sg and sg not in deps and n <= count, 'subgraph dependency')
            deps[sg] = list(r.words(n))
            require(len(set(deps[sg])) == n, 'duplicate dependency')
        r.done()
        order, visiting = [], set()

        def visit(sg):
            require(sg in deps, 'missing dependent subgraph')
            require(sg not in visiting, 'dependency cycle')
            if sg in order:
                return
            visiting.add(sg)
            for dep in deps[sg]:
                visit(dep)
            visiting.remove(sg)
            order.append(sg)

        for sg in deps:
            visit(sg)
        return deps, order

    def properties(self, offset, deps):
        r, result = Reader(self.pool(offset)), {}
        count, = r.words()
        require(count == len(deps), 'property subgraph count')
        for _ in range(count):
            sg, size = r.words(2)
            require(sg in deps and sg not in result, 'property subgraph identity')
            entry = Reader(r.take(size))
            driver = entry.take(entry.words()[0])
            spf = Reader(entry.take(entry.words()[0]))
            entry.done()
            params = []
            while spf.pos < len(spf.data):
                iid, pid, n = spf.words(3)
                body = spf.take(n)
                require(not any(spf.take(-n % 8)), 'nonzero storage padding')
                require(iid == 1 and pid in range(0x08001000, 0x08001005), 'unsupported graph property')
                require(pid not in [p[1] for p in params], 'duplicate graph property')
                apm(iid, pid, body)  # validate size before allowing a plan
                params.append((iid, pid, body))
            spf.done()
            result[sg] = dict(driver_sha256=sha(driver), driver_bytes=len(driver), params=params)
        r.done()
        return result

    def connections(self, deps):
        result = []
        for src, dst, definition, offsets in self.rows(b'SCLU', 0, 4):
            if src in deps and dst in deps:
                defs, dots = self.rows(b'SCDE', definition, 2), self.rows(b'SCDO', offsets, 1)
                require(len(defs) == len(dots), 'connection DEF/DOT mismatch')
                for (iid, pid), (offset,) in zip(defs, dots):
                    require(iid == 1 and pid == 0x08001004, 'unsupported cross-subgraph parameter')
                    result.append((iid, pid, self.pool(offset)))
        return result

    def calibration(self, deps):
        r, defaults = self.at(b'CSLU'), {}
        count, = r.words()
        require(count <= 65536, 'calibration SG count')
        for _ in range(count):
            sg, entries = r.words(2)
            require(entries <= 65536, 'calibration key count')
            for _ in range(entries):
                keys, lut = r.words(2)
                if sg not in deps:
                    continue
                key_ids = self.at(b'CAKT', keys)
                nk, = key_ids.words()
                key_ids.words(nk)
                l = self.at(b'CDLU', lut)
                nk2, rows = l.words(2)
                require(nk == nk2 and nk <= 32 and rows <= 65536, 'calibration LUT')
                for _ in range(rows):
                    l.words(nk)
                    definition, offsets, _dot2 = l.words(3)
                    if nk:
                        continue  # keyed overrides require explicit selection, never row zero
                    require(sg not in defaults, 'ambiguous default CKV')
                    defs, dots = self.rows(b'CDDE', definition, 2), self.rows(b'CDDO', offsets, 1)
                    require(len(defs) == len(dots), 'calibration DEF/DOT mismatch')
                    defaults[sg] = [(iid, pid, self.pool(off)) for (iid, pid), (off,) in zip(defs, dots)]
        r.done()
        require(set(defaults) == set(deps), 'missing default CKV')
        return defaults


def graph_inventory(properties, cross):
    modules, containers, links, ports = {}, {}, [], {}
    for sg, entry in properties.items():
        for _iid, pid, data in entry['params']:
            r = Reader(data)
            count, = r.words()
            if pid == 0x08001002:
                for _ in range(count):
                    owner, container, n = r.words(3)
                    require(owner == sg and container in containers, 'module owner/container')
                    for _ in range(n):
                        mid, iid = r.words(2)
                        require(mid and iid and iid not in modules, 'module identity collision')
                        modules[iid] = dict(mid=mid, sg=sg, container=container)
            elif pid == 0x08001000:
                for _ in range(count):
                    container, n = r.words(2)
                    props = []
                    for _ in range(n):
                        prop, size = r.words(2)
                        props.append((prop, r.take(size)))
                    require(container not in containers, 'duplicate container')
                    containers[container] = props
            elif pid == 0x08001003:
                for _ in range(count):
                    iid, n = r.words(2)
                    for _ in range(n):
                        prop, size = r.words(2)
                        body = r.take(size)
                        if prop == 0x08001015:
                            require(size == 8 and iid not in ports, 'port info')
                            ports[iid] = struct.unpack('<II', body)
            elif pid == 0x08001004:
                links.extend(r.words(4) for _ in range(count))
            elif pid == 0x08001001:
                for _ in range(count):
                    owner, n = r.words(2)
                    require(owner == sg, 'subgraph property owner')
                    for _ in range(n):
                        _prop, size = r.words(2)
                        r.take(size)
            r.done()
    for _iid, _pid, data in cross:
        r = Reader(data)
        links.extend(r.words(4) for _ in range(r.words()[0]))
        r.done()
    require(set(ports) == set(modules), 'missing module port info')
    require(len(set(links)) == len(links), 'duplicate connection')
    deferred = [link for link in links if link[0] not in modules or link[2] not in modules]
    for src, op, dst, ip in links:
        if (src, op, dst, ip) in deferred:
            continue  # stock shared device SG also has hooks into inactive graphs
        require(ports[src][1] and ports[dst][0] and op and ip and op & 1 and not ip & 1,
                'invalid connection port direction')
    return modules, links, deferred


def backend(resource, mixer):
    require(b'\0' not in resource and b'<!ENTITY' not in resource and b'<!DOCTYPE' not in resource, 'XML entities/encoding')
    tree = ET.fromstring(resource)
    speakers = [n for n in tree.iter('out-device') if n.findtext('id') == 'PAL_DEVICE_OUT_SPEAKER']
    require(len(speakers) == 1, 'ambiguous speaker backend')
    device = speakers[0]
    def value(name):
        return device.findtext(name)
    result = dict(rate=int(value('samplerate')), bits=int(value('bit_width')), channels=int(value('channels')),
                  name=value('back_end_name'), sample_format=value('supported_bit_format'))
    require(result['rate'] == 48000 and result['bits'] == 24 and result['channels'] == 4 and
            result['name'] == 'TDM-LPAIF-RX-SECONDARY' and result['sample_format'] == 'PAL_AUDIO_FMT_PCM_S24_LE',
            'unexpected speaker transport')
    require(b'\0' not in mixer and b'<!ENTITY' not in mixer and b'<!DOCTYPE' not in mixer, 'XML entities/encoding')
    root = ET.fromstring(mixer)
    controls = {x.attrib['name']: x.attrib['value'] for x in root.findall('ctl')}
    require(len(controls) == len(root.findall('ctl')), 'duplicate mixer defaults')
    path = [x for x in root.findall('path') if x.attrib.get('name') == 'speaker']
    require(len(path) == 1, 'speaker mixer path')
    active = {x.attrib['name']: x.attrib['value'] for x in path[0].findall('ctl')}
    require(len(active) == len(path[0].findall('ctl')), 'duplicate active mixer control')
    amps = []
    for name in ('TRL', 'TLH', 'TLL', 'BLH', 'BLL', 'BRL'):
        require(controls[name + ' DSP1 Firmware'] == 'Protection' and
                controls[name + ' DSP1 Preload Switch'] == '1' and
                controls[name + ' DSP RX1 Source'] == 'ASPRX1' and
                controls[name + ' DSP RX2 Source'] == 'ASPRX2' and
                active[name + ' PCM Source'] == 'DSP', 'amplifier DSP route')
        amps.append(dict(name=name, rx1=int(controls[name + ' ASPRX1 Slot Position']),
                         rx2=int(controls[name + ' ASPRX2 Slot Position']),
                         gain=int(controls[name + ' Amp Gain']),
                         delta=controls.get(name + ' Fast Use Case Delta File')))
        amp = amps[-1]
        selected = {**controls, **active}
        # Delta Select is the actual shipped driver's consumer. The old Fast
        # Use Case text names are recorded, never interpreted as WMDR inputs.
        require(int(selected.get(name + ' Delta Select', '0')) == 0, 'nonzero Delta Select needs pinned coefficients')
        require(selected.get(name + ' DRE Switch') == '0' and
                selected.get(name + ' PCM Soft Ramp') == '4ms' and
                selected.get(name + ' ASPTX Ref') == 'Ref' and
                selected.get(name + ' Channel Swap') == 'Off', 'unsupported amp runtime policy')
        source_codes = {'Zero': 0, 'DSP': 0x36}
        amp['tx_sources'] = [source_codes[selected[name + f' ASP TX{i} Source']] for i in range(1, 5)]
        amp['tx_slots'] = [int(selected[name + f' ASPTX{i} Slot Position']) for i in range(1, 5)]
        require(all(0 <= s <= 7 for s in amp['tx_slots']), 'amp TX slot')
        amp['tx_mask'] = sum(1 << i for i, source in enumerate(amp['tx_sources']) if source)
        amp['noise_gate'] = int(selected[name + ' Noise Gate'])
        amp['dre'] = 0
        require(amp['noise_gate'] == 16245, 'amp speaker noise gate')
    require([(x['rx1'], x['rx2']) for x in amps] == [(0,4),(2,6),(2,6),(3,7),(3,7),(1,5)], 'slot distribution')
    require(all(x['gain'] == 18 for x in amps), 'unsupported amplifier gain')
    require([x['tx_mask'] for x in amps] == [0, 1, 1, 1, 0, 1] and
            [x['tx_slots'][0] for x in amps] == [0, 1, 0, 3, 0, 2], 'amp reference distribution')
    result['amps'] = amps
    return result


def tdm_config(data):
    """param_id_tdm_intf_cfg_t, packed, from the pinned pcm_tdm_api.h."""
    require(len(data) == 28, 'TDM payload size')
    names = ('lpaif', 'interface', 'sync_source', 'data_output_enable',
             'slot_mask', 'slots', 'slot_width', 'sync_mode', 'invert_sync',
             'data_delay', 'reserved')
    result = dict(zip(names, struct.unpack('<IIHHIHHHHHH', data)))
    expected = (0, 1, 1, 1, 15, 4, 32, 0, 0, 1, 0)
    require(tuple(result.values()) == expected, 'unsupported original TDM configuration')
    result['bit_clock_hz'] = 48000 * result['slots'] * result['slot_width']
    return result


def route_boundaries(modules, links, deferred, calibration, dap):
    """Close the selected route, without importing unrelated echo/voice graphs.

    All omitted links must be outgoing fanouts. An external source is a real
    dependency, never an optional hook. Every retained edge has local owners.
    """
    for src, _op, dst, _ip in deferred:
        require(src in modules and dst not in modules, 'external input dependency')
    active = [x for x in links if x not in deferred]
    require(modules.get(0x4433, {}).get('mid') == 0x0700100e, 'stock TDM sink')
    def reachable(start, skip=None):
        seen, todo = set(), [start]
        while todo:
            iid = todo.pop()
            if iid == skip or iid in seen:
                continue
            seen.add(iid)
            todo.extend(x[2] for x in active if x[0] == iid)
        return seen
    require(dap in reachable(0x4001) and 0x4433 in reachable(dap), 'disconnected DAP route')
    require(0x4433 not in reachable(0x4001, dap), 'unprotected DAP bypass')
    params = {(iid, pid): data for items in calibration.values() for iid, pid, data in items}
    require(params.get((0x4433, 0x08001017)) == struct.pack('<IHHI', 48000, 24, 4, 1), 'TDM hardware media format')
    # Physical lane 1, not a second set of four programme channels.
    require(params.get((0x4433, 0x0800106a)) == struct.pack('<HH', 2, 0), 'TDM lane configuration')
    require(params.get((0x4433, 0x0800113c)) == struct.pack('<4I', 0, 0, 4, 0), 'TDM clock configuration')
    require(params.get((0x4474, 0x08001024)) == struct.pack('<IHH4H', 48000, 24, 4, 1, 2, 4, 5), 'backend MFC media format')
    return dict(source=0x4001, dap=dap, sink=0x4433, lane_mask=2,
                rate=48000, bits=24, channels=4, channel_map=[1, 2, 4, 5],
                internal_media='inherited; negotiated by ADSP GRAPH_PREPARE',
                omitted_outgoing_fanouts=len(deferred))


# HAL applies system volume attenuation before ADSP/DAP without dynamic pregain
# sync (preg=0). Stock ACDB default CKV leaves Dolby Volume Leveler, Media
# Intelligence steering and Dialogue Enhancer enabled, causing automatic gain
# pumping while the system volume slider is unchanged. Zero these seven 4-byte
# DAP parameters (matching Xiaomi odm_a dax-default.xml Music speaker policy)
# while preserving static speaker tuning (aoon/geon/vbon/aron), TDM and six-amp
# protection. Every PID must exist as a 4-byte parameter in the stock ACDB.
DAP_STABLE_VOLUME_OVERRIDES = {
    0x10738: 0,  # deon: dialog-enhancer-enable -> 0
    0x1073c: 0,  # dvle: volume-leveler-enable -> 0
    0x1073d: 0,  # dvla: volume-leveler-amount -> 0
    0x108e5: 0,  # miee: mi-ieq-steering-enable -> 0
    0x108e6: 0,  # mdle: mi-dv-leveler-steering-enable -> 0
    0x108e7: 0,  # mdee: mi-dialog-enhancer-steering-enable -> 0
    0x108e8: 0,  # msce: mi-surround-compressor-steering-enable -> 0
}


def apply_dap_override(pid, data, applied):
    if pid not in DAP_STABLE_VOLUME_OVERRIDES:
        return data
    require(len(data) == 4, 'unexpected DAP override parameter size')
    previous = struct.unpack('<i', data)[0]
    target = DAP_STABLE_VOLUME_OVERRIDES[pid]
    applied[hex(pid)] = dict(stock=previous, applied=target)
    return struct.pack('<i', target)


def make_plan(acdb, keys):
    db = Acdb(acdb)
    matches = [(d, p) for k, d, p in db.graphs() if k == keys]
    require(len(matches) == 1, 'graph selection must match exactly one full GKV')
    dep, prop = matches[0]
    deps, order = db.dependencies(dep)
    props = db.properties(prop, deps)
    cross = db.connections(deps)
    modules, links, deferred = graph_inventory(props, cross)
    owners = db.owners()
    for iid, module in modules.items():
        require(owners.get(iid) == dict(sg=module['sg'], mid=module['mid'], domain=2), 'SGIT graph mismatch')
    for src, _op, dst, _ip in deferred:
        require((src in modules) != (dst in modules), 'connection has no selected endpoint')
        other = dst if src in modules else src
        require(other in owners and owners[other]['sg'] not in deps and owners[other]['domain'] == 2,
                'unresolved external connection owner')
    calibration = db.calibration(deps)
    dap = [iid for iid, m in modules.items() if m['mid'] == 0x100108db]
    require(len(dap) == 1, 'DAP instance must be unique')
    boundaries = route_boundaries(modules, links, deferred, calibration, dap[0])
    # Preserve the stock identities as one isolated complete graph. These IDs may
    # not coexist with another stock graph; only explicitly audited dynamic-gain
    # DAP switches are overridden above, never opaque tuning tables.
    def active_parameter(p):
        iid, pid, body = p
        if pid == 0x08001004:
            r = Reader(body)
            connections = [r.words(4) for _ in range(r.words()[0])]
            r.done()
            connections = [x for x in connections if x not in deferred]
            if not connections:
                return b''
            body = struct.pack('<I', len(connections)) + b''.join(struct.pack('<4I', *x) for x in connections)
        return apm(iid, pid, body)
    open_data = b''.join(active_parameter(p) for sg in order for p in props[sg]['params']) + b''.join(active_parameter(p) for p in cross)
    params, enable, dap_overrides = [], None, {}
    for sg in order:
        seen = set()
        for iid, pid, data in calibration[sg]:
            require(iid in modules and modules[iid]['sg'] == sg, 'calibration instance/owner')
            require((iid, pid) not in seen, 'duplicate calibration parameter')
            seen.add((iid, pid))
            if iid == dap[0]:
                data = apply_dap_override(pid, data, dap_overrides)
            block = apm(iid, pid, data)
            if iid == dap[0] and pid == 0x10904:
                require(data == struct.pack('<I', 1), 'unexpected default DAP enable')
                enable = block
            else:
                params.append(block)
    require(enable is not None, 'missing default DAP policy')
    require(len(dap_overrides) == len(DAP_STABLE_VOLUME_OVERRIDES), 'missing expected DAP override PID')
    tdm = db.tagged(0xb0000002, 0xc0000004, {0xa9000000: 4})
    require(len(tdm) == 1 and tdm[0][:2] == (0x4433, 0x0800101b), 'TDM endpoint identity')
    transport = tdm_config(tdm[0][2])
    params.append(apm(*tdm[0]))
    return dict(keys=keys, dependencies=deps, order=order, properties=props, modules=modules,
                owners=owners, links=links, deferred_connections=deferred, dap_iid=dap[0],
                dap_overrides=dap_overrides, open=open_data, calibration=params, enable=enable,
                tdm=transport, boundaries=boundaries)
