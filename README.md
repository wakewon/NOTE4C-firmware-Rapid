# Youn Ink Four Color

把 4.2 英寸四色墨水屏放在桌上，可以随手看今天的安排、勾掉待办，或按住 BOOT 说出下一件事。日程簿、农历和已有清单都能离线查看。需要在手机上整理时，打开设备自带的管理网页即可。

<img src="docs/agenda-priority.png" width="480" alt="日程簿日视图。左侧显示日期、农历和节气，右侧从逾期的归还图书排到今日安排，下方预告两天后的读书会周年。">

## 第一次使用

| 想做什么 | 怎么操作 |
| --- | --- |
| 看清单、勾完成 | 上下键选中事项，短按 BOOT 勾选。再按一次可恢复未完成。 |
| 看这周或整月 | 双击 BOOT 进入「翻日期」，短按 BOOT 切换日、周、月，上下键翻页。 |
| 用手机添加事项 | 长按下键 →「网页管理」。手机连接同一 Wi-Fi，打开屏幕上的地址，输入本次 8 位编辑码。离开设备管理页后，本次授权结束。 |
| 连接自己的清单 | 网页「同步设置」里分别选择一个日历服务和一个待办服务。两类都可选「不同步」。[各服务配置指南](docs/agenda-sync.md) |
| 说出一条安排 | 在网页「语音服务」保存接口和密钥。回到日程簿，按住 BOOT 说“明天下午三点提醒我还书”，松手提交。[语音设置与示例](docs/deepseek-voice-memos.md) |

## 日程簿

左边的日期卡显示公历、农历、下一个节气和当天完成进度。右边先列逾期和今天的待办，再列今日日程及无日期事项。具体时刻靠右显示，空间有限时优先显示未完成项。右下角留给生日、节假日、纪念日和临时资讯。当天没有纪念日时，会预告距离下一次还有几天。

![同一组示例事项的三个视图。日视图按优先级排列，周视图按天汇总，月视图标出有安排的日期。](docs/planner-preview.png)

每个页面采用一致的按键规则，完整操作说明位于「桌面菜单 → 按键帮助」：

| 按键 | 所有页面 | 日程簿中 |
| --- | --- | --- |
| 短按上键或下键 | 选择上一项或下一项 | 在本日、本周或本月的日历事项和待办之间循环选择 |
| 短按 BOOT | 确认或打开 | 勾选或撤销待办、日程。离线操作先保存在设备，绑定的待办在下次联网时同步 |
| 双击 BOOT | 日程簿专用 | 切换到「翻日期」。上下键翻日、周或月，短按 BOOT 切换视图并记住选择 |
| 长按上键 | 返回上一级 | 回到今天，恢复选择待办 |
| 长按下键 | 打开桌面菜单 | 同左 |
| 按住 BOOT | 日程簿、相册或语音页可录音，松手提交 | 处理完成后回到日程簿 |
| 同时长按上下键 | 打开 Wi-Fi 配网 | 同左 |

进入「翻日期」后，顶栏的「日程簿」会切换为「翻日期」。再双击 BOOT，或停用 20 秒，就能在当前日期范围内继续选待办。日视图展开选中事项的标题；周、月视图用边框标出日期，并在底部显示当前事项。同一条跨天事项在一个视图里只选到一次。

长按下键打开「桌面菜单」。日程簿、相册、网页管理、设置、语音备忘和按键帮助排成单列。图标旁的「待机桌面」标出已保存的桌面，黑色边框标出当前选项。帮助页用上下键翻页，BOOT 返回菜单。

设置页顶部是横向分类标签，短按上下键选栏，短按 BOOT 进入下方选项。切换标签时，当前标签为黑底；进入选项后，标签变为下划线（全彩时为红色），黑框和箭头移到当前选项。快刷期间可以连续按上下键，再按 BOOT 确认。菜单按松键顺序执行，屏幕在短暂停顿后显示最终选项。重启和安装固件的最后一次确认仍须等提示显示。长按上键退回分类，再长按一次返回待机桌面。

![从左到右依次是桌面菜单、选中日程分类、进入分类后选中待办同步。下方选项获得焦点后，当前分类用红色下划线标记。](docs/device-views.png)

从四色画面进入桌面菜单或设置页时，设备检查面板上次实际画出的颜色。若还有红色、白色像素，或面板状态未知，控制器先用快刷画出目标的反相，再快刷成黄黑菜单。菜单内移动焦点沿用差分刷新，空闲约 30 秒后恢复四色。[黄黑快刷效果预览](docs/menu-fast.png)

