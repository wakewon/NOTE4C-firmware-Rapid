# Youn Ink Four Color

本项目为 ESP32-S3 四色墨水屏提供离线日程簿、相册、语音备忘和手机管理网页。长按 BOOT 说出安排，松手后自动转成日程或定点待办，到期可离线播放预合成的语音。[DeepSeek 配置和操作指南](docs/deepseek-voice-memos.md)

## 日程簿

NOTE4C 默认在 400 × 300 墨水屏上显示日程。黑色页头保留撕页日历图标，24 像素的「日程簿」旁边显示年份和日、周、月标签。左侧红色日期卡显示日期和星期，黄色历注区显示农历、节气及放假或补班安排，卡底的进度条统计当天的清单。右上清单为待办和日程提供勾选框，逾期待办排在最前，具体时刻靠右。右下「纪念日与资讯」显示节假日、生日、纪念日和临时资讯。多条展示内容每半小时轮换，单项保持静止。当天没有展示内容时可预览下一项纪念日。周视图从周一开始，月视图按日期标出日程和待办。三个视图均可读取离线缓存。

![设备日视图中的逾期、全天待办、区间日程、无日期待办和纪念日](docs/agenda-priority.png)

[设置页和模式切换页的四色预览](docs/device-views.png)

正文使用 GNU Unifont 的点阵字形，相同的 8 × 4 像素块共用一份闪存数据。中文占 16 × 16 像素，半宽字符占 8 × 16 像素。日视图沿用设备原来的 9 × 14 点阵日期数字。周、月视图保留红色日期条、黄色统计栏和当天标记。

![同一组示例待办的日、周、月视图](docs/planner-preview.png)

每个页面采用一致的按键规则，完整操作说明位于「桌面菜单 → 按键帮助」：

| 按键 | 所有页面 | 日程簿中 |
| --- | --- | --- |
| 短按上键或下键 | 选择上一项或下一项 | 在本日、本周或本月的日历事项和待办之间循环选择 |
| 短按 BOOT | 确认或打开 | 勾选或撤销待办、日程。离线操作保存在设备上，联网后同步到极趣云 |
| 双击 BOOT | 日程簿专用 | 切换到「翻日期」。上下键翻日、周或月，短按 BOOT 切换视图并记住选择 |
| 长按上键 | 返回上一级 | 回到今天，恢复选择待办 |
| 长按下键 | 打开桌面菜单 | 同左 |
| 按住 BOOT | 日程簿、相册或语音页可录音，松手提交 | 处理完成后回到日程簿 |
| 同时长按上下键 | 打开 Wi-Fi 配网 | 同左 |

进入「翻日期」后，顶栏的「日程簿」会切换为「翻日期」。再双击 BOOT，或停用 20 秒，就能在当前日期范围内继续选待办。日视图展开选中事项的标题；周、月视图用边框标出日期，并在底部显示当前事项。同一条跨天事项在一个视图里只选到一次。

长按下键打开「桌面菜单」。日程簿、相册、网页管理、设置、语音备忘和按键帮助排成单列。图标旁的「待机桌面」标出已保存的桌面，黑色边框标出当前选项。帮助页用上下键翻页，BOOT 返回菜单。

设置页顶部是横向分类标签，短按上下键选栏，短按 BOOT 进入下方选项。选项名称和值左右对齐，黑色边框和行首箭头标出焦点。快刷期间可以连续按上下键，再按 BOOT 确认。菜单按松键顺序执行，屏幕在短暂停顿后显示最终选项。重启和安装固件的最后一次确认仍须等提示显示。长按上键退回分类，再长按一次返回待机桌面。

从四色画面进入桌面菜单或设置页时，设备检查面板上次实际画出的颜色。若还有红色、白色像素，或面板状态未知，控制器先用快刷画出目标的反相，再快刷成黄黑菜单。菜单内移动焦点沿用差分刷新，空闲约 30 秒后恢复四色。[黄黑快刷效果预览](docs/menu-fast.png)

