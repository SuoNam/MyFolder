#include "filepreviewsession.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QLibrary>
#include <QMutex>
#include <QNetworkReply>
#include <QSet>
#include <QStringDecoder>
#include <QtConcurrentRun>
#include <cmath>

#ifdef MYFOLDER_PDFIUM
#include <fpdfview.h>
#endif

namespace {
constexpr qint64 MiB = 1024 * 1024;
using Kind = FilePreviewSession::Kind;

struct RenderedPreview {
    QUrl image;
    QString text;
    QString error;
    int pages = 0;
};

QUrl imageUrl(const QImage &image)
{
    if (image.isNull()) return {};
    QByteArray png;
    QBuffer out(&png);
    if (!out.open(QIODevice::WriteOnly) || !image.save(&out, "PNG")) return {};
    return QUrl(QString::fromLatin1("data:image/png;base64,") + QString::fromLatin1(png.toBase64()));
}

#ifdef MYFOLDER_PDFIUM
// The app packages a pinned non-V8 PDFium binary next to its executable.
struct Pdfium {
    QLibrary library;
    QMutex mutex;
    bool ready = false;
#define PREVIEW_API(name) decltype(&name) name##Fn = nullptr
    PREVIEW_API(FPDF_InitLibrary);
    PREVIEW_API(FPDF_DestroyLibrary);
    PREVIEW_API(FPDF_LoadMemDocument64);
    PREVIEW_API(FPDF_CloseDocument);
    PREVIEW_API(FPDF_GetPageCount);
    PREVIEW_API(FPDF_LoadPage);
    PREVIEW_API(FPDF_ClosePage);
    PREVIEW_API(FPDF_GetPageWidthF);
    PREVIEW_API(FPDF_GetPageHeightF);
    PREVIEW_API(FPDFBitmap_CreateEx);
    PREVIEW_API(FPDFBitmap_Destroy);
    PREVIEW_API(FPDF_RenderPageBitmap);
#undef PREVIEW_API

