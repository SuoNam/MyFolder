#include <QtTest>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQuickStyle>
#include <QTemporaryDir>
#include <QFile>

class InventoryUiStub : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool connected MEMBER connected NOTIFY changed)
    Q_PROPERTY(QVariantMap inventoryStatus MEMBER inventoryStatus NOTIFY changed)
    Q_PROPERTY(QVariantMap discoveryStatus MEMBER discoveryStatus NOTIFY discoveryStatusChanged)
    Q_PROPERTY(QVariantMap softwarePage MEMBER softwarePage NOTIFY softwarePageChanged)
    Q_PROPERTY(QVariantMap resourceStatus MEMBER resourceStatus NOTIFY resourceStatusChanged)
    Q_PROPERTY(QVariantMap reportStatus MEMBER reportStatus NOTIFY reportStatusChanged)
    Q_PROPERTY(QVariantMap aiStatus MEMBER aiStatus NOTIFY aiStatusChanged)
    Q_PROPERTY(QVariantMap capabilityPage MEMBER capabilityPage NOTIFY capabilityPageChanged)
    Q_PROPERTY(QVariantMap maintenanceStatus MEMBER maintenanceStatus NOTIFY changed)
public:
    bool connected = false;
    QVariantMap inventoryStatus{{"state", "IDLE"}, {"busy", false}};
    QVariantMap discoveryStatus{{"state", "IDLE"}, {"busy", false}, {"revision", 0}};
    QVariantMap softwarePage;
    QVariantMap lastConfiguration;
    QVariantMap resourceStatus, reportStatus;
    QVariantMap aiStatus, capabilityPage;
    QVariantMap maintenanceStatus;
    QString lastAiKind, lastSoftware;
    int refreshes = 0;
    int cancels = 0;
    Q_INVOKABLE void refreshInventory() { ++refreshes; }
    Q_INVOKABLE void cancelInventory() { ++cancels; }
    Q_INVOKABLE void refreshDiscovery(const QVariantMap &configuration) { lastConfiguration = configuration; ++refreshes; }
    Q_INVOKABLE void cancelDiscovery() { ++cancels; }
    Q_INVOKABLE void loadSoftwarePage(int, const QString &) {}
    Q_INVOKABLE void configureResources(bool enabled, int intervalMs) { lastConfiguration = {{"enabled", enabled}, {"intervalMs", intervalMs}}; }
    Q_INVOKABLE void configureMaintenance(const QVariantMap &configuration) { lastConfiguration = configuration; }
    Q_INVOKABLE void sampleResources() {}
    Q_INVOKABLE void configureReports(const QVariantMap &policy) { lastConfiguration = policy; }
    Q_INVOKABLE void publishReport() {}
    Q_INVOKABLE void configureAi(const QVariantMap &configuration) { lastConfiguration = configuration; }
    Q_INVOKABLE void startAi(const QString &kind, const QString &software, const QVariantMap &options) { lastAiKind = kind; lastSoftware = software; lastConfiguration = options; }
    Q_INVOKABLE void cancelAi() {}
    Q_INVOKABLE void startAiBatch(const QString &, const QVariantList &, const QVariantMap &) {}
    Q_INVOKABLE void checkCapability(const QString &, bool) {}
    Q_INVOKABLE void inspectEvidence(const QString &) {}
    Q_INVOKABLE void inspectCapabilityHistory(const QString &) {}
    Q_INVOKABLE void loadCapabilities(int, const QString &) {}
    Q_INVOKABLE void refreshCapabilityPage() { emit aiActionFeedback("能力表已刷新", true); }
signals:
    void aiActionFeedback(const QString &, bool);
    void changed();
    void discoveryStatusChanged();
    void softwarePageChanged();
    void resourceStatusChanged();
    void reportStatusChanged();
    void aiStatusChanged();
    void capabilityPageChanged();
};

class InventoryPanelTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QQuickStyle::setStyle("Fusion"); }
    void loadsAndRespondsToLocalState();
    void discoveryPanelRequestsBoundedScanAndShowsCatalog();
    void resourceAndReportPanelsLoadWithoutWarnings();
    void aiPanelKeepsSecretsBlankAndStartsSelectedSoftware();
    void perceptionPageSwitchesAllPanelsWithoutWarnings();
};

