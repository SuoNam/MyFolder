import unittest

import httpx

from myfolder_worker.model_client import ModelClient, normalize_research_url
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
