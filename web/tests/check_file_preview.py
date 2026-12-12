"""Browser regression for v1.1.2 cloud previews. No production requests."""
import argparse
import io
import secrets
from urllib.parse import parse_qs, quote, urlsplit
from zipfile import ZipFile

from PIL import Image
from playwright.sync_api import expect, sync_playwright

from check_download_timeout import preview_url
from check_responsive import GROUP, STAMP, fixture as default_fixture


def sample_pdf(page_count=2):
    def stream(text):
        data = f'BT /F1 24 Tf 50 160 Td ({text}) Tj ET'.encode()
        return b'<< /Length ' + str(len(data)).encode() + b' >>\nstream\n' + data + b'\nendstream'

    objects = [
        b'<< /Type /Catalog /Pages 2 0 R >>',
        f'<< /Type /Pages /Kids [{" ".join(f"{n + 3} 0 R" for n in range(page_count))}] /Count {page_count} >>'.encode(),
    ]
    font = page_count + 3
    for n in range(page_count):
        objects.append(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 360 240] /Resources << /Font << /F1 {font} 0 R >> >> /Contents {font + n + 1} 0 R >>'.encode())
    objects.append(b'<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>')
    objects.extend(stream(f'Preview page {n + 1}') for n in range(page_count))
    pdf = b'%PDF-1.4\n'
    offsets = []
    for i, obj in enumerate(objects, 1):
        offsets.append(len(pdf))
        pdf += f'{i} 0 obj\n'.encode() + obj + b'\nendobj\n'
    xref = len(pdf)
    pdf += f'xref\n0 {len(objects) + 1}\n0000000000 65535 f \n'.encode()
    pdf += b''.join(f'{offset:010d} 00000 n \n'.encode() for offset in offsets)
    return pdf + f'trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n'.encode()


