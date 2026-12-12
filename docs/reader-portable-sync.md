# 主书架跨设备同步与联网闹钟（2026-10-28）

默认增量同步补传阅读器“书架”和“完成”（/Books/Shelf、Finished）中还未收到确认的时长、进度和书签。全量同步先弹出确认，再包含“待看、书架、完成”（/Books/Inbox、Shelf、Finished）当前存在的书籍。移出这三个目录的历史记录不会重新上传。S2 的书名、文件名、时间、进度、书签、内容均不上传、不恢复。记录读取主书架 data/books 与 reading-days，并按上述现有书籍哈希过滤，S2 数据在 data/s2。书籍文件不上传。

## 记录身份和升级

沿用 reader_storage_book_id 的 16 位十六进制内容指纹（文件长度和头/中/尾窗口），不使用文件名或显示标题识别书籍。EPUB 标题优先来自元数据。
卡上 t2/data/source.id 为随机 128 位来源 ID，备份副本 source.id.bak。换设备保留来源，损坏时拒绝同步而不静默创建新来源。复制整张卡会复制同一来源；独立使用的卡不应克隆记录目录后分别累计。
每日 v2 去重键：账号、来源、书籍哈希、阅读日，累计秒数取 MAX。主书架回执按账号随卡保存（新回执使用保留的 000000000000 命名空间），自动同步不重复发送未变化记录；手动全量仍可重传。
升级通过卡上旧回执目录迁移当前账号仍拥有的设备旧记录，旧秒数保留取 MAX。缺少回执或已解绑的旧设备记录不能可靠自动归属，不按标题猜测合并。已迁移设备的旧协议请求拒绝并提示升级，避免旧固件重新制造重复。
云端 source_records 中的 device_id 是该条来源记录首次接收设备；跨设备累计的每日记录不拆成各设备的阅读片段。账号汇总只计一次。

## 书籍备份与账号书签

每本主书架书保存 cloud.bin 快照：内容哈希、EPUB 标题、累计秒数、页码索引（从 0 起）、总页数、正文 offset/flags、5 个书签位置和参考页码、单来源递增 revision。旧 state.bin 在首次全量扫描时迁移，旧数据的页码暂为 -1；重新打开并退出后补齐标题和分页信息。
备份按账号、来源、书哈希保存。网页显示已备份的书签槽位。进度可通过显式下载应用；自动上传不改变本机阅读位置。
共享书签按账号、书哈希保存。新来源首次上传不会覆盖已有共享书签；已知来源只有书签内容实际改变并且 revision 更新时才更新共享书签，单纯阅读时间变化或重试不会覆盖。多个来源离线都改过书签时，以最后成功上传的整组 5 个书签为准。
上传完成后保存版本回执；书签和阅读位置只在用户选择下载后应用。S2 跳过这一路径。
同步开始时要求书籍关闭；下载返回时若书籍已打开则停止应用，退出后重试。书签的参考页码随上传设备分页变化，恢复使用 offset/flags。

每次上传也同步主书架三个目录的书籍状态。网站在书签旁显示「待看 / 未开始」「书架 / 阅读中」或「已完成」，包括从未打开的书。状态按账号、卡来源和书籍哈希存储，仅保留最新状态及其变更时间。在阅读器上移动书籍时记录移动时间，可离线保存后补传。首次发现的旧书、电脑移目录和时钟无效时，页面仅显示状态。下载阅读备份时使用卡上现有目录。

## 设置入口与闹钟

系统设置 → 格式化卡（保留系统基础） → 清除TF卡记录及账号：独立确认页说明书籍也删除。先成功联网撤销设备令牌，然后清理本地；解绑失败不删卡。未绑定时可直接清理。根目录 font、test（忽略大小写）完整保留，其他目录和文件递归删除。账号退出、闹钟配置清除，云端历史与共享书签不删除。部分删除失败显示错误，完成后提示重启。该入口只在用户按确认时运行，本次开发没有删除实际 TF 卡文件。

网站闹钟配置按设备绑定隔离，设置总开关与最多 8 个每日 HH:MM（北京时间），每个时间可单独关闭，带发布版本和已应用版本。阅读器网络 → 定时唤醒 → 同步网站闹钟，将配置保存到 NVS，并匹配当前设备令牌。旧绑定的闹钟不会被新绑定继承。离线通过 RTC 日历闹钟触发，使用已有默认时钟界面/阅读页脚提醒，无声音承诺。
已删除原来的每 5 分钟自动闹钟。未配置或关闭时清除 AF/AIE，保留独立睡眠计时器 TF/TIE；旧的周期闹钟标志不会触发默认时钟页。

## 验证

隔离 D1 测试覆盖换卡 MAX、旧回执迁移、不同卡累加、重名哈希、跨设备书签、旧快照/仅时长更新不覆盖书签、闹钟版本及确认。主机存储测试覆盖来源持久化、S2 排除、书签应用保留进度和保留目录清理。RTC 模拟验证默认不唤醒、指定时间、跨日、关闭和标志保留。手机/桌面浏览器验证保存、冲突保留草稿及回读。
PlatformIO 编译不代表已烧录或验证实际 RTC 唤醒、TF 卡、电纸屏效果。

## 网络入口和缓存

网络首页显示书架是否有待上传记录。阅读记录与同步集中在网络入口，提供增量、全量确认和本地/云端回执的页数、时长、更新时间对照。一键同步依次上传书架增量（含进度和书签）、同步闹钟、封面；错误保留在顺序日志中。云端对照是上次成功确认的快照，不表示另一设备的实时状态。

