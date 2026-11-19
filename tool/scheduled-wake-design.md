# 定时息屏与定时信息页

2026-10-26。息屏已恢复；下面的定时启动部分仅为设计，尚未实现。

## 本次恢复的行为

原实现见提交 `38f5aec`：PCF8563 倒计时唤醒浅睡眠中的 ESP32，再刷新休眠页并进入深睡眠。因外部上拉未装，`TEST_ENABLE_DEEP_SLEEP=false`，时长固定为测试用 1 分钟。

现在在“阅读器设置 → 定时息屏”选择关闭、1、5、10、15、30、60 分钟，默认 10 分钟。按分钟值写入 Preferences 的 `reader/sleep_minutes`，上电时加载；旧固件没有此项时使用默认值。含义是最后一次操作之后的空闲时长，适用于阅读、书架、图库和普通设置页。

原来的短空闲浅睡眠保留；显示阅读页时继续累计阅读时间，到真正休眠时暂停并保存进度。网络传输、联网和调试页面继续沿用豁免。系统“自动省电”关闭时暂停这两个睡眠阶段，设置页明确显示暂停；只关闭“定时息屏”则保留浅睡眠。

深睡眠唤醒是重新启动，之后打开原书恢复已保存进度；本次没有实现直接回到原书。息屏画面显示的是进入休眠时的时间，不是持续走动的时钟。

RTC 计数器用分钟档承担长等待、秒档完成尾段；每次唤醒都按 `millis()` 的原始活动时刻检查，防止首个 RTC 时钟周期不完整导致提前息屏。按钮优先于同时发生的超时；寄存器校验失败、INT 未释放、显示失败、断电未完成时不进入深睡眠。已进入应用的页面在取消休眠后重绘。

## 设置选项的整理

本次把“下方显示 / 右下角”“下方显示 / 中间”“字体”“统计”改为“页脚右侧”“页脚中间”“阅读字号”“阅读统计”；息屏入口直接显示当前值。清理操作继续保留二次确认。

后续可以把设置归为：阅读显示（字号、页脚）、电源与唤醒（息屏、定时信息页）、数据（统计、同步、缓存）。清理缓存和清理截图适合收进“数据管理”，减少日常设置中的破坏性操作。文件夹/其他页目前只有“暂无设置”，可等有实际功能后再展示。此次没有重排整个设置树。

## 每天 07:00 显示天气和课表的方案

推荐做成“定时信息页”：到点醒来、更新一张信息页、断开网络后再次深睡眠，电子纸保留内容。ESP32 必须仍接着电源；如果物理断开主电源，仅靠软件不能开机，需要另有 RTC 控制电源开关的电路。

