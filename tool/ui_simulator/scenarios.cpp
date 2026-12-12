
static int failures=0, screens=0;
static void check(bool ok,const char* message){
    if(!ok){fprintf(stderr,"FAIL %s: %s\n",page_name.c_str(),message);++failures;}
}
int main(int argc,char** argv){
    assert(argc==6);
    assert(load_host_flash_fonts(argv[5]));
    const std::string fonts=argv[1], out=argv[2];
    const int width=std::stoi(argv[3]), height=std::stoi(argv[4]);
    trace_file=fopen((out+"/text-trace.tsv").c_str(),"wb");assert(trace_file);
    FILE* frames=fopen((out+"/frames.txt").c_str(),"wb");assert(frames);
    auto record_frame=[&](){fprintf(frames,"%s\n",page_name.c_str());++screens;};
    for(int font:{60,80}){
        const std::string base=fonts+"/default_font_"+std::to_string(font);
        assert(utf8font_init((base+".fdx").c_str(),(base+".fnt").c_str()));
        const std::string heading=fonts+"/default_font_"+std::to_string(font+20);
        assert(utf8font_load_font(UTF8FONT_HEADING,(heading+".fdx").c_str(),(heading+".fnt").c_str()));
        utf8font_set_mode_callback([](){return BB_MODE_4BPP;});
        utf8font_set_display_rotation(0,width,height);
        FASTEPD d(width,height);
        auto begin=[&](const std::string& name){page_name=std::to_string(font)+"-"+name;d.fillScreen(15);};
        auto save=[&](){d.save(out+"/"+page_name+".pgm");record_frame();};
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
            g_disp=&d;configure_layout();host_gallery_mode=1;
            std::vector<GalleryEntry> entries(max(32,per_page()));
            g_entries=entries.data();g_count=static_cast<int>(entries.size());
            strcpy(g_path,"/sdcard/img/很长的图库目录名称测试右侧项目数必须完整显示");
            for(auto& e:entries){strcpy(e.name,"一个很长的图片文件名称测试.jpg");e.size=98765432;}
            for(host_gallery_mode=0;host_gallery_mode<3;++host_gallery_mode){
                begin("gallery-"+std::to_string(host_gallery_mode));draw_header();
                check(kHeaderY+font<=kBackY,"gallery title touches return row");
                check(kBackY+kBackH<kGridY,"gallery return row touches cards");
                if(thumbnail_mode()){
                    for(int i=0;i<per_page();++i){draw_folder(entries[i],card_x(i),card_y(i));}
                    int bx,by,bw,bh;selection_bounds(per_page(),0,&bx,&by,&bw,&bh);
                    check(bx+bw<=d.width(),"rightmost gallery selection outside screen");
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
            g_portal_log.clear();
            g_portal_previous = {};
            g_portal_log.append("正在启动本地连接…");
            update_portal_log(local_network::preview_status);
            ReaderDailyRecord records[20]={};g_daily_records=records;g_daily_record_count=20;
            for(auto& r:records){r.day_number=20741;r.reading_seconds=86399;strcpy(r.title,"这是一个用于检查统计列表与右侧阅读时间是否重叠的很长的书名");strcpy(r.filename,"book-with-a-very-long-name-for-details.epub");}
            for(int view=VIEW_ROOT;view<=VIEW_STORAGE;++view){
                g_view=(View)view;g_page=0;g_parent_select=g_view==VIEW_UNBIND?1:0;
                if(g_view==VIEW_ACCOUNT)strcpy(g_account_status,"未登录（扫码绑定）");
                if(g_view==VIEW_UNBIND)strcpy(g_account_status,"已绑定：测试账号");
                begin("settings-"+std::to_string(view));render();draw_bar(g_view==VIEW_UNBIND?1:0,0);save();
                if(choice_panel())for(int i=0;i<item_count();++i){
                    char label[160];const char* t=item_text(i,label,sizeof(label));
                    const int left=g_view==VIEW_UNBIND ? panel_x() : g_x;
                    check(utf8font_measure_text(t)<=g_right-left,t);
                }
            }
            char battery[16];
            sysmode_format_footer_battery(battery, sizeof(battery), 4100);
            check(!strcmp(battery, "90%"), "Default footer battery displays a percent");
            g_footer_battery_voltage = true;
            sysmode_format_footer_battery(battery, sizeof(battery), 4100);
            check(!strcmp(battery, "4.10V"), "Footer battery displays voltage when selected");
            g_footer_battery_voltage = false;
            g_view=VIEW_NETWORK;g_page=0;g_direct_section=true;
            begin("transfer-menu");render();draw_bar(0,0);save();
            g_direct_section=false;
            g_view=VIEW_SYNC_ADVANCED;g_page=0;
            begin("sync-advanced");render();draw_bar(3,0);save();
            g_view=VIEW_NETWORK_TRANSFER;g_page=0;g_transfer_prefer_hotspot=false;
            const auto lan_status = local_network::preview_status;
            g_portal_log.clear();
            g_portal_previous = {};
            g_portal_log.append("正在启动本地连接…");
            local_network::preview_status.connected=false;
            local_network::preview_status.portal_ready=false;
            local_network::preview_status.transfer_starting=true;
            update_portal_log(local_network::preview_status);
            check(g_portal_log.count==2,"Startup log includes only reached steps");
            begin("transfer-starting");render();draw_bar(1,0);save();
            auto ink = [&](int x, int y) {
                const uint8_t pixel = d.currentBuffer()[(y*width+x)/2];
                return x%2 ? pixel&15 : pixel>>4;
            };
            check(ink(width/2,portal_divider_y())==15,"Divider hidden before QR is ready");

            local_network::preview_status.portal_ready=true;
            local_network::preview_status.transfer_starting=false;
            local_network::preview_status.hotspot_channel=11;
            update_portal_log(local_network::preview_status);
            check(g_portal_log.count==3 && !strcmp(g_portal_log.lines[2],"已改用设备热点"),"Hotspot fallback appended");
            begin("transfer-hotspot-ready");render();draw_bar(1,0);save();
            const int divider = portal_divider_y();
            const int inset=portal_divider_inset();
            check(ink(inset-1,divider)==15 && ink(inset,divider)==0 &&
                  ink(width-inset-1,divider)==0 && ink(width-inset,divider)==15 &&
                  ink(width/2,divider+2)==0,"Divider has equal screen margins and is at least three pixels thick");
            const size_t panel_offset = divider*width/2;
            const std::vector<uint8_t> qr_panel(d.currentBuffer()+panel_offset,d.currentBuffer()+portal_bottom()*width/2);
            local_network::preview_status.transfer=local_network::TransferStage::Interrupted;
            update_portal_log(local_network::preview_status);
            update_portal_log(local_network::preview_status);
            check(g_portal_log.count==4 && !strcmp(g_portal_log.lines[3],"传输中断，等待续传"),"Transfer step appended once");
            char transfer_label[160];
            check(!strcmp(item_text(1,transfer_label,sizeof(transfer_label)),"改用同一 Wi-Fi"), "Hotspot fallback action");
            begin("transfer-hotspot-interrupted");render();draw_bar(1,0);save();
            check(std::equal(qr_panel.begin(),qr_panel.end(),d.currentBuffer()+panel_offset),"QR panel stays fixed as log grows");
            local_network::preview_status.has_saved_wifi=false;
            check(!strcmp(item_text(1,transfer_label,sizeof(transfer_label)),"正在使用设备热点"), "Hotspot action without saved Wi-Fi");
            local_network::preview_status.has_saved_wifi=true;
            local_network::preview_status.transfer=local_network::TransferStage::Waiting;
            local_network::preview_status.attempt=local_network::ConnectionAttempt::Connecting;
            update_portal_log(local_network::preview_status);
            begin("wifi-connecting");render();draw_bar(1,0);save();
            local_network::preview_status.attempt=local_network::ConnectionAttempt::TimedOut;
            update_portal_log(local_network::preview_status);
            begin("wifi-timeout");render();draw_bar(1,0);save();
            auto fill_log = [](ReaderCoverLog& log, int rows) {
                const char* const titles[] = {
                    "山间", "海边", "雨季", "星夜", "归途", "长街", "春风",
                    "麦田", "落日", "晚钟", "潮汐", "晨雾", "云影", "远山",
                    "夏雨", "旅途", "冬雪", "故园", "秋水", "石桥", "深林"
                };
                const int title_count = sizeof(titles) / sizeof(titles[0]);
                log.clear();
                for (int i=0; i<rows; ++i) {
                    char text[48];
                    snprintf(text,sizeof(text),"正在处理《%s》", titles[i % title_count]);
                    log.append(text);
                }
            };
            const int qr_rows = (divider-portal_top())/g_line_h;
            fill_log(g_portal_log, qr_rows);
            g_select=1;
            begin("transfer-log-full");render();draw_bar(g_select,0);save();
            check(g_portal_log.count==unsigned(qr_rows),"QR log reaches the divider");
            g_portal_log.append("文件已保存");
            page_name=std::to_string(font)+"-transfer-log-next";
            refresh_wifi_area();save();
            check(g_portal_log.count==1 && !strcmp(g_portal_log.lines[0],"文件已保存"),"QR log clears a whole page");
            check(std::equal(qr_panel.begin(),qr_panel.end(),d.currentBuffer()+panel_offset),"QR stays fixed on log page reset");
            const size_t rows_below_first = (portal_top()+g_line_h)*width/2;
            check(std::all_of(d.currentBuffer()+rows_below_first,d.currentBuffer()+panel_offset,
                [](uint8_t pixels){return pixels==255;}),"Previous log pixels are cleared");
            check(ink(bar_x()+1,row_y(1)+1)==0,"Log refresh keeps the selection marker");
            local_network::preview_status=lan_status;

            g_view=VIEW_NETWORK_LOG;
            const int full_rows = (portal_bottom()-portal_top())/g_line_h;
            fill_log(host_cloud_log, full_rows);
            begin("network-log-full");render();draw_bar(0,0);save();
            check(host_cloud_log.count==unsigned(full_rows),"Log without QR reaches the footer");
            host_cloud_log.append("同步完成");
            begin("network-log-next");render();draw_bar(0,0);save();
            check(host_cloud_log.count==1 && !strcmp(host_cloud_log.lines[0],"同步完成"),"Log without QR clears a whole page");
            host_cloud_log.clear();
            for(int item=1;item<=3;++item){
                g_view=VIEW_STORAGE;g_page=0;g_reader_cleanup_confirm=item;
                begin("storage-confirm-"+std::to_string(item));render();draw_bar(item,0);save();
            }
            g_reader_cleanup_confirm=-1;
            for(bool enabled:{true,false}){
                host_auto_sleep=enabled;
                g_view=VIEW_SLEEP_TIMEOUT;g_page=0;
                begin(enabled?"sleep-timeout":"sleep-timeout-paused");render();draw_bar(4,0);save();
                check(row_y(item_count()-1)+font<d.height()-2*g_line_h,"sleep choices touch explanation");
                g_view=VIEW_TIMING;
                begin(enabled?"reader-sleep":"reader-sleep-paused");render();draw_bar(1,0);save();
            }
            host_auto_sleep=true;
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
                check(confirm_right()-(bar_x()+110)-30>=utf8font_measure_text("清除本书截图？"),"confirmation prompt clipped");
            }
        }
        {
            using namespace app_image_set;
            g_disp=&d;g_x=x;g_y=y;g_right=right;g_line_h=100;configure_layout();strcpy(g_path,"src/app_image_set.cpp");
            for(int view=VIEW_MAIN;view<=VIEW_DELETE;++view){
                g_view=(View)view;g_parent_selected=7;begin("image-settings-"+std::to_string(view));draw_screen();draw_bar(0,0);save();
                check(row_y(count()-1)+font<d.height()-100,"image choices outside safe content area");
                for(int i=0;i<count();++i){
                    char text[160];const char* t=label(i,text,sizeof(text));
                    const int width=panel() ? g_right-g_x-kPanelTextOffset : kMainTextRight;
                    check(utf8font_measure_text(t)<=width,t);
                }
            }
        }
        {
            using namespace loading_ui;
            g_disp=&d;begin("loading");
            capture_update_path=out+"/"+page_name+".pgm";
            draw_long_page(LOADING_UI_BOOK_INDEX,"一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十.epub");
            capture_update_path.clear();record_frame();
            begin("loading-sync");
            capture_update_path=out+"/"+page_name+".pgm";
            draw_long_page(LOADING_UI_READING_SYNC,"");
            capture_update_path.clear();record_frame();
            begin("loading-contrast");
            for(int gray=0;gray<16;++gray)
                d.fillRect(gray*d.width()/16,0,(gray+1)*d.width()/16-gray*d.width()/16,d.height(),gray);
            capture_update_path=out+"/"+page_name+".pgm";
            d.enableVisibleTracking(112);
            draw_long_page(LOADING_UI_BOOK_INDEX,"白边黑字在深浅底图上均可见.epub");
            d.enableVisibleTracking();
            capture_update_path.clear();record_frame();
            // draw_long_page clears its buffer after the panel update; a
            // standalone rectangle below checks the shared bounded renderer.
            begin("bounded-name");d.drawRect(ui.px(177),ui.px(1179),ui.px(1716),360,0);
            ui_draw_wrapped_text(reader_document_name(),ui.px(243),ui.px(1179)+60,
                d.width()-ui.px(243),ui.px(1179)+320,100,d.currentBuffer(),d.width(),d.height());save();
        }
    }
    fclose(trace_file);
    fclose(frames);
    printf("%d screens; %d failed layout assertions\n",screens,failures);
    return failures?1:0;
}
