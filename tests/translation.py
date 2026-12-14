"""Run with python tests/translation.py build [--failure] [--both] [--gemma] after a model-enabled build."""
import json
import shutil
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

build = Path(sys.argv[1]).resolve()
failure = "--failure" in sys.argv
both = "--both" in sys.argv
gemma = "--gemma" in sys.argv
cache = dict(line.strip().split("=", 1) for line in
             (build / "CMakeCache.txt").read_text(encoding="utf8").splitlines()
             if ":PATH=" in line or ":FILEPATH=" in line)
model = cache["WHISPERCAPTION_TEST_MODEL:FILEPATH"]
wav = Path(cache["WHISPER_CPP_DIR:PATH"]) / "samples/jfk.wav"
sources = []


class Server(BaseHTTPRequestHandler):
    def do_POST(self):
        assert self.path == "/v1/chat/completions"
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert body["model"] == "mock" and body["stream"] is False
        text = body["messages"][-1]["content"]
        if gemma:
            assert body["chat_template_kwargs"] == {"source_lang_code": "en", "target_lang_code": "ja"}
            assert "Translate the following" not in text
        else:
            assert "into ja" in text and "chat_template_kwargs" not in body
        sources.append(text)
        translated = "翻訳テスト mock-result" if "country" in text else "翻訳テスト"
        reply = {"choices": [{"message": {"content": translated}}]}
        data = b"{}" if failure else json.dumps(reply).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


with ThreadingHTTPServer(("127.0.0.1", 0), Server) as server, tempfile.TemporaryDirectory(dir=build) as tmp:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    work = Path(tmp)
    shutil.copytree(build / "Plugins", work, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.bin"))
    (work / "WhisperCaption.ini").write_text(
        f"[Settings]\nModel={model}\nLanguage=en\nTranslate=1\nTranslateGemma={int(gemma)}\nTranslationModel=mock\n"
        f"TranslationPort={server.server_port}\nShowOriginal={int(both)}\n", encoding="utf-16")
    result = subprocess.run([build / "WhisperCaptionTestHost.exe", wav,
                             "country" if failure else "mock-result", "mock"], cwd=work,
                            stderr=subprocess.PIPE, timeout=1200)
    sys.stderr.buffer.write(result.stderr)
    result.check_returncode()
    assert any("country" in source for source in sources)
    if not failure:
        assert "翻訳テスト".encode() in result.stderr
        history = result.stderr.split(b"history: ", 1)[1]
        assert (b"country" in history) == both
    server.shutdown()
