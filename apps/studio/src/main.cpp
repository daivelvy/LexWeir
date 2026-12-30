#include "mock_control_plane_client.hpp"
#include "studio_controller.hpp"
#include "uds_control_plane_client.hpp"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QUrl>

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
  parser.addOption(sockOpt);
  parser.addOption(modeOpt);
  parser.process(app);

  const QString sockPath =
      parser.isSet(sockOpt)
          ? parser.value(sockOpt)
          : lexweir::studio::LocalUdsControlPlaneClient::resolveDefaultSocketPath();
  const bool useMockPersonal =
      parser.isSet(mockOpt) || !QFileInfo::exists(sockPath);

  std::unique_ptr<lexweir::studio::ControlPlaneClient> personalClient;
  if (useMockPersonal) {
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

  if (parser.value(modeOpt).trimmed().toLower() == QLatin1String("enterprise")) {
    controller.switchMode(QStringLiteral("enterprise"));
  }

  QQmlApplicationEngine engine;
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

  return app.exec();
}
