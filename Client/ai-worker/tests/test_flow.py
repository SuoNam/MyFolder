import os
for _key in list(os.environ):
    if _key.startswith(("LANGCHAIN_", "LANGSMITH_", "LANGGRAPH_")):
        os.environ.pop(_key, None)
os.environ["LANGSMITH_TRACING"] = "false"
os.environ["LANGCHAIN_TRACING_V2"] = "false"

import asyncio
import json
import time
import unittest
from unittest.mock import patch
import httpx
from myfolder_worker.models import Job, WorkerError
from myfolder_worker.model_client import ModelClient
from myfolder_worker.flow import ExplorationFlow, parse_plain_tool, redact_value, research_preview
from myfolder_worker.main import strict_json


def finish(evidence=None, confidence="INFERRED"):
    return {"action": "finish", "description": "Example software", "identifiedAs": {
        "name": "Example", "category": "SOFTWARE", "purpose": "Testing", "confidence": "INFERRED"},
        "capabilities": [{"name": "Version query", "description": "Can query a version", "contains": [],
            "inferredPurpose": "Testing", "evidenceIds": evidence or [], "confidence": confidence, "availability": "UNKNOWN"}]}


class FlowTest(unittest.IsolatedAsyncioTestCase):
    def job(self, **overrides):
        value = {"kind": "EXPLORE", "software": {"softwareId": "software-A", "name": "Example", "installLocation": "DO-NOT-SHARE-PATH"},
            "model": {"baseUrl": "http://127.0.0.1:1234/v1", "model": "mock", "apiKey": "test-only-secret"}, "shareToolOutput": True}
        value.update(overrides)
        return Job.model_validate(value)

    def model(self, job, decisions, bodies):
        async def request(req):
            bodies.append(json.loads(req.content))
            value = decisions.pop(0)
            return httpx.Response(200, json={"choices": [{"message": {"content": value if isinstance(value, str) else json.dumps(value)}}], "usage": {"total_tokens": 100}})
        return ModelClient(job, httpx.MockTransport(request))

    async def test_automatic_description_accepts_prose_and_optional_directory_lookup(self):
        job = self.job(plainDescription=True)
        bodies, calls = [], []
        async def tool(name, arguments, _):
            calls.append((name, arguments))
            return {"ok": True, "evidenceId": "e1", "data": {"entries": [{"name": "example-env"}]}}
        result = await ExplorationFlow(job, self.model(job, ["LIST: envs", "Example 可管理环境；目录中观察到 example-env。"], bodies),
                                       tool, lambda _: None).run()
        self.assertEqual(calls, [("list_files", {"relativePath": "envs"})])
        self.assertEqual(result["capabilities"][0]["description"], "Example 可管理环境；目录中观察到 example-env。")
        self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")
        self.assertEqual(result["capabilities"][0]["evidenceIds"], ["e1"])
        self.assertNotIn("response_format", bodies[0])

    async def test_automatic_description_retries_one_empty_response(self):
        job = self.job(kind="IDENTIFY", plainDescription=True)
        bodies = []
        async def tool(*_): self.fail("Identify must not call tools")
        result = await ExplorationFlow(job, self.model(job, ["", "Example 提供软件管理功能。"], bodies),
                                       tool, lambda _: None).run()
        self.assertEqual(len(bodies), 2)
        self.assertEqual(result["description"], "Example 提供软件管理功能。")

    async def test_health_stage_requests_a_program_and_accepts_prose(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True)
        bodies, calls = [], []
        async def tool(name, arguments, _):
            calls.append((name, arguments))
            return {"ok": True, "data": {"exitCode": 0, "producedOutput": True}}
        result = await ExplorationFlow(job, self.model(job, [
            'CHECK: ["python.exe"]', 'RUN: {"program":"python","arguments":["--version"]}', "程序正常退出。"
        ], bodies), tool, lambda _: None).run()
        self.assertEqual(calls, [("check_files", {"paths": ["python.exe"]}),
                                 ("run_program", {"relativeExecutable": "python", "arguments": ["--version"]})])
        self.assertIn("producedOutput", bodies[-1]["messages"][-1]["content"])
        self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")
        self.assertNotIn("response_format", bodies[0])

    async def test_gui_health_requests_only_a_file_check(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True)
        bodies, calls = [], []
        async def tool(name, arguments, _):
            calls.append((name, arguments))
            return {"ok": True, "data": {"files": [{"name": "app.exe", "state": "PRESENT"}]}}
        await ExplorationFlow(job, self.model(job, ['CHECK: ["app.exe"]', "只验证了文件。"], bodies),
                              tool, lambda _: None).run()
        self.assertEqual(calls, [("check_files", {"paths": ["app.exe"]})])

    async def test_health_receives_previous_structure_before_requesting_a_tool(self):
        previous = {"description": "可管理项目环境", "capabilities": [{"name": "管理环境", "contains": ["vision"]}],
                    "observedStructure": [{"relativeDirectory": "envs", "entries": [{"name": "vision", "type": "DIRECTORY"}]}]}
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True, previousExploration=previous)
        bodies = []
        async def tool(*_):
            return {"ok": True, "data": {"files": [{"name": "history", "state": "PRESENT"}]}}
        await ExplorationFlow(job, self.model(job, ['CHECK: ["envs/vision/history"]', "文件已检查。"], bodies),
                              tool, lambda _: None).run()
        first = json.loads(bodies[0]["messages"][-1]["content"])
        self.assertEqual(first["previousExploration"], previous)
        self.assertEqual(first["toolResults"], [])
        self.assertNotIn("installLocation", first["softwareFacts"])

    async def test_health_can_select_generic_read_only_scope(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True)
        bodies, calls = [], []
        async def tool(name, args, _):
            calls.append((name, args))
            return {"ok": True, "data": {}}
        await ExplorationFlow(job, self.model(job, [
            'LIST: {"scope":"program_files","path":"Vendor/shared"}',
            'CHECK: {"scope":"system_x86","paths":["shared.dll"]}', "文件已查。"
        ], bodies), tool, lambda _: None).run()
        self.assertEqual(calls, [("list_files", {"scope": "program_files", "relativePath": "Vendor/shared"}),
                                 ("check_files", {"scope": "system_x86", "paths": ["shared.dll"]})])

    async def test_health_executes_explained_requests_instead_of_saving_them(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True)
        bodies, calls = [], []
        async def tool(name, args, _):
            calls.append((name, args))
            return {"ok": True, "data": {}}
        result = await ExplorationFlow(job, self.model(job, [
            "先查看软件目录内容，确认可核实的文件。 LIST: .",
            '先核对安装目录中的关键文件是否存在。\nCHECK: ["magick.exe"]',
            '再运行版本诊断。\nRUN: {"program":"magick.exe","arguments":["-version"]}',
            "关键文件已找到，诊断已完成。"
        ], bodies), tool, lambda _: None).run()
        self.assertEqual([name for name, _ in calls], ["list_files", "check_files", "run_program"])
        self.assertEqual(result["description"], "关键文件已找到，诊断已完成。")
        self.assertEqual(len(result["evidence"]), 3)

    async def test_malformed_or_multiple_requests_retry_then_fail_explicitly(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True)
        bodies = []
        async def tool(*_):
            self.fail("Ambiguous tool request must not execute")
        with self.assertRaises(WorkerError) as error:
            await ExplorationFlow(job, self.model(job, ['CHECK: [bad]', 'LIST: .\nCHECK: ["app.exe"]'], bodies),
                                  tool, lambda _: None).run()
        self.assertEqual(error.exception.code, "MODEL_TOOL_REQUEST_INVALID")
        self.assertIn("多个工具请求", error.exception.message)
        self.assertEqual(len(bodies), 2)
        self.assertIn('CHECK 的参数不是合法 JSON', bodies[1]["messages"][-1]["content"])
        self.assertIn('CHECK: ["app.exe"]', bodies[1]["messages"][-1]["content"])
        self.assertNotIn("[bad]", bodies[1]["messages"][-1]["content"])

    async def test_health_has_no_fixed_tool_step_limit(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True,
                       budget={"maxSteps": 1, "maxDurationMs": 60000})
        bodies, calls = [], []
        async def tool(name, args, _):
            calls.append((name, args))
            return {"ok": True, "evidenceId": f"e{len(calls)}", "data": {"files": []}}
        count = 20
        decisions = [f'CHECK: ["file{i}.dat"]' for i in range(count)] + ["完成目录证据检查。"]
        result = await ExplorationFlow(job, self.model(job, decisions, bodies), tool, lambda _: None).run()
        self.assertEqual(len(calls), count)
        self.assertEqual(result["steps"], count)
        self.assertEqual(len(result["evidence"]), count)
        self.assertNotIn("result", result["evidence"][0])
        first = json.loads(bodies[0]["messages"][1]["content"])["toolBudget"]
        last_payload = json.loads(bodies[-1]["messages"][1]["content"])
        self.assertIsNone(last_payload["toolBudget"]["fixedStepLimit"])
        self.assertEqual(last_payload["toolBudget"]["completedToolCalls"], count)
        self.assertTrue(last_payload["canList"])
        self.assertNotIn("remainingModelTokens", last_payload["toolBudget"])
        self.assertIsNone(first["remainingTimeMs"])
        self.assertIsNone(last_payload["toolBudget"]["remainingTimeMs"])

    async def test_research_plans_target_then_searches_and_keeps_evidence_backed_prose(self):
        job = self.job(kind="EXPLORE", automatic=True, plainDescription=True,
                       researchSoftware=True, researchScopes=["program_files"])
        events, messages = [], []
        answers = [
            "ENVIRONMENTS",
            "软件用途：压缩文件 [w1]",
            'LIST: {"scope":"program_files","path":"Vendor/App"}',
            'CHECK: {"scope":"program_files","paths":["Vendor/App/app.exe"]}',
            'READ_METADATA: {"path":"Vendor/App/plugins/acme/build-info.json"}',
            'READ_METADATA: {"scope":"program_files","path":"Vendor/App/plugins/acme/build-info.json"}',
            "本机发现：app.exe [e2]\n"
            "本机发现：acme [e3]\n"
            "使用方式：打开文件后选择解压 [w1]\n"
            "臆造用法 [w9]\n臆造组件 [e99]\n关键文件路径：C:/fake/app.exe [e2]"
        ]
        async def provider(request):
            if request.url.path == "/v1/tools/search":
                events.append("search")
                self.assertEqual(request.extensions["timeout"]["connect"], 8)
                self.assertEqual(request.extensions["timeout"]["read"], 20)
                self.assertLessEqual(len(json.loads(request.content)["query"]), 128)
                self.assertNotIn(b"DO-NOT-SHARE-PATH", request.content)
                self.assertIn(b"Example", request.content)
                self.assertIn(b"list local environments", request.content)
                return httpx.Response(200, json={"results":[
                    {"url":"https://docs.example.com/app", "title":"Official usage", "summary":"App compresses and extracts files. Open archive and select Extract."}
                ]})
            self.assertEqual(request.url.path, "/v1/chat/completions")
            events.append("model")
            messages.append(json.loads(request.content)["messages"])
            return httpx.Response(200, json={"choices":[{"message":{"content":answers.pop(0)}}], "usage":{"total_tokens":100}})
        async def tool(name, args, _):
            events.append(name)
            self.assertEqual(args["scope"], "program_files")
            if name == "list_files":
                self.assertEqual(args["relativePath"], "Vendor/App")
                return {"ok":True, "data":{"entries":[{"name":"app.exe","type":"FILE"}]}}
            if name == "read_metadata":
                self.assertEqual(args["relativePath"], "Vendor/App/plugins/acme/build-info.json")
                return {"ok": True, "data": {"name": "acme", "version": "2.1"}}
            return {"ok":True, "data":{"files":[{"relativePath":"Vendor/App/app.exe","state":"PRESENT"}]}}
        result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _:None).run()
        self.assertEqual(events, ["model", "search", "model", "model", "list_files", "model", "check_files",
                                  "model", "model", "read_metadata", "model"])
        self.assertEqual(result["description"], "使用方法：打开文件后选择解压 [w1]\n本机发现：app.exe（文件已核对） [e2]\n本机发现：acme（清单声明，版本 2.1） [e3]")
        self.assertEqual(result["capabilities"][0]["evidenceIds"], ["e2", "e3"])
        self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")
        self.assertEqual(result["researchSources"], [{"id":"w1","url":"https://docs.example.com/app","title":"Official usage"}])
        self.assertIn("请先用 LIST、CHECK 或 READ_METADATA", messages[2][-1]["content"])
        self.assertIn("scope 必须来自 researchScopes", messages[5][-1]["content"])
        self.assertEqual(json.loads(messages[1][1]["content"])["researchScopes"], ["program_files"])

    def test_read_metadata_accepts_only_relative_path_request_shape(self):
        request = 'READ_METADATA: {"path":"plugins/acme/info.json"}'
        tool = parse_plain_tool(request, "EXPLORE", True, research=True)
        self.assertEqual(tool["arguments"], {"relativePath": "plugins/acme/info.json"})
        for reply in (
            'READ_METADATA: {"path":" "}',
            'READ_METADATA: {"path":"info.json","scope":42}',
            'READ_METADATA: {"path":"info.json","scope":""}',
            'READ_METADATA: {"path":"info.json","raw":true}',
        ):
            with self.subTest(reply=reply), self.assertRaises(WorkerError) as error:
                parse_plain_tool(reply, "EXPLORE", True, research=True)
            self.assertEqual(error.exception.code, "MODEL_TOOL_REQUEST_INVALID")
        with self.assertRaises(WorkerError):
            parse_plain_tool(request, "CHECK_AVAILABILITY", True)

    def test_list_cursor_requires_automatic_research_and_preview_keeps_complete_rows(self):
        next_page = 'LIST: {"path":".","cursor":"fixture-cursor"}'
        self.assertEqual(parse_plain_tool(next_page, "EXPLORE", True, research=True, allow_find=True)["arguments"],
                         {"scope": "software", "relativePath": ".", "cursor": "fixture-cursor"})
        for kind, research, automatic in (("CHECK_AVAILABILITY", False, False), ("EXPLORE", True, False)):
            with self.assertRaises(WorkerError):
                parse_plain_tool(next_page, kind, True, research=research, allow_find=automatic)
        with self.assertRaises(WorkerError):
            parse_plain_tool('FIND: {"path":".","name":"plugins","cursor":22}', "EXPLORE", True, research=True, allow_find=True)
        rows = [{"name": ("组件" * 115) + str(i), "type": "DIRECTORY"} for i in range(80)]
        preview, was_compacted = research_preview({"entries": rows, "hasMore": True, "nextCursor": "fixture-cursor"}, "")
        self.assertTrue(was_compacted)
        decoded = json.loads(preview)
        self.assertTrue(decoded["previewOmitted"])
        self.assertTrue(decoded["hasMore"])
        self.assertEqual(decoded["nextCursor"], "fixture-cursor")
        self.assertEqual(decoded["entries"], rows[:decoded["visibleRows"]])

    async def test_repeated_lookup_prompts_for_new_evidence_and_allows_continuation(self):
        job = self.job(automatic=True, plainDescription=True, researchSoftware=True, researchScopes=["software"])
        calls = []

        async def provider(request):
            if request.url.path.endswith("/tools/search"):
                return httpx.Response(200, json={"results": [{
                    "title": "Docs", "url": "https://docs.example.com/tool", "summary": "Tool docs"}]})
            messages = json.loads(request.content)["messages"]
            payload = json.loads(messages[1]["content"])
            if "kind" not in payload:
                reply = "COMPONENTS"
            elif not payload["toolResults"]:
                reply = "LIST: ."
            elif len(payload["toolResults"]) == 2:
                self.assertTrue(payload["hasLocalFacts"])
                reply = "本机发现：second [e2]\n公开资料未给出用途或用法"
            elif len(messages) > 2:
                self.assertIn("已执行同一个工具请求", messages[-1]["content"])
                reply = 'LIST: {"path":".","cursor":"fixture-cursor"}'
            else:
                reply = 'LIST: {"scope":"software","path":"."}'
            return httpx.Response(200, json={"choices": [{"message": {"content": reply}}]})

        async def tool(_, args, __):
            calls.append(args)
            second = bool(args.get("cursor"))
            return {"ok": True, "data": {"entries": [{"name": "second" if second else "first", "type": "DIRECTORY"}],
                                         "hasMore": not second, "nextCursor": "" if second else "fixture-cursor"}}

        result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _: None).run()
        self.assertEqual(len(calls), 2)
        self.assertEqual(calls[1]["cursor"], "fixture-cursor")
        self.assertEqual(result["description"], "本机发现：second（目录中发现） [e2]")

    def test_find_validates_bounded_relative_search_and_denies_other_stages(self):
        request = 'FIND: {"path":"envs","scope":"scan_2","name":"conda-meta","kind":"DIRECTORY","depth":6}'
        tool = parse_plain_tool(request, "EXPLORE", True, research=True, allow_find=True)
        self.assertEqual(tool["tool"], "find_files")
        self.assertEqual(tool["arguments"], {
            "relativePath": "envs", "scope": "scan_2", "name": "conda-meta", "kind": "DIRECTORY", "depth": 6})
        root = parse_plain_tool('FIND: {"path":".","suffix":"json","depth":0}', "EXPLORE", True, research=True, allow_find=True)
        self.assertEqual(root["arguments"], {"relativePath": ".", "suffix": "json", "depth": 0})
        for stage, opts in (("EXPLORE", {"research": True}), ("CHECK_AVAILABILITY", {})):
            with self.subTest(stage=stage, opts=opts), self.assertRaises(WorkerError) as error:
                parse_plain_tool(request, stage, True, **opts)
            self.assertEqual(error.exception.code, "MODEL_TOOL_REQUEST_INVALID")
        for reply in (
            'FIND: {"path":"."}',
            'FIND: {"path":"../outside","suffix":"json"}',
            'FIND: {"path":"C:/outside","suffix":"json"}',
            'FIND: {"path":".","name":"dir/component"}',
            'FIND: {"path":".","name":" "}',
            'FIND: {"path":".","suffix":".json"}',
            'FIND: {"path":".","suffix":"exe","depth":13}',
            'FIND: {"path":".","suffix":"exe","depth":true}',
            'FIND: {"path":".","suffix":"exe","kind":"ANYTHING"}',
            'FIND: {"path":".","suffix":"exe","scope":""}',
            'FIND: {"path":".","suffix":"exe","accessToken":"test-only"}',
        ):
            with self.subTest(reply=reply), self.assertRaises(WorkerError) as error:
                parse_plain_tool(reply, "EXPLORE", True, research=True, allow_find=True)
            self.assertEqual(error.exception.code, "MODEL_TOOL_REQUEST_INVALID")

    async def test_deep_research_finds_subcomponents_and_can_use_more_than_sixteen_steps(self):
        for topic, cap in (("ENVIRONMENTS", 18), ("COMPONENTS", 2)):
            with self.subTest(topic=topic):
                job = self.job(kind="EXPLORE", automatic=True, plainDescription=True, researchSoftware=True,
                               researchScopes=["scan_2"], budget={"maxSteps": 2, "complexMaxSteps": 18})
                steps = []
                root = "conda/envs/vision/conda-meta"

                async def provider(request):
                    if request.url.path == "/v1/tools/search":
                        return httpx.Response(200, json={"results": [{
                            "url": "https://docs.example.com/manifest", "title": "Example docs",
                            "summary": "Environment manifests record their installed packages."}]})
                    messages = json.loads(request.content)["messages"]
                    payload = json.loads(messages[1]["content"])
                    if "kind" not in payload:
                        answer = topic
                    else:
                        n = len(payload["toolResults"])
                        self.assertEqual(payload["toolBudget"]["fixedStepLimit"], cap)
                        self.assertEqual(payload["toolBudget"]["remainingToolCalls"], cap - n)
                        self.assertEqual(payload["canList"], n < cap)
                        if n == 0:
                            answer = 'FIND: {"path":"conda","scope":"scan_2","name":"conda-meta","kind":"DIRECTORY","depth":8}'
                        elif n == 1:
                            findings = json.loads(payload["toolResults"][0]["result"])
                            self.assertEqual(findings["matches"][0]["relativePath"], root)
                            self.assertNotIn("NO-PATH-LEAK", messages[1]["content"])
                            answer = f'READ_METADATA: {{"path":"{root}/opencv.json","scope":"scan_2"}}'
                        elif n < cap:
                            answer = f'CHECK: {{"scope":"scan_2","paths":["{root}/package-{n}.json"]}}'
                        else:
                            answer = f"本机发现：vision [e1]\n本机发现：opencv [e2]\n本机发现：package-{cap - 1}.json [e{cap}]\n公开资料未给出用途或用法"
                    return httpx.Response(200, json={"choices": [{"message": {"content": answer}}]})

                async def tool(name, args, _):
                    self.assertEqual(args["scope"], "scan_2")
                    steps.append(name)
                    if name == "find_files":
                        return {"ok": True, "request": "NO-PATH-LEAK", "data": {"scope": "scan_2", "matches": [
                            {"relativePath": root, "type": "DIRECTORY"}], "truncated": False}}
                    if name == "read_metadata":
                        self.assertEqual(args["relativePath"], f"{root}/opencv.json")
                        return {"ok": True, "data": {"name": "opencv", "version": "4.10.0"}}
                    self.assertTrue(args["paths"][0].startswith(f"{root}/"))
                    return {"ok": True, "data": {"files": [{"relativePath": args["paths"][0], "state": "PRESENT"}]}}

                result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _: None).run()
                self.assertEqual(steps, ["find_files", "read_metadata"] + ["check_files"] * (cap - 2))
                self.assertEqual(result["steps"], cap)
                self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")
                self.assertEqual(result["capabilities"][0]["evidenceIds"], ["e1", "e2"] + ([f"e{cap}"] if cap > 2 else []))

    async def test_research_search_failure_never_falls_back_to_model_guess(self):
        job = self.job(kind="IDENTIFY", automatic=True, plainDescription=True, researchSoftware=True)
        paths = []
        async def provider(request):
            paths.append(request.url.path)
            return httpx.Response(503)
        async def tool(*_):
            self.fail("No tool before successful online search")
        result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _:None).run()
        self.assertEqual(result["researchWarning"], "WEB_SEARCH_HTTP_ERROR")
        self.assertIn("软件清单中存在该软件记录", result["description"])
        self.assertNotIn("researchSources", result)
        self.assertEqual(paths, ["/v1/tools/search"])

    async def test_research_search_failure_keeps_local_evidence_and_does_not_execute(self):
        job = self.job(automatic=True, plainDescription=True, researchSoftware=True, researchScopes=["software"])
        actions, progress = [], []

        async def provider(request):
            if request.url.path.endswith("/tools/search"):
                query = json.loads(request.content)["query"]
                self.assertNotIn("private/config", query)
                self.assertIn("components manifests", query)
                return httpx.Response(503)
            messages = json.loads(request.content)["messages"]
            payload = json.loads(messages[1]["content"])
            if "kind" not in payload:
                reply = "MODELS private/config"
            else:
                self.assertEqual(payload["webResearchStatus"], "UNAVAILABLE")
                self.assertEqual(payload["webSources"], [])
                reply = 'RUN: {"program":"example.exe","arguments":["--version"]}'
                if len(payload["toolResults"]) >= 2:
                    reply = "本机发现：plugins [e1]\n本机发现：example [e2]"
                elif payload["toolResults"]:
                    reply = 'READ_METADATA: {"path":"plugins/example/release-info.json"}'
                elif len(messages) > 2:
                    self.assertIn("不运行软件", messages[-1]["content"])
                    reply = "LIST: ."
            return httpx.Response(200, json={"choices": [{"message": {"content": reply}}]})

        async def tool(name, args, _):
            actions.append(name)
            if name == "read_metadata":
                self.assertEqual(args, {"relativePath": "plugins/example/release-info.json"})
                return {"ok": True, "data": {"name": "example", "version": "2.1"}}
            return {"ok": True, "data": {"entries": [{"name": "plugins", "type": "DIRECTORY"}]}}

        result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, progress.append).run()
        self.assertEqual(actions, ["list_files", "read_metadata"])
        self.assertEqual(result["description"], "本机发现：example（清单声明，版本 2.1） [e2]")
        self.assertEqual(result["researchWarning"], "WEB_SEARCH_HTTP_ERROR")
        warning, = [event for event in progress if event["stage"] == "WEB_RESEARCH_UNAVAILABLE"]
        self.assertIn("HTTP 503", warning["message"])
        self.assertNotIn("result", result["evidence"][0])

    async def test_health_retry_explains_incorrect_tool_argument_shape(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True)
        bodies, calls = [], []
        async def tool(name, args, _):
            calls.append(name)
            return {"ok": True}
        await ExplorationFlow(job, self.model(job, [
            'RUN: {"program":"app.exe","arguments":[123]}',
            'CHECK: ["app.exe"]', "文件检查已完成。"
        ], bodies), tool, lambda _: None).run()
        self.assertIn("字符串数组 arguments", bodies[1]["messages"][-1]["content"])
        self.assertEqual(calls, ["check_files"])

    async def test_health_ignores_retired_token_budget_but_records_usage(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True, budget={"maxTokens": 512})
        bodies, calls = [], []
        model = self.model(job, ['CHECK: ["app.exe"]', "本机文件检查完成。"], bodies)
        model.used_tokens = 25000
        async def tool(*_):
            calls.append(True)
            return {"ok": True}
        result = await ExplorationFlow(job, model, tool, lambda _: None).run()
        self.assertEqual(result["usage"]["tokens"], 25200)
        self.assertEqual(len(bodies), 2)
        self.assertEqual(len(calls), 1)

    async def test_research_can_finish_after_exceeding_old_token_and_input_byte_budgets(self):
        job = self.job(kind="EXPLORE", automatic=True, plainDescription=True,
                       researchSoftware=True, researchScopes=["software"], budget={"maxTokens": 24000})
        input_bytes, calls = [], []
        async def provider(request):
            if request.url.path.endswith("/tools/search"):
                return httpx.Response(200, json={"results":[
                    {"title": f"Official docs {i}", "url": f"https://docs.example.com/{i}", "summary": "程序文档操作选项目录" * 65}
                    for i in range(5)
                ]})
            payload = json.loads(request.content)
            if "kind" not in json.loads(payload["messages"][1]["content"]):
                return httpx.Response(200, json={"choices":[{"message":{"content":"CLI"}}], "usage":{"total_tokens":12000}})
            input_bytes.append(len(json.dumps(payload["messages"], ensure_ascii=False).encode("utf-8")))
            n = len(input_bytes)
            answer = f"LIST: folder{n}" if n <= 3 else "软件用途：管理文档 [w1]"
            return httpx.Response(200, json={"choices":[{"message":{"content":answer}}], "usage":{"total_tokens":12000}})
        async def tool(name, *_):
            calls.append(name)
            return {"ok":True, "data":{"entries":[
                {"name": f"component-{i}-" + "数据文件" * 17, "type":"FILE"} for i in range(40)
            ]}}
        result = await ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _:None).run()
        self.assertGreater(max(input_bytes), 24000)
        self.assertEqual(result["usage"]["tokens"], 60000)
        self.assertEqual(calls, ["list_files", "list_files", "list_files"])
        self.assertEqual(result["description"], "软件用途：管理文档 [w1]")

    async def test_each_software_explores_after_its_own_search_without_waiting_for_others(self):
        slow_started, release_slow_search = asyncio.Event(), asyncio.Event()
        events = []
        def flow(product):
            job = self.job(kind="EXPLORE", software={"name": product}, automatic=True, plainDescription=True,
                           researchSoftware=True, researchScopes=["software"])
            async def provider(request):
                if request.url.path.endswith("/tools/search"):
                    self.assertIn(product, json.loads(request.content)["query"])
                    events.append((product, "search"))
                    if product == "Slow":
                        slow_started.set()
                        await release_slow_search.wait()
                    return httpx.Response(200, json={"results":[
                        {"title":product, "url":f"https://docs.example.com/{product}", "summary":f"{product} manages files."}
                    ]})
                payload = json.loads(json.loads(request.content)["messages"][1]["content"])
                if "kind" not in payload:
                    return httpx.Response(200, json={"choices":[{"message":{"content":"COMPONENTS"}}], "usage":None})
                self.assertEqual([item["title"] for item in payload["webSources"]], [product])
                answer = "LIST: ." if not payload["toolResults"] else "软件用途：管理文件 [w1]"
                return httpx.Response(200, json={"choices":[{"message":{"content":answer}}], "usage":None})
            async def tool(*_):
                events.append((product, "explore"))
                return {"ok":True, "data":{"entries":[]}}
            return ExplorationFlow(job, ModelClient(job, httpx.MockTransport(provider)), tool, lambda _:None)
        slow = asyncio.create_task(flow("Slow").run())
        try:
            await asyncio.wait_for(slow_started.wait(), timeout=2)
            fast = await asyncio.wait_for(flow("Fast").run(), timeout=3)
            self.assertTrue(fast["usage"]["estimated"])
            self.assertEqual(events, [("Slow", "search"), ("Fast", "search"), ("Fast", "explore")])
            self.assertFalse(slow.done())
        finally:
            release_slow_search.set()
            await asyncio.wait_for(slow, timeout=3)
        self.assertEqual(events[-1], ("Slow", "explore"))

    async def test_automatic_exploration_observes_root_and_environment_before_model(self):
        job = self.job(automatic=True, plainDescription=True, budget={"maxSteps": 4})
        bodies, calls = [], []
        async def tool(name, arguments, _):
            self.assertEqual(name, "list_files")
            relative = arguments["relativePath"]
            calls.append(relative)
            items = {"." : ["envs", "plugins"], "envs": ["vision"], "envs/vision/conda-meta": ["pytorch-2.4.json"],
                     "plugins": ["importer"]}[relative]
            return {"ok": True, "data": {"entries": [{"name": item, "type": "DIRECTORY",
                                                       "path": "PRIVATE-ABSOLUTE-PATH"} for item in items]}}
        result = await ExplorationFlow(job, self.model(job, ["观察到 vision 环境和 importer 插件。"], bodies),
                                       tool, lambda _: None).run()
        self.assertEqual(calls, [".", "envs", "envs/vision/conda-meta", "plugins"])
        self.assertEqual(len(bodies), 1)
        self.assertIn("vision", bodies[0]["messages"][-1]["content"])
        self.assertIn("pytorch-2.4.json", bodies[0]["messages"][-1]["content"])
        self.assertNotIn("PRIVATE-ABSOLUTE-PATH", bodies[0]["messages"][-1]["content"])
        self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")

    async def test_graph_uses_gateway_then_returns_evidenced_unknown_capability(self):
        job = self.job(); bodies = []; calls = []
        decisions = [{"action": "tool", "tool": "run_entry", "arguments": {"arguments": ["--version"]}, "reason": "Read version"}, finish(["e1"], "EVIDENCED")]
        async def tool(name, arguments, reason):
            calls.append((name, arguments))
            return {"ok": True, "code": "OK", "data": {"stdout": "Example 1.0", "exitCode": 0}}
        result = await ExplorationFlow(job, self.model(job, decisions, bodies), tool, lambda _: None).run()
        self.assertEqual(calls, [("run_entry", {"arguments": ["--version"]})])
        self.assertEqual(result["capabilities"][0]["availability"], "UNKNOWN")
        self.assertEqual(result["steps"], 1)
        self.assertNotIn("DO-NOT-SHARE-PATH", json.dumps(bodies))
        self.assertNotIn("test-only-secret", json.dumps(bodies))

    async def test_identify_cannot_execute_tools(self):
        job = self.job(kind="IDENTIFY"); bodies = []; calls = []
        decisions = [{"action": "tool", "tool": "run_entry", "arguments": {"arguments": []}, "reason": "Try executing"}]
        async def tool(*args):
            calls.append(args); return {}
        with self.assertRaises(WorkerError) as error:
            await ExplorationFlow(job, self.model(job, decisions, bodies), tool, lambda _: None).run()
        self.assertEqual(error.exception.code, "IDENTIFY_TOOL_DENIED"); self.assertEqual(calls, [])

    async def test_conda_environment_structure_uses_the_same_generic_graph(self):
        job = self.job(software={"softwareId": "conda-instance", "name": "Conda", "version": "fixture"})
        bodies, calls = [], []
        commands = [["info", "--json"], ["env", "list", "--json"], ["list", "-n", "vision", "--json"]]
        decisions = [{"action": "tool", "tool": "run_entry", "arguments": {"arguments": command}, "reason": "Observe software structure"} for command in commands]
        summary = finish(["e2", "e3"], "EVIDENCED")
        summary["capabilities"][0].update(name="Conda vision environment", contains=["base", "vision", "python 3.11", "pytorch"],
            inferredPurpose="推测用于视觉实验；未运行工作负载验证", probeEvidenceId="e2")
        decisions.append(summary)
        outputs = [{"conda_version": "fixture"}, {"envs": ["base", "vision"]}, [{"name": "python", "version": "3.11"}, {"name": "pytorch", "version": "fixture"}]]
        async def tool(name, arguments, _):
            calls.append((name, arguments))
            return {"ok": True, "evidenceId": f"e{len(calls)}", "data": {"stdout": json.dumps(outputs.pop(0)), "exitCode": 0}}
        result = await ExplorationFlow(job, self.model(job, decisions, bodies), tool, lambda _: None).run()
        self.assertEqual([args["arguments"] for _, args in calls], commands)
        capability = result["capabilities"][0]
        self.assertIn("vision", capability["contains"])
        self.assertEqual(capability["availability"], "UNKNOWN")
        self.assertEqual(capability["probeEvidenceId"], "e2")
        self.assertIn("未运行工作负载", capability["inferredPurpose"])

    async def test_probe_suggestion_cannot_reference_invented_success(self):
        job = self.job(); decision = finish()
        decision["capabilities"][0]["probeEvidenceId"] = "e999"
        async def tool(*_): self.fail("No tool expected")
        with self.assertRaises(WorkerError) as error:
            await ExplorationFlow(job, self.model(job, [decision], []), tool, lambda _: None).run()
        self.assertEqual(error.exception.code, "EVIDENCE_INVALID")

    async def test_invented_evidence_is_rejected(self):
        job = self.job(); bodies = []
        async def tool(*args): return {}
        with self.assertRaises(WorkerError) as error:
            await ExplorationFlow(job, self.model(job, [finish(["invented"], "EVIDENCED")], bodies), tool, lambda _: None).run()
        self.assertEqual(error.exception.code, "EVIDENCE_INVALID")

    async def test_step_budget_stops_additional_execution(self):
        job = self.job(budget={"maxSteps": 1}); bodies = []; calls = []
        decision = {"action": "tool", "tool": "list_files", "arguments": {"relativePath": ""}, "reason": "Inspect software"}
        async def tool(*args): calls.append(args); return {"ok": True}
        with self.assertRaises(WorkerError) as error:
            await ExplorationFlow(job, self.model(job, [decision, decision], bodies), tool, lambda _: None).run()
        self.assertEqual(error.exception.code, "STEP_BUDGET_EXCEEDED"); self.assertEqual(len(calls), 1)

    async def test_nonshared_output_and_credential_fields_do_not_reach_model(self):
        job = self.job(shareToolOutput=False); bodies = []
        decisions = [{"action": "tool", "tool": "read_text", "arguments": {"relativePath": "README.txt"}, "reason": "Inspect"}, finish()]
        async def tool(*_): return {"ok": True, "data": {"content": "PRIVATE-OUTPUT", "apiKey": "private-key"}}
        await ExplorationFlow(job, self.model(job, decisions, bodies), tool, lambda _: None).run()
        self.assertNotIn("PRIVATE-OUTPUT", json.dumps(bodies)); self.assertNotIn("private-key", json.dumps(bodies))

    async def test_http_error_body_is_never_exposed(self):
        job = self.job()
        async def fail(_): return httpx.Response(401, text="test-only-secret sensitive-provider-response")
        with self.assertRaises(WorkerError) as error:
            await ModelClient(job, httpx.MockTransport(fail)).decide([])
        self.assertEqual(error.exception.code, "MODEL_HTTP_ERROR")
        self.assertNotIn("secret", str(error.exception)); self.assertNotIn("provider-response", str(error.exception))

    async def test_reply_over_old_byte_limits_reaches_tool_parser_in_full(self):
        job = self.job(kind="CHECK_AVAILABILITY", automatic=True, plainDescription=True,
                       budget={"maxOutputTokens": 128})
        long_reply = ("这是模拟资料。" * 20000) + '\nCHECK: ["app.exe"]'
        self.assertGreater(len(long_reply.encode("utf-8")), 256 * 1024)
        bodies, calls = [], []
        async def tool(name, args, _):
            calls.append((name, args))
            return {"ok":True, "data":{"files":[{"state":"PRESENT"}]}}
        result = await ExplorationFlow(job, self.model(job, [long_reply, "关键文件已核实。"], bodies),
                                       tool, lambda _: None).run()
        self.assertEqual(calls, [("check_files", {"paths":["app.exe"]})])
        self.assertEqual(result["description"], "关键文件已核实。")
        self.assertTrue(all("max_tokens" not in body for body in bodies))

    async def test_provider_truncation_is_still_distinguished_from_local_output_limit(self):
        job = self.job(plainDescription=True)
        async def provider(request):
            self.assertNotIn("max_tokens", json.loads(request.content))
            return httpx.Response(200, json={"choices":[{"message":{"content":"被服务商截断的内容"},
                "finish_reason":"length"}], "usage":{"total_tokens":42}})
        model = ModelClient(job, httpx.MockTransport(provider))
        with self.assertRaises(WorkerError) as error:
            await model.decide([{"role":"user","content":"test"}])
        self.assertEqual(error.exception.code, "MODEL_TEXT_INCOMPLETE")
        self.assertEqual(model.used_tokens, 42)

    async def test_software_job_has_no_deadline_and_model_read_idle_is_five_minutes(self):
        job = self.job(plainDescription=True, budget={"maxDurationMs": 1000})
        timeouts = []
        async def provider(request):
            timeouts.append(request.extensions["timeout"])
            return httpx.Response(200, json={"choices":[{"message":{"content":"ok"}}]})
        model = ModelClient(job, httpx.MockTransport(provider))
        await model.decide([{"role":"user","content":"first"}])
        self.assertIsNone(job.total_timeout_seconds)
        self.assertIsNone(model.deadline)
        self.assertEqual(timeouts[0]["read"], 300)
        self.assertEqual(timeouts[0]["connect"], 60)

    async def test_model_connection_diagnostic_keeps_its_shorter_remaining_deadline(self):
        job = self.job(kind="TEST_MODEL", plainDescription=True, budget={"maxDurationMs": 15000})
        async def provider(request):
            timeouts = request.extensions["timeout"]
            self.assertGreater(timeouts["connect"], 0)
            self.assertLessEqual(timeouts["connect"], 15)
            self.assertEqual(timeouts["connect"], timeouts["read"])
            return httpx.Response(200, json={"choices":[{"message":{"content":"ok"}}]})
        self.assertEqual(await ModelClient(job, httpx.MockTransport(provider)).decide([]), "ok")

    async def test_request_can_outlast_read_idle_limit_when_data_keeps_arriving(self):
        body = json.dumps({"choices":[{"message":{"content":"ok"}}]}).encode()
        async def deliver_chunks(reader, writer):
            try:
                headers = (await reader.readuntil(b"\r\n\r\n")).split(b"\r\n")
                size = next((int(line.split(b":", 1)[1]) for line in headers if line.lower().startswith(b"content-length:")), 0)
                await reader.readexactly(size)
                writer.write(b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + str(len(body)).encode() + b"\r\n\r\n")
                await writer.drain()
                for i in range(0, len(body), 8):
                    await asyncio.sleep(0.12)
                    writer.write(body[i:i+8])
                    await writer.drain()
            finally:
                writer.close()
                await writer.wait_closed()
        server = await asyncio.start_server(deliver_chunks, "127.0.0.1", 0)
        async with server:
            job = self.job(plainDescription=True, model={
                "baseUrl":f"http://127.0.0.1:{server.sockets[0].getsockname()[1]}/v1", "model":"mock"})
            start = time.monotonic()
            with patch("myfolder_worker.model_client.MODEL_READ_IDLE_SECONDS", 0.45):
                result = await ModelClient(job).decide([{"role":"user","content":"test"}])
            self.assertEqual(result, "ok")
            self.assertGreater(time.monotonic() - start, 0.45)

    async def test_model_connect_and_read_timeouts_are_distinct(self):
        job = self.job(plainDescription=True)
        for raised, code in [(httpx.ConnectTimeout,"MODEL_CONNECT_TIMEOUT"), (httpx.ReadTimeout,"MODEL_READ_TIMEOUT")]:
            async def provider(request):
                raise raised("test only", request=request)
            with self.assertRaises(WorkerError) as error:
                await ModelClient(job, httpx.MockTransport(provider)).decide([{"role":"user","content":"test"}])
            self.assertEqual(error.exception.code, code)

    def test_redaction_preserves_structure(self):
        value = redact_value({"api_key": "a-credential", "nested": ["Bearer ABCDEFGHIJKLMNOP", "secret with a quote \"abc\""]}, '"abc"')
        self.assertEqual(value["api_key"], "[REDACTED]")
        self.assertNotIn("ABCDEFGHIJKLMNOP", json.dumps(value)); self.assertNotIn('"abc"', value["nested"][1])

    def test_protocol_rejects_duplicate_fields_nan_and_deep_json(self):
        for raw in [b'{"x":1,"x":2}', b'{"x":NaN}', b'{"x":' + b'[' * 40 + b'0' + b']' * 40 + b'}']:
            with self.assertRaises(ValueError): strict_json(raw)


if __name__ == "__main__": unittest.main()