void InventoryPanelTest::loadsAndRespondsToLocalState()
{
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    for (const QString &name : {"DeviceInventoryPanel.qml", "Theme.qml", "UiButton.qml", "UiInput.qml"})
        QVERIFY(QFile::copy(QString(INVENTORY_QML_DIR) + "/" + name, fixture.path() + "/" + name));
    QFile qmldir(fixture.path() + "/qmldir");
    QVERIFY(qmldir.open(QIODevice::WriteOnly));
    qmldir.write("singleton Theme 1.0 Theme.qml\nDeviceInventoryPanel 1.0 DeviceInventoryPanel.qml\n"
                 "UiButton 1.0 UiButton.qml\nUiInput 1.0 UiInput.qml\n");
    qmldir.close();
    InventoryUiStub stub;
    QQmlEngine engine;
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    engine.rootContext()->setContextProperty("AgentServiceClient", &stub);
    QQmlComponent component(&engine, QUrl::fromLocalFile(fixture.path() + "/DeviceInventoryPanel.qml"));
    QScopedPointer<QObject> object(component.create());
    QVERIFY2(object, qPrintable(component.errorString()));
    auto item = qobject_cast<QQuickItem *>(object.data());
    QVERIFY(item);
    QQuickWindow window;
    window.resize(900, 640);
    item->setParentItem(window.contentItem());
    item->setWidth(880);
    item->setHeight(item->implicitHeight());
    window.show();
    auto refresh = object->findChild<QQuickItem *>("refreshInventoryButton");
    auto cancel = object->findChild<QQuickItem *>("cancelInventoryButton");
    auto search = object->findChild<QQuickItem *>("inventorySearch");
    auto list = object->findChild<QQuickItem *>("inventoryList");
    QVERIFY(refresh && cancel && search && list);
    QVERIFY(!refresh->isEnabled());
    stub.connected = true;
    emit stub.changed();
    QTRY_VERIFY(refresh->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(refresh, "clicked"));
    QCOMPARE(stub.refreshes, 1);
    stub.inventoryStatus = {{"state", "COLLECTING"}, {"busy", true}};
    emit stub.changed();
    QTRY_VERIFY(!refresh->isEnabled());
    QVERIFY(cancel->isVisible());
    QVERIFY(QMetaObject::invokeMethod(cancel, "clicked"));
    QCOMPARE(stub.cancels, 1);
    const QVariantList rows{
        QVariantMap{{"name", "Python"}, {"version", "3.12"}, {"publisher", "Python Foundation"},
                    {"source", "test"}, {"installLocation", "C:/Python"}},
        QVariantMap{{"name", "Git"}, {"version", "2.46"}, {"publisher", "Git Project"},
                    {"source", "test"}, {"installLocation", "C:/Git"}}};
    stub.inventoryStatus = {{"state", "READY"}, {"busy", false}, {"snapshot", QVariantMap{
        {"collectedAt", "2026-11-19T00:00:00Z"}, {"system", QVariantMap{{"osName", "Test OS"}}},
        {"collection", QVariantMap{}}, {"software", rows}}}};
    emit stub.changed();
    QTRY_COMPARE(list->property("count").toInt(), 2);
    QVERIFY(!cancel->isVisible());
    search->setProperty("text", "python");
    QTRY_COMPARE(list->property("count").toInt(), 1);
    search->setProperty("text", "does-not-exist");
    QTRY_COMPARE(list->property("count").toInt(), 0);
    search->setProperty("text", "");
    QTRY_COMPARE(list->property("count").toInt(), 2);
    QTest::qWait(100);
    QCOMPARE(warnings.count(), 0);
    item->setParentItem(nullptr);
}

