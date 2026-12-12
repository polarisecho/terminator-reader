# 开机自定义封面 v1

2026-10-28：网页和 AUTH 接口已部署，业务表迁移已应用；阅读器固件编译通过，尚未烧录实机。

## 使用流程

1. 后端先应用 `terminator/migrations/0002_reader_boot_cover.sql`，再部署 AUTH 和晨昏线站点。迁移属于 READER_DB 对应的业务数据库，使用 reader_migrations，不是认证库的 drizzle 迁移。
2. 已绑定设备的固件标签为 ED115OC1 或 ED103TC2 时，网页可直接按型号确定尺寸，无需先同步；其他型号须先用阅读器「网络 → 同步开机封面」上报尺寸。实际设备上报后优先使用上报值。
3. 网页选择该设备，进入「系统配置」，刷新配置。设备默认显示固件标签，可改名；名称留空保存恢复固件名称。
4. 添加文字、线条、方框、圆，编辑像素属性或导入 JSON，点击「发布到当前设备」。
5. 阅读器再次执行「同步开机封面」，确认保存后正常重新开机查看。按键进入原主页。
6. 恢复默认：网页关闭「启用自定义开机封面」，发布后再同步。

本版开机不联网；同步为手动操作。定时唤醒路径不显示此封面。阅读保持竖屏。闹钟配置只是预留入口，无调度属性、图片或 R2。

## JSON

以下尺寸仅为示例，必须替换为目标设备的 width/height。内置竖屏尺寸来自 FastEPD.inl：ED115OC1 为 2070×2760，ED103TC2 为 1404×1872；兼容旧标签中数字 0 的写法，界面统一显示字母 O。

```json
{
  "schema_version": 1,
  "width": 825,
  "height": 1280,
  "enabled": true,
  "elements": [
    {"type":"text","x":50,"y":160,"text":"晨昏线","font_size":64,"font":"auto"},
    {"type":"line","x":20,"y":220,"x2":800,"y2":220,"stroke":1},
    {"type":"rect","x":50,"y":300,"width":300,"height":200,"stroke":4,"fill":false},
    {"type":"circle","x":400,"y":800,"radius":100,"stroke":3,"fill":false}
  ]
}
```

- 画布白色，元素黑色，按数组顺序绘制。最多 32 个元素、8 KiB UTF-8 JSON。
- 坐标、宽高、半径和字号都是整数像素。直线宽度固定 1px；方框/圆向内描边，最大 16px。
- 文字 y 是基线，字号是 em 像素（并非可见字形的精确高度）；单行最多 192 UTF-8 字节，字号 8–512。
- font：auto/chinese1/chinese2/english。阅读器 SD 卡 `/font` 使用 fzyx.otf、systb.otf、zilla-slab.light.ttf；网页使用替代字体预览，字形/字宽不保证一致。阅读器按实际字体检查缺字，越界部分裁切，失败保留原缓存并回传错误。
- 文字由现有矢量字库绘制，带白色字形背景；避免依赖文字与黑色图形重叠的透明合成效果。

## 存储与同步

D1 `reader_boot_covers` 保存设备尺寸、自定义名称、JSON、SHA-256 校验值、发布版本、已确认版本和错误。binding_id 从当前设备令牌的哈希派生，重新绑定不继承旧封面。服务端依据认证用户与设备归属检查权限，网页不能指定用户身份。

网页接口：GET `/api/cover?device_id=...`、POST `/api/cover/publish`、POST `/api/devices/rename`。发布携带 binding_id、expected_revision，冲突返回 409。

设备接口：POST `/api/reader/v1/cover/sync` 上报 width/height 并取配置；POST `/api/reader/v1/cover/ack` 回报 binding_id/revision/checksum，失败附带 error。尺寸改变时不下发旧尺寸文档。applied_revision 表示已保存到设备，不能证明已实际开机显示。

SD 卡 `/t2/config/boot-cover-0.bin`、`boot-cover-1.bin` 交替写入，包含长度/CRC32 和 JSON 信封；信封含文档哈希，不保存设备令牌。写完 flush/fsync 并回读，开机选择当前绑定下最高有效版本。新文件不完整可退回旧槽；没有可用封面则显示原默认画面。字体丢失、屏幕尺寸不匹配也回退默认。

