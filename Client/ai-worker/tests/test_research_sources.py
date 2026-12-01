import json
import unittest

import httpx

from myfolder_worker.model_client import MAX_REFINED_SOURCE_SUMMARY, MAX_RESEARCH_SOURCES, ModelClient, normalize_research_url
from myfolder_worker.models import Job, WorkerError


class ResearchSourcesTest(unittest.IsolatedAsyncioTestCase):
    def make_client(self, docs):
        async def provider(request):
            self.assertEqual(request.url.path, "/v1/tools/search")
            return httpx.Response(200, json={"results": docs})

        job = Job.model_validate({
            "kind": "EXPLORE",
            "software": {"name": "Fixture"},
            "model": {"baseUrl": "http://127.0.0.1:8123", "model": "mock", "apiKey": "mock-only-not-a-key"},
        })
        return ModelClient(job, httpx.MockTransport(provider))

    def test_rejects_malformed_instead_of_trusting_urlsplit_alone(self):
        for url in (
            "https://example.com/path%zz",
            "https://example.com/path%",
            "https://example.com/docs{1}",
            "https://example.com/a|b",
            "https://example.com/a\\b",
            "https://example.com/a\x00b",
            "https://example.com:99999/",
            "https://example.com:0/",
            "https://[::1]extra/",
            "https://[::1]:/",
            "https://@example.com/",
            "https://demo:secret@example.com/",
            "http://example.com/",
            "file:///local",
        ):
            with self.subTest(url=url):
                self.assertFalse(normalize_research_url(url))
        self.assertEqual(
            normalize_research_url("https://EXAMPLE.COM/中文?q=读取#使用"),
            "https://example.com/%E4%B8%AD%E6%96%87?q=%E8%AF%BB%E5%8F%96#%E4%BD%BF%E7%94%A8",
        )
        self.assertEqual(normalize_research_url("https://[2001:db8::1]:8443/docs"),
                         "https://[2001:db8::1]:8443/docs")

    async def test_bad_source_does_not_hide_valid_docs_and_key_is_never_returned(self):
        client = self.make_client([
            {"url": "https://example.com/path%zz", "title": "Bad", "snippet": "malformed escape"},
            {"url": "https://example.com/?token=mock-only-not-a-key", "title": "Bad", "snippet": "has key"},
            {"url": "https://EXAMPLE.COM/中文", "title": "🎉" * 100, "snippet": "read\u0000 the docs"},
            {"url": "https://example.com/%E4%B8%AD%E6%96%87", "title": "Duplicate", "snippet": "ignored"},
            {"url": "https://example.com/usage", "title": "Instructions", "summary": "Specify a file."},
        ])
        sources = await client.research_software()
        self.assertEqual([source["id"] for source in sources], ["w1", "w2"])
        self.assertEqual(sources[0]["url"], "https://example.com/%E4%B8%AD%E6%96%87")
        self.assertEqual(len(sources[0]["title"].encode("utf-16-le")), 320)
        self.assertEqual(sources[0]["summary"], "read the docs")
        self.assertEqual(sources[1]["summary"], "Specify a file.")

    async def test_no_valid_sources_reports_recoverable_search_status(self):
        client = self.make_client([{"url": "file:///local", "title": "Bad", "snippet": "do not include"}])
        with self.assertRaises(WorkerError) as error:
            await client.research_software()
        self.assertEqual(error.exception.code, "WEB_SEARCH_NO_EVIDENCE")

    def followup_client(self, responses, requests):
        async def provider(request):
            self.assertEqual(request.url.path, "/v1/tools/search")
            requests.append(json.loads(request.content))
            response = responses.pop(0)
            return (httpx.Response(response) if isinstance(response, int)
                    else httpx.Response(200, json={"results": response}))

        job = Job.model_validate({
            "kind": "EXPLORE",
            "software": {
                "name": "Legion Zone", "publisher": "Lenovo", "version": "3.6",
                "installLocation": "C:\\private-home\\device-tool", "documentation": "https://private.example/help",
                "notes": "never-send-tokens", "entryPath": "C:\\private-home\\device.exe",
            },
            "model": {"baseUrl": "http://127.0.0.1:8123", "model": "mock", "apiKey": "mock-only-not-a-key"},
        })
        return ModelClient(job, httpx.MockTransport(provider))

    @staticmethod
    def doc(key, **extra):
        return {"url": f"https://docs.example.com/{key}", "title": key, "summary": f"Evidence for {key}", **extra}

    async def test_followup_query_is_allowlisted_and_adds_distinct_actionable_evidence(self):
        requests = []
        base = self.doc("product")
        first = self.doc("switch-performance-mode")
        second = self.doc("configure-keyboard-lighting")
        client = self.followup_client([[base], [
            {**base, "url": "https://DOCS.EXAMPLE.COM/product"},
            {**first, "url": "https://docs.example.com/%bad%"}, first, second,
        ]], requests)
        initial = await client.research_software("COMPONENTS")
        merged = await client.refine_research("USAGE", initial)
        self.assertEqual([item["id"] for item in initial], ["w1"])
        self.assertEqual(merged[0], initial[0])
        self.assertEqual([item["id"] for item in merged], ["w1", "w2", "w3"])
        self.assertEqual([item["title"] for item in merged[1:]], [first["title"], second["title"]])
        self.assertEqual(requests[0]["count"], 5)
        self.assertEqual(requests[1]["count"], 4)
        followup_query = requests[1]["query"]
        self.assertIn("Legion Zone Lenovo 3.6", followup_query)
        self.assertIn("菜单入口 操作步骤", followup_query)
        self.assertLessEqual(len(followup_query), 128)
        for secret_data in ("private-home", "private.example", "never-send-tokens", "mock-only-not-a-key"):
            self.assertNotIn(secret_data, followup_query)

    async def test_followup_preserves_existing_ids_and_stops_at_capacity(self):
        requests = []
        documents = [self.doc(f"guide-{index}") for index in range(20)]
        client = self.followup_client([documents[:5], documents[5:9], documents[9:13]], requests)
        initial = await client.research_software()
        intermediate = await client.refine_research("TASKS", initial)
        full = await client.refine_research("STRUCTURE", intermediate)
        self.assertEqual(len(full), MAX_RESEARCH_SOURCES)
        self.assertEqual([item["id"] for item in full], [f"w{index}" for index in range(1, MAX_RESEARCH_SOURCES + 1)])
        self.assertEqual(full[:9], intermediate)
        self.assertEqual(await client.refine_research("REQUIREMENTS", full), full)
        self.assertEqual(len(requests), 3)

    async def test_followup_can_enrich_same_page_without_new_id_or_losing_prior_excerpt(self):
        docs = self.doc("guide", summary="软件可以切换性能模式。")
        action = {**docs, "title": "Guide for a setting",
                  "snippet": "选择设备->性能->平衡模式。", "content": "附" * 750}
        requirements = {**docs, "snippet": "要求" * 1000}
        more = {**docs, "snippet": "安装" * 1000}
        client = self.followup_client([[docs], [action], [requirements], [more]], [])
        initial = await client.research_software()
        merged = await client.refine_research("USAGE", initial)
        self.assertEqual(len(merged), 1)
        self.assertEqual(merged[0]["id"], "w1")
        self.assertEqual(merged[0]["title"], docs["title"])
        self.assertIn(docs["summary"], merged[0]["summary"])
        self.assertIn(action["snippet"], merged[0]["summary"])
        self.assertEqual(initial[0]["summary"], docs["summary"])
        saturated = await client.refine_research("REQUIREMENTS", merged)
        self.assertEqual(len(saturated[0]["summary"].encode("utf-16-le")) // 2, MAX_REFINED_SOURCE_SUMMARY)
        self.assertEqual(await client.refine_research("STRUCTURE", saturated), saturated)

    async def test_followup_rejects_raw_query_and_failed_lookup_does_not_mutate_prior_sources(self):
        requests = []
        client = self.followup_client([[self.doc("first")], 503], requests)
        initial = await client.research_software()
        with self.assertRaises(WorkerError) as unsupported:
            await client.refine_research("USAGE site:untrusted.example", initial)
        self.assertEqual(unsupported.exception.code, "WEB_SEARCH_QUERY_INVALID")
        self.assertEqual(len(requests), 1)
        with self.assertRaises(WorkerError) as unavailable:
            await client.refine_research("REQUIREMENTS", initial)
        self.assertEqual(unavailable.exception.code, "WEB_SEARCH_HTTP_ERROR")
        self.assertEqual(initial, [{"id": "w1", **self.doc("first")}])
