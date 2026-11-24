"""A personal LAN bridge for NOTE4C voice memos. Python 3.10+, standard library only."""

import argparse
import array
import hmac
import http.client
import io
import ipaddress
import json
import os
import secrets
import sys
import wave
from http.server import BaseHTTPRequestHandler, HTTPServer

TIMEOUT = 30
MAX_WAV = 4 * 1024 * 1024
MAX_PCM = 24_000 * 2 * 120
MAX_TRANSCRIPT = 64 * 1024


class BridgeError(Exception):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status


def validate_wav(data):
    try:
        with wave.open(io.BytesIO(data), "rb") as recording:
            frames = recording.getnframes()
            if (recording.getnchannels(), recording.getsampwidth(), recording.getframerate(),
                    recording.getcomptype()) != (1, 2, 16_000, "NONE"):
                raise BridgeError(422, "Expected a mono 16 kHz, 16-bit PCM WAV file")
            if not 0 < frames <= 120 * 16_000:
                raise BridgeError(422, "Recording must be between one sample and 120 seconds")
            if len(recording.readframes(frames)) != frames * 2:
                raise BridgeError(422, "Incomplete WAV audio")
    except (EOFError, OSError, ValueError, RuntimeError, wave.Error):
        raise BridgeError(422, "Invalid WAV file") from None


