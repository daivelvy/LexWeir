#include "mock_control_plane_client.hpp"
#include "studio_controller.hpp"
#include "studio_launch.hpp"
#include "uds_control_plane_client.hpp"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QGuiApplication>
#include <QList>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QTimer>
#include <QUrl>

#include <cstdio>
#include <memory>

Q_IMPORT_QML_PLUGIN(LexWeir_StudioPlugin)

int main(int argc, char* argv[]) {
  QQuickStyle::setStyle(QStringLiteral("Basic"));

  QGuiApplication app(argc, argv);
  QGuiApplication::setApplicationName(QStringLiteral("LexWeir Studio"));
  QGuiApplication::setApplicationVersion(QStringLiteral("0.1.0"));
  QGuiApplication::setOrganizationName(QStringLiteral("LexWeir"));

  QCommandLineParser parser;
  parser.setApplicationDescription(
      QStringLiteral("LexWeir Studio — Cross-Platform Qt 6 QML Control Plane UI"));
  parser.addHelpOption();
  parser.addVersionOption();

  QCommandLineOption mockOpt(
      QStringLiteral("mock"),
      QStringLiteral("Force MockControlPlaneClient for Personal · Local mode (offline demo/QA)."));
  QCommandLineOption requireLiveUdsOpt(
      QStringLiteral("require-live-uds"),
      QStringLiteral(
          "Require a live lexweird Unix Domain Socket for Personal · Local mode; "
          "fail closed with exit code 2 instead of falling back to MockControlPlaneClient."));
  QCommandLineOption exitAfterLoadOpt(
      QStringLiteral("exit-after-load"),
      QStringLiteral(
          "Load initial ControlPlane snapshot and Main.qml, verify startup invariants, "
          "then exit cleanly (for headless CI/smoke verification)."));
  QCommandLineOption sockOpt(
      QStringLiteral("socket"),
      QStringLiteral("Path to lexweird Unix Domain Socket (default ~/.lexweir/ctl.sock)."),
      QStringLiteral("path"));
  QCommandLineOption modeOpt(
      QStringLiteral("mode"),
      QStringLiteral("Initial mode: personal | enterprise."),
      QStringLiteral("mode"),
      QStringLiteral("personal"));
  parser.addOption(mockOpt);
  parser.addOption(requireLiveUdsOpt);
  parser.addOption(exitAfterLoadOpt);
  parser.addOption(sockOpt);
  parser.addOption(modeOpt);
  parser.process(app);

  const bool mockFlag = parser.isSet(mockOpt);
  const bool requireLiveUds = parser.isSet(requireLiveUdsOpt);
  const bool exitAfterLoad = parser.isSet(exitAfterLoadOpt);
  const QString sockPath =
      parser.isSet(sockOpt)
          ? parser.value(sockOpt)
          : lexweir::studio::LocalUdsControlPlaneClient::resolveDefaultSocketPath();

  const lexweir::studio::StudioLaunchDecision launch =
      lexweir::studio::decidePersonalBackendLaunch(
          mockFlag, requireLiveUds, sockPath, QFileInfo::exists(sockPath));
  if (launch.exitCode != 0) {
    std::fprintf(stderr,
                 "[lexweir-studio] Fail-Closed (--require-live-uds): %s\n",
                 qPrintable(launch.errorMessage));
    return launch.exitCode;
  }

  std::unique_ptr<lexweir::studio::ControlPlaneClient> personalClient;
  if (launch.useMockPersonal) {
    personalClient = std::make_unique<lexweir::studio::MockControlPlaneClient>(
        lexweir::studio::StudioMode::kPersonalLocal);
  } else {
    personalClient =
        std::make_unique<lexweir::studio::LocalUdsControlPlaneClient>(sockPath);
  }

  auto enterpriseClient = std::make_unique<lexweir::studio::MockControlPlaneClient>(
      lexweir::studio::StudioMode::kEnterpriseManaged);

  lexweir::studio::StudioController controller(
      std::move(personalClient), std::move(enterpriseClient));

  if (requireLiveUds &&
      (controller.usingMockBackend() || !controller.connected())) {
    const QString err = controller.connectionError().isEmpty()
                            ? QStringLiteral("首次 UDS status_query 握手失败")
                            : controller.connectionError();
    std::fprintf(
        stderr,
        "[lexweir-studio] Fail-Closed (--require-live-uds): 无法连接真实 lexweird (%s): %s\n",
        qPrintable(sockPath),
        qPrintable(err));
    return 2;
  }

  if (parser.value(modeOpt).trimmed().toLower() == QLatin1String("enterprise")) {
    controller.switchMode(QStringLiteral("enterprise"));
  }

  QQmlApplicationEngine engine;
  QList<QQmlError> qmlWarnings;
  QObject::connect(&engine,
                   &QQmlApplicationEngine::warnings,
                   &app,
                   [&](const QList<QQmlError>& warnings) {
                     qmlWarnings.append(warnings);
                   });
  engine.rootContext()->setContextProperty(QStringLiteral("studio"), &controller);

  const QUrl url(QStringLiteral("qrc:/qt/qml/LexWeir/Studio/Main.qml"));
  QObject::connect(
      &engine,
      &QQmlApplicationEngine::objectCreated,
      &app,
      [url](QObject* obj, const QUrl& objUrl) {
        if (!obj && url == objUrl) {
          QCoreApplication::exit(-1);
        }
      },
      Qt::QueuedConnection);
  engine.load(url);

  if (exitAfterLoad) {
    if (engine.rootObjects().isEmpty()) {
      std::fprintf(stderr,
                   "[lexweir-studio] Error: Main.qml failed to instantiate root window.\n");
      return 1;
    }
    if (!qmlWarnings.isEmpty()) {
      std::fprintf(stderr,
                   "[lexweir-studio] Error: QML warnings detected under --exit-after-load: %s\n",
                   qPrintable(qmlWarnings.first().toString()));
      return 1;
    }
    QTimer::singleShot(0, &app, [&]() {
      std::fprintf(stdout,
                   "STUDIO_LIVE_CHECK_OK=1\n"
                   "DATA_SOURCE=%s\n"
                   "ACTIVE_REV=%llu\n"
                   "UPSTREAM_COUNT=%d\n"
                   "AGENT_COUNT=%d\n",
                   qPrintable(controller.dataSourceBadgeText()),
                   static_cast<unsigned long long>(controller.activeRev()),
                   controller.upstreamCount(),
                   static_cast<int>(controller.agents().size()));
      std::fflush(stdout);
      app.exit(0);
    });
  }

  return app.exec();
}
