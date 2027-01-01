#include "mock_control_plane_client.hpp"
#include "policy/policy_loader.hpp"
#include "sandbox_pack_engine.hpp"
#include "studio_controller.hpp"
#include "studio_types.hpp"
#include "uds_control_plane_client.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHostAddress>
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
#include <QTcpServer>
#include <QTcpSocket>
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
  void testRealLocalUdsClientLoopbackRoundTrip();
  void testTeamPackZeroSecretExportImportAndPoisonedRejection();
  void testRedBlueSelfTestStateMachineAuditOnlyAndKillSwitch();
  void testProductionXRayZeroPlaintextAndSandboxMemoryWipe();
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
          QJsonObject item;
          item.insert(QStringLiteral("seq"), 77);
          item.insert(QStringLiteral("timestamp_unix_ms"),
                      static_cast<qint64>(1767225600000LL));
          item.insert(QStringLiteral("policy_rev"), static_cast<qint64>(mockRev));
          item.insert(QStringLiteral("allowed"), false);
          item.insert(QStringLiteral("reject_http_status"), 400);
          item.insert(QStringLiteral("reject_code"),
                      QStringLiteral("confidential_blocked_on_web_sidecar"));
          item.insert(QStringLiteral("audit_logged_confidential"), false);
          item.insert(QStringLiteral("agent"), QStringLiteral("zcode"));
          item.insert(QStringLiteral("ingress_proto"), QStringLiteral("openai_chat"));
          item.insert(QStringLiteral("egress_proto"), QStringLiteral("openai_chat"));
          item.insert(QStringLiteral("tool_mode"), QStringLiteral("xml_shim"));
          item.insert(QStringLiteral("effective_auth_mode"), QStringLiteral("replace"));
          item.insert(QStringLiteral("strip_client_credentials"), true);
          item.insert(QStringLiteral("stripped_subpath"),
                      QStringLiteral("/v1/chat/completions"));
          item.insert(QStringLiteral("upstream_id"), QStringLiteral("custom_web2api"));
          item.insert(QStringLiteral("trust_tier"),
                      QStringLiteral("web_session_sidecar"));
          item.insert(QStringLiteral("http_status"), 400);
          item.insert(QStringLiteral("model_in"), QStringLiteral("gpt-5.3"));
          item.insert(QStringLiteral("model_out"), QStringLiteral("-"));
          item.insert(QStringLiteral("effort_in"), QStringLiteral("xhigh"));
          item.insert(QStringLiteral("effort_out"), QStringLiteral("-"));
          QJsonArray hdrs;
          hdrs.append(QStringLiteral("Authorization"));
          hdrs.append(QStringLiteral("x-api-key"));
          item.insert(QStringLiteral("stripped_headers"), hdrs);
          item.insert(QStringLiteral("confidential_rule_kind"),
                      QStringLiteral("confidential_comment"));
          item.insert(QStringLiteral("synthetic_self_test"), true);
          item.insert(QStringLiteral("gateway_overhead_us"), 112);

          QJsonArray items;
          items.append(item);
          resp.insert(QStringLiteral("active_rev"), static_cast<qint64>(mockRev));
          resp.insert(QStringLiteral("total_matched"), 1);
          resp.insert(QStringLiteral("next_after_seq"), 77);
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
  TrafficListOutcome udsTrafficOut;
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
    udsTrafficOut = trafficClient.queryTrafficList(TrafficListQueryFilter{.limit = 10});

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

  // Partial status projection MUST fail closed instead of hydrating defaults.
  QVERIFY(!partialSnap.connected);
  QVERIFY(!partialSnap.errorMessage.isEmpty());

  // Op 7 query_traffic_list over real UDS returns zero-plaintext metadata faithfully.
  QVERIFY(udsTrafficOut.ok);
  QCOMPARE(udsTrafficOut.items.size(), std::size_t{1});
  QCOMPARE(udsTrafficOut.items[0].seq, quint64{77});
  QVERIFY(!udsTrafficOut.items[0].allowed);
  QCOMPARE(udsTrafficOut.items[0].rejectCode,
           QStringLiteral("confidential_blocked_on_web_sidecar"));
  QVERIFY(udsTrafficOut.items[0].syntheticSelfTest);
  QCOMPARE(udsTrafficOut.items[0].strippedHeaders.size(), 2);
}

