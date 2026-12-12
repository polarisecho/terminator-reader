"""Execute production power policy and RTC register code with simulated wake events."""
from pathlib import Path
import ast
import re
import subprocess
import tempfile
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
helper = (ROOT / 'tool/ui_simulator/run.py').read_text(encoding='utf-8')
node = next(n for n in ast.parse(helper).body if isinstance(n, ast.FunctionDef) and n.name == 'function')
namespace = {'re': re}
exec(ast.get_source_segment(helper, node), namespace)
extract = SimpleNamespace(function=namespace['function'])

power = (ROOT / 'src/power.cpp').read_text(encoding='utf-8')
rtc = (ROOT / 'src/sysmode.cpp').read_text(encoding='utf-8')
body = '\n'.join(extract.function(rtc, name) for name in (
    'sysmode_rtc_interrupt_flags', 'sysmode_rtc_timer_cancel', 'sysmode_rtc_timer_stopped',
    'sysmode_rtc_timer_arm_seconds'))
body += '\n' + re.sub(r'^#include[^\n]*', '', power, flags=re.M)
with tempfile.TemporaryDirectory(prefix='sleep-timeout-') as temp:
    temp = Path(temp)
    (temp / 'production.inc').write_text(body, encoding='utf-8')
    screen = 'static bool g_sleep_screen_interrupted=false;\n'
    screen += '\n'.join(extract.function(rtc, name) for name in (
        'draw_centered_ascii', 'sleep_screen_update', 'power_down_sleep_screen', 'sysmode_show_deep_sleep_screen',
        'open_launcher', 'sysmode_handle_btn', 'sysmode_finish_boot'))
    (temp / 'screen.inc').write_text(screen, encoding='utf-8')
    for enabled in (1, 0):
        exe = temp / f'sleep-{enabled}.exe'
        subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-O2',
                        f'-DREADER_ENABLE_LIGHT_SLEEP={enabled}', '-I' + str(ROOT / 'src'),
                        '-I' + str(temp), str(HERE / 'test.cpp'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=20)
    exe = temp / 'screen.exe'
    subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-O2',
                    '-I' + str(temp), '-I' + str(ROOT / 'src'),
                    str(HERE / 'screen.cpp'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=20)
    pca = (ROOT / 'lib/FastEPD-1.5.2/src/FastEPD.inl').read_text(encoding='utf-8')
    generated = '\n'.join(extract.function(pca, name) for name in (
        'bbepPCA9535PinMode', 'bbepPCA9535DigitalWrite', 'EPDiyV7IOInit'))
    btn = (ROOT / 'src/btn.cpp').read_text(encoding='utf-8')
    generated += '\n' + extract.function(btn, 't2_btn_init')
    (temp / 'pca.inc').write_text(generated, encoding='utf-8')
    boards = ('TERMINATOR2_0', 'TERMINATOR2_1', 'TERMINATOR2_2', 'TERMINATOR2_3')
    for board, power_off in [(board, 0) for board in boards] + [('TERMINATOR2_2', 1)]:
        exe = temp / f'pca-{board}-{power_off}.exe'
        subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-O2',
                        f'-DPCB_VERSION={board}',
                        f'-DREADER_TEST_SD_POWER_OFF={power_off}',
                        '-I' + str(ROOT / 'src'), '-I' + str(temp),
                        str(HERE / 'pca.cpp'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=20)

    sd_lifecycle = '\n'.join(extract.function(rtc, name) for name in
                             ('sysmode_shutdown_sd_for_deep_sleep', 'sys_try_init_sd'))
    (temp / 'shutdown.inc').write_text(sd_lifecycle, encoding='utf-8')
    for board in boards:
        exe = temp / f'shutdown-{board}.exe'
        subprocess.run(['g++', '-std=c++17', f'-DPCB_VERSION={board}',
                        '-I' + str(ROOT / 'src'), '-I' + str(temp),
                        str(HERE / 'shutdown.cpp'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=20)

    alarm = "static uint16_t g_alarm_minutes=0xffff;\nstatic unsigned g_alarm_cover_id=0;\nstatic bool g_alarm_boot=false,g_alarm_checkpoint_boot=false,g_alarm_armed=false,g_alarm_poll_started=false;\nstatic uint32_t g_alarm_poll_at=0, g_alarm_notice_revision=0, g_alarm_notice_serial=0;\nstatic uint64_t g_alarm_notice_until=0;\n"
    alarm += '\n'.join(extract.function(rtc, name) for name in ('schedule_refresh_alarm', 'sysmode_alarm_pending', 'sysmode_alarm_boot', 'sysmode_alarm_format', 'sysmode_alarm_poll', 'sysmode_alarm_update_footer'))
    (temp / 'alarm.inc').write_text(alarm, encoding='utf-8')
    exe = temp / 'alarm.exe'
    subprocess.run(['g++', '-std=c++17', '-I'+str(ROOT/'src'), '-I'+str(temp), str(HERE/'alarm.cpp'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=20)
