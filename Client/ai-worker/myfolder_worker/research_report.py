"""Turn cited exploration facts into a local report without promoting web claims."""

from __future__ import annotations

import json
import re
import unicodedata
from typing import Any

KINDS = {"ENVIRONMENT", "EXTENSION", "MODEL", "COMPONENT", "ENTRY_POINT"}
REF = re.compile(r"\[([we][1-9]\d{0,9})\]")
PATH_OR_URL = re.compile(r"(?i)(?:\b[a-z]:[\\/]|\\\\[^\\]|https?://|(?:^|[\s`])/[^\s])")
LOCAL = re.compile(r"^本机发现\s*[:：]\s*(.+)$")
COMPONENT = re.compile(r"^发现项\s*[:：]\s*([^|]+)\|([^|]+)(?:\|([^|]+))?$")
PUBLIC = re.compile(r"^(通用用途|通用用法|软件用途|使用方式|使用方法)\s*[:：]\s*(.+)$")
FACT_LABELS = {"directory": "目录中发现", "path": "找到文件", "file": "文件已核对", "manifest": "清单声明"}


def _text(value: Any, limit: int) -> str:
    if not isinstance(value, str):
        return ""
    value = value.strip()
    if (not value or any(unicodedata.category(ch).startswith("C") for ch in value)
            or len(value.encode("utf-16-le")) // 2 > limit or PATH_OR_URL.search(value)
            or "[REDACTED]" in value):
        return ""
    return value


def _key(value: str) -> str:
    return unicodedata.normalize("NFC", value).replace("\\", "/").casefold()


def facts_by_id(observations: list[dict[str, Any]]) -> dict[str, dict[str, tuple[str, str, str]]]:
    """Index only concrete model-visible facts, never tool errors or query terms."""
    by_id: dict[str, dict[str, tuple[str, str, str]]] = {}
    for item in observations:
        if not item["ok"] or not item["outputShared"]:
            continue
        try:
            data = json.loads(item["result"])
        except ValueError:
            continue
        if not isinstance(data, dict):
            continue
        if isinstance(data.get("data"), dict):
            data = data["data"]
        facts: dict[str, tuple[str, str, str]] = {}

        def add(value: Any, kind: str, version: Any = "", *, path: bool = False) -> None:
            value = _text(value, 1024)
            if not value or value.startswith(("/", "\\")):
                return
            version = _text(str(version) if type(version) in (int, float) else version, 64)
            parts = value.replace("\\", "/").split("/") if path else [value]
            if path and any(part in ("", ".", "..") for part in parts):
                return
            if _text(parts[-1], 120):
                facts[_key(value)] = (parts[-1], kind, version)
            if path:
                for part in parts:
                    if _text(part, 120):
                        facts.setdefault(_key(part), (part, kind if part == parts[-1] else "directory", version if part == parts[-1] else ""))

        tool = item["tool"]
        if tool in ("list_files", "find_files"):
            directory = _text(data.get("relativeDirectory"), 1024)
            for entry in data.get("entries" if tool == "list_files" else "matches", []):
                if isinstance(entry, dict) and entry.get("type") in ("FILE", "DIRECTORY"):
                    kind = "directory" if entry["type"] == "DIRECTORY" else "path"
                    name = entry.get("name")
                    add(name, kind)
                    relative = entry.get("relativePath")
                    if not relative and directory not in ("", ".") and isinstance(name, str):
                        relative = f"{directory}/{name}"
                    add(relative, kind, path=True)
        elif tool == "check_files":
            for entry in data.get("files", []):
                if isinstance(entry, dict) and entry.get("state") == "PRESENT":
                    add(entry.get("relativePath"), "file", entry.get("version", entry.get("fileVersion", "")), path=True)
        elif tool == "read_metadata":
            def declared(record: Any) -> None:
                if isinstance(record, dict):
                    for key in ("name", "id"):
                        add(record.get(key), "manifest", record.get("version", ""))
            declared(data)
            for key in ("metadata", "package", "plugin", "extension", "model", "environment"):
                declared(data.get(key))
            # Dependency declarations may inform purpose, never identify an
            # installed component on their own.
            for key in ("components", "plugins", "extensions", "models", "environments"):
                for entry in data.get(key, []):
                    declared(entry)
        if facts:
            by_id[item["id"]] = facts
    return by_id


