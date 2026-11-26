# 局域网相册推送 API

本文档记录 2BP 相册固件在局域网 Wi-Fi 模式下的 HTTP 接口，方便 NAS、脚本或局域网服务定时推送图片到设备。

## 使用前提

设备需要先连接到局域网 Wi-Fi，然后在设备设置页打开 `局域网服务`。开启后设置页会显示设备当前局域网 IP，例如：

```text
192.168.110.238
```

后续接口都以这个 IP 为准：

```text
http://192.168.110.238
```

局域网服务打开后，浏览器访问 `http://设备IP/` 即可进入设备首页。选择「相册传图」可管理或上传照片，也可直接访问 `/gallery`。选择「日程待办」可编辑任务与选择时区，地址为 `/planner`。时间只由设备联网时自动校准。NAS 或脚本可以直接调用下面的 API。

也可以从设备的「网页管理」进入。设备已连接 Wi-Fi 时会显示其局域网地址，手机与设备须位于能互相访问的同一网络。设备未连接 Wi-Fi 时会建立 InkScreen-AP 热点，密码每次随机生成，只在墨水屏上显示。连接热点后，在手机提示无互联网时选择保持连接，然后在浏览器地址栏输入 `http://192.168.4.1/`。

### 语音服务配置

在设备的「设置 → 语音配置热点」开启 InkScreen-AP。已连接路由器时也可使用此入口。手机输入墨水屏上本次生成的 16 位密码，打开 `http://192.168.4.1/voice`。同一热点配置窗口为 10 分钟，到期后退出并重新开启。局域网管理首页也提供进入说明。

云端语音使用 DeepSeek。对话服务可单设 HTTPS 地址和模型，只在目标服务器相同时可勾选共用语音密钥。原地址保持不变时，留空保留对应密钥。更换地址会丢弃该地址原有的密钥。选择局域网模拟时，两项地址都须使用私网 IPv4 字面地址和 HTTP，可附带端口；保存后即清除原有云端密钥。

勾选「预先合成提醒语音」后，设备会向语音服务发送未来 24 小时内有时刻的事项标题及时间，包括网页添加的事项。关闭后到点会使用本机提示音。

密钥经当前 WPA2 热点传给设备后，仅写入其 NVS，网页只能查询是否已设置。当前工程默认使用未加密的 NVS，持有设备并能读取闪存者可提取密钥。网页「清除配置和密钥」移除有效配置；需要吊销旧密钥时，请同时在服务商控制台撤销。


使用电池供电时，局域网服务（以及桌面菜单「网页管理」打开的设备热点、UP+DOWN 打开的配网热点）在连续 10 分钟没有任何 HTTP 请求、也没有按键时会自动关闭，设备随后回到所选待机桌面并按其唤醒计划进入深度睡眠。接 USB 或充电器时不会自动关闭。需要长时间推送图片时请保持供电，或在推送前重新打开服务。

单次上传必须在 45 秒内完成（每次读取最多等待 10 秒），超时会返回 `408` 并丢弃这次上传。

## 图片格式要求

当前 `/upload` 接口不直接接收 JPG、PNG、WEBP 等常见图片文件，而是接收已经转换好的屏幕原始像素数据。

设备屏幕尺寸固定为：

```text
400 x 300
```

支持两种上传格式：

| format | 含义 | 文件大小 |
| --- | --- | --- |
| `1bpp` | 黑白 1 bit per pixel | `15000 bytes` |
| `bwry2bpp` 或 `2bpp` | 黑/白/黄/红四色 2 bits per pixel | `30000 bytes` |

如果从 NAS 定时推送普通图片，需要先在 NAS 侧把 JPG/PNG 转成上述 bin 格式，再调用 `/upload`。

## 快速检查服务状态

```bash
curl "http://192.168.110.238/status"
```

成功返回示例：

```json
{
  "status": "ready",
  "mode": "lan",
  "ip": "192.168.110.238",
  "url": "http://192.168.110.238/"
}
```

其中 `mode=lan` 表示当前是局域网 HTTP 服务；`mode=ap` 表示热点传图模式。

## 上传图片

上传 2BP 四色图片：

```bash
curl -X POST \
  "http://192.168.110.238/upload?format=bwry2bpp" \
  -H "Content-Type: application/octet-stream" \
  --data-binary "@/path/to/image_400x300_2bpp.bin"
```

