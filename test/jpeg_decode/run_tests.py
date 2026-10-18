"""Compile JPEGDEC's real decoder; optionally reproduce against the old dependency."""
from pathlib import Path
import argparse
import shutil
import subprocess
import tempfile
import json
import re
import os

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument('--library', type=Path, default=root / 'lib/JPEGDEC/src')
parser.add_argument('--expect-skip-crash', action='store_true')
parser.add_argument('--record-baseline', action='store_true')
parser.add_argument('--original', action='store_true', help='reverse only the local progressive fix in the temporary copy')
args = parser.parse_args()
if args.record_baseline and not args.original:
    parser.error('--record-baseline requires --original')
golden_path = root / 'test/jpeg_decode/baseline_hashes.json'
golden = {} if args.record_baseline else (json.loads(golden_path.read_text()) if golden_path.exists() else {})

with tempfile.TemporaryDirectory(prefix='jpeg-regression-') as directory:
    temp = Path(directory)
    for width in (32, 64):
        source = temp / str(width)
        shutil.copytree(args.library, source)
        if args.original:
            implementation = source / 'jpeg.inl'
            text = implementation.read_text(encoding='utf-8')
            replacements = [
                ('signed short *pMCU = iMCU < 0 ? NULL : &pJPEG->sMCUs[iMCU];',
                 'signed short *pMCU = &pJPEG->sMCUs[iMCU & 0xffffff];'),
                ('if (ulCode && pMCU)', 'if (ulCode)'),
                ('if (pMCU) pMCU[0] = (short)*iDCPredictor;', 'pMCU[0] = (short)*iDCPredictor;'),
            ]
            for changed, original in replacements:
                assert text.count(changed) == 1
                text = text.replace(changed, original)
            start = text.index('        // This decoder emits only the initial DC preview')
            end = text.index('        pJPEG->iOptions |= JPEG_SCALE_EIGHTH;', start)
            text = text[:start] + text[end:]
            implementation.write_text(text, encoding='utf-8')
        header = source / 'JPEGDEC.h'
        text = header.read_text(encoding='utf-8')
        marker = '#if defined(__arm64__) || defined(__aarch64__) || defined (__x86_64__)\n#define REGISTER_WIDTH 64'
        assert text.count(marker) == 1
        # Keep the host ABI; select only the decoder's 32-bit entropy path to
        # match ESP32. No production algorithm is substituted by the test.
        if width == 32:
            header.write_text(text.replace(marker, '#if 0\n#define REGISTER_WIDTH 64'), encoding='utf-8')
        exe = temp / f'jpeg{width}.exe'
        subprocess.run(['g++', '-std=c++11', '-O2', '-D__LINUX__', '-DNO_SIMD',
                        '-I' + str(source), str(root / 'test/jpeg_decode/test.cpp'),
                        '-o', str(exe)], check=True)
        result = subprocess.run([str(exe), '--skip-marker']) if not args.record_baseline else None
        if args.expect_skip_crash:
            crashed = ((result.returncode & 0xffffffff) == 0xc0000005) if os.name == 'nt' else result.returncode in (-11, -7)
            assert crashed, f'expected an invalid-access crash, got {result.returncode}'
            print(f'Original {width}-bit decoder reproduced invalid-access crash: {result.returncode:#x}', flush=True)
            continue
        if not args.record_baseline:
            result.check_returncode()
            subprocess.run([str(exe), '--unsupported-scan'], check=True)
        fixtures = sorted((root / 'test/jpeg_decode/fixtures').glob('baseline*.jpg' if args.record_baseline else '*.jpg'))
        assert fixtures
        result = subprocess.run([str(exe), *map(str, fixtures)], check=True, capture_output=True, text=True)
        for line in result.stdout.splitlines():
            path, scale, digest = re.fullmatch(r'(.+) scale=1/(\d+) \d+x\d+ hash=([0-9a-f]+)', line).groups()
            if Path(path).name.startswith('baseline'):
                key = f'{width}/{Path(path).name}/scale{scale}'
                if args.record_baseline:
                    golden[key] = digest
                else:
                    assert golden[key] == digest, f'baseline pixels changed: {key}'
        status = 'recorded original baseline hashes' if args.record_baseline else 'baseline hashes match the original decoder'
        print(f'{len(result.stdout.splitlines())} real JPEG decodes; {status}', flush=True)
        print(f'JPEG {width}-bit path passed', flush=True)
if args.record_baseline:
    golden_path.write_text(json.dumps(golden, indent=2, sort_keys=True) + '\n')
