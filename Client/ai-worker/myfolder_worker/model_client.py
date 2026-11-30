from __future__ import annotations

import json
import re
import time
from typing import Any
from urllib.parse import urlsplit, urlunsplit
import httpx
from .models import Job, WorkerError

MODEL_READ_IDLE_SECONDS = 5 * 60
MODEL_CONNECT_SECONDS = 60
SEARCH_CONNECT_SECONDS = 8
RESEARCH_TOPICS = {
    "COMPONENTS": "components manifests detection installed modules",
    "ENVIRONMENTS": "list local environments dependencies packages",
    "EXTENSIONS": "installed plugins extensions manifest locations",
    "MODELS": "local models inventory storage manifests",
    "CLI": "command line options capabilities inspect formats",
    "INSTALLATION": "installation layout components file locations",
}


class ModelClient:
    """OpenAI-compatible JSON chat transport; never logs credentials or response bodies."""
    def __init__(self, job: Job, transport: httpx.AsyncBaseTransport | None = None):
        self.job = job
        total = job.total_timeout_seconds
        self.deadline = time.monotonic() + total if total is not None else None
        self.used_tokens = 0
        self.usage_estimated = False
        self.calls = 0
        self._transport = transport

    def request_timeout(self, idle_seconds: float, *, connect_seconds: float) -> httpx.Timeout:
        if self.deadline is not None:
            remaining = self.deadline - time.monotonic()
            if remaining <= 0:
                raise WorkerError("JOB_TIMEOUT", "模型连接测试已达到总时限")
            idle_seconds = min(idle_seconds, remaining)
            connect_seconds = min(connect_seconds, remaining)
        # HTTPX applies read timeout to each receive, not the whole request.
        return httpx.Timeout(idle_seconds, connect=connect_seconds)

    async def research_software(self, topic: str = "COMPONENTS") -> list[dict[str, str]]:
        """Use only redacted inventory fields and a fixed public lookup topic."""
        parts = []
        secret = self.job.model.apiKey.get_secret_value()
        for key, limit in (("name", 60), ("publisher", 25), ("version", 15)):
            value = self.job.software.get(key)
            if isinstance(value, str) and not (secret and secret in value) and not re.search(r"[\\/:@\x00-\x1f]", value):
                value = re.sub(r"[^\w.()+ -]", " ", value)
                value = " ".join(value.split())[:limit].strip()
                if value:
                    parts.append(value)
            if key == "name" and not parts:
                raise WorkerError("WEB_SEARCH_QUERY_INVALID", "没有可安全用于搜索的软件名称")
        suffix = " official docs " + RESEARCH_TOPICS.get(topic, RESEARCH_TOPICS["COMPONENTS"])
        query = " ".join(parts)[:128 - len(suffix)].rstrip() + suffix
        base = urlsplit(self.job.model.baseUrl)
        path = base.path.rstrip("/")
        if not path.endswith("/v1"):
            path += "/v1"
        url = urlunsplit((base.scheme, base.netloc, path + "/tools/search", "", ""))
        headers = {"Content-Type": "application/json"}
        if secret:
            headers["Authorization"] = "Bearer " + secret
        try:
            timeout = self.request_timeout(20.0, connect_seconds=SEARCH_CONNECT_SECONDS)
            async with httpx.AsyncClient(timeout=timeout, follow_redirects=False, trust_env=False,
                                         transport=self._transport) as client:
                async with client.stream("POST", url, headers=headers,
                                         json={"query": query, "count": 5, "need_content": True}) as response:
                    if response.status_code != 200:
                        raise WorkerError("WEB_SEARCH_HTTP_ERROR", f"联网搜索返回 HTTP {response.status_code}；当前模型服务需支持搜索接口")
                    buffer = bytearray()
                    async for chunk in response.aiter_bytes():
                        if len(buffer) + len(chunk) > 256 * 1024:
                            raise WorkerError("WEB_SEARCH_RESPONSE_INVALID", "联网搜索响应超出大小上限")
                        buffer.extend(chunk)
            response_data = json.loads(buffer)
            results = response_data.get("results") if isinstance(response_data, dict) else None
            if not isinstance(results, list):
                raise WorkerError("WEB_SEARCH_RESPONSE_INVALID", "联网搜索没有返回有效的资料列表")
        except httpx.TimeoutException:
            raise WorkerError("WEB_SEARCH_TIMEOUT", "联网搜索超时") from None
        except httpx.HTTPError:
            raise WorkerError("WEB_SEARCH_CONNECTION_FAILED", "连不上联网搜索服务") from None
        except ValueError:
            raise WorkerError("WEB_SEARCH_RESPONSE_INVALID", "联网搜索响应无法解析") from None
        sources: list[dict[str, str]] = []
        seen = set()
        for row in results[:10]:
            if not isinstance(row, dict):
                continue
            ref = row.get("url")
            if not isinstance(ref, str) or not ref or len(ref) > 640 or any(c.isspace() for c in ref):
                continue
            try:
                parsed = urlsplit(ref)
                if parsed.scheme != "https" or not parsed.hostname or parsed.username or parsed.password:
                    continue
            except ValueError:
                continue
            title = row.get("title")
            summary = [" ".join(row[k].split())[:limit] for k, limit in (("summary", 480), ("snippet", 400), ("content", 750))
                       if isinstance(row.get(k), str) and row[k].strip()]
            if ref in seen or not isinstance(title, str) or not title.strip() or not summary:
                continue
            sources.append({"id": f"w{len(sources)+1}", "url": ref, "title": " ".join(title.split())[:160],
                            "summary": " ".join(dict.fromkeys(summary))[:560]})
            seen.add(ref)
            if len(sources) >= 5:
                break
        if not sources:
            raise WorkerError("WEB_SEARCH_NO_EVIDENCE", "联网搜索没有返回可用资料")
        return sources

    async def decide(self, messages: list[dict[str, str]]) -> dict[str, Any] | str:
        timeout = self.request_timeout(MODEL_READ_IDLE_SECONDS, connect_seconds=MODEL_CONNECT_SECONDS)
        headers = {"Content-Type": "application/json"}
        secret = self.job.model.apiKey.get_secret_value()
        if secret:
            headers["Authorization"] = "Bearer " + secret
        # Let the provider choose its native response limit; do not send an app-side cap.
        body = {"model": self.job.model.model, "messages": messages, "temperature": 0, "stream": False}
        if not self.job.plainDescription:
            body["response_format"] = {"type": "json_object"}
        elif urlsplit(self.job.model.baseUrl).hostname == "api.deepseek.com":
            body["thinking"] = {"type": "disabled"}
        self.calls += 1
        try:
            async with httpx.AsyncClient(timeout=timeout, follow_redirects=False, trust_env=False, transport=self._transport) as client:
                async with client.stream("POST", self.job.model.baseUrl + "/chat/completions", headers=headers, json=body) as response:
                    if response.status_code != 200:
                        raise WorkerError("MODEL_HTTP_ERROR", f"模型接口返回 HTTP {response.status_code}，请检查地址、凭据及模型名")
                    envelope = json.loads(await response.aread())
            choice = envelope["choices"][0]
            content = choice["message"]["content"]
            reported_usage = envelope.get("usage")
            usage = reported_usage.get("total_tokens") if isinstance(reported_usage, dict) else None
            if isinstance(usage, int) and not isinstance(usage, bool) and usage >= 0:
                self.used_tokens += usage
            else:
                # Accounting only: an estimate never rejects a software job.
                observed = len(json.dumps(messages, ensure_ascii=False).encode("utf-8"))
                observed += len(content.encode("utf-8")) if isinstance(content, str) else 0
                self.used_tokens += (observed + 3) // 4
                self.usage_estimated = True
            if self.job.plainDescription and (content is None or choice.get("finish_reason") == "length"):
                raise WorkerError("MODEL_TEXT_INCOMPLETE", "模型返回空文本或描述被截断")
            if not isinstance(content, str):
                raise WorkerError("MODEL_OUTPUT_INVALID", "模型没有返回有效的结构化描述")
            if self.job.plainDescription:
                if not content.strip():
                    raise WorkerError("MODEL_TEXT_INCOMPLETE", "模型返回空文本或描述被截断")
                return content.strip()
            result = json.loads(content)
            if not isinstance(result, dict):
                raise ValueError("not an object")
            return result
        except WorkerError:
            raise
        except httpx.ConnectTimeout:
            raise WorkerError("MODEL_CONNECT_TIMEOUT", "连接模型接口超时") from None
        except httpx.ReadTimeout:
            raise WorkerError("MODEL_READ_TIMEOUT", "等待模型回复超时：连续未收到响应数据") from None
        except httpx.TimeoutException:
            raise WorkerError("MODEL_TIMEOUT", "模型请求超时") from None
        except httpx.HTTPError:
            raise WorkerError("MODEL_CONNECTION_FAILED", "无法连接模型接口，请检查网络和地址") from None
        except (ValueError, TypeError, KeyError, IndexError):
            if self.job.plainDescription:
                raise WorkerError("MODEL_TEXT_INCOMPLETE", "模型接口没有返回可读取的文本正文") from None
            raise WorkerError("MODEL_OUTPUT_INVALID", "模型响应不是预期的 JSON 格式") from None
