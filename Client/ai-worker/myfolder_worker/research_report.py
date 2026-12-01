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
FACT_WEIGHT = {"directory": 0, "path": 1, "manifest": 2, "file": 3}
COMMON_NAMES = {
    "appxmanifest.xml", "bin", "build", "cache", "config", "data", "dev", "doc", "docs", "etc", "extensions",
    "include", "lang", "lib", "licenses", "locales", "logs", "node_modules", "plugins", "resources", "runtime",
    "scripts", "share", "temp", "tools", "usr",
}
ENTRY_SUFFIXES = (".exe", ".com", ".bat", ".cmd", ".sh")
INTERNAL_SUFFIXES = (".dll", ".so", ".dylib", ".pak", ".pdb", ".sfx", ".log", ".dat", ".bin", ".ini")


def _routine_artifact(name: str, *, verified_specialized: bool = False) -> bool:
    leaf = name.casefold()
    # A generic container, build number, opaque extension ID, or runtime
    # library says little about the specific tasks a product can support.
    return (leaf in COMMON_NAMES or bool(re.match(r"^(?:unins\d*|uninstall|updater?|setup)(?:[._-]|$)", leaf))
            or (not verified_specialized and (leaf.endswith(INTERNAL_SUFFIXES) or bool(re.search(r"\.so\.\d", leaf))))
            or bool(re.fullmatch(r"\d+(?:[._-]\d+)*|[a-p]{32}|[\da-f]{32,64}", leaf)))


def _local_line(fact: tuple[str, str, str], note: str = "") -> str:
    name, kind, version = fact
    version_note = f"，版本 {version}" if version else ""
    line = f"本机发现：{name}（{FACT_LABELS[kind]}{version_note}）"
    return f"{line}；用途线索：{note}" if note else line


def _cited(line: str, refs: list[str]) -> str:
    return line + " " + "".join(f"[{ref}]" for ref in refs)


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
    public_lines: dict[str, list[str]] = {"软件用途": [], "使用方法": []}
    highlights: dict[str, tuple[int, str, list[str]]] = {}
    components: dict[tuple[str, str], dict[str, Any]] = {}

    def highlight(matches: list[tuple[str, tuple[str, str, str]]], role: str = "", note: str = "") -> None:
        ref, fact = max(matches, key=lambda row: FACT_WEIGHT[row[1][1]])
        name, kind, _ = fact
        if _routine_artifact(name, verified_specialized=kind == "file" and role in ("EXTENSION", "MODEL") and bool(note)):
            return
        quality = FACT_WEIGHT[kind] + (2 if role in ("ENVIRONMENT", "EXTENSION", "MODEL", "ENTRY_POINT") else 0)
        if note:
            quality += 1
        key = _key(name)
        if key not in highlights or quality > highlights[key][0]:
            highlights[key] = (quality, _local_line(fact, note), [ref])

    for raw in reply.splitlines():
        raw = re.sub(r"^(?:[-*]\s+|\d+[.)、]\s*|#{1,4}\s+)", "", raw.strip())
        suffix = re.search(r"\s*\[[we][1-9]\d{0,9}\](?:\s*[,，、]?\s*\[[we][1-9]\d{0,9}\])*\s*[。.]?$", raw)
        if not suffix:
            continue
        refs = list(dict.fromkeys(REF.findall(suffix.group())))
        body = raw[:suffix.start()].strip()
        body = re.sub(r"^\*\*(软件用途|使用方法|通用用途|通用用法|使用方式|本机发现|发现项)"
                      r"(?:\s*[:：]\*\*|\*\*\s*[:：])", r"\1：", body)
        if REF.search(body):
            continue
        public = PUBLIC.fullmatch(body)
        if public and all(ref in web_ids for ref in refs):
            content = _text(public[2], 1080)
            # Web content can describe usage, but is not a claim about this host.
            if content and not re.search(r"本机|当前设备|此设备|这台机器|已经安装|已安装|已验证|本设备", content):
                label = "软件用途" if public[1] in ("软件用途", "通用用途") else "使用方法"
                line = _cited(f"{label}：{content}", refs[:5])
                if len(public_lines[label]) < (1 if label == "软件用途" else 2) and line not in public_lines[label]:
                    public_lines[label].append(line)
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
            highlight(matches)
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
        if _routine_artifact(name, verified_specialized=bool(description)
                             and kind in ("EXTENSION", "MODEL")
                             and any(fact[1] == "file" for _, fact in matches)):
            continue
        current = components.setdefault(key, {"name": name, "kind": kind, "description": description, "evidenceIds": []})
        current["evidenceIds"] = list(dict.fromkeys(current["evidenceIds"] + [ref for ref, _ in matches]))[:4]
        highlight(matches, kind, description)
    # Keep the operator-facing description short. The validated component rows
    # can still carry more information to the separate verification stage.
    lines = public_lines["软件用途"] + public_lines["使用方法"]
    for _, line, refs in sorted(highlights.values(), key=lambda entry: -entry[0])[:3]:
        rendered = _cited(line, refs)
        if len(("\n".join([*lines, rendered])).encode("utf-16-le")) // 2 <= 4096:
            lines.append(rendered)
    return "\n".join(lines), list(components.values())