书籍快照按账号和哈希保存 revision 回执，未变化时不重复上传；本地更新时间单独保存，不改变旧 state.bin/cloud.bin 结构。闹钟相同版本不重写 NVS，封面缓存验证绑定、尺寸和校验后发送 known_revision，相同版本无需下载文档。

网站系统配置支持账号级默认主界面和默认设备，默认设备必须属于当前账号；各设备的闹钟与封面仍独立配置。

## 自动增量上传与显式下载

启用自动上传后，退出普通书籍会处理 /Books/Shelf 中所有待上传更新，S2 始终排除。自动上传优先复用浏览普通书架时已建立的索引。全量上传仍先确认三个分类的范围。一键同步的阅读步骤只上传。

每本书有独立、账号共享的云端版本。上传前与卡上本账号的上次确认版本比较；云端不同（包括首次遇到已有云端记录）弹出暂不处理、上传本地、下载云端三个选择。上传请求带预期版本，D1 事务内约束保证并发变化使整个书籍上传回滚，返回冲突后重新提示。用户确认后还会复查版本。

下载是单独入口，应用云端阅读位置与五个书签。时长取本地与云端较大值，不加进每日统计、不反复累加。下载保存本地确认回执；再次阅读产生新修改后才能作为增量上传。旧的自动书签下载和首次打开时静默应用云端缓存已停止。未打开过且没有本地阅读状态的书不在下载列表。

## 连接等待与诊断

云端 HTTPS 底层等待设置为 20 秒，Wi-Fi 连接/IP 等待 20 秒，NTP 校时为 15 秒。自动上传会继续处理待上传批次，直到处理完毕或遇到请求失败。保留 CA 证书、域名和有效期校验。失败日志记录 ESP 错误、TLS 错误、证书标志、socket errno 和耗时。

## 批量检查、统一确认与结果清单

手动增量、全量与下载先扫描本次范围内的书籍并显示书名，记下每本书的云端版本。有版本变化时汇总本次总数和变化数，只确认一次本次全部上传或全部下载。没有变化时按原操作继续。确认后仍逐项验证对应版本；发生新的并发修改会停止并提示重新批量检查，不逐本重复弹窗。

操作结束显示本次结果清单，每本书列出处理状态（已上传、已下载、无变化、云端无记录、未完成）、本地/云端参考页码和时长。云端数值是本次查询或成功确认的值。优先 EPUB 元数据标题，旧记录缺少标题时用当前书架文件名。清单暂存于内存，下次同步重建。


## Cache isolation and uploaded book totals

Primary caches use `/temp/reader` and `/temp/temp/reader`; S2 caches use `/temp/reader-s2` and `/temp/temp/reader-s2`. TXT indexes, EPUB extraction/indexes, cover thumbnails and failure markers use the selected namespace. Old shared S2 caches are not migrated.

Persistent time, position and bookmarks remain in `/t2/data/books` and `/t2/data/s2/books`. Clearing caches preserves these files. System storage controls separately clear primary/S2 caches or primary/S2 local reading data, with a second confirmation and a busy/open-book guard. Record deletion removes local daily history and sync receipts too, preserving books, cache, source identity and account configuration; cloud history is unchanged.

The website book-time panel reads `/api/book-times` from account-owned `reader_book_heads`, sorted by latest uploaded cumulative seconds. Device filtering selects books backed up by that device; a book hash appears only once. Month selection affects daily trends, not cumulative book totals.


## Sync policies (2026-11-03)

- Ordinary upload: compare all local records for books currently in primary
  Shelf, collect changed cloud versions, ask once, then transfer with guarded
  cloud versions. This is a distinct menu entry.
- Incremental / one-click / automatic book close: retry pending snapshots for
  all books in primary Shelf and Finished. Guard each upload with the last
  confirmed cloud version and save a receipt after the server confirms. Daily
  history uses independent receipts for the same folders.
- Full upload: primary Inbox/Shelf/Finished records overwrite the corresponding
  canonical cloud documents, including lower time/progress and shared bookmarks.
  It does not delete books outside the selected scope. No version comparison.
- Full download: enumerate physical primary Inbox/Shelf/Finished books, including
  books not yet opened locally. Fetch by content hash and replace local time,
  position and bookmarks exactly. Missing cloud records leave local data alone.
  Restored records receive an upload receipt; daily history is not imported.
- S2 remains excluded from every cloud path. The existing full-scope confirmation
  states the replacement behavior; it is not a per-book conflict prompt.

## Alarms and boot-cover sleep (2026-11-03)

Alarm entries use `weekdays` (bit 0 Monday through bit 6 Sunday), or `once_date`
(YYYY-MM-DD, Asia/Shanghai civil date). The server derives `once_day` for the
reader. Old time-only alarms default to all weekdays. Reader NVS `config3`
retains date/mask fields and reads prior `config2`/single-alarm configurations.
Expired one-time dates have no next occurrence. The PCF8563 calendar alarm now
programs day-of-month as well as time. Because it has no month comparator,
an early monthly match for a distant one-time alarm is silently re-armed and
returns to deep sleep without replacing the display. Hardware wake validation
remains required.

Settings → Sync → Startup and Standby controls the deep-sleep screen
source (`reader/sleep_cover`, defaults to the startup cover) and whether to skip
the startup screen (`reader/skip_boot_cover`, enabled by default). The local
portal can save a separate standby layout on the SD card. Deep sleep draws the
selected layout before verifying panel power-down. RTC alarm wakes retain
their alarm background and time rendering.