    Pdfium()
    {
        library.setFileName(QCoreApplication::applicationDirPath() + QStringLiteral("/" MYFOLDER_PDFIUM_BINARY));
        if (!library.load()) return;
#define RESOLVE(name) if (!(name##Fn = reinterpret_cast<decltype(name##Fn)>(library.resolve(#name)))) return
        RESOLVE(FPDF_InitLibrary);
        RESOLVE(FPDF_DestroyLibrary);
        RESOLVE(FPDF_LoadMemDocument64);
        RESOLVE(FPDF_CloseDocument);
        RESOLVE(FPDF_GetPageCount);
        RESOLVE(FPDF_LoadPage);
        RESOLVE(FPDF_ClosePage);
        RESOLVE(FPDF_GetPageWidthF);
        RESOLVE(FPDF_GetPageHeightF);
        RESOLVE(FPDFBitmap_CreateEx);
        RESOLVE(FPDFBitmap_Destroy);
        RESOLVE(FPDF_RenderPageBitmap);
#undef RESOLVE
        FPDF_InitLibraryFn();
        ready = true;
    }
    ~Pdfium() { if (ready) FPDF_DestroyLibraryFn(); }
};

#endif

RenderedPreview renderContent(Kind kind, const QByteArray &bytes, bool checkText, int page)
{
    auto invalid = [] { return RenderedPreview{{}, {}, QObject::tr("文件损坏、受密码保护或无法预览，请下载后打开。")}; };
    if (kind == Kind::Text) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        if (bytes.startsWith(QByteArray::fromHex("fffe"))) decoder = QStringDecoder(QStringDecoder::Utf16LE);
        else if (bytes.startsWith(QByteArray::fromHex("feff"))) decoder = QStringDecoder(QStringDecoder::Utf16BE);
        QString content = decoder(bytes);
        if (decoder.hasError()) {
            // Qt builds with legacy encodings can recognise common Chinese text files.
            QStringDecoder legacy("GB18030");
            if (!legacy.isValid()) return {{}, {}, QObject::tr("不支持此文本编码，请下载后打开。")};
            content = legacy(bytes);
            if (legacy.hasError()) return invalid();
        }
        for (QChar c : content) {
            const auto ch = c.unicode();
            if (ch == 0 || (checkText && ((ch < 32 && ch != 9 && ch != 10 && ch != 13) || (ch >= 127 && ch <= 159))))
                return {{}, {}, QObject::tr("文件不是可识别的纯文本，请下载后打开。")};
        }
        return {{}, content, {}};
    }
    if (kind == Kind::Image) {
        QBuffer buffer;
        buffer.setData(bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        reader.setAutoTransform(true);
        const auto size = reader.size();
        static const QSet<QByteArray> formats{"png", "jpeg", "jpg", "gif", "webp", "bmp", "avif", "ico"};
        if (!formats.contains(reader.format().toLower()) || !size.isValid()
                || qint64(size.width()) * size.height() > 24'000'000) return invalid();
        if (size.width() > 1800 || size.height() > 1800) reader.setScaledSize(size.scaled(1800, 1800, Qt::KeepAspectRatio));
        const auto url = imageUrl(reader.read());
        return url.isEmpty() ? invalid() : RenderedPreview{url, {}, {}};
    }
#ifdef MYFOLDER_PDFIUM
    static Pdfium api;
    if (api.ready) {
        // PDFium is not thread safe; serialize all calls in the application.
        QMutexLocker lock(&api.mutex);
        auto doc = api.FPDF_LoadMemDocument64Fn(bytes.constData(), size_t(bytes.size()), nullptr);
        if (!doc) return invalid();
        const int pages = api.FPDF_GetPageCountFn(doc);
        auto pdfPage = page >= 1 && page <= pages ? api.FPDF_LoadPageFn(doc, page - 1) : nullptr;
        QImage image;
        if (pdfPage) {
            const double w = api.FPDF_GetPageWidthFFn(pdfPage), h = api.FPDF_GetPageHeightFFn(pdfPage);
            const double longest = qMax(w, h);
            if (w > 0 && h > 0 && std::isfinite(w) && std::isfinite(h)) {
                image = QImage(qMax(1, qRound(w / longest * 1700)), qMax(1, qRound(h / longest * 1700)), QImage::Format_RGB32);
                if (!image.isNull()) {
                    image.fill(Qt::white);
                    auto bitmap = api.FPDFBitmap_CreateExFn(image.width(), image.height(), FPDFBitmap_BGRx, image.bits(), int(image.bytesPerLine()));
                    if (bitmap) {
                        api.FPDF_RenderPageBitmapFn(bitmap, pdfPage, 0, 0, image.width(), image.height(), 0, FPDF_ANNOT);
                        api.FPDFBitmap_DestroyFn(bitmap);
                    } else image = QImage();
                }
            }
            api.FPDF_ClosePageFn(pdfPage);
        }
        api.FPDF_CloseDocumentFn(doc);
        lock.unlock();
        const auto url = imageUrl(image);
        return url.isEmpty() ? invalid() : RenderedPreview{url, {}, {}, pages};
    }
#endif
    return {{}, {}, QObject::tr("此安装包缺少 PDF 预览组件，请下载后打开。")};
}
} // namespace

FilePreviewSession::FilePreviewSession(QObject *parent) : QObject(parent) {}

FilePreviewSession::~FilePreviewSession()
{
    if (auto *reply = m_reply.data()) {
        disconnect(reply, nullptr, this, nullptr);
        reply->abort();
    }
}

FilePreviewSession::Kind FilePreviewSession::kindForName(const QString &name)
{
    const int dot = name.lastIndexOf('.');
    if (name.isEmpty()) return Kind::None;
    if (dot <= 0 || dot == name.size() - 1) return Kind::Text;
    const QString ext = name.mid(dot + 1).toLower();
    static const QSet<QString> images{"jpg","jpeg","png","gif","bmp","webp","avif","ico"};
    static const QSet<QString> office{"doc","docx","ppt","pptx"};
    static const QSet<QString> texts{"txt","md","markdown","log","csv","tsv","json","xml","yaml","yml","ini","conf","toml",
                                    "html","htm","css","js","ts","py","sql","sh","svg","c","cpp","h"};
    if (images.contains(ext)) return Kind::Image;
    if (office.contains(ext)) return Kind::Office;
    if (texts.contains(ext)) return Kind::Text;
    return ext == "pdf" ? Kind::Pdf : Kind::None;
}