def partial_report(_sources: list[dict[str, str]], observations: list[dict[str, Any]]) -> str:
    """Preserve verified facts without treating unprocessed search snippets as prose."""
    candidates: dict[str, tuple[str, tuple[str, str, str]]] = {}
    for ref, index in facts_by_id(observations).items():
        for fact in index.values():
            name, kind, _ = fact
            if _routine_artifact(name) or not (kind in ("file", "manifest")
                    or kind == "path" and name.casefold().endswith(ENTRY_SUFFIXES)):
                continue
            key = _key(name)
            if key not in candidates or FACT_WEIGHT[kind] > FACT_WEIGHT[candidates[key][1][1]]:
                candidates[key] = ref, fact
    if not candidates:
        return "软件清单中存在该软件记录。"
    matches = sorted(candidates.values(), key=lambda match: -FACT_WEIGHT[match[1][1]])[:3]
    return "\n".join(["本轮仅保留已确认的本机线索。", *[_cited(_local_line(fact), [ref]) for ref, fact in matches]])


def entry_point_check(components: list[dict[str, Any]], observations: list[dict[str, Any]],
                      allowed_scopes: list[str]) -> dict[str, Any] | None:
    """Select an exact observed file for a single, existing read-only CHECK."""
    refs: dict[str, set[str]] = {}
    for item in components:
        if item.get("kind") == "ENTRY_POINT":
            refs.setdefault(_key(item["name"]), set()).update(item.get("evidenceIds", []))
    if not refs:
        return None
    checked: set[tuple[str, str]] = set()
    paths_by_scope: dict[str, list[str]] = {}
    for obs in observations:
        if not obs.get("ok") or not obs.get("outputShared"):
            continue
        try:
            data = json.loads(obs["result"])
        except (ValueError, TypeError):
            continue
        if not isinstance(data, dict):
            continue
        scope = data.get("scope", "software")
        if scope not in allowed_scopes:
            continue
        tool = obs.get("tool")
        if tool == "check_files":
            for file in data.get("files", []):
                path = file.get("relativePath") if isinstance(file, dict) else None
                if isinstance(path, str):
                    checked.add((scope, _key(path)))
            continue
        if tool not in ("find_files", "list_files"):
            continue
        for file in data.get("matches" if tool == "find_files" else "entries", []):
            if not isinstance(file, dict) or file.get("type") != "FILE":
                continue
            path = file.get("relativePath")
            if not path and isinstance(file.get("name"), str):
                parent = data.get("relativeDirectory", ".")
                if isinstance(parent, str):
                    path = file["name"] if parent == "." else parent.rstrip("/") + "/" + file["name"]
            path = _text(path, 1024).replace("\\", "/")
            if not path or ":" in path or any(piece in ("", ".", "..") for piece in path.split("/")):
                continue
            leaf = _key(path.rsplit("/", 1)[-1])
            if obs.get("id") in refs.get(leaf, set()):
                paths_by_scope.setdefault(scope, []).append(path)
    for scope, paths in paths_by_scope.items():
        unverified = list(dict.fromkeys(path for path in paths if (scope, _key(path)) not in checked))
        if unverified:
            return {"scope": scope, "paths": unverified[:3]}
    return None
