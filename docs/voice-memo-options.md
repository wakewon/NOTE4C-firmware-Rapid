# 设备语音与可选的电脑中转

NOTE4C 的板载麦克风可以离线录音，板载扬声器可以离线回听。启用转写、待办提取或朗读后，设备可通过 Wi-Fi 直连服务商，平时无需打开电脑。首次使用请看 [设备配置、操作与接口格式](deepseek-voice-memos.md)。

板载 ES8311 以 16 kHz 单声道录制 16 位 PCM。30 秒的 WAV 约为 960 KB，和相册共用 8 MiB 的文件分区。ESP32-S3 有 8 MiB PSRAM；通用语音识别和大模型推理交给配置的服务执行。[板级音频配置](../firmware/main/boards/zectrix-s3-epaper-4.2/config.h) · [分区表](../firmware/partitions/v2/16m.csv)

## 在 Mac 或 Windows 运行中转

仓库自带一个小型 Python 中转，支持上传短录音和朗读文本。电脑需有 Python 3.10 或以上、可访问 DeepSeek 的网络，以及自己的 API 密钥。程序只用 Python 标准库。它提供独立的 `/transcribe` 和 `/speak` 路径，适合用电脑上的 WAV 文件试用。设备直连模式的原生接口和配置步骤见 [DeepSeek 指南](deepseek-voice-memos.md)。[中转程序](../server/voice_bridge.py) · [DeepSeek 密钥入口](https://platform.deepseek.com/)

1. 在电脑上准备两个环境变量。`DEEPSEEK_API_KEY` 存云端密钥。`VOICE_BRIDGE_TOKEN` 存你单独生成的配对口令，建议由密码管理器生成 24 个以上随机英文字母和数字。客户端在请求时使用配对口令。
2. 在仓库根目录按下表启动。将示例 IP 换成电脑在 Wi-Fi 详情中显示的 IPv4。只在这台电脑上试用可填 `127.0.0.1`。中转与局域网客户端间使用 HTTP，限可信局域网，电脑到 DeepSeek 的连接使用 HTTPS。
3. 窗口保持打开。其他电脑连到同一网络时，地址为 `http://电脑IP:8787`。按 Ctrl+C 即可停止。程序不保存录音、转写内容或请求日志。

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
