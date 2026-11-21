"""Exercise production settings back paths and the radio-free Network entry."""
from pathlib import Path
import ast
import re
import subprocess
import tempfile
ROOT = Path(__file__).resolve().parents[2]
helper = (ROOT / 'tool/ui_simulator/run.py').read_text(encoding='utf-8')
node = next(n for n in ast.parse(helper).body if isinstance(n, ast.FunctionDef) and n.name == 'function')
namespace = {'re': re}
exec(ast.get_source_segment(helper, node), namespace)
extract_function = namespace['function']
s = (ROOT / 'src/app_settings.cpp').read_text(encoding='utf-8')
enum = s[s.index('enum View'):s.index('};', s.index('enum View'))+2]
functions = '\n'.join(extract_function(s, name) for name in
    ('choice_panel', 'network_log_parent', 'parent_view', 'parent_selection',
     'open_account_view', 'app_settings_back', 'app_network_transfer_open',
     'app_settings_log_refresh_active'))
with tempfile.TemporaryDirectory(prefix='settings-nav-') as folder:
    folder = Path(folder)
    (folder / 'views.inc').write_text(enum, encoding='utf-8')
    (folder / 'navigation.inc').write_text(functions, encoding='utf-8')
    exe = folder / 'navigation.exe'
    subprocess.run(['g++', '-std=c++17', '-I'+str(folder), '-I'+str(ROOT / 'src'),
                    str(Path(__file__).with_name('test.cpp')), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