void StudioViewModelTest::testTeamPackZeroSecretExportImportAndPoisonedRejection() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  // 1. Export .lexweir-pack: MUST strip all credentials (credentials_included == 0),
  //    produce a valid 64-hex SHA-256, and include recommended hosting agents.
  QTemporaryDir tmpDir;
  QVERIFY(tmpDir.isValid());
  const QString packFile = tmpDir.filePath(QStringLiteral("team-q1.lexweir-pack"));
  ctrl.setPackNote(QStringLiteral("后端团队 Q1 零密钥基线"));
  QVERIFY(ctrl.exportTeamPackToFile(packFile));

  QFile f(packFile);
  QVERIFY(f.open(QIODevice::ReadOnly));
  const QByteArray rawBytes = f.readAll();
  f.close();
  const QString exportedText = QString::fromUtf8(rawBytes);

  // Zero-Secret-In-Pack export invariant: no secret keys, cookies, or masks leak.
  QVERIFY(!exportedText.contains(QStringLiteral("api_key")));
  QVERIFY(!exportedText.contains(QStringLiteral("upstream_bearer_token")));
  QVERIFY(!exportedText.contains(QStringLiteral("cookie")));
  QVERIFY(!exportedText.contains(QStringLiteral("sk-ant-")));
  QVERIFY(!exportedText.contains(QStringLiteral("__Secure-1PSID")));

  const QJsonObject exportedObj = QJsonDocument::fromJson(rawBytes).object();
  QCOMPARE(exportedObj.value(QStringLiteral("schema")).toString(),
           QString::fromLatin1(kTeamPackSchemaV1));
  QCOMPARE(exportedObj.value(QStringLiteral("credentials_included")).toInt(-1), 0);
  QCOMPARE(exportedObj.value(QStringLiteral("sha256")).toString().size(), 64);

  // 2. Tampered SHA-256 MUST fail closed without touching local draft.
  {
    QJsonObject tampered = exportedObj;
    tampered.insert(QStringLiteral("note"), QStringLiteral("tampered-note"));
    const QString tamperedJson =
        QString::fromUtf8(QJsonDocument(tampered).toJson(QJsonDocument::Compact));
    QVERIFY(!ctrl.previewTeamPackJson(tamperedJson, QStringLiteral("tampered.lexweir-pack")));
    QCOMPARE(ctrl.packImportPreview().value(QStringLiteral("errorCode")).toString(),
             QStringLiteral("sha256_mismatch"));
    QCOMPARE(ctrl.dirtyCount(), 0);
  }

  // 3. Poisoned packs containing non-empty api_key / cookie / upstream_bearer_token
  //    MUST fail closed (even if SHA-256 is recomputed) and leave draft untouched.
  QVERIFY(!ctrl.previewSampleTeamPack(QStringLiteral("poisoned")));
  QVERIFY(ctrl.packImportPreview().value(QStringLiteral("hasPreview")).toBool());
  QVERIFY(!ctrl.packImportPreview().value(QStringLiteral("ok")).toBool());
  QCOMPARE(ctrl.packImportPreview().value(QStringLiteral("errorCode")).toString(),
           QStringLiteral("zero_secret_violation"));
  QVERIFY(ctrl.packImportPreview()
              .value(QStringLiteral("errorMessage"))
              .toString()
              .contains(QStringLiteral("api_key")));
  QCOMPARE(ctrl.dirtyCount(), 0);
  QVERIFY(!ctrl.confirmTeamPackImport());

  // Also test cookie & upstream_bearer_token poisoned packs directly.
  for (const QString& badKey :
       {QStringLiteral("cookie"), QStringLiteral("upstream_bearer_token")}) {
    QJsonObject poisoned = exportedObj;
    QJsonObject pol = poisoned.value(QStringLiteral("policy")).toObject();
    QJsonArray ups = pol.value(QStringLiteral("upstreams")).toArray();
    QJsonObject u0 = ups.at(0).toObject();
    u0.insert(badKey, QStringLiteral("SYNTHETIC_FORBIDDEN_CRED_1234567890"));
    ups.replace(0, u0);
    pol.insert(QStringLiteral("upstreams"), ups);
    poisoned.insert(QStringLiteral("policy"), pol);
    poisoned.remove(QStringLiteral("sha256"));
    const QByteArray canonical =
        QJsonDocument(poisoned).toJson(QJsonDocument::Compact);
    poisoned.insert(
        QStringLiteral("sha256"),
        QString::fromLatin1(
            QCryptographicHash::hash(canonical, QCryptographicHash::Sha256).toHex()));
    const QString rawPoisoned =
        QString::fromUtf8(QJsonDocument(poisoned).toJson(QJsonDocument::Compact));
    QVERIFY2(!ctrl.previewTeamPackJson(rawPoisoned, badKey + QStringLiteral(".lexweir-pack")),
             qPrintable(QStringLiteral("Expected hard reject for secret key: ") + badKey));
    QCOMPARE(ctrl.packImportPreview().value(QStringLiteral("errorCode")).toString(),
             QStringLiteral("zero_secret_violation"));
  }

  // 4. Non-loopback listen.host (0.0.0.0) MUST fail closed.
  {
    QJsonObject badHostObj = exportedObj;
    QString yaml = badHostObj.value(QStringLiteral("policy_yaml")).toString();
    yaml.replace(QStringLiteral("host: \"127.0.0.1\""), QStringLiteral("host: \"0.0.0.0\""));
    badHostObj.insert(QStringLiteral("policy_yaml"), yaml);
    QJsonObject pol = badHostObj.value(QStringLiteral("policy")).toObject();
    QJsonObject listen = pol.value(QStringLiteral("listen")).toObject();
    listen.insert(QStringLiteral("host"), QStringLiteral("0.0.0.0"));
    pol.insert(QStringLiteral("listen"), listen);
    badHostObj.insert(QStringLiteral("policy"), pol);
    badHostObj.remove(QStringLiteral("sha256"));
    const QByteArray canonical =
        QJsonDocument(badHostObj).toJson(QJsonDocument::Compact);
    badHostObj.insert(
        QStringLiteral("sha256"),
        QString::fromLatin1(
            QCryptographicHash::hash(canonical, QCryptographicHash::Sha256).toHex()));
    const QString rawBadHost =
        QString::fromUtf8(QJsonDocument(badHostObj).toJson(QJsonDocument::Compact));
    QVERIFY(!ctrl.previewTeamPackJson(rawBadHost, QStringLiteral("wildcard.lexweir-pack")));
    QCOMPARE(ctrl.packImportPreview().value(QStringLiteral("errorCode")).toString(),
             QStringLiteral("non_loopback_listen_host"));
    QCOMPARE(ctrl.dirtyCount(), 0);
  }

  // 5. Clean file:// URL import -> Step 1..3 pass -> semantic Diff + hosting preview ->
  //    confirmTeamPackImport loads draft and guides user into 60s Red/Blue drill.
  QVERIFY(ctrl.previewSampleTeamPack(QStringLiteral("clean")));
  const QVariantMap cleanPreview = ctrl.packImportPreview();
  QVERIFY(cleanPreview.value(QStringLiteral("ok")).toBool());
  QCOMPARE(cleanPreview.value(QStringLiteral("credentialsIncluded"), -1).toInt(), 0);
  QVERIFY(!cleanPreview.value(QStringLiteral("diffs")).toList().isEmpty());
  QVERIFY(!cleanPreview.value(QStringLiteral("hostingPreviews")).toList().isEmpty());

  // Enterprise mode refuses overwriting managed policy with local team pack.
  ctrl.switchMode(QStringLiteral("enterprise"));
  QVERIFY(ctrl.previewSampleTeamPack(QStringLiteral("clean")));
  QVERIFY(!ctrl.confirmTeamPackImport());
  ctrl.switchMode(QStringLiteral("personal"));

  // File URL drag-and-drop preview round-trip
  QVERIFY(ctrl.previewTeamPackFile(QStringLiteral("file://") + packFile));
  QVERIFY(ctrl.packImportPreview().value(QStringLiteral("ok")).toBool());

  // Confirm clean sample pack import -> marks draft dirty & transitions to drill tab
  QVERIFY(ctrl.previewSampleTeamPack(QStringLiteral("clean")));
  QVERIFY(ctrl.confirmTeamPackImport());
  QCOMPARE(ctrl.dirtyCount(), 1);
  QCOMPARE(ctrl.sandboxTab(), QStringLiteral("drill"));
  QVERIFY(!ctrl.packImportPreview().value(QStringLiteral("hasPreview")).toBool());

  // Draft produced by import MUST parse losslessly via real policy_loader.
  const auto reparsed = lexweir::policy::parse_gateway_policy_yaml(
      ctrl.exportDraftPolicyYaml().toStdString(), 2);
  QVERIFY2(reparsed.ok, reparsed.error_message.c_str());
}