def pcm_at_16k(pcm):
    # Each 16 kHz sample covers 1.5 input samples. Average by overlap area.
    samples = array.array("h")
    samples.frombytes(pcm)
    if sys.byteorder != "little":
        samples.byteswap()
    output = array.array("h")
    for i in range(0, len(samples) - 1, 3):
        a, b = samples[i], samples[i + 1]
        output.append((2 * a + b) // 3)
        if i + 2 < len(samples):
            output.append((b + 2 * samples[i + 2]) // 3)
    if sys.byteorder != "little":
        output.byteswap()
    return output.tobytes()


def deepseek(key, path, body, content_type, expected_type, limit):
    connection = http.client.HTTPSConnection("api.deepseek.com", timeout=TIMEOUT)
    try:
        connection.request("POST", path, body=body, headers={
            "Authorization": "Bearer " + key, "Content-Type": content_type,
        })
        response = connection.getresponse()
        if response.status != 200:
            status = {400: 422, 413: 413, 429: 429, 503: 503, 504: 504}.get(response.status, 502)
            raise BridgeError(status, f"Speech provider returned HTTP {response.status}")
        if response.headers.get_content_type() != expected_type:
            raise BridgeError(502, "Unexpected speech provider response type")
        data = response.read(limit + 1)
        if len(data) > limit or response.length not in (None, 0):
            raise BridgeError(502, "Speech provider response too large or incomplete")
        return data
    except TimeoutError:
        raise BridgeError(504, "Speech provider timed out") from None
    except (OSError, http.client.HTTPException):
        raise BridgeError(502, "Speech provider connection failed") from None
    finally:
        connection.close()


class Handler(BaseHTTPRequestHandler):
    timeout = TIMEOUT

    def log_message(self, *args):
        # HTTP paths, headers, transcripts and audio never go into access logs.
        pass

    def handle(self):
        try:
            super().handle()
        except (ConnectionError, TimeoutError):
            # A board can drop Wi-Fi while the response is being written.
            pass

    def reply(self, status, content_type, body):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def send_error(self, code, message=None, explain=None):
        # Include only known service messages, never echo arbitrary HTTP input.
        self.reply(code, "application/json", json.dumps({"error": "Invalid HTTP request or method"}).encode())

    def read_body(self, expected_type, limit):
        if self.headers.get_content_type() != expected_type:
            raise BridgeError(415, f"Expected {expected_type}")
        lengths = self.headers.get_all("Content-Length", [])
        if self.headers.get("Transfer-Encoding") or len(lengths) != 1:
            raise BridgeError(411, "Supply a single Content-Length")
        raw = lengths[0]
        if not raw.isascii() or not raw.isdecimal() or len(raw) > 12:
            raise BridgeError(400, "Invalid Content-Length")
        size = int(raw)
        if size > limit:
            raise BridgeError(413, "Request too large")
        data = self.rfile.read(size)
        if len(data) != size:
            raise BridgeError(400, "Incomplete request body")
        return data

    def do_POST(self):
        try:
            auth = self.headers.get_all("Authorization", [])
            if len(auth) != 1 or not hmac.compare_digest(auth[0].encode("latin-1"), self.server.auth):
                raise BridgeError(401, "Invalid pairing token")
            if self.path == "/transcribe":
                self.transcribe()
            elif self.path == "/speak":
                self.speak()
            else:
                raise BridgeError(404, "Unknown endpoint")
        except BridgeError as exc:
            self.reply(exc.status, "application/json", json.dumps({"error": str(exc)}).encode())
        except TimeoutError:
            self.reply(408, "application/json", b'{"error":"Client timed out"}')

    def transcribe(self):
        wav = self.read_body("audio/wav", MAX_WAV)
        validate_wav(wav)
        boundary = secrets.token_hex(24)
        prefix = (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; '
                  'filename="memo.wav"\r\nContent-Type: audio/wav\r\n\r\n').encode()
        body = prefix + wav + f"\r\n--{boundary}--\r\n".encode()
        data = deepseek(self.server.key, "/v1/tools/asr", body,
                        f"multipart/form-data; boundary={boundary}", "application/json", MAX_TRANSCRIPT)
        try:
            result = json.loads(data)
        except (ValueError, RecursionError):
            raise BridgeError(502, "Invalid speech provider JSON") from None
        if not isinstance(result, dict) or not isinstance(result.get("text"), str):
            raise BridgeError(502, "Missing transcript")
        try:
            transcript = json.dumps({"text": result["text"]}, ensure_ascii=False).encode("utf-8")
        except UnicodeEncodeError:
            raise BridgeError(502, "Invalid transcript encoding") from None
        self.reply(200, "application/json; charset=utf-8", transcript)

    def speak(self):
        body = self.read_body("application/json", 8 * 1024)
        try:
            options = json.loads(body.decode("utf-8"))
        except (ValueError, RecursionError):
            raise BridgeError(400, "Expected a UTF-8 JSON object") from None
        if not isinstance(options, dict):
            raise BridgeError(400, "Expected a JSON object")
        text = options.get("text")
        rate = options.get("sample_rate", 16_000)
        if not isinstance(text, str) or not text.strip() or len(text) > 400:
            raise BridgeError(422, "Supply 1 to 400 characters of text")
        if type(rate) is not int or rate not in (16_000, 24_000):
            raise BridgeError(422, "sample_rate must be 16000 or 24000")
        request = json.dumps({"text": text, "format": "pcm"}).encode()
        pcm = deepseek(self.server.key, "/v1/tools/tts", request, "application/json", "audio/pcm", MAX_PCM)
        if len(pcm) < (4 if rate == 16_000 else 2) or len(pcm) % 2:
            raise BridgeError(502, "Invalid speech provider PCM")
        if rate == 16_000:
            pcm = pcm_at_16k(pcm)
        self.reply(200, f"audio/pcm; rate={rate}; channels=1; format=s16le", pcm)


def main():
    parser = argparse.ArgumentParser(description="NOTE4C 局域网语音中转，使用 DeepSeek ASR/TTS。")
    parser.add_argument("--bind", required=True, help="电脑的局域网 IPv4 地址，或 127.0.0.1")
    parser.add_argument("--port", type=int, default=8787)
    args = parser.parse_args()
    try:
        address = ipaddress.IPv4Address(args.bind)
    except ValueError:
        parser.error("--bind 需要一个具体的本机 IPv4 地址")
    if address.is_unspecified or address.is_multicast or address.is_reserved or not address.is_private:
        parser.error("--bind 需要本机的局域网或回环地址")
    if not 1 <= args.port <= 65535:
        parser.error("端口范围为 1 到 65535")
    key = os.environ.get("DEEPSEEK_API_KEY", "")
    token = os.environ.get("VOICE_BRIDGE_TOKEN", "")
    if not key.isascii() or not key.isprintable() or not key or any(c.isspace() for c in key):
        parser.error("请设置电脑环境变量 DEEPSEEK_API_KEY")
    if not token.isascii() or not token.isprintable() or len(token) < 16 or any(c.isspace() for c in token):
        parser.error("请设置 VOICE_BRIDGE_TOKEN 为至少 16 位的独立配对口令（ASCII，无空格）")
    if token == key:
        parser.error("配对口令和云服务密钥必须分别设置")
    try:
        with HTTPServer((str(address), args.port), Handler) as server:
            server.key = key
            server.auth = ("Bearer " + token).encode()
            print(f"NOTE4C 语音中转已启动 http://{address}:{args.port}  按 Ctrl+C 退出", flush=True)
            server.serve_forever()
    except KeyboardInterrupt:
        pass
    except OSError as exc:
        parser.exit(1, f"中转启动或运行失败：{exc.strerror}\n")


if __name__ == "__main__":
    main()
