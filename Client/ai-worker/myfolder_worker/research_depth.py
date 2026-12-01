"""Bounded follow-up candidates derived from already observed product files."""

from __future__ import annotations

import json
import re
import unicodedata
from typing import Any

_BRANCHES = {
    "envs", "environments", "conda-meta", "plugins", "extensions", "components",
    "modules", "models", "services", "drivers", "addons", "packages",
}
_MANIFESTS = {
    "appxmanifest.xml", "manifest.json", "manifest.xml", "package.json", "plugin.json",
    "extension.json", "component.json", "model.json", "environment.json", "product.json",
    "build-info.json", "version.json",
}
_GENERIC = {"bin", "lib", "include", "locales", "lang", "cache", "logs", "temp", "data",
            "node_modules", "runtime", "resources"}
_FOCUS = {
    "ENVIRONMENTS": {"envs", "environments", "conda-meta", "packages"},
    "EXTENSIONS": {"plugins", "extensions", "addons"},
    "MODELS": {"models"},
    "COMPONENTS": {"components", "modules", "services", "drivers"},
}


def _path(value: Any) -> str:
    if not isinstance(value, str) or len(value) > 512:
        return ""
    value = value.replace("\\", "/")
    if (not value or ":" in value or "[REDACTED]" in value or any(
            unicodedata.category(ch).startswith("C") for ch in value)
            or any(part in ("", ".", "..") or part.startswith(".") for part in value.split("/"))):
        return ""
    return value


def depth_candidates(observations: list[dict[str, Any]], topic: str) -> list[dict[str, Any]]:
    """Choose only positive tool-returned rows, inside a concrete product root.

    No generated file names, recursion across shared roots or executable calls.
    The normal Qt gate still revalidates every relative target.
    """
    candidates: dict[tuple[str, str], tuple[int, str, str]] = {}
    focus = _FOCUS.get(topic, set())
    for item in observations:
        if not item.get("ok") or not item.get("outputShared") or item.get("tool") not in ("list_files", "find_files"):
            continue
        try:
            data = json.loads(item["result"])
        except (KeyError, ValueError, TypeError):
            continue
        if not isinstance(data, dict) or data.get("scope") != "software":
            continue
        field = "entries" if item["tool"] == "list_files" else "matches"
        rows = data.get(field)
        if not isinstance(rows, list):
            continue
        for row in rows:
            if not isinstance(row, dict):
                continue
            relative = _path(row.get("relativePath"))
            if not relative and field == "entries" and "relativePath" not in row:
                base, name = data.get("relativeDirectory"), row.get("name")
                if isinstance(base, str) and isinstance(name, str) and "/" not in name and "\\" not in name:
                    relative = _path(name if base == "." else f"{base}/{name}")
            if not relative:
                continue
            parts = relative.casefold().split("/")
            leaf, parents = parts[-1], set(parts[:-1])
            if len(parts) > 6 or parents & _GENERIC:
                continue
            if row.get("type") == "FILE" and (leaf in _MANIFESTS or leaf.endswith(".manifest")):
                tool = "read_metadata"
                score = 80 if parents & _BRANCHES else 45
            elif row.get("type") == "DIRECTORY" and leaf in _BRANCHES:
                tool = "list_files"
                score = 70 if leaf in focus else 55
            elif (row.get("type") == "DIRECTORY" and parents & _BRANCHES and leaf not in _GENERIC
                  and not re.fullmatch(r"\d+(?:[._-]\d+)*|[a-p]{32}|[0-9a-f]{32,64}", leaf)):
                tool = "list_files"
                score = 64 if parents & focus else 54
            else:
                continue
            key = (tool, relative.casefold())
            candidates.setdefault(key, (score, tool, relative))
    return [{"action": "tool", "tool": tool, "arguments": {"scope": "software", "relativePath": path},
             "reason": "沿已观察到的软件组件或清单继续核对"}
            for _, tool, path in sorted(candidates.values(), key=lambda row: -row[0])]
