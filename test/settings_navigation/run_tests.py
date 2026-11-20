"""Exercise production settings back paths and the radio-free Network entry."""
from pathlib import Path
import importlib.util
import subprocess
import tempfile
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('extract', ROOT / 'tool/ui_simulator/run.py')
extract = importlib.util.module_from_spec(spec)
spec.loader.exec_module(extract)
s = (ROOT / 'src/app_settings.cpp').read_text(encoding='utf-8')
enum = s[s.index('enum View'):s.index('};', s.index('enum View'))+2]
functions = '\n'.join(extract.function(s, name) for name in
    ('choice_panel', 'network_log_parent', 'parent_view', 'parent_selection',
     'open_account_view', 'app_settings_back', 'app_network_transfer_open'))
with tempfile.TemporaryDirectory(prefix='settings-nav-') as folder:
    folder = Path(folder)
    (folder / 'views.inc').write_text(enum, encoding='utf-8')
    (folder / 'navigation.inc').write_text(functions, encoding='utf-8')
    exe = folder / 'navigation.exe'
    subprocess.run(['g++', '-std=c++17', '-I'+str(folder), str(Path(__file__).with_name('test.cpp')), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
