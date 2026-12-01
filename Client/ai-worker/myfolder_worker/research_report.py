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
PUBLIC_HEADINGS = ("软件用途", "功能与场景", "使用方法", "使用条件")
_PUBLIC_ALIASES = {
    head: head for head in PUBLIC_HEADINGS
} | {"通用用途": "软件用途", "可做任务": "功能与场景", "通用用法": "使用方法", "使用方式": "使用方法"}
_PUBLIC_LIMITS = {"软件用途": (1, 640), "功能与场景": (4, 1150), "使用方法": (4, 1300), "使用条件": (3, 700)}
_PUBLIC_TOKENS = "|".join(_PUBLIC_ALIASES)
PUBLIC = re.compile(rf"^({_PUBLIC_TOKENS})\s*[:：]\s*(.+)$")
_BOLD_LABEL = re.compile(rf"^\*\*({_PUBLIC_TOKENS}|本机发现|发现项)(?:\s*[:：]\*\*|\*\*\s*[:：])")
_REF_SUFFIX = re.compile(r"\s*\[[we][1-9]\d{0,9}\](?:\s*[,，、]?\s*\[[we][1-9]\d{0,9}\])*\s*[。.]?$")
_HOST_CLAIM = re.compile(r"本机|当前设备|此设备|这台机器|已经安装|已安装|已验证|本设备")
_RUNTIME_CLAIM = re.compile(r"已验证|已测试|已安装|可用性通过|可正常(?:运行|启动)|已成功启动")
_FILLER = re.compile(
    r"^(?:(?:从|根据|据)?\s*(?:(?:公开|官方|现有|当前|已查到的|检索到的|可访问的|有限的|有限)\s*)*"
    r"(?:资料|信息|文档|来源|搜索结果|检索结果|证据|说明书|这[些一]来源|本轮)"
    r"\s*(?:中|里)?\s*(?:(?:并|也|仍|暂|尚)\s*)*"
    r"(?:没(?:有|给出|找到)|不包含|未|无|不足以|较少$|(?:仅有|只给出)(?:一个)?(?:概述|简介))"
    r"|(?:因此|所以|故|但)?\s*(?:目前|暂时|暂|尚|仍然|仍)?\s*"
    r"(?:未能(?:确认|获取|查证)|未确认|未核实|未验证|未找到|未查到|未见|未提及|未说明|未提供|未知|不详|"
    r"没有(?:查到|找到)|暂?无(?:足够|更多|可用|关键|具体|明确|详细|任何)|"
    r"无法(?:确认|确定|判断|核实|查证)|不清楚|不能确认)"
    r"|(?:仅凭|仅从|仅根据)[^，,；;。]{1,28}(?:无法|不能)(?:确认|确定|判断|核实|查证)"
    r"|(?:具体|详细)?\s*(?:功能|用途|用法|操作(?:步骤|流程)?|本机状态|兼容条件)\s*(?:未知|不详|未见说明|未获确认|待确认)"
    r"|(?:如需|关于)(?:更多|详细|具体)(?:信息|用法|(?:操作)?步骤)$"
    r"|(?:建议|请|可)\s*(?:自行|进一步|参考|查阅|查看)?\s*(?:查阅|查看|参考)?\s*"
    r"(?:官方文档|官方说明|官网|厂商文档|帮助中心)(?:来确认|为准|进一步了解)?$"
    r"|(?:打开软件(?:后)?(?:即可)?使用|按需使用|可根据需要使用|没有更多信息|不作推断|不作猜测)$)"
)
_ATTRIBUTION = re.compile(r"^(?:上述|公开|官方|相关)?\s*(?:资料|文档|来源)(?:中)?(?:提到|显示|指出|提及|说明)(?:其|该软件)?\s*")
_IMPLEMENTATION_DETAIL = re.compile(r"^(?:其|软件)?\s*(?:内部)?通过.{0,100}(?:ACPI|WMI|系统服务|驱动接口|内部接口).{0,120}(?:控制|通信|连接|调用|交互)", re.IGNORECASE)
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


def _utf16_len(value: str) -> int:
    return len(value.encode("utf-16-le")) // 2


