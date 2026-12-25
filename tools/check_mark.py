# Every update file must carry the mark of its own board and edition (src/ota.cpp, fileCheck()).
# python3 tools/check_mark.py <dir with *_APP_UPDATE.bin>
import re, sys
from pathlib import Path
KEY = {'CYD35': 'cyd35', 'S3': 's3', 'S3_40': 's340', 'P4C5': 'p4c5', 'WSCAN': 'wscan', 'S3CAN': 's3can'}
fw = re.search(r'#define VOTOL_FW "([^"]+)"', (Path(__file__).resolve().parents[1] / 'include/config.h').read_text()).group(1)
bad = 0
for f in sorted(Path(sys.argv[1]).glob('*_APP_UPDATE.bin')):
    n = f.name[len('VOTOL_'):-len('_APP_UPDATE.bin')]
    rs = n.endswith('_RS485'); key = KEY[n[:-6] if rs else n] + ('_485' if rs else '')
    d = f.read_bytes(); want = f'VOTOLFW|{key}|{fw}|'.encode()
    ok = d.count(want) == 1 and d[0] == 0xE9 and d[32:36] == bytes.fromhex('3254cdab')
    print('ok  ' if ok else 'FAIL', f.name, key, len(d)); bad += not ok
sys.exit(bad != 0)
