# Youn Ink Four Color

本项目为 ESP32-S3 四色墨水屏提供离线日程簿、相册、语音备忘和手机管理网页。长按 BOOT 说出安排，松手后自动转成日程或定点待办，到期可离线播放预合成的语音。[DeepSeek 配置和操作指南](docs/deepseek-voice-memos.md)

## 日程簿

NOTE4C 默认在 400 × 300 墨水屏上显示日程。日视图用红色大日期和黄色清单标题组织当天待办，全日事项排在最前。周视图从周一开始，红色通栏标出今天，黄色日期栏与右侧任务逐行对应。月视图以黄底标出周末，格内数字表示未完成项数，勾号表示当日事项已全部完成。任务保存在设备上，三个视图均可离线使用。

正文使用 GNU Unifont 的点阵字形，中文占 16 × 16 像素，半宽字符占 8 × 16 像素。大号日期用单独绘制的 9 × 14 数字点阵作整数倍放大。下图由固件绘图代码和同一份字库生成。

![同一组示例待办的日、周、月视图](docs/planner-preview.png)

每个页面的按键含义一致，屏幕底栏随时提示当前可用的操作：

| 按键 | 所有页面 | 日程簿中 |
| --- | --- | --- |
| 短按上键或下键 | 移到上一项或下一项 | 向前或向后翻一天、一周或一个月；选择任务时切换任务 |
| 短按 BOOT | 确认、打开或执行 | 在日、周、月之间切换并记住视图；选择任务时勾选或撤销完成 |
| 长按上键 | 返回上一级，在页面顶层回到日程簿（待机桌面） | 退出任务选择或回到今天；当天有事项且无处可退时开始选择任务 |
| 长按下键 | 打开桌面菜单，再长按上键或下键收起 | 同左 |
| 按住 BOOT | 在日程簿、相册或语音页说话，松手提交 | 同左；处理完成后自动回到日程簿，显示加入或勾选的事项 |
| 同时长按上下键 | 打开 Wi-Fi 配网页面，也可从设置里选择「网络配网」 |

桌面菜单从上到下依次是「日程簿」「相册」「网页管理」「设置」「语音备忘」。选中第五项并按 BOOT 可查看待处理的语音或转写。选择「日程簿」或「相册」后立即显示，重启和休眠唤醒都记住这次选择。相册中短按上下键翻图，短按 BOOT 切换全屏。设备深睡时，短按下键向后翻页，短按 BOOT 切换视图或全屏。按住下键唤醒可直接打开桌面菜单，按住 BOOT 唤醒可开始录入事项。

![固件渲染的桌面菜单示例，光标停在第五项语音备忘](docs/desktop-menu.png)

打开「网页管理」后，设备已连 Wi-Fi 时会显示局域网地址，手机连接同一网络即可访问。没有 Wi-Fi 连接时，按屏上的信息连接临时热点并打开 [本机管理页](http://192.168.4.1/)。首页可进入相册或日程。日程页支持新增、编辑、删除任务，并可选择时区。时间只在联网时自动校准，无需手动设置；时区为固定偏移，默认 UTC+08:00。退出网页管理会关闭临时服务，先前在设置中开启的局域网服务继续运行。设备可保存 96 项任务，标题上限为 120 个 UTF-8 字节。

所有页面采用同一套点阵风格，顶栏右侧显示电量（按 10% 一档，减少刷新）。电量降到 10% 一档且未接充电器时，日程簿顶栏中间显示红色空电池，回到 20% 或接上充电器后消失；开启 Wi-Fi 但最近一次联网失败时，同一位置显示划掉的信号图标，下次连接成功后消失。桌面菜单、语音备忘、相册、网页管理和设置页的顶栏始终显示电量。

Wi-Fi 只在需要时连接：开机、定时联网、语音备忘和网页管理。按键唤醒不再自动连网。最后一项网络活动结束后，Wi-Fi 再保留 20 秒（语音备忘后保留 40 秒，便于连续录入多条）后自动断开，期间的新操作直接复用连接；定时联网唤醒完成后立即断开并休眠。网页管理打开期间（包括正在连网时）设备不会进入休眠，页面变化用快刷，稍后再恢复原色；电池供电时 10 分钟没有按键或网页访问会自动退出。按住 BOOT 开始录音的同时设备就开始连 Wi-Fi，松手时通常已经连上。打开「网页管理」时若尚未联网，页面先显示正在连接，连上后提供局域网地址，连不上则改用设备热点；在设置中打开「局域网服务」也会先自动连网。语音结果和到期提醒的提示不再单独占用一次刷新：它们在接下来本就要做的彩色刷新中一并消失。

电池供电时，日程桌面空闲 45 秒且屏幕刷新结束后进入休眠。休眠前回到当前日期并保留所选视图；时钟有效时会安排下一次本地午夜更新。日程模式暂停相册轮播唤醒。可在设置中单独开启定时联网校时。切换页面（包括进入设置）或翻页后，面板会先快刷，再恢复黑、白、红、黄原色。

设置的「日程」一栏可选择到期提醒的方式：「语音播报」播放预合成的事项语音，未缓存时响铃；「响铃」只响两声提示音，不再为提醒联网合成语音；「静音」只在屏幕上显示。「提醒音量」可在低、中、高之间切换，切换时试听提示音。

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

按住 BOOT 说出安排，松手即提交，每条最长 30 秒。设备会自动提取 1–4 项，支持全天、单一时刻和跨天区间。转写成功后即清理原音。开启预合成后，未来 24 小时内的提醒语音优先缓存在本机；无缓存时使用本地提示音。首次配置请看 [DeepSeek 指南](docs/deepseek-voice-memos.md)。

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
merge-bin`，并且校验两个镜像里的 application 构建时间戳一致，不一致就报错、
不产出「成功」。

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
python3 firmware/scripts/flash.py --port /dev/cu.usbmodem14101 --image merged --yes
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

若两个镜像的 application 构建时间戳不一致，`flash.py` 会在开刷前警告并建议先跑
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