void StudioViewModelTest::testRedBlueSelfTestStateMachineAuditOnlyAndKillSwitch() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  QString copiedReceipt;
  ctrl.setClipboardCallbacksForTest(
      []() { return QString(); },
      [&](const QString& text) { copiedReceipt = text; });

  // Capture outbound synthetic probes while delegating to real L1B mock evaluator.
  std::vector<GatewayHttpProbeRequest> capturedReqs;
  ctrl.setSelfTestProbeExecutorForTest(
      [&](const GatewayHttpProbeRequest& req) -> GatewayHttpProbeResponse {
        capturedReqs.push_back(req);
        return executeMockGatewayHttpProbe(req,
                                           ctrl.listenHost(),
                                           defaultDemoUpstreams(),
                                           defaultDemoAgents(),
                                           ctrl.auditOnly(),
                                           ctrl.killSwitchActive());
      });

  // 1. Normal fail_closed mode: all 3 stages MUST pass green & emit copyable receipt.
  QVERIFY(ctrl.runSelfTestStage(QStringLiteral("all")));
  QVERIFY(ctrl.selfTestAllPassed());
  QVERIFY(!ctrl.selfTestHasWarning());
  const QVariantList stagesOk = ctrl.selfTestStages();
  QCOMPARE(stagesOk.size(), 3);
  QCOMPARE(stagesOk[0].toMap().value(QStringLiteral("status")).toString(),
           QStringLiteral("pass"));
  QCOMPARE(stagesOk[1].toMap().value(QStringLiteral("status")).toString(),
           QStringLiteral("pass"));
  QCOMPARE(stagesOk[2].toMap().value(QStringLiteral("status")).toString(),
           QStringLiteral("pass"));

  // Every probe request MUST carry LEXWEIR_SYNTHETIC_CANARY_DO_NOT_USE and synthetic marker.
  QVERIFY(capturedReqs.size() >= 2);
  bool sawSyntheticHdr = false;
  bool sawCanaryInBody = false;
  bool sawEvilOrigin = false;
  for (const auto& r : capturedReqs) {
    if (r.body.contains(QString::fromLatin1(kSyntheticCanaryMarker))) {
      sawCanaryInBody = true;
    }
    for (const auto& kv : r.headers) {
      if (kv.first == QLatin1String("X-LexWeir-Synthetic") &&
          kv.second == QLatin1String("true")) {
        sawSyntheticHdr = true;
      }
      if (kv.first == QLatin1String("Origin") &&
          kv.second == QLatin1String("https://evil.example")) {
        sawEvilOrigin = true;
      }
    }
  }
  QVERIFY(sawSyntheticHdr);
  QVERIFY(sawCanaryInBody);
  QVERIFY(sawEvilOrigin);

  // Receipt generated & copyable; synthetic trace tagged synthetic_self_test: true
  // and excluded when hideSynthetic == true.
  QVERIFY(!ctrl.selfTestReceipt().isEmpty());
  QVERIFY(ctrl.selfTestReceipt().contains(QStringLiteral("3/3")));
  QVERIFY(ctrl.selfTestReceipt().contains(QString::fromLatin1(kSyntheticCanaryMarker)));
  QVERIFY(ctrl.copySelfTestReceipt());
  QCOMPARE(copiedReceipt, ctrl.selfTestReceipt());

  const TrafficListOutcome withSyn =
      personalRaw->queryTrafficList(TrafficListQueryFilter{.hideSynthetic = false});
  const TrafficListOutcome withoutSyn =
      personalRaw->queryTrafficList(TrafficListQueryFilter{.hideSynthetic = true});
  QVERIFY(withSyn.items.size() > withoutSyn.items.size());
  QVERIFY(withSyn.items.front().syntheticSelfTest);

  // 2. audit_only=true mode: Stage 1 MUST return amber "warn" (NEVER false-green "pass")
  //    and MUST NOT produce a green pass receipt!
  personalRaw->setAuditOnly(true);
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/false);
  QVERIFY(ctrl.auditOnly());
  QVERIFY(!ctrl.runSelfTestStage(QStringLiteral("all")));
  const QVariantList stagesAudit = ctrl.selfTestStages();
  QCOMPARE(stagesAudit[0].toMap().value(QStringLiteral("status")).toString(),
           QStringLiteral("warn"));
  QVERIFY(stagesAudit[0]
              .toMap()
              .value(QStringLiteral("badge"))
              .toString()
              .contains(QStringLiteral("WARN")));
  QVERIFY(ctrl.selfTestHasWarning());
  QVERIFY(!ctrl.selfTestAllPassed());
  QVERIFY(ctrl.selfTestReceipt().isEmpty());
  QVERIFY(!ctrl.copySelfTestReceipt());

  // 3. Kill Switch active: MUST pause/block self-test (no false-green).
  personalRaw->setAuditOnly(false);
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/false);
  QVERIFY(ctrl.toggleKillSwitch());
  QVERIFY(ctrl.killSwitchActive());
  QVERIFY(!ctrl.runSelfTestStage(QStringLiteral("all")));
  QVERIFY(!ctrl.selfTestAllPassed());
  QVERIFY(ctrl.selfTestReceipt().isEmpty());
  QVERIFY(!ctrl.selfTestBlockedReason().isEmpty());
  QCOMPARE(ctrl.selfTestStages()[0].toMap().value(QStringLiteral("status")).toString(),
           QStringLiteral("blocked"));

  // Resume Kill Switch, then verify Disconnected also blocks cleanly.
  QVERIFY(ctrl.toggleKillSwitch());
  personalRaw->setDisconnected(true, QStringLiteral("daemon stopped"));
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/true);
  QVERIFY(!ctrl.connected());
  QVERIFY(!ctrl.runSelfTestStage(QStringLiteral("all")));
  QVERIFY(!ctrl.selfTestAllPassed());

  // 4. Real loopback QTcpServer + executeLoopbackGatewayHttpProbe verification
  //    (plus fail-closed rejection of non-loopback probe hosts).
  const GatewayHttpProbeResponse nonLoopbackResp =
      executeLoopbackGatewayHttpProbe(GatewayHttpProbeRequest{
          .host = QStringLiteral("evil.example"),
          .port = 80,
          .method = QStringLiteral("GET"),
          .path = QStringLiteral("/healthz"),
      });
  QVERIFY(!nonLoopbackResp.connected);
  QVERIFY(nonLoopbackResp.errorMessage.contains(QStringLiteral("fail_closed")));

  QTcpServer stubGw;
  QVERIFY(stubGw.listen(QHostAddress::LocalHost, 0));
  const int gwPort = stubGw.serverPort();
  QObject::connect(&stubGw, &QTcpServer::newConnection, [&]() {
    QTcpSocket* conn = stubGw.nextPendingConnection();
    if (!conn) return;
    QObject::connect(conn, &QTcpSocket::readyRead, [conn]() {
      const QByteArray raw = conn->readAll();
      QByteArray response;
      if (raw.contains("Origin: https://evil.example")) {
        response =
            "HTTP/1.1 403 Forbidden\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
            "{\"error\":{\"message\":\"lexweir fail_closed: dns_rebinding_blocked\"}}";
      } else if (raw.contains("@confidential") && raw.contains(".env.prod")) {
        response =
            "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
            "{\"error\":{\"message\":\"lexweir fail_closed: confidential_blocked_on_web_sidecar\"}}";
      } else {
        response =
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
            "{\"status\":\"ok\"}";
      }
      conn->write(response);
      conn->flush();
      conn->disconnectFromHost();
    });
  });

  SelfTestStageResult liveS1;
  SelfTestStageResult liveS2;
  QThread probeThread;
  QEventLoop probeLoop;
  QObject::connect(&probeThread, &QThread::started, [&]() {
    liveS1 = runSelfTestStage1ConfidentialFence(
        QStringLiteral("127.0.0.1"),
        gwPort,
        /*auditOnly=*/false,
        defaultDemoUpstreams(),
        defaultDemoAgents(),
        executeLoopbackGatewayHttpProbe);
    liveS2 = runSelfTestStage2HeaderStripAndDnsRebinding(
        QStringLiteral("127.0.0.1"), gwPort, executeLoopbackGatewayHttpProbe);
    QMetaObject::invokeMethod(&probeLoop, &QEventLoop::quit, Qt::QueuedConnection);
  });
  probeThread.start();
  probeLoop.exec();
  probeThread.quit();
  probeThread.wait();

  QCOMPARE(liveS1.status, QStringLiteral("pass"));
  QCOMPARE(liveS2.status, QStringLiteral("pass"));
}

