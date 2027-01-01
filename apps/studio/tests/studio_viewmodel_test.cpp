#include "mock_control_plane_client.hpp"
#include "policy/policy_loader.hpp"
#include "studio_controller.hpp"
#include "studio_tray_controller.hpp"
#include "studio_types.hpp"
#include "traffic_viewmodel.hpp"
#include "uds_control_plane_client.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <memory>

Q_IMPORT_QML_PLUGIN(LexWeir_StudioPlugin)

using namespace lexweir::studio;

class StudioViewModelTest : public QObject {
  Q_OBJECT

 private slots:
  void initTestCase();
  void testLocalAndEnterpriseModesAndFieldLocks();
  void testDraftDirtyStateDiscardAndApply();
  void testDanglingDefaultUpstreamInterceptionAndJump();
  void testTierDowngradeConfirmationAndCancel();
  void testLiveRoutePreviewPrecedenceAndClamping();
  void testWrapEnvPreviewAndReversibleHostingAndDriftFlow();
  void testDisconnectedAndValidationErrorPreserveLocalDraft();
  void testWriteOnlyCredentialClipboardImport();
  void testYamlQuotingAndBlankHostValidation();
  void testDecisionMetroMapAllSixPathsAndRemediationActions();
  void testTrafficRingBuffer2000CapAndThrottleBatching();
  void testTrafficFiltersSessionGroupingAndEnterpriseAuditOnlyLock();
  void testTrafficDisconnectPreservesOfflineSnapshotAndLocalDraft();
  void testTrayPulseControllerStateAndActions();
  void testRealLocalUdsClientLoopbackRoundTrip();
  void testQmlMainWindowInstantiationHeadless();
};

void StudioViewModelTest::initTestCase() {
  QQuickStyle::setStyle(QStringLiteral("Basic"));
}

void StudioViewModelTest::testLocalAndEnterpriseModesAndFieldLocks() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  // Personal · Local baseline
  QVERIFY(ctrl.connected());
  QVERIFY(!ctrl.enterpriseMode());
  QCOMPARE(ctrl.modeLabel(), QStringLiteral("Personal · Local"));
  QCOMPARE(ctrl.upstreamCount(), 6);
  QCOMPARE(ctrl.agents().size(), 5);
  QCOMPARE(ctrl.fieldLockState(QStringLiteral("no_cross_tier_failover")),
           QStringLiteral("editable"));
  QVERIFY(!ctrl.noCrossTierFailoverLocked());
  QVERIFY(!ctrl.isUpstreamLocked(QStringLiteral("corp_vllm_internal")));
  QVERIFY(!ctrl.isUpstreamTierOptionDisabled(QStringLiteral("local_gemini_web"),
                                             QStringLiteral("local_private")));

  // Switch to Enterprise · Managed mode
  ctrl.switchMode(QStringLiteral("enterprise"));
  QVERIFY(ctrl.connected());
  QVERIFY(ctrl.enterpriseMode());
  QCOMPARE(ctrl.modeLabel(), QStringLiteral("Enterprise · Managed"));
  QCOMPARE(ctrl.fieldLockState(QStringLiteral("no_cross_tier_failover")),
           QStringLiteral("locked"));
  QCOMPARE(ctrl.fieldLockState(QStringLiteral("routes[claude].default_upstream")),
           QStringLiteral("constrained"));
  QCOMPARE(ctrl.fieldLockState(QStringLiteral("routes[].override_model")),
           QStringLiteral("editable"));

  // Locked global guardrail cannot be toggled
  QVERIFY(ctrl.noCrossTierFailover());
  QVERIFY(!ctrl.toggleNoCrossTierFailover());
  QVERIFY(ctrl.noCrossTierFailover());
  QCOMPARE(ctrl.dirtyCount(), 0);

  // Locked enterprise-owned upstream rejects mutation/disable/delete/credential writes
  QVERIFY(ctrl.isUpstreamLocked(QStringLiteral("corp_vllm_internal")));
  QVERIFY(!ctrl.updateUpstreamField(
      QStringLiteral("corp_vllm_internal"), QStringLiteral("host"), QStringLiteral("evil.example.com")));
  QVERIFY(!ctrl.toggleUpstreamEnabled(QStringLiteral("corp_vllm_internal")));
  QVERIFY(!ctrl.deleteUpstream(QStringLiteral("corp_vllm_internal")));
  QVERIFY(!ctrl.saveUpstreamCredential(
      QStringLiteral("corp_vllm_internal"), QStringLiteral("api_key"), QStringLiteral("sk-override-123456")));
  QCOMPARE(ctrl.dirtyCount(), 0);

  // Constrained personal upstream cannot escalate to Tier 0/1
  QVERIFY(ctrl.isUpstreamTierOptionDisabled(QStringLiteral("local_gemini_web"),
                                            QStringLiteral("local_private")));
  QVERIFY(ctrl.isUpstreamTierOptionDisabled(QStringLiteral("local_gemini_web"),
                                            QStringLiteral("enterprise_zdr")));
  QVERIFY(!ctrl.isUpstreamTierOptionDisabled(QStringLiteral("local_gemini_web"),
                                             QStringLiteral("personal_paid")));
  QVERIFY(!ctrl.requestUpstreamTierChange(QStringLiteral("local_gemini_web"),
                                          QStringLiteral("local_private")));
  QCOMPARE(ctrl.dirtyCount(), 0);

  // Constrained Claude route disables Tier 2/3 options & rejects downgrade
  QVERIFY(ctrl.isAgentTierOptionDisabled(QStringLiteral("claude"),
                                         QStringLiteral("personal_paid")));
  QVERIFY(ctrl.isAgentTierOptionDisabled(QStringLiteral("claude"),
                                         QStringLiteral("web_session_sidecar")));
  QVERIFY(!ctrl.isAgentTierOptionDisabled(QStringLiteral("claude"),
                                          QStringLiteral("enterprise_zdr")));
  QVERIFY(!ctrl.updateAgentField(
      QStringLiteral("claude"), QStringLiteral("defaultUpstream"), QStringLiteral("local_gemini_web")));
  QVERIFY(!ctrl.toggleAgentAllowedTier(
      QStringLiteral("claude"), QStringLiteral("web_session_sidecar"), true));

  // Locked confidential_min_tier & reasoning_effort_max reject mutation
  QVERIFY(!ctrl.updateAgentField(
      QStringLiteral("zcode"), QStringLiteral("confidentialMinTier"), QStringLiteral("local_private")));
  QVERIFY(!ctrl.updateAgentField(
      QStringLiteral("zcode"), QStringLiteral("reasoningEffortMax"), QStringLiteral("xhigh")));

  // Restricted agent (gemini) is fully locked in Enterprise mode
  QVERIFY(ctrl.isAgentBlocked(QStringLiteral("gemini")));
  QVERIFY(!ctrl.updateAgentField(
      QStringLiteral("gemini"), QStringLiteral("overrideModel"), QStringLiteral("hack-model")));
  QVERIFY(!ctrl.requestAgentHostingPreview(QStringLiteral("gemini")));
  QCOMPARE(ctrl.dirtyCount(), 0);

  // Editable field on approved agent (zcode) succeeds
  QVERIFY(ctrl.updateAgentField(
      QStringLiteral("zcode"), QStringLiteral("overrideModel"), QStringLiteral("gemini-3.1-flash")));
  QCOMPARE(ctrl.dirtyCount(), 1);
}

void StudioViewModelTest::testDraftDirtyStateDiscardAndApply() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  QCOMPARE(ctrl.activeRev(), quint64{14});
  QCOMPARE(ctrl.dirtyCount(), 0);

  const QString newId = ctrl.addUpstream();
  QVERIFY(!newId.isEmpty());
  QCOMPARE(ctrl.dirtyCount(), 1);
  QCOMPARE(ctrl.upstreamCount(), 7);

  // Discard restores exact committed baseline
  ctrl.discardChanges();
  QCOMPARE(ctrl.dirtyCount(), 0);
  QCOMPARE(ctrl.upstreamCount(), 6);

  // Edit and publish via SIGHUP
  QVERIFY(ctrl.updateUpstreamField(
      QStringLiteral("local_gemini_web"), QStringLiteral("weight"), 150));
  QVERIFY(ctrl.hasDirtyChanges());
  QVERIFY(ctrl.validateAndApplyChanges());
  QCOMPARE(ctrl.activeRev(), quint64{15});
  QCOMPARE(ctrl.dirtyCount(), 0);
  QCOMPARE(personalRaw->publishCallCount(), 1);
  QVERIFY(personalRaw->lastPublishedYaml().contains(QStringLiteral("weight: 150")));
  QVERIFY(personalRaw->lastPublishedYaml().contains(QStringLiteral("no_cross_tier_failover: true")));
}

void StudioViewModelTest::testDanglingDefaultUpstreamInterceptionAndJump() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  // Deleting upstream referenced by zcode creates a dangling reference
  QVERIFY(ctrl.deleteUpstream(QStringLiteral("external_web2api_high")));
  QCOMPARE(ctrl.danglingAgentCount(), 1);

  // Apply MUST fail closed, preserve rev #14, and open validation_error modal targeting zcode
  QVERIFY(!ctrl.validateAndApplyChanges());
  QCOMPARE(ctrl.activeRev(), quint64{14});
  QCOMPARE(personalRaw->publishCallCount(), 0);
  QVERIFY(ctrl.modalVisible());
  QCOMPARE(ctrl.modalKind(), QStringLiteral("validation_error"));
  QCOMPARE(ctrl.modalTargetAgentId(), QStringLiteral("zcode"));
  QVERIFY(ctrl.modalCodeBlock().contains(QStringLiteral("external_web2api_high")));

  // Confirming modal jumps straight to Agents page & selects offending agent
  QVERIFY(ctrl.confirmModalAction());
  QVERIFY(!ctrl.modalVisible());
  QCOMPARE(ctrl.activePage(), QStringLiteral("agents"));
  QCOMPARE(ctrl.selectedAgentId(), QStringLiteral("zcode"));

  // Repairing default_upstream allows publish to succeed
  QVERIFY(ctrl.updateAgentField(
      QStringLiteral("zcode"), QStringLiteral("defaultUpstream"), QStringLiteral("local_gemini_web")));
  QCOMPARE(ctrl.danglingAgentCount(), 0);
  QVERIFY(ctrl.validateAndApplyChanges());
  QCOMPARE(ctrl.activeRev(), quint64{15});
}