在设置、模式切换或网页管理页操作后，若最后一次按键过了 1.5 秒，菜单画面仍在排队，指示灯短闪一次（120 毫秒）。连续移动光标共用一次提示，已送往面板的快刷和空闲补色无需提示。电池供电时通常表现为短亮，充满电常亮时表现为短灭，充电灯原本在闪烁时沿用当时的亮灭状态。

选择日程簿或相册作为桌面后，重启和唤醒都会记住。相册中上下键翻图，短按 BOOT 切换全屏。日程桌面深睡时，短按 BOOT 唤醒后显示清单，再按才会勾选；短按下键唤醒并向后选一项。长按下键唤醒打开菜单，按住 BOOT 唤醒开始录音。

在设备上打开「网页管理」，手机连接同一 Wi-Fi，在浏览器输入设备显示的地址和本次 8 位编辑码。没有可用 Wi-Fi 时，按屏幕提示连接临时热点。一次解锁即可使用待办编辑、日历编辑、同步设置、相册和语音配置。离开设备的管理页面会撤销授权，重新进入会生成新码。设备可保存 96 项任务，每个标题最多 120 个 UTF-8 字节。

设备按 10% 一档显示电量，以减少刷新。电量降到 10% 一档且未接充电器时，日程簿顶栏中间显示红色空电池，回到 20% 或接上充电器后消失；开启 Wi-Fi 但最近一次联网失败时，同一位置显示划掉的信号图标，下次连接成功后消失。桌面菜单、语音备忘、相册、网页管理和设置页的顶栏始终显示电量。

按需模式在开机校时、定时联网、手动同步、语音录入或打开网页管理时连接 Wi-Fi。按键唤醒不再自动连网。最后一项网络活动结束后，Wi-Fi 再保留 20 秒（语音备忘后保留 40 秒，便于连续录入多条）后自动断开，期间的新操作直接复用连接；定时联网唤醒完成后立即断开并休眠。网页管理打开期间（包括正在连网时）设备不会进入休眠，页面变化用快刷，稍后再恢复原色；电池供电时 10 分钟没有按键或网页访问会自动退出。按住 BOOT 开始录音的同时设备就开始连 Wi-Fi，松手时通常已经连上。打开「网页管理」时若尚未联网，页面先显示正在连接，连上后提供局域网地址，连不上则改用设备热点。语音结果和到期提醒的提示不再单独占用一次刷新：它们在接下来本就要做的彩色刷新中一并消失。

电池供电时，日程桌面空闲 45 秒且屏幕刷新结束后进入休眠。休眠前回到当前日期并保留所选视图；时钟有效时会安排下一次本地午夜更新。日程模式暂停相册轮播唤醒。「定时联网」控制自动联网校时的间隔。切换页面（包括进入设置）或翻页后，面板会先快刷，再恢复黑、白、红、黄原色。

在「设置 → 日程」中分别配置「待办提醒」和「日程提醒」。每类可选语音播报、响铃、仅屏显或关闭。只有指定时刻的未完成事项会提醒，区间在开始时提醒一次。选择关闭会同时停用该类事项的提醒唤醒、屏幕提示和声音。「提醒音量」可在低、中、高之间切换，切换时试听提示音。

「设置 → 网络 → Wi-Fi」提供「关」「按需连接」「保持开启」。按需模式以「定时联网」安排周期连接，默认每 30 分钟一次。待办、日历和语音缓存共用连接，到期检查或失败重试会等到设备联网。保持开启会在断线后重试，并保持设备唤醒，适合长期供电。手动休眠和低电量保护仍有效。升级时，原来的 Wi-Fi 开启映射为按需连接，原来关闭则继续关闭。

## 在手机上管理日历和待办

「待办编辑」可以添加事项、勾选完成和批量处理。先选操作，再勾选要处理的行，按钮会显示数量。普通待办和日程的变更先写进设备。网页提示已保存后即可继续添加或离开，设备会在联网时提交到所选服务。已进入清单的日程过了结束时刻仍可勾选，未完成时会排在今日清单的逾期区。Outlook 日历编辑会列出还在等待同步的变更。如果云端版本已经改变，页面会留下本机修改供核对。

![网页待办编辑的批量处理示例。左边选中两条待办，红色按钮显示标为完成（2），右边可继续添加事项。](docs/web-tasks.png)

### 选择同步服务

