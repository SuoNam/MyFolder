"""v2 Web download regression. Only loopback sockets and synthetic data are used.

Run with Python + Playwright Chromium, for example:
python -B tests/check_download_timeout.py --dist-dir <built-web-dist> --delay-seconds 32
"""
import argparse
import io
import secrets
import time
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Event, Thread
from urllib.parse import parse_qs, quote, urlsplit
from zipfile import ZipFile

from playwright.sync_api import expect, sync_playwright

FILE = '大文件_测试 + 1.bin'
FOLDER = '共享资料'
GROUP = 'fixture-group'
FILES = {FILE: FILE, FOLDER: FOLDER + '.zip'}
FIRST = b'a' * 65536
STAMP = '2026-12-12T12:00:00Z'


def payloads():
    data = FIRST + b'last byte'
    archive = io.BytesIO()
    with ZipFile(archive, 'w') as zip_file:
        zip_file.writestr(FILE, data)
    return {FILE: data, FOLDER: archive.getvalue()}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--dist-dir', type=Path, required=True)
    parser.add_argument('--chrome', help='Override the Playwright Chromium executable')
    parser.add_argument('--delay-seconds', type=float, default=0, help='Extra delay after the first download starts')
    args = parser.parse_args()
    if not (args.dist_dir / 'index.html').is_file() or args.delay_seconds < 0:
        parser.error('Pass an existing built Web directory and a nonnegative delay')

    gate = Event()
    delayed_once = Event()
    tickets = {}
    bodies = payloads()
    issued = []
    failures = []
    group = False
    reject = False

    class Handler(SimpleHTTPRequestHandler):
        def do_GET(self):
            if urlsplit(self.path).path == '/files':
                self.path = '/index.html'
            super().do_GET()

        def do_POST(self):
            # Unlike route.fulfill(), a local HTTP response can withhold its tail
            # until the actual browser download event has been observed.
            assert self.path == '/file/download-content'
            form = parse_qs(self.rfile.read(int(self.headers['Content-Length'])).decode())
            assert list(form) == ['ticket'] and 'Authorization' not in self.headers
            name = tickets.pop(form['ticket'][0])
            data = bodies[name]
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Disposition', "attachment; filename*=UTF-8''" + quote(FILES[name]))
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data[:len(FIRST)])
            self.wfile.flush()
            if not gate.wait(timeout=12):
                return
            if args.delay_seconds and name == FILE and not delayed_once.is_set():
                delayed_once.set()
                time.sleep(args.delay_seconds)
            self.wfile.write(data[len(FIRST):])

        def log_message(self, *_args):
            pass

    def fixture(route):
        request = route.request
        parsed = urlsplit(request.url)
        path = parsed.path
        if parsed.netloc == urlsplit(url).netloc:
            route.continue_()
            return
        if parsed.hostname == 'fonts.googleapis.com' and request.resource_type == 'stylesheet':
            # The app imports Google Fonts. Keep the test entirely offline.
            route.fulfill(content_type='text/css', body='/* local fallback fonts */')
            return
        # Intercept both test and default cloud builds, never send the fake JWT
        # to a server. An unexpected request must not silently hit the Internet.
        if parsed.hostname not in ('api.myfolder.com.cn', 'test.myfolder.com.cn', '127.0.0.1', 'localhost'):
            failures.append('unexpected remote origin ' + parsed.netloc)
            route.abort()
            return
        headers = request.all_headers()
        if path == '/file/download-content':
            assert request.method == 'POST' and request.is_navigation_request()
            assert not parsed.query and 'authorization' not in headers and 'x-storage-scope' not in headers
            assert headers['content-type'].startswith('application/x-www-form-urlencoded')
            form = parse_qs(request.post_data)
            assert list(form) == ['ticket'] and form['ticket'][0] in tickets
            route.fulfill(status=307, headers={'Location': url + path})
            return
        assert headers.get('authorization') == 'fixture-jwt'
        if path == '/api/v1/devices':
            device = dict(deviceId='web-fixture', deviceType='WEB', userId='tester', online=True)
            route.fulfill(json={'device': device, 'deviceToken': 'fixture-token'} if request.method == 'POST' else [device])
            return
        if path == '/api/v1/devices/web-fixture/heartbeat':
            route.fulfill(json={})
            return
        assert path in ('/file/getfilelist', '/file/download-ticket'), 'Unexpected API request: ' + path
        assert request.method == 'POST'
        assert headers.get('x-storage-scope') == ('GROUP' if group else 'PRIVATE')
        assert headers.get('x-storage-scope-id') == (GROUP if group else None)
        if path == '/file/getfilelist':
            route.fulfill(json={'status': 200, 'message': 'ok', 'data': [
                dict(type='File', name=FILE, path=FILE, size=len(bodies[FILE]), lastModified=STAMP),
                dict(type='Directory', name=FOLDER, path=FOLDER, lastModified=STAMP),
            ]})
            return
        data = request.post_data_json
        name = data['path']
        assert name in FILES and data == {'path': name, 'directory': name == FOLDER}
        if reject:
            route.fulfill(status=403, json={'code': 'FORBIDDEN', 'message': '没有权限下载此文件。'})
            return
        ticket = secrets.token_urlsafe(32)
        tickets[ticket] = name
        issued.append((group, name))
        route.fulfill(json={'ticket': ticket})

    with ThreadingHTTPServer(('127.0.0.1', 0), partial(Handler, directory=str(args.dist_dir))) as server, sync_playwright() as pw:
        url = f'http://127.0.0.1:{server.server_port}'
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            browser = pw.chromium.launch(executable_path=args.chrome, headless=True)
            context = browser.new_context(accept_downloads=True, locale='zh-CN', service_workers='block')
            context.route('**/*', fixture)
            context.add_init_script('''
              localStorage.setItem('user-token', 'fixture-jwt');
              localStorage.setItem('user-account', 'tester');
              localStorage.setItem('mf-device-id', 'web-fixture');
              localStorage.setItem('mf-device-token', 'fixture-token');
              localStorage.setItem('mf-device-account', 'tester');
              window.requestTimeouts = {};
              const open = XMLHttpRequest.prototype.open, send = XMLHttpRequest.prototype.send;
              XMLHttpRequest.prototype.open = function(method, url, ...rest) {
                this.fixturePath = new URL(url, location.href).pathname;
                return open.call(this, method, url, ...rest);
              };
              XMLHttpRequest.prototype.send = function(...args) {
                window.requestTimeouts[this.fixturePath] = this.timeout;
                return send.apply(this, args);
              };
            ''')
            page = context.new_page()
            page.on('pageerror', lambda error: failures.append(str(error)))
            page.goto(url + '/files')
            expect(page.locator('.brand-ver')).to_have_text('2.0.0')
            expect(page.get_by_text(FILE, exact=True)).to_be_visible()

            def click_download(name):
                label = ('打包下载 ' if name == FOLDER else '下载 ') + name
                page.get_by_role('button', name=label, exact=True).click()

            for name, expected in FILES.items():
                gate.clear()
                started = time.monotonic()
                with page.expect_download(timeout=8_000) as event:
                    click_download(name)
                assert event.value.suggested_filename == expected and not tickets
                print(f'{expected}: download event after {time.monotonic() - started:.2f}s, tail still held', flush=True)
                gate.set()
                assert event.value.path().read_bytes() == bodies[name]
            assert issued == [(False, FILE), (False, FOLDER)]
            observed = page.evaluate('window.requestTimeouts')
            assert observed['/file/getfilelist'] == 30_000 and observed['/file/download-ticket'] == 30_000, observed
            assert '/file/download-content' not in observed, observed

            group = True
            group_url = url + '/files?group=' + GROUP + '&permission=READ'
            page.goto(group_url)
            batch = []
            page.on('download', lambda item: batch.append(item))
            for name in FILES:
                page.get_by_role('checkbox', name=f'选择 {name}', exact=True).check()
            page.get_by_role('button', name='下载', exact=True).click()
            deadline = time.monotonic() + 8
            while len(batch) < 2 and time.monotonic() < deadline:
                page.wait_for_timeout(50)
            assert {item.suggested_filename: item.path().read_bytes() for item in batch} == {
                FILES[name]: data for name, data in bodies.items()
            }
            assert not tickets and page.url == group_url
            assert set(issued[2:]) == {(True, FILE), (True, FOLDER)}
            reject = True
            click_download(FILE)
            expect(page.get_by_text('没有权限下载此文件。', exact=True)).to_be_visible()
            assert len(batch) == 2 and not tickets and not failures, failures
            browser.close()
        finally:
            gate.set()
            server.shutdown()
            thread.join()
    print(f'PASS: v2 private file + ZIP before EOF, group batch + 403, tail delay={args.delay_seconds:g}s')


if __name__ == '__main__':
    main()