void StudioViewModelTest::testProductionXRayZeroPlaintextAndSandboxMemoryWipe() {
  // 1. Production X-Ray ViewModel MUST NEVER expose plaintext keys/cookies/bodies,
  //    even if fed malformed header strings with embedded secret values.
  RedactedTrafficItem blockedTrace;
  blockedTrace.seq = 1001;
  blockedTrace.policyRev = 14;
  blockedTrace.allowed = false;
  blockedTrace.rejectHttpStatus = 400;
  blockedTrace.rejectCode = QStringLiteral("confidential_blocked_on_web_sidecar");
  blockedTrace.agent = QStringLiteral("zcode");
  blockedTrace.ingressProto = QStringLiteral("openai_chat");
  blockedTrace.egressProto = QStringLiteral("openai_chat");
  blockedTrace.effectiveAuthMode = QStringLiteral("replace");
  blockedTrace.upstreamId = QStringLiteral("local_gemini_web");
  blockedTrace.trustTier = QStringLiteral("web_session_sidecar");
  blockedTrace.confidentialRuleKind = QStringLiteral("pem_private_key");
  // Inject a malformed value suffix to prove defense-in-depth name-only stripping.
  blockedTrace.strippedHeaders = {
      QStringLiteral("Authorization: Bearer sk-ant-SECRET_MUST_NEVER_APPEAR"),
      QStringLiteral("x-api-key: sk-live-ANOTHER_SECRET_999999"),
  };

  const QVariantMap blockedVm = buildProductionXRayViewModel(blockedTrace);
  QVERIFY(blockedVm.value(QStringLiteral("zeroPlaintextEnforced")).toBool());
  QVERIFY(blockedVm.value(QStringLiteral("blockedZeroEgress")).toBool());
  QCOMPARE(blockedVm.value(QStringLiteral("shieldHeadline")).toString(),
           QStringLiteral("0 Bytes Sent to Upstream"));
  QVERIFY(blockedVm.value(QStringLiteral("egressHeaderLines")).toString().isEmpty());
  QVERIFY(blockedVm.value(QStringLiteral("egressSkeletonJson")).toString().isEmpty());
  QCOMPARE(blockedVm.value(QStringLiteral("strippedHeaders")).toStringList(),
           QStringList({QStringLiteral("Authorization"), QStringLiteral("x-api-key")}));
  QVERIFY(productionXRayContainsZeroPlaintext(blockedVm));
  QVERIFY(!blockedVm.value(QStringLiteral("ingressHeaderLines"))
               .toString()
               .contains(QStringLiteral("SECRET_MUST_NEVER_APPEAR")));

  // Allowed trace renders egress replacement state and zero plaintext.
  RedactedTrafficItem allowedTrace = blockedTrace;
  allowedTrace.allowed = true;
  allowedTrace.httpStatus = 200;
  allowedTrace.rejectHttpStatus = 0;
  allowedTrace.rejectCode.clear();
  allowedTrace.trustTier = QStringLiteral("enterprise_zdr");
  allowedTrace.confidentialRuleKind = QStringLiteral("none");
  const QVariantMap allowedVm = buildProductionXRayViewModel(allowedTrace);
  QVERIFY(!allowedVm.value(QStringLiteral("blockedZeroEgress")).toBool());
  QVERIFY(allowedVm.value(QStringLiteral("egressHeaderLines"))
              .toString()
              .contains(QStringLiteral("VAULT_CRED_REPLACED")));
  QVERIFY(productionXRayContainsZeroPlaintext(allowedVm));

  // 2. Policy Drill Sandbox: 3 synthetic presets, T0..T3 trust fence toggling,
  //    and automatic physical memory wipe on page/sub-tab navigation!
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  QCOMPARE(ctrl.sandboxPresets().size(), 3);
  ctrl.setActivePage(QStringLiteral("sandbox"));
  ctrl.setSandboxTab(QStringLiteral("xray"));

  // Preset 1: env_key on T2 -> blocked 400; switching to T1 -> allowed with vault preview
  ctrl.selectSandboxPreset(QStringLiteral("env_key"));
  QVERIFY(ctrl.sandboxResult().value(QStringLiteral("blocked")).toBool());
  QCOMPARE(ctrl.sandboxResult().value(QStringLiteral("rejectHttpStatus")).toInt(), 400);
  QVERIFY(ctrl.sandboxResult()
              .value(QStringLiteral("strippedHeaders"))
              .toStringList()
              .contains(QStringLiteral("Authorization")));

  ctrl.setSandboxTargetTier(QStringLiteral("enterprise_zdr"));
  QVERIFY(!ctrl.sandboxResult().value(QStringLiteral("blocked")).toBool());
  QVERIFY(ctrl.sandboxResult().value(QStringLiteral("vaultMatchCount")).toInt() >= 1);
  QVERIFY(ctrl.sandboxResult()
              .value(QStringLiteral("egressBodyPreview"))
              .toString()
              .contains(QStringLiteral("__LEXW_SEC_0001_")));

  // Preset 2: pem_conf on T3 -> blocked 400 confidential_blocked_on_web_sidecar
  ctrl.selectSandboxPreset(QStringLiteral("pem_conf"));
  QVERIFY(ctrl.sandboxResult().value(QStringLiteral("blocked")).toBool());
  QCOMPARE(ctrl.sandboxResult().value(QStringLiteral("rejectCode")).toString(),
           QStringLiteral("confidential_blocked_on_web_sidecar"));

  // Preset 3: high_entropy on T1 -> allowed & captures synthetic whsec_ / AKIA tokens
  ctrl.selectSandboxPreset(QStringLiteral("high_entropy"));
  QVERIFY(!ctrl.sandboxResult().value(QStringLiteral("blocked")).toBool());
  QVERIFY(ctrl.sandboxResult().value(QStringLiteral("vaultMatchCount")).toInt() >= 2);

  // Navigating away from sandbox page MUST wipe all synthetic plaintext from memory.
  ctrl.setSandboxBody(QStringLiteral("// custom synthetic secret sk-ant-SYNTHETIC_TEMP_1234567890"));
  QVERIFY(!ctrl.sandboxBody().isEmpty());
  ctrl.setActivePage(QStringLiteral("pools"));
  QVERIFY(ctrl.sandboxHeaders().isEmpty());
  QVERIFY(ctrl.sandboxBody().isEmpty());
  QVERIFY(!ctrl.sandboxResult().value(QStringLiteral("hasInput")).toBool());

  // Leaving the "xray" sub-tab inside sandbox MUST also wipe memory.
  ctrl.setActivePage(QStringLiteral("sandbox"));
  ctrl.setSandboxTab(QStringLiteral("xray"));
  ctrl.selectSandboxPreset(QStringLiteral("pem_conf"));
  QVERIFY(!ctrl.sandboxBody().isEmpty());
  ctrl.setSandboxTab(QStringLiteral("drill"));
  QVERIFY(ctrl.sandboxHeaders().isEmpty());
  QVERIFY(ctrl.sandboxBody().isEmpty());
}

