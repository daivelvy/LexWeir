#include "studio_tray_controller.hpp"

#include "studio_controller.hpp"
#include "studio_types.hpp"
#include "traffic_viewmodel.hpp"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QPainter>
#include <QPixmap>

namespace lexweir::studio {

StudioTrayController::StudioTrayController(StudioController* controller,
                                           TrafficViewModel* trafficVm,
                                           QObject* parent)
    : QObject(parent), controller_(controller), trafficVm_(trafficVm) {
  buildMenuActions();

  if (controller_ != nullptr) {
    connect(controller_, &StudioController::stateChanged, this, &StudioTrayController::syncTrayVisuals);
  }
  if (trafficVm_ != nullptr) {
    connect(trafficVm_, &TrafficViewModel::stateChanged, this, &StudioTrayController::syncTrayVisuals);
  }
  syncTrayVisuals();
}

StudioTrayController::~StudioTrayController() {
  if (trayIcon_) {
    trayIcon_->hide();
  }
}

void StudioTrayController::buildMenuActions() {
  // QMenu requires a QApplication instance (always present in lexweir-studio and QTEST_MAIN).
  if (qobject_cast<QApplication*>(QCoreApplication::instance()) == nullptr) {
    return;
  }

  menu_ = std::make_unique<QMenu>();
  statusAction_ = menu_->addAction(QStringLiteral("LexWeir · 初始化中"));
  statusAction_->setEnabled(false);

  metricsAction_ = menu_->addAction(QStringLiteral("p99 0.14ms · 0-heap"));
  metricsAction_->setEnabled(false);

  latestBlockAction_ = menu_->addAction(QStringLiteral("最近拦截：暂无"));
  connect(latestBlockAction_, &QAction::triggered, this, &StudioTrayController::openLatestBlockedTrace);

  menu_->addSeparator();

  killSwitchAction_ = menu_->addAction(QStringLiteral("⏻ Kill Switch"));
  connect(killSwitchAction_, &QAction::triggered, this, &StudioTrayController::triggerKillSwitch);

  auditOnlyAction_ = menu_->addAction(QStringLiteral("Audit-Only 15m"));
  connect(auditOnlyAction_, &QAction::triggered, this, &StudioTrayController::triggerAuditOnlyToggle);

  menu_->addSeparator();

  openWindowAction_ = menu_->addAction(QStringLiteral("打开 LexWeir Studio"));
  connect(openWindowAction_, &QAction::triggered, this, &StudioTrayController::openStudioWindow);

  quitAction_ = menu_->addAction(QStringLiteral("退出 LexWeir Studio"));
  connect(quitAction_, &QAction::triggered, qApp, &QCoreApplication::quit);
}

void StudioTrayController::attachNativeTray(QWindow* mainWindow) {
  mainWindow_ = mainWindow;
  if (qobject_cast<QApplication*>(QCoreApplication::instance()) == nullptr) {
    return;
  }
  if (!QSystemTrayIcon::isSystemTrayAvailable()) {
    emit pulseChanged();
    return;
  }
  if (!menu_) {
    buildMenuActions();
  }
  if (!trayIcon_) {
    trayIcon_ = std::make_unique<QSystemTrayIcon>(this);
    trayIcon_->setContextMenu(menu_.get());
    connect(trayIcon_.get(),
            &QSystemTrayIcon::activated,
            this,
            [this](QSystemTrayIcon::ActivationReason reason) {
              if (reason == QSystemTrayIcon::Trigger ||
                  reason == QSystemTrayIcon::DoubleClick) {
                openStudioWindow();
              }
            });
  }
  syncTrayVisuals();
  trayIcon_->show();
  emit pulseChanged();
}

bool StudioTrayController::nativeTrayAvailable() const noexcept {
  return qobject_cast<QApplication*>(QCoreApplication::instance()) != nullptr &&
         QSystemTrayIcon::isSystemTrayAvailable();
}

bool StudioTrayController::nativeTrayActive() const noexcept {
  return trayIcon_ != nullptr && trayIcon_->isVisible();
}

QString StudioTrayController::pulseState() const {
  if (controller_ == nullptr || !controller_->connected()) {
    return QStringLiteral("disconnected");
  }
  if (controller_->killSwitchActive()) {
    return QStringLiteral("killed");
  }
  if (controller_->auditOnly()) {
    return QStringLiteral("audit_only");
  }
  return QStringLiteral("running");
}

QString StudioTrayController::activeTrustTier() const {
  if (trafficVm_ != nullptr) {
    return trafficVm_->activeTrustTier();
  }
  return QStringLiteral("enterprise_zdr");
}

QString StudioTrayController::activeTierCode() const {
  return trustTierCode(activeTrustTier());
}

QString StudioTrayController::activeTierName() const {
  return trustTierDisplayName(activeTrustTier());
}

QString StudioTrayController::pulseColorHex() const {
  const QString st = pulseState();
  if (st == QLatin1String("killed")) {
    return QStringLiteral("#f87171");
  }
  if (st == QLatin1String("disconnected") || st == QLatin1String("audit_only")) {
    return QStringLiteral("#fbbf24");
  }
  const QString tier = activeTrustTier();
  if (tier == QLatin1String("local_private")) {
    return QStringLiteral("#34d399");
  }
  if (tier == QLatin1String("enterprise_zdr")) {
    return QStringLiteral("#60a5fa");
  }
  if (tier == QLatin1String("personal_paid")) {
    return QStringLiteral("#fbbf24");
  }
  return QStringLiteral("#c084fc");
}

QString StudioTrayController::pulseBadgeText() const {
  const QString st = pulseState();
  if (st == QLatin1String("killed")) {
    return QStringLiteral("已断流 503");
  }
  if (st == QLatin1String("disconnected")) {
    return QStringLiteral("离线快照");
  }
  if (st == QLatin1String("audit_only")) {
    return QStringLiteral("Audit-Only");
  }
  return QStringLiteral("%1 脉搏").arg(trustTierShortCode(activeTrustTier()));
}

QString StudioTrayController::latestBlockSummary() const {
  return (trafficVm_ != nullptr) ? trafficVm_->latestBlockedSummary()
                                 : QStringLiteral("暂无拦截记录");
}

QString StudioTrayController::latestBlockTime() const {
  return (trafficVm_ != nullptr) ? trafficVm_->latestBlockedTime()
                                 : QStringLiteral("无");
}

bool StudioTrayController::killSwitchEnabled() const noexcept {
  return controller_ != nullptr && controller_->connected();
}

bool StudioTrayController::auditOnlyLocked() const noexcept {
  return controller_ != nullptr && controller_->auditOnlyLocked();
}

bool StudioTrayController::auditOnlyActionEnabled() const noexcept {
  return controller_ != nullptr && controller_->connected() &&
         !controller_->auditOnlyLocked();
}

QString StudioTrayController::auditOnlyActionLabel() const {
  if (auditOnlyLocked()) {
    return QStringLiteral("🔒 Audit-Only (企业锁定)");
  }
  if (controller_ != nullptr && controller_->auditOnly()) {
    return QStringLiteral("关闭 Audit-Only");
  }
  return QStringLiteral("Audit-Only 15m");
}

QString StudioTrayController::auditOnlyDisabledReason() const {
  if (controller_ == nullptr || !controller_->connected()) {
    return QStringLiteral("ControlPlane 已断连，离线快照不可修改策略");
  }
  if (auditOnlyLocked()) {
    return QStringLiteral("Enterprise · Managed 已锁定 audit_only=false，禁止越权操作");
  }
  return {};
}

QString StudioTrayController::p99LatencyText() const {
  return (trafficVm_ != nullptr) ? trafficVm_->p99LatencyText()
                                 : QStringLiteral("0.14ms");
}

QVariantList StudioTrayController::throughputSparkline() const {
  return (trafficVm_ != nullptr) ? trafficVm_->throughputSparkline() : QVariantList{};
}

void StudioTrayController::openStudioWindow() {
  if (mainWindow_ != nullptr) {
    mainWindow_->show();
    mainWindow_->raise();
    mainWindow_->requestActivate();
  }
}

void StudioTrayController::openLatestBlockedTrace() {
  openStudioWindow();
  if (controller_ != nullptr) {
    controller_->setActivePage(QStringLiteral("traffic"));
  }
  if (trafficVm_ != nullptr) {
    const quint64 seq = trafficVm_->latestBlockedSeq();
    if (seq > 0) {
      trafficVm_->selectTraceBySeq(seq);
    }
  }
}

bool StudioTrayController::triggerKillSwitch() {
  if (!killSwitchEnabled()) {
    return false;
  }
  return controller_->toggleKillSwitch();
}

bool StudioTrayController::triggerAuditOnlyToggle() {
  if (!auditOnlyActionEnabled()) {
    if (controller_ != nullptr && auditOnlyLocked()) {
      controller_->showToast(auditOnlyDisabledReason());
    }
    return false;
  }
  const bool nextEnable = !controller_->auditOnly();
  return controller_->setAuditOnlyMode(nextEnable, 15);
}

QIcon StudioTrayController::renderPulseIcon(const QString& colorHex,
                                            bool showAlertRing) {
  QPixmap pm(32, 32);
  pm.fill(Qt::transparent);

  QPainter painter(&pm);
  painter.setRenderHint(QPainter::Antialiasing, true);

  const QColor core(colorHex);
  QColor halo = core;
  halo.setAlpha(68);

  painter.setPen(Qt::NoPen);
  painter.setBrush(halo);
  painter.drawEllipse(QRectF(2, 2, 28, 28));

  painter.setBrush(core);
  painter.drawEllipse(QRectF(8, 8, 16, 16));

  if (showAlertRing) {
    QPen ringPen(QColor(QStringLiteral("#ffffff")), 2.0);
    painter.setPen(ringPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(QRectF(5, 5, 22, 22));
  }

  return QIcon(pm);
}

void StudioTrayController::syncTrayVisuals() {
  const QString st = pulseState();
  const QString tierLabel = QStringLiteral("%1 · %2").arg(activeTierCode(), activeTierName());

  if (statusAction_ != nullptr) {
    if (st == QLatin1String("killed")) {
      statusAction_->setText(QStringLiteral("⏻ LexWeir · 已断流 (503 Fail-Closed)"));
    } else if (st == QLatin1String("disconnected")) {
      statusAction_->setText(QStringLiteral("⚠️ LexWeir · Disconnected (离线快照)"));
    } else if (st == QLatin1String("audit_only")) {
      statusAction_->setText(QStringLiteral("⚠️ LexWeir · Audit-Only (%1)").arg(tierLabel));
    } else {
      statusAction_->setText(QStringLiteral("● LexWeir · Running (%1)").arg(tierLabel));
    }
  }

  if (metricsAction_ != nullptr) {
    const QString fifo =
        (trafficVm_ != nullptr) ? trafficVm_->fifoUsageText() : QStringLiteral("FIFO 0/2000");
    metricsAction_->setText(
        QStringLiteral("⚡ p99 %1 · 0-heap · %2").arg(p99LatencyText(), fifo));
  }

  if (latestBlockAction_ != nullptr) {
    const quint64 seq = (trafficVm_ != nullptr) ? trafficVm_->latestBlockedSeq() : 0;
    latestBlockAction_->setText(
        QStringLiteral("🛡️ 最近拦截 (%1): %2").arg(latestBlockTime(), latestBlockSummary()));
    latestBlockAction_->setEnabled(seq > 0);
  }

  if (killSwitchAction_ != nullptr) {
    const bool killed = controller_ != nullptr && controller_->killSwitchActive();
    killSwitchAction_->setText(
        killed ? QStringLiteral("✓ 恢复网关流量 (解除 503)")
               : QStringLiteral("⏻ 激活 Kill Switch (1秒断流)"));
    killSwitchAction_->setEnabled(killSwitchEnabled());
  }

  if (auditOnlyAction_ != nullptr) {
    auditOnlyAction_->setText(auditOnlyActionLabel());
    auditOnlyAction_->setEnabled(auditOnlyActionEnabled());
  }

  if (trayIcon_) {
    const bool alertRing = (st == QLatin1String("killed") || st == QLatin1String("audit_only"));
    trayIcon_->setIcon(renderPulseIcon(pulseColorHex(), alertRing));
    trayIcon_->setToolTip(
        QStringLiteral("LexWeir Studio — %1 | 最近拦截：%2")
            .arg(pulseBadgeText(), latestBlockSummary()));
  }

  emit pulseChanged();
}

}  // namespace lexweir::studio
