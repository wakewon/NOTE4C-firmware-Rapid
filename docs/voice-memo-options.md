# NOTE4C 语音备忘与语音待办

建议先做**按键录音、离线保存、随时回听**。想让日历出现“明天下午三点取快递”，再把录音转成文字，在屏上核对为“11 月 25 日 15:00　取快递”后保存。单纯记住一句话只需要录音，逐字转写只需要语音识别；理解自由表达、提取日期和标题时才值得加语言模型。

## 这台设备能做什么

实机启动记录为 ESP32-S3、8 MiB PSRAM。固件使用 16 MiB Flash 分区表，其中 8 MiB 文件区与相册、待办共用。板载 ES8311 支持 16 kHz、单声道、16 位录音和播放。用原始 PCM 保存，30 秒音频是 960,000 字节，另加很小的 WAV 文件头。已有 Opus 编解码可供后续压缩使用，上传为 Ogg Opus 还需把编码帧封装成文件。[板级音频配置](../firmware/main/boards/zectrix-s3-epaper-4.2/config.h) · [音频服务](../firmware/main/audio/audio_service.cc) · [分区表](../firmware/partitions/v2/16m.csv)

| 方案 | 平时怎么用 | 需要什么 |
| --- | --- | --- |
| 纯离线录音 | 出门按键录一条，松开保存；在设备回听，回家可从管理页导出 | 设备本身即可，免密钥。需要新增备忘列表、录音存储和导出 |
| 设备通过 Wi-Fi 直连云 | 接入有互联网的 Wi-Fi 或手机热点，录完直接获取文字 | 家里电脑可以关机。需要可信 HTTPS 连接、云端 API 凭据和对应的音频接口 |
| 局域网 Python 中转 | 设备把录音交给同一网络的 Mac 或 Windows 电脑。随附工具可转交 DeepSeek；希望声音留在家中，可另外接入电脑上的多语言 Whisper 模型 | 只在同步时需要电脑开机。调用云端需要服务商密钥；本地识别在模型下载后可断开互联网 |