日历支持 Outlook 和 CalDAV，待办支持极趣云、CalDAV VTODO 和滴答清单。更换服务时，未完成待办和仍在进行或尚未开始的日程会合并。是否上传本机旧日程、已完成待办，以及是否自动清理云端原件，都可以分别设置。两类历史上传和云端自动清理默认关闭。滴答使用普通清单的项目 ID，暂不支持收集箱（`inbox`）。[账号配置、订阅与删除规则](docs/agenda-sync.md)

<img src="docs/web-sync.png" width="470" alt="同步设置页示例。日历选 Outlook，待办选极趣云，下面可展开自动同步频率、历史上传和已完成事项清理。">

Outlook 和 CalDAV 都可以逐个日历决定用途。例如把「工作安排」设为与待办服务同步，把「读书会」设为仅在本机勾选，把「生日」设为纪念日。CalDAV 可发现多个日历集合，并指定新日程的写入位置。

### 日程、待办和纪念日

以下以 Outlook 和极趣云的组合为例，并开启「将有起止时间的待办同时写入日历」。

| 输入示例 | 清单上的类型 | 同步位置 | 设备提醒 |
| --- | --- | --- | --- |
| 买牛奶 | 无日期待办 | 极趣云 | 无 |
| 明早九点提醒我缴费 | 单一时刻待办 | 极趣云 | 按待办设置 |
| 周五交报告 | 指定日期的全天待办 | Outlook 和极趣云 | 无 |
| 周五全天参展 | 全天日程 | Outlook 和极趣云 | 无 |
| 十点到十一点开会 | 区间日程 | Outlook 和极趣云 | 按日程设置 |
| 把十点到十一点整理资料列为待办 | 区间待办 | Outlook 和极趣云 | 按待办设置 |
| 节假日、生日或标记为纪念日的事件 | 右下角「纪念日与资讯」 | Outlook 展示订阅 | 无 |

表中由设备新建的关联事项用 Outlook 保存日期、标题和完整起止，用极趣云同步勾选状态。从 Outlook 订阅读取的事件可单独选择仅在本机勾选、同步到待办服务或作为纪念日展示。极趣云的日期和时刻字段记录开始时间，区间的结束时间写在说明中。在设备、网页或官方列表上完成或撤销，下一次同步后会反映到同一条事项。修改已关联事件的标题和时间，请用 Outlook 编辑器。全天待办刷新后仍保留在清单。

日视图依次显示逾期未完成待办、今日待办、今日日程、无日期待办和已完成事项。逾期行带有「逾期」标记。时刻靠右显示，只指定日期或没有日期的事项只显示标题。空间不足时先显示未完成事项，可用上下键查看后面的已完成记录。

网页的「事项类型」支持自动判断、待办、日程。语音尊重明确说出的类型，一次可以添加多项。只有日期时默认建立全天待办，有完整时间段时默认建立日程。“明天”按录音时的本地日期解释。时间有歧义时设备保留转写供核对。离线新增或勾选会暂存在设备上。按住 BOOT 说“把提交报销改回未完成”即可撤销指定事项的完成状态。转写后由设备匹配标题，重名或未点名时会提示核对。

Outlook 的「可勾选日程 · 本机记录完成状态」把勾选结果存在设备上。选择「可勾选日程 · 与所选待办服务同步」后，其他待办客户端也能看到完成与撤销。展示型订阅进入右下角的「纪念日与资讯」。已有全天待办可在网页选择「加入日历」。

### Outlook 日历同步