def sample_word():
    buffer = io.BytesIO()
    with ZipFile(buffer, 'w') as doc:
        doc.writestr('[Content_Types].xml', '''<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
          <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
          <Default Extension="xml" ContentType="application/xml"/>
          <Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>
        </Types>''')
        doc.writestr('_rels/.rels', '''<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
          <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>
        </Relationships>''')
        doc.writestr('word/_rels/document.xml.rels', '''<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
          <Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink" Target="https://example.invalid/" TargetMode="External"/>
        </Relationships>''')
        doc.writestr('word/document.xml', '''<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"
            xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">
          <w:body><w:p><w:r><w:rPr><w:b/></w:rPr><w:t>Word 正文预览</w:t></w:r></w:p>
          <w:p><w:hyperlink r:id="rId2"><w:r><w:t>外链只显示文字</w:t></w:r></w:hyperlink></w:p>
          <w:tbl><w:tr><w:tc><w:p><w:r><w:t>表格预览</w:t></w:r></w:p></w:tc></w:tr></w:tbl></w:body></w:document>''')
    return buffer.getvalue()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--url', default='http://127.0.0.1:4179')
    parser.add_argument('--dist-dir')
    parser.add_argument('--chrome', default=r'C:\Users\Lenovo\AppData\Local\ms-playwright\chromium-1208\chrome-win64\chrome.exe')
    args = parser.parse_args()
    picture = io.BytesIO()
    Image.new('RGB', (300, 160), (60, 140, 105)).save(picture, format='JPEG')
    html = '<p>保留源码，不作为网页渲染。</p>'
    private = {
        '照片.jpg': picture.getvalue(), '源码.html': html.encode(), '同名.txt': '个人文件'.encode(),
        '旧版.doc': b'legacy', '超限.txt': b'x' * (2 * 1024 ** 2 + 1),
        'main.c': b'int main(void) {}', 'module.cpp': b'int module() {}', 'module.h': b'#pragma once',
        'README': '无后缀说明'.encode(), 'binary': b'MZ\x00\x01',
    }
    group = {
        '资料.pdf': sample_pdf(12), '文档.docx': sample_word(), '同名.txt': '群组文件'.encode(),
        '无权限.txt': b'', '失效.pdf': b'not a pdf',
        '旧版演示.ppt': b'legacy slides', '演示.pptx': b'slides', '服务不可用.docx': sample_word(),
    }
    requests = []
    conversions = []
    external = []
    page_errors = []
    tickets = {}

    def fixture(route):
        request = route.request
        parsed = urlsplit(request.url)
        if parsed.path == '/file/download-content':
            assert request.method == 'POST' and not parsed.query
            assert 'authorization' not in request.all_headers()
            body = parse_qs(request.post_data)
            assert list(body) == ['ticket']
            scope, name, data = tickets.pop(body['ticket'][0])
            requests.append((scope, name))
            route.fulfill(body=data, content_type='application/octet-stream',
                          headers={'Content-Disposition': "attachment; filename*=UTF-8''" + quote(name)})
            return
        if parsed.path not in ['/file/getfilelist', '/file/download-ticket', '/file/downloadfile', '/file/previewpdf', '/api/v1/groups']:
            default_fixture(route)
            return
        headers = request.all_headers()
        assert headers.get('authorization') == 'fixture-jwt', headers
        if parsed.path == '/api/v1/groups':
            route.fulfill(json={'status': 200, 'message': 'ok', 'data': [dict(GROUP, myPermission='READ')]})
            return
        scope = headers.get('x-storage-scope')
        assert scope in ('PRIVATE', 'GROUP')
        if scope == 'GROUP':
            assert headers.get('x-storage-scope-id') == GROUP['groupId']
        else:
            assert not headers.get('x-storage-scope-id')
        source = group if scope == 'GROUP' else private
        if parsed.path == '/file/download-ticket':
            body = request.post_data_json
            assert request.method == 'POST' and body['directory'] is False
            name = body['path']
            ticket = secrets.token_urlsafe(32)
            tickets[ticket] = (scope, name, source[name])
            route.fulfill(json={'ticket': ticket})
            return
        if parsed.path == '/file/getfilelist':
            route.fulfill(json={'status': 200, 'message': 'ok', 'data': [
                dict(type='File', name=name, path=name, size=len(data) if name != '超限.txt' else 1, lastModified=STAMP)
                for name, data in source.items()
            ]})
            return
        name = parse_qs(parsed.query)['filePathS'][0]
        if parsed.path == '/file/previewpdf':
            assert name in source
            conversions.append((scope, name))
            if name == '服务不可用.docx':
                route.fulfill(status=503, json={'code': 'OFFICE_PREVIEW_UNAVAILABLE'})
                return
            route.fulfill(body=sample_pdf(2), content_type='application/pdf')
            return
        requests.append((scope, name))
        if name == '无权限.txt':
            route.fulfill(status=403, json={'code': 'FORBIDDEN'})
            return
        route.fulfill(body=source[name], content_type='application/octet-stream',
                      headers={'Content-Disposition': 'attachment'})

    with preview_url(args.url, args.dist_dir) as url, sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=args.chrome)
        for width, height in [(1280, 900), (390, 500)]:
            context = browser.new_context(viewport={'width': width, 'height': height}, accept_downloads=True,
                                          has_touch=width < 500, is_mobile=width < 500)
            context.route('https://api.myfolder.com.cn/**', fixture)
            context.route('https://example.invalid/**', lambda route: (external.append(route.request.url), route.abort()))
            context.add_init_script("""localStorage.setItem('user-token', 'fixture-jwt');
              localStorage.setItem('user-account', 'tester'); localStorage.setItem('mf-device-id', 'web-fixture');
              localStorage.setItem('mf-device-token', 'fixture-token'); localStorage.setItem('mf-device-account', 'tester');""")
            page = context.new_page()
            page.on('pageerror', lambda error: page_errors.append(str(error)))
            downloads = []
            page.on('download', lambda download: downloads.append(download))
            page.goto(url + '/files')

            def preview(name, action=False):
                page.get_by_role('button', name=('预览 ' if action else '') + name, exact=True).click()
                dialog = page.get_by_role('dialog', name=name, exact=True)
                expect(dialog).to_be_visible()
                assert dialog.evaluate('el => el.getBoundingClientRect().right <= innerWidth')
                return dialog

            def close(dialog):
                dialog.get_by_role('button', name='关闭预览').click()
                expect(dialog).to_have_count(0)

            dialog = preview('照片.jpg')
            expect(dialog.get_by_role('img', name='照片.jpg')).to_be_visible()
            dialog.get_by_role('button', name='放大').click()
            expect(dialog.get_by_role('button', name='125%')).to_be_visible()
            page.keyboard.press('Escape')
            expect(page.get_by_role('button', name='照片.jpg', exact=True)).to_be_focused()
            dialog = preview('源码.html', True)
            expect(dialog.locator('pre')).to_have_text(html)
            expect(dialog.locator('.preview-body p')).to_have_count(0)
            close(dialog)
            dialog = preview('同名.txt')
            expect(dialog.locator('pre')).to_have_text('个人文件')
            close(dialog)
            dialog = preview('超限.txt')
            expect(dialog.get_by_role('alert')).to_have_text('文件超过预览大小限制，请下载后打开。')
            close(dialog)
            for name, text in [('main.c', 'int main(void) {}'), ('module.cpp', 'int module() {}'),
                               ('module.h', '#pragma once'), ('README', '无后缀说明')]:
                dialog = preview(name)
                expect(dialog.locator('pre')).to_have_text(text)
                close(dialog)
            dialog = preview('binary')
            expect(dialog.get_by_role('alert')).to_have_text('文件不是可识别的纯文本。')
            close(dialog)
            dialog = preview('旧版.doc')
            expect(dialog.locator('[data-page="1"] canvas')).to_be_visible(timeout=15000)
            assert not downloads
            with page.expect_download() as download:
                dialog.get_by_role('button', name='下载', exact=True).click()
            assert download.value.suggested_filename == '旧版.doc'
            assert download.value.path().read_bytes() == private['旧版.doc']
            close(dialog)

            page.goto(url + '/groups')
            page.get_by_role('button', name='打开文件区').click()
            dialog = preview('同名.txt', True)
            expect(dialog.locator('pre')).to_have_text('群组文件')
            with page.expect_download() as download:
                dialog.get_by_role('button', name='下载', exact=True).click()
            assert download.value.path().read_bytes() == group['同名.txt']
            close(dialog)
            dialog = preview('文档.docx')
            expect(dialog.locator('[data-page="1"] canvas')).to_be_visible(timeout=15000)
            assert ('GROUP', '文档.docx') in conversions
            assert ('GROUP', '文档.docx') not in requests, 'Preview should not fetch the original DOCX'
            with page.expect_download() as download:
                dialog.get_by_role('button', name='下载', exact=True).click()
            assert download.value.path().read_bytes() == group['文档.docx']
            # Keep the next viewport's assertion about preview-vs-download independent.
            requests.remove(('GROUP', '文档.docx'))
            close(dialog)
            for name in ['旧版演示.ppt', '演示.pptx']:
                dialog = preview(name)
                expect(dialog.locator('[data-page="1"] canvas')).to_be_visible(timeout=15000)
                dialog.get_by_role('button', name='下一页').click()
                expect(dialog.locator('[data-page="2"] canvas')).to_be_visible(timeout=15000)
                close(dialog)
            dialog = preview('服务不可用.docx')
            expect(dialog.get_by_role('alert')).to_have_text('Office 预览服务暂不可用，请稍后重试或下载原文件。')
            close(dialog)
            dialog = preview('资料.pdf')
            expect(dialog.get_by_role('button', name='下一页')).to_be_enabled(timeout=15000)
            canvas = dialog.locator('[data-page="1"] canvas')
            expect(canvas).to_be_visible(timeout=15000)
            assert canvas.evaluate('''canvas => {
                const pixels = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
                return pixels.some((v, i) => i % 4 !== 3 && v < 100 && pixels[i + 3 - i % 4] > 0);
            }''')
            reading = dialog.get_by_label('PDF 连续滚动阅读区')
            if width > 500:
                reading.hover()
                page.mouse.wheel(0, 20000)
            else:
                reading.evaluate('el => el.scrollTo(0, el.scrollHeight)')
            page_number = dialog.get_by_role('spinbutton', name='PDF 页码')
            expect(page_number).to_have_value('12')
            expect(dialog.locator('[data-page="12"] canvas')).to_be_visible()
            assert reading.locator('canvas:visible').count() <= 7
            page_number.fill('2')
            page_number.press('Enter')
            expect(page_number).to_have_value('2')
            dialog.get_by_role('button', name='上一页').click()
            expect(page_number).to_have_value('1')
            close(dialog)
            dialog = preview('无权限.txt')
            expect(dialog.get_by_role('alert')).to_have_text('没有权限预览此文件。')
            close(dialog)
            dialog = preview('失效.pdf')
            expect(dialog.get_by_role('alert')).to_be_visible()
            close(dialog)
            assert len(downloads) == 3, 'Preview initiated an unintended download'
            context.close()
        assert not page_errors and not external, (page_errors, external)
        assert ('PRIVATE', '同名.txt') in requests and ('GROUP', '同名.txt') in requests
        assert ('PRIVATE', '旧版.doc') in conversions and ('GROUP', '旧版演示.ppt') in conversions
        browser.close()
    print('Cloud preview passed on desktop/mobile: scopes, C/C++, extensionless text, binary rejection, DOC/DOCX/PPT/PPTX and PDF')


if __name__ == '__main__':
    main()
