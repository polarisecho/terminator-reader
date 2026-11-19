static std::string note(const std::string& text) {
    return std::string(1, '\x1d') + char(text.size() & 255) +
        char(text.size() >> 8) + text;
}
static std::string joined(const std::vector<std::string>& pages) {
    std::string result; for(auto& page:pages)result+=page; return result;
}
static void run(const std::string& input, const std::string& expected_body,
                const std::string& expected_notes, bool forward) {
    strcpy(g_txt_path,"tmp/note-line-test/book.txt");
    FILE* f=fopen(g_txt_path,"wb"); assert(f);
    fwrite(input.data(),1,input.size(),f); fclose(f);
    assert(build_page_index());
    g_txt_file=fopen(g_txt_path,"rb"); assert(g_txt_file);
    body_pages.assign(g_total_pages,"");note_pages.assign(g_total_pages,"");
    for(g_cur_page=0;g_cur_page<(int)g_total_pages;++g_cur_page)reader_txt_render();
    if(joined(body_pages)!=expected_body) {
        fprintf(stderr,"BODY expected=%s\nactual=%s\n",expected_body.c_str(),joined(body_pages).c_str());
        for(size_t i=0;i<body_pages.size();++i)fprintf(stderr,"PAGE %u skip=%u off=%u: %s\n",(unsigned)i,g_page_forward_ends[i],g_page_offsets[i]&~PAGE_FLAG_INDENT,body_pages[i].c_str());
    }
    assert(joined(body_pages)==expected_body);
    assert(joined(note_pages)==expected_notes);
    if(forward) {
        assert(body_pages[0].find("[5]TAIL[6]END")!=std::string::npos);
        assert(note_pages.size()>1 && !note_pages[1].empty());
    }
    if(forward) {
        const uint32_t label=(uint32_t)input.find("[5]");
        assert(reader_txt_page_for_offset(label)==0);
    }
    // Persist and reload the actual index, then reverse every page.
    assert(save_index());
    free(g_page_offsets);free(g_page_note_offsets);free(g_page_forward_ends);
    g_page_offsets=nullptr;g_page_note_offsets=nullptr;g_page_forward_ends=nullptr;
    assert(load_index());
    for(int page=0;page<(int)g_total_pages;++page)
        assert(reader_txt_page_for_position(g_page_offsets[page]&~PAGE_FLAG_INDENT,
                                            g_page_note_offsets[page])==page);
    // Random access and back/forward render exactly the same cached page.
    auto saved_body=body_pages;auto saved_notes=note_pages;
    for(g_cur_page=(int)g_total_pages-1;g_cur_page>=0;--g_cur_page) {
        body_pages[g_cur_page].clear(); note_pages[g_cur_page].clear();
        reader_txt_render();
        assert(body_pages[g_cur_page]==saved_body[g_cur_page]);
        assert(note_pages[g_cur_page]==saved_notes[g_cur_page]);
    }
    fclose(g_txt_file);g_txt_file=nullptr;
    free(g_page_offsets);free(g_page_note_offsets);free(g_page_forward_ends);
    g_page_offsets=nullptr;g_page_note_offsets=nullptr;g_page_forward_ends=nullptr;
}
int main(){
    assert(utf8font_init("tool/SD_MIN/font/default_font_80.fdx","tool/SD_MIN/font/default_font_80.fnt"));
    assert(utf8font_load_font(1,"tool/SD_MIN/font/default_font_100.fdx","tool/SD_MIN/font/default_font_100.fnt"));
    utf8font_set_display_rotation(0,2070,2760);
    std::string long_note;
    for(int i=0;i<90;++i)long_note+="long annotation words ";

    run("PREFIX"+note(long_note)+"[5]TAIL"+note("second annotation")+"[6]END\nAFTER",
        "PREFIX[5]TAIL[6]ENDAFTER",long_note+"second annotation",true);
    run("PREFIX"+note("short note")+"[5]TAIL", "PREFIX[5]TAIL","short note",false);
    run(note(long_note)+"[5]TAIL"+note("second annotation")+"[6]END\nAFTER",
        "[5]TAIL[6]ENDAFTER",long_note+"second annotation",true);
    // Both notes span pages, with the second note crossing the read buffer.
    run("PREFIX"+note(long_note+long_note)+"[5]TAIL"+note(long_note)+"[6]END\nAFTER",
        "PREFIX[5]TAIL[6]ENDAFTER",long_note+long_note+long_note,true);
    // The current line has room for body text but no annotation line.
    display.panel_height=800;
    run("ONE\nTWO\nPREFIX"+note(long_note)+"[5]TAIL"+note("second annotation")+"[6]END\nAFTER",
        "ONETWOPREFIX[5]TAIL[6]ENDAFTER",long_note+"second annotation",true);
    display.panel_height=2760;
    // Heading-sized body on the forwarded line must reserve its own height.
    const std::string styled="PREFIX"+note(long_note)+"[5]TAIL"+note("second annotation")+"[6]END\nAFTER";
    ReaderTextStyleSpan span={(uint32_t)styled.find("[5]"),(uint32_t)styled.find("\n"),1};
    g_style_spans=&span;g_style_span_count=1;
    run(styled,"PREFIX[5]TAIL[6]ENDAFTER",long_note+"second annotation",true);
    g_style_spans=nullptr;g_style_span_count=0;
    // A long tail wraps normally; only its first visual line is forwarded.
    std::string tail(180,'X');
    run("PREFIX"+note(long_note)+"[5]"+tail+"\nAFTER",
        "PREFIX[5]"+tail+"AFTER",long_note,false);
    printf("PASS: continued notes retain the complete reference line; multiple notes, exact text and reverse navigation\n");
}