1. 在 Microsoft Entra 管理中心打开「应用注册 → 新注册」，填写你希望显示在微软授权页上的应用名称。受支持的账户类型须包含个人 Microsoft 账户。注册后，从「概述」复制「应用程序（客户端）ID」。已有符合条件的公共客户端应用也可复用。
2. 在应用的「身份验证」中启用「允许公共客户端流」。在「API 权限」中选择 Microsoft Graph 的委托权限，添加 `Calendars.ReadWrite` 和 `offline_access`，分别用于读写用户日历和保持设备登录。固件使用设备代码流，无需创建客户端密码。[微软设备代码流说明](https://learn.microsoft.com/en-us/entra/identity-platform/v2-oauth2-device-code) · [Graph 日历委托权限](https://learn.microsoft.com/en-us/graph/permissions-reference#calendarsreadwrite)
3. 将设备连到可上网的 Wi-Fi，手动进入「网页管理」，用屏幕编辑码解锁局域网管理页。在「同步设置」选择 Outlook 并保存，在「Outlook 账号」填入公共客户端应用 ID。
4. 点击「开始微软授权」，在网页给出的微软验证链接中输入本次登录码，核对应用名称和日历权限。返回管理页后会显示连接结果和订阅设置。过期后可在同一处重新申请。
5. 更换账号时，在「Outlook 账号」选择「解除绑定」，再按上述步骤登录。设备上的「日历同步」用于刷新已连接的服务。

设备将客户端 ID 和刷新令牌存入本机 NVS，将同步的日程写入设备文件系统。NVS 备份也可能包含 Wi-Fi 密码和刷新令牌。请将分区备份、令牌缓存、真实日历导出和含登录码或编辑码的调试记录保存在私有位置。分享问题报告时请使用示例日程并遮盖这些值。

### 绑定极趣云官方待办

1. 准备极趣云开放接口的 API Key 和该账号下目标列表的设备 ID（MAC 格式）。可复用 reminderSync 所用的列表。每次同步先向极趣云检查列表归属。
2. 打开设备的「网页管理」并输入编辑码，进入「同步设置」，选择极趣云。在「极趣云高级设置 · 绑定账号」填写设备 ID 和 API Key，凭据写入本机 NVS。
3. 保存绑定并联网。可在设备「设置 → 日程 → 待办同步」或网页「待办编辑」点「立即同步」。待办默认每 30 分钟检查一次，离线操作保存在本机，等待下次联网。解除绑定会清除旧密钥，清单内的事项留在本机。更换设备 ID 后，设备自动与目标清单合并未完成待办。

新增、改名、改期、完成、撤销和手动删除都会同步。手动删除云端待办会影响绑定此列表的其他客户端。自动清理默认只回收本机数据，两类云端删除权限可分别在网页开启。网页折叠完成满三天的事项，设备在完成日和事项最后一天都早于上月同日后回收缓存。对旧版本只有本地副本的已完成待办也使用这一规则。官方接口可修改已有提醒时刻，当前不能可靠清空已有时刻，网页会提示另建事项。关联事件在 Outlook 里从定时改为全天后，设备即按全天处理。如果官方客户端仍显示旧时刻，设备的同步状态会标明这一差异。

云端长标题在设备上缩略显示，改期或勾选时保留云端完整标题。设备分别记录标题、时间和完成状态的改动，离线改期可以和其他客户端的改名合并。

极趣云从创建时起就显示正式标题。其开放接口由服务器分配待办 ID，设备会在说明首行暂存创建回执，收到并保存云端 ID 后清除。断线后会先读取回执，防止重复创建。创建回执丢失时先让设备联网匹配，仍缺少回执时才需要到官方列表核对后决定是否重发。设备在勾选前也会读取云端完成状态。列表读取不完整或超出设备容量时保留最后成功的快照。

### 管理 Outlook 日历

日程统一在「日历编辑」创建或修改。在「同步设置 → Outlook 高级设置 · 订阅与同步范围」，选择要显示的日历以及滚动范围（7 天、14 天或 1–6 个月）。默认订阅全部日历、同步未来一个月。保存自选订阅后，新发现的日历由用户手动选择。语音和自动分流使用已订阅且可写的默认日历。普通全天活动进入可勾选清单。编辑器的全天活动结束日包含当天。

网页支持新建、修改和删除日程。修改重复日程时只处理选中的那一次。节假日订阅、只读日历和他人组织的会议供查看。修改时核对云端版本，保存后重新读取日历。定时日程随设备时区换算，全天活动保留来源日历日期。最多缓存 256 项，读取或保存失败会保留上一份完整快照。[Microsoft Graph 日历写入接口](https://learn.microsoft.com/graph/api/user-post-events?view=graph-rest-1.0)

通过 115200 波特率的 USB 串口也可配置。Outlook 使用 `calendar client <CLIENT_ID>`、`calendar sync` 和 `calendar status`。官方待办使用 `todo bind <DEVICE_ID> <API_KEY>`、`todo sync` 和 `todo status`。串口命令应在关闭会话录制的终端中输入。网页编辑码在设备手动进入网页管理时生成并显示。

农历与二十四节气取自香港天文台年度公历农历对照表。中国内地的法定放假及补班日期取自按国务院办公厅通知整理的 holiday-cn 年度 JSON。设备通过 HTTPS 分别获取今年和明年的数据，可独立于微软登录使用。在年度安排尚未发布或网络暂时不可用时保留上一份有效数据。固件随附 2026、2027 两年的公开年表，首次开机即可显示；其他年份首次下载前使用内置算法显示农历与节气。两年内置日期记录合计约 2.9 KiB。联网按月检查今年和明年的数据，保留这两年的缓存；每年两份轮换文件，两年合计约 6.6 KiB。订阅页分别显示两组数据的来源。[香港天文台对照表](https://www.hko.gov.hk/tc/gts/time/conversion.htm) · [holiday-cn 数据与公告来源](https://github.com/NateScarlet/holiday-cn) · [国务院办公厅 2026 年安排](https://www.gov.cn/zhengce/zhengceku/202511/content_7047091.htm)

### 右下角实时资讯

日视图收到临时消息后请求快刷，随后延迟恢复全彩。有当日纪念日时显示当天的事项，否则预告距离下一组纪念日还有几天。同日多项和有效资讯默认每 30 分钟轮换，只有一条时无需为轮播刷新。设备「资讯轮播」和网页「同步设置 → 纪念日与资讯」均可调整间隔。资讯到期后退出轮播。后台局域网推送和独立 API 凭据列为待开发功能。[网页管理与局域网访问](docs/LAN_PHOTO_PUSH_API.md)

## 手机网页与语音备忘

手机或电脑使用设备显示的 HTTP 地址。进入首页后选择「相册传图」上传或管理图片，选择「待办编辑」或「日历编辑」管理事项。局域网管理仅在设备手动打开该页面期间可用。[网页管理与局域网访问](docs/LAN_PHOTO_PUSH_API.md)

按住 BOOT，柔和的上行双音后看指示灯闪一下即可说话。松手或录满 30 秒时，灯再次闪烁，并播放下行双音。两段录音提示均为 120 毫秒，带平滑起落；到期响铃和音量试听采用同一音色的 340 毫秒短旋律。「待办提醒」设为仅屏显或关闭时，两次都只闪灯；充满电时常亮的灯会短暂熄灭。设备会自动提取 1–4 项，支持全天、单一时刻和跨天区间。转写成功后即清理原音。开启预合成后，未来 24 小时内的提醒语音优先缓存在本机；无缓存时使用本地提示音。语音转写、对话和预合成都可以填写服务商给出的完整 URL，包括自定义路径和查询参数。[语音接口配置指南](docs/deepseek-voice-memos.md)

![设备显示的语音备忘操作界面](docs/voice-memos.png)

使用云端功能时，设备通过 HTTPS 直接调用配置的服务。macOS 和 Windows 用户也可单独在电脑上试用仓库里的 Python WAV 转发程序。[跨平台中转说明](docs/voice-memo-options.md)

## 2BP 四色图像链路

![Youn Ink Four Color 2BP BWRY architecture](README-2bp-architecture.png)

在「网页管理 → 相册」选择图片，浏览器将其转换为 `2BP BWRY`（黑、白、红、黄）后通过 Wi-Fi 上传到设备。本仓库的 2BP 四色链路与 NOTE4 的 4BP 黑白灰阶相册独立维护：面板颜色、像素格式和刷新驱动均不同。

## 当前状态

- 设备提供相册、待办和语音配置网页。可在同一 Wi-Fi 下用屏幕编辑码配置语音密钥。
- 固件主界面使用 RawDraw 渲染，默认按四色屏设计，同时保留 1bpp 黑白屏兼容。
- 主题暂时只保留一个默认视觉方向：偏任天堂感的四色主题，强调红、黄、黑、白的语义使用。
- 图片传输支持 1bpp 黑白与 2bpp 四色 BWRY 两种格式。
- 根目录 `.gitignore` 已排除构建产物、日志、pid、数据库、本地配置和密钥文件。

## 固件

固件位于 `firmware/`，基于 ESP-IDF。默认面向 ZecTrix ESP32-S3 4.2 寸墨水屏，支持四色 BWRY 屏，也保留 1bpp 黑白屏配置。

### 编译

本机已验证的环境为 macOS（Apple Silicon）、ESP-IDF `v6.0`（即
`6.0.0`）和 Python `3.12`。工程的 `dependencies.lock` 同样锁定 IDF
`6.0.0`；不要直接改用 `v6.0.2`，其 SPI 私有接口与当前锁定的
`espressif/esp_cam_sensor 1.5.2` 不兼容。

首次安装环境：

```bash
brew install python@3.12 cmake ninja ccache dfu-util

mkdir -p ~/Developer/esp/v6.0
git clone --branch v6.0 --depth 1 --recursive \
  https://github.com/espressif/esp-idf.git \
  ~/Developer/esp/v6.0/esp-idf

export PATH=/opt/homebrew/opt/python@3.12/libexec/bin:$PATH
export IDF_TOOLS_PATH=~/Developer/esp/v6.0/.espressif
cd ~/Developer/esp/v6.0/esp-idf
./install.sh esp32s3
```

每个新终端先激活环境，再编译。**推荐用这一条**，它会自动找到 IDF checkout、旁边的
`.espressif` 工具目录、以及按已安装 venv 名字反推出的正确 Python 版本——不用记
硬编码路径，换机器、换 Python 版本、重装工具链都不用改：

```bash
eval "$(python3 firmware/scripts/espimage.py)"

cd firmware
idf.py build
```

`eval` 是必须的：这条命令打印的是要在当前 shell 里执行的 `export`/`source` 语句，
`eval` 才会真的把它们跑在当前 shell（而不是子进程）里，`idf.py` 之后才能一直留在
PATH 上，可以用于 `idf.py menuconfig` / `monitor` / `size` 等任意手动命令。IDF/工具
目录不在默认位置时可加 `--idf-path` / `--idf-tools-path`。

<details>
<summary>手动激活（不推荐，路径写死、Python 版本不匹配就会失败）</summary>

```bash
export PATH=/opt/homebrew/opt/python@3.12/libexec/bin:$PATH
export IDF_TOOLS_PATH=~/Developer/esp/v6.0/.espressif
source ~/Developer/esp/v6.0/esp-idf/export.sh

cd firmware
idf.py build
```

上面两个 `export` 都是必需的，缺任何一个 `export.sh` 都会「成功」但不把 `idf.py` 放进 PATH：

- 缺 `IDF_TOOLS_PATH` → 回退去找 `~/.espressif`，那里什么都没有
- 缺 `PATH=python@3.12` → venv 目录名按当前 `python3` 版本拼（`idf6.0_py3.12_env`），
  用 3.14 就会去找一个从没创建过的 `idf6.0_py3.14_env`

两种情况报的都是「virtual environment not found」，容易误判成没装。这也是为什么
上面推荐用 `espimage.py`：它自动探测这两项，不需要每次改代码里的硬编码路径。

</details>

编译和刷写本身不需要手动激活——`package.py` / `flash.py` 内部各自处理好了环境：

- `package.py` 需要跑 `idf.py`，靠 `firmware/scripts/espimage.py` 里的激活逻辑
  （自动找 IDF、找旁边的 `.espressif`、按已安装的 venv 名字反推该用哪个 Python）
  在子进程里 `source export.sh`，不依赖当前 shell 是否手动激活过。
- `flash.py` 需要的是 `esptool`/`pyserial`，和 ESP-IDF 环境是两回事——它会在仓库
  根目录自动建一个独立的 `.venv-esptool`（同 `tools/bwry` 用 `.venv-imgtool` 一样
  的思路，不污染系统 Python），首次运行自动创建并装依赖，之后直接复用。

只有在直接手敲 `idf.py ...`（比如 `idf.py menuconfig`）时才需要上面 `eval "$(python3
firmware/scripts/espimage.py)"` 这步手动激活。

### 编译 + 打包：`package.py`

`idf.py build` 只生成 `xiaozhi.bin`（OTA/application 镜像），**不会**顺带生成
`merged-binary.bin`（整包镜像）。只跑 `build` 的话，`xiaozhi.bin` 是新的，
`merged-binary.bin` 还是旧的——刷了旧的合并镜像会得到一个看起来能跑、但缺少
最近改动的固件（这坑已经踩过一次）。

`firmware/scripts/package.py` 把这步锁死：每次都跑 `idf.py build && idf.py
merge-bin`，并按分区偏移逐字节比较两个镜像里的 application，不一致就报错、
不产出「成功」。增量编译可能沿用旧的构建时间，因此校验不依赖时间戳。
打包结果输出应用的 SHA-256；`--out` 的文件名也包含摘要，区分同一时间戳的不同固件。

```bash
python3 firmware/scripts/package.py                    # 编译 + 生成两个镜像
python3 firmware/scripts/package.py --clean             # 先 fullclean 再全量重建
python3 firmware/scripts/package.py --quiet              # 只在失败时打印构建日志
python3 firmware/scripts/package.py --out firmware/releases   # 额外拷贝一份带版本号/时间戳的副本
python3 firmware/scripts/package.py --idf-path <dir> --idf-tools-path <dir>  # 环境不在默认位置时
```

典型输出：

```text
ESP-IDF: ~/Developer/esp/v6.0/esp-idf
  tools: ~/Developer/esp/v6.0/.espressif
built in 5s
  xiaozhi.bin            2.72 MB   app built Aug 13 2026 00:19:12
  merged-binary.bin      2.85 MB   app built Aug 13 2026 00:19:12
  both images carry the same application ✓

flash with: python3 firmware/scripts/flash.py
```

两个产物的用途：

| 文件 | 用途 | 刷写偏移 |
| --- | --- | --- |
| `build/merged-binary.bin` | 首次刷写、救砖、网页/GUI 整包刷写 | `0x0` |
| `build/xiaozhi.bin` | OTA，或已具备正确 bootloader/分区表时单独更新应用 | `0x20000`（即 `ota_0`） |

### 刷写：`flash.py`

`firmware/scripts/flash.py` 取代了旧的 `flash_keep_nvs.py`（已 `git mv`，接口不兼容，
下面是新用法）。默认交互式：列出串口、标出像 ESP32 的设备、显示两个镜像里各是
哪次构建、刷写前会问一遍是否继续；每个选项也都能用参数直接给出，可用于脚本化。

```bash
python3 firmware/scripts/flash.py                                  # 交互式，默认保留配网
python3 firmware/scripts/flash.py --list                           # 只列出串口和镜像信息，不刷写
python3 firmware/scripts/flash.py --port "$PORT" --image merged --yes  # PORT 取自上一步列出的设备端口
python3 firmware/scripts/flash.py --image app                      # 只刷应用分区（本就不碰 nvs）
python3 firmware/scripts/flash.py --no-keep-wifi                   # 允许清空配网
python3 firmware/scripts/flash.py --backup-only                    # 只备份 nvs/phy_init，不刷写
python3 firmware/scripts/flash.py --restore firmware/build/nvs_backup/nvs_<时间戳>.bin
```

保留配网的原理：`merged-binary.bin` 从 `0x0` 写入约 3 MB，正好盖住 `nvs @
0x9000`——WiFi 凭据、设备密钥、配网状态都在那里。`--keep-wifi`（默认开启）会在
写入前把 `nvs`（和 `phy_init`）读出来存到 `firmware/build/nvs_backup/`，写完再
写回并读回校验；**备份失败会直接中止，不会带着失败的备份去刷**。若目标镜像是
`--image app`，因为应用分区本就够不到 `nvs`，脚本会自动跳过备份这一步。
`ota_1 @ 0x410000` 和 `assets @ 0x800000` 在合并镜像覆盖范围之外，相册和资源包
不受任一种刷法影响。

若两个镜像的 application 内容不一致，`flash.py` 会在开刷前警告并建议先跑
`package.py` 重新生成；`--list` 同样会做这个检查，方便刷写前单独确认。

**依赖环境**：`flash.py` 首次运行会在仓库根目录自动创建 `.venv-esptool` 并装好
`esptool`/`pyserial`，然后把自己重新用那个 venv 的 Python 执行一遍（脚本内部
`os.execv` 完成，无感知）。这是刻意和系统 `python3` 分开的——较新的 Homebrew
Python 默认拒绝 `pip install`（externally-managed-environment），把 `esptool`
硬装进系统 Python 既装不进去，装进去了也容易把 Homebrew 自己搞坏。之后每次运行
直接复用这个 venv，不会重复安装。如果这个 venv 出了问题（比如手动改坏了），
删掉重建即可：

```bash
rm -rf .venv-esptool
```

若刷写失败且提示端口连不上（`Could not open ... the port is busy`），先确认没有
别的东西占着串口——常见是浏览器网页刷写页面的 Web Serial 连接还没断开、或者有
`idf.py monitor` / `screen` 挂在后台；网页刷写走的是浏览器自身的 Web Serial，和
这个脚本是完全独立的两条路径，互不冲突，但同一时间只能有一方真正打开设备的串口。
关掉占用方（或刷新/关闭那个网页标签页）后再重试。

若 esptool 能打开端口但连不上芯片：按住 BOOT、点一下 RESET（或按住 BOOT 重新插
USB）、松开 BOOT，再重试。若设备曾把 `xiaozhi.bin` 错写到 `0x0` 并出现 `Invalid
image block`，可执行 `idf.py erase-flash flash monitor` 恢复；该命令会清除原
NVS，需要保留时先用 `--backup-only` 备份，刷完再 `--restore` 写回。

根目录辅助命令：

```bash
npm run firmware:build
```

### 屏幕配置

固件 Kconfig 中有屏幕类型选择：

```text
ZECTRIX_EPD_PANEL_4COLOR_SSD2683  四色 BWRY 屏
ZECTRIX_EPD_PANEL_1BPP            黑白 1bpp 屏
```

如果要刷回旧黑白屏，先在 `idf.py menuconfig` 中切到 `1bpp black/white EPD`，再重新构建烧录。RawDraw 主题层会把红/黄语义色降级成黑白可读样式。

### SSD2683 黑黄快刷（官方 RAM 波形）

Note4C 四色屏默认启用面板厂商 `epaper_refresh_demo` 提供的黑/黄快刷方案。要变的像素
临时映射为黑/黄（黑、红→黑；白、黄→黄），再用 535 字节的 RAM 波形按“旧像素→新像素”的
差分方式刷新，单次波形约 0.96 秒。

什么时候快刷：凡是有人在等着看的更新都先快刷，静置后再四色全刷一次——按键、菜单、手动换图，
开机和按键唤醒的第一帧，以及 Wi-Fi 连上/断开、传图热点就绪、上传完成、配网进出这类状态变化。
直接四色全刷的只有没人等的画面：定时轮播换图、入睡前的画面、日期变化、低电量提示。从相册等
展示页进入设置时，控制器根据面板上的颜色决定是否先做反相预刷。

驱动在内存里记录玻璃上每个像素的确切颜色（四色全刷之后连白色、红色都记）：

- 小范围变化（默认少于 30% 像素）：一次差分刷新，只驱动颜色变了的像素，其余像素保持不动——
  照片上的白色、红色和全刷画出的深黄色都原样保留。所以相册页上 Wi-Fi 图标变化只动那几十个像素。
- 整页变化、连续 10 次差分之后、或玻璃上是什么不确定（开机、快刷失败）：先把旧画面整屏反相，
  再从反相状态画出新画面，即官方的 inverse/restore 一对刷新（约 5.5 秒），每个像素至少驱动一次。
  这时白色会变成快刷的浅黄色，等静置全刷恢复。
- 两次 RAM 波形之间至少间隔 4 秒（官方要求，一对刷新的两半也算），期间的新操作会合并到下一次。
- 最后一次快刷后 10 秒（换图）/ 30 秒（菜单和状态变化）执行一次标准 `FULL_COLOR` 四色全刷恢复颜色；
  进入深睡前若仍有快刷欠账，也会先补一次全刷。

相关配置：`CONFIG_ZECTRIX_EPD_FAST_BW`（总开关，沿用旧名）、
`CONFIG_ZECTRIX_EPD_FAST_BW_{IDLE,QUALITY}_FULL_SECONDS`、
`CONFIG_ZECTRIX_EPD_FAST_BY_MIN_PERIOD_MS`、
`CONFIG_ZECTRIX_EPD_FAST_BY_PAGE_CHANGE_PERCENT`、
`CONFIG_ZECTRIX_EPD_FAST_BY_CLEANUP_INTERVAL`。波形只写入控制器易失 RAM，每次刷新前重新加载；
固件绝不会调用不可逆的 MTP 编程命令。每次快刷输出一行
`[FAST_BY] complete plan=… waveform=… ms`，波形超过 1.5 秒（说明控制器没接受 RAM 波形）
会复位控制器并改走一次四色全刷。旧的 OTP 截断方案与调研记录见
[`docs/SSD2683_FAST_BW_RESEARCH.md`](docs/SSD2683_FAST_BW_RESEARCH.md)。

## UI 说明

固件 UI 目前走 RawDraw 组件体系，重点页面包括：

- 对话：显示用户语音、识别状态、AI 回复。
- 待办：本地展示、服务端同步、完成/删除/编辑。
- 设置：音量、亮度、主题、网络、同步、OTA 等。
- 相册：缩略图列表、大图展示、AP 传图入口。
- 天气/天气详情、新闻、黄历、年度进度、日历、电子书、日志。
- 快速切换 Overlay：用于页面间快速跳转。

四色屏主题层通过语义样式绘制组件，不建议在业务页面里继续新增裸 `RED/YELLOW/BLACK/WHITE`。新增 UI 时优先使用 RawDraw 组件和 theme token。

## Git 提交范围

建议提交：

- `firmware/main/`、`firmware/components/`、`firmware/partitions/` 等固件源码。
- `server/*.py`、`server/static/`、`server/requirements.txt`、`server/DEPLOY.md`。
- `frontend/src/`、`frontend/package.json`、`frontend/pnpm-lock.yaml` 等前端源码。
- 根目录 README、文档、配置模板。

不要提交：

- `firmware/build/`
- `firmware/managed_components/`
- `firmware/sdkconfig`
- `firmware/releases/`
- `server/.env`
- `server/todo.db`
- `server/*.pid`
- `server/*.log`
- `frontend/.env*`
- `frontend/dist/`
- `node_modules/`