上传 1BP 黑白图片：

```bash
curl -X POST \
  "http://192.168.110.238/upload?format=1bpp" \
  -H "Content-Type: application/octet-stream" \
  --data-binary "@/path/to/image_400x300_1bpp.bin"
```

成功返回示例：

```json
{
  "success": true,
  "id": "ap000000042"
}
```

`id` 由设备分配，格式为 `ap` + 9 位序号。序号存放在 NVS（命名空间 `photos`，键
`next_seq`），跨深睡、重启和断电持续递增，因此同一台设备不会重复使用同一个 id。
客户端应当原样保存返回的 `id`，不要自行推算或复用。

失败常见原因：

| 原因 | 表现 |
| --- | --- |
| 文件大小不对 | 返回 `需要400x300 2bpp四色数据` 或 `需要400x300 1bpp数据` |
| 设备 HTTP 服务未开启 | NAS 无法连接设备 IP |
| IP 变化 | 需要重新读取设备设置页显示的局域网 IP |
| 相册容量满 | 设备保存失败 |

## 查询图片列表

```bash
curl "http://192.168.110.238/photos"
```

返回示例：

```json
{
  "photos": [
    {
      "id": "ap000000042",
      "title": "WiFi四色图片",
      "date": "2026-05-21",
      "location": "WiFi AP",
      "body": "手机 WiFi 传图 · 2 BP 四色",
      "width": 400,
      "height": 300,
      "size": 30000,
      "format": "bwry2bpp"
    }
  ]
}
```

可用字段说明：

| 字段 | 含义 |
| --- | --- |
| `id` | 图片 ID，后续读取、删除、编辑都用它 |
| `title` | 图片标题 |
| `date` | 日期字符串 |
| `location` | 地点 |
| `body` | 描述 |
| `width` / `height` | 图片尺寸 |
| `size` | 原始数据大小 |
| `format` | `1bpp` 或 `bwry2bpp` |

## 下载图片原始数据

```bash
curl \
  "http://192.168.110.238/photo?id=ap000000042" \
  --output image.bin
```

返回内容是该图片保存时的原始 bin 数据。

## 删除图片

```bash
curl -X DELETE \
  "http://192.168.110.238/photo?id=ap000000042"
```

成功返回：

```json
{"success":true}
```

## 更新图片信息

```bash
curl -X POST "http://192.168.110.238/photo/meta" \
  -H "Content-Type: application/json" \
  -d '{
    "id": "ap000000042",
    "title": "每日照片",
    "date": "2026-05-21",
    "location": "NAS",
    "body": "NAS 每日自动推送"
  }'
```

成功返回：

```json
{"success":true}
```

## 调整图片顺序

上移一位：

```bash
curl -X POST "http://192.168.110.238/photos/move" \
  -H "Content-Type: application/json" \
  -d '{"id":"ap000000042","delta":-1}'
```

下移一位：

```bash
curl -X POST "http://192.168.110.238/photos/move" \
  -H "Content-Type: application/json" \
  -d '{"id":"ap000000042","delta":1}'
```

## 设置轮播周期

查询当前轮播设置：

```bash
curl "http://192.168.110.238/settings"
```

返回示例：

```json
{
  "success": true,
  "slideshow_interval": 5,
  "service_running": true,
  "mode": "lan",
  "ip": "192.168.110.238",
  "url": "http://192.168.110.238/"
}
```

设置轮播周期：

```bash
curl -X POST "http://192.168.110.238/settings" \
  -H "Content-Type: application/json" \
  -d '{"slideshow_interval":5}'
```

设备收到请求后会把新周期交给应用主循环统一处理：写入 NVS、刷新设置页显示、并以
当前时刻为起点重新计时。因此响应返回时新周期已被接受，但落盘和重新计时在随后的
一个主循环周期（≤ 250 ms）内完成。新周期从"现在"开始算，不会继承上一个周期已经
走过的时间。

关闭本地 HTTP 服务：

```bash
curl -X POST "http://192.168.110.238/settings" \
  -H "Content-Type: application/json" \
  -d '{"service_enabled":false}'
```

关闭服务、关闭 Wi-Fi 并立即进入省电模式：

