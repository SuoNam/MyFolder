from __future__ import annotations

import asyncio
import json
import sys
import uuid
from typing import Any
from pydantic import ValidationError
from .flow import ExplorationFlow
from .model_client import ModelClient
from .models import Job, WorkerError

MAX_FRAME = 256 * 1024


def strict_json(raw: bytes) -> dict[str, Any]:
    def pairs(items: list[tuple[str, Any]]) -> dict[str, Any]:
        result: dict[str, Any] = {}
        for key, value in items:
            if key in result:
                raise ValueError("duplicate field")
            result[key] = value
        return result
    def invalid_constant(_: str) -> None:
        raise ValueError("non-finite number")
    value = json.loads(raw.decode("utf-8", errors="strict"), object_pairs_hook=pairs, parse_constant=invalid_constant)
    if not isinstance(value, dict):
        raise ValueError("not an object")
    nodes = 0
    def check(item: Any, depth: int) -> None:
        nonlocal nodes
        nodes += 1
        if depth > 32 or nodes > 20000:
            raise ValueError("structure limit")
        if isinstance(item, (dict, list)):
            for child in (item.values() if isinstance(item, dict) else item):
                check(child, depth + 1)
    check(value, 0)
    return value


class Worker:
    def __init__(self) -> None:
        self.job_id = ""
        self.task: asyncio.Task[None] | None = None
        self.pending: dict[str, asyncio.Future[dict[str, Any]]] = {}
        self.total_output = 0

    def emit(self, kind: str, payload: dict[str, Any], job_id: str | None = None,
             correlation_id: str | None = None) -> None:
        frame: dict[str, Any] = {"protocolVersion": 1, "type": kind, "jobId": self.job_id if job_id is None else job_id, "payload": payload}
        if correlation_id:
            frame["correlationId"] = correlation_id
        raw = json.dumps(frame, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode("utf-8")
        if len(raw) > MAX_FRAME:
            raise WorkerError("WORKER_FRAME_TOO_LARGE", "AI 结果超过单帧上限")
        # Reserve a small terminal-error allowance so reporting the limit does not
        # itself throw recursively while handling the original exception.
        terminal = kind in ("job.error", "job.cancelled")
        if self.total_output + len(raw) > 4 * 1024 * 1024 + (4096 if terminal else 0):
            raise WorkerError("WORKER_OUTPUT_LIMIT", "AI 任务输出超过总量上限")
        self.total_output += len(raw)
        sys.stdout.buffer.write(raw + b"\n")
        sys.stdout.buffer.flush()

    async def tool(self, tool: str, arguments: dict[str, Any], reason: str) -> dict[str, Any]:
        correlation = str(uuid.uuid4())
        future: asyncio.Future[dict[str, Any]] = asyncio.get_running_loop().create_future()
        self.pending[correlation] = future
        try:
            self.emit("tool.request", {"tool": tool, "arguments": arguments, "reason": reason}, correlation_id=correlation)
            return await future
        finally:
            self.pending.pop(correlation, None)

    async def run_job(self, job_id: str, job: Job) -> None:
        try:
            async with asyncio.timeout(job.total_timeout_seconds):
                client = ModelClient(job)
                if job.kind == "TEST_MODEL":
                    await client.decide([{"role": "system", "content": "Reply with the word OK." if job.plainDescription else "Return one JSON object: {\"ok\":true}"},
                        {"role": "user", "content": "Connection check; do not execute tools."}])
                    result = {"connected": True, "usage": {"tokens": client.used_tokens, "estimated": client.usage_estimated}}
                else:
                    flow = ExplorationFlow(job, client, self.tool, lambda update: self.emit("job.progress", update, job_id))
                    result = await flow.run()
                self.emit("job.result", result, job_id)
        except asyncio.CancelledError:
            self.emit("job.cancelled", {"code": "JOB_CANCELLED", "message": "AI 任务已取消"}, job_id)
        except TimeoutError:
            self.emit("job.error", {"code": "JOB_TIMEOUT", "message": "AI 任务超过总时间预算"}, job_id)
        except WorkerError as error:
            # Only our fixed messages are returned; HTTP bodies, exception repr and job config are never logged.
            self.emit("job.error", {"code": error.code, "message": error.message}, job_id)
        except Exception:
            self.emit("job.error", {"code": "WORKER_INTERNAL_ERROR", "message": "AI 任务异常，已停止本次探索"}, job_id)
        finally:
            for future in list(self.pending.values()):
                if not future.done():
                    future.cancel()
            self.pending.clear()
            if self.job_id == job_id:
                self.job_id = ""

    async def dispatch(self, frame: dict[str, Any]) -> bool:
        if type(frame.get("protocolVersion")) is not int or frame["protocolVersion"] != 1:
            raise WorkerError("WORKER_PROTOCOL_MISMATCH", "AI Worker 协议版本不匹配")
        kind = frame.get("type")
        job_id = frame.get("jobId", "")
        if not isinstance(job_id, str) or len(job_id) > 128:
            raise WorkerError("INVALID_JOB_ID", "无效的 AI 任务标识")
        if kind == "worker.shutdown":
            if self.task and not self.task.done():
                self.task.cancel()
                await self.task
            return False
        if kind == "job.start":
            if self.task and not self.task.done():
                self.emit("job.error", {"code": "WORKER_BUSY", "message": "已有 AI 任务正在进行"}, job_id)
                return True
            if not job_id:
                raise WorkerError("INVALID_JOB_ID", "AI 任务标识不能为空")
            try:
                job = Job.model_validate(frame.get("payload"))
            except ValidationError:
                self.emit("job.error", {"code": "INVALID_JOB", "message": "AI 任务配置或预算无效"}, job_id)
                return True
            if len(json.dumps(job.software, ensure_ascii=False).encode("utf-8")) > 64 * 1024:
                self.emit("job.error", {"code": "INVALID_JOB", "message": "软件元数据超过上限"}, job_id)
                return True
            if len(json.dumps(job.previousExploration, ensure_ascii=False, separators=(",", ":")).encode("utf-8")) > 16 * 1024:
                self.emit("job.error", {"code": "INVALID_JOB", "message": "上一阶段的能力上下文超过上限"}, job_id)
                return True
            self.job_id = job_id
            self.total_output = 0
            self.task = asyncio.create_task(self.run_job(job_id, job))
        elif kind == "job.cancel":
            if job_id == self.job_id and self.task and not self.task.done():
                self.task.cancel()
        elif kind == "tool.result":
            correlation = frame.get("correlationId")
            if isinstance(correlation, str) and job_id == self.job_id and correlation in self.pending:
                payload = frame.get("payload")
                if not isinstance(payload, dict):
                    raise WorkerError("TOOL_RESULT_INVALID", "工具结果必须是对象")
                future = self.pending[correlation]
                if not future.done():
                    future.set_result(payload)
            # Results arriving after cancellation or from a prior job are intentionally ignored.
        else:
            raise WorkerError("WORKER_UNKNOWN_MESSAGE", "未知的 AI Worker 消息类型")
        return True

    async def run(self) -> None:
        self.emit("worker.ready", {"features": ["software.identify", "software.explore", "model.test"]}, "")
        try:
            while True:
                raw = await asyncio.to_thread(sys.stdin.buffer.readline, MAX_FRAME + 2)
                if not raw:
                    break
                if len(raw) > MAX_FRAME + 1 or not raw.endswith(b"\n"):
                    self.emit("protocol.error", {"code": "WORKER_FRAME_TOO_LARGE", "message": "AI 输入超限或没有完整换行"}, "")
                    break
                try:
                    frame = strict_json(raw)
                    if not await self.dispatch(frame):
                        break
                except (UnicodeError, ValueError, RecursionError):
                    self.emit("protocol.error", {"code": "WORKER_INVALID_JSON", "message": "AI 输入 JSON 无效"}, "")
                    break
                except WorkerError as error:
                    self.emit("protocol.error", {"code": error.code, "message": error.message}, "")
                    break
        finally:
            if self.task and not self.task.done():
                self.task.cancel()
                await self.task


def main() -> None:
    asyncio.run(Worker().run())