## 本地验证

- 在后端工程运行 `node scripts/test-reader.mjs`，包含 35 项本地 D1 集成场景（其中 5 项封面场景）。
- AUTH `npm run build`；晨昏线 `npm run reader:build`（dry-run，不部署）。
- `python test/boot_cover/run_tests.py`：真实固件几何校验头文件，覆盖边界、整数溢出、方向、UTF-8、字号。
- `node test/boot_cover/browser.cjs`：本机 Edge + Playwright，真实网页静态文件、模拟 API，1280px/390px 编辑发布与改名检查。网页目录和 Playwright 路径见[本地配置](../README.md#可选的本地配置)。
- PlatformIO esp32s3-n16r8 编译成功。

仍需实机确认 SD 卡断电/损坏恢复、字体实际排版、Wi-Fi 同步和墨水屏刷新。本地接口、浏览器和编译成功不替代这些验证。

## 2026-10-28 上线记录

- 业务迁移 0002_reader_boot_cover.sql 已应用，前后确认 AUTH 无待应用迁移。
- 正式环境的入口跳转、静态资源和 API 匿名访问检查通过。
- 未使用真实账号发布测试封面；登录后编辑、设备下载与实际显示仍需实机联调。

## 2026-10-28 编辑器交互更新

- 新增文字按画布宽度居左/中/右；网页按替代字体字宽一次性计算 X，仅保存现有像素坐标，不增加固件对齐属性。改字/字号后可重新点击对齐。
- 复制当前元素（同位置副本）、指定像素全部下移（整体越界则拒绝）、预览鼠标/触摸拖动与选中框。直线拖动同时移动两个端点。
- 发布按钮显示进度，POST 后再 GET 回读，文档与版本一致才提示成功；按钮旁显示错误，失败不丢草稿。
- 线上只读检查时未发现 revision>0 的封面，因此不能证明此前实际点击已保存。真实 D1 发布/确认回归通过，浏览器模拟 API 验证失败提示、重试、回读、刷新及新交互。
- 35 项 D1 集成测试通过；1280px 鼠标与 390px 触摸测试通过。

## 2026-10-28 裁切与同步日志

- 网页支持负坐标和跨边界元素，预览裁切。拖动松手、数值完成编辑、整体移动或发布时，移除包围盒完全离开画布的元素并提示数量。拖动途中不删除，方便拉回。
- 坐标范围 ±16384，矩形宽高最大 8192，圆半径最大 4096；保持有限资源消耗。服务端接受这些坐标，阅读器只绘制屏幕内像素。文字由 FreeType 裁切，缺字/缺字体仍会报错。
- 需刷入新版固件以支持出界图形；旧固件会拒绝该封面并保留旧缓存。
- 网络 → 同步开机封面进入独立日志页，依次追加连接、下载、SD 保存/云端确认与最终结果；最多保留 8 条、连续重复信息去重。重新同步清空上次日志；其他网络任务不写入封面日志。
- 35 项接口测试、电脑/触摸编辑测试、真实裁切图元像素对比、日志顺序/容量/重试、设置返回导航与固件编译均通过。尚未烧录实机。
- 线上 AUTH：a4274688-e541-498b-9b12-46ba769815c1；站点：55360efc-48fc-45ff-ad12-00ff5ae64c9c。


同步日志阶段标题与结果分行：结果按当前字体中 `1/3 ` 的像素宽度缩进。校时成功以本次连接 SNTP 写入 RTC 的实际结果判断；失败显示项目内置的方框加交叉对角线缺字标记，通过 utf8font_draw_missing_buf 直接绘制，不依赖 X 或方框字符。失败时保留现有沿用 RTC 的流程，并明确提示。


## 2026-10-28 文字排版与复制行为修正

复制当前元素后，仅副本向屏幕下方移动 10 像素；独立「全部下移」入口已移除。

文字可选字段：rotation=0/90/180/270（绕 X/Y 基线原点顺时针旋转）、text_width=0..8192（0 自动）、align=left/center/right、vertical=true/false。旧文档默认不旋转、左对齐、横排、自动宽度。文字允许换行，仍最多 192 UTF-8 字节。

对齐作用于文本框内部，不修改 X/Y。横排逐行按实际字宽对齐；竖排每字正立自上而下，换行生成自右向左的新列，并将列组在文本框内部对齐。网页以替代字体计算预览；阅读器以 SD 矢量字体计算实际字宽。旋转仅一个按钮，逐次增加90度。部分出界继续裁切。

验证：35项D1集成测试含旋转竖排发布/回读；桌面与触摸网页验证四角度循环、固定X/Y的对齐、竖排换行、复制偏移与旧下移入口消失；固件布局及四角度像素映射测试、完整编译通过。实机需更新固件，尚未烧录。


## 2026-10-28 图层颜色

所有元素新增可选 color：black / white / invert / gray；gray 模式使用 gray 整数 0–15，0 黑、15 白。旧文档默认黑色。反色读取之前图层绘制结果，目标值为 15-原像素，不是反转整个外接框。文字空白区域透明，抗锯齿边缘按覆盖率与底图混合。

阅读器对黑/白/灰普通图形直接绘制，不申请覆盖率缓冲；文字和反色图层按可见外接框申请4位覆盖率缓冲，通常只栅格化一次再合成，避免重复处理字体和圆的对称点重复反色。缓冲在 PSRAM 申请并逐层释放，申请失败时退回最多64行的分块缓冲。网页使用隔离画布内的 difference 混合，选中框最后叠加，不参与反色。

验证包括0/90/180/270底图寻址、灰度混合、两次反色恢复、圆重叠落点、电脑及手机预览反色像素检查、35项发布接口回归和固件编译。需要刷入新固件，尚未实机验证。


## Gallery and alarm background (2026-10-30)

The private account gallery accepts JPG/PNG in the browser, converts to 16-level grayscale and stores immutable RG04 pixels plus a small PNG preview in R2. Metadata lives in `reader_gallery`. RG04 is magic `RG04`, little-endian uint32 width/height, then row-major packed nibbles (high nibble first). SHA-256 of the complete file is the asset ID. Browser uploads cap the longest edge at 4096. Source books and S2 are never involved.

JSON image layer: `{"type":"image","asset":"<64 hex SHA-256>","x":0,"y":0,"width":1404,"height":1872}`. Width and height encode scale; partial overflow clips. Images are inserted at the bottom by default. Only owned assets may be published; referenced images cannot be deleted.

Alarm designs use the same editor with `purpose: "alarm"`, independent revision/binding and `reader_alarm_covers`. All alarms on the selected device share this background. A design may contain no clock. Optional clock: `{"type":"time","x":100,"y":300,"font_size":200,"font":"auto","style":"digits"}`; `style: "chinese"` displays digit-for-digit Chinese HH:MM. The stored JSON has no fixed time. The reader fills it from local RTC when drawing. Existing rotation, alignment, vertical text and layer color apply to clock text.

The local portal also offers clock and weather layers in the boot and standby editors. Standby has a device-local layout with `purpose=standby`. Deep sleep draws the configured boot cover by default. Selecting the custom standby design enables its separate layout, with the boot cover as the fallback for missing or disabled designs. The weather layer uses the reader's cached forecast, and the clock shows the RTC time at drawing.

### 本机闹钟天气测试

在手机本地连接页打开「封面与闹钟 → 闹钟 → 新建 → 特殊模块 → 天气」，选择天气块和显示的小时数或天数。拖动预览中的天气块可移动位置。单击图层可编辑，长按右侧手柄可调整顺序，列表顶层最后绘制。完成后点「保存闹钟画面」。在「设备设置 → 天气地点」保存经纬度。新上传的图片默认开启 FS 抖动，可在图片图层内切换。在阅读器的「设置 → 高级」打开「整数5分钟触发闹钟」，可以用下一个整 5 分钟时刻测试生效版本的关机闹钟画面。

在阅读器上打开「本地连接」。同一 Wi-Fi 下可以保存和刷新天气，直连设备热点时也可以离线保存配置。设备使用自己保存的 WGS84 经纬度访问 Open-Meteo，地点和天气缓存都在本机保存。闹钟关机唤醒时用缓存，天气预报到期的时段留空。天气布局和闹钟时间分别保存，可在「闹钟 → 预览本机闹钟画面」查看布局。

下面用 PowerShell 保存示例。若本机已有闹钟布局，将三个天气元素合并到原有 `elements`，可以保留已有的时间块和背景。

```powershell
$reader = 'http://阅读器显示的IP'
$headers = @{ 'X-Reader-Portal' = '1' }
$layoutUrl = "$reader/portal/cover?purpose=alarm"
Invoke-RestMethod "$reader/portal/weather" -Method Post -Headers $headers -ContentType 'application/json' -Body '{"latitude":31.23,"longitude":121.47}'
$screen = Invoke-RestMethod "$reader/portal/state"
$layout = Invoke-RestMethod $layoutUrl
$document = $layout.local.document
if ($null -eq $document) {
    $document = @{
        schema_version = 1
        enabled = $true
        width = $screen.width
        height = $screen.height
        elements = @(@{type='time'; x=80; y=235; font_size=156; font='auto'; style='digits'})
    }
}
$document.elements = @($document.elements | Where-Object { $_.type -notlike 'weather_*' }) + @(
    @{type='weather_now';    x=80;  y=320;  width=540; height=290}
    @{type='weather_hourly'; x=80;  y=645;  width=1100; height=360}
    @{type='weather_daily';  x=160; y=1060; width=1040; height=400}
)
$document.enabled = $true
$body = @{revision=$layout.local.revision; document=$document} | ConvertTo-Json -Depth 12 -Compress
Invoke-RestMethod $layoutUrl -Method Post -Headers $headers -ContentType 'application/json' -Body $body
Invoke-RestMethod "$reader/portal/weather"
```

每块独立设置 `x`、`y`、`width`、`height`。当前天气最小 320×150，趋势最小 520×200，模块必须落在屏幕内。趋势的「总长度」对应 `width`，小时数和天数用 `forecast_count` 单独设置，默认分别为 8 小时和 5 天。空心圆的 `stroke` 是圈厚度，可从 1 像素设置到半径。若只预览，无需切换生效版本。让定时触发使用本机闹钟时，用现有 `POST /portal/alarm` 保存定时，再以 `{"section":"alarm","local":true}` 提交到 `POST /portal/source`。

`GET /portal/weather` 返回取数状态、已有气温、PM2.5 及其数据时间。用 `POST /portal/weather` 提交 `{"refresh":true}` 可请求再次刷新，提交 `{"enabled":false}` 可清除已选地点。所有 POST 使用示例中的请求头。

Alarm sync downloads the default design and referenced pictures, then acknowledges the background separately. Images are verified before activation and cached under `/t2/config/images`; cover slots and alarm slots are separate. Failed image download/verification leaves the previous usable design. Off-state alarm rendering refreshes once, then follows the existing immediate deep sleep path with the image retained on e-paper. Ordinary in-use reading still uses the existing noninterrupting footer notice.


## Original gallery images and local render options (2026-11-02)

New gallery uploads preserve the original JPEG/PNG bytes (up to 20 MiB,
16384 pixels per edge and 64 million pixels); only the separate web thumbnail
is resized. Asset IDs remain SHA-256 of the download bytes. Existing RG04
assets remain readable but cannot recover original color or dithering detail.
Re-upload the original to use the new image processing path.

Image elements optionally carry `floyd_steinberg`, `linear_gray`, and
`thin_line_enhancement` booleans (default false). The reader decodes and resizes
to the exact JSON rectangle. Thin-line enhancement runs at that size before
grayscale quantization and FS. Legacy RG04 assets can also use thin-line
enhancement, using their stored gray levels. Original bytes remain under
`/t2/config/images`.

Settings -> System -> Cover image settings offers boot/alarm image options.
Local edits use those same fields in a local JSON document, bound to the
cloud binding, revision and checksum. They never upload. Syncing the same
revision preserves them; syncing a new revision ignores them, even when the
new document checksum is unchanged. Restore phone configuration deletes the
local override. Cloud ACK/checksum still refer to the untouched cloud document.

`/temp/cover/boot.raster` caches the complete static boot-cover composition.
`alarm.raster` caches the prefix below the first dynamic time layer; time and
layers above it render in order to preserve overlapping/inverted content.
Raster keys include effective JSON fields, binding, firmware/panel tag and
rotation; headers include geometry and payload CRC. Corrupt/mismatched caches
are rebuilt, never used as configuration. Cache files can be deleted without
losing the JSON or original images. First render after a change rebuilds cache.
