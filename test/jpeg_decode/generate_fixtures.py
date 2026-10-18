"""Regenerate synthetic JPEG fixtures; requires Pillow only for generation."""
from pathlib import Path
from PIL import Image

folder = Path(__file__).with_name('fixtures')
folder.mkdir(exist_ok=True)
for width, height in [(53, 39), (321, 177)]:
    rgb = Image.new('RGB', (width, height))
    rgb.putdata([((x * 13 + y * 7) % 256, (x * 3 + y * 19) % 256,
                  (x * 23 + y * 5) % 256) for y in range(height) for x in range(width)])
    for label, sample, subsampling in [('444', rgb, 0), ('422', rgb, 1),
                                       ('420', rgb, 2), ('gray', rgb.convert('L'), 0)]:
        for progressive in (False, True):
            kind = 'progressive' if progressive else 'baseline'
            sample.save(folder / f'{kind}_{label}_{width}x{height}.jpg',
                        quality=83, subsampling=subsampling, progressive=progressive)
