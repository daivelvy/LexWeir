#include "mock_control_plane_client.hpp"
#include "studio_controller.hpp"
#include "studio_types.hpp"
#include "uds_control_plane_client.hpp"

#include <QDir>
#include <QFile>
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
  ctrl.setTerminalLauncherForTest([&](const QString& cmd) {
    launchedCmd = cmd;
    return true;
  });
  QVERIFY(ctrl.launchWrapInDefaultTerminal(QStringLiteral("claude")));
  QCOMPARE(launchedCmd, QStringLiteral("lexweir wrap -- claude"));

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

  QVERIFY(ctrl.importCookieFromClipboard(QStringLiteral("external_web2api_high")));
  const QVariantMap updated = ctrl.selectedUpstream();
  QCOMPARE(updated.value(QStringLiteral("health")).toString(), QStringLiteral("ok"));
  const QString mask = updated.value(QStringLiteral("credMask")).toString();
  QVERIFY(mask.endsWith(QStringLiteral("XYZ9")));
  QVERIFY(!mask.contains(QStringLiteral("SECRET_TOKEN_VALUE")));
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

  // 2. Write 0600 session token and launch deterministic local UDS stub server
  const QString expectedToken = QStringLiteral("0123456789abcdef0123456789abcdef");
  {
    QFile tf(tokPath);
    QVERIFY(tf.open(QIODevice::WriteOnly));
    tf.write(expectedToken.toUtf8());
    tf.close();
  }

  QLocalServer server;
  QLocalServer::removeServer(sockPath);
  QVERIFY(server.listen(sockPath));

  quint64 mockRev = 7;
  bool mockKill = false;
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
          resp.insert(QStringLiteral("no_cross_tier_failover"), true);
          resp.insert(QStringLiteral("active_rev"), static_cast<qint64>(mockRev));
          resp.insert(QStringLiteral("listen_host"), QStringLiteral("127.0.0.1"));
          resp.insert(QStringLiteral("listen_port"), 3425);
          QJsonObject up;
          up.insert(QStringLiteral("id"), QStringLiteral("local_gemini_web"));
          up.insert(QStringLiteral("trust_tier"), QStringLiteral("web_session_sidecar"));
          up.insert(QStringLiteral("weight"), 100);
          up.insert(QStringLiteral("cooldown_sec"), 30);
          up.insert(QStringLiteral("in_cooldown"), false);
          up.insert(QStringLiteral("cooldown_remaining_ms"), 0);
          resp.insert(QStringLiteral("upstreams"), QJsonArray{up});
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
          ++mockRev;
          resp.insert(QStringLiteral("previous_rev"), static_cast<qint64>(mockRev - 1));
          resp.insert(QStringLiteral("published_rev"), static_cast<qint64>(mockRev));
        } else if (op == QLatin1String("probe_upstream")) {
          resp.insert(QStringLiteral("reachable"), true);
          resp.insert(QStringLiteral("latency_ms"), 41);
          resp.insert(QStringLiteral("http_status"), 200);
          resp.insert(QStringLiteral("detail"), QStringLiteral("200 OK"));
        }
      }
      conn->write(QJsonDocument(resp).toJson(QJsonDocument::Compact) + '\n');
      conn->flush();
    });
  });

  // Run UDS client in a worker thread while Qt event loop pumps QLocalServer
  LocalUdsControlPlaneClient udsClient(sockPath, tokPath, 1500);
  ControlPlaneSnapshot snap;
  PublishOutcome pubOut;
  ProbeOutcome probeOut;
  bool killRes = false;
  bool killActiveOut = false;
  quint64 killRevOut = 0;
  QString killErr;

  QThread worker;
  QEventLoop doneLoop;
  QObject::connect(&worker, &QThread::started, [&]() {
    snap = udsClient.fetchSnapshot();
    killRes = udsClient.setKillSwitch(true, QStringLiteral("test"), killActiveOut, killRevOut, killErr);
    probeOut = udsClient.probeUpstream(QStringLiteral("local_gemini_web"));
    pubOut = udsClient.publishPolicy(QStringLiteral("upstreams:\n"), 7);
    QMetaObject::invokeMethod(&doneLoop, &QEventLoop::quit, Qt::QueuedConnection);
  });
  worker.start();
  doneLoop.exec();
  worker.quit();
  worker.wait();

  QVERIFY(snap.connected);
  QVERIFY(snap.gatewayRunning);
  QCOMPARE(snap.activeRev, quint64{7});
  QCOMPARE(snap.upstreams.size(), std::size_t{1});
  QCOMPARE(snap.upstreams.front().id, QStringLiteral("local_gemini_web"));
  QVERIFY(killRes);
  QVERIFY(killActiveOut);
  QVERIFY(probeOut.ok && probeOut.reachable);
  QCOMPARE(probeOut.latencyMs, 41);
  QVERIFY(pubOut.ok);
  QCOMPARE(pubOut.publishedRev, quint64{8});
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

  // Empty & Error states: Personal mode -> delete upstreams (empty lane + dangling error) + disconnected banner
  ctrl.switchMode(QStringLiteral("personal"));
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
