
static int failures=0, screens=0;
static void check(bool ok,const char* message){
    if(!ok){fprintf(stderr,"FAIL %s: %s\n",page_name.c_str(),message);++failures;}
}
int main(int argc,char** argv){
    assert(argc==3);
    const std::string fonts=argv[1], out=argv[2];
    trace_file=fopen((out+"/text-trace.tsv").c_str(),"wb");assert(trace_file);
    for(int font:{60,80}){
        const std::string base=fonts+"/default_font_"+std::to_string(font);
        assert(utf8font_init((base+".fdx").c_str(),(base+".fnt").c_str()));
        const std::string heading=fonts+"/default_font_"+std::to_string(font+20);
        assert(utf8font_load_font(UTF8FONT_HEADING,(heading+".fdx").c_str(),(heading+".fnt").c_str()));
        utf8font_set_mode_callback([](){return BB_MODE_4BPP;});
        utf8font_set_display_rotation(0,1404,1872);
        FASTEPD d(1404,1872);
        auto begin=[&](const std::string& name){page_name=std::to_string(font)+"-"+name;d.fillScreen(15);};
        auto save=[&](){d.save(out+"/"+page_name+".pgm");++screens;};
        const UiLayout ui=ui_layout(d.width(),d.height());
        const int x=ui.px(400), y=ui.px(50), right=d.width()-ui.px(40);
        {
            using namespace app_reader_menu;
            menu_reader_init(d,ui.px(120),y,right,100);
            g_page=menu_reader_total_pages()-1;host_shift=true;
            begin("file-browser-shift");render_list();draw_bar(g_page*g_per_page+1,g_page,0);save();
            host_shift=false;
            check(g_y+2*g_line_h+(g_per_page-1)*g_line_h+font<=d.height()-font-FOOTER_BOTTOM_MARGIN,"file list touches footer");
        }
        {
            using namespace app_launcher;
            begin("launcher");g_launcher_disp=&d;draw_launcher();save();
            const int last=launcher_item_y(d,APP_LAUNCHER_COUNT-1)+launcher_item_height(d);
            check(last<d.height()-font-2,"launcher touches footer");
        }
        {
            using namespace app_bookshelf;
            begin("bookshelf");g_disp=&d;configure_layout();
            BookEntry books[6]={};g_books=books;g_count=6;
            for(auto& book:books){strcpy(book.name,"很长的书名测试所有三列文字封面都必须在框内显示完整内容");book.epub=true;book.opened_at=1799900000;}
            draw_page_4bpp();g_selected=5;draw_focus(0);save();
            check(card_y(5)+kCoverH+kTitleH+kTimeH+kSelectionPad<d.height()-102,"last bookshelf card touches footer");
            for(int col=0;col<3;++col){
                d.fillScreen(15);draw_cover_name(books[col],card_x(col),card_y(col));
                int ink=0,escaped=0;
                for(int yy=0;yy<d.height();++yy)for(int xx=0;xx<d.width();++xx){
                    int p=d.currentBuffer()[yy*(d.width()/2)+xx/2];p=xx%2?p&15:p>>4;
                    if(p<15){++ink;if(xx<card_x(col)||xx>=card_x(col)+kCoverW||yy<card_y(col)||yy>=card_y(col)+kCoverH)++escaped;}
                }
                check(ink>100,"empty text cover");check(escaped==0,"text escaped cover frame");
            }
        }
        {
            using namespace app_gallery;
            g_disp=&d;configure_layout();GalleryEntry entries[32]={};g_entries=entries;g_count=32;
            strcpy(g_path,"/sdcard/img/很长的图库目录名称测试右侧项目数必须完整显示");
            for(auto& e:entries){strcpy(e.name,"一个很长的图片文件名称测试.jpg");e.size=98765432;}
            for(host_gallery_mode=0;host_gallery_mode<3;++host_gallery_mode){
                begin("gallery-"+std::to_string(host_gallery_mode));draw_header();
                check(kHeaderY+font<=kBackY,"gallery title touches return row");
                check(kBackY+kBackH<kGridY,"gallery return row touches cards");
                if(thumbnail_mode()){
                    for(int i=0;i<per_page();++i){draw_folder(entries[i],card_x(i),card_y(i));}
                    int bx,by,bw,bh;selection_bounds(per_page(),0,&bx,&by,&bw,&bh);
                    check(by+bh<d.height()-kFooterH,"last gallery selection touches footer");
                }else draw_text_page();
                draw_footer();draw_selection(1,0,0);save();
            }
        }
        {
            using namespace app_reader_txt_set;
            g_disp=&d;g_x=x;g_y=y;g_max_w=right;g_line_h=100;g_ui=ui;
            for(int view=0;view<4;++view){
                g_view=(TxtSetView)view;g_toc_first=9984;g_toc_select=9988;g_bookmark_select=5;
                begin("reader-menu-"+std::to_string(view));render_list();save();
                if(view==TXT_SET_VIEW_BOOKMARKS){
                    check(bookmark_x()+utf8font_measure_text("书签5：")+10+utf8font_measure_text("当前")<bookmark_value_left()-10,"bookmark label/current marker touches page number");
                    check(action_right()<=d.width(),"bookmark action outside screen");
                    check(action_x()+20+utf8font_measure_text("读取")<=action_right(),"bookmark action wraps or clips");
                }
                if(view==TXT_SET_VIEW_TOC){
                    check(toc_header_total_x()+toc_header_number_w()<toc_page_right(),"TOC count outside header");
                    check(toc_row_y(g_toc_first+toc_rows()-1)+font<d.height()-g_line_h-2,"TOC last row touches footer");
                }
            }
        }
        {
            using namespace app_settings;
            g_disp=&d;g_x=x;g_y=y;g_right=right;g_line_h=100;g_ui=ui;
            strcpy(g_cloud_status,"请用手机扫码，登录VP后确认绑定");strcpy(g_binding_qr,"https://auth.example.invalid/reader/bind?device_id=02AABBCCDDEE&c=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");strcpy(g_account_id,"02AABBCCDDEE");strcpy(g_account_time,"2026-10-18-23:59");strcpy(g_account_wifi,"已连接 My-WiFi");
            ReaderDailyRecord records[20]={};g_daily_records=records;g_daily_record_count=20;
            for(auto& r:records){r.day_number=20741;r.reading_seconds=86399;strcpy(r.title,"这是一个用于检查统计列表与右侧阅读时间是否重叠的很长的书名");strcpy(r.filename,"book-with-a-very-long-name-for-details.epub");}
            for(int view=VIEW_ROOT;view<VIEW_DEBUG_GRAYSCALE;++view){
                g_view=(View)view;g_page=0;g_parent_select=g_view==VIEW_UNBIND?1:0;
                if(g_view==VIEW_ACCOUNT)strcpy(g_account_status,"未登录（扫码绑定）");
                if(g_view==VIEW_UNBIND)strcpy(g_account_status,"已绑定：测试账号");
                begin("settings-"+std::to_string(view));render();draw_bar(g_view==VIEW_UNBIND?1:0,0);save();
                if(choice_panel())for(int i=0;i<item_count();++i){char label[160];const char* t=item_text(i,label,sizeof(label));check(utf8font_measure_text(t)<=g_right-panel_x(),t);}
            }
            g_daily_records=nullptr;g_daily_record_count=0;
        }
        {
            using namespace app_file_set;
            file_set_init(d,x,y,right,100);strcpy(g_path,"/test.epub");
            strcpy(g_name,"很长的书名用于检查封面标题和底部标题是否在边界以内.epub");
            g_metadata_loaded=true;strcpy(g_metadata.title,g_name);strcpy(g_metadata.creator,"作者名字");
            strcpy(g_metadata.description,"这是一段很长的图书简介。这是一段很长的图书简介。这是一段很长的图书简介。");
            begin("file-info");render_menu();render_thumbnail();render_info_panel();draw_bar(0,0);save();
            check(bar_x()+bar_w()<g_x,"file selector overlaps labels");
            check(thumbnail_frame_top()+thumbnail_frame_height()<item_y(0),"file cover touches menu");
            for(auto action:{ITEM_DELETE_ALL,ITEM_DELETE_SCREENSHOTS}){
                g_confirm_action=action;begin("file-confirm-"+std::to_string(action));render_confirm_panel();save();
                check(g_right-(bar_x()+110)-30>=utf8font_measure_text("清除本书截图？"),"confirmation prompt clipped");
            }
        }
        {
            using namespace app_image_set;
            g_disp=&d;g_x=x;g_y=y;g_right=right;g_line_h=100;configure_layout();strcpy(g_path,"src/app_image_set.cpp");
            for(int view=VIEW_MAIN;view<=VIEW_DELETE;++view){
                g_view=(View)view;g_parent_selected=7;begin("image-settings-"+std::to_string(view));draw_screen();draw_bar(0,0);save();
                check(row_y(count()-1)+font<d.height()-100,"image choices outside safe content area");
                for(int i=0;i<count();++i){char text[160];const char* t=label(i,text,sizeof(text));check(utf8font_measure_text(t)<=g_right-g_x,t);}
            }
        }
        {
            using namespace loading_ui;
            g_disp=&d;begin("loading");
            capture_update_path=out+"/"+page_name+".pgm";
            draw_long_page(LOADING_UI_BOOK_INDEX,"一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十.epub");
            capture_update_path.clear();++screens;
            begin("loading-sync");
            capture_update_path=out+"/"+page_name+".pgm";
            draw_long_page(LOADING_UI_READING_SYNC,"");
            capture_update_path.clear();++screens;
            begin("loading-contrast");
            for(int gray=0;gray<16;++gray)
                d.fillRect(gray*d.width()/16,0,(gray+1)*d.width()/16-gray*d.width()/16,d.height(),gray);
            capture_update_path=out+"/"+page_name+".pgm";
            draw_long_page(LOADING_UI_BOOK_INDEX,"深色刷白，浅色刷黑；三个圆圈和文字逐像素反色.epub");
            capture_update_path.clear();++screens;
            // draw_long_page clears its buffer after the panel update; a
            // standalone rectangle below checks the shared bounded renderer.
            begin("bounded-name");d.drawRect(120,800,1164,360,0);
            ui_draw_wrapped_text(reader_document_name(),165,860,1239,1120,100,d.currentBuffer(),d.width(),d.height());save();
        }
    }
    fclose(trace_file);
    printf("%d screens; %d failed layout assertions\n",screens,failures);
    return failures?1:0;
}
