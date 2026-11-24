"""Offline contract fixture for NOTE4C. Uses synthetic responses and never stores audio."""
import argparse
import io
import json
import math
import re
import struct
import wave
from datetime import date, timedelta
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
            if self.path == "/v1/tools/asr":
                mime = self.headers.get("Content-Type", "")
                msg = BytesParser(policy=policy.default).parsebytes(
                    b"Content-Type: " + mime.encode("ascii") + b"\r\n\r\n" + payload)
                files = list(msg.iter_parts())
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
                self.json({"request_id": "local-mock", "text": "明天下午三点做语音联调自检。",
                           "duration_ms": len(samples) * 1000 // 32000})
            elif self.path == "/chat/completions":
                q = json.loads(payload)
                if (q["messages"][-1]["role"] != "user" or not q["messages"][-1]["content"]
                        or q["response_format"]["type"] != "json_object" or q["stream"]):
                    raise ValueError("invalid extraction request")
                reference = re.search(r"本条录音日期：([0-9]{4}-[0-9]{2}-[0-9]{2})", q["messages"][0]["content"])
                if not reference:
                    raise ValueError("recording date missing")
                tomorrow = date.fromisoformat(reference[1]) + timedelta(days=1)
                scenario = self.server.scenarios[min(self.server.turn,len(self.server.scenarios)-1)]
                self.server.turn += 1
                answer = {"status": "ready","title": "语音联调自检","date": tomorrow.isoformat(),"time": "15:00"}
                if scenario == "clarify":
                    answer = {"status": "clarify"}
                if scenario == "invalid":
                    answer["date"] = "2026-02-30"
                print("CHAT returned", scenario, flush=True)
                self.json({"choices":[{"index": 0,"finish_reason": "stop","message":{
                    "role": "assistant","content": json.dumps(answer, ensure_ascii=False)}}]})
            elif self.path == "/v1/tools/tts":
                q = json.loads(payload)
                if q["format"] != "pcm" or not q["text"].strip():
                    raise ValueError("invalid TTS request")
                tone = b"".join(struct.pack("<h",int(400*math.sin(2*math.pi*220*t/24_000)))
                                for t in range(7200))
                print("TTS returned 300 ms of synthetic PCM16 at 24 kHz",flush=True)
                self.respond("audio/pcm",tone)
            else:
                self.send_error(404)
        except (KeyError,ValueError,IndexError,TypeError,wave.Error) as error:
            print("contract error:", type(error).__name__,flush=True)
            self.send_error(400)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="127.0.0.1",help="Computer's reachable LAN IPv4 address")
    parser.add_argument("--port", type=int, default=18787)
    parser.add_argument("--scenarios", nargs="+", choices=("ready","invalid","clarify"), default=["ready"])
    args = parser.parse_args()
    with HTTPServer((args.bind,args.port), Mock) as server:
        server.turn = 0
        server.scenarios = args.scenarios
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