def _clauses(value: str, punctuation: str) -> list[tuple[str, str]]:
    """Split prose at outer punctuation, not inside UI labels or commands."""
    clauses: list[tuple[str, str]] = []
    stack: list[str] = []
    pairs = {"“": "”", "‘": "’", '"': '"', "`": "`", "（": "）", "(": ")", "【": "】", "[": "]"}
    start = 0
    for index, char in enumerate(value):
        if stack and char == stack[-1]:
            stack.pop()
        elif char in pairs and (not stack or stack[-1] not in ('"', "`", "”", "’")):
            stack.append(pairs[char])
        elif not stack and char in punctuation:
            clauses.append((value[start:index], char))
            start = index + 1
    clauses.append((value[start:], ""))
    return clauses


def _clean_prose(value: Any, limit: int, *, public: bool) -> str:
    value = _text(value, limit)
    if not value:
        return ""
    kept = []
    for raw, separator in _clauses(value, "。；;！？!?，,"):
        clause = raw.strip()
        if not clause or _FILLER.search(clause) or (_HOST_CLAIM if public else _RUNTIME_CLAIM).search(clause):
            continue
        rendered = _ATTRIBUTION.sub("", clause).strip()
        if rendered and not _FILLER.search(rendered):
            kept.append((" " if kept and raw.startswith(" ") else "") + rendered + separator)
    return "".join(kept).rstrip("；;，,。！？!?").strip()


def _public_parts(value: str, web_ids: set[str]) -> list[tuple[str, list[str]]]:
    """Honor independently cited clauses without lending their citations to neighboring text."""
    if PATH_OR_URL.search(value):
        return []  # Don't split a URL/path into fragments at a semicolon.
    suffix = _REF_SUFFIX.search(value)
    if suffix and not REF.search(value[:suffix.start()]):
        pieces = [value]
    else:
        pieces = [piece for piece, _ in _clauses(value, "。；;")]
    result = []
    for piece in pieces:
        refs = _REF_SUFFIX.search(piece)
        if not refs:
            continue
        cited = list(dict.fromkeys(REF.findall(refs.group())))
        body = piece[:refs.start()].strip()
        if REF.search(body) or any(ref not in web_ids for ref in cited):
            continue
        text = _clean_prose(body, 1440, public=True)
        if text:
            result.append((text, cited[:5]))
    return result


