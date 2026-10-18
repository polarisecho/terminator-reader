"""Exercise production reading-clock rebasing without hardware or SD writes."""
from pathlib import Path
import importlib.util
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('ui_extract', ROOT / 'tool/ui_simulator/run.py')
extract = importlib.util.module_from_spec(spec)
spec.loader.exec_module(extract)
source = (ROOT / 'src/reader_document.cpp').read_text(encoding='utf-8')
prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
bool g_backend=true, g_reading_active=true;
uint64_t g_open_reading_seconds=100, g_session_carried_seconds=0;
uint64_t g_session_started_rtc=1000, g_session_excluded_seconds=0;
uint64_t g_inactive_started_rtc=0, g_daily_checkpoint_rtc=1000, committed=0;
void commit_daily_until(uint64_t value) { committed=value; }
bool valid_daily_timestamp(uint64_t value) { return value != 0; }
'''
body = '\n'.join(extract.function(source, name) for name in (
    'session_reading_seconds', 'resume_reading_at', 'reader_document_clock_changed'))
tests = r'''
int main() {
    assert(session_reading_seconds(1060)==160);
    reader_document_clock_changed(1060,2000);
    assert(committed==1060 && g_daily_checkpoint_rtc==2000);
    assert(session_reading_seconds(2000)==160);
    assert(session_reading_seconds(2010)==170);
    reader_document_clock_changed(2010,900);
    assert(session_reading_seconds(900)==170);
    assert(session_reading_seconds(930)==200);
    g_reading_active=false; g_inactive_started_rtc=930;
    reader_document_clock_changed(1000,3000);
    assert(g_daily_checkpoint_rtc==0);
    assert(session_reading_seconds(3100)==200);
    resume_reading_at(3100);
    assert(session_reading_seconds(3110)==210);
    // Invalid initial RTC does not count the jump to a real date as reading.
    g_session_started_rtc=0; g_session_carried_seconds=0;
    reader_document_clock_changed(0,1700000000);
    assert(session_reading_seconds(1700000000)==100);
    assert(session_reading_seconds(1700000010)==110);
    puts("reading clock: forward/backward corrections, paused time, initial clock passed");
}
'''
with tempfile.TemporaryDirectory(prefix='reader-clock-') as directory:
    path = Path(directory)
    (path/'test.cpp').write_text(prefix+body+tests, encoding='utf-8')
    subprocess.run(['g++','-std=c++17',str(path/'test.cpp'),'-o',str(path/'test.exe')],check=True)
    subprocess.run([str(path/'test.exe')],check=True)