选择日程簿或相册作为桌面后，重启和唤醒都会记住。相册中上下键翻图，短按 BOOT 切换全屏。日程桌面深睡时，短按 BOOT 唤醒后显示清单，再按才会勾选；短按下键唤醒并向后选一项。长按下键唤醒打开菜单，按住 BOOT 唤醒开始录音。

打开「网页管理」后，设备已连 Wi-Fi 时会显示局域网地址，手机连接同一网络即可访问。没有 Wi-Fi 连接时，按屏上的信息连接临时热点并打开 [本机管理页](http://192.168.4.1/)。首页可进入相册或日程。日程页支持新增、编辑、删除任务，并可选择时区。时间只在联网时自动校准，无需手动设置；时区为固定偏移，默认 UTC+08:00。退出网页管理会关闭临时服务，先前在设置中开启的局域网服务继续运行。设备可保存 96 项任务，标题上限为 120 个 UTF-8 字节。

设备按 10% 一档显示电量，以减少刷新。电量降到 10% 一档且未接充电器时，日程簿顶栏中间显示红色空电池，回到 20% 或接上充电器后消失；开启 Wi-Fi 但最近一次联网失败时，同一位置显示划掉的信号图标，下次连接成功后消失。桌面菜单、语音备忘、相册、网页管理和设置页的顶栏始终显示电量。

Wi-Fi 只在需要时连接：开机、定时联网、语音备忘和网页管理。按键唤醒不再自动连网。最后一项网络活动结束后，Wi-Fi 再保留 20 秒（语音备忘后保留 40 秒，便于连续录入多条）后自动断开，期间的新操作直接复用连接；定时联网唤醒完成后立即断开并休眠。网页管理打开期间（包括正在连网时）设备不会进入休眠，页面变化用快刷，稍后再恢复原色；电池供电时 10 分钟没有按键或网页访问会自动退出。按住 BOOT 开始录音的同时设备就开始连 Wi-Fi，松手时通常已经连上。打开「网页管理」时若尚未联网，页面先显示正在连接，连上后提供局域网地址，连不上则改用设备热点；在设置中打开「局域网服务」也会先自动连网。语音结果和到期提醒的提示不再单独占用一次刷新：它们在接下来本就要做的彩色刷新中一并消失。

电池供电时，日程桌面空闲 45 秒且屏幕刷新结束后进入休眠。休眠前回到当前日期并保留所选视图；时钟有效时会安排下一次本地午夜更新。日程模式暂停相册轮播唤醒。可在设置中单独开启定时联网校时。切换页面（包括进入设置）或翻页后，面板会先快刷，再恢复黑、白、红、黄原色。

在「设置 → 日程」中分别配置「待办提醒」和「日程提醒」。每类可选语音播报、响铃、仅屏显或关闭。只有指定时刻的未完成事项会提醒，区间在开始时提醒一次。选择关闭会同时停用该类事项的提醒唤醒、屏幕提示和声音。「提醒音量」可在低、中、高之间切换，切换时试听提示音。

## Outlook 日历同步

设备可直接读取个人 Microsoft 账号的 Outlook 日历。首次登录后，设备在已有的 Wi-Fi 连接上刷新日历，自动刷新间隔为一小时。在「设置 → 网络 → 定时联网」选择间隔后，设备也会在相应的定时唤醒期间同步。随时可以在「设置 → 日程 → Outlook 日历」按 BOOT 立即刷新。

### 注册应用并绑定设备

1. 在 Microsoft Entra 管理中心打开「应用注册 → 新注册」，填写你希望显示在微软授权页上的应用名称。受支持的账户类型须包含个人 Microsoft 账户。注册后，从「概述」复制「应用程序（客户端）ID」。已有符合条件的公共客户端应用也可复用。
2. 在应用的「身份验证」中启用「允许公共客户端流」。在「API 权限」中选择 Microsoft Graph 的委托权限，添加 `Calendars.ReadWrite` 和 `offline_access`，分别用于读写用户日历和保持设备登录。固件使用设备代码流，无需创建客户端密码。[微软设备代码流说明](https://learn.microsoft.com/en-us/entra/identity-platform/v2-oauth2-device-code) · [Graph 日历委托权限](https://learn.microsoft.com/en-us/graph/permissions-reference#calendarsreadwrite)
3. 在设备打开「设置 → 网络 → 语音配置热点」，手机连接屏幕显示的热点。进入「日程待办 → Outlook 日历 → 账号配置」，粘贴客户端 ID 并保存，然后退出热点。每台设备在此单独配置，构建固件无需提供账号信息。
4. 打开设备 Wi-Fi，在「设置 → 日程 → Outlook 日历」按 BOOT。手机打开设备显示的微软验证网址，输入本次登录码并核对应用名称和日历读写权限。授权后，设备会显示同步结果。登录码失效时，在设备重新发起登录。[微软个人账号验证页](https://www.microsoft.com/link)
5. 更换账号或应用时，在配置热点的同一页选择「解除绑定」，清除设备保存的授权和日历缓存，再用新的客户端 ID 登录。

设备将客户端 ID 和刷新令牌存入本机 NVS，将同步的日程写入设备文件系统。NVS 备份也可能包含 Wi-Fi 密码和刷新令牌。请将分区备份、令牌缓存、真实日历导出和含登录码或编辑码的调试记录保存在私有位置。分享问题报告时请使用示例日程并遮盖这些值。

### 日程、待办和纪念日

| 输入示例 | 清单上的类型 | 同步位置 | 设备提醒 |
| --- | --- | --- | --- |
| 买牛奶 | 无日期待办 | 极趣云 | 无 |
| 明早九点提醒我缴费 | 单一时刻待办 | 极趣云 | 按待办设置 |
| 周五交报告 | 指定日期的全天待办 | Outlook 和极趣云 | 无 |
| 周五全天参展 | 全天日程 | Outlook 和极趣云 | 无 |
| 十点到十一点开会 | 区间日程 | Outlook 和极趣云 | 按日程设置 |
| 把十点到十一点整理资料列为待办 | 区间待办 | Outlook 和极趣云 | 按待办设置 |
| 节假日、生日或标记为纪念日的事件 | 右下角「纪念日与资讯」 | Outlook 展示订阅 | 无 |

设备用 Outlook 保存日期、标题和完整起止，用极趣云同步勾选状态。极趣云的日期和时刻字段记录开始时间，区间的结束时间写在说明中。在设备、网页或官方列表上完成或撤销，下一次同步后会反映到同一条事项。修改已关联事件的标题和时间，请用 Outlook 编辑器。全天待办刷新后仍保留在清单。

日视图依次显示逾期未完成待办、今日待办、今日日程、无日期待办和已完成事项。逾期行带有「逾期」标记。时刻靠右显示，只指定日期或没有日期的事项只显示标题。空间不足时先显示未完成事项，可用上下键查看后面的已完成记录。

网页的「事项类型」支持自动判断、待办、日程。语音尊重明确说出的类型，一次可以添加多项。只有日期时默认建立全天待办，有完整时间段时默认建立日程。“明天”按录音时的本地日期解释。时间有歧义时设备保留转写供核对。离线新增或勾选会暂存在设备上。按住 BOOT 说“把提交报销改回未完成”即可撤销指定事项的完成状态。转写后由设备匹配标题，重名或未点名时会提示核对。

首次关联会读取已有列表。已有极趣云全天待办可在网页逐条点「加入日历」。普通 Outlook 订阅的日程可在设备勾选，首次勾选时建立官方待办。将整份订阅设为「同步到官方待办」会为其中的普通事件建立官方待办。节假日和生日订阅自动进入看板，其他日历可选「节日、生日与纪念日」，普通日历中的单条事件可在 Outlook 上加类别 `NOTE4C Reference`。网页编辑码显示在设备上，退出网页管理后失效。

### 绑定极趣云官方待办

1. 准备极趣云开放接口的 API Key 和该账号下目标列表的设备 ID（MAC 格式）。可复用 reminderSync 所用的列表。每次同步先向极趣云检查列表归属。
2. 在设备打开「设置 → 网络 → 语音配置热点」。手机连接屏幕显示的热点，在「日程待办 → 极趣云待办 → 绑定官方待办列表」填写两项并保存。凭据仅写入本机 NVS。用占位符记录配置，将真实值及分区备份保存在私有位置。
3. 退出热点并联网。可在设备「设置 → 日程 → 官方待办」或网页点「同步官方待办」。设备在联网期间每 15 分钟检查一次，离线操作保存在本机，等待下次联网。停用同步后缓存仍可查看。已有远端关联时，更换密钥须沿用同一列表。

新增、改名、改期、完成、撤销和手动删除都会同步。手动删除云端待办会影响绑定此列表的其他客户端。自动清理只回收本机数据。网页折叠完成满三天的事项，设备在完成日和事项最后一天都早于上月同日后回收缓存。对旧版本只有本地副本的已完成待办也使用这一规则。官方接口可修改已有提醒时刻，当前不能可靠清空已有时刻，网页会提示另建事项。关联事件在 Outlook 里从定时改为全天后，设备即按全天处理。如果官方客户端仍显示旧时刻，设备的同步状态会标明这一差异。

云端长标题在设备上缩略显示，改期或勾选时保留云端完整标题。设备分别记录标题、时间和完成状态的改动，离线改期可以和其他客户端的改名合并。

官方创建接口没有幂等请求号，设备短暂使用唯一标记作为云端标题，再写入正式标题。创建后若断网，下一次读取会核对标记。网页提示「等待云端确认」时可先同步一次，再到官方列表核对后决定是否重试。设备在勾选前也会读取云端完成状态。列表读取不完整或超出设备容量时保留最后成功的快照。

### 管理 Outlook 日历

在局域网上打开「日程待办 → 打开 Outlook 日历编辑器」。进入「订阅日历与同步范围」，选择要显示的日历及未来 1–12 个月。默认订阅全部日历、同步未来一个月。保存自选订阅后，新发现的日历由用户手动选择。语音和自动分流使用已订阅且可写的默认日历。普通全天活动进入可勾选清单。编辑器的全天活动结束日包含当天。

网页支持新建、修改和删除日程。修改重复日程时只处理选中的那一次。节假日订阅、只读日历和他人组织的会议供查看。修改时核对云端版本，保存后重新读取日历。定时日程随设备时区换算，全天活动保留来源日历日期。最多缓存 256 项，读取或保存失败会保留上一份完整快照。[Microsoft Graph 日历写入接口](https://learn.microsoft.com/graph/api/user-post-events?view=graph-rest-1.0)

通过 115200 波特率的 USB 串口也可配置。Outlook 使用 `calendar client <CLIENT_ID>`、`calendar sync` 和 `calendar status`。官方待办使用 `todo bind <DEVICE_ID> <API_KEY>`、`todo sync` 和 `todo status`。串口命令应在关闭会话录制的终端中输入。`calendar web` 打开局域网编辑器并显示本次会话编辑码。

农历与二十四节气取自香港天文台年度公历农历对照表。中国内地的法定放假及补班日期取自按国务院办公厅通知整理的 holiday-cn 年度 JSON。设备通过 HTTPS 分别获取今年和明年的数据，可独立于微软登录使用。在年度安排尚未发布或网络暂时不可用时保留上一份有效数据。固件随附 2026、2027 两年的公开年表，首次开机即可显示；其他年份首次下载前使用内置算法显示农历与节气。两年内置日期记录合计约 2.9 KiB。联网按月检查今年和明年的数据，保留这两年的缓存；每年两份轮换文件，两年合计约 6.6 KiB。订阅页分别显示两组数据的来源。[香港天文台对照表](https://www.hko.gov.hk/tc/gts/time/conversion.htm) · [holiday-cn 数据与公告来源](https://github.com/NateScarlet/holiday-cn) · [国务院办公厅 2026 年安排](https://www.gov.cn/zhengce/zhengceku/202511/content_7047091.htm)

### 右下角实时资讯接口

开启「网页管理」并连接同一局域网后，可用下列请求发送一条临时资讯。用设备显示的地址和八位编辑码替换示例值。该接口独立于微软登录。日视图打开时，新消息立即请求黑白快刷，随后按设备的交互策略延迟约 30 秒恢复全彩。消息抵达时重新开始半小时展示，随后与节日、生日等展示项每半小时轮换；若先到期，则提前回到普通看板。使用其他页面时，资讯保留到返回当日日视图。深睡期间 Wi-Fi 关闭，局域网发送端需在设备在线时投递。

```sh
device="http://192.0.2.1"  # 替换为设备屏幕显示的地址
curl -X POST "$device/api/calendar/bulletin" -H "Origin: $device" \
  -H "X-Calendar-Pin: $editor_pin" -H 'Content-Type: application/json' \
  --data '{"text":"展厅入口临时改到东门","ttl_minutes":90}'
```

接口保存一条最新消息，文本最多 120 个 UTF-8 字节，有效期默认 60 分钟，可设 1–1440 分钟。相同文本和有效期在到期前重复投递会沿用原到期时间。发送空字符串可撤回，使用相同编辑码发 GET 可读取文本和起止时间。资讯存于 RTC 内存，可跨深睡保留，断电后清除。

## 2BP 四色图像链路

![Youn Ink Four Color 2BP BWRY architecture](README-2bp-architecture.png)

相册图片可由 PC/NAS 管理端或设备 AP 页面进入服务端，转换为 `2BP BWRY`（黑、白、红、黄）后通过 Wi-Fi 推送到 ESP32-S3 四色墨水屏。本仓库的 2BP 四色链路与 NOTE4 的 4BP 黑白灰阶相册独立维护：面板颜色、像素格式和刷新驱动均不同。

## 当前状态

- 设备提供相册、待办和语音配置网页。语音密钥通过设备屏幕上显示密码的临时热点录入。
- 固件主界面使用 RawDraw 渲染，默认按四色屏设计，同时保留 1bpp 黑白屏兼容。
- 主题暂时只保留一个默认视觉方向：偏任天堂感的四色主题，强调红、黄、黑、白的语义使用。
- 图片传输支持 1bpp 黑白与 2bpp 四色 BWRY 两种格式。
- 根目录 `.gitignore` 已排除构建产物、日志、pid、数据库、本地配置和密钥文件。

## 手机网页与语音备忘

手机管理使用设备显示的 HTTP 地址。进入首页后，点「相册传图」选照片、预览四色效果、上传或管理相册；点「日程待办」编辑设备上的日程。电脑也可以从同一网络访问。需要从 NAS 或脚本传输时，请查阅[设备端 HTTP API](docs/LAN_PHOTO_PUSH_API.md)。

按住 BOOT，柔和的上行双音后看指示灯闪一下即可说话。松手或录满 30 秒时，灯再次闪烁，并播放下行双音。两段录音提示均为 120 毫秒，带平滑起落；到期响铃和音量试听采用同一音色的 340 毫秒短旋律。「待办提醒」设为仅屏显或关闭时，两次都只闪灯；充满电时常亮的灯会短暂熄灭。设备会自动提取 1–4 项，支持全天、单一时刻和跨天区间。转写成功后即清理原音。开启预合成后，未来 24 小时内的提醒语音优先缓存在本机；无缓存时使用本地提示音。首次配置请看 [DeepSeek 指南](docs/deepseek-voice-memos.md)。

![设备显示的语音备忘操作界面](docs/voice-memos.png)

使用云端功能时，设备通过 HTTPS 直接调用配置的服务。macOS 和 Windows 用户也可单独在电脑上试用仓库里的 Python WAV 转发程序。[跨平台中转说明](docs/voice-memo-options.md)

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
直接四色全刷的只有没人等的画面：定时轮播换图、入睡前的画面、日期变化、低电量提示；另外从相册等
展示页进入设置是特例，为了菜单一开始就是深黄色，直接四色全刷。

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
