#pragma once

#include "control_plane_client.hpp"
#include "studio_types.hpp"

#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <vector>

namespace lexweir::studio {

class StudioController : public QObject {
  Q_OBJECT

  Q_PROPERTY(bool enterpriseMode READ enterpriseMode NOTIFY stateChanged)
  Q_PROPERTY(bool usingMockBackend READ usingMockBackend NOTIFY stateChanged)
  Q_PROPERTY(QString dataSourceBadgeText READ dataSourceBadgeText NOTIFY stateChanged)
  Q_PROPERTY(QString modeLabel READ modeLabel NOTIFY stateChanged)
  Q_PROPERTY(QString activePage READ activePage NOTIFY stateChanged)
  Q_PROPERTY(bool connected READ connected NOTIFY stateChanged)
  Q_PROPERTY(QString connectionError READ connectionError NOTIFY stateChanged)
  Q_PROPERTY(bool gatewayRunning READ gatewayRunning NOTIFY stateChanged)
  Q_PROPERTY(bool killSwitchActive READ killSwitchActive NOTIFY stateChanged)
  Q_PROPERTY(quint64 activeRev READ activeRev NOTIFY stateChanged)
  Q_PROPERTY(QString listenHost READ listenHost NOTIFY stateChanged)
  Q_PROPERTY(int listenPort READ listenPort NOTIFY stateChanged)
  Q_PROPERTY(int listenWorkers READ listenWorkers NOTIFY stateChanged)
  Q_PROPERTY(bool noCrossTierFailover READ noCrossTierFailover NOTIFY stateChanged)
  Q_PROPERTY(bool noCrossTierFailoverLocked READ noCrossTierFailoverLocked NOTIFY stateChanged)
  Q_PROPERTY(int dirtyCount READ dirtyCount NOTIFY stateChanged)
  Q_PROPERTY(bool hasDirtyChanges READ hasDirtyChanges NOTIFY stateChanged)
  Q_PROPERTY(int upstreamCount READ upstreamCount NOTIFY stateChanged)
  Q_PROPERTY(int driftAgentCount READ driftAgentCount NOTIFY stateChanged)
  Q_PROPERTY(int danglingAgentCount READ danglingAgentCount NOTIFY stateChanged)
  Q_PROPERTY(QString storageHeadline READ storageHeadline NOTIFY stateChanged)
  Q_PROPERTY(QString storageEndpoint READ storageEndpoint NOTIFY stateChanged)
  Q_PROPERTY(QString storageDetail READ storageDetail NOTIFY stateChanged)
  Q_PROPERTY(QString policyBundleName READ policyBundleName NOTIFY stateChanged)

  Q_PROPERTY(QString selectedUpstreamId READ selectedUpstreamId NOTIFY stateChanged)
  Q_PROPERTY(QVariantMap selectedUpstream READ selectedUpstream NOTIFY stateChanged)
  Q_PROPERTY(QString selectedAgentId READ selectedAgentId NOTIFY stateChanged)
  Q_PROPERTY(QVariantMap selectedAgent READ selectedAgent NOTIFY stateChanged)
  Q_PROPERTY(QString agentDrawerTab READ agentDrawerTab NOTIFY stateChanged)

  Q_PROPERTY(QVariantList upstreams READ upstreams NOTIFY stateChanged)
  Q_PROPERTY(QVariantList agents READ agents NOTIFY stateChanged)
  Q_PROPERTY(QVariantList fieldPermissions READ fieldPermissions NOTIFY stateChanged)

  Q_PROPERTY(QString toastMessage READ toastMessage NOTIFY toastChanged)
  Q_PROPERTY(int toastSeq READ toastSeq NOTIFY toastChanged)

