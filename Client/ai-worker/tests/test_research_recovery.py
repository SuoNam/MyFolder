import json
import unittest

import httpx

from myfolder_worker.flow import ExplorationFlow
from myfolder_worker.model_client import ModelClient
from myfolder_worker.models import Job, WorkerError


def recovery_job() -> Job:
    return Job.model_validate({
        "kind": "EXPLORE",
        "software": {"name": "7-Zip", "softwareId": "fixture"},
        "model": {"baseUrl": "http://127.0.0.1:7/v1", "model": "test-model", "apiKey": "fixture-key-not-a-real-secret"},
        "shareToolOutput": True, "plainDescription": True, "automatic": True, "researchSoftware": True,
        "researchScopes": ["software"],
    })


def search_results() -> dict:
    return {"results": [
        {"title": "7-Zip File Manager help", "url": "https://docs.example.com/7zip", "summary": "Select an archive and click Extract."},
        {"title": "Other tools", "url": "https://docs.example.com/other", "summary": "Unrelated documentation."},
    ]}


def model_reply(reply: str) -> httpx.Response:
    return httpx.Response(200, json={"choices": [{"message": {"content": reply}}]})


class ResearchRecoveryTest(unittest.IsolatedAsyncioTestCase):
    async def test_repeated_check_saves_existing_evidence_without_reexecuting(self):
        job = recovery_job()
        requests, tools, progress = [], [], []
        first = 'CHECK: ["bin/7z.exe"]'
        duplicate = 'CHECK: {"scope":"software","paths":["./bin/7z.exe","bin/7z.exe"]}'

        async def provider(request):
            if request.url.path.endswith("/tools/search"):
                return httpx.Response(200, json=search_results())
            messages = json.loads(request.content)["messages"]
            payload = json.loads(messages[1]["content"])
            if "kind" not in payload:
                return model_reply("CLI")
            requests.append((payload, messages[-1]["content"]))
            return model_reply(first if len(requests) == 1 else duplicate)

        async def tool(name, args, _):
            tools.append((name, args))
            return {"ok": True, "code": "RESEARCH_FILES_CHECKED",
                    "data": {"files": [{"relativePath": "bin/7z.exe", "state": "PRESENT"}]}}

        flow = ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, progress.append)
        result = await flow.run()
        self.assertEqual(len(tools), 1)
        self.assertEqual(len(requests), 4)  # original, duplicate, repair, forced summary
        self.assertIn("e1", requests[2][1])
        self.assertTrue(requests[-1][0]["summaryOnly"])
        self.assertFalse(requests[-1][0]["canList"])
        history = requests[-1][0]["triedQueries"]
        self.assertEqual(history, [{"tool": "CHECK", "arguments": {"scope": "software", "paths": ["bin/7z.exe"]},
                                    "evidenceId": "e1", "outcome": "RETURNED", "code": "RESEARCH_FILES_CHECKED",
                                    "visibleMatches": 1}])
        self.assertEqual(result["steps"], 1)
        self.assertIn("7z.exe", result["description"])
        self.assertEqual(result["capabilities"][0]["evidenceIds"], ["e1"])
        self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")
        self.assertNotIn("researchSources", result)
        self.assertEqual(progress[-1]["stage"], "RESEARCH_PARTIAL_REPORT")
        self.assertEqual(progress[-1]["code"], "RESEARCH_QUERY_ALREADY_TRIED")
        self.assertIn("相同的查询", progress[-1]["message"])

    async def test_failed_query_history_exposes_result_code_but_never_absolute_path(self):
        job = recovery_job()
        invalid_path = "C:/Users/private-workspace"
        key = job.model.apiKey.get_secret_value()

        async def provider(request):
            if request.url.path.endswith("/tools/search"):
                return httpx.Response(200, json=search_results())
            messages = json.loads(request.content)["messages"]
            payload = json.loads(messages[1]["content"])
            if "kind" not in payload:
                return model_reply("CLI")
            if not payload["triedQueries"]:
                return model_reply(f"LIST: {invalid_path}/{key}")
            self.assertNotIn(invalid_path, messages[1]["content"])
            self.assertNotIn(key, messages[1]["content"])
            self.assertEqual(payload["triedQueries"], [
                {"tool": "LIST", "arguments": {"scope": "software", "path": "[已隐藏路径]"},
                 "evidenceId": "e1", "outcome": "FAILED", "code": "TOOL_PATH_DENIED"}])
            return model_reply("使用方法：在文件管理器选中压缩包，点击解压。 [w1]")

        async def tool(name, args, _):
            self.assertEqual(name, "list_files")
            self.assertTrue(args["relativePath"].startswith(invalid_path))
            return {"ok": False, "code": "TOOL_PATH_DENIED", "message": args["relativePath"]}

        result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _: None).run()
        self.assertIn("点击解压", result["description"])
        self.assertEqual([source["id"] for source in result["researchSources"]], ["w1"])
        self.assertEqual(result["capabilities"][0]["evidenceIds"], [])

    async def test_optional_usage_refinement_and_key_check_preserve_existing_report(self):
        job = recovery_job()
        tools, prompts = [], []

        async def provider(request):
            if request.url.path.endswith("/tools/search"):
                return httpx.Response(200, json=search_results())
            messages = json.loads(request.content)["messages"]
            payload = json.loads(messages[1]["content"])
            if "kind" not in payload:
                return model_reply("CLI")
            prompts.append(payload)
            if payload.get("summaryOnly"):
                self.assertIn("只补公开资料", messages[-1]["content"])
                return model_reply("使用方法：在文件管理器选中压缩包，点击解压。 [w1]")
            if not payload["toolResults"]:
                return model_reply("LIST: .")
            return model_reply("本机发现：7z.exe [e1]\n发现项：ENTRY_POINT | 7z.exe | 命令行入口 [e1]")

        async def tool(name, args, _):
            tools.append((name, args))
            if name == "list_files":
                return {"ok": True, "code": "RESEARCH_FILES_LISTED",
                        "data": {"scope": "software", "entries": [
                            {"name": "7z.exe", "relativePath": "bin/7z.exe", "type": "FILE"}]}}
            self.assertEqual(name, "check_files")
            self.assertEqual(args, {"scope": "software", "paths": ["bin/7z.exe"]})
            return {"ok": True, "code": "RESEARCH_FILES_CHECKED",
                    "data": {"scope": "software", "files": [{"relativePath": "bin/7z.exe", "state": "PRESENT"}]}}

        flow = ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _: None)
        result = await flow.run()
        self.assertEqual(len(prompts), 3)
        self.assertEqual([name for name, _ in tools], ["list_files", "check_files"])
        self.assertTrue(result["description"].startswith("使用方法："))
        self.assertIn("7z.exe", result["description"])
        self.assertEqual([row["name"] for row in result["researchComponents"]], ["7z.exe"])
        self.assertEqual(result["steps"], 2)
        self.assertEqual(result["evidence"][-1]["code"], "RESEARCH_FILES_CHECKED")

    async def test_invalid_token_from_required_call_is_not_hidden_as_a_partial_result(self):
        job = recovery_job()

        async def provider(request):
            if request.url.path.endswith("/tools/search"):
                return httpx.Response(200, json=search_results())
            messages = json.loads(request.content)["messages"]
            payload = json.loads(messages[1]["content"])
            if "kind" not in payload:
                return model_reply("CLI")
            return httpx.Response(401) if payload["toolResults"] else model_reply('CHECK: ["bin/7z.exe"]')

        async def tool(*_):
            return {"ok": True, "code": "RESEARCH_FILES_CHECKED",
                    "data": {"files": [{"relativePath": "bin/7z.exe", "state": "PRESENT"}]}}

        flow = ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _: None)
        with self.assertRaises(WorkerError) as failure:
            await flow.run()
        self.assertEqual(failure.exception.code, "MODEL_HTTP_ERROR")