硬件触发链沿用 `PCF8563 INT → PCA9535 P1.6 → PCA9535 INT → ESP32 GPIO1 / EXT1`。倒计时用 TF/TIE，定时启动用 AF/AIE。PCF8563 的闹钟可匹配分钟、小时、日期、星期；每天 07:00 只匹配时分即可。两类中断共用输出，必须分别读取和清除，不能互相覆盖。此次倒计时读写已保留 AF/AIE，但没有设置任何新闹钟。依据：[NXP PCF8563 数据手册第 8.3、8.6、8.8 节](https://www.nxp.com/docs/en/data-sheet/PCF8563.pdf)。

启动流程建议：

1. 在当前 `t2_sys_init()` 初始化 I2C 后、画启动 Logo 前，读取 ESP32 唤醒原因和 RTC 标志，保存启动意图，再清中断并读 PCA 两个端口。RTC INT 和 GPIO1 电平均应释放，避免连续重启。
2. 按键正常启动进入阅读器；闹钟启动直接进入信息页流程。设备若已在阅读，也要识别闹钟，但默认延后到用户离开阅读页，避免 07:00 突然盖住正文。
3. 从 SD 读取当天课表及最近天气缓存，连接已保存的 Wi-Fi，用有限时间获取天气和校时。断网仍显示当日离线课表；天气必须标记缓存日期/更新时间，过期则显示“天气未更新”。
4. 生成一张包含日期、星期、天气、今日课程与地点的信息页，刷新一次。保存当日任务执行状态，断开网络，确认电源关闭及中断释放后再次进入深睡眠。这里需要“保留信息页直接休眠”的独立入口，不能调用会覆盖为休眠文字的现有路径。
5. 启用次日任务。设置执行日期与任务标识防止反复复位造成重刷；下一次闹钟保持有效。失败时有限重试，不能反复联网整晚耗电。按键随时退出自动流程。

如果要求 **07:00 时画面已经准备好**，建议 06:59 唤醒获取数据，07:00 刷新；如果 07:00 才开始唤醒，联网与刷屏会带来延迟。RTC 闹钟粒度是分钟。

课表建议先用手机本地配置页导入 JSON/CSV，保存到 SD；字段包含学期起始日、星期、节次/起止时间、课程、教室、单双周/适用周次和指定日期的调课例外。日期使用实际日历与时区，不能沿用阅读统计的凌晨 5 点分日规则。配置保留上次有效版本，坏文件不覆盖。

天气建议复用现有 Worker 架构做一个小接口，由服务端保存天气服务密钥并缓存结果，设备获取精简 JSON。只增加所需的位置配置，不依赖新账号流程。实施前再确定城市/位置及天气供应商。

设置先保留四项：启用、目标显示时间、重复日期、显示内容（天气/课表）。星期组合在软件中调度下一次有效日期；课程单双周和节假日例外在课表中处理。定时信息页设置应放在系统的“电源与唤醒”，因为它也适用于不用阅读功能的场景。

需要补的工程模块：RTC alarm API 与启动原因分流、定时任务配置和执行状态、天气缓存、离线课表解析、信息页渲染、保留画面的深睡眠入口。当前项目已有 Wi-Fi、网络校时、SD、字体渲染和云端通信基础，可复用；尚无课表/天气信息页。

## 验证边界

主机回归覆盖倒计时寄存器、早到/无关中断、按键与超时竞争、读取失败、开关和偏好加载、阅读时间暂停时机、取消休眠、显示回调及断电等待。UI 模拟器检查 OC1/TC2 尺寸及 60/80 字号。它们不证明真实硬件的 INT 电平、深睡眠电流和屏幕电源时序。

烧录后先用 1 分钟验证：翻页重置倒计时；到点后只休眠一次；任意键唤醒并能重新打开原书；联网时不息屏；关闭定时息屏仍可浅睡眠；关闭自动省电后不休眠。分别测 RTC INT/PCA INT 的释放、电池端休眠电流、屏幕断电收尾。定时启动实施时还需测跨日、断网、掉电、RTC 无效、重启去重和 DST/时区策略。

RTC 首周期误差依据：[NXP RTC 用户手册第 17 节](https://www.nxp.com/docs/en/user-guide/UM10301.pdf)。


## Shared-interrupt wake diagnostics (2026-10-26)

Verified against the supplied schematic PDF and ASC netlist: PCA P1.0 drives Q1 (AO3401A) through R17. Low enables SD_VCC; high disables it. R19 pulls its gate to always-on VCC. SD_CD/P1.7 has R37 to VCC, independently of SD_VCC. TPS PWR_GOOD/P0.0, TPS nINT/P0.4, RTC INT/P1.6 and SD_CD share PCA /INT.

The old zeroed ioRegs mirror caused full-port writes to configure P1.0 as output-low implicitly. Panel initialization also discarded the mirror. Register modifications now read back the actual configuration/output latches, preserve unrelated bits, and explicitly initialize SD power. TPS controls preload low before enabling output, preventing an initialization pulse.

SD stays powered in this diagnostic version. Switching it off requires closing document/font streams, unmounting SD_MMC, preventing CLK/CMD/D0 back-powering and handling cancellation recovery. Simply driving P1.0 high with live files is unsafe.

Before deep sleep, RTC TE/TIE/TF are verified clear. After panel shutdown, inputs are observed for at least 300 ms, requiring 100 ms continuously stable and /INT released (1500 ms maximum). After the diagnostic SD write, stability is checked again. These are control-flow protections, not measurements of rail discharge.

SD root file sleep-debug.txt records PRE_SLEEP and BOOT, independent of USB availability. BOOT snapshots RTC and PCA before button/panel initialization and timer cancellation. Fields include reset/wake reasons, EXT1 mask, RTC status/timer control, PCA inputs, configurations and output latches. The file rolls over after 64 KiB. changed_P0 bits 0x01/0x10 identify PWR_GOOD/nINT changes; changed_P1 bits 0x40/0x80 identify RTC/SD_CD changes. Only a new device trace can establish which source caused the reported spontaneous reboot.
