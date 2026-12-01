"""Offline product-level fixtures for the per-software research flow."""

import json
import os
import unittest
from unittest.mock import patch

import httpx

from myfolder_worker.flow import ExplorationFlow
from myfolder_worker.model_client import ModelClient
from myfolder_worker.models import Job


def data_from(payload, index=-1):
    """Read the actual observation sent to the mock model, not the tool fixture."""
    data = payload["toolResults"][index]["result"]
    return json.loads(data) if isinstance(data, str) else data


class ResearchScenarioTest(unittest.IsolatedAsyncioTestCase):
    async def research(self, software, topic, answers, tools, *, kind="EXPLORE", scopes=("software",), source):
        job = Job.model_validate({
            "kind": kind,
            "software": {"softwareId": "test-software", "name": software, "platform": "windows",
                         "softwareRootAvailable": "software" in scopes, "installLocation": "PRIVATE-LOCAL-ROOT"},
            "model": {"baseUrl": "http://127.0.0.1:1234/v1", "model": "mock", "apiKey": "mock-key"},
            "automatic": True, "researchSoftware": True, "plainDescription": True,
            "shareToolOutput": True, "researchScopes": list(scopes),
        })
        agenda = iter(answers)
        expected_tools = iter(tools)
        events = []

        async def provider(request):
            body = json.loads(request.content)
            self.assertNotIn(b"PRIVATE-LOCAL-ROOT", request.content)
            if request.url.path == "/v1/tools/search":
                self.assertNotIn("search", events, "one public lookup belongs to this software")
                self.assertIn(software, body["query"])
                events.append("search")
                return httpx.Response(200, json={"results": [{"url": "https://docs.example.com/product",
                                                              "title": "Product documentation", "summary": source}]})
            self.assertEqual(request.url.path, "/v1/chat/completions")
            payload = json.loads(body["messages"][1]["content"])
            if "kind" not in payload:
                self.assertEqual(events, [])
                events.append("plan")
                content = topic
            else:
                self.assertIn("search", events)
                answer = next(agenda, None)
                self.assertIsNotNone(answer, "unexpected additional model call")
                content = answer(payload) if callable(answer) else answer
            return httpx.Response(200, json={"choices": [{"message": {"content": content}}]})

        async def tool(name, args, _):
            expected = next(expected_tools, None)
            self.assertIsNotNone(expected, f"unexpected tool call: {name}")
            expected_name, expected_args, result = expected
            self.assertEqual((name, args), (expected_name, expected_args))
            events.append(name)
            return result

        with patch.dict(os.environ, {"LANGSMITH_TRACING": "false", "LANGCHAIN_TRACING_V2": "false"}):
            result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _: None).run()
        self.assertIsNone(next(agenda, None), "the model did not complete the expected investigation")
        self.assertIsNone(next(expected_tools, None), "the flow stopped before investigating all expected tools")
        if kind == "EXPLORE":
            self.assertEqual(events[:2], ["plan", "search"])
        else:
            self.assertEqual(events, ["search"])
        self.assertEqual(len(result["capabilities"]), 1, "the UI still has one software description row")
        self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")
        return result

    async def test_conda_continues_search_and_keeps_disjoint_environments(self):
        cursor = "cded02a4-bfdc-4ca2-bb00-a7530897c2c6"
        query = {"path": "envs", "name": "conda-meta", "kind": "DIRECTORY", "depth": 5}
        search_args = {"relativePath": "envs", "name": "conda-meta", "kind": "DIRECTORY", "depth": 5}

        def second_page(payload):
            first = data_from(payload)
            self.assertEqual(first["page"], 1)
            self.assertTrue(first["hasMore"])
            self.assertEqual(first["matches"][0]["relativePath"], "envs/vision/conda-meta")
            return "FIND: " + json.dumps({**query, "cursor": first["nextCursor"]})

        def vision_manifest(payload):
            second = data_from(payload)
            self.assertEqual(second["page"], 2)
            self.assertFalse(second["hasMore"])
            self.assertEqual(second["matches"][0]["relativePath"], "envs/analytics/conda-meta")
            return 'READ_METADATA: {"path":"envs/vision/conda-meta/opencv.json"}'

        def answer(payload):
            self.assertIn("opencv", json.dumps(data_from(payload, 2)))
            self.assertIn("pandas", json.dumps(data_from(payload)))
            return ("软件用途：管理独立的环境及每个环境的软件包 [w1]\n"
                    "本机发现：vision [e1]\n"
                    "本机发现：opencv [e3]\n"
                    "本机发现：analytics [e2]\n"
                    "本机发现：pandas [e4]\n"
                    "本机发现：phantom [e3]\n"
                    "发现项：ENVIRONMENT | vision | 有 OpenCV 图像处理包的线索 [e1][e3]\n"
                    "发现项：ENVIRONMENT | analytics | 有 pandas 表格分析包的线索 [e2][e4]\n"
                    "发现项：ENVIRONMENT | phantom | 与本机证据无关的环境 [e3]")

        result = await self.research("Conda", "ENVIRONMENTS", ["FIND: " + json.dumps(query), second_page,
            vision_manifest, 'READ_METADATA: {"path":"envs/analytics/conda-meta/pandas.json"}', answer], [
                ("find_files", search_args, {"ok": True, "data": {"page": 1, "returned": 1, "hasMore": True,
                    "nextCursor": cursor, "matches": [{"relativePath": "envs/vision/conda-meta", "type": "DIRECTORY"}]}}),
                ("find_files", {**search_args, "cursor": cursor}, {"ok": True, "data": {"page": 2,
                    "returned": 1, "hasMore": False, "nextCursor": "",
                    "matches": [{"relativePath": "envs/analytics/conda-meta", "type": "DIRECTORY"}]}}),
                ("read_metadata", {"relativePath": "envs/vision/conda-meta/opencv.json"}, {"ok": True,
                    "data": {"name": "opencv", "version": "4.10", "relativePath": "envs/vision/conda-meta/opencv.json"}}),
                ("read_metadata", {"relativePath": "envs/analytics/conda-meta/pandas.json"}, {"ok": True,
                    "data": {"name": "pandas", "version": "2.2", "relativePath": "envs/analytics/conda-meta/pandas.json"}}),
            ], source="Conda manages separate named environments and tracks packages for each environment.")
        components = {row["name"]: row for row in result["researchComponents"]}
        self.assertEqual(set(components), {"vision", "analytics"})
        for name, proofs in (("vision", {"e1", "e3"}), ("analytics", {"e2", "e4"})):
            self.assertEqual(components[name]["kind"], "ENVIRONMENT")
            self.assertTrue(set(components[name]["evidenceIds"]))
            self.assertLessEqual(set(components[name]["evidenceIds"]), proofs)
        self.assertNotIn("发现项", result["description"])
        self.assertNotIn("phantom", result["description"])
        self.assertIn("OpenCV", result["description"])
        self.assertIn("pandas", result["description"])

    async def test_vscode_extension_does_not_turn_a_declared_dependency_into_an_installed_extension(self):
        manifest = "vscode/extensions/fixture-linter/package.json"
        result = await self.research("VS Code", "EXTENSIONS", [
            f'READ_METADATA: {{"scope":"scan_1","path":"{manifest}"}}',
            "软件用途：通过扩展给编辑器添加功能 [w1]\n"
            "本机发现：fixture-linter [e1]\n"
            "发现项：EXTENSION | fixture-linter | 代码检查扩展 [e1]\n"
            "发现项：EXTENSION | ghost-dependency | 假定已安装的插件 [e1]",
        ], [("read_metadata", {"scope": "scan_1", "relativePath": manifest}, {"ok": True, "data": {
            "scope": "scan_1", "relativePath": manifest, "name": "fixture-linter", "version": "1.2.3",
            "declaredDependencies": [{"name": "ghost-dependency", "requirement": "^2"}],
        }})], scopes=("scan_1",), source="VS Code supports extensions defined by package manifests.")
        self.assertEqual([(row["kind"], row["name"]) for row in result["researchComponents"]],
                         [("EXTENSION", "fixture-linter")])
        self.assertNotIn("假定已安装", result["description"])

    async def test_7zip_names_console_entry_but_leaves_running_it_to_verification(self):
        result = await self.research("7-Zip", "CLI", [
            'CHECK: ["7z.exe"]',
            "本机发现：7z.exe [e1]\n"
            "软件用途：管理并解压压缩归档 [w1]\n"
            "使用方法：可用 x 子命令解压归档 [w1]\n"
            "发现项：ENTRY_POINT | 7z.exe | 命令行归档工具 [e1]",
        ], [("check_files", {"paths": ["7z.exe"]}, {"ok": True, "data": {"files": [{
            "relativePath": "7z.exe", "state": "PRESENT", "binaryFormat": "PE", "binaryKind": "CONSOLE",
        }]}})], source="The x command extracts archive contents with full paths.")
        self.assertIn("7z.exe", result["description"])
        self.assertIn("可用 x 子命令解压归档", result["description"])
        self.assertTrue(result["description"].startswith("软件用途：管理并解压压缩归档 [w1]\n使用方法："))
        self.assertEqual([(row["kind"], row["name"]) for row in result["researchComponents"]],
                         [("ENTRY_POINT", "7z.exe")])

    async def test_chrome_hosted_web_app_public_use_does_not_prove_native_client(self):
        result = await self.research("Example Chat", "INSTALLATION", [
            "通用用法：在浏览器里打开网页应用 [w1]\n"
            "本机发现：ExampleChat.exe [w1]\n"
            "发现项：ENTRY_POINT | ExampleChat.exe | 独立桌面客户端 [w1]",
        ], [], kind="IDENTIFY", scopes=(), source="Chrome hosts Example Chat as a web application.")
        self.assertIn("在浏览器里打开网页应用", result["description"])
        self.assertNotIn("ExampleChat.exe", result["description"])
        self.assertFalse(result.get("researchComponents"))

    async def test_stale_uninstall_record_does_not_create_a_local_capability(self):
        result = await self.research("Missing App", "INSTALLATION", [
            "LIST: .", 'FIND: {"path":".","suffix":"exe"}', 'CHECK: ["missing.exe"]',
            "通用用法：管理文档 [w1]\n"
            "本机发现：missing.exe [e1][e2][e3]\n"
            "发现项：ENTRY_POINT | missing.exe | 假定存在的程序 [e3]",
        ], [
            ("list_files", {"relativePath": "."}, {"ok": False, "code": "TOOL_PATH_DENIED"}),
            ("find_files", {"relativePath": ".", "suffix": "exe"}, {"ok": True, "data": {"matches": [], "hasMore": False}}),
            ("check_files", {"paths": ["missing.exe"]}, {"ok": True, "data": {"files": [
                {"relativePath": "missing.exe", "state": "NOT_VERIFIED"},
            ]}}),
        ], source="Missing App was a desktop documentation manager.")
        self.assertNotIn("missing.exe", result["description"])
        self.assertFalse(result.get("researchComponents"))
        self.assertEqual(result["capabilities"][0]["evidenceIds"], [])
