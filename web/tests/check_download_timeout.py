"""Browser must receive the attachment before the test server releases its tail."""
import argparse
import secrets
import time
from contextlib import contextmanager
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Event, Thread
from urllib.parse import parse_qs, urlsplit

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


@contextmanager
def slow_content(tickets, gate, delay):
    delayed_once = Event()

    class ContentHandler(SimpleHTTPRequestHandler):
        def do_POST(self):
            assert self.path == '/file/download-content'
            form = parse_qs(self.rfile.read(int(self.headers['Content-Length'])).decode())
            assert list(form) == ['ticket'] and 'Authorization' not in self.headers
            filename = tickets.pop(form['ticket'][0])
            first = b'a' * 65536
            tail = b'last byte'
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Disposition', f'attachment; filename="{filename}"')
            self.send_header('Content-Length', str(len(first) + len(tail)))
            self.end_headers()
            self.wfile.write(first)
            self.wfile.flush()
            if not gate.wait(timeout=12):
                return
            if delay and filename == 'large-file.bin' and not delayed_once.is_set():
                delayed_once.set()
                time.sleep(delay)
            self.wfile.write(tail)

        def log_message(self, *_args):
            pass

    with ThreadingHTTPServer(('127.0.0.1', 0), ContentHandler) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f'http://127.0.0.1:{server.server_port}/file/download-content'
        finally:
            gate.set()
            server.shutdown()
            thread.join()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--url', default='http://127.0.0.1:4179')
    parser.add_argument('--dist-dir', type=Path)
    parser.add_argument('--chrome', default=r'C:\Users\Lenovo\AppData\Local\ms-playwright\chromium-1208\chrome-win64\chrome.exe')
    parser.add_argument('--delay-seconds', type=float, default=0)
    args = parser.parse_args()
    files = {LONG_NAME: 'large-file.bin', '共享资料': 'folder.zip'}
    tickets = {}
    gate = Event()
    received = []
    reject = False

    def fixture(route):
        request = route.request
        endpoint = urlsplit(request.url).path
        assert endpoint not in ('/file/downloadfile', '/directory/downloaddirectory'), 'Unexpected legacy blob download'
        if endpoint == '/file/download-content':
            assert request.method == 'POST' and request.is_navigation_request()
            assert not urlsplit(request.url).query
            headers = request.all_headers()
            assert 'authorization' not in headers and 'x-storage-scope' not in headers
            assert headers['content-type'].startswith('application/x-www-form-urlencoded')
            form = parse_qs(request.post_data)
            assert list(form) == ['ticket'] and form['ticket'][0] in tickets
            # Preserve the native POST and stream real bytes instead of fulfilling
            # a buffered response in Playwright. No traffic goes to production.
            route.fulfill(status=307, headers={'Location': content_url})
            return
        if endpoint != '/file/download-ticket':
            return api_fixture(route)
        assert request.method == 'POST'
        assert request.all_headers().get('authorization') == 'fixture-jwt'
        assert request.all_headers().get('x-storage-scope') == 'PRIVATE'
        if reject:
            route.fulfill(status=403, json={'code': 'FORBIDDEN', 'message': '没有权限下载此文件。'})
            return
        data = request.post_data_json
        name = data['path']
        assert data == {'path': name, 'directory': name == '共享资料'}
        ticket = secrets.token_urlsafe(32)
        tickets[ticket] = files[name]
        received.append(name)
        route.fulfill(json={'ticket': ticket})

    with preview_url(args.url, args.dist_dir) as url, slow_content(tickets, gate, args.delay_seconds) as content_url, sync_playwright() as pw:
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
        for filename, expected in files.items():
            gate.clear()
            row = page.get_by_text(filename, exact=True).locator('xpath=ancestor::tr[1]')
            started = time.monotonic()
            with page.expect_download(timeout=8_000) as event:
                row.get_by_role('button', name='下载').click()
            assert event.value.suggested_filename == expected
            assert not gate.is_set() and not tickets
            print(f'{expected}: download event after {time.monotonic() - started:.2f}s, tail still held', flush=True)
            gate.set()
            assert event.value.failure() is None
            assert event.value.path().read_bytes() == b'a' * 65536 + b'last byte'
        assert received == list(files)
        observed = page.evaluate('window.requestTimeouts')
        assert observed['/file/getfilelist'] == 30_000, observed
        assert observed['/file/download-ticket'] == 30_000, observed
        assert '/file/download-content' not in observed, observed

        # Two targets must never overwrite each other's pending navigation.
        batch = []
        page.on('download', lambda item: batch.append(item))
        for name in files:
            page.get_by_role('checkbox', name=f'选择 {name}', exact=True).check()
        page.get_by_role('button', name='下载', exact=True).click()
        deadline = time.monotonic() + 8
        while len(batch) < 2 and time.monotonic() < deadline:
            page.wait_for_timeout(50)
        assert sorted(item.suggested_filename for item in batch) == sorted(files.values())
        assert all(item.path().read_bytes().endswith(b'last byte') for item in batch)
        assert not tickets and page.url == url + '/files'
        reject = True
        page.get_by_text(LONG_NAME, exact=True).locator('xpath=ancestor::tr[1]').get_by_role('button', name='下载').click()
        expect(page.get_by_text('没有权限下载此文件。', exact=True)).to_be_visible()
        assert len(batch) == 2 and not tickets
        browser.close()
    print(f'PASS: native downloads started before EOF, delayed file={args.delay_seconds:g}s', flush=True)


if __name__ == '__main__':
    main()