qint64 FilePreviewSession::sourceLimit(Kind kind)
{
    switch (kind) {
    case Kind::Text: return 2 * MiB;
    case Kind::Image: return 32 * MiB;
    case Kind::Pdf: return 64 * MiB;
    case Kind::Office: return 16 * MiB;
    default: return 0;
    }
}

bool FilePreviewSession::supports(const QString &name) const { return kindForName(name) != Kind::None; }

void FilePreviewSession::close()
{
    ++m_generation;
    if (auto *reply = m_reply.data()) {
        m_reply.clear();
        disconnect(reply, nullptr, this, nullptr);
        reply->abort();
    }
    m_kind = Kind::None;
    m_data.clear();
    m_text.clear();
    m_error.clear();
    m_image.clear();
    m_page = m_pages = 0;
    m_busy = false;
    emit changed();
}

void FilePreviewSession::fail(const QString &message)
{
    close();
    m_error = message;
    emit changed();
}

void FilePreviewSession::start(QNetworkReply *reply, Kind kind, const QString &name)
{
    close();
    m_reply = reply;
    m_kind = kind;
    m_limit = kind == Kind::Office ? 32 * MiB : sourceLimit(kind);
    const int dot = name.lastIndexOf('.');
    m_checkText = dot <= 0 || dot == name.size() - 1;
    m_busy = true;
    emit changed();

    reply->setReadBufferSize(64 * 1024);
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
        if (m_reply == reply && reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > m_limit)
            fail(tr("文件超过预览大小限制，请下载后打开。"));
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] { fetchReady(reply); });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (m_reply != reply) return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status != 200 || reply->error() != QNetworkReply::NoError) {
            if (status == 401 || status == 403) fail(tr("没有权限预览此文件。"));
            else if (status == 404 && m_kind != Kind::Office) fail(tr("文件不存在或已被移动。"));
            else if (status == 413) fail(tr("文件超过预览大小限制，请下载后打开。"));
            else if (m_kind == Kind::Office && (status == 404 || status == 503))
                fail(tr("此后端未启用 Office 预览，请下载原文件。"));
            else fail(tr("预览失败，请下载后打开。"));
            return;
        }
        if (m_kind == Kind::Office && !reply->header(QNetworkRequest::ContentTypeHeader).toString()
                .section(';', 0, 0).trimmed().startsWith(QStringLiteral("application/pdf"), Qt::CaseInsensitive)) {
            fail(tr("Office 预览服务未返回 PDF。"));
            return;
        }
        fetchReady(reply);
        if (m_reply != reply) return;
        m_reply.clear();
        render(1);
    });
}

void FilePreviewSession::fetchReady(QNetworkReply *reply)
{
    if (m_reply != reply) return;
    const auto remaining = m_limit - m_data.size();
    if (reply->bytesAvailable() > remaining) {
        fail(tr("文件超过预览大小限制，请下载后打开。"));
        return;
    }
    m_data.append(reply->readAll());
}

void FilePreviewSession::showPage(int page)
{
    if (!m_busy && page >= 1 && page <= m_pages && page != m_page) render(page);
}

void FilePreviewSession::render(int page)
{
    const auto generation = m_generation;
    m_busy = true;
    emit changed();
    auto *watcher = new QFutureWatcher<RenderedPreview>(this);
    connect(watcher, &QFutureWatcher<RenderedPreview>::finished, this, [this, watcher, page, generation] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (generation != m_generation) return;
        m_image = result.image;
        m_text = result.text;
        m_error = result.error;
        m_pages = result.pages;
        m_page = result.pages ? page : 0;
        if (!m_pages) m_data.clear();
        m_busy = false;
        emit changed();
    });
    watcher->setFuture(QtConcurrent::run(renderContent, m_kind, m_data, m_checkText, page));
}