void StudioViewModelTest::testTierDowngradeConfirmationAndCancel() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  ctrl.selectUpstream(QStringLiteral("anthropic_zdr_prod"));
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("tier")).toString(),
           QStringLiteral("enterprise_zdr"));

  // Downgrading confidential-capable Tier 1 referenced by Claude -> Tier 2 opens modal without mutating
  QVERIFY(ctrl.requestUpstreamTierChange(
      QStringLiteral("anthropic_zdr_prod"), QStringLiteral("personal_paid")));
  QVERIFY(ctrl.modalVisible());
  QCOMPARE(ctrl.modalKind(), QStringLiteral("tier_downgrade"));
  QVERIFY(ctrl.modalDetail().contains(QStringLiteral("403 fail-closed")));
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("tier")).toString(),
           QStringLiteral("enterprise_zdr"));
  QCOMPARE(ctrl.dirtyCount(), 0);

  // Cancel keeps Tier 1 intact
  ctrl.closeModal();
  QVERIFY(!ctrl.modalVisible());
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("tier")).toString(),
           QStringLiteral("enterprise_zdr"));

  // Downgrade to Tier 3 and confirm -> updates tier AND enforces auth_mode = replace
  QVERIFY(ctrl.updateUpstreamField(
      QStringLiteral("anthropic_zdr_prod"), QStringLiteral("authMode"), QStringLiteral("passthrough")));
  QVERIFY(ctrl.requestUpstreamTierChange(
      QStringLiteral("anthropic_zdr_prod"), QStringLiteral("web_session_sidecar")));
  QVERIFY(ctrl.modalVisible());
  QVERIFY(ctrl.confirmModalAction());
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("tier")).toString(),
           QStringLiteral("web_session_sidecar"));
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("authMode")).toString(),
           QStringLiteral("replace"));

  // Tier 3 rejects switching back to passthrough
  QVERIFY(!ctrl.updateUpstreamField(
      QStringLiteral("anthropic_zdr_prod"), QStringLiteral("authMode"), QStringLiteral("passthrough")));

  // Unreferenced Tier 0 upstream downgrades immediately without modal
  QVERIFY(ctrl.requestUpstreamTierChange(
      QStringLiteral("corp_vllm_internal"), QStringLiteral("personal_paid")));
  QVERIFY(!ctrl.modalVisible());
}

void StudioViewModelTest::testLiveRoutePreviewPrecedenceAndClamping() {
  // 1. Precedence: reasoning_override_model MUST take precedence over override_model
  AgentRouteItem route;
  route.id = QStringLiteral("zcode");
  route.overrideModel = QStringLiteral("gemini-3.1-pro");
  route.reasoningOverrideModel = QStringLiteral("gemini-3.1-pro-thinking");
  route.reasoningModelSuffix = QStringLiteral("@think=high");
  route.reasoningEffortMax = QStringLiteral("high");

  const LiveRoutePreview p1 =
      computeLiveRoutePreview(route, QStringLiteral("gpt-5.3"), QStringLiteral("xhigh"));
  QCOMPARE(p1.normalModel, QStringLiteral("gemini-3.1-pro"));
  QCOMPARE(p1.reasoningModel, QStringLiteral("gemini-3.1-pro-thinking@think=high"));
  QCOMPARE(p1.effectiveEffort, QStringLiteral("high"));
  QVERIFY(p1.effortClamped);
  QVERIFY(p1.effortNote.contains(QStringLiteral("clamped xhigh → high")));

  // 2. Suffix idempotency: already-present suffix must not duplicate
  route.reasoningOverrideModel = QStringLiteral("gemini-3.1-pro@think=high");
  const LiveRoutePreview p2 =
      computeLiveRoutePreview(route, QStringLiteral("gpt-5.3"), QStringLiteral("medium"));
  QCOMPARE(p2.reasoningModel, QStringLiteral("gemini-3.1-pro@think=high"));
  // Lower effort (medium) must NEVER be upgraded when max is high
  QCOMPARE(p2.effectiveEffort, QStringLiteral("medium"));
  QVERIFY(!p2.effortClamped);

  // 3. Fallback when reasoning_override_model is empty: override_model + suffix
  route.reasoningOverrideModel.clear();
  const LiveRoutePreview p3 =
      computeLiveRoutePreview(route, QStringLiteral("gpt-5.3"), QStringLiteral("xhigh"));
  QCOMPARE(p3.normalModel, QStringLiteral("gemini-3.1-pro"));
  QCOMPARE(p3.reasoningModel, QStringLiteral("gemini-3.1-pro@think=high"));

  // 4. Live updates through StudioController ViewModel
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  QVERIFY(ctrl.updateAgentField(
      QStringLiteral("zcode"), QStringLiteral("reasoningOverrideModel"), QStringLiteral("gemini-ultra-reasoner")));
  const QVariantMap vmPreview = ctrl.previewRouteForAgent(QStringLiteral("zcode"));
  QCOMPARE(vmPreview.value(QStringLiteral("normalModel")).toString(),
           QStringLiteral("gemini-3.1-pro"));
  QCOMPARE(vmPreview.value(QStringLiteral("reasoningModel")).toString(),
           QStringLiteral("gemini-ultra-reasoner@think=high"));
  QCOMPARE(vmPreview.value(QStringLiteral("effectiveEffort")).toString(),
           QStringLiteral("high"));
}

void StudioViewModelTest::testWrapEnvPreviewAndReversibleHostingAndDriftFlow() {
  // Exact Wrap env contract verification (claude NO /v1, codex WITH /v1)
  const QString claudeEnv =
      buildAgentWrapEnvPreview(QStringLiteral("claude"), QStringLiteral("127.0.0.1"), 3425);
  QVERIFY(claudeEnv.contains(QStringLiteral("ANTHROPIC_BASE_URL=http://127.0.0.1:3425/agent/claude")));
  QVERIFY(!claudeEnv.contains(QStringLiteral("/agent/claude/v1")));

  const QString codexEnv =
      buildAgentWrapEnvPreview(QStringLiteral("codex"), QStringLiteral("127.0.0.1"), 3425);
  QVERIFY(codexEnv.contains(QStringLiteral("OPENAI_BASE_URL=http://127.0.0.1:3425/agent/codex/v1")));

  const QString zcodeEnv =
      buildAgentWrapEnvPreview(QStringLiteral("zcode"), QStringLiteral("127.0.0.1"), 3425);
  QVERIFY(zcodeEnv.contains(QStringLiteral("OPENAI_BASE_URL=http://127.0.0.1:3425/agent/zcode/v1")));
  QVERIFY(zcodeEnv.contains(QStringLiteral("ANTHROPIC_BASE_URL=http://127.0.0.1:3425/agent/zcode")));

  const QString geminiEnv =
      buildAgentWrapEnvPreview(QStringLiteral("gemini"), QStringLiteral("127.0.0.1"), 3425);
  QVERIFY(geminiEnv.contains(QStringLiteral("GEMINI_API_BASE_URL=http://127.0.0.1:3425/agent/gemini")));

  // Hosting Diff confirmation modal + one-click restore + Drift 3-way flow
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  QString launchedCmd;
  int launchCalls = 0;
  ctrl.setTerminalLauncherForTest([&](const QString& cmd) {
    launchedCmd = cmd;
    ++launchCalls;
    return true;
  });
  QVERIFY(ctrl.launchWrapInDefaultTerminal(QStringLiteral("claude")));
  QCOMPARE(launchedCmd, QStringLiteral("lexweir wrap -- claude"));
  QCOMPARE(launchCalls, 1);

  // Default template contains `<your-agent-cmd>` shell redirection placeholder and MUST fail closed.
  QVERIFY(!ctrl.launchWrapInDefaultTerminal(QStringLiteral("default")));
  QCOMPARE(launchCalls, 1);

  // Enterprise-blocked client (`gemini`) MUST also fail closed in launchWrapInDefaultTerminal.
  ctrl.switchMode(QStringLiteral("enterprise"));
  QVERIFY(ctrl.isAgentBlocked(QStringLiteral("gemini")));
  QVERIFY(!ctrl.launchWrapInDefaultTerminal(QStringLiteral("gemini")));
  QCOMPARE(launchCalls, 1);
  ctrl.switchMode(QStringLiteral("personal"));

  // Claude: preview Diff -> confirm -> managed -> one-click restore -> wrap
  ctrl.selectAgent(QStringLiteral("claude"));
  QCOMPARE(ctrl.selectedAgent().value(QStringLiteral("attachMode")).toString(),
           QStringLiteral("wrap"));
  QVERIFY(ctrl.requestAgentHostingPreview(QStringLiteral("claude")));
  QVERIFY(ctrl.modalVisible());
  QCOMPARE(ctrl.modalKind(), QStringLiteral("hosting_preview"));
  QVERIFY(ctrl.modalCodeBlock().contains(QStringLiteral("http://127.0.0.1:3425/agent/claude")));
  QVERIFY(ctrl.confirmModalAction());
  QVERIFY(!ctrl.modalVisible());
  QCOMPARE(ctrl.selectedAgent().value(QStringLiteral("attachMode")).toString(),
           QStringLiteral("managed"));
  QVERIFY(!ctrl.selectedAgent().value(QStringLiteral("backupSha")).toString().isEmpty());

  QVERIFY(ctrl.restoreAgentHosting(QStringLiteral("claude")));
  QCOMPARE(ctrl.selectedAgent().value(QStringLiteral("attachMode")).toString(),
           QStringLiteral("wrap"));
  QVERIFY(ctrl.selectedAgent().value(QStringLiteral("backupSha")).toString().isEmpty());

  // Codex starts in drift: unforced apply fails closed; Drift Diff modal -> confirm resolves to managed
  ctrl.selectAgent(QStringLiteral("codex"));
  QCOMPARE(ctrl.selectedAgent().value(QStringLiteral("attachMode")).toString(),
           QStringLiteral("drift"));
  QCOMPARE(ctrl.driftAgentCount(), 1);
  QVERIFY(!ctrl.applyAgentHosting(QStringLiteral("codex"), /*forceOverwriteDrift=*/false));
  QCOMPARE(ctrl.selectedAgent().value(QStringLiteral("attachMode")).toString(),
           QStringLiteral("drift"));

  QVERIFY(ctrl.requestAgentDriftDiff(QStringLiteral("codex")));
  QVERIFY(ctrl.modalVisible());
  QCOMPARE(ctrl.modalKind(), QStringLiteral("drift_diff"));
  QVERIFY(ctrl.confirmModalAction());
  QCOMPARE(ctrl.selectedAgent().value(QStringLiteral("attachMode")).toString(),
           QStringLiteral("managed"));
  QCOMPARE(ctrl.driftAgentCount(), 0);
}

