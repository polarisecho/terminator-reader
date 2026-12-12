"""Compile production refresh routines with a delayed DMA model, without hardware.

Only GPIO, time, power and allocation are mocked. All generated files live in
the OS temporary directory; no firmware sources or SD contents are rewritten.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
LIB = ROOT / 'lib/FastEPD-1.5.2/src'


def function(source, name):
    match = re.search(r'^[^\n;{}]*\b' + re.escape(name) +
                      r'\s*\([^;{}]*\)\s*(?:const\s*)?\{', source, re.M)
    if not match:
        raise ValueError(name)
    depth = 1
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/|[{}]', source[match.end():]):
        if token[0] == '{':
            depth += 1
        elif token[0] == '}':
            depth -= 1
        if not depth:
            return source[match.start():match.end() + token.end()]
    raise ValueError('Unclosed function: ' + name)


core = (LIB / 'FastEPD.inl').read_text(encoding='utf-8')
wrapper = (LIB / 'FastEPD.cpp').read_text(encoding='utf-8')
graphics = (LIB / 'bb_ep_gfx.inl').read_text(encoding='utf-8')
names = '''bbepDMAStride bbepWaitDMA bbepUpdateError bbepWriteRow bbepMonoRow
bbepGrayRow bbepSetPanelSize bbepSetCustomMatrix bbepSetDefinedPanel bbepFixRect
bbepBuildRowMask bbepClear bbepSmoothUpdate bbepClipVisible bbepVisibleRow
bbepMarkVisibleKnown bbepClearVisible bbepRememberVisible bbepFullUpdate
bbepPartialRegionRow bbepScanPartialRows bbepPartialUpdateRegion
bbepPartialUpdate bbepBackupPlane bbepBegin1bppOverlay'''.split()
bodies = [function(core, name) for name in names]
tables = core[core.index('const uint8_t u8GrayMatrix[]'):core.index('// Forward references')]
prelude = '''
static uint16_t LUTW_16[256], LUTB_16[256], LUTBW_16[256];
static uint8_t *pGrayLower = nullptr, *pGrayUpper = nullptr;
volatile bool dma_is_done = true;
static uint8_t u8Cache[1024];
static gpio_num_t u8SPH;
static uint8_t bSlowSPH;
static int io_handle;
#define MAX_TX_SIZE 1024
#define malloc checked_malloc
#define free checked_free
#define BBEP_TRY_UPDATE(call) do { const int rc = (call); \\
  if (rc != BBEP_SUCCESS) return bbepUpdateError(pState, rc); } while (0)
'''
generated = tables + prelude
generated += '\n'.join(body[:body.index('{')] + ';' for body in bodies) + '\n'
generated += '\n'.join(bodies)
generated += '\n' + function(wrapper, 'FASTEPD::prepareFastUpdate')
generated += '\n' + function(wrapper, 'FASTEPD::fullUpdate')
generated += '\n' + function(wrapper, 'FASTEPD::partialUpdate')
generated += '\n' + '\n'.join(function(wrapper, 'FASTEPD::' + name) for name in
    ('enableVisibleTracking', 'copyVisibleRegion', 'apply1bppContrastMask'))
generated += '\n'.join(function(graphics, name) for name in
    ('bbepSetPixelFast2Clr', 'bbepSetPixelFast2Clr_90', 'bbepSetPixelFast2Clr_180',
     'bbepSetPixelFast2Clr_270', 'bbepRectangle'))
generated += '\n'.join(function(wrapper, 'FASTEPD::' + name) for name in
    ('drawRect', 'fillRect', 'seed1bppPreviousBlackRect',
     'seed1bppPreviousFrameMask', 'seed1bppPreviousBlackFrameMask',
     'seed1bppPreviousWhiteFrameMask'))
generated += '\n#undef malloc\n#undef free\n#undef BBEP_TRY_UPDATE\n'
reader = (ROOT / 'src/app_reader_txt.cpp').read_text(encoding='utf-8')
reader_app = (ROOT / 'src/app_reader.cpp').read_text(encoding='utf-8')
shelf = (ROOT / 'src/app_bookshelf.cpp').read_text(encoding='utf-8')
focus = '\n'.join(function(shelf, name) for name in
    ('screen_w', 'col_gap', 'card_x', 'card_y', 'tab_strip_right', 'tab_width', 'tab_left',
     'draw_focus', 'focus_frame_color', 'tab_strip_bottom', 'draw_tab_shift_line'))

with tempfile.TemporaryDirectory(prefix='epd-refresh-') as temp:
    temp = Path(temp)
    (temp / 'refresh_under_test.inc').write_text(generated, encoding='utf-8')
    (temp / 'reader_turn_under_test.inc').write_text(
        function(reader_app, 'app_refresh_reading_page') + '\n' + function(reader, 'turn_page'),
        encoding='utf-8')
    (temp / 'focus_under_test.inc').write_text(focus, encoding='utf-8')
    exe = temp / 'refresh.exe'
    subprocess.run(['g++', '-std=c++11', '-O2', '-Wall', '-Wextra',
                    '-I' + str(LIB), '-I' + str(temp), str(HERE / 'test.cpp'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
