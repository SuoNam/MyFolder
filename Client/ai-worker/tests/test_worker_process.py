import asyncio
import json
import os
from pathlib import Path
import sys
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from test_flow import finish

SCRIPT = Path(__file__).resolve().parents[1] / "worker.py"


class WorkerProcessTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.decisions = []
        self.requests = []
        self.slow = False
        owner = self
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_): pass
            def do_POST(self):
                owner.requests.append(json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0")))))
                if owner.slow: time.sleep(3)
                decision = owner.decisions.pop(0) if owner.decisions else finish()
                data = json.dumps({"choices": [{"message": {"content": json.dumps(decision)}}], "usage": {"total_tokens": 100}}).encode()
                try:
                    self.send_response(200); self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(data)
                except (BrokenPipeError, ConnectionResetError): pass
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True); self.thread.start()
        command = [os.environ["MYFOLDER_TEST_WORKER"]] if os.environ.get("MYFOLDER_TEST_WORKER") else [sys.executable, "-s", "-u", str(SCRIPT)]
        self.process = await asyncio.create_subprocess_exec(*command,
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
            env={key: value for key, value in os.environ.items() if not key.startswith(("LANGCHAIN_", "LANGSMITH_", "LANGGRAPH_", "PYTHONPATH"))})
        ready = await self.read()
        self.assertEqual(ready["type"], "worker.ready")

    async def asyncTearDown(self):
        if self.process.returncode is None:
            try:
                await self.send("worker.shutdown", "")
                await asyncio.wait_for(self.process.wait(), 5)
            except (TimeoutError, BrokenPipeError, ConnectionResetError):
                self.process.kill(); await self.process.wait()
        self.server.shutdown(); self.server.server_close(); self.thread.join(timeout=2)

    async def read(self):
        raw = await asyncio.wait_for(self.process.stdout.readline(), 15)
        self.assertTrue(raw, "worker exited before responding")
        self.assertLessEqual(len(raw), 256 * 1024 + 1)
        return json.loads(raw)

    async def send(self, kind, job_id="job-A", payload=None, correlation=None):
        frame = {"protocolVersion": 1, "type": kind, "jobId": job_id, "payload": payload or {}}
        if correlation: frame["correlationId"] = correlation
        self.process.stdin.write(json.dumps(frame).encode() + b"\n"); await self.process.stdin.drain()

    def job(self, kind="EXPLORE"):
        return {"kind": kind, "software": {"softwareId": "software-A", "name": "Example"}, "shareToolOutput": True,
            "model": {"baseUrl": f"http://127.0.0.1:{self.server.server_port}/v1", "model": "local-mock", "apiKey": "test-only-not-a-real-key"}}

    async def test_real_worker_model_http_and_tool_callback(self):
        self.decisions = [{"action": "tool", "tool": "run_entry", "arguments": {"arguments": ["--version"]}, "reason": "Read version"}, finish(["e1"], "EVIDENCED")]
        await self.send("job.start", payload=self.job())
        frames = []
        while True:
            message = await self.read(); frames.append(message)
            if message["type"] == "tool.request":
                self.assertEqual(message["payload"]["tool"], "run_entry")
                await self.send("tool.result", payload={"ok": True, "code": "OK", "data": {"stdout": "Example 1.0", "exitCode": 0}}, correlation=message["correlationId"])
            if message["type"] in ("job.error", "job.result"): break
        self.assertEqual(message["type"], "job.result")
        self.assertEqual(message["payload"]["steps"], 1)
        self.assertEqual(len(self.requests), 2)
        self.assertNotIn("test-only-not-a-real-key", json.dumps(frames))

    async def test_cancel_interrupts_model_request(self):
        self.slow = True
        await self.send("job.start", payload=self.job("IDENTIFY"))
        message = await self.read(); self.assertEqual(message["type"], "job.progress")
        start = time.monotonic(); await self.send("job.cancel")
        message = await self.read()
        self.assertEqual(message["type"], "job.cancelled")
        self.assertLess(time.monotonic() - start, 2)

    async def test_invalid_protocol_and_oversize_fail_closed(self):
        self.process.stdin.write(b'{"protocolVersion":true,"type":"job.start","jobId":"A"}\n')
        await self.process.stdin.drain()
        message = await self.read()
        self.assertEqual(message["type"], "protocol.error")
        self.assertEqual(message["payload"]["code"], "WORKER_PROTOCOL_MISMATCH")
        await asyncio.wait_for(self.process.wait(), 5)


if __name__ == "__main__": unittest.main()
