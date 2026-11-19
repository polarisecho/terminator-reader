"""Run production TPS power routines against an event/timing model, without a panel."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
LIB = ROOT / 'lib/FastEPD-1.5.2/src'


def function(source, name):
    match = re.search(r'^[^\n;{}]*\b' + re.escape(name) +
                      r'\s*\([^;{}]*\)\s*\{', source, re.M)
    if not match:
        raise ValueError(name)
    depth = 1
    tokens = r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/|[{}]'
    for token in re.finditer(tokens, source[match.end():]):
        if token[0] == '{':
            depth += 1
        elif token[0] == '}':
            depth -= 1
        if not depth:
            return source[match.start():match.end() + token.end()]
    raise ValueError('Unclosed function: ' + name)


core = (LIB / 'FastEPD.inl').read_text(encoding='utf-8')
generated = core[core.index('#define TPS_REG_ENABLE'):core.index('bool EPDiyV7EinkPowerService(void *pBBEP)\n{')]
generated += '\n' + function(core, 'EPDiyV7EinkPowerService')
generated += '\n' + function(core, 'EPDiyV7EinkPower')
with tempfile.TemporaryDirectory(prefix='tps-power-') as temp:
    temp = Path(temp)
    (temp / 'power_under_test.inc').write_text(generated, encoding='utf-8')
    exe = temp / 'power.exe'
    subprocess.run(['g++', '-std=c++11', '-O2', '-Wall', '-Wextra',
                    '-I' + str(LIB), '-I' + str(temp), str(HERE / 'test.cpp'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