  Q_PROPERTY(bool modalVisible READ modalVisible NOTIFY modalChanged)
  Q_PROPERTY(QString modalKind READ modalKind NOTIFY modalChanged)
  Q_PROPERTY(QString modalTitle READ modalTitle NOTIFY modalChanged)
  Q_PROPERTY(QString modalSummary READ modalSummary NOTIFY modalChanged)
  Q_PROPERTY(QString modalCodeBlock READ modalCodeBlock NOTIFY modalChanged)
  Q_PROPERTY(QString modalDetail READ modalDetail NOTIFY modalChanged)
  Q_PROPERTY(QString modalPrimaryLabel READ modalPrimaryLabel NOTIFY modalChanged)
  Q_PROPERTY(bool modalPrimaryDanger READ modalPrimaryDanger NOTIFY modalChanged)
  Q_PROPERTY(QString modalTargetAgentId READ modalTargetAgentId NOTIFY modalChanged)
  Q_PROPERTY(QString modalTargetUpstreamId READ modalTargetUpstreamId NOTIFY modalChanged)
  Q_PROPERTY(QString modalPendingTier READ modalPendingTier NOTIFY modalChanged)

 public:
  using ClipboardReader = std::function<QString()>;
  using ClipboardWriter = std::function<void(const QString&)>;
  using TerminalLauncher = std::function<bool(const QString& command)>;

  StudioController(std::unique_ptr<ControlPlaneClient> personalClient,
                   std::unique_ptr<ControlPlaneClient> enterpriseClient,
                   QObject* parent = nullptr);

  void setClipboardCallbacksForTest(ClipboardReader reader, ClipboardWriter writer);
  void setTerminalLauncherForTest(TerminalLauncher launcher);

  // Property getters
  [[nodiscard]] bool enterpriseMode() const noexcept {
    return mode_ == StudioMode::kEnterpriseManaged;
  }
  [[nodiscard]] bool usingMockBackend() const noexcept {
    const ControlPlaneClient* client = activeClient();
    return (client == nullptr) || client->isMockBackend();
  }
  [[nodiscard]] QString dataSourceBadgeText() const {
    return usingMockBackend() ? QStringLiteral("MOCK · DEMO")
                              : QStringLiteral("LIVE · UDS");
  }
  [[nodiscard]] QString modeLabel() const { return modeLabel_; }
  [[nodiscard]] QString activePage() const { return activePage_; }
  [[nodiscard]] bool connected() const noexcept { return connected_; }
  [[nodiscard]] QString connectionError() const { return connectionError_; }
  [[nodiscard]] bool gatewayRunning() const noexcept { return gatewayRunning_; }
  [[nodiscard]] bool killSwitchActive() const noexcept { return killSwitchActive_; }
  [[nodiscard]] quint64 activeRev() const noexcept { return activeRev_; }
  [[nodiscard]] QString listenHost() const { return listenHost_; }
  [[nodiscard]] int listenPort() const noexcept { return listenPort_; }
  [[nodiscard]] int listenWorkers() const noexcept { return listenWorkers_; }
  [[nodiscard]] bool noCrossTierFailover() const noexcept {
    return noCrossTierFailover_;
  }
  [[nodiscard]] bool noCrossTierFailoverLocked() const noexcept {
    return fieldLockLevel(QStringLiteral("no_cross_tier_failover")) ==
           lexweir::policy::FieldPermissionLevel::kLocked;
  }
  [[nodiscard]] int dirtyCount() const noexcept { return dirtyCount_; }
  [[nodiscard]] bool hasDirtyChanges() const noexcept { return dirtyCount_ > 0; }
  [[nodiscard]] int upstreamCount() const noexcept {
    return static_cast<int>(upstreams_.size());
  }
  [[nodiscard]] int driftAgentCount() const noexcept;
  [[nodiscard]] int danglingAgentCount() const noexcept;
  [[nodiscard]] QString storageHeadline() const { return storageHeadline_; }
  [[nodiscard]] QString storageEndpoint() const { return storageEndpoint_; }
  [[nodiscard]] QString storageDetail() const { return storageDetail_; }
  [[nodiscard]] QString policyBundleName() const { return policyBundleName_; }

  [[nodiscard]] QString selectedUpstreamId() const { return selectedUpstreamId_; }
  [[nodiscard]] QVariantMap selectedUpstream() const;
  [[nodiscard]] QString selectedAgentId() const { return selectedAgentId_; }
  [[nodiscard]] QVariantMap selectedAgent() const;
  [[nodiscard]] QString agentDrawerTab() const { return agentDrawerTab_; }

