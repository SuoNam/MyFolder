"""Exercise the new coverage loop with targeted offline Qt/model fixtures."""

import json
import unittest

import httpx

from myfolder_worker.flow import ExplorationFlow, parse_research_lookup
from myfolder_worker.model_client import ModelClient
from myfolder_worker.models import Job, WorkerError


class ResearchDepthTest(unittest.IsolatedAsyncioTestCase):
    def make_flow(self, kind, search, replies, tool, *, progress=lambda _: None, max_steps=8):
        job = Job.model_validate({
            "kind": kind, "software": {"softwareId": "fixture", "name": "Example Tool", "publisher": "Example",
                                       "version": "1.0", "installLocation": "C:/private-not-for-search"},
            "model": {"baseUrl": "http://127.0.0.1:1234/v1", "model": "mock"},
            "shareToolOutput": kind == "EXPLORE", "automatic": True, "plainDescription": True,
            "researchSoftware": True, "deepResearch": True,
            "researchScopes": ["software"] if kind == "EXPLORE" else [],
            "budget": {"maxSteps": max_steps},
        })
        answers = iter(replies)

        async def provider(request):
            if request.url.path == "/v1/tools/search":
                req = json.loads(request.content)
                self.assertNotIn("private-not-for-search", req["query"])
                return search(req["query"])
            messages = json.loads(request.content)["messages"]
            payload = json.loads(messages[1]["content"])
            if "kind" not in payload:
                reply = "COMPONENTS"
            else:
                answer = next(answers)
                reply = answer(payload, messages) if callable(answer) else answer
            return httpx.Response(200, json={"choices": [{"message": {"content": reply}}]})

        return ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, progress)

    @staticmethod
    def docs(url, summary):
        return httpx.Response(200, json={"results": [{"title": "Product manual", "url": url, "summary": summary}]})

    async def test_filler_method_triggers_targeted_lookup_and_keeps_earlier_content(self):
        queries = []

        def search(query):
            queries.append(query)
            if len(queries) == 1:
                return self.docs("https://example.com/overview", "Tool switches hardware modes.")
            return self.docs("https://example.com/manual", "Choose Performance on Device -> Mode.")

        def detailed(payload, _):
            self.assertEqual(payload["webFollowups"]["USAGE"], "ADDED")
            self.assertNotIn("USAGE", payload["availableLookups"])
            self.assertEqual([doc["id"] for doc in payload["webSources"]], ["w1", "w2"])
            self.assertIn("软件用途", payload["earlierReport"])
            return "使用方法：进入设备页的模式菜单，选择性能模式 [w2]\n使用条件：需支持性能模式的设备 [w2]"

        async def tool(*args):
            self.fail(f"Metadata-only research requested a local tool: {args}")

        flow = self.make_flow("IDENTIFY", search, [
            ("软件用途：切换硬件模式 [w1]\n使用方法：公开资料未给出明确的界面操作步骤；"
             "资料提到其通过 BIOS 的 ACPI/WMI 对象控制笔记本，若提示“BIOS 不支持”可查看安装日志排查 [w1]"),
            detailed], tool)
        result = await flow.run()
        self.assertEqual(len(queries), 2)
        self.assertNotEqual(queries[0], queries[1])
        self.assertIn("软件用途：切换硬件模式", result["description"])
        self.assertIn("进入设备页的模式菜单", result["description"])
        self.assertIn("使用条件", result["description"])
        self.assertNotIn("未给出", result["description"])
        self.assertNotIn("ACPI", result["description"])
        self.assertEqual([doc["id"] for doc in result["researchSources"]], ["w1", "w2"])

    async def test_shallow_root_listing_is_followed_by_component_and_manifest(self):
        calls = []
        report = "软件用途：导出报表 [w1]\n使用方法：打开菜单后选择导出 [w1]"

        async def tool(name, args, _):
            calls.append((name, args["relativePath"]))
            if args["relativePath"] == ".":
                return {"ok": True, "data": {"scope": "software", "relativeDirectory": ".", "entries": [
                    {"name": "components", "relativePath": "components", "type": "DIRECTORY"},
                    {"name": "cache", "relativePath": "cache", "type": "DIRECTORY"}]}}
            if args["relativePath"] == "components":
                return {"ok": True, "data": {"scope": "software", "relativeDirectory": "components", "entries": [
                    {"name": "manifest.json", "relativePath": "components/manifest.json", "type": "FILE"}]}}
            self.assertEqual(args["relativePath"], "components/manifest.json")
            return {"ok": True, "data": {"scope": "software", "relativePath": "components/manifest.json",
                                        "name": "ExportBridge", "version": "2.0"}}

        def enrich(payload, _):
            self.assertEqual(len(payload["toolResults"]), 3)
            return ("功能与场景：导出适用格式的报表 [w1]\n"
                    "发现项：COMPONENT | ExportBridge | 清单中声明了报表导出组件 [e3]")

        flow = self.make_flow("EXPLORE", lambda _: self.docs("https://example.com/usage", "Export reports."),
                              ["LIST: .", report, report, enrich], tool)
        result = await flow.run()
        self.assertEqual(calls, [("list_files", "."), ("list_files", "components"),
                                 ("read_metadata", "components/manifest.json")])
        self.assertIn("打开菜单后选择导出", result["description"])
        self.assertIn("功能与场景：导出适用格式的报表", result["description"])
        self.assertEqual(result["researchComponents"][0]["name"], "ExportBridge")

    async def test_failed_followup_keeps_valid_draft_without_inventing_usage(self):
        events, queries = [], []

        def search(query):
            queries.append(query)
            return self.docs("https://example.com/overview", "Controls keyboard lighting.") if len(queries) == 1 else httpx.Response(503)

        async def tool(*args):
            self.fail(f"Unexpected local tool {args}")

        flow = self.make_flow("IDENTIFY", search, ["软件用途：调整键盘灯光 [w1]", "结束"], tool, progress=events.append)
        result = await flow.run()
        self.assertEqual(len(queries), 2)
        self.assertEqual(result["description"], "软件用途：调整键盘灯光 [w1]")
        self.assertTrue(any(e.get("focus") == "USAGE" and e["stage"] == "WEB_RESEARCH_UNAVAILABLE" for e in events))

    async def test_optional_local_review_does_not_discard_existing_report(self):
        calls, events = [], []
        report = "软件用途：查看文档 [w1]\n使用方法：在工具栏点击打开并选择文档 [w1]"

        async def tool(name, args, _):
            calls.append(args["relativePath"])
            if len(calls) == 1:
                return {"ok": True, "data": {"scope": "software", "relativeDirectory": ".", "entries": [
                    {"name": "plugins", "relativePath": "plugins", "type": "DIRECTORY"}]}}
            raise WorkerError("TOOL_RESULT_INVALID", "Fixture unavailable")

        flow = self.make_flow("EXPLORE", lambda _: self.docs("https://example.com/usage", "Choose Open."),
                              ["LIST: .", report], tool, progress=events.append)
        result = await flow.run()
        self.assertEqual(calls, [".", "plugins"])
        self.assertEqual(result["description"], report)
        self.assertTrue(any(e["stage"] == "RESEARCH_PARTIAL_REPORT" for e in events))

    def test_lookup_rejects_arbitrary_queries_mixing_and_reuse(self):
        self.assertEqual(parse_research_lookup("LOOKUP: TASKS", ["TASKS"]), {"action": "lookup", "intent": "TASKS"})
        for reply, allowed in (
            ("LOOKUP: USAGE https://example.com", ["USAGE"]),
            ("LOOKUP: USAGE\nLIST: .", ["USAGE"]),
            ("LOOKUP: STRUCTURE", ["USAGE"]),
        ):
            with self.subTest(reply=reply), self.assertRaises(WorkerError):
                parse_research_lookup(reply, allowed)