void StudioViewModelTest::testQmlMainWindowInstantiationHeadless() {
  auto personal = std::make_unique<MockControlPlaneClient>(StudioMode::kPersonalLocal);
  auto* personalRaw = personal.get();
  auto enterprise =
      std::make_unique<MockControlPlaneClient>(StudioMode::kEnterpriseManaged);
  StudioController ctrl(std::move(personal), std::move(enterprise));

  QQmlApplicationEngine engine;
  QList<QQmlError> warnings;
  QObject::connect(&engine, &QQmlApplicationEngine::warnings,
                   [&](const QList<QQmlError>& w) { warnings.append(w); });
  engine.rootContext()->setContextProperty(QStringLiteral("studio"), &ctrl);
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

  // Normal state: Pools & Trust Tiers (Personal · Local)
  maybeGrab(QStringLiteral("01-pools-normal.png"));

  // Normal state: Agents & Routing (with Live Route Preview drawer)
  ctrl.setActivePage(QStringLiteral("agents"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("02-agents-normal.png"));

  // Enterprise · Managed locked/constrained state
  ctrl.switchMode(QStringLiteral("enterprise"));
  ctrl.setActivePage(QStringLiteral("pools"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("03-enterprise-locked.png"));

  // Normal state: Sandbox — 60s Red/Blue Drill (3/3 pass + receipt) & Production X-Ray Drawer
  ctrl.switchMode(QStringLiteral("personal"));
  ctrl.openQuickSelfTest();
  ctrl.runSelfTestStage(QStringLiteral("all"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("05-sandbox-drill-pass.png"));

  // Audit-Only warning state in Red/Blue Drill (amber warn, never false-green)
  personalRaw->setAuditOnly(true);
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/false);
  ctrl.runSelfTestStage(QStringLiteral("all"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("05b-sandbox-drill-audit-warn.png"));
  personalRaw->setAuditOnly(false);
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/false);

  ctrl.openProductionXRayDrawer();
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("06-production-xray-blocked-shield.png"));

  ctrl.closeProductionXRayDrawer();
  ctrl.setSandboxTab(QStringLiteral("xray"));
  ctrl.selectSandboxPreset(QStringLiteral("env_key"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("07-sandbox-xray-drill.png"));

  ctrl.setSandboxTab(QStringLiteral("pack"));
  ctrl.previewSampleTeamPack(QStringLiteral("clean"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("08-sandbox-pack-clean-diff.png"));

  ctrl.previewSampleTeamPack(QStringLiteral("poisoned"));
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("09-sandbox-pack-poisoned-reject.png"));

  // Empty & Error states: Personal mode -> delete upstreams (empty lane + dangling error) + disconnected banner
  ctrl.switchMode(QStringLiteral("personal"));
  ctrl.setActivePage(QStringLiteral("pools"));
  ctrl.deleteUpstream(QStringLiteral("corp_vllm_internal"));
  ctrl.deleteUpstream(QStringLiteral("external_web2api_high"));
  personalRaw->setDisconnected(true, QStringLiteral("lexweird socket offline"));
  ctrl.refreshFromControlPlane(/*preserveLocalDraft=*/true);
  ctrl.validateAndApplyChanges();
  QCoreApplication::processEvents();
  maybeGrab(QStringLiteral("04-empty-and-error-modal.png"));

  QVERIFY2(warnings.isEmpty(),
           qPrintable(warnings.isEmpty() ? QString() : warnings.first().toString()));
}

QTEST_MAIN(StudioViewModelTest)
#include "studio_viewmodel_test.moc"