void StudioViewModelTest::testDisconnectedAndValidationErrorPreserveLocalDraft() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  // Edit local draft
  QVERIFY(ctrl.updateUpstreamField(
      QStringLiteral("local_gemini_web"), QStringLiteral("weight"), 777));
  QCOMPARE(ctrl.dirtyCount(), 1);

  // Server-side validation rejection preserves old rev AND local draft
  personalRaw->setRejectNextPublish(
      QStringLiteral("policy_syntax_error"), 12, QStringLiteral("mock syntax failure"));
  QVERIFY(!ctrl.validateAndApplyChanges());
  QCOMPARE(ctrl.activeRev(), quint64{14});
  QCOMPARE(ctrl.dirtyCount(), 1);
  QVERIFY(ctrl.modalVisible());
  ctrl.closeModal();

  // ControlPlane disconnect shows Disconnected while keeping local draft untouched
  personalRaw->setDisconnected(true, QStringLiteral("lexweird socket closed"));
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/true);
  QVERIFY(!ctrl.connected());
  QVERIFY(ctrl.connectionError().contains(QStringLiteral("lexweird socket closed")));
  QCOMPARE(ctrl.dirtyCount(), 1);
  ctrl.selectUpstream(QStringLiteral("local_gemini_web"));
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("weight")).toInt(), 777);

  // Attempting apply while disconnected keeps draft intact
  QVERIFY(!ctrl.validateAndApplyChanges());
  QVERIFY(!ctrl.connected());
  QCOMPARE(ctrl.dirtyCount(), 1);
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("weight")).toInt(), 777);

  // Reconnect & apply succeeds with preserved draft
  personalRaw->setDisconnected(false);
  QVERIFY(ctrl.validateAndApplyChanges());
  QVERIFY(ctrl.connected());
  QCOMPARE(ctrl.activeRev(), quint64{15});
  QCOMPARE(ctrl.dirtyCount(), 0);
}

void StudioViewModelTest::testWriteOnlyCredentialClipboardImport() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  const QString secretCookie =
      QStringLiteral("__Secure-1PSID=SECRET_TOKEN_VALUE_987654321_XYZ9");
  ctrl.setClipboardCallbacksForTest(
      [&]() { return secretCookie; },
      [](const QString&) {});

  ctrl.selectUpstream(QStringLiteral("external_web2api_high"));
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("health")).toString(),
           QStringLiteral("err"));
  QCOMPARE(ctrl.dirtyCount(), 0);

  QVERIFY(ctrl.importCookieFromClipboard(QStringLiteral("external_web2api_high")));
  // Immediate cf_config credential write MUST NOT mark policy.yaml draft dirty.
  QCOMPARE(ctrl.dirtyCount(), 0);
  const QVariantMap updated = ctrl.selectedUpstream();
  QCOMPARE(updated.value(QStringLiteral("health")).toString(), QStringLiteral("ok"));
  const QString mask = updated.value(QStringLiteral("credMask")).toString();
  QVERIFY(mask.endsWith(QStringLiteral("XYZ9")));
  QVERIFY(!mask.contains(QStringLiteral("SECRET_TOKEN_VALUE")));

  // Edit an unrelated YAML field, then click Discard: YAML edit reverts while
  // committedUpstreams_ retains the persisted credential mask and healthy state.
  QVERIFY(ctrl.updateUpstreamField(
      QStringLiteral("external_web2api_high"), QStringLiteral("weight"), 777));
  QCOMPARE(ctrl.dirtyCount(), 1);
  ctrl.discardChanges();
  QCOMPARE(ctrl.dirtyCount(), 0);
  const QVariantMap afterDiscard = ctrl.selectedUpstream();
  QCOMPARE(afterDiscard.value(QStringLiteral("weight")).toInt(), 90);
  QCOMPARE(afterDiscard.value(QStringLiteral("health")).toString(), QStringLiteral("ok"));
  QCOMPARE(afterDiscard.value(QStringLiteral("credMask")).toString(), mask);
}

void StudioViewModelTest::testYamlQuotingAndBlankHostValidation() {
  // 1. Blank / whitespace-only host MUST be rejected by validateStudioDraftLocally
  //    and StudioController::validateAndApplyChanges without publishing.
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  QVERIFY(ctrl.updateUpstreamField(
      QStringLiteral("local_gemini_web"), QStringLiteral("host"), QStringLiteral("   ")));
  QVERIFY(!ctrl.validateAndApplyChanges());
  QCOMPARE(ctrl.activeRev(), quint64{14});
  QCOMPARE(personalRaw->publishCallCount(), 0);
  QVERIFY(ctrl.modalVisible());
  QCOMPARE(ctrl.modalKind(), QStringLiteral("validation_error"));
  QCOMPARE(ctrl.modalTargetUpstreamId(), QStringLiteral("local_gemini_web"));
  QVERIFY(ctrl.modalCodeBlock().contains(QStringLiteral("host")));
  ctrl.closeModal();

  // 2. User-editable string scalars containing `#` must be quoted by yamlQuote(...)
  //    so policy_loader::strip_inline_comment() never truncates them.
  UpstreamItem up;
  up.id = QStringLiteral("pool#canary");
  up.host = QStringLiteral("gw#1.internal");
  up.port = 8443;
  up.tls = true;
  up.basePathPrefix = QStringLiteral("/v1#beta");
  up.protocol = QStringLiteral("openai_chat");
  up.toolMode = QStringLiteral("native");
  up.tier = QStringLiteral("local_private");
  up.authMode = QStringLiteral("none");
  up.weight = 42;
  up.cooldownSec = 15;
  up.enabled = true;

  AgentRouteItem route;
  route.id = QStringLiteral("zcode");
  route.defaultUpstream = QStringLiteral("pool#canary");
  route.allowedTiers = {QStringLiteral("local_private")};
  route.confidentialMinTier = QStringLiteral("local_private");
  route.overrideModel = QStringLiteral("model#v2");

  const QString yaml = serializePolicyDraftYaml(
      QStringLiteral("127.0.0.1"), 3425, false, true, {up}, {route}, 3);
  QVERIFY(yaml.contains(QStringLiteral("host: \"127.0.0.1\"")));
  QVERIFY(yaml.contains(QStringLiteral("workers: 3")));
  QVERIFY(yaml.contains(QStringLiteral("- id: \"pool#canary\"")));
  QVERIFY(yaml.contains(QStringLiteral("host: \"gw#1.internal\"")));
  QVERIFY(yaml.contains(QStringLiteral("base_path_prefix: \"/v1#beta\"")));
  QVERIFY(yaml.contains(QStringLiteral("default_upstream: \"pool#canary\"")));

  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(yaml.toStdString(), 9);
  QVERIFY2(parsed.ok, parsed.error_message.c_str());
  QCOMPARE(parsed.policy->workers, std::uint32_t{3});
  QCOMPARE(parsed.policy->upstreams.size(), std::size_t{1});
  QCOMPARE(QString::fromStdString(parsed.policy->upstreams[0].id),
           QStringLiteral("pool#canary"));
  QCOMPARE(QString::fromStdString(parsed.policy->upstreams[0].host),
           QStringLiteral("gw#1.internal"));
  QCOMPARE(QString::fromStdString(parsed.policy->upstreams[0].base_path_prefix),
           QStringLiteral("/v1#beta"));
  QCOMPARE(parsed.policy->routes.size(), std::size_t{1});
  QCOMPARE(QString::fromStdString(parsed.policy->routes[0].default_upstream_id),
           QStringLiteral("pool#canary"));
  QCOMPARE(QString::fromStdString(parsed.policy->routes[0].override_model),
           QStringLiteral("model#v2"));
}

