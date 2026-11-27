import json, pathlib, re, sys

def check_batch(idx_str):
    base = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else pathlib.Path(__file__).parent / 'input' / 'batches'
    src_p = base / f'batch_{idx_str}.json'
    dst_p = base / f'batch_{idx_str}_ru.json'
    src = json.loads(src_p.read_text(encoding='utf-8'))
    dst = json.loads(dst_p.read_text(encoding='utf-8'))
    assert len(src) == len(dst), f"Length mismatch: src={len(src)} dst={len(dst)}"
    by_i = {x['i']: x['ru'] for x in dst}
    errs = []
    for item in src:
        i = item['i']
        s = item['s']
        if i not in by_i:
            errs.append(f"[{i}] missing key")
            continue
        r = by_i[i]
        if not isinstance(r, str):
            errs.append(f"[{i}] not string")
            continue
        if s.strip() and not r.strip():
            errs.append(f"[{i}] empty translation for {s[:40]!r}")
        # Check {placeholder} tokens
        src_ph = sorted(re.findall(r'\{[A-Za-z0-9_]+\}', s))
        dst_ph = sorted(re.findall(r'\{[A-Za-z0-9_]+\}', r))
        if src_ph != dst_ph:
            errs.append(f"[{i}] placeholder mismatch src={src_ph} dst={dst_ph}")
        # Check Asset paths & URLs & /image tags
        for pat in (r"Texture2D'[^']+'", r"/image=[^\r\n]+", r"/imagesize=[0-9.]+", r"https?://[^\s]+"):
            sp = re.findall(pat, s)
            dp = re.findall(pat, r)
            if sp != dp:
                errs.append(f"[{i}] tag mismatch {pat}: src={sp} dst={dp}")
    if errs:
        print(f"FAIL batch_{idx_str}: {len(errs)} errors")
        for e in errs[:25]:
            print(" ", e)
        sys.exit(1)
    print(f"OK batch_{idx_str}: {len(src)} strings validated cleanly")

if __name__ == '__main__':
    check_batch(sys.argv[1])
