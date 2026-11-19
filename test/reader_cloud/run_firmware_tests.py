"""Compile real FastEPD enum/config headers, including build-flag overrides."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
cases = [
    ([], 'ED115OC1,TERMINATORv2.1/2.2'),
    (['-DREADER_PANEL_BOARD=BB_PANEL_TERMINATOR_2_0'], 'ED115OC1,TERMINATORv2'),
    (['-DREADER_PANEL_BOARD=BB_PANEL_TERMINATOR_2_0_8',
      '-DREADER_DISPLAY_PANEL=BBEP_DISPLAY_ED0970TC1'], 'ED0970TC1,TERMINATORv2'),
    (['-DREADER_PANEL_BOARD=BB_PANEL_EPDIY_V7',
      '-DREADER_DISPLAY_PANEL=BBEP_DISPLAY_ED103TC2'], 'ED103TC2,EPDIY_V7'),
]
with tempfile.TemporaryDirectory(prefix='reader-firmware-') as folder:
    exe = Path(folder) / 'firmware.exe'
    for flags, expected in cases:
        subprocess.run(['g++', '-std=c++11', '-Wall', '-Wextra',
                        '-I' + str(ROOT / 'src'),
                        '-I' + str(ROOT / 'lib/FastEPD-1.5.2/src'), *flags,
                        str(ROOT / 'test/reader_cloud/test_firmware.cpp'),
                        '-o', str(exe)], check=True)
        subprocess.run([str(exe), expected], check=True)
        print('PASS', expected)