void StudioViewModelTest::testDecisionMetroMapAllSixPathsAndRemediationActions() {
  auto assertStationStates = [](const std::vector<MetroStation>& stations,
                                const QStringList& expected) {
    QCOMPARE(static_cast<int>(stations.size()), 6);
    QCOMPARE(expected.size(), 6);
    for (int i = 0; i < 6; ++i) {
      QCOMPARE(stations[static_cast<std::size_t>(i)].step, i + 1);
      QCOMPARE(stations[static_cast<std::size_t>(i)].state, expected[i]);
    }
  };

  // Path 1: 200 OK (clean passthrough, no clamping)
  {
    TrafficTraceItem t;
    t.seq = 101;
    t.policyRev = 14;
    t.allowed = true;
    t.httpStatus = 200;
    t.agent = QStringLiteral("claude");
    t.ingressProto = QStringLiteral("anthropic_messages");
    t.egressProto = QStringLiteral("anthropic_messages");
    t.toolMode = QStringLiteral("native");
    t.effectiveAuthMode = QStringLiteral("replace");
    t.upstreamId = QStringLiteral("anthropic_zdr_prod");
    t.trustTier = QStringLiteral("enterprise_zdr");
    t.modelIn = QStringLiteral("claude-3-7-sonnet");
    t.modelOut = QStringLiteral("claude-3-7-sonnet");
    t.effortIn = QStringLiteral("high");
    t.effortOut = QStringLiteral("high");
    t.gatewayOverheadUs = 110;
    t.ttftMs = 420;
    t.totalMs = 1280;

    const auto stations = buildDecisionMetroMap(t);
    assertStationStates(
        stations, {QStringLiteral("ok"), QStringLiteral("ok"), QStringLiteral("ok"),
                   QStringLiteral("ok"), QStringLiteral("ok"), QStringLiteral("ok")});
    const auto actions = buildRemediationActions(t, false, true, false, false, false);
    QVERIFY(!actions.empty());
    QCOMPARE(actions[0].id, QStringLiteral("probe_upstream"));
    QVERIFY(actions[0].enabled);
  }

  // Path 2: 429 Same-Tier Failover (with effort clamping xhigh -> high)
  {
    TrafficTraceItem t;
    t.seq = 102;
    t.policyRev = 14;
    t.allowed = true;
    t.httpStatus = 200;
    t.agent = QStringLiteral("claude");
    t.ingressProto = QStringLiteral("anthropic_messages");
    t.egressProto = QStringLiteral("openai_chat");
    t.upstreamId = QStringLiteral("openai_zdr_backup");
    t.trustTier = QStringLiteral("enterprise_zdr");
    t.failedOver = true;
    t.sameTierFailover = true;
    t.failoverFromUpstream = QStringLiteral("anthropic_zdr_prod");
    t.modelIn = QStringLiteral("claude-3-7-sonnet");
    t.modelOut = QStringLiteral("o3-mini-zdr");
    t.effortIn = QStringLiteral("xhigh");
    t.effortOut = QStringLiteral("high");
    t.gatewayOverheadUs = 168;
    t.ttftMs = 920;
    t.totalMs = 3140;

    const auto stations = buildDecisionMetroMap(t);
    assertStationStates(
        stations, {QStringLiteral("ok"), QStringLiteral("ok"), QStringLiteral("warn"),
                   QStringLiteral("warn"), QStringLiteral("ok"), QStringLiteral("ok")});
    QVERIFY(stations[2].description.contains(QStringLiteral("anthropic_zdr_prod")));
    QVERIFY(stations[2].description.contains(QStringLiteral("openai_zdr_backup")));

    const auto actions = buildRemediationActions(t, false, true, false, false, false);
    QCOMPARE(static_cast<int>(actions.size()), 2);
    QCOMPARE(actions[0].id, QStringLiteral("jump_pool_weight"));
    QCOMPARE(actions[0].targetUpstreamId, QStringLiteral("anthropic_zdr_prod"));
    QCOMPARE(actions[1].id, QStringLiteral("probe_upstream"));
    QCOMPARE(actions[1].targetUpstreamId, QStringLiteral("openai_zdr_backup"));
  }

  // Path 3: 400 confidential_blocked_cross_tier — MUST stop RED at Station 3,
  // with Stations 4/5/6 strictly 'skip' (zero bytes sent to upstream).
  {
    TrafficTraceItem t;
    t.seq = 103;
    t.policyRev = 14;
    t.allowed = false;
    t.rejectHttpStatus = 400;
    t.httpStatus = 400;
    t.rejectCode = QStringLiteral("confidential_blocked_cross_tier");
    t.blockedCrossTier = true;
    t.confidentialRuleKind = QStringLiteral("env_prod");
    t.agent = QStringLiteral("claude");
    t.upstreamId = QStringLiteral("personal_claude_max");
    t.trustTier = QStringLiteral("personal_paid");
    t.gatewayOverheadUs = 132;

    const auto stations = buildDecisionMetroMap(t);
    assertStationStates(
        stations, {QStringLiteral("ok"), QStringLiteral("warn"), QStringLiteral("err"),
                   QStringLiteral("skip"), QStringLiteral("skip"), QStringLiteral("skip")});
    QVERIFY(stations[5].tag.contains(QStringLiteral("0 Bytes")));

    const auto actionsPersonal = buildRemediationActions(t, false, true, false, false, false);
    QCOMPARE(static_cast<int>(actionsPersonal.size()), 2);
    QCOMPARE(actionsPersonal[0].id, QStringLiteral("enable_audit_only_15m"));
    QVERIFY(actionsPersonal[0].enabled);
    QVERIFY(!actionsPersonal[0].locked);
    QCOMPARE(actionsPersonal[1].id, QStringLiteral("jump_agent_route"));
    QCOMPARE(actionsPersonal[1].targetAgentId, QStringLiteral("claude"));

    const auto actionsEnt = buildRemediationActions(t, true, true, false, true, false);
    QCOMPARE(actionsEnt[0].id, QStringLiteral("enable_audit_only_15m"));
    QVERIFY(actionsEnt[0].locked);
    QVERIFY(!actionsEnt[0].enabled);
  }

  // Path 4: 403 dns_rebinding_blocked — MUST stop RED at Station 2, Stations 3..6 'skip'.
  {
    TrafficTraceItem t;
    t.seq = 104;
    t.policyRev = 14;
    t.allowed = false;
    t.rejectHttpStatus = 403;
    t.httpStatus = 403;
    t.rejectCode = QStringLiteral("dns_rebinding_blocked");
    t.agent = QStringLiteral("gemini");
    t.gatewayOverheadUs = 41;

    const auto stations = buildDecisionMetroMap(t);
    assertStationStates(
        stations, {QStringLiteral("ok"), QStringLiteral("err"), QStringLiteral("skip"),
                   QStringLiteral("skip"), QStringLiteral("skip"), QStringLiteral("skip")});
    const auto actions = buildRemediationActions(t, false, true, false, false, false);
    QCOMPARE(static_cast<int>(actions.size()), 1);
    QCOMPARE(actions[0].id, QStringLiteral("jump_agent_route"));
  }

  // Path 5: 503 gateway_killed — MUST stop RED at Station 2, Stations 3..6 'skip'.
  {
    TrafficTraceItem t;
    t.seq = 105;
    t.policyRev = 14;
    t.allowed = false;
    t.rejectHttpStatus = 503;
    t.httpStatus = 503;
    t.rejectCode = QStringLiteral("gateway_killed");
    t.agent = QStringLiteral("claude");
    t.gatewayOverheadUs = 19;

    const auto stations = buildDecisionMetroMap(t);
    assertStationStates(
        stations, {QStringLiteral("ok"), QStringLiteral("err"), QStringLiteral("skip"),
                   QStringLiteral("skip"), QStringLiteral("skip"), QStringLiteral("skip")});
    const auto actions = buildRemediationActions(t, false, true, false, false, false);
    QCOMPARE(static_cast<int>(actions.size()), 1);
    QCOMPARE(actions[0].id, QStringLiteral("resume_gateway"));
  }

  // Path 6: Audit-Only — allowed=true, auditLoggedConfidential=true -> Stations 2 & 3 'warn', 6 'ok'.
  {
    TrafficTraceItem t;
    t.seq = 106;
    t.policyRev = 13;
    t.allowed = true;
    t.httpStatus = 200;
    t.auditLoggedConfidential = true;
    t.confidentialRuleKind = QStringLiteral("protected_path");
    t.agent = QStringLiteral("claude");
    t.upstreamId = QStringLiteral("personal_claude_max");
    t.trustTier = QStringLiteral("personal_paid");
    t.modelIn = QStringLiteral("claude-3-7-sonnet");
    t.modelOut = QStringLiteral("claude-3-7-sonnet");
    t.effortIn = QStringLiteral("medium");
    t.effortOut = QStringLiteral("medium");
    t.gatewayOverheadUs = 138;
    t.ttftMs = 1350;
    t.totalMs = 4120;

    const auto stations = buildDecisionMetroMap(t);
    assertStationStates(
        stations, {QStringLiteral("ok"), QStringLiteral("warn"), QStringLiteral("warn"),
                   QStringLiteral("ok"), QStringLiteral("ok"), QStringLiteral("ok")});
    const auto actions = buildRemediationActions(t, false, true, true, false, false);
    QCOMPARE(static_cast<int>(actions.size()), 2);
    QCOMPARE(actions[0].id, QStringLiteral("disable_audit_only"));
    QCOMPARE(actions[1].id, QStringLiteral("jump_agent_route"));
  }

  // End-to-end remediation execution through StudioController + TrafficViewModel
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));
  TrafficViewModel* vm = ctrl.trafficViewModel();
  QVERIFY(vm != nullptr);

  // Selected initial trace is seq 9842 (400 confidential_blocked_cross_tier)
  QCOMPARE(vm->selectedSeq(), quint64{9842});
  QCOMPARE(vm->metroStations().size(), 6);
  QCOMPARE(vm->metroStations()[2].toMap().value(QStringLiteral("state")).toString(),
           QStringLiteral("err"));
  QCOMPARE(vm->metroStations()[3].toMap().value(QStringLiteral("state")).toString(),
           QStringLiteral("skip"));

  // One-click Audit-Only 15m in Personal mode succeeds
  QVERIFY(vm->executeRemediationAction(QStringLiteral("enable_audit_only_15m")));
  QVERIFY(ctrl.auditOnly());
  QCOMPARE(ctrl.activeRev(), quint64{15});

  // One-click jump to Claude route navigates to Agents page & selects claude
  QVERIFY(vm->executeRemediationAction(QStringLiteral("jump_agent_route")));
  QCOMPARE(ctrl.activePage(), QStringLiteral("agents"));
  QCOMPARE(ctrl.selectedAgentId(), QStringLiteral("claude"));

  // Select 429 Failover trace (seq 9841) -> jump_pool_weight navigates to anthropic_zdr_prod
  ctrl.setActivePage(QStringLiteral("traffic"));
  vm->selectTraceBySeq(9841);
  QVERIFY(vm->executeRemediationAction(QStringLiteral("jump_pool_weight")));
  QCOMPARE(ctrl.activePage(), QStringLiteral("pools"));
  QCOMPARE(ctrl.selectedUpstreamId(), QStringLiteral("anthropic_zdr_prod"));
}

