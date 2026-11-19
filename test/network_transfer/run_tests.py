"""Exercise the actual firmware handlers and browser script without a device."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent


def function(text, name):
    match = re.search(r'^[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)\s*\{', text, re.M)
    assert match, name
    depth = 1
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/|[{}]', text[match.end():]):
        if token[0] == '{': depth += 1
        elif token[0] == '}': depth -= 1
        if not depth: return text[match.start():match.end() + token.end()]
    raise ValueError(name)


source = (ROOT / 'src/local_network.cpp').read_text(encoding='utf-8')
names = ('cleanup_current_upload', 'reset_upload_state', 'append_upload_report',
         'upload_fail', 'handle_upload_stream', 'parse_u64_text', 'hex_digit',
         'decode_upload_header', 'chunk_upload_error', 'chunk_upload_fail',
         'find_upload_receipt', 'expire_chunk_upload', 'send_chunk_json', 'send_chunk_upload_status',
         'acknowledge_chunk_upload', 'handle_raw_upload_chunk', 'send_chunk_upload_result', 'send_upload_result')
globals_text = source[source.index('enum UploadKind'):source.index('bool ensure_directory')]
with tempfile.TemporaryDirectory(prefix='reader-network-') as folder:
    temp = Path(folder)
    (temp / 'handlers.inc').write_text(globals_text + '\n' + '\n'.join(function(source, name) for name in names), encoding='utf-8')
    exe = temp / 'network.exe'
    subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', '-I' + str(temp), '-I' + str(ROOT / 'src'), '-I' + str(ROOT / 'lib/WebServer/src'),
                    str(HERE / 'test.cpp'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], cwd=temp, check=True, timeout=30)
    screenshot_exe = temp / 'screenshots.exe'
    subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', '-I' + str(ROOT / 'src'),
                    str(HERE / 'test_screenshots.cpp'), '-o', str(screenshot_exe)], check=True)
    subprocess.run([str(screenshot_exe)], cwd=temp, check=True, timeout=60)
    script = (ROOT / 'src/upload_client_script.h').read_text(encoding='utf-8').split('R"JS(', 1)[1].rsplit(')JS"', 1)[0]
    (temp / 'client.js').write_text(script, encoding='utf-8')
    subprocess.run(['node', str(HERE / 'test_client.js'), str(temp / 'client.js')], check=True, timeout=30)
    script = (ROOT / 'src/screenshot_client_script.h').read_text(encoding='utf-8').split('R"JS(', 1)[1].rsplit(')JS"', 1)[0]
    (temp / 'screenshot-client.js').write_text(script, encoding='utf-8')
    subprocess.run(['node', str(HERE / 'test_screenshot_client.js'), str(temp / 'screenshot-client.js')], check=True, timeout=30)
    # Compile the actual concatenation form too, to catch raw-literal regressions.
    (temp / 'literal.cpp').write_text('const char* script = "before"\n#include "upload_client_script.h"\n"after";\n', encoding='utf-8')
    subprocess.run(['g++', '-std=c++11', '-I' + str(ROOT / 'src'), '-c', str(temp / 'literal.cpp'), '-o', str(temp / 'literal.o')], check=True)
    (temp / 'literal.cpp').write_text('const char* script = "before"\n#include "screenshot_client_script.h"\n"after";\n', encoding='utf-8')
    subprocess.run(['g++', '-std=c++11', '-I' + str(ROOT / 'src'), '-c', str(temp / 'literal.cpp'), '-o', str(temp / 'literal.o')], check=True)
