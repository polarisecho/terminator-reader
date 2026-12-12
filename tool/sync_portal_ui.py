"""Export shared firmware UI literals to the VP web root, or verify with --check."""
import argparse
import json
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--web-root', type=Path, help='Defaults to browser_tests.web_root')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    web = args.web_root
    if not web:
        config = ROOT / os.getenv('TERMINATOR_LOCAL_CONFIG', '.local/config.json')
        web = ROOT / json.loads(config.read_text(encoding='utf-8-sig'))['browser_tests']['web_root']
    if not (web / 'index.html').is_file() or not (web / 'cover.js').is_file():
        parser.error('Expected the Terminator public directory')
    stale = []
    for source, asset in [('paper_theme.h', 'paper-theme.css'), ('paper_shadows.h', 'paper-shadows.js')]:
        raw = (ROOT / 'src' / source).read_text(encoding='utf8').strip()
        if not raw.startswith('R"PAPER(') or not raw.endswith(')PAPER"'):
            raise ValueError(source)
        text = f'/* Generated from src/{source} by tool/sync_portal_ui.py */\n' + raw[8:-7].strip() + '\n'
        target = web / asset
        if target.is_file() and target.read_text(encoding='utf8') == text:
            continue
        if args.check:
            stale.append(asset)
        else:
            target.write_bytes(text.encode('utf8'))
            print('Updated', asset)
    if stale:
        raise SystemExit('Out of sync: ' + ', '.join(stale))


if __name__ == '__main__':
    main()