def build_report(reply: str, sources: list[dict[str, str]], observations: list[dict[str, Any]]
                 ) -> tuple[str, list[dict[str, Any]]]:
    facts = facts_by_id(observations)
    web_ids = {item["id"] for item in sources}
    lines: list[str] = []
    used_local: set[str] = set()
    components: dict[tuple[str, str], dict[str, Any]] = {}
    remaining = 4096

    def render(line: str, refs: list[str]) -> None:
        nonlocal remaining
        local = used_local | {ref for ref in refs if ref.startswith("e")}
        line += " " + "".join(f"[{ref}]" for ref in refs)
        size = len(line.encode("utf-16-le")) // 2 + 1
        if line not in lines and len(local) <= 16 and size <= remaining:
            lines.append(line)
            used_local.update(local)
            remaining -= size

    for raw in reply.splitlines():
        raw = re.sub(r"^(?:[-*]\s+|\d+[.)、]\s*)", "", raw.strip())
        suffix = re.search(r"(?:\s*\[[we][1-9]\d{0,9}\])+\s*[。.]?$", raw)
        if not suffix:
            continue
        refs = list(dict.fromkeys(REF.findall(suffix.group())))
        body = raw[:suffix.start()].strip()
        if REF.search(body):
            continue
        public = PUBLIC.fullmatch(body)
        if public and all(ref in web_ids for ref in refs):
            content = _text(public[2], 1200)
            # Web content can describe usage, but is not a claim about this host.
            if content and not re.search(r"本机|当前设备|此设备|这台机器|已经安装|已安装|已验证|本设备", content):
                label = "通用用途" if public[1] in ("软件用途", "通用用途") else "通用用法"
                render(f"{label}：{content}", refs[:5])
            continue
        local = LOCAL.fullmatch(body)
        component = COMPONENT.fullmatch(body)
        if (not local and not component) or any(ref not in facts for ref in refs):
            continue
        anchor = _text((local[1] if local else component[2]).strip().strip("`"), 240)
        if not anchor:
            continue
        matches = [(ref, facts[ref][_key(anchor)]) for ref in refs if _key(anchor) in facts[ref]]
        if not matches:
            continue
        if local:
            ref, (name, kind, version) = max(matches, key=lambda row: ("manifest", "directory", "path", "file").index(row[1][1]))
            version_note = f"，版本 {version}" if version else ""
            render(f"本机发现：{name}（{FACT_LABELS[kind]}{version_note}）", [ref])
            continue
        kind = component[1].strip().upper()
        if kind not in KINDS:
            continue
        if kind == "ENTRY_POINT":
            matches = [(ref, fact) for ref, fact in matches if fact[1] in ("file", "path")]
            if not matches:
                continue
        # Persist the checked identifier, not a freely reworded name/path.
        name = matches[0][1][0]
        key = (kind, _key(name))
        if len(components) >= 16 and key not in components:
            continue
        description = _text(component[3], 240)
        if description and re.search(r"已验证|已测试|可用性通过|可正常运行", description):
            description = ""
        current = components.setdefault(key, {"name": name, "kind": kind, "description": description, "evidenceIds": []})
        current["evidenceIds"] = list(dict.fromkeys(current["evidenceIds"] + [ref for ref, _ in matches]))[:4]
    for component in components.values():
        name = component["name"]
        ref = component["evidenceIds"][0]
        match = facts[ref].get(_key(name))
        if match and not any(line.startswith(f"本机发现：{name}（") for line in lines):
            render(f"本机发现：{name}（{FACT_LABELS[match[1]]}）", [ref])
        if component["description"]:
            render(f"用途推测：{name} — {component['description']}", component["evidenceIds"])
    return "\n".join(lines), list(components.values())
