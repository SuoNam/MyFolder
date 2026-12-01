from __future__ import annotations

import json
import re
import time
import unicodedata
from typing import Any
from urllib.parse import quote, urlsplit, urlunsplit
import httpx
from .models import Job, WorkerError

MODEL_READ_IDLE_SECONDS = 5 * 60
MODEL_CONNECT_SECONDS = 60
SEARCH_CONNECT_SECONDS = 8
INITIAL_RESEARCH_SOURCE_COUNT = 5
FOLLOWUP_RESEARCH_SOURCE_COUNT = 4
MAX_RESEARCH_SOURCES = 12
MAX_REFINED_SOURCE_SUMMARY = 1000
RESEARCH_TOPICS = {
    "COMPONENTS": "components manifests detection installed modules",
    "ENVIRONMENTS": "list local environments dependencies packages",
    "EXTENSIONS": "installed plugins extensions manifest locations",
    "MODELS": "local models inventory storage manifests",
    "CLI": "command line options capabilities inspect formats",
    "INSTALLATION": "installation layout components file locations",
}
RESEARCH_FOLLOWUP_INTENTS = {
    "USAGE": "官方文档 用户指南 菜单入口 操作步骤 user guide tutorial",
    "TASKS": "官方文档 功能 使用场景 工作流程 features workflows",
    "REQUIREMENTS": "官方文档 支持版本 硬件 权限 适用条件 system requirements",
    "STRUCTURE": "官方文档 模块 组件 插件 配置文件 目录结构 components configuration",
}
INVALID_URL_CHARACTERS = re.compile(r'[<>"{}|\\^`]|%(?![0-9a-fA-F]{2})')
DNS_LABEL = re.compile(r"[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\Z")
URL_PATH_SAFE = "/:!$&'()*+,;=-._~%@"


def normalize_research_url(value: Any) -> str:
    """Return a bounded, encoded HTTPS reference suitable for Qt's strict parser."""
    if (not isinstance(value, str) or not value or len(value) > 640
            or INVALID_URL_CHARACTERS.search(value)
            or any(ch.isspace() or unicodedata.category(ch).startswith("C") for ch in value)):
        return ""
    try:
        parsed = urlsplit(value)
        host = parsed.hostname
        port = parsed.port
        if (parsed.scheme != "https" or not host or "@" in parsed.netloc or "%" in parsed.netloc
                or parsed.netloc.endswith(":") or (port is not None and port < 1)):
            return ""
        if ":" in host:
            # urlsplit has checked the IPv6 literal, but may ignore trailing
            # characters outside its closing bracket.
            if not re.fullmatch(r"\[[0-9a-fA-F:.]+\](?::[0-9]+)?", parsed.netloc):
                return ""
            authority = f"[{host}]"
        else:
            if "[" in parsed.netloc or "]" in parsed.netloc:
                return ""
            authority = host.encode("idna").decode("ascii").lower()
            labels = authority.removesuffix(".").split(".")
            if len(authority) > 254 or not all(DNS_LABEL.fullmatch(label) for label in labels):
                return ""
        if port is not None:
            authority += f":{port}"
        normalized = urlunsplit(("https", authority, quote(parsed.path, safe=URL_PATH_SAFE),
                                 quote(parsed.query, safe=URL_PATH_SAFE + "?"),
                                 quote(parsed.fragment, safe=URL_PATH_SAFE + "?")))
        return normalized if len(normalized) <= 640 else ""
    except (UnicodeError, ValueError):
        return ""


def research_text(value: Any, length: int) -> str:
    if not isinstance(value, str) or length <= 0:
        return ""
    normalized = " ".join(value.split())
    normalized = "".join(ch for ch in normalized if not unicodedata.category(ch).startswith("C"))
    # Match the Qt QString limit, including characters represented by a surrogate pair.
    return normalized.encode("utf-16-le")[:2 * length].decode("utf-16-le", errors="ignore").strip()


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
        sources = await self._search_research(
            " official docs " + RESEARCH_TOPICS.get(topic, RESEARCH_TOPICS["COMPONENTS"]),
            INITIAL_RESEARCH_SOURCE_COUNT,
        )
        return [{"id": f"w{index}", **source} for index, source in enumerate(sources, 1)]

    async def refine_research(self, intent: str, previous_sources: list[dict[str, str]]) -> list[dict[str, str]]:
        """Look up one allowlisted aspect; never reuse model text as a search query."""
        if not isinstance(intent, str) or intent not in RESEARCH_FOLLOWUP_INTENTS:
            raise WorkerError("WEB_SEARCH_QUERY_INVALID", "联网补查只接受预设调查方向")
        merged = [source.copy() for source in previous_sources[:MAX_RESEARCH_SOURCES]]
        if len(merged) >= MAX_RESEARCH_SOURCES:
            return merged
        fresh = await self._search_research(" " + RESEARCH_FOLLOWUP_INTENTS[intent], FOLLOWUP_RESEARCH_SOURCE_COUNT,
                                            focused=True)
        seen = {source["url"]: source for source in merged}
        used_ids = {source["id"] for source in merged}
        ids = (f"w{index}" for index in range(1, MAX_RESEARCH_SOURCES + 1) if f"w{index}" not in used_ids)
        for source in fresh:
            if prior := seen.get(source["url"]):
                # The same guide can be returned with a different excerpt for a
                # different query. Keep the original citation and full snippet.
                old = prior["summary"]
                new = source["summary"]
                if new not in old:
                    if old in new:
                        prior["summary"] = new
                    else:
                        extra = research_text(new, MAX_REFINED_SOURCE_SUMMARY - len(old.encode("utf-16-le")) // 2 - 1)
                        if extra:
                            prior["summary"] = f"{old} {extra}"
                continue
            source_id = next(ids, None)
            if source_id is None:
                break
            item = {"id": source_id, **source}
            merged.append(item)
            seen[source["url"]] = item
            if len(merged) >= MAX_RESEARCH_SOURCES:
                break
        return merged

    def _research_query(self, suffix: str) -> str:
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
        return " ".join(parts)[:128 - len(suffix)].rstrip() + suffix

    async def _search_research(self, suffix: str, count: int, *, focused: bool = False) -> list[dict[str, str]]:
        query = self._research_query(suffix)
        secret = self.job.model.apiKey.get_secret_value()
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
                                         json={"query": query, "count": count, "need_content": True}) as response:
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
        # A result's query-specific excerpt can be more useful than its broad
        # summary when looking for a concrete operation or requirement.
        summary_fields = (("snippet", 400), ("summary", 480), ("content", 750)) if focused else (
            ("summary", 480), ("snippet", 400), ("content", 750))
        for row in results[:10]:
            if not isinstance(row, dict):
                continue
            ref = normalize_research_url(row.get("url"))
            if not ref or ref in seen or (secret and (secret in ref or secret in str(row.get("url", "")))):
                continue
            title = research_text(row.get("title"), 160)
            summary = [piece for key, limit in summary_fields
                       if (piece := research_text(row.get(key), limit))]
            if not title or not summary or (secret and (secret in title or any(secret in piece for piece in summary))):
                continue
            sources.append({"url": ref, "title": title,
                            "summary": research_text(" ".join(dict.fromkeys(summary)), 720 if focused else 560)})
            seen.add(ref)
            if len(sources) >= count:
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