void StudioViewModelTest::testTrafficRingBuffer2000CapAndThrottleBatching() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));
  TrafficViewModel* vm = ctrl.trafficViewModel();
  QVERIFY(vm != nullptr);
  QCOMPARE(vm->maxBufferCapacity(), 2000);

  const int flushesBefore = vm->coalescedFlushCount();
  const int initialBuffered = vm->bufferedCount();
  QVERIFY(initialBuffered > 0);

  // Enqueue 5 rapid bursts totaling 2,350 traces (seq 10001..12350).
  // The 100ms coalescing throttle MUST batch all 5 bursts into 1 flush and
  // strictly cap the in-memory ring buffer at 2,000 entries (evicting oldest).
  for (int burst = 0; burst < 5; ++burst) {
    std::vector<TrafficTraceItem> batch;
    batch.reserve(470);
    for (int i = 0; i < 470; ++i) {
      TrafficTraceItem t;
      t.seq = static_cast<quint64>(10001 + burst * 470 + i);
      t.timestampUnixMs = 1798807000000LL + static_cast<qint64>(t.seq);
      t.policyRev = 14;
      t.allowed = true;
      t.httpStatus = 200;
      t.agent = QStringLiteral("zcode");
      t.upstreamId = QStringLiteral("local_gemini_web");
      t.trustTier = QStringLiteral("web_session_sidecar");
      t.gatewayOverheadUs = 120;
      t.ttftMs = 300;
      t.totalMs = 900;
      batch.push_back(std::move(t));
    }
    vm->enqueueIncomingTraces(std::move(batch));
  }

  // Immediately after enqueue (before 100ms timer fires), buffer is still unchanged.
  QCOMPARE(vm->coalescedFlushCount(), flushesBefore);
  QCOMPARE(vm->bufferedCount(), initialBuffered);

  // Wait for the single 100ms coalescing frame flush.
  QTRY_COMPARE_WITH_TIMEOUT(vm->coalescedFlushCount(), flushesBefore + 1, 1000);
  QCOMPARE(vm->bufferedCount(), 2000);
  QCOMPARE(vm->ringBuffer().size(), std::size_t{2000});
  QCOMPARE(vm->ringBuffer().front().seq, quint64{12350});
  QCOMPARE(vm->ringBuffer().back().seq, quint64{10351});
}

void StudioViewModelTest::testTrafficFiltersSessionGroupingAndEnterpriseAuditOnlyLock() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));
  TrafficViewModel* vm = ctrl.trafficViewModel();
  QVERIFY(vm != nullptr);

  // Initial demo fixture has 7 traces (including 1 synthetic self-test: seq 9836).
  QCOMPARE(vm->visibleTraceCount(), 7);
  QCOMPARE(vm->blockedCount(), 3);  // 9842, 9838, 9836

  // Hide synthetic self-test toggle removes seq 9836.
  vm->setHideSynthetic(true);
  QCOMPARE(vm->visibleTraceCount(), 6);
  QCOMPARE(vm->blockedCount(), 2);

  // Quick filter pills: blocked / failover_429 / confidential / slow (>2s)
  vm->setStatusFilter(QStringLiteral("blocked"));
  QCOMPARE(vm->visibleTraceCount(), 2);  // 9842, 9838

  vm->setStatusFilter(QStringLiteral("failover_429"));
  QCOMPARE(vm->visibleTraceCount(), 1);  // 9841

  vm->setStatusFilter(QStringLiteral("confidential"));
  QCOMPARE(vm->visibleTraceCount(), 5);  // 9842(env_prod), 9841(vault x2), 9840(vault x1), 9839(comment), 9837(audit+vault)

  vm->setStatusFilter(QStringLiteral("slow"));
  QCOMPARE(vm->visibleTraceCount(), 3);  // 9841(3140ms), 9840(2890ms), 9837(4120ms)

  // Agent filter combined with status=all
  vm->setStatusFilter(QStringLiteral("all"));
  vm->setAgentFilter(QStringLiteral("claude"));
  QCOMPARE(vm->visibleTraceCount(), 3);  // 9842, 9841, 9837

  // Session grouping & collapse/expand
  vm->setAgentFilter(QStringLiteral("all"));
  vm->setGroupBySession(true);
  // 6 non-synthetic traces across 4 sessions: sess_claude_01(3), sess_zcode_02(1), sess_codex_03(1), sess_gemini_04(1)
  QCOMPARE(vm->sessionCount(), 4);
  QCOMPARE(vm->visibleRowCount(), 4 + 6);
  const QVariantList summaries = vm->sessionSummaries();
  QCOMPARE(summaries.size(), 4);
  QCOMPARE(summaries[0].toMap().value(QStringLiteral("sessionId")).toString(),
           QStringLiteral("sess_claude_01"));
  QCOMPARE(summaries[0].toMap().value(QStringLiteral("turnCount")).toInt(), 3);
  QCOMPARE(summaries[0].toMap().value(QStringLiteral("blockedCount")).toInt(), 1);

  // Collapse sess_claude_01 hides its 3 child rows while keeping header
  vm->toggleSessionCollapsed(QStringLiteral("sess_claude_01"));
  QCOMPARE(vm->visibleRowCount(), 4 + 3);
  // Expand restores all rows
  vm->toggleSessionCollapsed(QStringLiteral("sess_claude_01"));
  QCOMPARE(vm->visibleRowCount(), 4 + 6);

  // Enterprise · Managed mode locks Audit-Only strictly (write-protected)
  ctrl.switchMode(QStringLiteral("enterprise"));
  QVERIFY(ctrl.enterpriseMode());
  QVERIFY(ctrl.auditOnlyLocked());
  QCOMPARE(ctrl.fieldLockState(QStringLiteral("audit_only")), QStringLiteral("locked"));
  QVERIFY(!ctrl.setAuditOnlyMode(true, 15));
  QVERIFY(!ctrl.auditOnly());

  // Selected 400 block trace MUST mark Audit-Only button locked & disabled
  vm->selectTraceBySeq(9842);
  const QVariantList entActions = vm->remediationActions();
  QVERIFY(!entActions.isEmpty());
  const QVariantMap auditBtn = entActions[0].toMap();
  QCOMPARE(auditBtn.value(QStringLiteral("id")).toString(),
           QStringLiteral("enable_audit_only_15m"));
  QVERIFY(auditBtn.value(QStringLiteral("locked")).toBool());
  QVERIFY(!auditBtn.value(QStringLiteral("enabled")).toBool());
  QVERIFY(!vm->executeRemediationAction(QStringLiteral("enable_audit_only_15m")));
  QVERIFY(!ctrl.auditOnly());
}

void StudioViewModelTest::testTrafficDisconnectPreservesOfflineSnapshotAndLocalDraft() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));
  TrafficViewModel* vm = ctrl.trafficViewModel();
  QVERIFY(vm != nullptr);

  const int preDisconnectCount = vm->bufferedCount();
  QVERIFY(preDisconnectCount >= 6);

  // Edit an unpublished local policy draft
  QVERIFY(ctrl.updateUpstreamField(
      QStringLiteral("local_gemini_web"), QStringLiteral("weight"), 888));
  QCOMPARE(ctrl.dirtyCount(), 1);

  // Simulate lexweird disconnect
  personalRaw->setDisconnected(true, QStringLiteral("lexweird UDS socket closed"));
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/true);
  vm->refreshTraffic(/*clearExisting=*/false);

  // Offline snapshot preserves all fetched traces & metro map readability
  QVERIFY(!ctrl.connected());
  QVERIFY(vm->offlineSnapshot());
  QCOMPARE(vm->bufferedCount(), preDisconnectCount);
  QVERIFY(vm->visibleTraceCount() > 0);
  QCOMPARE(vm->metroStations().size(), 6);

  // Every remediation action MUST automatically disable in offline snapshot state
  const QVariantList offlineActions = vm->remediationActions();
  QVERIFY(!offlineActions.isEmpty());
  for (const QVariant& av : offlineActions) {
    QVERIFY(!av.toMap().value(QStringLiteral("enabled")).toBool());
  }
  QVERIFY(!vm->executeRemediationAction(QStringLiteral("enable_audit_only_15m")));
  QVERIFY(!vm->executeRemediationAction(QStringLiteral("jump_agent_route")));

  // Unpublished local policy draft MUST remain completely intact
  QCOMPARE(ctrl.dirtyCount(), 1);
  ctrl.selectUpstream(QStringLiteral("local_gemini_web"));
  QCOMPARE(ctrl.selectedUpstream().value(QStringLiteral("weight")).toInt(), 888);
}

