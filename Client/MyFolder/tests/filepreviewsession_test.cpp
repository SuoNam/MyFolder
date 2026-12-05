#include "../filepreviewsession.h"

#include <QBuffer>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPainter>
#include <QPdfWriter>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTest>
#include <algorithm>
#include <memory>

class MemoryReply : public QNetworkReply
{
public:
    MemoryReply(QByteArray bytes, QByteArray type, QObject *parent) : QNetworkReply(parent), data(std::move(bytes))
    {
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
        setHeader(QNetworkRequest::ContentTypeHeader, type);
    }

    void deliver()
    {
        emit readyRead();
        if (isFinished()) return;
        setFinished(true);
        emit finished();
    }
    void abort() override
    {
        if (isFinished()) return;
        setError(OperationCanceledError, "Cancelled");
        setFinished(true);
        emit finished();
    }
    qint64 bytesAvailable() const override { return data.size() - offset + QNetworkReply::bytesAvailable(); }
protected:
    qint64 readData(char *buffer, qint64 max) override
    {
        const auto n = qMin(max, qint64(data.size() - offset));
        if (n == 0) return -1;
        std::copy_n(data.constData() + offset, n, buffer);
        offset += n;
        return n;
    }
private:
    QByteArray data;
    qsizetype offset = 0;
};

class FilePreviewSessionTest : public QObject
{
    Q_OBJECT
private slots:
    void dialogLoadsAndDisplaysADataImage()
    {
        const QString source = QStringLiteral(MYFOLDER_PREVIEW_SOURCE_DIR "/");
        qmlRegisterType<FilePreviewSession>("MyTest", 1, 0, "FilePreviewSession");
        qmlRegisterSingletonType(QUrl::fromLocalFile(source + "Theme.qml"), "MyTest", 1, 0, "Theme");
        qmlRegisterType(QUrl::fromLocalFile(source + "UiButton.qml"), "MyTest", 1, 0, "UiButton");
        qmlRegisterType(QUrl::fromLocalFile(source + "FilePreviewDialog.qml"), "MyTest", 1, 0, "FilePreviewDialog");
        QQmlEngine engine;
        // The app's generated qmldir lives beside the executables, but its QRC
        // is not linked into this isolated test. Use the fixture registrations.
        auto paths = engine.importPathList();
        paths.removeAll(QCoreApplication::applicationDirPath());
        engine.setImportPathList(paths);
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import QtQuick.Controls
            import MyTest 1.0
            ApplicationWindow {
                width: 960; height: 760; visible: true
                FilePreviewDialog { visible: true }
            })", QUrl::fromLocalFile(source + "PreviewFixture.qml"));
        QTRY_VERIFY(!component.isLoading());
        std::unique_ptr<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));
        auto *session = window->findChild<FilePreviewSession *>();
        auto *display = window->findChild<QObject *>("filePreviewImage");
        QVERIFY(session && display);
        QByteArray png;
        QBuffer out(&png);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QImage picture(80, 40, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(&out, "PNG"));
        out.close();
        auto *image = new MemoryReply(png, "application/octet-stream", this);
        session->start(image, FilePreviewSession::Kind::Image, "picture.png");
        image->deliver();
        // QQuickImage::Ready, not merely a nonempty QUrl on the C++ side.
        QTRY_COMPARE(display->property("status").toInt(), 1);
    }

    void contentAndLimits()
    {
        using Kind = FilePreviewSession::Kind;
        FilePreviewSession preview;
        QCOMPARE(preview.kindForName("code.CPP"), Kind::Text);
        QCOMPARE(preview.kindForName("README"), Kind::Text);
        QCOMPARE(preview.kindForName("presentation.PPTX"), Kind::Office);
        QVERIFY(!preview.supports("archive.zip"));
        auto *text = new MemoryReply("Hello <b>source</b>\n", "application/octet-stream", this);
        preview.start(text, Kind::Text, "README");
        text->deliver();
        QTRY_VERIFY(!preview.busy());
        QCOMPARE(preview.text(), QString("Hello <b>source</b>\n"));
        auto *binary = new MemoryReply(QByteArray("MZ\0\1", 4), "application/octet-stream", this);
        preview.start(binary, Kind::Text, "unknown");
        binary->deliver();
        QTRY_VERIFY(!preview.error().isEmpty());
        QVERIFY(preview.text().isEmpty());
        auto *oversize = new MemoryReply(QByteArray(int(preview.sourceLimit(Kind::Text)) + 1, 'x'), "application/octet-stream", this);
        preview.start(oversize, Kind::Text, "large.txt");
        oversize->deliver();
        QVERIFY(!preview.error().isEmpty());
        QVERIFY(!preview.busy());
    }

    void rendersImageAndPdfPages()
    {
        using Kind = FilePreviewSession::Kind;
        QByteArray png;
        QBuffer out(&png);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QImage picture(80, 40, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(&out, "PNG"));
        out.close();
        FilePreviewSession preview;
        auto *image = new MemoryReply(png, "application/octet-stream", this);
        preview.start(image, Kind::Image, "picture.png");
        image->deliver();
        QTRY_VERIFY(!preview.busy());
        QVERIFY2(preview.image().toString().startsWith("data:image/png;base64,"), qPrintable(preview.error()));
#ifdef MYFOLDER_TEST_PDFIUM
        QByteArray pdf;
        {
            QBuffer pdfOut(&pdf);
            QVERIFY(pdfOut.open(QIODevice::WriteOnly));
            QPdfWriter writer(&pdfOut);
            QPainter painter(&writer);
            painter.fillRect(0, 0, 250, 250, Qt::red);
            QVERIFY(writer.newPage());
            painter.fillRect(0, 0, 250, 250, Qt::blue);
            painter.end();
        }
        auto *doc = new MemoryReply(pdf, "application/pdf", this);
        preview.start(doc, Kind::Office, "slides.pptx");
        doc->deliver();
        QTRY_VERIFY(!preview.busy());
        QVERIFY2(preview.error().isEmpty(), qPrintable(preview.error()));
        QCOMPARE(preview.pages(), 2);
        QCOMPARE(preview.page(), 1);
        const QUrl first = preview.image();
        preview.showPage(2);
        QTRY_COMPARE(preview.page(), 2);
        QVERIFY(preview.image() != first);
#endif
        preview.close();
        QVERIFY(preview.image().isEmpty());
    }
};

QTEST_MAIN(FilePreviewSessionTest)
#include "filepreviewsession_test.moc"
