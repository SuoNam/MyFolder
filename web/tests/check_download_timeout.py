"""Playwright regression with intercepted APIs, no production data or credentials."""
import argparse
import time
from contextlib import contextmanager
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Thread
from urllib.parse import urlsplit

from playwright.sync_api import expect, sync_playwright

from check_responsive import LONG_NAME, fixture as api_fixture


@contextmanager
def preview_url(url, dist_dir):
    if not dist_dir:
        yield url
        return

    class Handler(SimpleHTTPRequestHandler):
        def do_GET(self):
            if urlsplit(self.path).path in ('/files', '/groups'):
                self.path = '/index.html'
            super().do_GET()

        def log_message(self, *_args):
            pass

    with ThreadingHTTPServer(('127.0.0.1', 0), partial(Handler, directory=dist_dir)) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--url', default='http://127.0.0.1:4179')
    parser.add_argument('--dist-dir', type=Path)
    parser.add_argument('--chrome', default=r'C:\Users\Lenovo\AppData\Local\ms-playwright\chromium-1208\chrome-win64\chrome.exe')
    parser.add_argument('--delay-seconds', type=float, default=0)
    args = parser.parse_args()
    files = {'/file/downloadfile': 'large-file.bin', '/directory/downloaddirectory': 'folder.zip'}

    def fixture(route):
        endpoint = urlsplit(route.request.url).path
        if endpoint not in files:
            return api_fixture(route)
        assert route.request.all_headers().get('authorization') == 'fixture-jwt'
        if endpoint == '/file/downloadfile' and args.delay_seconds:
            time.sleep(args.delay_seconds)
        route.fulfill(body=b'download fixture', content_type='application/octet-stream',
                      headers={'Content-Disposition': f'attachment; filename="{files[endpoint]}"',
                               'Access-Control-Expose-Headers': 'Content-Disposition'})

    with preview_url(args.url, args.dist_dir) as url, sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=args.chrome, headless=True)
        context = browser.new_context(accept_downloads=True, locale='zh-CN')
        context.route('https://api.myfolder.com.cn/**', fixture)
        context.add_init_script('''
          localStorage.setItem('user-token', 'fixture-jwt');
          localStorage.setItem('user-account', 'tester');
          localStorage.setItem('mf-device-id', 'web-fixture');
          localStorage.setItem('mf-device-token', 'fixture-token');
          localStorage.setItem('mf-device-account', 'tester');
          window.requestTimeouts = {};
          const open = XMLHttpRequest.prototype.open, send = XMLHttpRequest.prototype.send;
          XMLHttpRequest.prototype.open = function (method, url, ...rest) {
            this.fixturePath = new URL(url, location.href).pathname;
            return open.call(this, method, url, ...rest);
          };
          XMLHttpRequest.prototype.send = function (...args) {
            window.requestTimeouts[this.fixturePath] = this.timeout;
            return send.apply(this, args);
          };
        ''')
        page = context.new_page()
        page.goto(url + '/files')
        expect(page.get_by_text(LONG_NAME, exact=True)).to_be_visible()
        for filename, endpoint in [(LONG_NAME, '/file/downloadfile'), ('共享资料', '/directory/downloaddirectory')]:
            row = page.get_by_text(filename, exact=True).locator('xpath=ancestor::tr[1]')
            with page.expect_download(timeout=int(max(10, args.delay_seconds + 10) * 1000)) as event:
                row.get_by_role('button', name='下载').click()
            assert event.value.suggested_filename == files[endpoint]
            assert event.value.failure() is None
        observed = page.evaluate('window.requestTimeouts')
        assert observed['/file/getfilelist'] == 30_000, observed
        assert all(observed[endpoint] == 0 for endpoint in files), observed
        browser.close()
    print(f'PASS: both downloads timeout=0, list timeout=30000, delayed file={args.delay_seconds:g}s', flush=True)


if __name__ == '__main__':
    main()
