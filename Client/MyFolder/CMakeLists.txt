cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "")
endif()

project(MyFolder VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Quick QuickControls2 Core Gui Concurrent Network WebSockets Widgets Sql)
find_package(LibDataChannel CONFIG REQUIRED)
qt_standard_project_setup(REQUIRES 6.8)

qt_add_executable(appMyFolder main.cpp)
target_compile_definitions(appMyFolder PRIVATE MYFOLDER_VERSION="${PROJECT_VERSION}")

add_library(MyFolderFilePreview STATIC filepreviewsession.h filepreviewsession.cpp)
target_link_libraries(MyFolderFilePreview PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Concurrent)
include(PdfiumPreview.cmake)
target_link_libraries(appMyFolder PRIVATE MyFolderFilePreview)
myfolder_attach_preview_runtime(appMyFolder)
option(MYFOLDER_PREVIEW_TESTS "Build the desktop file preview regression test" OFF)
if(MYFOLDER_PREVIEW_TESTS)
    enable_testing()
    find_package(Qt6 REQUIRED COMPONENTS Test)
    qt_add_executable(filepreviewsession_test tests/filepreviewsession_test.cpp)
    target_link_libraries(filepreviewsession_test PRIVATE MyFolderFilePreview Qt6::Test Qt6::Qml Qt6::Quick Qt6::QuickControls2)
    target_compile_definitions(filepreviewsession_test PRIVATE MYFOLDER_PREVIEW_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    if(MYFOLDER_PDFIUM_BINARY)
        target_compile_definitions(filepreviewsession_test PRIVATE MYFOLDER_TEST_PDFIUM)
    endif()
    myfolder_attach_preview_runtime(filepreviewsession_test)
    add_test(NAME filepreviewsession_test COMMAND filepreviewsession_test
        -o "${CMAKE_CURRENT_BINARY_DIR}/preview-results.txt,txt")
    set_tests_properties(filepreviewsession_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
endif()

add_library(MyFolderDesktopTools STATIC
    libs/desktop/desktopwindowadapter.h
    libs/desktop/desktopwindowadapter.cpp
)
target_link_libraries(MyFolderDesktopTools PUBLIC Qt6::Core Qt6::Gui)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(X11 REQUIRED)
    if(NOT X11_XTest_FOUND OR NOT X11_Xrandr_FOUND)
        message(FATAL_ERROR "Linux X11 desktop backend requires libxtst-dev and libxrandr-dev")
    endif()
    target_sources(MyFolderDesktopTools PRIVATE libs/desktop/x11desktopbackend.cpp)
    target_compile_definitions(MyFolderDesktopTools PUBLIC MYFOLDER_X11=1)
    target_include_directories(MyFolderDesktopTools PRIVATE ${X11_INCLUDE_DIR})
    target_link_libraries(MyFolderDesktopTools PUBLIC ${X11_LIBRARIES} ${X11_XTest_LIB} ${X11_Xrandr_LIB})
endif()
if(WIN32)
    target_link_libraries(MyFolderDesktopTools PUBLIC User32 Gdi32 Dwmapi Advapi32 Wtsapi32)
    qt_add_executable(MyFolderUIAProbe apps/uia-probe/main.cpp)
    target_link_libraries(MyFolderUIAProbe PRIVATE Qt6::Core Ole32 OleAut32 Uuid User32 Wtsapi32)
endif()

add_library(MyFolderAgentCore STATIC
    agentruntime.h
    agentruntime.cpp
    libs/execution/taskprocess.h libs/execution/taskprocess.cpp
)
target_link_libraries(MyFolderAgentCore PUBLIC Qt6::Core Qt6::Concurrent Qt6::Network Qt6::Qml MyFolderDesktopTools)
add_library(MyFolderPerception STATIC
    libs/perception/deviceinventory.h
    libs/perception/deviceinventory.cpp
    libs/perception/scopedscanner.h libs/perception/scopedscanner.cpp
    libs/perception/softwarecatalog.h libs/perception/softwarecatalog.cpp
    libs/perception/softwarediscovery.h libs/perception/softwarediscovery.cpp
    libs/perception/resourcemonitor.h libs/perception/resourcemonitor.cpp
    libs/perception/perceptionmaintenance.h libs/perception/perceptionmaintenance.cpp
    libs/perception/reportaggregator.h libs/perception/reportaggregator.cpp
    libs/perception/reportpublisher.h libs/perception/reportpublisher.cpp
)
target_link_libraries(MyFolderPerception PUBLIC Qt6::Core Qt6::Concurrent Qt6::Sql Qt6::Network)
add_library(MyFolderAi STATIC libs/ai/aiworkerbridge.h libs/ai/aiworkerbridge.cpp
    libs/ai/localexecutiongateway.h libs/ai/localexecutiongateway.cpp
    libs/ai/capabilitystore.h libs/ai/capabilitystore.cpp
    libs/ai/aiservice.h libs/ai/aiservice.cpp libs/secure-ipc/securecredentialstore.cpp)
target_link_libraries(MyFolderAi PUBLIC Qt6::Core Qt6::Concurrent MyFolderAgentCore MyFolderPerception)
if(WIN32)
    target_link_libraries(MyFolderAi PUBLIC Advapi32 Crypt32 Version)
endif()
if(WIN32)
    target_link_libraries(MyFolderPerception PUBLIC Iphlpapi Ws2_32)
endif()
if(WIN32)
    target_link_libraries(MyFolderAgentCore PUBLIC Wintrust)
endif()

qt_add_executable(MyFolderDesktopAgent
    apps/desktop-agent/main.cpp
    apps/desktop-agent/desktopagenthost.h
    apps/desktop-agent/desktopagenthost.cpp
    libs/secure-ipc/agentipcserver.h
    libs/secure-ipc/agentipcserver.cpp
    libs/secure-ipc/localagentpaths.h
    libs/secure-ipc/localagentpaths.cpp
)
target_link_libraries(MyFolderDesktopAgent PRIVATE Qt6::Core Qt6::Network MyFolderDesktopTools)
target_compile_definitions(MyFolderDesktopAgent PRIVATE MYFOLDER_VERSION="${PROJECT_VERSION}")
if(WIN32)
    target_link_libraries(MyFolderDesktopAgent PRIVATE Advapi32 Shell32)
    set_target_properties(MyFolderDesktopAgent PROPERTIES WIN32_EXECUTABLE TRUE)
    add_dependencies(MyFolderDesktopAgent MyFolderUIAProbe)
endif()

qt_add_executable(MyFolderAgentService
    apps/agent-service/main.cpp
    apps/agent-service/agentservicehost.h
    apps/agent-service/agentservicehost.cpp
    apps/agent-service/desktopagentsupervisor.h
    apps/agent-service/desktopagentsupervisor.cpp
    apps/agent-service/agentserverconnection.h
    apps/agent-service/agentserverconnection.cpp
    libs/secure-ipc/agentipcserver.h
    libs/secure-ipc/agentipcserver.cpp
    libs/secure-ipc/localagentpaths.h
    libs/secure-ipc/localagentpaths.cpp
    libs/secure-ipc/securecredentialstore.h
    libs/secure-ipc/securecredentialstore.cpp
    libs/secure-ipc/machinecredentialpackage.h
    libs/secure-ipc/machinecredentialpackage.cpp
)
target_link_libraries(MyFolderAgentService PRIVATE MyFolderAgentCore MyFolderPerception MyFolderAi Qt6::Core Qt6::Network Qt6::Qml Qt6::WebSockets)
add_dependencies(MyFolderAgentService MyFolderDesktopAgent)
target_compile_definitions(MyFolderAgentService PRIVATE MYFOLDER_VERSION="${PROJECT_VERSION}")
if(WIN32)
    target_sources(MyFolderAgentService PRIVATE
        apps/agent-service/windowsservice.h
        apps/agent-service/windowsservice.cpp
        apps/agent-service/windowssessionlifetime.h
        apps/agent-service/windowssessionlifetime.cpp
    )
    target_link_libraries(MyFolderAgentService PRIVATE Advapi32 Crypt32)
    set_target_properties(MyFolderAgentService PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

if(WIN32)
    target_sources(appMyFolder PRIVATE app.rc)
endif()

# Singletons must be declared before the module.
set_source_files_properties(GlobalStatus.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set_source_files_properties(Config.qml       PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set_source_files_properties(Theme.qml        PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(appMyFolder
    URI MyTest
    VERSION 1.0
    QML_FILES
        Main.qml
        MainWindow.qml
        DevicesPage.qml
        TransfersPage.qml
        HistoryPage.qml
        SettingsPage.qml
        PerceptionPage.qml
        DeviceInventoryPanel.qml
        SoftwareDiscoveryPanel.qml
        ResourceMonitorPanel.qml
        PerceptionReportPanel.qml
        AiExplorationPanel.qml
        GroupsPage.qml
        GroupFilesPage.qml
        CloudFilesPage.qml
        FilePreviewDialog.qml
        ServerFilesPage.qml
        SendToDialog.qml
        ServerUploadDialog.qml
        GroupTransferDialog.qml
        IncomingTransferToast.qml
        TransferCompletionToast.qml
        DeviceCard.qml
        DeviceDetailsDialog.qml
        TransferRow.qml
        RouteLadder.qml
        RailItem.qml
        UiButton.qml
        UiCheckBox.qml
        UiComboBox.qml
        UiPromptDialog.qml
        UiInput.qml
        UiChip.qml
        UiLed.qml
        UiProgress.qml
        UiNotice.qml
        QML_FILES GlobalStatus.qml
        QML_FILES Config.qml
        QML_FILES Theme.qml
    SOURCES
        folderwatcher.h folderwatcher.cpp
        httphandler.h httphandler.cpp
        websocketclient.h websocketclient.cpp
        transfermanager.h transfermanager.cpp
        devicemanager.h devicemanager.cpp
        forwardmanager.h forwardmanager.cpp
        relaydownloadmanager.h relaydownloadmanager.cpp
        lantransfermanager.h lantransfermanager.cpp
        p2ptransfermanager.h p2ptransfermanager.cpp
        deviceidentifier.h deviceidentifier.cpp
        shellintegration.h shellintegration.cpp
        updatemanager.h updatemanager.cpp
        authoritymanager.h authoritymanager.cpp
        agentserviceclient.h agentserviceclient.cpp
        libs/secure-ipc/localagentpaths.h libs/secure-ipc/localagentpaths.cpp
        serverconfig.h
    RESOURCES
        Icons/app.ico
        Icons/app.png
)

set_target_properties(appMyFolder PROPERTIES
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

target_link_libraries(appMyFolder
    PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Core Qt6::Concurrent Qt6::Network
    PRIVATE Qt6::WebSockets Qt6::Widgets
    PRIVATE LibDataChannel::LibDataChannel
)

if(WIN32)
    target_link_libraries(appMyFolder PRIVATE Crypt32 Shell32)
    # Static MinGW OpenSSL references the Windows certificate store.  Keep
    # Crypt32 after libcrypto as well as a direct app dependency; otherwise
    # GNU ld's left-to-right archive resolution leaves Cert* symbols unresolved.
    if(TARGET OpenSSL::Crypto)
        set_property(TARGET OpenSSL::Crypto APPEND PROPERTY INTERFACE_LINK_LIBRARIES Crypt32)
    endif()

    add_library(MyFolderShellExtension SHARED
        shell_extension.cpp
        shell_extension.def
    )
    target_link_libraries(MyFolderShellExtension PRIVATE Ole32 Shell32 Shlwapi Advapi32)
    if(MINGW)
        target_link_options(MyFolderShellExtension PRIVATE -static-libgcc -static-libstdc++)
    endif()
    set_target_properties(MyFolderShellExtension PROPERTIES
        PREFIX ""
        OUTPUT_NAME "MyFolderShellExtension"
    )
endif()

include(GNUInstallDirs)
if(MYFOLDER_PDFIUM_BINARY)
    install(FILES "${MYFOLDER_PDFIUM_BINARY}" DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(FILES "${MYFOLDER_PDFIUM_LICENSE}" DESTINATION "${CMAKE_INSTALL_BINDIR}" RENAME PDFium-LICENSE)
    install(DIRECTORY "${MYFOLDER_PDFIUM_NOTICES}/" DESTINATION "${CMAKE_INSTALL_BINDIR}/PDFium-Licenses")
endif()
install(TARGETS appMyFolder MyFolderAgentService MyFolderDesktopAgent
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
if(WIN32)
    install(TARGETS MyFolderUIAProbe RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

include(CTest)
if(BUILD_TESTING)
    option(MYFOLDER_ENABLE_P2P_NETWORK_TESTS
        "Run local ICE/DataChannel tests (requires UDP loopback allowed by firewall)" OFF)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    qt_add_executable(deviceinventory_test tests/deviceinventory_test.cpp)
    target_link_libraries(deviceinventory_test PRIVATE MyFolderPerception Qt6::Test)
    add_test(NAME deviceinventory_test COMMAND deviceinventory_test)
    qt_add_executable(softwarediscovery_test tests/softwarediscovery_test.cpp)
    target_link_libraries(softwarediscovery_test PRIVATE MyFolderPerception Qt6::Test)
    add_test(NAME softwarediscovery_test COMMAND softwarediscovery_test)
    qt_add_executable(resourcemonitor_test tests/resourcemonitor_test.cpp)
    target_link_libraries(resourcemonitor_test PRIVATE MyFolderPerception Qt6::Test)
    add_test(NAME resourcemonitor_test COMMAND resourcemonitor_test)
    qt_add_executable(perceptionmaintenance_test tests/perceptionmaintenance_test.cpp)
    target_link_libraries(perceptionmaintenance_test PRIVATE MyFolderPerception Qt6::Test)
    add_test(NAME perceptionmaintenance_test COMMAND perceptionmaintenance_test)
    qt_add_executable(processfixture tests/processfixture.cpp)
    target_link_libraries(processfixture PRIVATE Qt6::Core)
    qt_add_executable(taskprocess_test tests/taskprocess_test.cpp)
    target_link_libraries(taskprocess_test PRIVATE MyFolderAgentCore Qt6::Test)
    target_compile_definitions(taskprocess_test PRIVATE PROCESS_FIXTURE="$<TARGET_FILE:processfixture>")
    add_dependencies(taskprocess_test processfixture)
    add_test(NAME taskprocess_test COMMAND taskprocess_test)
    qt_add_executable(reportpublisher_test tests/reportpublisher_test.cpp)
    target_link_libraries(reportpublisher_test PRIVATE MyFolderPerception Qt6::Test)
    add_test(NAME reportpublisher_test COMMAND reportpublisher_test)
    set(MYFOLDER_TEST_PYTHON "${CMAKE_CURRENT_SOURCE_DIR}/../../.runtime/ai-worker-dev/Scripts/python.exe" CACHE FILEPATH "Isolated Python with AI worker dependencies for bridge tests")
    qt_add_executable(aiworkerbridge_test tests/aiworkerbridge_test.cpp)
    target_link_libraries(aiworkerbridge_test PRIVATE MyFolderAi Qt6::Test Qt6::Network)
    target_compile_definitions(aiworkerbridge_test PRIVATE AI_TEST_PYTHON="${MYFOLDER_TEST_PYTHON}" AI_WORKER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/../ai-worker/worker.py")
    add_test(NAME aiworkerbridge_test COMMAND aiworkerbridge_test)
    qt_add_executable(localexecutiongateway_test tests/localexecutiongateway_test.cpp)
    target_link_libraries(localexecutiongateway_test PRIVATE MyFolderAi Qt6::Test)
    add_test(NAME localexecutiongateway_test COMMAND localexecutiongateway_test)
    qt_add_executable(capabilitystore_test tests/capabilitystore_test.cpp)
    target_link_libraries(capabilitystore_test PRIVATE MyFolderAi Qt6::Test)
    add_test(NAME capabilitystore_test COMMAND capabilitystore_test)
    qt_add_executable(aiservice_test tests/aiservice_test.cpp)
    target_link_libraries(aiservice_test PRIVATE MyFolderAi Qt6::Test Qt6::Network)
    target_compile_definitions(aiservice_test PRIVATE AI_TEST_PYTHON="${MYFOLDER_TEST_PYTHON}")
    add_test(NAME aiservice_test COMMAND aiservice_test)
    qt_add_executable(inventorypanel_test tests/inventorypanel_test.cpp)
    set_target_properties(inventorypanel_test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(inventorypanel_test PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Test)
    target_compile_definitions(inventorypanel_test PRIVATE INVENTORY_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME inventorypanel_test COMMAND inventorypanel_test -platform offscreen)
    qt_add_executable(lantransfermanager_test
        tests/lantransfermanager_test.cpp
        lantransfermanager.h lantransfermanager.cpp
        serverconfig.h
    )
    target_link_libraries(lantransfermanager_test
        PRIVATE Qt6::Core Qt6::Concurrent Qt6::Network Qt6::Test Qt6::Qml
    )
    add_test(NAME lantransfermanager_test COMMAND lantransfermanager_test)
    qt_add_executable(relaydownloadmanager_test
        tests/relaydownloadmanager_test.cpp
        relaydownloadmanager.h relaydownloadmanager.cpp
        serverconfig.h
    )
    target_link_libraries(relaydownloadmanager_test
        PRIVATE Qt6::Core Qt6::Network Qt6::Test Qt6::Qml
    )
    add_test(NAME relaydownloadmanager_test COMMAND relaydownloadmanager_test)
    qt_add_executable(forwardmanager_test
        tests/forwardmanager_test.cpp
        forwardmanager.h forwardmanager.cpp
        serverconfig.h
    )
    target_link_libraries(forwardmanager_test
        PRIVATE Qt6::Core Qt6::Network Qt6::Test Qt6::Qml
    )
    add_test(NAME forwardmanager_test COMMAND forwardmanager_test)
    qt_add_executable(httphandler_test
        tests/httphandler_test.cpp
        httphandler.h httphandler.cpp
        serverconfig.h
    )
    target_link_libraries(httphandler_test
        PRIVATE Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Test
    )
    if(WIN32)
        target_link_libraries(httphandler_test PRIVATE Crypt32)
    endif()
    add_test(NAME httphandler_test COMMAND httphandler_test)
    target_link_libraries(httphandler_test PRIVATE MyFolderFilePreview)
    qt_add_executable(p2ptransfermanager_test
        tests/p2ptransfermanager_test.cpp
        p2ptransfermanager.h p2ptransfermanager.cpp
        serverconfig.h
    )
    target_link_libraries(p2ptransfermanager_test
        PRIVATE Qt6::Core Qt6::Concurrent Qt6::Network Qt6::Test Qt6::Qml
        PRIVATE LibDataChannel::LibDataChannel
    )
    if(MYFOLDER_ENABLE_P2P_NETWORK_TESTS)
    add_test(NAME p2ptransfermanager_test COMMAND p2ptransfermanager_test)
    set_tests_properties(p2ptransfermanager_test PROPERTIES TIMEOUT 45 LABELS "network;p2p")
    endif()

    qt_add_executable(shellintegration_test
        tests/shellintegration_test.cpp
        shellintegration.h shellintegration.cpp
    )
    target_link_libraries(shellintegration_test PRIVATE Qt6::Core Qt6::Gui Qt6::Test)
    add_test(NAME shellintegration_test COMMAND shellintegration_test)
    set_tests_properties(shellintegration_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    qt_add_executable(transfermanager_test
        tests/transfermanager_test.cpp
        transfermanager.h transfermanager.cpp
        serverconfig.h
    )
    target_link_libraries(transfermanager_test
        PRIVATE Qt6::Core Qt6::Network Qt6::Test Qt6::Qml
    )
    add_test(NAME transfermanager_test COMMAND transfermanager_test)

    qt_add_executable(devicemanager_test
        tests/devicemanager_test.cpp
        devicemanager.h devicemanager.cpp
        deviceidentifier.h deviceidentifier.cpp
        serverconfig.h
    )
    target_link_libraries(devicemanager_test
        PRIVATE Qt6::Core Qt6::Network Qt6::Test Qt6::Qml
    )
    add_test(NAME devicemanager_test COMMAND devicemanager_test)

    qt_add_executable(updatemanager_test
        tests/updatemanager_test.cpp
        updatemanager.h updatemanager.cpp
        serverconfig.h
    )
    target_link_libraries(updatemanager_test
        PRIVATE Qt6::Core Qt6::Concurrent Qt6::Gui Qt6::Network Qt6::Qml Qt6::Test
    )
    add_test(NAME updatemanager_test COMMAND updatemanager_test)

    qt_add_executable(agentruntime_test
        tests/agentruntime_test.cpp
    )
    target_link_libraries(agentruntime_test
        PRIVATE MyFolderAgentCore Qt6::Core Qt6::Network Qt6::Qml Qt6::Test
    )
    add_test(NAME agentruntime_test COMMAND agentruntime_test)

    qt_add_executable(authoritymanager_test
        tests/authoritymanager_test.cpp
        authoritymanager.h authoritymanager.cpp
    )
    target_link_libraries(authoritymanager_test
        PRIVATE Qt6::Core Qt6::Qml Qt6::Test
    )
    add_test(NAME authoritymanager_test COMMAND authoritymanager_test)

    qt_add_executable(agentipcserver_test
        tests/agentipcserver_test.cpp
        libs/secure-ipc/agentipcserver.h
        libs/secure-ipc/agentipcserver.cpp
    )
    target_link_libraries(agentipcserver_test
        PRIVATE Qt6::Core Qt6::Network Qt6::WebSockets Qt6::Test)
    add_dependencies(agentipcserver_test MyFolderAgentService)
    add_test(NAME agentipcserver_test COMMAND agentipcserver_test)

    qt_add_executable(desktopagenthost_test
        tests/desktopagenthost_test.cpp
        apps/desktop-agent/desktopagenthost.h
        apps/desktop-agent/desktopagenthost.cpp
        libs/secure-ipc/agentipcserver.h
        libs/secure-ipc/agentipcserver.cpp
    )
    target_link_libraries(desktopagenthost_test PRIVATE Qt6::Core Qt6::Network Qt6::Test MyFolderDesktopTools)
    if(WIN32)
        target_link_libraries(desktopagenthost_test PRIVATE Advapi32 Shell32)
    endif()
    add_test(NAME desktopagenthost_test COMMAND desktopagenthost_test)

    qt_add_executable(desktopwindowadapter_test tests/desktopwindowadapter_test.cpp)
    target_link_libraries(desktopwindowadapter_test PRIVATE MyFolderDesktopTools Qt6::Test)
    if(WIN32)
        add_dependencies(desktopwindowadapter_test MyFolderUIAProbe)
    endif()
    add_test(NAME desktopwindowadapter_test COMMAND desktopwindowadapter_test)

    qt_add_executable(securecredentialstore_test
        tests/securecredentialstore_test.cpp
        libs/secure-ipc/securecredentialstore.h
        libs/secure-ipc/securecredentialstore.cpp
    )
    target_link_libraries(securecredentialstore_test PRIVATE Qt6::Core Qt6::Test)
    if(WIN32)
        target_link_libraries(securecredentialstore_test PRIVATE Crypt32)
    endif()
    add_test(NAME securecredentialstore_test COMMAND securecredentialstore_test)

    qt_add_executable(machinecredentialpackage_test
        tests/machinecredentialpackage_test.cpp
        libs/secure-ipc/machinecredentialpackage.h
        libs/secure-ipc/machinecredentialpackage.cpp
    )
    target_link_libraries(machinecredentialpackage_test PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME machinecredentialpackage_test COMMAND machinecredentialpackage_test)

    qt_add_executable(agentserverconnection_test
        tests/agentserverconnection_test.cpp
        apps/agent-service/agentserverconnection.h
        apps/agent-service/agentserverconnection.cpp
        libs/secure-ipc/securecredentialstore.h libs/secure-ipc/securecredentialstore.cpp
        libs/secure-ipc/machinecredentialpackage.h libs/secure-ipc/machinecredentialpackage.cpp
    )
    target_link_libraries(agentserverconnection_test PRIVATE Qt6::Core Qt6::Network Qt6::WebSockets Qt6::Test)
    if(WIN32)
        target_link_libraries(agentserverconnection_test PRIVATE Crypt32)
    endif()
    add_test(NAME agentserverconnection_test COMMAND agentserverconnection_test)

    if(WIN32)
        qt_add_executable(windowssessionlifetime_test
            tests/windowssessionlifetime_test.cpp
            apps/agent-service/windowssessionlifetime.h
            apps/agent-service/windowssessionlifetime.cpp
        )
        target_link_libraries(windowssessionlifetime_test PRIVATE Qt6::Core Qt6::Test)
        add_test(NAME windowssessionlifetime_test COMMAND windowssessionlifetime_test)
        set_tests_properties(windowssessionlifetime_test PROPERTIES TIMEOUT 60)
        qt_add_executable(windowsservice_test
            tests/windowsservice_test.cpp
            apps/agent-service/windowsservice.h
            apps/agent-service/windowsservice.cpp
            apps/agent-service/agentservicehost.h
            apps/agent-service/agentservicehost.cpp
            apps/agent-service/desktopagentsupervisor.h
            apps/agent-service/desktopagentsupervisor.cpp
            apps/agent-service/agentserverconnection.h
            apps/agent-service/agentserverconnection.cpp
            libs/secure-ipc/agentipcserver.h
            libs/secure-ipc/agentipcserver.cpp
            libs/secure-ipc/localagentpaths.h
            libs/secure-ipc/localagentpaths.cpp
            libs/secure-ipc/securecredentialstore.h
            libs/secure-ipc/securecredentialstore.cpp
            libs/secure-ipc/machinecredentialpackage.h
            libs/secure-ipc/machinecredentialpackage.cpp
        )
        target_link_libraries(windowsservice_test PRIVATE
            MyFolderAgentCore MyFolderPerception MyFolderAi Qt6::Core Qt6::Network Qt6::Qml Qt6::WebSockets Qt6::Test
            Advapi32 Crypt32)
        add_test(NAME windowsservice_test COMMAND windowsservice_test)
    endif()
endif()