void InventoryPanelTest::discoveryPanelRequestsBoundedScanAndShowsCatalog()
{
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    for (const QString &name : {"SoftwareDiscoveryPanel.qml", "Theme.qml", "UiButton.qml", "UiInput.qml", "UiCheckBox.qml"})
        QVERIFY(QFile::copy(QString(INVENTORY_QML_DIR) + "/" + name, fixture.path() + "/" + name));
    QFile qmldir(fixture.path() + "/qmldir"); QVERIFY(qmldir.open(QIODevice::WriteOnly));
    qmldir.write("singleton Theme 1.0 Theme.qml\nUiButton 1.0 UiButton.qml\nUiInput 1.0 UiInput.qml\nUiCheckBox 1.0 UiCheckBox.qml\n"); qmldir.close();
    InventoryUiStub stub; stub.connected = true;
    QQmlEngine engine; QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    engine.rootContext()->setContextProperty("AgentServiceClient", &stub);
    QQmlComponent component(&engine, QUrl::fromLocalFile(fixture.path() + "/SoftwareDiscoveryPanel.qml"));
    QScopedPointer<QObject> object(component.create());
    QVERIFY2(object, qPrintable(component.errorString()));
    auto item = qobject_cast<QQuickItem *>(object.data()); QVERIFY(item);
    QQuickWindow window; window.resize(900, 1000); item->setParentItem(window.contentItem());
    item->setWidth(880); item->setHeight(item->implicitHeight()); window.show();
    auto button = object->findChild<QQuickItem *>("startDiscoveryButton");
    auto input = object->findChild<QObject *>("discoveryRoots");
    auto list = object->findChild<QObject *>("softwareCatalogList");
    QVERIFY(button && input && list); QVERIFY(button->isEnabled());
    input->setProperty("text", "C:/Tools\nD:/Portable");
    QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
    QCOMPARE(stub.lastConfiguration.value("roots").toStringList(), QStringList({"C:/Tools", "D:/Portable"}));
    QCOMPARE(stub.lastConfiguration.value("maxEntries").toInt(), 20000);
    QVERIFY(!stub.lastConfiguration.value("includePathTools").toBool());
    stub.discoveryStatus = {{"state", "COLLECTING"}, {"busy", true}}; emit stub.discoveryStatusChanged();
    QTRY_VERIFY(!button->isEnabled());
    stub.softwarePage = {{"total", 1}, {"rows", QVariantList{QVariantMap{{"name", "Example"}, {"version", "1"},
        {"discoveryState", "REGISTERED"}, {"presence", "OBSERVED"}, {"sourceEvidence", QVariantList{}}}}}};
    emit stub.softwarePageChanged(); QTRY_COMPARE(list->property("count").toInt(), 1);
    stub.discoveryStatus = {{"state", "LOADING"}, {"busy", true}}; emit stub.discoveryStatusChanged();
    QCOMPARE(input->property("text").toString(), QString());
    QTest::qWait(100); QCOMPARE(warnings.count(), 0);
    item->setParentItem(nullptr);
}

void InventoryPanelTest::resourceAndReportPanelsLoadWithoutWarnings()
{
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    for (const QString &name : {"ResourceMonitorPanel.qml", "PerceptionReportPanel.qml", "Theme.qml", "UiButton.qml", "UiCheckBox.qml"})
        QVERIFY(QFile::copy(QString(INVENTORY_QML_DIR) + "/" + name, fixture.path() + "/" + name));
    QFile qmldir(fixture.path() + "/qmldir"); QVERIFY(qmldir.open(QIODevice::WriteOnly));
    qmldir.write("singleton Theme 1.0 Theme.qml\nUiButton 1.0 UiButton.qml\nUiCheckBox 1.0 UiCheckBox.qml\n"); qmldir.close();
    InventoryUiStub stub; stub.connected = true;
    stub.resourceStatus = {{"enabled", true}, {"intervalMs", 5000}, {"snapshot", QVariantMap{
        {"sampledAt", "2026-11-20T00:00:00Z"}, {"cpu", QVariantMap{{"value", 25}}},
        {"interfaces", QVariantList{QVariantMap{{"name", "Test NIC"}, {"type", "ETHERNET"}, {"running", true}, {"mtu", 1500}}}}}}};
    stub.reportStatus = {{"configured", true}, {"busy", false}, {"policy", QVariantMap{{"enabled", false}}},
        {"preview", QVariantMap{{"summary", "Local report <b>plain text</b>"}}}};
    for (const QString &file : {"ResourceMonitorPanel.qml", "PerceptionReportPanel.qml"}) {
        QQmlEngine engine; QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        engine.rootContext()->setContextProperty("AgentServiceClient", &stub);
        QQmlComponent component(&engine, QUrl::fromLocalFile(fixture.path() + "/" + file));
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
        auto item = qobject_cast<QQuickItem *>(object.data()); QVERIFY(item);
        QQuickWindow window; window.resize(900, 800); item->setParentItem(window.contentItem());
        item->setWidth(880); item->setHeight(item->implicitHeight()); window.show(); QTest::qWait(50);
        if (file == "ResourceMonitorPanel.qml") {
            auto button = object->findChild<QObject *>("toggleResourceMonitor"); QVERIFY(button);
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
            QVERIFY(!stub.lastConfiguration.value("enabled").toBool());
        } else {
            auto checkbox = object->findChild<QObject *>("sharePerceptionReport"); QVERIFY(checkbox);
            QVERIFY(!checkbox->property("checked").toBool());
            checkbox->setProperty("checked", true); QVERIFY(QMetaObject::invokeMethod(checkbox, "clicked"));
            QVERIFY(stub.lastConfiguration.value("enabled").toBool());
        }
        QCOMPARE(warnings.count(), 0); item->setParentItem(nullptr);
    }
}