  [[nodiscard]] QVariantList upstreams() const;
  [[nodiscard]] QVariantList agents() const;
  [[nodiscard]] QVariantList fieldPermissions() const;

  [[nodiscard]] QString toastMessage() const { return toastMessage_; }
  [[nodiscard]] int toastSeq() const noexcept { return toastSeq_; }

  [[nodiscard]] bool modalVisible() const noexcept { return modalVisible_; }
  [[nodiscard]] QString modalKind() const { return modalKind_; }
  [[nodiscard]] QString modalTitle() const { return modalTitle_; }
  [[nodiscard]] QString modalSummary() const { return modalSummary_; }
  [[nodiscard]] QString modalCodeBlock() const { return modalCodeBlock_; }
  [[nodiscard]] QString modalDetail() const { return modalDetail_; }
  [[nodiscard]] QString modalPrimaryLabel() const { return modalPrimaryLabel_; }
  [[nodiscard]] bool modalPrimaryDanger() const noexcept {
    return modalPrimaryDanger_;
  }
  [[nodiscard]] QString modalTargetAgentId() const { return modalTargetAgentId_; }
  [[nodiscard]] QString modalTargetUpstreamId() const {
    return modalTargetUpstreamId_;
  }
  [[nodiscard]] QString modalPendingTier() const { return modalPendingTier_; }

  // Invokable actions for QML & QtTest
  Q_INVOKABLE void switchMode(const QString& mode);
  Q_INVOKABLE void refreshFromControlPlane(bool preserveLocalDraft = true);
  Q_INVOKABLE void setActivePage(const QString& page);
  Q_INVOKABLE bool toggleKillSwitch();
  Q_INVOKABLE bool toggleNoCrossTierFailover();
  Q_INVOKABLE void discardChanges();
  Q_INVOKABLE bool validateAndApplyChanges();

  Q_INVOKABLE QVariantList upstreamsForTier(const QString& tierId) const;
  Q_INVOKABLE QString fieldLockState(const QString& fieldPath) const;
  Q_INVOKABLE bool isUpstreamLocked(const QString& upstreamId) const;
  Q_INVOKABLE bool isUpstreamTierOptionDisabled(const QString& upstreamId,
                                                const QString& targetTier) const;
  Q_INVOKABLE bool isAgentTierOptionDisabled(const QString& agentId,
                                             const QString& targetTier) const;
  Q_INVOKABLE bool isAgentBlocked(const QString& agentId) const;

  Q_INVOKABLE void selectUpstream(const QString& upstreamId);
  Q_INVOKABLE QString addUpstream();
  Q_INVOKABLE bool updateUpstreamField(const QString& upstreamId,
                                       const QString& field,
                                       const QVariant& value);
  Q_INVOKABLE bool updateUpstreamPlugin(const QString& upstreamId,
                                        const QString& plugin);
  Q_INVOKABLE bool requestUpstreamTierChange(const QString& upstreamId,
                                             const QString& newTier);
  Q_INVOKABLE bool toggleUpstreamEnabled(const QString& upstreamId);
  Q_INVOKABLE bool deleteUpstream(const QString& upstreamId);
  Q_INVOKABLE bool probeUpstream(const QString& upstreamId);
  Q_INVOKABLE void probeAllUpstreams();
  Q_INVOKABLE bool saveUpstreamCredential(const QString& upstreamId,
                                          const QString& kind,
                                          const QString& secret);
  Q_INVOKABLE bool importCookieFromClipboard(const QString& upstreamId);

  Q_INVOKABLE void selectAgent(const QString& agentId);
  Q_INVOKABLE void setAgentDrawerTab(const QString& tab);
  Q_INVOKABLE bool updateAgentField(const QString& agentId,
                                    const QString& field,
                                    const QVariant& value);
  Q_INVOKABLE bool toggleAgentAllowedTier(const QString& agentId,
                                          const QString& tierId,
                                          bool enabled);
  Q_INVOKABLE QVariantMap previewRouteForAgent(
      const QString& agentId,
      const QString& sampleClientModel = QStringLiteral("claude-sonnet-4"),
      const QString& sampleEffort = QStringLiteral("xhigh")) const;