def _usage_actions(value: str) -> str:
    # Architecture and low-level plumbing are not user operations; keep an
    # independently actionable neighbor in the same cited sentence.
    kept = []
    for raw, separator in _clauses(value, "。；;！？!?，,"):
        if raw.strip() and not _IMPLEMENTATION_DETAIL.search(raw.strip()):
            kept.append(raw + separator)
    return "".join(kept).strip().rstrip("；;，,。！？!?").strip()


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
            # A successful metadata read confirms the scoped manifest exists.
            # It is not a CHECK and does not prove any declared dependency.
            add(data.get("relativePath"), "path", path=True)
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
    public_lines: dict[str, list[str]] = {label: [] for label in PUBLIC_HEADINGS}
    public_seen: dict[str, set[str]] = {label: set() for label in PUBLIC_HEADINGS}
    highlights: dict[str, tuple[int, str, str, list[str]]] = {}
    components: dict[tuple[str, str], dict[str, Any]] = {}

    def highlight(matches: list[tuple[str, tuple[str, str, str]]], role: str = "", note: str = "") -> None:
        ref, fact = max(matches, key=lambda row: FACT_WEIGHT[row[1][1]])
        name, kind, _ = fact
        if _routine_artifact(name, verified_specialized=kind == "file" and role in ("EXTENSION", "MODEL") and bool(note)):
            return
        quality = FACT_WEIGHT[kind] + (2 if role in ("ENVIRONMENT", "EXTENSION", "MODEL", "ENTRY_POINT") else int(bool(role)))
        if note:
            quality += 1
        key = _key(name)
        if key not in highlights or quality > highlights[key][0]:
            highlights[key] = (quality, role, _local_line(fact, note), [ref])

    for raw in reply.splitlines():
        raw = re.sub(r"^(?:[-*]\s+|\d+[.)、]\s*|#{1,4}\s+)", "", raw.strip())
        raw = _BOLD_LABEL.sub(r"\1：", raw)
        public = PUBLIC.fullmatch(raw)
        if public:
            label = _PUBLIC_ALIASES[public[1]]
            count_limit, length_limit = _PUBLIC_LIMITS[label]
            for content, refs in _public_parts(public[2], web_ids):
                if label == "使用方法":
                    content = _usage_actions(content)
                    if not content:
                        continue
                text_key = _key(content)
                line = _cited(f"{label}：{content}", refs)
                if (len(public_lines[label]) < count_limit and text_key not in public_seen[label]
                        and _utf16_len("\n".join([*public_lines[label], line])) <= length_limit):
                    public_lines[label].append(line)
                    public_seen[label].add(text_key)
            continue
        suffix = _REF_SUFFIX.search(raw)
        if not suffix:
            continue
        refs = list(dict.fromkeys(REF.findall(suffix.group())))
        body = raw[:suffix.start()].strip()
        if REF.search(body):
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
        description = _clean_prose(component[3], 240, public=False)
        if _routine_artifact(name, verified_specialized=bool(description)
                             and kind in ("EXTENSION", "MODEL")
                             and any(fact[1] == "file" for _, fact in matches)):
            continue
        current = components.setdefault(key, {"name": name, "kind": kind, "description": description, "evidenceIds": []})
        if not current["description"] and description:
            current["description"] = description
        current["evidenceIds"] = list(dict.fromkeys(current["evidenceIds"] + [ref for ref, _ in matches]))[:4]
        highlight(matches, kind, description)
    lines: list[str] = []

    def append(line: str) -> None:
        if _utf16_len("\n".join([*lines, line])) <= 4096:
            lines.append(line)

    # Leave some room for local evidence even when public sources are verbose.
    for label in PUBLIC_HEADINGS:
        for line in public_lines[label]:
            if not highlights or _utf16_len("\n".join([*lines, line])) <= 3420:
                append(line)

    # Give each meaningful branch space ahead of a long list of neighbors.
    # Up to three untyped observations can supplement the typed evidence; they
    # cannot turn a directory listing into the whole report.
    buckets: dict[str, list[tuple[int, str, str, list[str]]]] = {}
    role_order = ("ENTRY_POINT", "ENVIRONMENT", "EXTENSION", "MODEL", "COMPONENT", "")
    for highlight_row in sorted(highlights.values(), key=lambda entry: -entry[0]):
        buckets.setdefault(highlight_row[1], []).append(highlight_row)
    selected: list[tuple[int, str, str, list[str]]] = []
    for depth in range(3):
        for role in role_order:
            if (group := buckets.get(role, [])) and depth < len(group):
                selected.append(group[depth])
    for _, _, line, refs in sorted(selected[:8], key=lambda entry: role_order.index(entry[1])):
        append(_cited(line, refs))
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
    return "\n".join(_cited(_local_line(fact), [ref]) for ref, fact in matches)


def entry_point_check(components: list[dict[str, Any]], observations: list[dict[str, Any]],
                      allowed_scopes: list[str], description: str = "") -> dict[str, Any] | None:
    """Select an exact observed file for a single, existing read-only CHECK."""
    refs: dict[str, set[str]] = {}
    for item in components:
        if item.get("kind") == "ENTRY_POINT":
            refs.setdefault(_key(item["name"]), set()).update(item.get("evidenceIds", []))
    nominated: set[tuple[str, str]] = set()
    for line in description.splitlines():
        suffix = _REF_SUFFIX.search(line)
        if suffix:
            # Only the already-rendered local file anchor can nominate a CHECK.
            # Public prose and component notes cannot do so.
            found = re.fullmatch(r"本机发现：(.+?)（找到文件）(?:；用途线索：[^\n]+)?", line[:suffix.start()])
            if (found and found[1].casefold().endswith(ENTRY_SUFFIXES) and not _routine_artifact(found[1])):
                nominated.update((ref, _key(found[1])) for ref in REF.findall(suffix.group()) if ref.startswith("e"))
    if not refs and not nominated:
        return None
    checked: set[tuple[str, str]] = set()
    paths_by_scope: dict[str, list[str]] = {}
    nominated_matches: dict[tuple[str, str], set[tuple[str, str]]] = {}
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
            ident = obs.get("id")
            if ident in refs.get(leaf, set()):
                paths_by_scope.setdefault(scope, []).append(path)
            if (ident, leaf) in nominated:
                nominated_matches.setdefault((ident, leaf), set()).add((scope, path))
    for choices in nominated_matches.values():
        if len(choices) == 1:
            scope, path = next(iter(choices))
            paths_by_scope.setdefault(scope, []).append(path)
    for scope, paths in paths_by_scope.items():
        unverified = list(dict.fromkeys(path for path in paths if (scope, _key(path)) not in checked))
        if unverified:
            return {"scope": scope, "paths": unverified[:3]}
    return None