void InventoryPanelTest::aiPanelKeepsSecretsBlankAndStartsSelectedSoftware()
{
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    for (const QString &name : {"AiExplorationPanel.qml", "Theme.qml", "UiButton.qml", "UiInput.qml", "UiComboBox.qml", "UiCheckBox.qml", "UiProgress.qml"})
        QVERIFY(QFile::copy(QString(INVENTORY_QML_DIR) + "/" + name, fixture.path() + "/" + name));
    QFile qmldir(fixture.path() + "/qmldir"); QVERIFY(qmldir.open(QIODevice::WriteOnly));
    qmldir.write("singleton Theme 1.0 Theme.qml\nUiButton 1.0 UiButton.qml\nUiInput 1.0 UiInput.qml\nUiComboBox 1.0 UiComboBox.qml\nUiCheckBox 1.0 UiCheckBox.qml\nUiProgress 1.0 UiProgress.qml\n"); qmldir.close();
    InventoryUiStub stub; stub.connected = true;
    stub.aiStatus = {{"state", "IDLE"}, {"ready", true}, {"busy", false}, {"automatic", QVariantMap{
        {"state", "EXPLORING"}, {"total", 10}, {"completed", 4}, {"failed", 1}, {"active", 3}}}, {"modelConfiguration", QVariantMap{
        {"baseUrl", "http://127.0.0.1:1234/v1"}, {"model", "test-model"}, {"hasKey", true}, {"encryptedStorage", true}}}};
    stub.softwarePage = {{"rows", QVariantList{QVariantMap{{"softwareId", "software-A"}, {"name", "Example Tool"}, {"installLocation", "C:/Example"}}}}};
    stub.capabilityPage = {{"total", 1}, {"rows", QVariantList{QVariantMap{{"id", "capability-A"}, {"name", "Test capability"},
        {"description", "Plain text <b>not HTML</b>"}, {"softwareName", "Example Tool"}, {"availability", "UNKNOWN"},
        {"confidence", "INFERRED"}, {"availabilityReason", "NOT_CHECKED"}}}}};
    QQmlEngine engine; QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    engine.rootContext()->setContextProperty("AgentServiceClient", &stub);
    QQmlComponent component(&engine, QUrl::fromLocalFile(fixture.path() + "/AiExplorationPanel.qml"));
    QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
    auto item = qobject_cast<QQuickItem *>(object.data()); QVERIFY(item);
    QQuickWindow window; window.resize(1000, 1000); item->setParentItem(window.contentItem());
    item->setWidth(980); item->setHeight(item->implicitHeight()); window.show();
    auto key = object->findChild<QObject *>("aiModelKey"), choice = object->findChild<QObject *>("aiSoftwareChoice");
    auto identify = object->findChild<QQuickItem *>("identifySoftwareButton");
    QVERIFY(key && choice && identify); QCOMPARE(key->property("text").toString(), QString());
    auto progress = object->findChild<QQuickItem *>("capabilityInitializationProgress");
    QVERIFY(progress && progress->isVisible());
    QCOMPARE(progress->property("value").toDouble(), 0.5);
    stub.aiStatus.insert("failureLog", QVariantMap{{"path", "C:/MyFolder/ai-failures.jsonl"}, {"entries", QVariantList{
        QVariantMap{{"softwareName", "Example Tool"}, {"phase", "连接模型接口"}, {"code", "MODEL_CONNECT_TIMEOUT"},
                    {"message", "连接模型接口超时"}, {"finishedAt", "2026-11-26T12:00:00.000Z"}}}}});
    emit stub.aiStatusChanged();
    auto failures = object->findChild<QQuickItem *>("viewCapabilityFailures");
    auto failuresDialog = object->findChild<QObject *>("capabilityFailuresDialog");
    QVERIFY(failures && failures->isEnabled() && failuresDialog);
    QVERIFY(QMetaObject::invokeMethod(failures, "clicked"));
    QTRY_VERIFY(failuresDialog->property("visible").toBool());
    auto failureList = failuresDialog->findChild<QObject *>("capabilityFailureEntries");
    QVERIFY(failureList); QTRY_COMPARE(failureList->property("count").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(failuresDialog, "close"));
    auto softwareDetails = object->findChild<QObject *>("softwareCapabilityDetailsDialog");
    QVERIFY(softwareDetails);
    QVERIFY(softwareDetails->setProperty("value", QVariantMap{{"softwareName", "Example Tool"},
        {"description", "软件用途：查看文档 [w1]。\r\n功能与场景：打印选定页面 [w12]\r\n使用方式：公开资料未给出明确的界面操作步骤；打开文件 [w1][w2]\r\n使用方法：点击打印 [w2]\r\n使用条件：需要已配置的打印机 [w2]\r\n本机发现：example.exe（文件已核对） [e2]"},
        {"keyFilePaths", QStringList{"C:/Example/example.exe"}},
        {"researchSources", QVariantList{QVariantMap{{"id", "w1"}, {"title", "Hidden source title"}}}},
        {"evidenceRefs", QStringList{"job:e1"}}, {"healthAssessment", "Hidden health assessment"}}));
    QVERIFY(QMetaObject::invokeMethod(softwareDetails, "open"));
    QTRY_VERIFY(softwareDetails->property("visible").toBool());
    const auto summaryText = softwareDetails->findChild<QObject *>("softwareDetailDescription");
    const auto usageText = softwareDetails->findChild<QObject *>("softwareDetailUsage");
    const auto pathsText = softwareDetails->findChild<QObject *>("softwareDetailPaths");
    const auto tasksText = softwareDetails->findChild<QObject *>("softwareDetailTasks");
    const auto termsText = softwareDetails->findChild<QObject *>("softwareDetailRequirements");
    const auto localText = softwareDetails->findChild<QObject *>("softwareDetailLocal");
    QVERIFY(summaryText && usageText && pathsText && tasksText && termsText && localText);
    QCOMPARE(summaryText->property("text").toString(), QString("查看文档。"));
    QCOMPARE(usageText->property("text").toString(), QString("打开文件\n点击打印"));
    QCOMPARE(pathsText->property("text").toString(), QString("C:/Example/example.exe"));
    QCOMPARE(tasksText->property("text").toString(), QString("打印选定页面"));
    QCOMPARE(termsText->property("text").toString(), QString("需要已配置的打印机"));
    QCOMPARE(localText->property("text").toString(), QString("example.exe（文件已核对）"));
    for (const auto child : softwareDetails->findChildren<QObject *>()) {
        const auto text = child->property("text").toString();
        QVERIFY(!text.contains("Hidden source title") && !text.contains("Hidden health assessment"));
        QVERIFY(!text.contains("目录证据") && !text.contains("最近能力版本"));
    }
    QVERIFY(softwareDetails->setProperty("value", QVariantMap{{"softwareName", "Legacy Tool"},
        {"description", "软件用途：查看文档 [w1]\n使用方法：公开资料未给出明确的界面操作步骤 [w2]。"}}));
    QTRY_VERIFY(!usageText->property("visible").toBool());
    QTRY_VERIFY(!pathsText->property("visible").toBool());
    QVERIFY(usageText->property("text").toString().isEmpty());
    QVERIFY(QMetaObject::invokeMethod(softwareDetails, "close"));
    auto feedback = object->findChild<QObject *>("capabilityActionFeedback");
    QVERIFY(feedback);
    const auto feedbackHeight = feedback->property("height").toDouble();
    stub.refreshCapabilityPage();
    QCOMPARE(feedback->property("text").toString(), QString("能力表已刷新"));
    QCOMPARE(feedback->property("height").toDouble(), feedbackHeight);
    QCOMPARE(choice->property("displayText").toString(), QString("Example Tool"));
    QTRY_VERIFY(identify->isEnabled()); QVERIFY(QMetaObject::invokeMethod(identify, "clicked"));
    QCOMPARE(stub.lastAiKind, QString("IDENTIFY")); QCOMPARE(stub.lastSoftware, QString("software-A"));
    auto save = object->findChild<QQuickItem *>("saveAiConfiguration"); QVERIFY(save && save->isEnabled());
    stub.aiStatus.insert("busy", true);
    stub.aiStatus.insert("controlsBusy", false);
    emit stub.aiStatusChanged();
    QVERIFY(save->isEnabled());
    QVERIFY(!identify->isEnabled());
    stub.aiStatus.insert("controlsBusy", true);
    emit stub.aiStatusChanged();
    QVERIFY(!save->isEnabled());
    stub.aiStatus = {{"state", "LOADING"}, {"busy", true}}; emit stub.aiStatusChanged();
    QCOMPARE(key->property("text").toString(), QString());
    QTest::qWait(100); QCOMPARE(warnings.count(), 0); item->setParentItem(nullptr);
}