  Q_INVOKABLE bool requestAgentHostingPreview(const QString& agentId);
  Q_INVOKABLE bool requestAgentDriftDiff(const QString& agentId);
  Q_INVOKABLE bool applyAgentHosting(const QString& agentId,
                                     bool forceOverwriteDrift = false);
  Q_INVOKABLE bool restoreAgentHosting(const QString& agentId);

  Q_INVOKABLE bool confirmModalAction();
  Q_INVOKABLE void closeModal();

  Q_INVOKABLE void copyToClipboard(const QString& text,
                                   const QString& label = QString());
  Q_INVOKABLE bool launchWrapInDefaultTerminal(const QString& agentId);
  Q_INVOKABLE void showToast(const QString& message);

  [[nodiscard]] QString exportDraftPolicyYaml() const;

 signals:
  void stateChanged();
  void toastChanged();
  void modalChanged();

 private:
  [[nodiscard]] ControlPlaneClient* activeClient() const noexcept;
  [[nodiscard]] UpstreamItem* findUpstream(const QString& id) noexcept;
  [[nodiscard]] const UpstreamItem* findUpstream(const QString& id) const noexcept;
  [[nodiscard]] AgentRouteItem* findAgent(const QString& id) noexcept;
  [[nodiscard]] const AgentRouteItem* findAgent(const QString& id) const noexcept;
  [[nodiscard]] bool isUpstreamDanglingFor(const AgentRouteItem& a) const noexcept;
  [[nodiscard]] lexweir::policy::FieldPermissionLevel fieldLockLevel(
      const QString& fieldPath) const noexcept;

  void saveCommittedBaseline();
  void markDirty();
  void applyTierChangeImmediate(UpstreamItem& upstream, const QString& newTier);
  void openModal(const QString& kind,
                 const QString& title,
                 const QString& summary,
                 const QString& codeBlock,
                 const QString& detail,
                 const QString& primaryLabel,
                 bool primaryDanger,
                 const QString& targetAgentId = {},
                 const QString& targetUpstreamId = {},
                 const QString& pendingTier = {});

  std::unique_ptr<ControlPlaneClient> personalClient_;
  std::unique_ptr<ControlPlaneClient> enterpriseClient_;
  StudioMode mode_{StudioMode::kPersonalLocal};

  QString activePage_{QStringLiteral("pools")};
  bool connected_{false};
  QString connectionError_;
  bool gatewayRunning_{false};
  bool killSwitchActive_{false};
  bool auditOnly_{false};
  bool noCrossTierFailover_{true};
  quint64 activeRev_{1};
  QString listenHost_{QStringLiteral("127.0.0.1")};
  int listenPort_{3425};
  int listenWorkers_{4};
  QString modeLabel_{QStringLiteral("Personal · Local")};
  QString storageHeadline_{QStringLiteral("Local · RocksDB (4 CFs)")};
  QString storageEndpoint_{QStringLiteral("IPC: ~/.lexweir/ctl.sock")};
  QString storageDetail_{QStringLiteral("Data Plane: RCU 只读快照")};
  QString policyBundleName_;

  int dirtyCount_{0};
  std::vector<UpstreamItem> upstreams_;
  std::vector<AgentRouteItem> agents_;
  std::vector<FieldPermissionInfo> fieldPermissions_;

  // Committed baseline for lossless Discard.
  bool committedNoCrossTierFailover_{true};
  std::vector<UpstreamItem> committedUpstreams_;
  std::vector<AgentRouteItem> committedAgents_;

  QString selectedUpstreamId_;
  QString selectedAgentId_;
  QString agentDrawerTab_{QStringLiteral("route")};

  QString toastMessage_;
  int toastSeq_{0};

  // Modal state
  bool modalVisible_{false};
  QString modalKind_;
  QString modalTitle_;
  QString modalSummary_;
  QString modalCodeBlock_;
  QString modalDetail_;
  QString modalPrimaryLabel_;
  bool modalPrimaryDanger_{false};
  QString modalTargetAgentId_;
  QString modalTargetUpstreamId_;
  QString modalPendingTier_;

  ClipboardReader clipboardReader_;
  ClipboardWriter clipboardWriter_;
  TerminalLauncher terminalLauncher_;
};

}  // namespace lexweir::studio
