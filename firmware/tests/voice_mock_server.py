"""Offline contract fixture for NOTE4C. Uses synthetic responses and never stores audio."""
import argparse
import io
import json
import math
import re
import struct
import wave
from datetime import date, datetime, timedelta
from email import policy
from email.parser import BytesParser
from http.server import BaseHTTPRequestHandler, HTTPServer


class Mock(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, mime, data):
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def json(self, obj):
        self.respond("application/json", json.dumps(obj, ensure_ascii=False).encode())

    def do_POST(self):
        try:
            if "Authorization" in self.headers:
                raise ValueError("mock must be keyless")
            n = int(self.headers.get("Content-Length", "0"))
            if not 0 < n < 1_050_000:
                raise ValueError("bad request size")
            payload = self.rfile.read(n)
            if self.path in ("/v1/tools/asr", "/v1/audio/transcriptions", "/audio/transcriptions"):
                mime = self.headers.get("Content-Type", "")
                msg = BytesParser(policy=policy.default).parsebytes(
                    b"Content-Type: " + mime.encode("ascii") + b"\r\n\r\n" + payload)
                files = list(msg.iter_parts())
                if self.path.endswith("/audio/transcriptions"):
                    models = [p for p in files if p.get_param("name", header="Content-Disposition") == "model"]
                    if len(models) != 1 or not models[0].get_content().strip():
                        raise ValueError("expected transcription model")
                    files.remove(models[0])
                if len(files) != 1 or files[0].get_param("name", header="Content-Disposition") != "file":
                    raise ValueError("missing WAV part")
                with wave.open(io.BytesIO(files[0].get_payload(decode=True))) as w:
                    if (w.getnchannels(), w.getsampwidth(), w.getframerate()) != (1, 2, 16000):
                        raise ValueError("wrong audio format")
                    samples = w.readframes(w.getnframes())
                    if not 0 < len(samples) <= 960000 or len(samples) != w.getnframes()*2:
                        raise ValueError("invalid recording length")
                    levels = (value for (value,) in struct.iter_unpack("<h", samples))
                    first = next(levels)
                    varying = any(value != first for value in levels)
                    print(f"ASR received {w.getnframes()} PCM16 samples, varying={varying}", flush=True)
                scenario = self.server.current_scenario()
                text = {
                    "overnight": "明晚十点到后天早上六点值班，凌晨两点巡检。",
                    "soon": "两分钟后做语音联调自检。",
                    "done": "第一项已经做完了。",
                    "delete": "删除语音联调自检。",
                }.get(scenario, "明天下午三点做语音联调自检。")
                if scenario == "delete":
                    self.server.turn += 1  # Named deletion is resolved by the device after ASR.
                self.json({"request_id": "local-mock", "text": text,
                           "duration_ms": len(samples) * 1000 // 32000})
            elif self.path in ("/chat/completions", "/v1/chat/completions"):
                q = json.loads(payload)
                if (q["messages"][-1]["role"] != "user" or not q["messages"][-1]["content"]
                        or q["response_format"]["type"] != "json_object" or q["stream"]):
                    raise ValueError("invalid extraction request")
                reference = re.search(r"本条录音日期：([0-9]{4}-[0-9]{2}-[0-9]{2})", q["messages"][0]["content"])
                if not reference:
                    raise ValueError("recording date missing")
                tomorrow = date.fromisoformat(reference[1]) + timedelta(days=1)
                scenario = self.server.current_scenario()
                self.server.turn += 1
                item = {"title": "语音联调自检", "date": tomorrow.isoformat(), "time": "15:00",
                        "end_date": None, "end_time": None}
                answer = {"status": "ready", "items": [item]}
                if scenario == "clarify":
                    answer = {"status": "clarify"}
                elif scenario == "done":
                    # Completes the first unfinished item listed for the day,
                    # or asks again when the device listed none.
                    listed = "当日未完成事项：1." in q["messages"][0]["content"]
                    answer = {"status": "done", "done": [1]} if listed else {"status": "clarify"}
                elif scenario == "invalid":
                    item["date"] = "2026-02-30"
                elif scenario == "overnight":
                    end_day = (tomorrow + timedelta(days=1)).isoformat()
                    item.update(title="语音联调值班", time="22:00", end_date=end_day, end_time="06:00")
                    answer["items"].append({"title": "语音联调巡检", "date": end_day, "time": "02:00",
                                            "end_date": None, "end_time": None})
                elif scenario == "soon":
                    clock = re.search(r"\(星期[1-7]\) (\d{2}:\d{2})", q["messages"][0]["content"])
                    if not clock:
                        raise ValueError("recording time missing")
                    due = datetime.fromisoformat(reference[1] + "T" + clock[1]) + timedelta(minutes=2)
                    item.update(date=due.date().isoformat(), time=due.strftime("%H:%M"))
                content = json.dumps(answer, ensure_ascii=False)
                if scenario == "wrapped":
                    # Deliberate model-output noise: an object trailing comma, a
                    # Markdown fence and prose. The outer HTTP JSON stays valid.
                    content = "已整理为以下事项。\n```json\n" + content[:-1] + ",}\n```"
                elif scenario == "ambiguous":
                    alternate = dict(item, date=(tomorrow + timedelta(days=1)).isoformat())
                    other = {"status": "ready", "items": [alternate]}
                    content += "\n" + json.dumps(other, ensure_ascii=False)
                print("CHAT returned", scenario, flush=True)
                self.json({"choices": [{"index": 0, "finish_reason": "stop", "message": {
                    "role": "assistant", "content": content}}]})
            elif self.path in ("/v1/tools/tts", "/v1/audio/speech", "/audio/speech"):
                q = json.loads(payload)
                if self.path.endswith("/audio/speech"):
                    valid = q.get("model") and q.get("voice") and q.get("input") and q.get("response_format") == "pcm"
                else:
                    valid = q.get("format") == "pcm" and q.get("text", "").strip()
                if not valid:
                    raise ValueError("invalid TTS request")
                if self.server.tts_failures > 0:
                    self.server.tts_failures -= 1
                    self.send_error(503)
                    return
                tone = b"".join(struct.pack("<h",int(400*math.sin(2*math.pi*220*t/24_000)))
                                for t in range(7200))
                print("TTS returned 300 ms of synthetic PCM16 at 24 kHz",flush=True)
                self.respond("audio/pcm",tone)
            else:
                self.send_error(404)
        except (KeyError,ValueError,IndexError,TypeError,wave.Error) as error:
            print("contract error:", type(error).__name__,flush=True)
            self.send_error(400)


class ScenarioServer(HTTPServer):
    def current_scenario(self):
        return self.scenarios[min(self.turn, len(self.scenarios) - 1)]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="127.0.0.1",help="Computer's reachable LAN IPv4 address")
    parser.add_argument("--port", type=int, default=18787)
    parser.add_argument("--scenarios", nargs="+", choices=("ready", "invalid", "clarify", "overnight", "soon", "wrapped", "ambiguous", "done", "delete"), default=["ready"])
    parser.add_argument("--tts-failures", type=int, default=0, help="Return HTTP 503 for the first N synthesis requests")
    args = parser.parse_args()
    with ScenarioServer((args.bind, args.port), Mock) as server:
        server.turn = 0
        server.scenarios = args.scenarios
        server.tts_failures = args.tts_failures
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