void InventoryPanelTest::perceptionPageSwitchesAllPanelsWithoutWarnings()
{
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    for (const QString &name : {"PerceptionPage.qml", "DeviceInventoryPanel.qml", "SoftwareDiscoveryPanel.qml", "ResourceMonitorPanel.qml", "PerceptionReportPanel.qml", "AiExplorationPanel.qml",
        "Theme.qml", "UiButton.qml", "UiInput.qml", "UiComboBox.qml", "UiCheckBox.qml", "UiProgress.qml"})
        QVERIFY(QFile::copy(QString(INVENTORY_QML_DIR) + "/" + name, fixture.path() + "/" + name));
    QFile qmldir(fixture.path() + "/qmldir"); QVERIFY(qmldir.open(QIODevice::WriteOnly));
    qmldir.write("singleton Theme 1.0 Theme.qml\nUiButton 1.0 UiButton.qml\nUiInput 1.0 UiInput.qml\nUiComboBox 1.0 UiComboBox.qml\nUiCheckBox 1.0 UiCheckBox.qml\nUiProgress 1.0 UiProgress.qml\n"); qmldir.close();
    InventoryUiStub stub; stub.connected = true; stub.aiStatus = {{"state", "UNCONFIGURED"}, {"ready", false}, {"busy", false}};
    stub.resourceStatus = {{"enabled", false}, {"busy", false}}; stub.reportStatus = {{"configured", false}, {"busy", false}};
    QQmlEngine engine; QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    engine.rootContext()->setContextProperty("AgentServiceClient", &stub);
    QQmlComponent component(&engine, QUrl::fromLocalFile(fixture.path() + "/PerceptionPage.qml"));
    QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
    auto item = qobject_cast<QQuickItem *>(object.data()); QVERIFY(item);
    QQuickWindow window; window.resize(1000, 900); item->setParentItem(window.contentItem()); item->setWidth(1000); item->setHeight(900); window.show();
    auto tabs = object->findChild<QObject *>("perceptionTabs"); QVERIFY(tabs);
    for (int tab = 0; tab < 5; ++tab) {
        tabs->setProperty("currentIndex", tab); QTest::qWait(100);
        const auto output = qEnvironmentVariable("MYFOLDER_TEST_PREVIEW_DIR");
        if (!output.isEmpty()) {
            QVERIFY(QDir().mkpath(output)); const auto frame = window.grabWindow(); QVERIFY(!frame.isNull());
            QVERIFY(frame.save(QDir(output).filePath(QString("perception-tab-%1.png").arg(tab))));
        }
    }
    QCOMPARE(warnings.count(), 0); item->setParentItem(nullptr);
}

QTEST_MAIN(InventoryPanelTest)
#include "inventorypanel_test.moc"