板上也可以增加“下一页”“完成”这种预设口令。乐鑫 MultiNet 支持离线识别指定命令。对于任意中文姓名、地点和长句，建议在电脑或云端转写。以 whisper.cpp 官方列出的未量化 tiny 模型为例，光模型文件便需 75 MiB。[乐鑫离线口令](https://docs.espressif.com/projects/esp-sr/en/latest/esp32s3/speech_command_recognition/README.html) · [whisper.cpp 模型与平台支持](https://github.com/ggml-org/whisper.cpp)

## 选哪个语音接口

- **DeepSeek** 已提供独立的语音转文字接口。向 `POST /v1/tools/asr` 提交完整的 16 位 PCM WAV 或 Ogg Opus，即可收到文字，支持中文和粤语。单段上限为 120 秒、8 MiB，按音频时长计费。板子的 16 kHz 单声道 WAV 可以直接用。要整理成待办，再将文字交给聊天接口；需要朗读回复时才调用语音合成。[DeepSeek 语音识别](https://api-docs.deepseek.com/guides/asr/) · [聊天接口](https://api-docs.deepseek.com/api/create-chat-completion/) · [语音合成](https://api-docs.deepseek.com/api/tts/)
- **OpenAI** 的文件转写使用 `POST /v1/audio/transcriptions`，官方当前推荐 `gpt-transcribe`，支持 WAV。接其他标称“OpenAI 兼容”的服务时，要分别核对转写地址、可用的音频模型和凭据。直连方案会把调用凭据交给终端，适合个人原型；多人使用时，将长期密钥保存在中转服务，给设备单独配对。[OpenAI 文件转写](https://developers.openai.com/api/docs/guides/speech-to-text) · [API 密钥管理](https://help.openai.com/en/articles/5112595-best-practices-for-api-key-safety)

## 设备网页可以怎样配置

「网页管理 → 语音」可以设计成两个选项。选「直连云端」时填写服务商、HTTPS 基础地址、聊天模型和 API 密钥，另选语音识别与朗读接口。DeepSeek 预设可以自动带出两条语音路径；自定义 OpenAI 兼容服务需分别填写转写模型、朗读模型及声音。选「局域网电脑」时只填写电脑地址和设备配对口令。

当前管理网页使用 HTTP。若增加云密钥设置，建议在设备上实体确认、通过受保护的配对连接录入，仅允许重置密钥，读取设置和日志都不回传原值。电脑中转方案可以把长期云密钥始终留在电脑。现有固件尚未提供上述语音设置页。

DeepSeek 的朗读接口可分块返回 24 kHz、单声道、有符号 16 位 PCM。设备原有播放链为 16 kHz，直连版本需要在播放前转换采样率，随附的 Python 中转已提供这个转换。[DeepSeek 朗读接口](https://api-docs.deepseek.com/api/tts/)

## 在 Mac 或 Windows 运行中转

仓库自带一个小型 Python 中转，支持上传短录音和朗读文本。电脑需有 Python 3.10 或以上、可访问 DeepSeek 的网络，以及自己的 API 密钥。程序只用 Python 标准库。设备端的录音列表、上传和播放客户端仍需开发，现在可用电脑上的 WAV 文件试用。[中转程序](../server/voice_bridge.py) · [DeepSeek 密钥入口](https://platform.deepseek.com/)

1. 在电脑上准备两个环境变量。`DEEPSEEK_API_KEY` 存云端密钥。`VOICE_BRIDGE_TOKEN` 存你单独生成的配对口令，建议由密码管理器生成 24 个以上随机英文字母和数字。以后设备只填配对口令。
2. 在仓库根目录按下表启动。将示例 IP 换成电脑在 Wi-Fi 详情中显示的 IPv4。只在这台电脑上试用可填 `127.0.0.1`。中转与设备间使用 HTTP，限可信局域网，电脑到 DeepSeek 的连接使用 HTTPS。
3. 窗口保持打开。设备或其他电脑连到同一网络时，地址为 `http://电脑IP:8787`。按 Ctrl+C 即可停止。程序不保存录音、转写内容或请求日志。

| 系统 | 设置和启动 |
| --- | --- |
| macOS，默认 zsh | 在终端分别运行下方四行，提示时输入两个值 |
| Windows，PowerShell | 在开始菜单搜索“编辑账户的环境变量”，新增上面两个用户变量。打开新的 PowerShell，在仓库根目录运行 `py -3 server/voice_bridge.py --bind 192.168.1.20` |

```zsh
read -rs 'DEEPSEEK_API_KEY?DeepSeek API key: '; echo
read -rs 'VOICE_BRIDGE_TOKEN?配对口令: '; echo
export DEEPSEEK_API_KEY VOICE_BRIDGE_TOKEN
python3 server/voice_bridge.py --bind 192.168.1.20
```

**试转写。** 准备一段同意发给云端的 `memo.wav`，格式为 16 kHz、单声道、16 位 PCM，最长 120 秒，文件上限 4 MiB。以下请求会使用你的 DeepSeek 账户，成功时返回 `{"text":"识别出的内容"}`。另开终端，macOS 先再次执行上面的配对口令输入行。Windows 新终端会读到已设置的用户变量。

```zsh
# macOS
curl -fsS -H "Authorization: Bearer $VOICE_BRIDGE_TOKEN" -H 'Content-Type: audio/wav' --data-binary @memo.wav http://192.168.1.20:8787/transcribe
```

```powershell
# Windows
$headers = @{Authorization = "Bearer $env:VOICE_BRIDGE_TOKEN"}
Invoke-RestMethod -Uri 'http://192.168.1.20:8787/transcribe' -Method Post -Headers $headers -ContentType 'audio/wav' -InFile 'memo.wav'
```

**试朗读。** 向 `/speak` 发送不超过 400 字符的文本。返回无文件头的单声道小端 PCM，每个样本 16 位。默认 16 kHz 适配本板，也可选 24 kHz 保留云端原采样率。以下命令生成 `reply.pcm`。通信错误返回带 `error` 的 JSON。[DeepSeek 语音合成格式](https://api-docs.deepseek.com/guides/tts/)

```zsh
# macOS
curl -fsS -H "Authorization: Bearer $VOICE_BRIDGE_TOKEN" -H 'Content-Type: application/json' --data '{"text":"下午三点取快递","sample_rate":16000}' http://192.168.1.20:8787/speak -o reply.pcm
```

```powershell
# Windows，沿用上面定义的 $headers
$body = [Text.Encoding]::UTF8.GetBytes('{"text":"下午三点取快递","sample_rate":16000}')
Invoke-WebRequest -Uri 'http://192.168.1.20:8787/speak' -Method Post -Headers $headers -ContentType 'application/json' -Body $body -OutFile 'reply.pcm'
```

要在电脑上试听，可为默认 16 kHz 音频加上 WAV 文件头，再双击 `reply.wav`。Windows 将开头的 `python3` 换成 `py -3`，若请求了 24 kHz，请将命令里的 `16000` 换成 `24000`。

```sh
python3 -c "import wave,pathlib; f=wave.open('reply.wav','wb'); f.setparams((1,2,16000,0,'NONE','')); f.writeframes(pathlib.Path('reply.pcm').read_bytes()); f.close()"
```

## 固件接入建议

第一版可以从日视图菜单进入“录一条”，限制每段 30 秒，录音前检查文件区余量。松开后先保存原音，关麦克风；只有选择“转成待办”或批量同步才开 Wi-Fi。断网时保留待处理录音，重试沿用同一条记录。“明天”按**录音当天**的 UTC+8 日期解释，几天后才同步也能核对原意。
