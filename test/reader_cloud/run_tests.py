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
    storage = storage.replace('/sdcard/', 'fixture/').replace('"/sdcard"', '"fixture"')
    storage = storage.replace('mkdir(temp, 0755)', 'test_mkdir(temp)')
    cpp = '''#include <filesystem>
#include <cassert>
#include <cstdio>
#include <direct.h>
#include <io.h>
int fsync(int fd) { return _commit(fd); }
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
    FILE* f=fopen("fixture/t2/data/reading-sync/02AABBCCDDEE/7/0123456789abcdef/20744.bin.slot1","wb");
    assert(f); fputs("broken",f); fclose(f);
    f=fopen("fixture/t2/data/reading-sync/02AABBCCDDEE/7/0123456789abcdef/20744.bin.slot0","wb");
    assert(f); fputs("broken",f); fclose(f);
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 1);
    // A torn write in the active slot leaves the preceding valid day's record.
    f=fopen("fixture/t2/data/reading-days/20744/0123456789abcdef.bin.slot1","wb");
    assert(f); fputs("broken",f); fclose(f);
    assert(reader_storage_daily_pending(7, "02AABBCCDDEE", rows, 16) == 1);
    assert(rows[0].reading_seconds == 299);
    // Unsafe book IDs may not create paths outside the fixed data root.
    assert(!reader_storage_daily_add("../../bad",20744,10,"bad","bad"));

    char source[33],again[33];const char* seed="1234567890abcdef1234567890abcdef";
    assert(reader_storage_source_id(source,seed));
    assert(reader_storage_source_id(again,"fedcba0987654321fedcba0987654321"));assert(!strcmp(source,again));
    ReaderPersistentState state={};state.reading_seconds=777;state.position_offset=123;
    assert(reader_storage_state_save(id,state));
    const char* state_path = "fixture/t2/data/books/0123456789abcdef/state.bin";
    char inactive[576];
    slot_path(inactive, state_path, 1);
    assert(std::filesystem::create_directory(inactive));
    auto replacement=state;replacement.position_offset=999;
    assert(!reader_storage_state_save(id,replacement));
    assert(reader_storage_state_load(id,&replacement)&&replacement.position_offset==123);
    assert(std::filesystem::remove(inactive));
    const char* legacy_path = "fixture/t2/data/s2/books/0123456789abcdef/state.bin.bak";
    assert(ensure_parent(legacy_path));
    StateFile legacy={STATE_MAGIC,STORAGE_VERSION,sizeof(StateFile),state,0};
    legacy.checksum=checksum32(&legacy,offsetof(StateFile,checksum));
    f=fopen(legacy_path,"wb");assert(f);assert(fwrite(&legacy,sizeof(legacy),1,f)==1);fclose(f);
    reader_storage_set_secondary(true);
    assert(reader_storage_state_load(id,&replacement)&&replacement.position_offset==123);
    replacement.position_offset=456;
    assert(reader_storage_state_save(id,replacement));
    assert(reader_storage_state_load(id,&replacement)&&replacement.position_offset==456);
    assert(std::filesystem::exists(legacy_path));
    reader_storage_set_secondary(false);
    ReaderBookSnapshot book={};strcpy(book.book_id,id);strcpy(book.title,"EPUB metadata title");book.state=state;book.page_index=6;book.total_pages=30;
    assert(reader_storage_snapshot_save(book));ReaderBookSnapshot saved[2];assert(reader_storage_snapshots(saved,2,nullptr)==1&&saved[0].revision==1);
    reader_storage_set_secondary(true);assert(reader_storage_state_save("fedcba9876543210",state));
    strcpy(book.book_id,"fedcba9876543210");assert(!reader_storage_snapshot_save(book));
    assert(reader_storage_snapshots(saved,2,nullptr)==1&&!strcmp(saved[0].book_id,id));
    uint32_t offsets[5]={400,500,0xffffffff,0xffffffff,0xffffffff},flags[5]={};
    assert(reader_storage_apply_bookmarks(id,offsets,flags));assert(reader_storage_is_secondary());
    assert(reader_storage_apply_bookmarks("fedcba9876543210",offsets,flags));
    assert(!std::filesystem::exists("fixture/t2/data/books/fedcba9876543210"));
    reader_storage_set_secondary(false);assert(reader_storage_state_load(id,&state));
    assert(state.position_offset==123&&state.reading_seconds==777&&state.bookmark_offsets[0]==400);
    assert(!reader_storage_apply_bookmarks("../../escape",offsets,flags));
    std::filesystem::create_directories("fixture/font/nested");std::filesystem::create_directories("fixture/test/nested");
    std::filesystem::create_directories("fixture/Books/nested/font");

    std::filesystem::create_directories("fixture/Books/Shelf");std::filesystem::create_directories("fixture/Books/Inbox");std::filesystem::create_directories("fixture/Books/Finished");std::filesystem::create_directories("fixture/Books2/Shelf");
    const char* paths[]={"fixture/Books/Shelf/a.epub","fixture/Books/Inbox/b.epub","fixture/Books/Finished/c.txt","fixture/Books2/Shelf/d.epub"};
    char shelf_ids[4][17];
    for(int i=0;i<4;++i){FILE* file=fopen(paths[i],"wb");assert(file);fprintf(file,"different book %d",i);fclose(file);uint64_t numeric;assert(reader_storage_book_id(paths[i],&numeric,shelf_ids[i]));
        reader_storage_set_secondary(i==3);ReaderBookSnapshot sample={};strcpy(sample.book_id,shelf_ids[i]);sample.state.book_id=numeric;sample.state.reading_seconds=42;sample.page_index=3;
        assert(reader_storage_state_save(sample.book_id,sample.state));
        if(i<3){assert(reader_storage_daily_add(sample.book_id,20766,42,"book","book.epub"));assert(reader_storage_snapshot_save(sample));assert(reader_storage_book_touch(sample.book_id,123456));}
        else{assert(!reader_storage_snapshot_save(sample));assert(!reader_storage_daily_add(sample.book_id,20766,42,"S2","s2.epub"));}
    }
    reader_storage_set_secondary(false);assert(reader_storage_refresh_primary_shelf());
    assert(reader_storage_on_primary_shelf(shelf_ids[0]));for(int i=1;i<4;++i)assert(!reader_storage_on_primary_shelf(shelf_ids[i]));
    assert(reader_storage_daily_pending(9,"000000000000",rows,16,true)==1);
    ReaderBookSnapshot shelf_books[8];assert(reader_storage_snapshots(shelf_books,8,nullptr,9,true)==1);assert(!strcmp(shelf_books[0].title,"a.epub"));
    assert(reader_storage_book_ack(9,shelf_books[0],123999));assert(reader_storage_snapshots(shelf_books,8,nullptr,9,true)==0);
    ReaderBookReceipt receipt={};assert(reader_storage_book_receipt(9,shelf_ids[0],&receipt)&&receipt.page_index==3&&receipt.reading_seconds==42&&receipt.synced_at==123999);
    assert(reader_storage_book_updated(shelf_ids[0])==123456);
    assert(reader_storage_snapshot_save(shelf_books[0]));assert(reader_storage_snapshots(shelf_books,8,nullptr,9,true)==1);
    assert(reader_storage_refresh_primary_shelf(true));assert(reader_storage_daily_full(rows,16,nullptr,true)==3);
    assert(reader_storage_snapshots(shelf_books,8,nullptr,0,true)==3);assert(!reader_storage_on_primary_shelf(shelf_ids[3]));
    uint32_t version=7,loaded_version=0;assert(reader_storage_cloud_version(9,shelf_ids[1],&version,true));
    assert(reader_storage_cloud_version(9,shelf_ids[1],&loaded_version,false)&&loaded_version==7);
    assert(!reader_storage_cloud_version(10,shelf_ids[1],&loaded_version,false));
    ReaderBookSnapshot remote={};for(int i=0;i<3;++i)if(!strcmp(shelf_books[i].book_id,shelf_ids[1])) remote=shelf_books[i];
    assert(!strcmp(remote.book_id,shelf_ids[1]));
    remote.state.position_offset=900;remote.state.reading_seconds=100;remote.page_index=9;remote.state.bookmark_offsets[0]=800;
    assert(reader_storage_restore_snapshot(9,remote,124000));
    assert(reader_storage_state_load(shelf_ids[1],&state)&&state.position_offset==900&&state.reading_seconds==100&&state.bookmark_offsets[0]==800);
    assert(reader_storage_daily_full(rows,16,nullptr,true)==3);
    assert(reader_storage_snapshots(shelf_books,8,nullptr,9,true)==2);
    remote.state.reading_seconds=10;assert(reader_storage_restore_snapshot(9,remote,124001));
    assert(reader_storage_state_load(shelf_ids[1],&state)&&state.reading_seconds==100);
    assert(reader_storage_restore_snapshot(9,remote,124002,true));
    assert(reader_storage_state_load(shelf_ids[1],&state)&&state.reading_seconds==10);
    assert(reader_storage_snapshots(shelf_books,8,nullptr,9,true)==2);
    strcpy(remote.book_id,shelf_ids[3]);assert(!reader_storage_restore_snapshot(9,remote,124001));

    // Same hash on primary/S2 must never share regenerable caches.
    reader_storage_set_secondary(false);
    char primary_cache[128], secondary_cache[128];
    assert(reader_storage_cache_dir(id,primary_cache,sizeof(primary_cache)));
    ReaderPersistentState preserved={};preserved.reading_seconds=777;preserved.position_offset=123;
    assert(reader_storage_state_save(id,preserved));
    reader_storage_set_secondary(true);
    assert(reader_storage_cache_dir(id,secondary_cache,sizeof(secondary_cache)));
    assert(strcmp(primary_cache,secondary_cache)!=0);
    preserved.reading_seconds=888;assert(reader_storage_state_save(id,preserved));
    std::filesystem::create_directories(primary_cache);
    std::filesystem::create_directories(secondary_cache);
    assert(reader_storage_clear_caches(false));
    assert(!std::filesystem::exists(primary_cache));
    assert(std::filesystem::exists(secondary_cache));
    assert(reader_storage_state_load(id,&preserved)&&preserved.reading_seconds==888);
    reader_storage_set_secondary(false);
    assert(reader_storage_state_load(id,&preserved)&&preserved.reading_seconds==777&&preserved.position_offset==123);
    assert(reader_storage_clear_reading_data(false));
    assert(!reader_storage_state_load(id,&preserved));
    reader_storage_set_secondary(true);
    assert(reader_storage_state_load(id,&preserved)&&preserved.reading_seconds==888);
    assert(reader_storage_clear_all_caches());
    assert(!std::filesystem::exists(secondary_cache));
    assert(reader_storage_state_load(id,&preserved));
    std::filesystem::create_directories("fixture/Books2/Inbox");
    std::filesystem::create_directories("fixture/Books2/Finished");
    for (const char* path : {"fixture/Books2/Inbox/e.EPUB", "fixture/Books2/Finished/f.TXT",
                             "fixture/Books2/Shelf/keep.jpg"}) {
        FILE* file=fopen(path,"wb");assert(file);fclose(file);
    }
    std::filesystem::create_directories(primary_cache);
    std::filesystem::create_directories(secondary_cache);
    std::filesystem::create_directories("fixture/temp/temp/reader-s2/cached");
    std::filesystem::create_directories("fixture/temp/epub-inline/temp/reader-s2/cached");
    assert(reader_storage_clear_s2_contents());
    assert(reader_storage_clear_s2_contents());
    assert(!std::filesystem::exists(paths[3]));
    assert(!std::filesystem::exists("fixture/Books2/Inbox/e.EPUB"));
    assert(!std::filesystem::exists("fixture/Books2/Finished/f.TXT"));
    assert(std::filesystem::exists("fixture/Books2/Shelf/keep.jpg"));
    assert(std::filesystem::exists("fixture/Books2/Finished"));
    assert(!std::filesystem::exists(secondary_cache));
    assert(!std::filesystem::exists("fixture/temp/temp/reader-s2/cached"));
    assert(!std::filesystem::exists("fixture/temp/epub-inline/temp/reader-s2/cached"));
    assert(std::filesystem::exists(primary_cache) && std::filesystem::exists(paths[0]));
    assert(reader_storage_state_load(id,&preserved)&&preserved.reading_seconds==888);
    std::filesystem::create_directories("fixture/temp/gallery-small/generated");
    std::filesystem::create_directories("fixture/temp/cover/generated");
    assert(reader_storage_clear_generated_caches());
    assert(std::filesystem::is_empty("fixture/temp"));
    assert(std::filesystem::exists(paths[0]) && reader_storage_state_load(id,&preserved));
    puts("local maintenance: S2 shelves and caches only, preserved progress, idempotent cleanup and full generated cache cleanup passed");
    reader_storage_set_secondary(false);
    puts("isolated primary/S2 caches, persistent progress and selective record deletion passed");
    puts("account cloud versions, explicit download, no daily duplication and S2 rejection passed");
    std::filesystem::remove(paths[0]);assert(reader_storage_refresh_primary_shelf());assert(reader_storage_daily_pending(9,"000000000000",rows,16,true)==0);
    puts("scope and incremental backup: default Shelf, confirmed three shelves, S2 exclusion, removed books, revision receipts and timestamps passed");
    assert(reader_storage_refresh_primary_shelf(true));
    ReaderBookSnapshot targets[8];assert(reader_storage_download_targets(targets,8,nullptr)==2);
    assert(reader_storage_snapshots(shelf_books,8,nullptr,0,true)==0);
    targets[0].state.reading_seconds=31;targets[0].state.position_offset=55;
    assert(reader_storage_restore_snapshot(9,targets[0],124003,true));
    assert(reader_storage_state_load(targets[0].book_id,&state)&&state.reading_seconds==31&&state.position_offset==55);
    assert(reader_storage_snapshots(shelf_books,8,nullptr,9,true)==0);
    puts("full download: physical shelf targets without prior local records, exact restore and clean receipt passed");
    const char* unread_path = "fixture/Books/Inbox/unread.txt";
    FILE* unread = fopen(unread_path, "wb"); assert(unread);
    fputs("unread book without a reading snapshot", unread); fclose(unread);
    char unread_id[17]; uint64_t unread_numeric;
    assert(reader_storage_book_id(unread_path, &unread_numeric, unread_id));
    assert(reader_storage_refresh_primary_shelf(false, false, true));
    assert(!reader_storage_on_primary_shelf(unread_id));
    ReaderBookStatusUpdate statuses[4]; size_t status_cursor = 0, status_count = 0;
    assert(reader_storage_pending_book_statuses(9, statuses, 4, status_cursor, status_count));
    assert(status_count == 3);
    for (size_t i = 0; i < status_count; ++i) {
        assert(strcmp(statuses[i].book_id, shelf_ids[3]) && !statuses[i].status.changed_at);
    }
    assert(reader_storage_ack_book_status(9, statuses[0]));
    const ReaderBookStatusUpdate missed = statuses[1];
    const ReaderBookStatusUpdate other_missed = statuses[2];
    // A new sync starts at the beginning after a lost reply, using card receipts.
    status_cursor = 0;
    assert(reader_storage_pending_book_statuses(9, statuses, 1, status_cursor, status_count) && status_count == 1);
    assert(!strcmp(statuses[0].book_id, missed.book_id));
    assert(reader_storage_ack_book_status(9, statuses[0]));
    assert(reader_storage_pending_book_statuses(9, statuses, 1, status_cursor, status_count) && status_count == 1);
    assert(!strcmp(statuses[0].book_id, other_missed.book_id));
    assert(reader_storage_ack_book_status(9, statuses[0]));
    status_cursor = 0;
    assert(reader_storage_pending_book_statuses(9, statuses, 4, status_cursor, status_count) && !status_count);
    std::filesystem::rename(unread_path, "fixture/Books/Shelf/unread.txt");
    assert(reader_storage_note_book_move(unread_id, "fixture/Books/Shelf", 1795776000));
    std::filesystem::rename("fixture/Books/Shelf/unread.txt", "fixture/Books/Finished/unread.txt");
    assert(reader_storage_note_book_move(unread_id, "fixture/Books/Finished", 1795776123));
    reader_storage_invalidate_shelf_index();
    assert(reader_storage_pending_book_statuses(9, statuses, 4, status_cursor, status_count) && status_count == 1);
    assert(!strcmp(statuses[0].book_id, unread_id) && !strcmp(statuses[0].title, "unread"));
    assert(statuses[0].status.location == ReaderBookLocation::Finished);
    assert(statuses[0].status.revision == 3 && statuses[0].status.changed_at == 1795747323);
    assert(reader_storage_ack_book_status(9, statuses[0]));
    status_cursor = 0;
    assert(reader_storage_pending_book_statuses(9, statuses, 4, status_cursor, status_count) && !status_count);
    puts("book status: all primary folders, unread books, latest offline move and per-account receipts passed");
    const char* reading_path = "fixture/Books/Shelf/last-chapter.txt";
    FILE* reading = fopen(reading_path, "wb"); assert(reading);
    fputs("reading time that was interrupted before the move to Finished", reading); fclose(reading);
    ReaderBookSnapshot last_chapter = {};
    assert(reader_storage_book_id(reading_path, &last_chapter.state.book_id, last_chapter.book_id));
    last_chapter.state.reading_seconds = 60;
    assert(reader_storage_snapshot_save(last_chapter));
    assert(reader_storage_daily_add(last_chapter.book_id, 20767, 60, "last chapter", "last-chapter.txt"));
    ReaderBookSnapshot already_finished = {};
    assert(reader_storage_book_id(paths[2], &already_finished.state.book_id, already_finished.book_id));
    already_finished.state.reading_seconds = 42;
    assert(reader_storage_snapshot_save(already_finished));
    assert(reader_storage_daily_add(already_finished.book_id, 20767, 42, "finished earlier", "c.txt"));
    assert(reader_storage_refresh_primary_shelf(false, false, true));
    const uint32_t account = 79;
    size_t count = reader_storage_snapshots(shelf_books, 8, nullptr, account, true, true);
    assert(count == 2); // Includes the previously finished book without a receipt.
    for (size_t i = 0; i < count; ++i) assert(reader_storage_book_ack(account, shelf_books[i], 123999));
    count = reader_storage_daily_pending(account, "000000000000", rows, 16, true, true);
    assert(count == 2);
    for (size_t i = 0; i < count; ++i) assert(reader_storage_daily_ack(account, "000000000000", rows[i]));
    // Last close saved more reading time locally, but its upload was interrupted.
    last_chapter.state.reading_seconds = 105;
    assert(reader_storage_snapshot_save(last_chapter));
    assert(reader_storage_daily_add(last_chapter.book_id, 20767, 45, "last chapter", "last-chapter.txt"));
    std::filesystem::rename(reading_path, "fixture/Books/Finished/last-chapter.txt");
    reader_storage_invalidate_shelf_index();
    assert(reader_storage_refresh_primary_shelf(false, true, true));
    assert(reader_storage_snapshots(shelf_books, 8, nullptr, account, true) == 0);
    assert(reader_storage_snapshots(shelf_books, 8, nullptr, account, true, true) == 1);
    assert(!strcmp(shelf_books[0].title, "last-chapter.txt") && shelf_books[0].state.reading_seconds == 105);
    assert(reader_storage_daily_pending(account, "000000000000", rows, 16, true, true) == 1);
    assert(!strcmp(rows[0].book_id, last_chapter.book_id) && rows[0].reading_seconds == 105);
    assert(reader_storage_book_ack(account, shelf_books[0], 124000));
    assert(reader_storage_daily_ack(account, "000000000000", rows[0]));
    assert(reader_storage_snapshots(shelf_books, 8, nullptr, account, true, true) == 0);
    assert(reader_storage_daily_pending(account, "000000000000", rows, 16, true, true) == 0);
    puts("finished books: retry missing receipts after a move; upload latest time once");
    assert(reader_storage_reset_card());assert(std::filesystem::exists("fixture/font/nested")&&std::filesystem::exists("fixture/test/nested"));
    assert(!std::filesystem::exists("fixture/Books")&&!std::filesystem::exists("fixture/t2"));
    puts("portable storage: stable card identity, primary snapshots, S2 exclusion, account bookmarks preserve progress, guarded reset passed");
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
