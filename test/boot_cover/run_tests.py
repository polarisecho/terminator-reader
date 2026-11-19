from pathlib import Path
import subprocess
import tempfile
root = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory(prefix='boot-cover-') as folder:
    exe = Path(folder) / 'cover.exe'
    subprocess.run(['g++', '-std=c++11', '-Wall', '-Wextra', '-finput-charset=UTF-8',
                    '-fexec-charset=UTF-8', '-I'+str(root/'src'),
                    str(root/'test/boot_cover/test.cpp'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

with tempfile.TemporaryDirectory(prefix='boot-cover-text-') as folder:
    exe = Path(folder) / 'text.exe'
    subprocess.run(['g++', '-std=c++11', '-Wall', '-Wextra', '-I'+str(root/'src'),
                    str(root/'test/boot_cover/text.cpp'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
