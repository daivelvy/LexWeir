#pragma once

#include <QAction>
#include <QIcon>
#include <QMenu>
#include <QObject>
#include <QString>
#include <QSystemTrayIcon>
#include <QVariantList>
#include <QWindow>

#include <memory>

namespace lexweir::studio {

class StudioController;
class TrafficViewModel;

// Native system-tray / menu-bar pulse widget (`QSystemTrayIcon` + `QMenu`)
// paired with QML TopBar popover properties so desktop tray & in-app popover
// always reflect the exact same trust-tier pulse, recent block summary,
// 1-second Kill Switch, and Enterprise-locked Audit-Only guardrails.
class StudioTrayController final : public QObject {
  Q_OBJECT

  Q_PROPERTY(bool nativeTrayAvailable READ nativeTrayAvailable NOTIFY pulseChanged)
  Q_PROPERTY(bool nativeTrayActive READ nativeTrayActive NOTIFY pulseChanged)
  Q_PROPERTY(QString pulseState READ pulseState NOTIFY pulseChanged)
  Q_PROPERTY(QString pulseColorHex READ pulseColorHex NOTIFY pulseChanged)
  Q_PROPERTY(QString pulseBadgeText READ pulseBadgeText NOTIFY pulseChanged)
  Q_PROPERTY(QString activeTrustTier READ activeTrustTier NOTIFY pulseChanged)
  Q_PROPERTY(QString activeTierCode READ activeTierCode NOTIFY pulseChanged)
  Q_PROPERTY(QString activeTierName READ activeTierName NOTIFY pulseChanged)
  Q_PROPERTY(QString latestBlockSummary READ latestBlockSummary NOTIFY pulseChanged)
  Q_PROPERTY(QString latestBlockTime READ latestBlockTime NOTIFY pulseChanged)
  Q_PROPERTY(bool killSwitchEnabled READ killSwitchEnabled NOTIFY pulseChanged)
  Q_PROPERTY(bool auditOnlyActionEnabled READ auditOnlyActionEnabled NOTIFY pulseChanged)
  Q_PROPERTY(bool auditOnlyLocked READ auditOnlyLocked NOTIFY pulseChanged)
  Q_PROPERTY(QString auditOnlyActionLabel READ auditOnlyActionLabel NOTIFY pulseChanged)
  Q_PROPERTY(QString auditOnlyDisabledReason READ auditOnlyDisabledReason NOTIFY pulseChanged)
  Q_PROPERTY(QString p99LatencyText READ p99LatencyText NOTIFY pulseChanged)
  Q_PROPERTY(QVariantList throughputSparkline READ throughputSparkline NOTIFY pulseChanged)

 public:
  StudioTrayController(StudioController* controller,
                       TrafficViewModel* trafficVm,
                       QObject* parent = nullptr);
  ~StudioTrayController() override;

  // Attaches a native QSystemTrayIcon when running under QApplication and the
  // desktop session exposes a tray. Safe no-op in headless/offscreen CI.
  void attachNativeTray(QWindow* mainWindow);

  [[nodiscard]] bool nativeTrayAvailable() const noexcept;
  [[nodiscard]] bool nativeTrayActive() const noexcept;
  [[nodiscard]] QString pulseState() const;
  [[nodiscard]] QString pulseColorHex() const;
  [[nodiscard]] QString pulseBadgeText() const;
  [[nodiscard]] QString activeTrustTier() const;
  [[nodiscard]] QString activeTierCode() const;
  [[nodiscard]] QString activeTierName() const;
  [[nodiscard]] QString latestBlockSummary() const;
  [[nodiscard]] QString latestBlockTime() const;
  [[nodiscard]] bool killSwitchEnabled() const noexcept;
  [[nodiscard]] bool auditOnlyActionEnabled() const noexcept;
  [[nodiscard]] bool auditOnlyLocked() const noexcept;
  [[nodiscard]] QString auditOnlyActionLabel() const;
  [[nodiscard]] QString auditOnlyDisabledReason() const;
  [[nodiscard]] QString p99LatencyText() const;
  [[nodiscard]] QVariantList throughputSparkline() const;

  // Read-only action accessors for white-box QtTest verification of native QMenu state.
  [[nodiscard]] QAction* statusAction() const noexcept { return statusAction_; }
  [[nodiscard]] QAction* latestBlockAction() const noexcept { return latestBlockAction_; }
  [[nodiscard]] QAction* killSwitchAction() const noexcept { return killSwitchAction_; }
  [[nodiscard]] QAction* auditOnlyAction() const noexcept { return auditOnlyAction_; }

  Q_INVOKABLE void openStudioWindow();
  Q_INVOKABLE void openLatestBlockedTrace();
  Q_INVOKABLE bool triggerKillSwitch();
  Q_INVOKABLE bool triggerAuditOnlyToggle();

 signals:
  void pulseChanged();

 private:
  void buildMenuActions();
  void syncTrayVisuals();
  [[nodiscard]] static QIcon renderPulseIcon(const QString& colorHex,
                                             bool showAlertRing);

  StudioController* controller_{nullptr};
  TrafficViewModel* trafficVm_{nullptr};
  QWindow* mainWindow_{nullptr};

  std::unique_ptr<QMenu> menu_;
  std::unique_ptr<QSystemTrayIcon> trayIcon_;
  QAction* statusAction_{nullptr};
  QAction* metricsAction_{nullptr};
  QAction* latestBlockAction_{nullptr};
  QAction* killSwitchAction_{nullptr};
  QAction* auditOnlyAction_{nullptr};
  QAction* openWindowAction_{nullptr};
  QAction* quitAction_{nullptr};
};

}  // namespace lexweir::studio