void StudioViewModelTest::testTrayPulseControllerStateAndActions() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));
  StudioTrayController tray(&ctrl, ctrl.trafficViewModel());

  // Initial Personal state: active tier is enterprise_zdr (newest allowed trace 9841)
  QCOMPARE(tray.pulseState(), QStringLiteral("running"));
  QCOMPARE(tray.activeTrustTier(), QStringLiteral("enterprise_zdr"));
  QCOMPARE(tray.pulseColorHex(), QStringLiteral("#60a5fa"));
  QVERIFY(tray.latestBlockSummary().contains(QStringLiteral("confidential_blocked_cross_tier")));
  QVERIFY(tray.killSwitchEnabled());
  QVERIFY(tray.auditOnlyActionEnabled());
  QVERIFY(tray.auditOnlyAction() != nullptr);
  QVERIFY(tray.auditOnlyAction()->isEnabled());
  QVERIFY(tray.killSwitchAction() != nullptr);
  QVERIFY(tray.killSwitchAction()->isEnabled());

  // Toggle Audit-Only via tray controller while keeping an unpublished draft intact
  QVERIFY(ctrl.updateUpstreamField(
      QStringLiteral("local_gemini_web"), QStringLiteral("weight"), 555));
  QCOMPARE(ctrl.dirtyCount(), 1);
  QVERIFY(tray.triggerAuditOnlyToggle());
  QVERIFY(ctrl.auditOnly());
  QCOMPARE(tray.pulseState(), QStringLiteral("audit_only"));
  QCOMPARE(tray.pulseColorHex(), QStringLiteral("#fbbf24"));
  QCOMPARE(ctrl.dirtyCount(), 1);  // Unsaved draft preserved

  // 1-second Kill Switch via tray controller
  QVERIFY(tray.triggerKillSwitch());
  QVERIFY(ctrl.killSwitchActive());
  QCOMPARE(tray.pulseState(), QStringLiteral("killed"));
  QCOMPARE(tray.pulseColorHex(), QStringLiteral("#f87171"));
  QVERIFY(tray.triggerKillSwitch());
  QVERIFY(!ctrl.killSwitchActive());

  // Enterprise mode disables Audit-Only action in native QMenu and rejects trigger
  ctrl.switchMode(QStringLiteral("enterprise"));
  QVERIFY(tray.auditOnlyLocked());
  QVERIFY(!tray.auditOnlyActionEnabled());
  QVERIFY(!tray.auditOnlyAction()->isEnabled());
  QVERIFY(!tray.triggerAuditOnlyToggle());
  QVERIFY(!ctrl.auditOnly());

  // Disconnect disables both Kill Switch and Audit-Only actions
  ctrl.switchMode(QStringLiteral("personal"));
  personalRaw->setDisconnected(true, QStringLiteral("daemon stopped"));
  ctrl.refreshFromControlPlane(true);
  QCOMPARE(tray.pulseState(), QStringLiteral("disconnected"));
  QVERIFY(!tray.killSwitchEnabled());
  QVERIFY(!tray.killSwitchAction()->isEnabled());
  QVERIFY(!tray.auditOnlyActionEnabled());
  QVERIFY(!tray.auditOnlyAction()->isEnabled());
}

