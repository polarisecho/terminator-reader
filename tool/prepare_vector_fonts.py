"""Stage original outline fonts beside the reader's FDX/FNT files for SD copying."""
import argparse
from pathlib import Path
import shutil

TOOL = Path(__file__).resolve().parent
FONT_FILES = ('fzyx.otf', 'systb.otf', 'zilla-slab.light.ttf')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=TOOL / 'SD_MIN/font')
    args = parser.parse_args()
    for name in FONT_FILES:
        if not (TOOL / name).is_file():
            parser.error(f'Missing source font: {TOOL / name}')
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for name in FONT_FILES:
        source, destination = TOOL / name, args.output_dir / name
        if source.resolve() != destination.resolve():
            shutil.copy2(source, destination)
        print(f'{name}: {source.stat().st_size:,} bytes -> {destination}')
    print('Copy these original font files into /font on the SD card. No rasterization performed.')


if __name__ == '__main__':
    main()
