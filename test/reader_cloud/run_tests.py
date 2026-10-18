"""Host tests of real storage/ack code and QR encoder against ReportLab.
Uses a disposable fixture directory; never accesses a real SD card or network.
Run with Python (ReportLab) and gcc/g++ available.
"""
from pathlib import Path
import subprocess
import tempfile
from reportlab.graphics.barcode import qrencoder

ROOT = Path(__file__).resolve().parents[2]
QR = ROOT / '.pio/libdeps/esp32s3-n16r8/QRCode/src'

with tempfile.TemporaryDirectory(prefix='reader-cloud-') as directory:
    work = Path(directory)
    (work / 'Arduino.h').write_text('''#pragma once
#include <cstdlib>
#include <cstdio>
inline void* ps_malloc(size_t n) { return malloc(n); }
struct SerialStub { template<class... T> void printf(T...) {} };
static SerialStub Serial;
''')
    storage = (ROOT / 'src/reader_storage.cpp').read_text(encoding='utf-8')
    # Both prefixes are eight bytes, preserving the production mkdir_p guard.
    storage = storage.replace('/sdcard/', 'fixture/')
    storage = storage.replace('mkdir(temp, 0755)', 'test_mkdir(temp)')
    cpp = '''#include <filesystem>
#include <cassert>
#include <cstdio>
#include <direct.h>
int test_mkdir(const char* p) { return _mkdir(p); }
void loading_ui_poll() {}
''' + storage + r'''
int main() {
    std::filesystem::create_directory("fixture");
    const char* id="0123456789abcdef";
    ReaderDailyRecord rows[16] = {};
    assert(reader_storage_daily_add(id, 20744, 299, "short", "short.epub"));
    assert(reader_storage_daily_load(rows, 16, 300) == 0);
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 1);
    auto snapshot=rows[0];
    // New reading during an in-flight upload must not be cleared by its ACK.
    assert(reader_storage_daily_add(id, 20744, 2, "short", "short.epub"));
    assert(reader_storage_daily_ack(7, "02AABBCCDDEE", snapshot));
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 1);
    assert(rows[0].reading_seconds == 301);
    assert(reader_storage_daily_load(rows, 16, 300) == 1);
    assert(reader_storage_daily_ack(7, "02AABBCCDDEE", rows[0]));
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 0);
    assert(reader_storage_daily_pending(8, "02AABBCCDDEE", rows, 16) == 1);
    assert(reader_storage_daily_pending(7, "112233445566", rows, 16) == 1);
    reader_storage_set_secondary(true);
    assert(!reader_storage_daily_add("fedcba9876543210", 20744, 900, "hidden", "hidden.epub"));
    assert(reader_storage_daily_load(rows, 16) == 1);
    reader_storage_set_secondary(false);
    for (unsigned day=20745; day<20765; ++day)
        assert(reader_storage_daily_add(id, day, 12, "short", "short.epub"));
    size_t n=reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16);
    assert(n == 16);
    for (size_t i=0;i<n;++i) assert(reader_storage_daily_ack(7, "02AABBCCDDEE", rows[i]));
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 4);
    for (size_t i=0;i<4;++i) assert(reader_storage_daily_ack(7, "02AABBCCDDEE", rows[i]));
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 0);
    // Full upload ignores receipts and display filters, and advances without
    // duplicates across batches even when directory order differs from key order.
    ReaderDailyRecord cursor = {};
    size_t full_count = 0;
    while ((n = reader_storage_daily_full(rows, 3, full_count ? &cursor : nullptr))) {
        for (size_t i=0; i<n; ++i) {
            if (full_count || i) assert(sync_record_order(&cursor, &rows[i]) < 0);
            cursor = rows[i];
            ++full_count;
        }
    }
    assert(full_count == 21);
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 0);
    // Multiple books with identical titles on the same day still page by ID.
    for (unsigned i=0; i<19; ++i) {
        char book[17]; snprintf(book,sizeof(book),"%016x",i);
        assert(reader_storage_daily_add(book,20766,7,"same title","b.epub"));
    }
    full_count=0;
    while ((n=reader_storage_daily_full(rows, 4, full_count ? &cursor : nullptr))) {
        for(size_t i=0;i<n;++i) {
            if(full_count) assert(sync_record_order(&cursor,&rows[i])<0);
            cursor=rows[i]; ++full_count;
            assert(reader_storage_daily_ack(7,"02AABBCCDDEE",rows[i]));
        }
    }
    assert(full_count==40);
    assert(reader_storage_daily_pending(7,"02AABBCCDDEE",rows,16)==0);
    // Corrupt local ACKs cause a safe resend, never silent loss.
    FILE* f=fopen("fixture/t2/data/reading-sync/02AABBCCDDEE/7/0123456789abcdef/20744.bin","wb");
    assert(f); fputs("broken",f); fclose(f);
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 1);
    // A power cut between renaming the old file and installing .new preserves .bak.
    std::filesystem::remove("fixture/t2/data/reading-days/20744/0123456789abcdef.bin.bak");
    std::filesystem::rename("fixture/t2/data/reading-days/20744/0123456789abcdef.bin",
                            "fixture/t2/data/reading-days/20744/0123456789abcdef.bin.bak");
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 1);
    assert(rows[0].reading_seconds == 301);
    // Unsafe book IDs may not create paths outside the fixed data root.
    assert(!reader_storage_daily_add("../../bad",20744,10,"bad","bad"));
    puts("storage: threshold, hidden exclusion, retry ACK, account isolation, >16 records passed");
}
'''
    (work / 'storage.cpp').write_text(cpp, encoding='utf-8')
    subprocess.run(['g++', '-std=c++17', '-I'+str(work), '-I'+str(ROOT/'src'),
                    str(work/'storage.cpp'), '-o', str(work/'storage.exe')], check=True)
    subprocess.run([str(work/'storage.exe')], cwd=work, check=True)

    (work/'qr.cpp').write_text(r'''
#include "reader_cloud_protocol.h"
#include "qrcode.h"
#include <cassert>
#include <cstdio>
#include <vector>
#include <string>
int main() {
    assert(reader_cloud_utf8_prefix("A\xe4\xb8\xad", 4)==4);
    assert(reader_cloud_utf8_prefix("A\xe4\xb8", 3)==1);
    assert(reader_cloud_utf8_prefix("\xf0\x9f\x98\x80", 4)==4);
    assert(reader_cloud_utf8_prefix("\xed\xa0\x80", 3)==0);
    for (int len : {17,18,134,135,154,155,383,520}) {
        std::string text(len, 'a');
        auto version=reader_cloud_qr_version(text.size());
        assert(version);
        std::vector<uint8_t> buf(qrcode_getBufferSize(version));
        QRCode qr;
        assert(qrcode_initText(&qr,buf.data(),version,ECC_LOW,text.c_str())==0);
        printf("%d %d %d %d\n",len,version,qr.mask,qr.size);
        for(int y=0;y<qr.size;++y) {
            for(int x=0;x<qr.size;++x) putchar(qrcode_getModule(&qr,x,y)?'1':'0');
            putchar('\n');
        }
    }
    assert(reader_cloud_qr_version(521)==0);
}
''')
    subprocess.run(['gcc','-std=c99','-I'+str(QR),'-c',str(QR/'qrcode.c'),'-o',str(work/'qr.o')],check=True)
    subprocess.run(['g++','-std=c++17','-I'+str(ROOT/'src'),'-I'+str(QR),
                    str(work/'qr.cpp'),str(work/'qr.o'),'-o',str(work/'qr.exe')],check=True)
    lines=iter(subprocess.check_output([str(work/'qr.exe')],text=True).splitlines())
    count=0
    for line in lines:
        length,version,mask,size=map(int,line.split())
        actual=[next(lines) for _ in range(size)]
        reference=qrencoder.QRCode(version, qrencoder.QRErrorCorrectLevel.L)
        reference.addData(qrencoder.QR8bitByte('a'*length))
        reference.makeImpl(False,mask)
        expected=[''.join('1' if bit else '0' for bit in row) for row in reference.modules]
        assert actual==expected, (length,version,mask)
        count+=1
    print(f'QR: {count} capacity-boundary matrices match independent ReportLab encoder')