```bash
curl -X POST "http://192.168.110.238/settings" \
  -H "Content-Type: application/json" \
  -d '{"service_enabled":false,"wifi_enabled":false,"sleep":true}'
```

`wifi_enabled:false` 会持久化关闭设备的 Wi-Fi 开关（等同于在设置页手动关闭），
而不只是停用当前这次连接；重新上电后 Wi-Fi 仍然是关闭状态，需要在设备设置页重新
打开。

支持值：

| 值 | 含义 |
| --- | --- |
| `0` | 关闭轮播 |
| `5` | 5 分钟 |
| `10` | 10 分钟 |
| `30` | 30 分钟 |

## NAS 定时任务示例

### Python：`tools/bwry`

[`tools/bwry`](../tools/bwry/README.md) 与设备网页、下面的 Node.js 入口默认都使用真机定档的
09k：实测 palette、选择性 LCh 色彩转译、物理色域候选搜索、chroma gate、Yule-Nielsen
补偿和 Sierra-2 hybrid 扩散。Python 入口额外保留完整 A/B、标定、指标和自定义 recipe 能力。
输出格式始终是 400×300 2bpp 30000 字节。

```bash
python3 -m venv .venv-imgtool
.venv-imgtool/bin/pip install -r tools/bwry/requirements.txt

.venv-imgtool/bin/python tools/bwry/bwryctl.py convert input.jpg daily_400x300_2bpp.bin --preset photo
```

也可以让它直接推送，省掉下面的 curl：

```bash
.venv-imgtool/bin/python tools/bwry/bwryctl.py convert input.jpg daily.bin \
  --preset photo --push http://192.168.110.238
```

内容类型不同建议换 preset：照片 `photo`、插画海报 `illustration`、截图文档 `text`。

### Node.js：与设备网页共用 09k 核心

```text
docs/inkscreen_image_converter.js
```

它和设备管理网页使用同一个生成的 09k JavaScript 核心；Node.js 命令行模式依赖 `sharp`
解码和 cover 裁切图片。历史 legacy 算法只作为代码中的显式 A/B 导出保留，不再是默认值：

```bash
npm install sharp
node docs/inkscreen_image_converter.js input.jpg daily_400x300_2bpp.bin bwry2bpp
```

也可以生成黑白 1BP：

```bash
node docs/inkscreen_image_converter.js input.jpg daily_400x300_1bpp.bin 1bpp
```

假设 NAS 已经生成了一个 `daily_400x300_2bpp.bin`，可以用 cron 每天推送一次：

```bash
#!/bin/sh
DEVICE="192.168.110.238"
BIN="/volume1/photo/daily_400x300_2bpp.bin"

curl -fsS -X POST \
  "http://${DEVICE}/upload?format=bwry2bpp" \
  -H "Content-Type: application/octet-stream" \
  --data-binary "@${BIN}"
```

如果希望上传后补充描述，可以先解析返回的 `id`，再调用 `/photo/meta`。例如：

```bash
#!/bin/sh
DEVICE="192.168.110.238"
BIN="/volume1/photo/daily_400x300_2bpp.bin"

RESP=$(curl -fsS -X POST \
  "http://${DEVICE}/upload?format=bwry2bpp" \
  -H "Content-Type: application/octet-stream" \
  --data-binary "@${BIN}")

ID=$(printf "%s" "$RESP" | sed -n 's/.*"id":"\([^"]*\)".*/\1/p')

if [ -n "$ID" ]; then
  TODAY=$(date +%F)
  curl -fsS -X POST "http://${DEVICE}/photo/meta" \
    -H "Content-Type: application/json" \
    -d "{\"id\":\"${ID}\",\"title\":\"每日照片\",\"date\":\"${TODAY}\",\"location\":\"NAS\",\"body\":\"NAS 自动推送\"}"
fi
```

## 推荐后续增强

目前 API 已经可以支持 NAS 定时推送，但如果要让 NAS 直接传 JPG/PNG，还需要新增一个固件端或 NAS 端转换流程。

推荐方案：

1. NAS 侧转换：在 NAS 上用脚本把 JPG/PNG 转为 `400x300 bwry2bpp bin`，再调用 `/upload`。这种方式最省设备内存。
2. 固件端新增 `/upload-image`：设备直接接收 JPG/PNG 并转换。开发更方便，但 ESP32 端内存和解码成本更高。

当前更建议使用方案 1。
