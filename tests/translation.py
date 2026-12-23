"""Run with python tests/translation.py build [--failure] [--both] [--gemma | --plamo] [--launch] after a model-enabled build.

--gemma writes TranslateGemma=1 as earlier versions did, which still means TranslationFormat=translategemma.

Use --cancel --gemma alone to switch translation off during a slow request.

--launch lets the plugin start this script as its llama-server (--serve mode), and
checks the command line it gets and that the server is gone when the plugin stops.
With --failure as well, the server exits at once, and the captions stay untranslated.
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

failure = "--failure" in sys.argv
both = "--both" in sys.argv
gemma = "--gemma" in sys.argv
plamo = "--plamo" in sys.argv
launch = "--launch" in sys.argv
cancel = "--cancel" in sys.argv
LOG = "WHISPERCAPTION_MOCK_LOG"


def handler(record, started=0.0, record_error=None):
    class Server(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def reply(self, status, data):
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            try:
                # Like llama-server while it loads the model.
                assert self.path == "/health", f"unexpected GET path: {self.path}"
                loading = time.monotonic() - started < 1.0
                self.reply(503 if loading else 200, b'{"status":"loading model"}' if loading else b'{"status":"ok"}')
            except BaseException as exc:
                if record_error is not None:
                    record_error(repr(exc))
                raise

        def do_POST(self):
            try:
                assert self.path == "/v1/chat/completions", f"unexpected POST path: {self.path}"
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                assert body["model"] == "mock" and body["stream"] is False, f"bad body: {body}"
                text = body["messages"][-1]["content"]
                if gemma:
                    assert body["chat_template_kwargs"] == {"source_lang_code": "en", "target_lang_code": "ja"}
                    assert "Translate the following" not in text
                elif plamo:
                    assert body["chat_template_kwargs"] == {"source_lang": "en", "target_lang": "ja"}
                    assert "Translate the following" not in text
                else:
                    assert "into ja" in text and "chat_template_kwargs" not in body
                record(text)
                if cancel:
                    time.sleep(4)
                translated = "翻訳テスト mock-result" if "country" in text else "翻訳テスト"
                reply = {"choices": [{"message": {"content": translated}}]}
                try:
                    self.reply(200, b"{}" if failure else json.dumps(reply).encode())
                except ConnectionError:
                    if not cancel:
                        raise
                    # The plugin canceled the request and closed the connection, as it should.
            except BaseException as exc:
                if record_error is not None:
                    record_error(repr(exc))
                raise
    return Server


def serve(argv):
    """Started by the plugin: script --serve [flags] -m model --host h --port p --alias a."""
    log = Path(os.environ[LOG])

    def record(entry):
        with log.open("a", encoding="utf8") as file:
            file.write(json.dumps(entry, ensure_ascii=False) + "\n")

    record({"argv": argv})
    if failure:
        sys.exit(1)  # As llama-server does with a model it cannot load.
    option = lambda name: argv[argv.index(name) + 1]
    handle = handler(lambda source: record({"source": source}), time.monotonic(),
                     lambda err: record({"error": err}))
    with ThreadingHTTPServer((option("--host"), int(option("--port"))), handle) as server:
        server.serve_forever()


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def listening(port):
    with socket.socket() as s:
        s.settimeout(1)
        return s.connect_ex(("127.0.0.1", port)) == 0


def main():
    build = Path(sys.argv[1]).resolve()
    cache = dict(line.strip().split("=", 1) for line in
                 (build / "CMakeCache.txt").read_text(encoding="utf8").splitlines()
                 if ":PATH=" in line or ":FILEPATH=" in line)
    model = cache["WHISPERCAPTION_TEST_MODEL:FILEPATH"]
    wav = Path(cache["WHISPER_CPP_DIR:PATH"]) / "samples/jfk.wav"
    sources = []
    errors = []
    lock = threading.Lock()

    def record_source(text):
        with lock:
            sources.append(text)

    def record_error(err):
        with lock:
            errors.append(err)

    with tempfile.TemporaryDirectory(dir=build) as tmp:
        work = Path(tmp)
        shutil.copytree(build / "Plugins", work, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.bin"))
        format = "TranslationFormat=plamo\n" if plamo else f"TranslateGemma={int(gemma)}\n"
        settings = (f"[Settings]\nModel={model}\nLanguage=en\nTranslate=1\n{format}"
                    f"TranslationModel=mock\nShowOriginal={int(both)}\n")
        env = dict(os.environ)
        server = None
        if launch:
            port = free_port()
            log = work / "mock.log"
            env[LOG] = str(log)
            flags = " ".join(flag for flag in ("--failure", "--both", "--gemma", "--plamo", "--cancel") if flag in sys.argv)
            # The script path is quoted in ServerArgs, as a user would quote a path with spaces.
            settings += (f"TranslationPort={port}\nTranslationServer={sys.executable}\n"
                         f"TranslationServerModel={model}\n"
                         f'TranslationServerArgs=-u "{Path(__file__).resolve()}" --serve {flags}\n')
        else:
            server = ThreadingHTTPServer(("127.0.0.1", 0), handler(record_source, record_error=record_error))
            threading.Thread(target=server.serve_forever, daemon=True).start()
            port = server.server_port
            settings += f"TranslationPort={port}\n"
        (work / "WhisperCaption.ini").write_text(settings, encoding="utf-16")
        try:
            result = subprocess.run([build / "WhisperCaptionTestHost.exe", wav,
                                     "country" if failure else "mock-result", "mock-cancel" if cancel else "mock"],
                                    cwd=work, env=env,
                                    stderr=subprocess.PIPE, timeout=1200)
            sys.stderr.buffer.write(result.stderr)
        finally:
            if server:
                server.shutdown()
                server.server_close()
        result.check_returncode()
        if launch:
            entries = [json.loads(line) for line in log.read_text(encoding="utf8").splitlines()]
            errors.extend(entry["error"] for entry in entries if "error" in entry)
            sources = [entry["source"] for entry in entries if "source" in entry]
        assert not errors, f"HTTP handler errors: {errors}"
        if cancel:
            assert sources and "翻訳テスト".encode() not in result.stderr
            assert sources[0].split("\n\n")[-1].encode() in result.stderr
            return
        if launch:
            argv = entries[0]["argv"]
            sys.stderr.write(f"server argv: {argv}\n")
            assert argv[argv.index("-m") + 1] == model
            assert argv[argv.index("--host") + 1] == "127.0.0.1"
            assert argv[argv.index("--port") + 1] == str(port)
            assert argv[argv.index("--alias") + 1] == "mock"
            if not failure:
                # Stopped by the 翻訳 check box, then started again.
                assert sum("argv" in entry for entry in entries) == 2
            # The plugin stopped the server when it was disabled.
            assert not listening(port), "llama-server is still running"
        if launch and failure:
            assert not sources  # The host checked the 翻訳失敗 status and the untranslated history.
        else:
            assert any("country" in source for source in sources)
        if not failure:
            assert "翻訳テスト".encode() in result.stderr
            # The history spans several lines when the model commits phrase by phrase.
            history = result.stderr.split(b"history: ", 1)[1].split(b"history after switching off", 1)[0]
            assert (b"country" in history) == both


if __name__ == "__main__":
    if "--serve" in sys.argv:
        serve(sys.argv[sys.argv.index("--serve") + 1:])
    else:
        main()
