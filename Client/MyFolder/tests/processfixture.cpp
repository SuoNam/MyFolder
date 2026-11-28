#include <QCoreApplication>
#include <QProcess>
#include <QTimer>
#include <cstdio>
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.contains("--child")) { QTimer::singleShot(60000, &app, &QCoreApplication::quit); return app.exec(); }
    qint64 pid = 0;
    if (!QProcess::startDetached(app.applicationFilePath(), {"--child"}, QString(), &pid)) return 2;
    std::printf("%lld\n", static_cast<long long>(pid)); std::fflush(stdout);
    QTimer::singleShot(args.contains("--exit") ? 200 : 60000, &app, &QCoreApplication::quit);
    return app.exec();
}
