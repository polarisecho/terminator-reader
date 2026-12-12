# Terminator Reader

[简体中文](README.md) · **English**

Terminator Reader is ESP32-S3 firmware for the 晨昏线 e-paper reader. It reads EPUB and TXT books, displays JPEG and PNG images, and supports bookmarks, Wi-Fi transfers, custom covers and alarms.

**The device interface is currently available in Chinese only.** The reading engine lays out Chinese, English and other space-delimited alphabetic languages on the same page. It allows breaks between Chinese characters and keeps words together where possible. Character coverage depends on the fonts you supply.

**Supply your own TTF/OTF fonts.** Font licenses may restrict redistribution, so the repository and release packages omit these fonts.

[Font setup](#font-setup) · [Books and images](#books-and-images) · [Wi-Fi transfers](#wi-fi-transfers) · [Licenses and credits](#licenses-and-credits)

## Hardware and display driver

The firmware targets custom Terminator boards derived from [EPDiy V7](https://github.com/vroland/epdiy-hardware/tree/main/epdiy-v7). The default configuration uses board revision 2.2, 16 MiB flash and octal PSRAM. Check the [board revision](src/pcb_version.h), [panel selection](src/sysmode.h), pin assignments and power sequencing before porting to another EPDiy board.

| Display | PlatformIO environment |
| --- | --- |
| ED115OC1 | `esp32s3-n16r8` |
| ED103TC2 | `esp32s3-n16r8-ed103tc2` |

Thanks to Larry Bank for [FastEPD](https://github.com/bitbank2/FastEPD) and to the EPDiy community for the hardware design. Use the [driver in this repository](lib/FastEPD-1.5.2/src/) for Terminator builds. It includes extensive changes to board support, grayscale waveforms, partial refresh and display power management.

## Font setup

The reader uses two sets of assets. The microSD card holds bitmap fonts and outline fonts for glyph fallback. The `ui_assets` flash partition holds ASCII glyphs and launcher icons. Regenerate both sets when changing fonts.

### 1. Supply the source fonts

Install Python 3, PlatformIO and Inkscape. Choose standalone, static fonts you have permission to use. Copy them into `tool/` and rename the copies as shown below. The names indicate each font’s role. Use the scripts from the same revision as the firmware so the filenames on the card match what the device expects.

| File on your computer | Role |
| --- | --- |
| `tool/zh1.otf` | Primary Chinese font and baseline reference for mixed text |
| `tool/zh2.otf` | Chinese fallback with broad Han character coverage |
| `tool/eng1.ttf` | English and extended Latin characters |
| `tool/eng2.ttf` | Digits, additional letters and symbol fallback during conversion only |

### 2. Build and copy the card fonts

Run the following commands from the repository root using the same Python interpreter throughout.

```powershell
python -m pip install Pillow
python tool/utf8idxfontconverter.py --use-jobs
python tool/prepare_vector_fonts.py
```

Copy the entire `tool/SD_MIN/font/` folder to the root of the microSD card. If a `font/` folder already exists, back it up first and merge the generated files into it. Check that `/font/default_font_80.fdx` and `/font/default_font_80.fnt` sit directly inside `/font/`.

The default set contains 13 files. There are five matching `.fdx` index and `.fnt` bitmap pairs at 40, 60, 72, 80 and 100 pixels, plus the first three outline fonts listed above. Keep each pair from the same conversion run.

### 3. Build and flash the UI resources

The converter also writes `tmp/ascii-fonts/`. Render the launcher icons from SVG before packing them with the ASCII glyphs. Add Inkscape to your PATH or pass `--inkscape "path/to/inkscape"` to the icon script.

```powershell
python tool/build_launcher_icons.py
python tool/build_ui_assets.py
```

This produces `tmp/ui_assets.bin`. For a first installation, connect the board over USB and flash the firmware and partition table before uploading the assets. Replace `COMx` with the actual serial port. For ED103TC2, use `esp32s3-n16r8-ed103tc2` in both commands.

```powershell
pio run -e esp32s3-n16r8 -t upload --upload-port COMx
pio run -e esp32s3-n16r8 -t upload_ui_assets --upload-port COMx
```

If the partition table already matches and only the assets changed, run just the second upload command after rebuilding the image. See the detailed Chinese notes on [UI assets](docs/ui-assets.md) and [vector font fallback](docs/vector-fonts.md).

## Books and images

Use these paths relative to the card root. The firmware adds the `/sdcard` mount prefix internally.

| Path | Contents |
| --- | --- |
| `/Books/Inbox/` | EPUB and TXT books for the main bookshelf, including Wi-Fi uploads |
| `/Books/Shelf/` and `/Books/Finished/` | Books on the shelf and completed books |
| `/Books2/` | Second bookshelf with its own Inbox, Shelf and Finished folders |
| `/img/` | JPEG and PNG images, optionally organized in subfolders |
| `/Screenshots/` | Captured reading pages |
| `/font/` | Generated bitmap pairs and outline fonts |
| `/t2/data/` and `/t2/config/` | Reading records, bookmarks, covers and alarm backgrounds |
| `/temp/` | Generated pagination, EPUB and image caches |

Open **图库** (Gallery) to browse thumbnails and view `.jpg`, `.jpeg` and `.png` files in 16 shades of gray. **图片设置** (Image settings) offers rotation, original size or full screen, linear or nonlinear tone mapping and optional Floyd–Steinberg dithering. The reader also displays inline EPUB illustrations.

## Wi-Fi transfers

Open **传书与同步 → 本地连接** (Transfer and sync → Local connection). On the same Wi-Fi network, open the address shown on the reader. In hotspot mode, connect to `Terminator-V2` and open `http://192.168.4.1`. Keep the local connection screen open while transferring files.

The browser interface handles Wi-Fi settings, book uploads, covers, alarms and device settings. Local features work without a cloud account. For a compatible self-hosted service, copy [config.example.json](config.example.json) to `.local/config.json` and set `cloud.auth_origin` and `cloud.editor_url`. The build embeds these URLs. Set `TERMINATOR_LOCAL_CONFIG` to `-` for a build without private endpoints.

## Development

Build without flashing with `pio run -e esp32s3-n16r8`. The [PlatformIO configuration](platformio.ini) lists both targets. The [Chinese maintenance guide](README.md#模块位置) maps firmware modules to source files and lists host tests.

| Area | Entry points |
| --- | --- |
| Startup and settings | [main.cpp](src/main.cpp), [sysmode.cpp](src/sysmode.cpp), [app_settings.cpp](src/app_settings.cpp) |
| EPUB, TXT and pagination | [Document layer](src/reader_document.cpp), [EPUB](src/app_reader_epub.cpp), [Text layout](src/app_reader_txt.cpp) |
| Text rendering | [Bitmap fonts](src/utf8font.cpp), [Vector fallback](src/vectorfont.cpp), [Flash assets](src/ui_assets.cpp) |
| Pictures and local transfers | [Gallery](src/app_gallery.cpp), [Image rendering](src/img.cpp), [Local network](src/local_network.cpp) |
| Host checks | [Settings](test/settings_navigation/run_tests.py), [Wi-Fi](test/settings_navigation/run_wifi_tests.py), [EPUB](test/epub_flatten/run_tests.py), [Reader buffers](test/reader_buffers/run_tests.py) |

## Licenses and credits

Original Terminator Reader software is licensed under the [MIT License](LICENSE). Third-party components and derived code retain their respective licenses and notices.

| Project | Purpose and local changes | License |
| --- | --- | --- |
| [FastEPD](https://github.com/bitbank2/FastEPD) | Display driver, board support and refresh waveforms | [Apache-2.0](lib/FastEPD-1.5.2/LICENSE) · [Upstream font assets](lib/FastEPD-1.5.2/Fonts/LICENSE.txt) |
| [Arduino-ESP32](https://github.com/espressif/arduino-esp32) | Framework with a [modified WebServer](lib/WebServer/README.reader.md) for bounded HTTP body reads | WebServer uses [LGPL-2.1-or-later](lib/WebServer/COPYING.LESSER) |
| [JPEGDEC](https://github.com/bitbank2/JPEGDEC) | JPEG decoding with a [progressive grayscale fix](lib/JPEGDEC/LOCAL_PATCHES.md) | [Apache-2.0](lib/JPEGDEC/LICENSE) |
| [PNGdec](https://github.com/bitbank2/PNGdec) | PNG decoding with a larger row buffer limit | Apache-2.0 |
| [FreeType](https://freetype.org/) | [Reduced build](lib/FreeType/README.reader.md) for outline fonts | [FreeType License](lib/FreeType/upstream/docs/FTL.TXT) |
| [QRCode](https://github.com/ricmoo/QRCode) | Device pairing codes | MIT |
| [PCF8563 Library](https://github.com/lewisxhe/PCF8563_Library) | Real-time clock and timed wake-up | MIT |

[EPUB decompression](src/epub_zip.cpp) uses miniz in the ESP32-S3 ROM. For hardware design credits and terms, see [EPDiy Hardware](https://github.com/vroland/epdiy-hardware#licensing).
