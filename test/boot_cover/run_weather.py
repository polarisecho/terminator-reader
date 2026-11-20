from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
pio = Path(os.environ.get('PLATFORMIO_CORE_DIR', Path.home() / '.platformio'))
json_dir = pio / 'packages/framework-espidf/components/json/cJSON'
with tempfile.TemporaryDirectory(prefix='boot-cover-weather-') as folder:
    exe = Path(folder) / 'weather.exe'
    subprocess.run(['g++', '-std=c++11', '-Wall', '-Wextra',
                    '-I' + str(root / 'src'), '-I' + str(json_dir),
                    str(root / 'test/boot_cover/weather.cpp'),
                    str(root / 'src/reader_weather_data.cpp'),
                    str(json_dir / 'cJSON.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
