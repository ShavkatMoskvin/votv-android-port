import struct, pathlib, json, collections

# Assembles complete ru/Game.locres from:
# 1. en/Game.locres (all 19,263 keys, authoritative ns_hash, key_hash, src_hash)
# 2. ru_tut/Game.locres (3,709 existing translations kept verbatim)
# 3. reused identical-EN translations (689 unique EN strings -> ru_tut values)
# 4. batch_00_ru.json .. batch_08_ru.json (3,065 newly translated strings)

def read_fstring(b, off):
    ln, = struct.unpack_from('<i', b, off); off += 4
    if ln == 0:
        return '', off
    if ln < 0:
        c = -ln
        return b[off:off + (c - 1) * 2].decode('utf-16-le', errors='replace'), off + c * 2
    return b[off:off + ln - 1].decode('utf-8', errors='replace'), off + ln

def parse_locres(path):
    b = pathlib.Path(path).read_bytes()
    magic = b[:16]
    ver = b[16]
    str_off, = struct.unpack_from('<q', b, 17)
    off = 25
    so = str_off
    scnt, = struct.unpack_from('<I', b, so); so += 4
    strings = []
    for _ in range(scnt):
        txt, so = read_fstring(b, so)
        ref = struct.unpack_from('<i', b, so)[0] if ver >= 2 else 1
        if ver >= 2: so += 4
        strings.append((txt, ref))
    total_entries, = struct.unpack_from('<I', b, off); off += 4
    ns_cnt, = struct.unpack_from('<I', b, off); off += 4
    ns_list = []
    for _ in range(ns_cnt):
        ns_hash, = struct.unpack_from('<I', b, off); off += 4
        ns, off = read_fstring(b, off)
        k_cnt, = struct.unpack_from('<I', b, off); off += 4
        klist = []
        for _ in range(k_cnt):
            k_hash, = struct.unpack_from('<I', b, off); off += 4
            key, off = read_fstring(b, off)
            src_hash, = struct.unpack_from('<I', b, off); off += 4
            sidx, = struct.unpack_from('<i', b, off); off += 4
            val = strings[sidx][0] if 0 <= sidx < len(strings) else ''
            klist.append((key, k_hash, src_hash, val))
        ns_list.append((ns, ns_hash, klist))
    return magic, ver, ns_list

def encode_fstring(s):
    if s == '':
        return struct.pack('<i', 0)
    if all(ord(c) < 128 for c in s):
        raw = s.encode('ascii') + b'\x00'
        return struct.pack('<i', len(raw)) + raw
    raw = s.encode('utf-16-le') + b'\x00\x00'
    return struct.pack('<i', -(len(s) + 1)) + raw

def build_locres(magic, ver, ns_entries):
    string_table = []
    str_to_idx = {}
    ns_out = []
    total_entries = 0
    for ns, ns_hash, klist in ns_entries:
        k_out = []
        for key, k_hash, src_hash, val in klist:
            total_entries += 1
            if val not in str_to_idx:
                str_to_idx[val] = len(string_table)
                string_table.append([val, 0])
            idx = str_to_idx[val]
            string_table[idx][1] += 1
            k_out.append((key, k_hash, src_hash, idx))
        ns_out.append((ns, ns_hash, k_out))
    body = bytearray()
    body += struct.pack('<I', total_entries)
    body += struct.pack('<I', len(ns_out))
    for ns, ns_hash, k_out in ns_out:
        body += struct.pack('<I', ns_hash)
        body += encode_fstring(ns)
        body += struct.pack('<I', len(k_out))
        for key, k_hash, src_hash, idx in k_out:
            body += struct.pack('<I', k_hash)
            body += encode_fstring(key)
            body += struct.pack('<I', src_hash)
            body += struct.pack('<i', idx)
    str_offset = 16 + 1 + 8 + len(body)
    str_sec = bytearray()
    str_sec += struct.pack('<I', len(string_table))
    for txt, ref in string_table:
        str_sec += encode_fstring(txt)
        if ver >= 2:
            str_sec += struct.pack('<i', ref)
    return bytes(magic + struct.pack('<Bq', ver, str_offset) + body + str_sec)

import argparse
parser = argparse.ArgumentParser(description='Build the existing full RU Game.locres dataset.')
parser.add_argument('--input-root', type=pathlib.Path, required=True)
parser.add_argument('--audit-root', type=pathlib.Path, required=True)
parser.add_argument('--output-root', type=pathlib.Path)
args = parser.parse_args()
base = args.input_root
audit = args.audit_root

magic, ver, en_ns = parse_locres(base / 'VotV/Content/Localization/Game/en/Game.locres')
_, _, ru_tut_ns = parse_locres(base / 'ru_tut/VotV/Content/Localization/Game/ru/Game.locres')
ru_tut_map = {(ns, k): val for ns, _, kl in ru_tut_ns for k, _, _, val in kl}
reused_en_to_ru = json.loads((audit / 'existing_en_to_ru.json').read_text(encoding='utf-8'))
need_list = json.loads((audit / 'need_translate.json').read_text(encoding='utf-8'))

translated_by_en = {}
for bidx in range(9):
    bp = audit / 'batches' / f'batch_{bidx:02d}_ru.json'
    if not bp.exists():
        raise FileNotFoundError(f"Missing translated batch: {bp}")
    items = json.loads(bp.read_text(encoding='utf-8'))
    for item in items:
        idx = item['i']
        translated_by_en[need_list[idx]] = item['ru']

assert len(translated_by_en) == len(set(need_list)), f"Count mismatch: {len(translated_by_en)} vs {len(set(need_list))}"

# Preserve exact namespace & key order from en/Game.locres with authoritative hashes
ru_full_ns = []
counts = collections.Counter()
for ns, ns_hash, kl in en_ns:
    out_kl = []
    for key, k_hash, src_hash, en_val in kl:
        if (ns, key) in ru_tut_map:
            val = ru_tut_map[(ns, key)]
            counts['kept_ru_tut'] += 1
        elif en_val in reused_en_to_ru:
            val = reused_en_to_ru[en_val]
            counts['reused_identical_en'] += 1
        elif en_val in translated_by_en:
            val = translated_by_en[en_val]
            counts['newly_translated'] += 1
        else:
            raise KeyError(f"Missing translation for {(ns, key)}: {en_val[:40]!r}")
        out_kl.append((key, k_hash, src_hash, val))
    ru_full_ns.append((ns, ns_hash, out_kl))

blob = build_locres(magic, ver, ru_full_ns)
out_dir = (args.output_root or (audit / 'pak_stage')) / 'VotV' / 'Content' / 'Localization' / 'Game' / 'ru'
out_dir.mkdir(parents=True, exist_ok=True)
out_file = out_dir / 'Game.locres'
out_file.write_bytes(blob)

# Re-parse & validate 100%
_, v2, check_ns = parse_locres(out_file)
check_keys = sum(len(kl) for _, _, kl in check_ns)
en_keys = sum(len(kl) for _, _, kl in en_ns)
assert check_keys == en_keys == 19263, f"Key count mismatch: {check_keys} vs {en_keys}"
print(f"BUILT {out_file} size={len(blob)} keys={check_keys} breakdown={dict(counts)}")