void StudioViewModelTest::testRealLocalUdsClientLoopbackRoundTrip() {
  QTemporaryDir tmpDir;
  QVERIFY(tmpDir.isValid());
  const QString sockPath = tmpDir.filePath(QStringLiteral("ctl.sock"));
  const QString tokPath = tmpDir.filePath(QStringLiteral("ctl.token"));

  // 1. Missing socket -> clean Disconnected snapshot (never crashes)
  {
    LocalUdsControlPlaneClient offlineClient(sockPath, tokPath, 300);
    const ControlPlaneSnapshot snap = offlineClient.fetchSnapshot();
    QVERIFY(!snap.connected);
    QVERIFY(!snap.errorMessage.isEmpty());
  }

  // 2. Write 0600 session token and launch deterministic local UDS server backed
  //    by a REAL parsed lexweir::policy::RuntimeGatewayPolicy.
  const QString expectedToken = QStringLiteral("0123456789abcdef0123456789abcdef");
  {
    QFile tf(tokPath);
    QVERIFY(tf.open(QIODevice::WriteOnly));
    tf.write(expectedToken.toUtf8());
    tf.close();
  }

  const std::string initialPolicyYaml =
      "no_cross_tier_failover: true\n"
      "audit_only: false\n"
      "listen:\n"
      "  host: \"127.0.0.1\"\n"
      "  port: 3425\n"
      "  workers: 3\n"
      "upstreams:\n"
      "  - id: \"corp_private\"\n"
      "    host: \"10.88.0.7\"\n"
      "    port: 8001\n"
      "    tls: false\n"
      "    base_path_prefix: \"/internal/v1\"\n"
      "    protocol: openai_chat\n"
      "    tool_mode: native\n"
      "    trust_tier: local_private\n"
      "    auth_mode: none\n"
      "    weight: 120\n"
      "    cooldown_sec: 15\n"
      "  - id: \"anth_prod\"\n"
      "    host: \"api.anthropic.com\"\n"
      "    port: 443\n"
      "    tls: true\n"
      "    base_path_prefix: \"/v1\"\n"
      "    protocol: anthropic_messages\n"
      "    tool_mode: native\n"
      "    trust_tier: enterprise_zdr\n"
      "    auth_mode: replace\n"
      "    weight: 100\n"
      "    cooldown_sec: 45\n"
      "  - id: \"custom_web2api\"\n"
      "    plugin: \"gemini-web\"\n"
      "    host: \"127.0.0.1\"\n"
      "    port: 8888\n"
      "    tls: false\n"
      "    base_path_prefix: \"/v1\"\n"
      "    protocol: openai_chat\n"
      "    tool_mode: xml_shim\n"
      "    trust_tier: web_session_sidecar\n"
      "    auth_mode: replace\n"
      "    weight: 50\n"
      "    cooldown_sec: 30\n"
      "routes:\n"
      "  - agent: zcode\n"
      "    default_upstream: \"custom_web2api\"\n"
      "    allowed_tiers: [local_private, web_session_sidecar]\n"
      "    confidential_min_tier: local_private\n"
      "    override_model: \"gemini-2.5-pro\"\n"
      "    reasoning_override_model: \"gemini-2.5-pro-thinking\"\n"
      "    reasoning_model_suffix: \"@think=high\"\n"
      "    reasoning_effort_max: high\n"
      "  - agent: claude\n"
      "    default_upstream: \"anth_prod\"\n"
      "    allowed_tiers: [local_private, enterprise_zdr]\n"
      "    confidential_min_tier: enterprise_zdr\n";

  auto initParsed = lexweir::policy::parse_gateway_policy_yaml(initialPolicyYaml, 7);
  QVERIFY2(initParsed.ok, initParsed.error_message.c_str());
  std::shared_ptr<const lexweir::policy::RuntimeGatewayPolicy> activePolicy =
      initParsed.policy;

  auto protoLabel = [](lexweir::policy::WireProto p) -> QString {
    switch (p) {
      case lexweir::policy::WireProto::kAnthropicMessages:
        return QStringLiteral("anthropic_messages");
      case lexweir::policy::WireProto::kOpenAiChat:
        return QStringLiteral("openai_chat");
      case lexweir::policy::WireProto::kOpenAiResponses:
        return QStringLiteral("openai_responses");
      case lexweir::policy::WireProto::kGeminiGenerate:
        return QStringLiteral("gemini_generate");
    }
    return QStringLiteral("openai_chat");
  };
  auto toolModeLabel = [](lexweir::policy::UpstreamToolMode m) -> QString {
    return m == lexweir::policy::UpstreamToolMode::kXmlShim
               ? QStringLiteral("xml_shim")
               : QStringLiteral("native");
  };
  auto authModeLabel = [](lexweir::policy::UpstreamAuthMode m) -> QString {
    if (m == lexweir::policy::UpstreamAuthMode::kReplace) {
      return QStringLiteral("replace");
    }
    if (m == lexweir::policy::UpstreamAuthMode::kNone) {
      return QStringLiteral("none");
    }
    return QStringLiteral("passthrough");
  };
  auto routeAgentLabel = [](lexweir::policy::AgentId id) -> QString {
    if (id == lexweir::policy::AgentId::kOpenAiGeneric) {
      return QStringLiteral("default");
    }
    const auto sv = lexweir::policy::agent_id_label(id);
    return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
  };

  QLocalServer server;
  QLocalServer::removeServer(sockPath);
  QVERIFY(server.listen(sockPath));

  quint64 mockRev = 7;
  bool mockKill = false;
  bool simulatePartialProjection = false;
  QString lastServerPublishedYaml;

  QObject::connect(&server, &QLocalServer::newConnection, [&]() {
    QLocalSocket* conn = server.nextPendingConnection();
    if (!conn) return;
    QObject::connect(conn, &QLocalSocket::readyRead, [&, conn]() {
      const QByteArray raw = conn->readLine().trimmed();
      if (raw.isEmpty()) return;
      const QJsonObject req = QJsonDocument::fromJson(raw).object();
      QJsonObject resp;
      resp.insert(QStringLiteral("protocol_version"), 1);
      if (req.value(QStringLiteral("token")).toString() != expectedToken) {
        resp.insert(QStringLiteral("ok"), false);
        resp.insert(QStringLiteral("error_code"), QStringLiteral("unauthorized"));
        resp.insert(QStringLiteral("error_message"), QStringLiteral("bad token"));
      } else {
        const QString op = req.value(QStringLiteral("op")).toString();
        resp.insert(QStringLiteral("ok"), true);
        resp.insert(QStringLiteral("error_code"), QStringLiteral("ok"));
        if (op == QLatin1String("status_query")) {
          resp.insert(QStringLiteral("gateway_running"), true);
          resp.insert(QStringLiteral("kill_switch_active"), mockKill);
          resp.insert(QStringLiteral("audit_only"), activePolicy->audit_only);
          resp.insert(QStringLiteral("no_cross_tier_failover"),
                      activePolicy->no_cross_tier_failover);
          resp.insert(QStringLiteral("active_rev"), static_cast<qint64>(mockRev));
          resp.insert(QStringLiteral("listen_host"),
                      QString::fromStdString(activePolicy->listen_host));
          resp.insert(QStringLiteral("listen_port"),
                      static_cast<int>(activePolicy->listen_port));
          resp.insert(QStringLiteral("listen_workers"),
                      static_cast<int>(activePolicy->workers));

          QJsonArray upsArr;
          for (const auto& u : activePolicy->upstreams) {
            QJsonObject up;
            up.insert(QStringLiteral("id"), QString::fromStdString(u.id));
            if (!simulatePartialProjection) {
              up.insert(QStringLiteral("host"), QString::fromStdString(u.host));
              up.insert(QStringLiteral("port"), static_cast<int>(u.port));
              up.insert(QStringLiteral("tls"), u.tls);
              up.insert(QStringLiteral("base_path_prefix"),
                        QString::fromStdString(u.base_path_prefix));
              up.insert(QStringLiteral("plugin"),
                        QString::fromStdString(u.managed_plugin));
              up.insert(QStringLiteral("protocol"), protoLabel(u.protocol));
              up.insert(QStringLiteral("tool_mode"), toolModeLabel(u.tool_mode));
              up.insert(QStringLiteral("auth_mode"), authModeLabel(u.auth_mode));
            }
            const auto tierSv = lexweir::policy::trust_tier_label(u.trust_tier);
            up.insert(QStringLiteral("trust_tier"),
                      QString::fromUtf8(tierSv.data(), static_cast<int>(tierSv.size())));
            up.insert(QStringLiteral("weight"), static_cast<int>(u.weight));
            up.insert(QStringLiteral("cooldown_sec"), static_cast<int>(u.cooldown_sec));
            up.insert(QStringLiteral("in_cooldown"), false);
            up.insert(QStringLiteral("cooldown_remaining_ms"), 0);
            upsArr.append(up);
          }
          resp.insert(QStringLiteral("upstreams"), upsArr);

          if (!simulatePartialProjection) {
            QJsonArray routesArr;
            static constexpr lexweir::policy::UpstreamTrustTier kTiers[4] = {
                lexweir::policy::UpstreamTrustTier::kLocalPrivate,
                lexweir::policy::UpstreamTrustTier::kEnterpriseZdr,
                lexweir::policy::UpstreamTrustTier::kPersonalPaid,
                lexweir::policy::UpstreamTrustTier::kWebSessionSidecar,
            };
            for (const auto& r : activePolicy->routes) {
              QJsonObject ro;
              ro.insert(QStringLiteral("agent"), routeAgentLabel(r.agent));
              ro.insert(QStringLiteral("default_upstream"),
                        QString::fromStdString(r.default_upstream_id));
              QJsonArray tiersArr;
              for (auto t : kTiers) {
                if (lexweir::policy::trust_tier_in_mask(t, r.allowed_tiers_mask)) {
                  const auto sv = lexweir::policy::trust_tier_label(t);
                  tiersArr.append(
                      QString::fromUtf8(sv.data(), static_cast<int>(sv.size())));
                }
              }
              ro.insert(QStringLiteral("allowed_tiers"), tiersArr);
              const auto confSv =
                  lexweir::policy::trust_tier_label(r.confidential_min_tier);
              ro.insert(QStringLiteral("confidential_min_tier"),
                        QString::fromUtf8(confSv.data(), static_cast<int>(confSv.size())));
              ro.insert(QStringLiteral("override_model"),
                        QString::fromStdString(r.override_model));
              ro.insert(QStringLiteral("reasoning_override_model"),
                        QString::fromStdString(r.reasoning_override_model));
              ro.insert(QStringLiteral("reasoning_model_suffix"),
                        QString::fromStdString(r.reasoning_model_suffix));
              ro.insert(QStringLiteral("reasoning_effort_max"),
                        QString::fromStdString(r.reasoning_effort_max));
              routesArr.append(ro);
            }
            resp.insert(QStringLiteral("routes"), routesArr);
          }
          resp.insert(QStringLiteral("field_permissions"), QJsonArray{});
        } else if (op == QLatin1String("list_credentials")) {
          resp.insert(QStringLiteral("credentials"), QJsonArray{});
        } else if (op == QLatin1String("agent_hosting_status")) {
          resp.insert(QStringLiteral("state"), QStringLiteral("unmanaged"));
          resp.insert(QStringLiteral("target_path"), QStringLiteral("~/.claude/settings.json"));
          resp.insert(QStringLiteral("original_sha256"), QString());
        } else if (op == QLatin1String("set_kill_switch")) {
          mockKill = req.value(QStringLiteral("active")).toBool();
          resp.insert(QStringLiteral("active"), mockKill);
          resp.insert(QStringLiteral("active_rev"), static_cast<qint64>(mockRev));
        } else if (op == QLatin1String("publish_policy")) {
          const QString yaml = req.value(QStringLiteral("yaml_text")).toString();
          const auto parsed = lexweir::policy::parse_gateway_policy_yaml(
              yaml.toStdString(), mockRev + 1);
          if (!parsed.ok) {
            resp.insert(QStringLiteral("ok"), false);
            resp.insert(QStringLiteral("error_code"), QStringLiteral("policy_syntax_error"));
            resp.insert(QStringLiteral("error_line"), static_cast<int>(parsed.error_line));
            resp.insert(QStringLiteral("error_message"),
                        QString::fromStdString(parsed.error_message));
            resp.insert(QStringLiteral("previous_rev"), static_cast<qint64>(mockRev));
            resp.insert(QStringLiteral("published_rev"), static_cast<qint64>(mockRev));
          } else {
            lastServerPublishedYaml = yaml;
            activePolicy = parsed.policy;
            ++mockRev;
            resp.insert(QStringLiteral("previous_rev"), static_cast<qint64>(mockRev - 1));
            resp.insert(QStringLiteral("published_rev"), static_cast<qint64>(mockRev));
          }
        } else if (op == QLatin1String("probe_upstream")) {
          resp.insert(QStringLiteral("reachable"), true);
          resp.insert(QStringLiteral("latency_ms"), 41);
          resp.insert(QStringLiteral("http_status"), 200);
          resp.insert(QStringLiteral("detail"), QStringLiteral("200 OK"));
        } else if (op == QLatin1String("query_traffic_list")) {
          QJsonArray items;
          QJsonObject t1;
          t1.insert(QStringLiteral("seq"), 502);
          t1.insert(QStringLiteral("timestamp_unix_ms"), qint64{1798806108312LL});
          t1.insert(QStringLiteral("policy_rev"), static_cast<qint64>(mockRev));
          t1.insert(QStringLiteral("allowed"), false);
          t1.insert(QStringLiteral("reject_http_status"), 400);
          t1.insert(QStringLiteral("reject_code"), QStringLiteral("confidential_blocked_cross_tier"));
          t1.insert(QStringLiteral("audit_logged_confidential"), false);
          t1.insert(QStringLiteral("agent"), QStringLiteral("claude"));
          t1.insert(QStringLiteral("ingress_proto"), QStringLiteral("anthropic_messages"));
          t1.insert(QStringLiteral("egress_proto"), QStringLiteral("anthropic_messages"));
          t1.insert(QStringLiteral("tool_mode"), QStringLiteral("native"));
          t1.insert(QStringLiteral("effective_auth_mode"), QStringLiteral("replace"));
          t1.insert(QStringLiteral("strip_client_credentials"), true);
          t1.insert(QStringLiteral("stripped_subpath"), QStringLiteral("/v1/messages"));
          t1.insert(QStringLiteral("forwarded_target"), QStringLiteral("/agent/claude/v1/messages"));
          t1.insert(QStringLiteral("upstream_id"), QStringLiteral("custom_web2api"));
          t1.insert(QStringLiteral("trust_tier"), QStringLiteral("web_session_sidecar"));
          t1.insert(QStringLiteral("failed_over"), false);
          t1.insert(QStringLiteral("same_tier_failover"), false);
          t1.insert(QStringLiteral("failover_from_upstream"), QString());
          t1.insert(QStringLiteral("blocked_cross_tier"), true);
          t1.insert(QStringLiteral("http_status"), 400);
          t1.insert(QStringLiteral("model_in"), QStringLiteral("claude-3-7-sonnet"));
          t1.insert(QStringLiteral("model_out"), QStringLiteral("claude-3-7-sonnet"));
          t1.insert(QStringLiteral("effort_in"), QStringLiteral("high"));
          t1.insert(QStringLiteral("effort_out"), QStringLiteral("high"));
          t1.insert(QStringLiteral("stripped_headers"),
                    QJsonArray{QStringLiteral("x-api-key"), QStringLiteral("Authorization: SECRET_DROP_ME")});
          t1.insert(QStringLiteral("confidential_rule_kind"), QStringLiteral("env_prod"));
          t1.insert(QStringLiteral("synthetic_self_test"), false);
          t1.insert(QStringLiteral("gateway_overhead_us"), 124);
          t1.insert(QStringLiteral("ttft_ms"), 0);
          t1.insert(QStringLiteral("total_ms"), 0);
          items.append(t1);

          resp.insert(QStringLiteral("active_rev"), static_cast<qint64>(mockRev));
          resp.insert(QStringLiteral("total_matched"), 1);
          resp.insert(QStringLiteral("next_after_seq"), 502);
          resp.insert(QStringLiteral("has_more"), false);
          resp.insert(QStringLiteral("dropped_trace_count"), 0);
          resp.insert(QStringLiteral("items"), items);
        }
      }
      conn->write(QJsonDocument(resp).toJson(QJsonDocument::Compact) + '\n');
      conn->flush();
    });
  });

  // 3. End-to-end StudioController + LocalUdsControlPlaneClient round-trip:
  //    fetchSnapshot -> single-field edit (weight 50 -> 75) -> validateAndApplyChanges()
  //    -> server parses YAML with real parse_gateway_policy_yaml -> verify 0 clobbering!
  bool initialConnected = false;
  int hydratedUpstreams = 0;
  int hydratedAgents = 0;
  int hydratedWorkers = 0;
  bool editOk = false;
  bool applyOk = false;
  quint64 revAfterApply = 0;
  bool killToggled = false;
  bool probeOk = false;
  TrafficQueryOutcome udsTraffic;
  ControlPlaneSnapshot partialSnap;

  QThread worker;
  QEventLoop doneLoop;
  QObject::connect(&worker, &QThread::started, [&]() {
    auto personal = std::make_unique<LocalUdsControlPlaneClient>(sockPath, tokPath, 1500);
    auto enterprise =
        std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
    StudioController ctrl(std::move(personal), std::move(enterprise));

    initialConnected = ctrl.connected();
    hydratedUpstreams = ctrl.upstreamCount();
    hydratedAgents = static_cast<int>(ctrl.agents().size());
    hydratedWorkers = ctrl.listenWorkers();

    editOk = ctrl.updateUpstreamField(
        QStringLiteral("custom_web2api"), QStringLiteral("weight"), 75);
    applyOk = ctrl.validateAndApplyChanges();
    revAfterApply = ctrl.activeRev();
    killToggled = ctrl.toggleKillSwitch();
    probeOk = ctrl.probeUpstream(QStringLiteral("custom_web2api"));

    LocalUdsControlPlaneClient trafficClient(sockPath, tokPath, 1500);
    TrafficQueryParams qp;
    qp.statusFilter = QStringLiteral("blocked");
    qp.limit = 20;
    udsTraffic = trafficClient.queryTrafficList(qp);

    // Verify fail-closed rejection when daemon returns partial status projection.
    simulatePartialProjection = true;
    LocalUdsControlPlaneClient legacyClient(sockPath, tokPath, 1500);
    partialSnap = legacyClient.fetchSnapshot();

    QMetaObject::invokeMethod(&doneLoop, &QEventLoop::quit, Qt::QueuedConnection);
  });
  worker.start();
  doneLoop.exec();
  worker.quit();
  worker.wait();

  QVERIFY(initialConnected);
  QCOMPARE(hydratedUpstreams, 3);
  QCOMPARE(hydratedAgents, 2);
  QCOMPARE(hydratedWorkers, 3);
  QVERIFY(editOk);
  QVERIFY(applyOk);
  QCOMPARE(revAfterApply, quint64{8});
  QVERIFY(killToggled);
  QVERIFY(mockKill);
  QVERIFY(probeOk);

  // Assert ZERO clobbering across every upstream, worker count, and route field!
  QVERIFY(!lastServerPublishedYaml.contains(QStringLiteral("api.example.com")));
  QCOMPARE(activePolicy->workers, std::uint32_t{3});
  QCOMPARE(activePolicy->upstreams.size(), std::size_t{3});

  const auto* corp = activePolicy->find_upstream_by_id("corp_private");
  QVERIFY(corp != nullptr);
  QCOMPARE(QString::fromStdString(corp->host), QStringLiteral("10.88.0.7"));
  QCOMPARE(corp->port, std::uint16_t{8001});
  QVERIFY(!corp->tls);
  QCOMPARE(QString::fromStdString(corp->base_path_prefix), QStringLiteral("/internal/v1"));
  QCOMPARE(corp->auth_mode, lexweir::policy::UpstreamAuthMode::kNone);
  QCOMPARE(corp->weight, std::uint32_t{120});

  const auto* anth = activePolicy->find_upstream_by_id("anth_prod");
  QVERIFY(anth != nullptr);
  QCOMPARE(QString::fromStdString(anth->host), QStringLiteral("api.anthropic.com"));
  QCOMPARE(anth->port, std::uint16_t{443});
  QVERIFY(anth->tls);
  QCOMPARE(anth->protocol, lexweir::policy::WireProto::kAnthropicMessages);
  QCOMPARE(anth->trust_tier, lexweir::policy::UpstreamTrustTier::kEnterpriseZdr);

  const auto* web2api = activePolicy->find_upstream_by_id("custom_web2api");
  QVERIFY(web2api != nullptr);
  QCOMPARE(QString::fromStdString(web2api->host), QStringLiteral("127.0.0.1"));
  QCOMPARE(web2api->port, std::uint16_t{8888});
  QVERIFY(!web2api->tls);
  QCOMPARE(QString::fromStdString(web2api->managed_plugin), QStringLiteral("gemini-web"));
  QCOMPARE(web2api->tool_mode, lexweir::policy::UpstreamToolMode::kXmlShim);
  QCOMPARE(web2api->auth_mode, lexweir::policy::UpstreamAuthMode::kReplace);
  QCOMPARE(web2api->weight, std::uint32_t{75});
  QCOMPARE(web2api->cooldown_sec, std::uint32_t{30});

  QCOMPARE(activePolicy->routes.size(), std::size_t{2});
  const auto* zcodeRoute =
      activePolicy->resolve_route_for_agent(lexweir::policy::AgentId::kZCode);
  QVERIFY(zcodeRoute != nullptr);
  QCOMPARE(QString::fromStdString(zcodeRoute->default_upstream_id),
           QStringLiteral("custom_web2api"));
  QCOMPARE(QString::fromStdString(zcodeRoute->override_model),
           QStringLiteral("gemini-2.5-pro"));
  QCOMPARE(QString::fromStdString(zcodeRoute->reasoning_override_model),
           QStringLiteral("gemini-2.5-pro-thinking"));
  QCOMPARE(QString::fromStdString(zcodeRoute->reasoning_model_suffix),
           QStringLiteral("@think=high"));
  QCOMPARE(QString::fromStdString(zcodeRoute->reasoning_effort_max),
           QStringLiteral("high"));
  QCOMPARE(zcodeRoute->confidential_min_tier,
           lexweir::policy::UpstreamTrustTier::kLocalPrivate);

  const auto* claudeRoute =
      activePolicy->resolve_route_for_agent(lexweir::policy::AgentId::kClaudeCode);
  QVERIFY(claudeRoute != nullptr);
  QCOMPARE(QString::fromStdString(claudeRoute->default_upstream_id),
           QStringLiteral("anth_prod"));

  // Real Op 7 query_traffic_list round-trip over UDS (zero-plaintext header name guard)
  QVERIFY(udsTraffic.ok);
  QCOMPARE(udsTraffic.items.size(), std::size_t{1});
  QCOMPARE(udsTraffic.items[0].seq, quint64{502});
  QCOMPARE(udsTraffic.items[0].rejectCode, QStringLiteral("confidential_blocked_cross_tier"));
  QCOMPARE(udsTraffic.items[0].strippedHeaders, QStringList{QStringLiteral("x-api-key")});

  // Partial status projection MUST fail closed instead of hydrating defaults.
  QVERIFY(!partialSnap.connected);
  QVERIFY(!partialSnap.errorMessage.isEmpty());
}

