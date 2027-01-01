#pragma once

#include "control_plane_client.hpp"
#include "sandbox_pack_engine.hpp"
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
  Q_PROPERTY(QString modeLabel READ modeLabel NOTIFY stateChanged)
  Q_PROPERTY(QString activePage READ activePage NOTIFY stateChanged)
  Q_PROPERTY(bool connected READ connected NOTIFY stateChanged)
  Q_PROPERTY(QString connectionError READ connectionError NOTIFY stateChanged)
  Q_PROPERTY(bool gatewayRunning READ gatewayRunning NOTIFY stateChanged)
  Q_PROPERTY(bool killSwitchActive READ killSwitchActive NOTIFY stateChanged)
  Q_PROPERTY(bool auditOnly READ auditOnly NOTIFY stateChanged)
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

  // Production X-Ray v1 (Zero-Plaintext) Inspector Drawer
  Q_PROPERTY(bool xrayDrawerVisible READ xrayDrawerVisible NOTIFY stateChanged)
  Q_PROPERTY(QString xrayDrawerTab READ xrayDrawerTab NOTIFY stateChanged)
  Q_PROPERTY(QVariantList trafficTraces READ trafficTraces NOTIFY stateChanged)
  Q_PROPERTY(quint64 selectedTrafficSeq READ selectedTrafficSeq NOTIFY stateChanged)
  Q_PROPERTY(QVariantMap selectedTrafficXRay READ selectedTrafficXRay NOTIFY stateChanged)

  // Sandbox Page (Sub-tabs: drill | xray | pack)
  Q_PROPERTY(QString sandboxTab READ sandboxTab NOTIFY stateChanged)
  Q_PROPERTY(QVariantList sandboxPresets READ sandboxPresets CONSTANT)
  Q_PROPERTY(QString sandboxPresetKey READ sandboxPresetKey NOTIFY stateChanged)
  Q_PROPERTY(QString sandboxTargetTier READ sandboxTargetTier NOTIFY stateChanged)
  Q_PROPERTY(QString sandboxHeaders READ sandboxHeaders NOTIFY stateChanged)
  Q_PROPERTY(QString sandboxBody READ sandboxBody NOTIFY stateChanged)
  Q_PROPERTY(QVariantMap sandboxResult READ sandboxResult NOTIFY stateChanged)

  // 60-Second Red/Blue Adversarial Self-Test State Machine
  Q_PROPERTY(QVariantList selfTestStages READ selfTestStages NOTIFY stateChanged)
  Q_PROPERTY(bool selfTestRunning READ selfTestRunning NOTIFY stateChanged)
  Q_PROPERTY(bool selfTestAllPassed READ selfTestAllPassed NOTIFY stateChanged)
  Q_PROPERTY(bool selfTestHasWarning READ selfTestHasWarning NOTIFY stateChanged)
  Q_PROPERTY(QString selfTestBlockedReason READ selfTestBlockedReason NOTIFY stateChanged)
  Q_PROPERTY(QString selfTestReceipt READ selfTestReceipt NOTIFY stateChanged)

  // Team Configuration Pack (.lexweir-pack)
  Q_PROPERTY(QString packNote READ packNote NOTIFY stateChanged)
  Q_PROPERTY(QStringList packRecommendedAgents READ packRecommendedAgents NOTIFY stateChanged)
  Q_PROPERTY(QString packExportPreviewJson READ packExportPreviewJson NOTIFY stateChanged)
  Q_PROPERTY(QString packExportSha256 READ packExportSha256 NOTIFY stateChanged)
  Q_PROPERTY(QString packExportPath READ packExportPath NOTIFY stateChanged)
  Q_PROPERTY(QVariantMap packImportPreview READ packImportPreview NOTIFY stateChanged)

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
  ~StudioController() override;

  void setClipboardCallbacksForTest(ClipboardReader reader, ClipboardWriter writer);
  void setTerminalLauncherForTest(TerminalLauncher launcher);
  void setSelfTestProbeExecutorForTest(GatewayHttpProbeFn probeFn);

  // Property getters
  [[nodiscard]] bool enterpriseMode() const noexcept {
    return mode_ == StudioMode::kEnterpriseManaged;
  }
  [[nodiscard]] QString modeLabel() const { return modeLabel_; }
  [[nodiscard]] QString activePage() const { return activePage_; }
  [[nodiscard]] bool connected() const noexcept { return connected_; }
  [[nodiscard]] QString connectionError() const { return connectionError_; }
  [[nodiscard]] bool gatewayRunning() const noexcept { return gatewayRunning_; }
  [[nodiscard]] bool killSwitchActive() const noexcept { return killSwitchActive_; }
  [[nodiscard]] bool auditOnly() const noexcept { return auditOnly_; }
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

  // Production X-Ray v1 getters
  [[nodiscard]] bool xrayDrawerVisible() const noexcept { return xrayDrawerVisible_; }
  [[nodiscard]] QString xrayDrawerTab() const { return xrayDrawerTab_; }
  [[nodiscard]] QVariantList trafficTraces() const;
  [[nodiscard]] quint64 selectedTrafficSeq() const noexcept {
    return selectedTrafficSeq_;
  }
  [[nodiscard]] QVariantMap selectedTrafficXRay() const;

  // Sandbox getters
  [[nodiscard]] QString sandboxTab() const { return sandboxTab_; }
  [[nodiscard]] QVariantList sandboxPresets() const;
  [[nodiscard]] QString sandboxPresetKey() const { return sandboxPresetKey_; }
  [[nodiscard]] QString sandboxTargetTier() const { return sandboxTargetTier_; }
  [[nodiscard]] QString sandboxHeaders() const { return sandboxHeaders_; }
  [[nodiscard]] QString sandboxBody() const { return sandboxBody_; }
  [[nodiscard]] QVariantMap sandboxResult() const;

  // Red/Blue Self-Test getters
  [[nodiscard]] QVariantList selfTestStages() const;
  [[nodiscard]] bool selfTestRunning() const noexcept { return selfTestRunning_; }
  [[nodiscard]] bool selfTestAllPassed() const noexcept;
  [[nodiscard]] bool selfTestHasWarning() const noexcept;
  [[nodiscard]] QString selfTestBlockedReason() const {
    return selfTestBlockedReason_;
  }
  [[nodiscard]] QString selfTestReceipt() const { return selfTestReceipt_; }

  // Team Pack getters
  [[nodiscard]] QString packNote() const { return packNote_; }
  [[nodiscard]] QStringList packRecommendedAgents() const {
    return packRecommendedAgents_;
  }
  [[nodiscard]] QString packExportPreviewJson() const;
  [[nodiscard]] QString packExportSha256() const;
  [[nodiscard]] QString packExportPath() const { return packExportPath_; }
  [[nodiscard]] QVariantMap packImportPreview() const {
    return packImportPreview_.toVariantMap();
  }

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

  // Production X-Ray v1 (Zero-Plaintext) actions
  Q_INVOKABLE void refreshTrafficTraces();
  Q_INVOKABLE void openProductionXRayDrawer();
  Q_INVOKABLE void closeProductionXRayDrawer();
  Q_INVOKABLE void setXRayDrawerTab(const QString& tab);
  Q_INVOKABLE void selectTrafficTrace(quint64 seq);

  // Policy Drill Sandbox actions (in-memory only; wiped on leave)
  Q_INVOKABLE void setSandboxTab(const QString& tab);
  Q_INVOKABLE void selectSandboxPreset(const QString& presetKey);
  Q_INVOKABLE void setSandboxTargetTier(const QString& tierId);
  Q_INVOKABLE void setSandboxHeaders(const QString& headersText);
  Q_INVOKABLE void setSandboxBody(const QString& bodyText);
  Q_INVOKABLE void clearSandboxMemory();

  // 60-Second Red/Blue Adversarial Self-Test actions
  Q_INVOKABLE void openQuickSelfTest();
  Q_INVOKABLE bool runSelfTestStage(const QString& stage);
  Q_INVOKABLE void resetSelfTest();
  Q_INVOKABLE bool copySelfTestReceipt();

  // Team Configuration Pack (.lexweir-pack) actions
  Q_INVOKABLE void setPackNote(const QString& note);
  Q_INVOKABLE void togglePackRecommendedAgent(const QString& agentId, bool enabled);
  Q_INVOKABLE void setPackExportPath(const QString& path);
  Q_INVOKABLE bool exportTeamPackToFile(const QString& path = QString());
  Q_INVOKABLE void copyTeamPackJson();
  Q_INVOKABLE void copyTeamPackInvite();
  Q_INVOKABLE bool previewTeamPackJson(const QString& rawJson,
                                       const QString& sourceName = QString());
  Q_INVOKABLE bool previewTeamPackFile(const QString& filePathOrUrl);
  Q_INVOKABLE bool previewSampleTeamPack(const QString& kind);
  Q_INVOKABLE void clearTeamPackPreview();
  Q_INVOKABLE bool confirmTeamPackImport();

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
  void recomputeSandboxSimulation();
  void initSelfTestStages();
  [[nodiscard]] GatewayHttpProbeFn resolveSelfTestProbeExecutor() const;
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
  GatewayHttpProbeFn selfTestProbeExecutor_;

  // Production X-Ray v1 (Zero-Plaintext) state
  bool xrayDrawerVisible_{false};
  QString xrayDrawerTab_{QStringLiteral("xray")};
  std::vector<RedactedTrafficItem> trafficTraces_;
  quint64 selectedTrafficSeq_{0};

  // Policy Drill Sandbox state (strictly in-memory, wiped on leave/destroy)
  QString sandboxTab_{QStringLiteral("drill")};
  QString sandboxPresetKey_;
  QString sandboxTargetTier_{QStringLiteral("personal_paid")};
  QString sandboxHeaders_;
  QString sandboxBody_;
  bool sandboxHasInput_{false};
  SandboxSimulationResult sandboxSimResult_;

  // 60-Second Red/Blue Adversarial Self-Test state
  SelfTestStageResult selfTestS1_;
  SelfTestStageResult selfTestS2_;
  SelfTestStageResult selfTestS3_;
  bool selfTestRunning_{false};
  QString selfTestBlockedReason_;
  QString selfTestReceipt_;

  // Team Configuration Pack (.lexweir-pack) state
  QString packNote_{QStringLiteral("研发团队统一 AI 安全网关基线")};
  QStringList packRecommendedAgents_{QStringLiteral("claude"),
                                     QStringLiteral("zcode"),
                                     QStringLiteral("codex")};
  QString packExportPath_;
  TeamPackImportPreview packImportPreview_;
};

}  // namespace lexweir::studio