void StudioViewModelTest::testQmlMainWindowInstantiationHeadless() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));
  StudioTrayController tray(&ctrl, ctrl.trafficViewModel());

  QQmlApplicationEngine engine;
  QList<QQmlError> warnings;
  QObject::connect(&engine, &QQmlApplicationEngine::warnings,
                   [&](const QList<QQmlError>& w) { warnings.append(w); });
  engine.rootContext()->setContextProperty(QStringLiteral("studio"), &ctrl);
  engine.rootContext()->setContextProperty(QStringLiteral("trafficVm"), ctrl.trafficViewModel());
  engine.rootContext()->setContextProperty(QStringLiteral("trayPulse"), &tray);
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/LexWeir/Studio/Main.qml")));

  QVERIFY2(warnings.isEmpty(),
           qPrintable(warnings.isEmpty() ? QString() : warnings.first().toString()));
  QCOMPARE(engine.rootObjects().size(), 1);

  auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  QVERIFY(win != nullptr);
  QVERIFY(win->minimumWidth() == 1120);
  QVERIFY(win->minimumHeight() == 720);

  const QString shotDir =
      QString::fromLocal8Bit(qgetenv("LEXWEIR_STUDIO_SCREENSHOT_DIR")).trimmed();
  auto maybeGrab = [&](const QString& name) {
    if (shotDir.isEmpty()) return;
    QDir().mkpath(shotDir);
    win->resize(1120, 720);
    QCoreApplication::processEvents();
    QTest::qWait(80);
    const QImage img = win->grabWindow();
    if (!img.isNull()) {
      img.save(QDir(shotDir).filePath(name));
    }
  };

  // Normal state: Real-Time Traffic Waterfall + 465px Decision Metro Map (1120x720)
  ctrl.setActivePage(QStringLiteral("traffic"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("01-traffic-normal-metro.png"));

  // Tray Pulse Popover state
  win->setProperty("trayPopoverVisible", true);
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("02-tray-pulse-popover.png"));
  win->setProperty("trayPopoverVisible", false);

  // Empty traffic state (filter with zero matches)
  ctrl.trafficViewModel()->setAgentFilter(QStringLiteral("default"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("03-traffic-empty.png"));
  ctrl.trafficViewModel()->setAgentFilter(QStringLiteral("all"));

  // Enterprise · Managed locked state on Traffic page
  ctrl.switchMode(QStringLiteral("enterprise"));
  ctrl.setActivePage(QStringLiteral("traffic"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("04-traffic-enterprise-locked.png"));

  // Disconnected offline snapshot state on Traffic page
  ctrl.switchMode(QStringLiteral("personal"));
  ctrl.setActivePage(QStringLiteral("traffic"));
  personalRaw->setDisconnected(true, QStringLiteral("lexweird socket offline"));
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/true);
  ctrl.trafficViewModel()->refreshTraffic(/*clearExisting=*/false);
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("05-traffic-disconnected-offline.png"));

  // Pools & Agents regression check
  personalRaw->setDisconnected(false);
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/true);
  ctrl.setActivePage(QStringLiteral("pools"));
  QCoreApplication::processEvents();
  ctrl.setActivePage(QStringLiteral("agents"));
  QCoreApplication::processEvents();

  QVERIFY2(warnings.isEmpty(),
           qPrintable(warnings.isEmpty() ? QString() : warnings.first().toString()));
}

QTEST_MAIN(StudioViewModelTest)
#include "studio_viewmodel_test.moc"
