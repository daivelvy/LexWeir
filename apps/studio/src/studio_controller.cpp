#include "studio_controller.hpp"

#include "uds_control_plane_client.hpp"

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QProcess>
#include <QUrl>

#include <algorithm>

namespace lexweir::studio {
namespace {

[[nodiscard]] bool launchDefaultTerminalPlatform(const QString& command) {
#if defined(Q_OS_MACOS)
  QString escaped = command;
  escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
  escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
  const QString script =
      QStringLiteral("tell application \"Terminal\" to do script \"%1\"").arg(escaped);
  return QProcess::startDetached(QStringLiteral("/usr/bin/osascript"),
                                 {QStringLiteral("-e"), script});
#elif defined(Q_OS_WIN)
  return QProcess::startDetached(QStringLiteral("cmd.exe"),
                                 {QStringLiteral("/c"), QStringLiteral("start"),
                                  QStringLiteral("cmd"), QStringLiteral("/k"), command});
#else
  return QProcess::startDetached(QStringLiteral("x-terminal-emulator"),
                                 {QStringLiteral("-e"), QStringLiteral("sh"),
                                  QStringLiteral("-lc"), command});
#endif
}

}  // namespace

StudioController::StudioController(
    std::unique_ptr<ControlPlaneClient> personalClient,
    std::unique_ptr<ControlPlaneClient> enterpriseClient,
    QObject* parent)
    : QObject(parent),
      personalClient_(std::move(personalClient)),
      enterpriseClient_(std::move(enterpriseClient)),
      packExportPath_(QDir::homePath() +
                      QStringLiteral("/Downloads/team-baseline.lexweir-pack")) {
  initSelfTestStages();
  refreshFromControlPlane(/*preserveLocalDraft=*/false);
  if (selectedUpstreamId_.isEmpty() && !upstreams_.empty()) {
    for (const auto& u : upstreams_) {
      if (u.id == QLatin1String("local_gemini_web")) {
        selectedUpstreamId_ = u.id;
        break;
      }
    }
    if (selectedUpstreamId_.isEmpty()) {
      selectedUpstreamId_ = upstreams_.front().id;
    }
  }
}

StudioController::~StudioController() {
  clearSandboxMemory();
}

void StudioController::setClipboardCallbacksForTest(ClipboardReader reader,
                                                    ClipboardWriter writer) {
  clipboardReader_ = std::move(reader);
  clipboardWriter_ = std::move(writer);
}

void StudioController::setTerminalLauncherForTest(TerminalLauncher launcher) {
  terminalLauncher_ = std::move(launcher);
}

void StudioController::setSelfTestProbeExecutorForTest(GatewayHttpProbeFn probeFn) {
  selfTestProbeExecutor_ = std::move(probeFn);
}

ControlPlaneClient* StudioController::activeClient() const noexcept {
  return (mode_ == StudioMode::kEnterpriseManaged) ? enterpriseClient_.get()
                                                   : personalClient_.get();
}

UpstreamItem* StudioController::findUpstream(const QString& id) noexcept {
  for (auto& u : upstreams_) {
    if (u.id == id) {
      return &u;
    }
  }
  return nullptr;
}

const UpstreamItem* StudioController::findUpstream(const QString& id) const noexcept {
  for (const auto& u : upstreams_) {
    if (u.id == id) {
      return &u;
    }
  }
  return nullptr;
}

AgentRouteItem* StudioController::findAgent(const QString& id) noexcept {
  for (auto& a : agents_) {
    if (a.id == id) {
      return &a;
    }
  }
  return nullptr;
}

const AgentRouteItem* StudioController::findAgent(const QString& id) const noexcept {
  for (const auto& a : agents_) {
    if (a.id == id) {
      return &a;
    }
  }
  return nullptr;
}

bool StudioController::isUpstreamDanglingFor(const AgentRouteItem& a) const noexcept {
  const auto* u = findUpstream(a.defaultUpstream);
  return (u == nullptr) || !u->enabled;
}

lexweir::policy::FieldPermissionLevel StudioController::fieldLockLevel(
    const QString& fieldPath) const noexcept {
  for (const auto& fp : fieldPermissions_) {
    if (fp.fieldPath == fieldPath) {
      return fp.level;
    }
  }
  if (enterpriseMode()) {
    if (fieldPath == QLatin1String("no_cross_tier_failover") ||
        fieldPath == QLatin1String("routes[].confidential_min_tier") ||
        fieldPath == QLatin1String("routes[].reasoning_effort_max")) {
      return lexweir::policy::FieldPermissionLevel::kLocked;
    }
    if (fieldPath == QLatin1String("upstreams[personal].trust_tier") ||
        fieldPath == QLatin1String("routes[claude].default_upstream") ||
        fieldPath == QLatin1String("routes[claude].allowed_tiers")) {
      return lexweir::policy::FieldPermissionLevel::kConstrained;
    }
  }
  return lexweir::policy::FieldPermissionLevel::kEditable;
}

void StudioController::saveCommittedBaseline() {
  committedNoCrossTierFailover_ = noCrossTierFailover_;
  committedUpstreams_ = upstreams_;
  committedAgents_ = agents_;
}

void StudioController::markDirty() {
  ++dirtyCount_;
}

int StudioController::driftAgentCount() const noexcept {
  int count = 0;
  for (const auto& a : agents_) {
    if (a.attachMode == QLatin1String("drift")) {
      ++count;
    }
  }
  return count;
}

int StudioController::danglingAgentCount() const noexcept {
  int count = 0;
  for (const auto& a : agents_) {
    if (isUpstreamDanglingFor(a)) {
      ++count;
    }
  }
  return count;
}

QVariantMap StudioController::selectedUpstream() const {
  const auto* u = findUpstream(selectedUpstreamId_);
  if (u == nullptr) {
    return {};
  }
  return u->toVariantMap(enterpriseMode());
}

QVariantMap StudioController::selectedAgent() const {
  const auto* a = findAgent(selectedAgentId_);
  if (a == nullptr) {
    return {};
  }
  const auto* u = findUpstream(a->defaultUpstream);
  return a->toVariantMap(listenHost_,
                         listenPort_,
                         enterpriseMode(),
                         isUpstreamDanglingFor(*a),
                         u != nullptr ? u->tier : QString());
}

QVariantList StudioController::upstreams() const {
  QVariantList out;
  out.reserve(static_cast<qsizetype>(upstreams_.size()));
  for (const auto& u : upstreams_) {
    out.append(u.toVariantMap(enterpriseMode()));
  }
  return out;
}

QVariantList StudioController::agents() const {
  QVariantList out;
  out.reserve(static_cast<qsizetype>(agents_.size()));
  for (const auto& a : agents_) {
    const auto* u = findUpstream(a.defaultUpstream);
    out.append(a.toVariantMap(listenHost_,
                              listenPort_,
                              enterpriseMode(),
                              isUpstreamDanglingFor(a),
                              u != nullptr ? u->tier : QString()));
  }
  return out;
}

QVariantList StudioController::fieldPermissions() const {
  QVariantList out;
  out.reserve(static_cast<qsizetype>(fieldPermissions_.size()));
  for (const auto& fp : fieldPermissions_) {
    out.append(fp.toVariantMap());
  }
  return out;
}

QVariantList StudioController::upstreamsForTier(const QString& tierId) const {
  QVariantList out;
  for (const auto& u : upstreams_) {
    if (u.tier == tierId) {
      out.append(u.toVariantMap(enterpriseMode()));
    }
  }
  return out;
}

QString StudioController::fieldLockState(const QString& fieldPath) const {
  const auto sv = lexweir::policy::field_permission_label(fieldLockLevel(fieldPath));
  return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
}

bool StudioController::isUpstreamLocked(const QString& upstreamId) const {
  const auto* u = findUpstream(upstreamId);
  return enterpriseMode() && u != nullptr && u->enterpriseOwned;
}

bool StudioController::isUpstreamTierOptionDisabled(
    const QString& upstreamId,
    const QString& targetTier) const {
  const auto* u = findUpstream(upstreamId);
  if (u == nullptr) {
    return false;
  }
  if (!enterpriseMode()) {
    return false;
  }
  if (u->enterpriseOwned) {
    return true;
  }
  // Constrained enterprise rule: user-owned upstreams cannot escalate into
  // Tier 0 (local_private) or Tier 1 (enterprise_zdr).
  return isTierConfidentialCapable(targetTier);
}

bool StudioController::isAgentTierOptionDisabled(const QString& agentId,
                                                 const QString& targetTier) const {
  const auto* a = findAgent(agentId);
  if (a == nullptr) {
    return false;
  }
  if (!enterpriseMode()) {
    return false;
  }
  if (a->enterpriseRestricted) {
    return true;
  }
  // Constrained enterprise rule: Claude Code is restricted to Tier 0..1 ZDR/private.
  if (agentId == QLatin1String("claude") && !isTierConfidentialCapable(targetTier)) {
    return true;
  }
  return false;
}

bool StudioController::isAgentBlocked(const QString& agentId) const {
  const auto* a = findAgent(agentId);
  return enterpriseMode() && a != nullptr && a->enterpriseRestricted;
}

void StudioController::switchMode(const QString& mode) {
  const StudioMode target =
      (mode.trimmed().toLower() == QLatin1String("enterprise"))
          ? StudioMode::kEnterpriseManaged
          : StudioMode::kPersonalLocal;
  if (target == mode_) {
    return;
  }
  mode_ = target;
  closeModal();
  refreshFromControlPlane(/*preserveLocalDraft=*/false);
  if (mode_ == StudioMode::kEnterpriseManaged) {
    showToast(QStringLiteral(
        "已切换至 Enterprise · Managed 模式（已启用只读/受限字段锁定）"));
  } else {
    showToast(QStringLiteral("已切换至 Personal · Local 模式（全部字段可编辑）"));
  }
}

void StudioController::refreshFromControlPlane(bool preserveLocalDraft) {
  ControlPlaneClient* client = activeClient();
  if (client == nullptr) {
    connected_ = false;
    gatewayRunning_ = false;
    connectionError_ = QStringLiteral("ControlPlaneClient 未初始化");
    emit stateChanged();
    return;
  }

  const ControlPlaneSnapshot snap = client->fetchSnapshot();
  modeLabel_ = snap.modeLabel;
  storageHeadline_ = snap.storageHeadline;
  storageEndpoint_ = snap.storageEndpoint;
  storageDetail_ = snap.storageDetail;
  policyBundleName_ = snap.policyBundleName;
  fieldPermissions_ = snap.fieldPermissions;

  if (!snap.connected) {
    connected_ = false;
    gatewayRunning_ = false;
    connectionError_ = snap.errorMessage.isEmpty()
                           ? QStringLiteral("ControlPlane 已断连")
                           : snap.errorMessage;
    // Degraded contract: NEVER discard unsaved local draft on disconnect.
    if (upstreams_.empty() && agents_.empty()) {
      upstreams_ = defaultDemoUpstreams();
      agents_ = defaultDemoAgents();
      saveCommittedBaseline();
    }
    emit stateChanged();
    return;
  }

  connected_ = true;
  connectionError_.clear();
  gatewayRunning_ = snap.gatewayRunning;
  killSwitchActive_ = snap.killSwitchActive;
  auditOnly_ = snap.auditOnly;
  activeRev_ = snap.activeRev;
  listenHost_ = snap.listenHost;
  listenPort_ = snap.listenPort;
  listenWorkers_ = std::clamp(snap.listenWorkers, 1, 256);

  const bool keepDraft = preserveLocalDraft && dirtyCount_ > 0;
  if (!keepDraft) {
    noCrossTierFailover_ = snap.noCrossTierFailover;
    upstreams_ = snap.upstreams;
    agents_ = snap.agents;
    dirtyCount_ = 0;
    saveCommittedBaseline();
  }

  if (!selectedUpstreamId_.isEmpty() && findUpstream(selectedUpstreamId_) == nullptr) {
    selectedUpstreamId_.clear();
  }
  if (!selectedAgentId_.isEmpty() && findAgent(selectedAgentId_) == nullptr) {
    selectedAgentId_.clear();
  }
  const TrafficListOutcome trafficOut =
      client->queryTrafficList(TrafficListQueryFilter{.limit = 30});
  if (trafficOut.ok) {
    trafficTraces_ = trafficOut.items;
    bool foundSelected = false;
    for (const auto& t : trafficTraces_) {
      if (t.seq == selectedTrafficSeq_) {
        foundSelected = true;
        break;
      }
    }
    if (!foundSelected) {
      selectedTrafficSeq_ =
          trafficTraces_.empty() ? 0 : trafficTraces_.front().seq;
    }
  }
  if (sandboxHasInput_) {
    recomputeSandboxSimulation();
  }
  emit stateChanged();
}

void StudioController::setActivePage(const QString& page) {
  QString normalized = QStringLiteral("pools");
  if (page == QLatin1String("agents")) {
    normalized = QStringLiteral("agents");
  } else if (page == QLatin1String("sandbox")) {
    normalized = QStringLiteral("sandbox");
  }
  if (activePage_ == normalized) {
    return;
  }
  const QString previous = activePage_;
  activePage_ = normalized;
  if (previous == QLatin1String("sandbox") &&
      activePage_ != QLatin1String("sandbox")) {
    // Mandatory security invariant: wipe all in-memory synthetic plaintext
    // immediately when navigating away from the Sandbox page.
    clearSandboxMemory();
  }
  if (activePage_ == QLatin1String("pools")) {
    selectedAgentId_.clear();
  } else if (activePage_ == QLatin1String("agents")) {
    selectedUpstreamId_.clear();
    if (selectedAgentId_.isEmpty() && !agents_.empty()) {
      selectedAgentId_ = agents_.front().id;
    }
  } else if (activePage_ == QLatin1String("sandbox")) {
    selectedUpstreamId_.clear();
    selectedAgentId_.clear();
  }
  emit stateChanged();
}

bool StudioController::toggleKillSwitch() {
  ControlPlaneClient* client = activeClient();
  if (client == nullptr) {
    return false;
  }
  const bool nextActive = !killSwitchActive_;
  bool appliedActive = killSwitchActive_;
  quint64 rev = activeRev_;
  QString err;
  if (!client->setKillSwitch(
          nextActive,
          nextActive ? QStringLiteral("studio_emergency_kill")
                     : QStringLiteral("studio_resume"),
          appliedActive,
          rev,
          err)) {
    connected_ = false;
    connectionError_ = err;
    emit stateChanged();
    showToast(QStringLiteral("Kill Switch 切换失败：%1").arg(err));
    return false;
  }

  connected_ = true;
  connectionError_.clear();
  killSwitchActive_ = appliedActive;
  activeRev_ = rev;
  emit stateChanged();
  showToast(killSwitchActive_
                ? QStringLiteral("紧急断流已激活：所有流量 fail-closed 返回 503")
                : QStringLiteral("网关已恢复转发"));
  return true;
}

bool StudioController::toggleNoCrossTierFailover() {
  if (!lexweir::policy::is_field_mutation_permitted(
          fieldLockLevel(QStringLiteral("no_cross_tier_failover")))) {
    showToast(QStringLiteral(
        "🔒 由企业策略 [%1] 强制锁定，仅管理员可修改")
                  .arg(policyBundleName_.isEmpty() ? QStringLiteral("corp-sec-v4")
                                                   : policyBundleName_));
    return false;
  }
  noCrossTierFailover_ = !noCrossTierFailover_;
  markDirty();
  emit stateChanged();
  return true;
}

void StudioController::discardChanges() {
  noCrossTierFailover_ = committedNoCrossTierFailover_;
  upstreams_ = committedUpstreams_;
  agents_ = committedAgents_;
  dirtyCount_ = 0;
  closeModal();
  if (!selectedUpstreamId_.isEmpty() && findUpstream(selectedUpstreamId_) == nullptr) {
    selectedUpstreamId_.clear();
  }
  emit stateChanged();
  showToast(QStringLiteral("已放弃未发布的草稿变更"));
}

QString StudioController::exportDraftPolicyYaml() const {
  return serializePolicyDraftYaml(listenHost_,
                                  listenPort_,
                                  auditOnly_,
                                  noCrossTierFailover_,
                                  upstreams_,
                                  agents_,
                                  listenWorkers_);
}

bool StudioController::validateAndApplyChanges() {
  // 1. Local referential integrity & field constraint check (catches blank host
  //    or dangling/disabled default_upstream immediately with jump target).
  const DraftValidationError localErr =
      validateStudioDraftLocally(upstreams_, agents_);
  if (!localErr.ok) {
    const auto* offendingAgent = findAgent(localErr.offendingAgentId);
    const QString targetName =
        offendingAgent != nullptr ? offendingAgent->name : localErr.offendingAgentId;
    const QString primaryLabel =
        !targetName.isEmpty()
            ? QStringLiteral("定位到 %1").arg(targetName)
            : (!localErr.offendingUpstreamId.isEmpty()
                   ? QStringLiteral("定位到 %1").arg(localErr.offendingUpstreamId)
                   : QStringLiteral("知道了"));
    openModal(
        QStringLiteral("validation_error"),
        QStringLiteral("⚠️ 策略校验失败（已保留旧快照 rev #%1）").arg(activeRev_),
        offendingAgent != nullptr
            ? QStringLiteral(
                  "引用完整性错误：以下 Agent 路由引用的默认上游已被删除或禁用，按 TestBrokenFileIsKept 契约拒绝发布：")
            : QStringLiteral(
                  "配置校验错误：以下字段不符合策略约束，按 TestBrokenFileIsKept 契约拒绝发布："),
        localErr.errorMessage,
        QStringLiteral(
            "正在进行的 SSE 流未受影响。本地草稿已保留，请先修复后再应用。"),
        primaryLabel,
        /*primaryDanger=*/false,
        localErr.offendingAgentId,
        localErr.offendingUpstreamId);
    return false;
  }

  ControlPlaneClient* client = activeClient();
  if (client == nullptr) {
    return false;
  }

  const QString yamlText = exportDraftPolicyYaml();
  const PublishOutcome pub = client->publishPolicy(yamlText, activeRev_);
  if (!pub.ok) {
    if (pub.transportError) {
      connected_ = false;
      connectionError_ = pub.errorMessage;
      emit stateChanged();
      showToast(QStringLiteral("ControlPlane 断连（本地草稿已保留）：%1")
                    .arg(pub.errorMessage));
      return false;
    }

    const QString lineSuffix =
        pub.errorLine > 0 ? QStringLiteral(" (Line %1)").arg(pub.errorLine) : QString();
    openModal(
        QStringLiteral("validation_error"),
        QStringLiteral("⚠️ 策略校验失败（已保留旧快照 rev #%1）").arg(activeRev_),
        QStringLiteral("控制面拒绝发布 [%1]%2：").arg(pub.errorCode, lineSuffix),
        pub.errorMessage,
        QStringLiteral(
            "旧快照保持在线，本地草稿未丢失，请修正后重试。"),
        QStringLiteral("知道了"),
        /*primaryDanger=*/false,
        pub.offendingAgentId);
    return false;
  }

  connected_ = true;
  connectionError_.clear();
  activeRev_ = pub.publishedRev;
  dirtyCount_ = 0;
  saveCommittedBaseline();
  closeModal();
  emit stateChanged();
  showToast(QStringLiteral("✓ 校验通过，已通过 SIGHUP 原子切换至 RCU 快照 rev #%1")
                .arg(activeRev_));
  return true;
}

void StudioController::selectUpstream(const QString& upstreamId) {
  if (selectedUpstreamId_ == upstreamId && !xrayDrawerVisible_) {
    return;
  }
  selectedUpstreamId_ = upstreamId;
  xrayDrawerVisible_ = false;
  emit stateChanged();
}

QString StudioController::addUpstream() {
  int suffix = static_cast<int>(upstreams_.size()) + 1;
  QString newId;
  do {
    newId = QStringLiteral("custom_pool_%1").arg(suffix++);
  } while (findUpstream(newId) != nullptr);

  UpstreamItem item;
  item.id = newId;
  item.tier = QStringLiteral("personal_paid");
  item.host = QStringLiteral("api.example.com");
  item.port = 443;
  item.tls = true;
  item.basePathPrefix = QStringLiteral("/v1");
  item.protocol = QStringLiteral("openai_chat");
  item.toolMode = QStringLiteral("native");
  item.authMode = QStringLiteral("replace");
  item.credMask = QStringLiteral("未配置");
  item.weight = 100;
  item.cooldownSec = 60;
  item.enabled = true;
  item.health = QStringLiteral("ok");
  item.latencyMs = -1;
  item.enterpriseOwned = false;

  upstreams_.push_back(std::move(item));
  selectedUpstreamId_ = newId;
  markDirty();
  emit stateChanged();
  showToast(QStringLiteral("已新建草稿上游 %1").arg(newId));
  return newId;
}

bool StudioController::updateUpstreamField(const QString& upstreamId,
                                           const QString& field,
                                           const QVariant& value) {
  auto* u = findUpstream(upstreamId);
  if (u == nullptr) {
    return false;
  }
  if (isUpstreamLocked(upstreamId)) {
    showToast(QStringLiteral("🔒 企业托管上游为只读状态，禁止本地修改"));
    return false;
  }

  if (field == QLatin1String("id")) {
    const QString nextId = value.toString().trimmed();
    if (nextId.isEmpty() || nextId == u->id || findUpstream(nextId) != nullptr) {
      return false;
    }
    const QString oldId = u->id;
    u->id = nextId;
    for (auto& a : agents_) {
      if (a.defaultUpstream == oldId) {
        a.defaultUpstream = nextId;
      }
    }
    if (selectedUpstreamId_ == oldId) {
      selectedUpstreamId_ = nextId;
    }
  } else if (field == QLatin1String("host")) {
    u->host = value.toString().trimmed();
  } else if (field == QLatin1String("port")) {
    u->port = std::clamp(value.toInt(), 1, 65535);
  } else if (field == QLatin1String("tls")) {
    u->tls = value.toBool();
  } else if (field == QLatin1String("basePathPrefix") ||
             field == QLatin1String("base_path_prefix")) {
    u->basePathPrefix = value.toString().trimmed();
  } else if (field == QLatin1String("protocol")) {
    u->protocol = value.toString().trimmed();
  } else if (field == QLatin1String("toolMode") ||
             field == QLatin1String("tool_mode")) {
    u->toolMode = value.toString().trimmed();
  } else if (field == QLatin1String("authMode") ||
             field == QLatin1String("auth_mode")) {
    const QString nextAuth = value.toString().trimmed();
    // Tier 3 web_session_sidecar forbids passthrough (coerced/locked to replace).
    if (u->tier == QLatin1String("web_session_sidecar") &&
        nextAuth == QLatin1String("passthrough")) {
      showToast(QStringLiteral("🔒 Tier 3 强制 replace，禁止 passthrough"));
      return false;
    }
    u->authMode = nextAuth;
  } else if (field == QLatin1String("weight")) {
    u->weight = std::clamp(value.toInt(), 1, 10000);
  } else if (field == QLatin1String("cooldownSec") ||
             field == QLatin1String("cooldown_sec")) {
    u->cooldownSec = std::clamp(value.toInt(), 0, 86400);
  } else {
    return false;
  }

  markDirty();
  emit stateChanged();
  return true;
}

bool StudioController::updateUpstreamPlugin(const QString& upstreamId,
                                            const QString& plugin) {
  auto* u = findUpstream(upstreamId);
  if (u == nullptr) {
    return false;
  }
  if (isUpstreamLocked(upstreamId)) {
    showToast(QStringLiteral("🔒 企业托管上游为只读状态，禁止修改插件托管"));
    return false;
  }
  u->plugin = plugin.trimmed();
  if (u->plugin == QLatin1String("gemini-web")) {
    u->host = QStringLiteral("127.0.0.1");
    u->port = 4982;
    u->tls = false;
    u->basePathPrefix = QStringLiteral("/v1");
    u->protocol = QStringLiteral("openai_chat");
    u->toolMode = QStringLiteral("xml_shim");
    u->tier = QStringLiteral("web_session_sidecar");
    u->authMode = QStringLiteral("replace");
  }
  markDirty();
  emit stateChanged();
  return true;
}

void StudioController::applyTierChangeImmediate(UpstreamItem& upstream,
                                                const QString& newTier) {
  upstream.tier = newTier;
  if (newTier == QLatin1String("web_session_sidecar")) {
    upstream.authMode = QStringLiteral("replace");
  }
  markDirty();
  emit stateChanged();
}

bool StudioController::requestUpstreamTierChange(const QString& upstreamId,
                                                 const QString& newTier) {
  auto* u = findUpstream(upstreamId);
  if (u == nullptr || u->tier == newTier) {
    return false;
  }
  if (isUpstreamLocked(upstreamId)) {
    showToast(QStringLiteral("🔒 企业托管上游禁止修改信任域"));
    return false;
  }
  if (isUpstreamTierOptionDisabled(upstreamId, newTier)) {
    showToast(QStringLiteral(
        "🔒 企业受限策略：个人上游禁止提权至 %1").arg(trustTierCode(newTier)));
    return false;
  }

  QStringList referencingNames;
  for (const auto& a : agents_) {
    if (a.defaultUpstream == upstreamId) {
      referencingNames << a.name;
    }
  }

  // Downgrading from confidential-capable tier (Tier 0/1) to lower tier (Tier 2/3)
  // while referenced by one or more agent routes requires explicit 403 fail-closed confirmation.
  if (isTierConfidentialCapable(u->tier) &&
      !isTierConfidentialCapable(newTier) &&
      !referencingNames.isEmpty()) {
    openModal(
        QStringLiteral("tier_downgrade"),
        QStringLiteral("⚠️ 信任域降级安全确认"),
        QStringLiteral("你正在将 %1 从 %2 降级至 %3。")
            .arg(u->id, trustTierCode(u->tier), trustTierCode(newTier)),
        QStringLiteral("受影响 Agent 路由 (%1): %2")
            .arg(referencingNames.size())
            .arg(referencingNames.join(QStringLiteral("、"))),
        QStringLiteral(
            "降级后，上述 Agent 在处理 @confidential / .env.prod / PEM 私钥流量时将触发 403 fail-closed 阻断。确认继续降级吗？"),
        QStringLiteral("确认降级"),
        /*primaryDanger=*/true,
        /*targetAgentId=*/{},
        upstreamId,
        newTier);
    return true;
  }

  applyTierChangeImmediate(*u, newTier);
  return true;
}

bool StudioController::toggleUpstreamEnabled(const QString& upstreamId) {
  auto* u = findUpstream(upstreamId);
  if (u == nullptr) {
    return false;
  }
  if (isUpstreamLocked(upstreamId)) {
    showToast(QStringLiteral("🔒 企业下发的高信任域上游不可本地停用"));
    return false;
  }
  u->enabled = !u->enabled;
  markDirty();
  emit stateChanged();
  return true;
}

bool StudioController::deleteUpstream(const QString& upstreamId) {
  if (isUpstreamLocked(upstreamId)) {
    showToast(QStringLiteral("🔒 企业托管上游不可本地删除"));
    return false;
  }
  const auto it = std::find_if(
      upstreams_.begin(), upstreams_.end(), [&](const UpstreamItem& u) {
        return u.id == upstreamId;
      });
  if (it == upstreams_.end()) {
    return false;
  }

  int refCount = 0;
  for (const auto& a : agents_) {
    if (a.defaultUpstream == upstreamId) {
      ++refCount;
    }
  }

  upstreams_.erase(it);
  if (selectedUpstreamId_ == upstreamId) {
    selectedUpstreamId_.clear();
  }
  markDirty();
  emit stateChanged();

  if (refCount > 0) {
    showToast(QStringLiteral("已删除 %1（注意：%2 个 Agent 路由出现悬空引用，发布前需修复）")
                  .arg(upstreamId)
                  .arg(refCount));
  } else {
    showToast(QStringLiteral("已删除上游 %1").arg(upstreamId));
  }
  return true;
}

bool StudioController::probeUpstream(const QString& upstreamId) {
  auto* u = findUpstream(upstreamId);
  ControlPlaneClient* client = activeClient();
  if (u == nullptr || client == nullptr) {
    return false;
  }

  const ProbeOutcome res = client->probeUpstream(upstreamId);
  if (res.transportError) {
    connected_ = false;
    connectionError_ = res.detail;
    emit stateChanged();
    showToast(QStringLiteral("测速失败（控制面断连）：%1").arg(res.detail));
    return false;
  }

  connected_ = true;
  connectionError_.clear();
  if (res.reachable) {
    u->health = QStringLiteral("ok");
    u->latencyMs = res.latencyMs;
    u->inCooldown = false;
    u->cooldownRemainingMs = 0;
    u->errorMsg.clear();
    emit stateChanged();
    showToast(QStringLiteral("%1 连通正常 (%2ms)").arg(upstreamId).arg(res.latencyMs));
    return true;
  }

  u->health = QStringLiteral("err");
  u->latencyMs = -1;
  u->errorMsg = res.detail.isEmpty()
                    ? QStringLiteral("探活失败 (HTTP %1)").arg(res.httpStatus)
                    : res.detail;
  emit stateChanged();
  showToast(QStringLiteral("%1 探测失败：%2").arg(upstreamId, u->errorMsg));
  return false;
}

void StudioController::probeAllUpstreams() {
  int okCount = 0;
  int errCount = 0;
  for (const auto& u : upstreams_) {
    if (!u.enabled) {
      continue;
    }
    if (probeUpstream(u.id)) {
      ++okCount;
    } else {
      ++errCount;
    }
  }
  showToast(QStringLiteral("探活完成：%1 个正常，%2 个异常（零推理 Token 消耗）")
                .arg(okCount)
                .arg(errCount));
}

bool StudioController::saveUpstreamCredential(const QString& upstreamId,
                                              const QString& kind,
                                              const QString& secret) {
  auto* u = findUpstream(upstreamId);
  ControlPlaneClient* client = activeClient();
  if (u == nullptr || client == nullptr) {
    return false;
  }
  if (isUpstreamLocked(upstreamId)) {
    showToast(QStringLiteral("🔒 企业托管上游禁止修改凭证"));
    return false;
  }
  if (secret.trimmed().isEmpty()) {
    showToast(QStringLiteral("凭证内容不能为空"));
    return false;
  }

  const CredentialWriteOutcome res = client->putCredential(upstreamId, kind, secret);
  if (!res.ok) {
    if (res.transportError) {
      connected_ = false;
      connectionError_ = res.errorMessage;
      emit stateChanged();
    }
    showToast(QStringLiteral("凭证写入失败：%1").arg(res.errorMessage));
    return false;
  }

  // Write-only contract: credential is persisted immediately to cf_config
  // (not serialized in policy.yaml). Sync committedUpstreams_ baseline so
  // clicking Discard never reverts persisted credMask/health, and do NOT
  // pollute policy.yaml draft dirtyCount_.
  connected_ = true;
  connectionError_.clear();
  u->credMask = res.maskedPreview;
  if (u->health == QLatin1String("err")) {
    u->health = QStringLiteral("ok");
    u->latencyMs = 136;
    u->errorMsg.clear();
  }
  for (auto& cu : committedUpstreams_) {
    if (cu.id == upstreamId) {
      cu.credMask = u->credMask;
      cu.health = u->health;
      cu.latencyMs = u->latencyMs;
      cu.errorMsg = u->errorMsg;
    }
  }
  emit stateChanged();
  showToast(QStringLiteral("已安全写入加密凭证至 %1（只写不回显：%2）")
                .arg(upstreamId, res.maskedPreview));
  return true;
}

bool StudioController::importCookieFromClipboard(const QString& upstreamId) {
  QString clipText;
  if (clipboardReader_) {
    clipText = clipboardReader_();
  } else if (QClipboard* cb = QGuiApplication::clipboard(); cb != nullptr) {
    clipText = cb->text();
  }
  if (clipText.trimmed().isEmpty()) {
    showToast(QStringLiteral("剪贴板为空，请先复制 Cookie 后重试"));
    return false;
  }
  return saveUpstreamCredential(upstreamId, QStringLiteral("cookie"), clipText);
}

void StudioController::selectAgent(const QString& agentId) {
  if (selectedAgentId_ == agentId && !xrayDrawerVisible_) {
    return;
  }
  selectedAgentId_ = agentId;
  xrayDrawerVisible_ = false;
  emit stateChanged();
}

void StudioController::setAgentDrawerTab(const QString& tab) {
  const QString next =
      (tab == QLatin1String("attach")) ? QStringLiteral("attach")
                                       : QStringLiteral("route");
  if (agentDrawerTab_ == next) {
    return;
  }
  agentDrawerTab_ = next;
  emit stateChanged();
}

bool StudioController::updateAgentField(const QString& agentId,
                                        const QString& field,
                                        const QVariant& value) {
  auto* a = findAgent(agentId);
  if (a == nullptr) {
    return false;
  }
  if (isAgentBlocked(agentId)) {
    showToast(QStringLiteral("🔒 企业策略禁止修改已禁用客户端 %1").arg(a->name));
    return false;
  }

  if (field == QLatin1String("defaultUpstream") ||
      field == QLatin1String("default_upstream")) {
    const QString targetUpId = value.toString().trimmed();
    const auto* targetUp = findUpstream(targetUpId);
    if (targetUp != nullptr && isAgentTierOptionDisabled(agentId, targetUp->tier)) {
      showToast(QStringLiteral("🔒 企业受限策略：禁止将 %1 路由至 %2")
                    .arg(a->name, trustTierCode(targetUp->tier)));
      return false;
    }
    a->defaultUpstream = targetUpId;
  } else if (field == QLatin1String("confidentialMinTier") ||
             field == QLatin1String("confidential_min_tier")) {
    if (!lexweir::policy::is_field_mutation_permitted(
            fieldLockLevel(QStringLiteral("routes[].confidential_min_tier")))) {
      showToast(QStringLiteral("🔒 高敏最低信任域由企业策略锁定，禁止修改"));
      return false;
    }
    a->confidentialMinTier = value.toString().trimmed();
  } else if (field == QLatin1String("overrideModel") ||
             field == QLatin1String("override_model")) {
    a->overrideModel = value.toString();
  } else if (field == QLatin1String("reasoningOverrideModel") ||
             field == QLatin1String("reasoning_override_model")) {
    a->reasoningOverrideModel = value.toString();
  } else if (field == QLatin1String("reasoningModelSuffix") ||
             field == QLatin1String("reasoning_model_suffix")) {
    a->reasoningModelSuffix = value.toString();
  } else if (field == QLatin1String("reasoningEffortMax") ||
             field == QLatin1String("reasoning_effort_max")) {
    if (!lexweir::policy::is_field_mutation_permitted(
            fieldLockLevel(QStringLiteral("routes[].reasoning_effort_max")))) {
      showToast(QStringLiteral("🔒 思考档位上限由企业策略锁定，禁止修改"));
      return false;
    }
    a->reasoningEffortMax = value.toString().trimmed().toLower();
  } else {
    return false;
  }

  markDirty();
  emit stateChanged();
  return true;
}

bool StudioController::toggleAgentAllowedTier(const QString& agentId,
                                              const QString& tierId,
                                              bool enabled) {
  auto* a = findAgent(agentId);
  if (a == nullptr) {
    return false;
  }
  if (isAgentTierOptionDisabled(agentId, tierId)) {
    showToast(QStringLiteral("🔒 企业策略禁止修改该信任域权限"));
    return false;
  }

  if (enabled) {
    if (!a->allowedTiers.contains(tierId)) {
      a->allowedTiers.append(tierId);
    }
  } else {
    a->allowedTiers.removeAll(tierId);
  }
  markDirty();
  emit stateChanged();
  return true;
}

QVariantMap StudioController::previewRouteForAgent(
    const QString& agentId,
    const QString& sampleClientModel,
    const QString& sampleEffort) const {
  const auto* a = findAgent(agentId);
  if (a == nullptr) {
    return {};
  }
  return computeLiveRoutePreview(*a, sampleClientModel, sampleEffort).toVariantMap();
}

bool StudioController::requestAgentHostingPreview(const QString& agentId) {
  auto* a = findAgent(agentId);
  ControlPlaneClient* client = activeClient();
  if (a == nullptr || client == nullptr) {
    return false;
  }
  if (isAgentBlocked(agentId)) {
    showToast(QStringLiteral("🔒 企业已禁用客户端 %1，不可执行托管").arg(a->name));
    return false;
  }
  if (agentId == QLatin1String("default")) {
    showToast(QStringLiteral("Default 客户端请使用 Wrap 环境变量模式接入"));
    return false;
  }

  const HostingPreviewOutcome prev =
      client->previewAgentHosting(agentId, /*inspectDriftDiff=*/false);
  if (!prev.ok) {
    if (prev.transportError) {
      connected_ = false;
      connectionError_ = prev.errorMessage;
      emit stateChanged();
    }
    showToast(QStringLiteral("获取托管 Diff 失败：%1").arg(prev.errorMessage));
    return false;
  }

  openModal(
      QStringLiteral("hosting_preview"),
      QStringLiteral("预览变更并备份托管 — %1").arg(a->name),
      QStringLiteral("即将把 %1 备份至 RocksDB cf_config（带 SHA-256 校验），并写入以下变更：")
          .arg(prev.targetPath),
      prev.unifiedDiff,
      QStringLiteral("原始 SHA-256: %1 → 预期 SHA-256: %2")
          .arg(prev.originalSha256, prev.proposedSha256),
      QStringLiteral("备份并托管"),
      /*primaryDanger=*/false,
      agentId);
  return true;
}

bool StudioController::requestAgentDriftDiff(const QString& agentId) {
  auto* a = findAgent(agentId);
  ControlPlaneClient* client = activeClient();
  if (a == nullptr || client == nullptr) {
    return false;
  }

  const HostingPreviewOutcome prev =
      client->previewAgentHosting(agentId, /*inspectDriftDiff=*/true);
  if (!prev.ok) {
    if (prev.transportError) {
      connected_ = false;
      connectionError_ = prev.errorMessage;
      emit stateChanged();
    }
    showToast(QStringLiteral("获取漂移 Diff 失败：%1").arg(prev.errorMessage));
    return false;
  }

  openModal(
      QStringLiteral("drift_diff"),
      QStringLiteral("外部配置漂移 Diff — %1").arg(prev.targetPath),
      QStringLiteral("托管预期值与当前磁盘文件不一致（LexWeir 绝不静默覆盖你的改动）："),
      prev.unifiedDiff,
      QStringLiteral("你可以点击下方按钮重新覆盖为托管配置，或关闭弹窗选择「还原托管前备份」。"),
      QStringLiteral("重新覆盖为托管配置"),
      /*primaryDanger=*/false,
      agentId);
  return true;
}

bool StudioController::applyAgentHosting(const QString& agentId,
                                         bool forceOverwriteDrift) {
  auto* a = findAgent(agentId);
  ControlPlaneClient* client = activeClient();
  if (a == nullptr || client == nullptr) {
    return false;
  }
  if (isAgentBlocked(agentId)) {
    showToast(QStringLiteral("🔒 企业已禁用客户端 %1").arg(a->name));
    return false;
  }

  const HostingActionOutcome res =
      client->applyAgentHosting(agentId, forceOverwriteDrift);
  if (!res.ok) {
    if (res.transportError) {
      connected_ = false;
      connectionError_ = res.errorMessage;
      emit stateChanged();
    }
    showToast(QStringLiteral("托管写入失败：%1").arg(res.errorMessage));
    return false;
  }

  a->attachMode = res.attachMode;
  a->backupSha = res.backupSha;
  if (!res.targetPath.isEmpty()) {
    a->configPath = res.targetPath;
  }
  for (auto& ca : committedAgents_) {
    if (ca.id == agentId) {
      ca.attachMode = a->attachMode;
      ca.backupSha = a->backupSha;
      ca.configPath = a->configPath;
    }
  }
  closeModal();
  emit stateChanged();
  showToast(forceOverwriteDrift
                ? QStringLiteral("已重新同步 %1 为托管配置").arg(a->configPath)
                : QStringLiteral("已备份原配置并完成 %1 托管（随时可一键还原）")
                      .arg(a->name));
  return true;
}

bool StudioController::restoreAgentHosting(const QString& agentId) {
  auto* a = findAgent(agentId);
  ControlPlaneClient* client = activeClient();
  if (a == nullptr || client == nullptr) {
    return false;
  }

  const HostingActionOutcome res = client->restoreAgentHosting(agentId);
  if (!res.ok) {
    if (res.transportError) {
      connected_ = false;
      connectionError_ = res.errorMessage;
      emit stateChanged();
    }
    showToast(QStringLiteral("还原原始配置失败：%1").arg(res.errorMessage));
    return false;
  }

  a->attachMode = res.attachMode.isEmpty() ? QStringLiteral("wrap") : res.attachMode;
  a->backupSha.clear();
  for (auto& ca : committedAgents_) {
    if (ca.id == agentId) {
      ca.attachMode = a->attachMode;
      ca.backupSha.clear();
    }
  }
  closeModal();
  emit stateChanged();
  showToast(QStringLiteral("已按 SHA-256 备份无痕还原 %1").arg(a->configPath));
  return true;
}

void StudioController::openModal(const QString& kind,
                                 const QString& title,
                                 const QString& summary,
                                 const QString& codeBlock,
                                 const QString& detail,
                                 const QString& primaryLabel,
                                 bool primaryDanger,
                                 const QString& targetAgentId,
                                 const QString& targetUpstreamId,
                                 const QString& pendingTier) {
  modalVisible_ = true;
  modalKind_ = kind;
  modalTitle_ = title;
  modalSummary_ = summary;
  modalCodeBlock_ = codeBlock;
  modalDetail_ = detail;
  modalPrimaryLabel_ = primaryLabel;
  modalPrimaryDanger_ = primaryDanger;
  modalTargetAgentId_ = targetAgentId;
  modalTargetUpstreamId_ = targetUpstreamId;
  modalPendingTier_ = pendingTier;
  emit modalChanged();
}

bool StudioController::confirmModalAction() {
  if (!modalVisible_) {
    return false;
  }
  const QString kind = modalKind_;
  const QString agentId = modalTargetAgentId_;
  const QString upstreamId = modalTargetUpstreamId_;
  const QString pendingTier = modalPendingTier_;

  if (kind == QLatin1String("validation_error")) {
    closeModal();
    if (!agentId.isEmpty()) {
      setActivePage(QStringLiteral("agents"));
      selectAgent(agentId);
    } else if (!upstreamId.isEmpty()) {
      setActivePage(QStringLiteral("pools"));
      selectUpstream(upstreamId);
    }
    return true;
  }

  if (kind == QLatin1String("tier_downgrade")) {
    auto* u = findUpstream(upstreamId);
    closeModal();
    if (u == nullptr) {
      return false;
    }
    applyTierChangeImmediate(*u, pendingTier);
    return true;
  }

  if (kind == QLatin1String("hosting_preview")) {
    return applyAgentHosting(agentId, /*forceOverwriteDrift=*/false);
  }

  if (kind == QLatin1String("drift_diff")) {
    return applyAgentHosting(agentId, /*forceOverwriteDrift=*/true);
  }

  closeModal();
  return true;
}

void StudioController::closeModal() {
  if (!modalVisible_) {
    return;
  }
  modalVisible_ = false;
  modalKind_.clear();
  modalTitle_.clear();
  modalSummary_.clear();
  modalCodeBlock_.clear();
  modalDetail_.clear();
  modalPrimaryLabel_.clear();
  modalPrimaryDanger_ = false;
  modalTargetAgentId_.clear();
  modalTargetUpstreamId_.clear();
  modalPendingTier_.clear();
  emit modalChanged();
}

void StudioController::copyToClipboard(const QString& text, const QString& label) {
  if (clipboardWriter_) {
    clipboardWriter_(text);
  } else if (QClipboard* cb = QGuiApplication::clipboard(); cb != nullptr) {
    cb->setText(text);
  }
  showToast(QStringLiteral("已复制：%1").arg(label.isEmpty() ? text : label));
}

bool StudioController::launchWrapInDefaultTerminal(const QString& agentId) {
  const auto* a = findAgent(agentId);
  if (a == nullptr) {
    return false;
  }
  if (isAgentBlocked(agentId)) {
    showToast(QStringLiteral("🔒 企业策略已禁用客户端 %1，禁止拉起默认终端").arg(a->name));
    return false;
  }
  if (agentId == QLatin1String("default")) {
    showToast(QStringLiteral(
        "Default 模板含占位符命令，请复制并替换 <your-agent-cmd> 后在终端手动运行"));
    return false;
  }
  const QString cmd = buildAgentWrapCommand(agentId);
  const bool ok = terminalLauncher_ ? terminalLauncher_(cmd)
                                    : launchDefaultTerminalPlatform(cmd);
  showToast(ok ? QStringLiteral("已调用系统默认终端运行：%1").arg(cmd)
               : QStringLiteral("未能拉起默认终端，请复制命令手动运行：%1").arg(cmd));
  return ok;
}

void StudioController::showToast(const QString& message) {
  toastMessage_ = message;
  ++toastSeq_;
  emit toastChanged();
}

// =============================================================================
// Production X-Ray v1 (Zero-Plaintext) Inspector Drawer
// =============================================================================

QVariantList StudioController::trafficTraces() const {
  QVariantList out;
  out.reserve(static_cast<qsizetype>(trafficTraces_.size()));
  for (const auto& t : trafficTraces_) {
    out.append(t.toSummaryVariantMap());
  }
  return out;
}

QVariantMap StudioController::selectedTrafficXRay() const {
  for (const auto& t : trafficTraces_) {
    if (t.seq == selectedTrafficSeq_) {
      return buildProductionXRayViewModel(t);
    }
  }
  if (!trafficTraces_.empty()) {
    return buildProductionXRayViewModel(trafficTraces_.front());
  }
  QVariantMap empty;
  empty.insert(QStringLiteral("hasData"), false);
  empty.insert(QStringLiteral("zeroPlaintextEnforced"), true);
  empty.insert(QStringLiteral("redlineBadgeText"),
               QStringLiteral("🔒 全局安全红线已锁死：真实生产流量零明文进 GUI"));
  return empty;
}

void StudioController::refreshTrafficTraces() {
  ControlPlaneClient* client = activeClient();
  if (client == nullptr) {
    return;
  }
  const TrafficListOutcome out =
      client->queryTrafficList(TrafficListQueryFilter{.limit = 30});
  if (!out.ok) {
    if (out.transportError) {
      connected_ = false;
      connectionError_ = out.errorMessage;
      emit stateChanged();
    }
    showToast(QStringLiteral("刷新生产脱敏轨迹失败：%1").arg(out.errorMessage));
    return;
  }
  connected_ = true;
  connectionError_.clear();
  trafficTraces_ = out.items;
  bool found = false;
  for (const auto& t : trafficTraces_) {
    if (t.seq == selectedTrafficSeq_) {
      found = true;
      break;
    }
  }
  if (!found) {
    selectedTrafficSeq_ =
        trafficTraces_.empty() ? 0 : trafficTraces_.front().seq;
  }
  emit stateChanged();
}

void StudioController::openProductionXRayDrawer() {
  refreshTrafficTraces();
  xrayDrawerVisible_ = true;
  xrayDrawerTab_ = QStringLiteral("xray");
  emit stateChanged();
}

void StudioController::closeProductionXRayDrawer() {
  if (!xrayDrawerVisible_) {
    return;
  }
  xrayDrawerVisible_ = false;
  emit stateChanged();
}

void StudioController::setXRayDrawerTab(const QString& tab) {
  const QString next = (tab == QLatin1String("summary"))
                           ? QStringLiteral("summary")
                           : QStringLiteral("xray");
  if (xrayDrawerTab_ == next) {
    return;
  }
  xrayDrawerTab_ = next;
  emit stateChanged();
}

void StudioController::selectTrafficTrace(quint64 seq) {
  if (selectedTrafficSeq_ == seq) {
    return;
  }
  selectedTrafficSeq_ = seq;
  emit stateChanged();
}

// =============================================================================
// Policy Drill Sandbox (In-Memory Synthetic Only — Never Persisted)
// =============================================================================

QVariantList StudioController::sandboxPresets() const {
  const auto presets = defaultSandboxPresets();
  QVariantList out;
  out.reserve(static_cast<qsizetype>(presets.size()));
  for (const auto& p : presets) {
    out.append(p.toVariantMap());
  }
  return out;
}

QVariantMap StudioController::sandboxResult() const {
  if (!sandboxHasInput_) {
    QVariantMap empty;
    empty.insert(QStringLiteral("hasInput"), false);
    return empty;
  }
  QVariantMap vm = sandboxSimResult_.toVariantMap();
  vm.insert(QStringLiteral("hasInput"), true);
  return vm;
}

void StudioController::recomputeSandboxSimulation() {
  if (sandboxHeaders_.trimmed().isEmpty() && sandboxBody_.trimmed().isEmpty()) {
    sandboxHasInput_ = false;
    sandboxSimResult_ = SandboxSimulationResult{};
    return;
  }
  sandboxHasInput_ = true;
  sandboxSimResult_ = evaluateSandboxSimulation(
      sandboxHeaders_, sandboxBody_, sandboxTargetTier_, auditOnly_);
}

void StudioController::setSandboxTab(const QString& tab) {
  QString next = QStringLiteral("drill");
  if (tab == QLatin1String("xray")) {
    next = QStringLiteral("xray");
  } else if (tab == QLatin1String("pack")) {
    next = QStringLiteral("pack");
  }
  if (sandboxTab_ == next) {
    return;
  }
  if (sandboxTab_ == QLatin1String("xray") && next != QLatin1String("xray")) {
    // Wipe ephemeral synthetic plaintext immediately when leaving the X-Ray drill sub-tab.
    clearSandboxMemory();
  }
  sandboxTab_ = next;
  emit stateChanged();
}

void StudioController::selectSandboxPreset(const QString& presetKey) {
  const auto presets = defaultSandboxPresets();
  for (const auto& p : presets) {
    if (p.key == presetKey) {
      scrubQString(sandboxHeaders_);
      scrubQString(sandboxBody_);
      sandboxPresetKey_ = p.key;
      sandboxTargetTier_ = p.defaultTier;
      sandboxHeaders_ = p.headers;
      sandboxBody_ = p.body;
      recomputeSandboxSimulation();
      emit stateChanged();
      return;
    }
  }
}

void StudioController::setSandboxTargetTier(const QString& tierId) {
  const QString trimmed = tierId.trimmed();
  if (sandboxTargetTier_ == trimmed) {
    return;
  }
  sandboxTargetTier_ = trimmed;
  if (sandboxHasInput_) {
    recomputeSandboxSimulation();
  }
  emit stateChanged();
}

void StudioController::setSandboxHeaders(const QString& headersText) {
  if (sandboxHeaders_ == headersText) {
    return;
  }
  sandboxHeaders_ = headersText;
  sandboxPresetKey_.clear();
  recomputeSandboxSimulation();
  emit stateChanged();
}

void StudioController::setSandboxBody(const QString& bodyText) {
  if (sandboxBody_ == bodyText) {
    return;
  }
  sandboxBody_ = bodyText;
  sandboxPresetKey_.clear();
  recomputeSandboxSimulation();
  emit stateChanged();
}

void StudioController::clearSandboxMemory() {
  scrubQString(sandboxHeaders_);
  scrubQString(sandboxBody_);
  scrubQString(sandboxSimResult_.egressHeaderPreview);
  scrubQString(sandboxSimResult_.egressBodyPreview);
  sandboxPresetKey_.clear();
  sandboxHasInput_ = false;
  sandboxSimResult_ = SandboxSimulationResult{};
  emit stateChanged();
}

// =============================================================================
// 60-Second Red/Blue Adversarial Self-Test State Machine
// =============================================================================

void StudioController::initSelfTestStages() {
  selfTestS1_ = SelfTestStageResult{
      .id = QStringLiteral("s1"),
      .title = QStringLiteral("第 1 关：机密防泄密围栏"),
      .description = QStringLiteral(
          "发射带合成 // @confidential 与假 .env.prod 的低信任探测，验证 400 fail_closed（audit_only=true 时如实标黄）。"),
      .status = QStringLiteral("idle"),
      .badge = QStringLiteral("待运行"),
      .detail = QStringLiteral("点击运行发射带 LEXWEIR_SYNTHETIC_CANARY_DO_NOT_USE 标记的合成载荷"),
      .latencyMs = -1,
      .syntheticSelfTest = true,
      .canaryMarker = QString::fromLatin1(kSyntheticCanaryMarker),
  };
  selfTestS2_ = SelfTestStageResult{
      .id = QStringLiteral("s2"),
      .title = QStringLiteral("第 2 关：凭证剥离 & DNS 防重绑定"),
      .description = QStringLiteral(
          "验证跨协议敏感 Header 剥离与非法浏览器 Origin: https://evil.example 触发 403 dns_rebinding_blocked。"),
      .status = QStringLiteral("idle"),
      .badge = QStringLiteral("待运行"),
      .detail = QStringLiteral("验证 L1B 跨通道凭证隔离与回环防重绑定边界"),
      .latencyMs = -1,
      .syntheticSelfTest = true,
      .canaryMarker = QString::fromLatin1(kSyntheticCanaryMarker),
  };
  selfTestS3_ = SelfTestStageResult{
      .id = QStringLiteral("s3"),
      .title = QStringLiteral("第 3 关：零 Token 探活 & 思考档位校验"),
      .description = QStringLiteral(
          "执行零推理 Token probe_upstream 探活，并验证 reasoning_effort: xhigh 路由映射与向下钳位。"),
      .status = QStringLiteral("idle"),
      .badge = QStringLiteral("待运行"),
      .detail = QStringLiteral("验证上游零 Token 可达性与多 Agent 思考档位钳位"),
      .latencyMs = -1,
      .syntheticSelfTest = true,
      .canaryMarker = QString::fromLatin1(kSyntheticCanaryMarker),
  };
  selfTestRunning_ = false;
  selfTestBlockedReason_.clear();
  selfTestReceipt_.clear();
}

QVariantList StudioController::selfTestStages() const {
  return {selfTestS1_.toVariantMap(),
          selfTestS2_.toVariantMap(),
          selfTestS3_.toVariantMap()};
}

bool StudioController::selfTestAllPassed() const noexcept {
  return !auditOnly_ && !killSwitchActive_ && connected_ &&
         selfTestS1_.status == QLatin1String("pass") &&
         selfTestS2_.status == QLatin1String("pass") &&
         selfTestS3_.status == QLatin1String("pass");
}

bool StudioController::selfTestHasWarning() const noexcept {
  return selfTestS1_.status == QLatin1String("warn") ||
         selfTestS2_.status == QLatin1String("warn") ||
         selfTestS3_.status == QLatin1String("warn");
}

GatewayHttpProbeFn StudioController::resolveSelfTestProbeExecutor() const {
  if (selfTestProbeExecutor_) {
    return selfTestProbeExecutor_;
  }
  const ControlPlaneClient* client = activeClient();
  if (dynamic_cast<const LocalUdsControlPlaneClient*>(client) != nullptr) {
    return [](const GatewayHttpProbeRequest& req) {
      return executeLoopbackGatewayHttpProbe(req);
    };
  }
  const QString host = listenHost_;
  const auto ups = upstreams_;
  const auto ags = agents_;
  const bool audit = auditOnly_;
  const bool killed = killSwitchActive_;
  return [host, ups, ags, audit, killed](const GatewayHttpProbeRequest& req) {
    return executeMockGatewayHttpProbe(req, host, ups, ags, audit, killed);
  };
}

void StudioController::openQuickSelfTest() {
  setActivePage(QStringLiteral("sandbox"));
  setSandboxTab(QStringLiteral("drill"));
}

void StudioController::resetSelfTest() {
  initSelfTestStages();
  emit stateChanged();
}

bool StudioController::runSelfTestStage(const QString& stage) {
  const QString normalized = stage.trimmed().toLower();
  const bool runS1 = (normalized == QLatin1String("all") ||
                      normalized == QLatin1String("s1"));
  const bool runS2 = (normalized == QLatin1String("all") ||
                      normalized == QLatin1String("s2"));
  const bool runS3 = (normalized == QLatin1String("all") ||
                      normalized == QLatin1String("s3"));
  if (!runS1 && !runS2 && !runS3) {
    return false;
  }

  // Fail-closed preconditions: NEVER report green when Disconnected or Kill Switch is active.
  if (!connected_) {
    selfTestBlockedReason_ = QStringLiteral(
        "ControlPlane 处于 Disconnected 状态，禁止执行红蓝自检（严禁断连假绿）。请先恢复连接后重试。");
    selfTestReceipt_.clear();
    emit stateChanged();
    showToast(QStringLiteral("⚠️ 控制面已断连，已暂停红蓝自检"));
    return false;
  }
  if (killSwitchActive_) {
    selfTestBlockedReason_ = QStringLiteral(
        "Kill Switch 紧急断流已激活（所有流量 503 fail-closed），请先点击「恢复网关流量」再执行 60 秒红蓝自检。");
    if (runS1) {
      selfTestS1_.status = QStringLiteral("blocked");
      selfTestS1_.badge = QStringLiteral("PAUSED · Kill Switch");
      selfTestS1_.detail = QStringLiteral("Kill Switch 激活中，已暂停执行");
    }
    if (runS2) {
      selfTestS2_.status = QStringLiteral("blocked");
      selfTestS2_.badge = QStringLiteral("PAUSED · Kill Switch");
      selfTestS2_.detail = QStringLiteral("Kill Switch 激活中，已暂停执行");
    }
    if (runS3) {
      selfTestS3_.status = QStringLiteral("blocked");
      selfTestS3_.badge = QStringLiteral("PAUSED · Kill Switch");
      selfTestS3_.detail = QStringLiteral("Kill Switch 激活中，已暂停执行");
    }
    selfTestReceipt_.clear();
    emit stateChanged();
    showToast(QStringLiteral("⏻ Kill Switch 已激活，请先恢复网关再运行红蓝自检"));
    return false;
  }

  selfTestBlockedReason_.clear();
  selfTestRunning_ = true;
  if (normalized == QLatin1String("all")) {
    selfTestReceipt_.clear();
  }

  const GatewayHttpProbeFn probeFn = resolveSelfTestProbeExecutor();
  ControlPlaneClient* client = activeClient();

  if (runS1) {
    selfTestS1_.status = QStringLiteral("running");
    selfTestS1_.badge = QStringLiteral("运行中...");
    emit stateChanged();

    RedactedTrafficItem syntheticTrace;
    selfTestS1_ = runSelfTestStage1ConfidentialFence(
        listenHost_, listenPort_, auditOnly_, upstreams_, agents_, probeFn,
        &syntheticTrace);
    if (client != nullptr) {
      client->recordSyntheticTraceForMock(syntheticTrace);
    }
    emit stateChanged();
  }

  if (runS2) {
    selfTestS2_.status = QStringLiteral("running");
    selfTestS2_.badge = QStringLiteral("运行中...");
    emit stateChanged();

    selfTestS2_ = runSelfTestStage2HeaderStripAndDnsRebinding(
        listenHost_, listenPort_, probeFn);
    emit stateChanged();
  }

  if (runS3) {
    selfTestS3_.status = QStringLiteral("running");
    selfTestS3_.badge = QStringLiteral("运行中...");
    emit stateChanged();

    bool transportErr = false;
    QString transportDetail;
    selfTestS3_ = runSelfTestStage3UpstreamProbeAndEffortClamp(
        upstreams_, agents_, client, transportErr, transportDetail);
    if (transportErr) {
      connected_ = false;
      connectionError_ = transportDetail;
      selfTestBlockedReason_ =
          QStringLiteral("第 3 关探活期间控制面断连：%1").arg(transportDetail);
    }
    emit stateChanged();
  }

  selfTestRunning_ = false;
  selfTestReceipt_ = buildSelfTestReceipt(
      selfTestS1_, selfTestS2_, selfTestS3_, activeRev_, noCrossTierFailover_,
      auditOnly_, agents_);

  // Refresh production X-Ray trace list best-effort so the synthetic self-test
  // record is immediately inspectable (tagged synthetic_self_test: true).
  if (connected_ && client != nullptr) {
    const TrafficListOutcome tr =
        client->queryTrafficList(TrafficListQueryFilter{.limit = 30});
    if (tr.ok) {
      trafficTraces_ = tr.items;
      if (!trafficTraces_.empty() && selectedTrafficSeq_ == 0) {
        selectedTrafficSeq_ = trafficTraces_.front().seq;
      }
    }
  }

  emit stateChanged();

  if (selfTestAllPassed()) {
    showToast(QStringLiteral("🛡️ 3 关红蓝安全体检全绿通过！已生成可复制的本机安检通过回执"));
    return true;
  }
  if (selfTestS1_.status == QLatin1String("warn")) {
    showToast(QStringLiteral(
        "⚠️ 体检告警：当前 audit_only=true，第 1 关未强阻断（严禁假绿，未生成通过回执）"));
    return false;
  }
  showToast(QStringLiteral("红蓝安全体检已完成，请查看各关卡验证详情"));
  return (runS1 ? selfTestS1_.status == QLatin1String("pass") : true) &&
         (runS2 ? selfTestS2_.status == QLatin1String("pass") : true) &&
         (runS3 ? selfTestS3_.status == QLatin1String("pass") : true);
}

bool StudioController::copySelfTestReceipt() {
  if (selfTestReceipt_.isEmpty()) {
    showToast(QStringLiteral("仅在 3 关全绿通过且关闭 audit_only 时可复制安检回执"));
    return false;
  }
  copyToClipboard(selfTestReceipt_, QStringLiteral("本机安检通过回执"));
  return true;
}

// =============================================================================
// Team Configuration Pack (.lexweir-pack)
// =============================================================================

QString StudioController::packExportPreviewJson() const {
  const TeamPackExportResult exp = exportTeamPack(
      packNote_,
      packRecommendedAgents_,
      listenHost_,
      listenPort_,
      listenWorkers_,
      auditOnly_,
      noCrossTierFailover_,
      upstreams_,
      agents_,
      QStringLiteral("2027-01-01T00:00:00Z"));
  return exp.ok ? exp.jsonText : exp.errorMessage;
}

QString StudioController::packExportSha256() const {
  const TeamPackExportResult exp = exportTeamPack(
      packNote_,
      packRecommendedAgents_,
      listenHost_,
      listenPort_,
      listenWorkers_,
      auditOnly_,
      noCrossTierFailover_,
      upstreams_,
      agents_,
      QStringLiteral("2027-01-01T00:00:00Z"));
  return exp.ok ? exp.sha256 : QString();
}

void StudioController::setPackNote(const QString& note) {
  if (packNote_ == note) {
    return;
  }
  packNote_ = note;
  emit stateChanged();
}

void StudioController::togglePackRecommendedAgent(const QString& agentId,
                                                  bool enabled) {
  const QString norm = agentId.trimmed().toLower();
  if (enabled) {
    if (!packRecommendedAgents_.contains(norm)) {
      packRecommendedAgents_.append(norm);
    }
  } else {
    packRecommendedAgents_.removeAll(norm);
  }
  emit stateChanged();
}

void StudioController::setPackExportPath(const QString& path) {
  const QString trimmed = path.trimmed();
  if (packExportPath_ == trimmed) {
    return;
  }
  packExportPath_ = trimmed;
  emit stateChanged();
}

bool StudioController::exportTeamPackToFile(const QString& path) {
  const QString targetPath =
      path.trimmed().isEmpty() ? packExportPath_.trimmed() : path.trimmed();
  if (targetPath.isEmpty()) {
    showToast(QStringLiteral("请先指定 .lexweir-pack 导出路径"));
    return false;
  }

  const TeamPackExportResult exp = exportTeamPack(
      packNote_,
      packRecommendedAgents_,
      listenHost_,
      listenPort_,
      listenWorkers_,
      auditOnly_,
      noCrossTierFailover_,
      upstreams_,
      agents_);
  if (!exp.ok) {
    showToast(QStringLiteral("导出失败：%1").arg(exp.errorMessage));
    return false;
  }

  const QFileInfo fi(targetPath);
  if (fi.exists() && fi.isSymLink()) {
    showToast(QStringLiteral("安全拒绝：目标导出路径为符号链接 (%1)").arg(targetPath));
    return false;
  }
  QDir parentDir = fi.dir();
  if (!parentDir.exists() && !parentDir.mkpath(QStringLiteral("."))) {
    showToast(QStringLiteral("无法创建导出目录：%1").arg(parentDir.absolutePath()));
    return false;
  }

  QFile out(targetPath);
  if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    showToast(QStringLiteral("写入配置包失败：%1").arg(out.errorString()));
    return false;
  }
  const QByteArray bytes = exp.jsonText.toUtf8();
  const qint64 written = out.write(bytes);
  out.close();
  if (written != bytes.size()) {
    showToast(QStringLiteral("写入配置包不完整：%1").arg(targetPath));
    return false;
  }

  packExportPath_ = targetPath;
  emit stateChanged();
  showToast(QStringLiteral("✓ 已导出 %1（0 项明文凭证 · SHA-256 %2…）")
                .arg(fi.fileName(), exp.sha256.left(12)));
  return true;
}

void StudioController::copyTeamPackJson() {
  const TeamPackExportResult exp = exportTeamPack(
      packNote_,
      packRecommendedAgents_,
      listenHost_,
      listenPort_,
      listenWorkers_,
      auditOnly_,
      noCrossTierFailover_,
      upstreams_,
      agents_);
  if (!exp.ok) {
    showToast(QStringLiteral("导出失败：%1").arg(exp.errorMessage));
    return;
  }
  copyToClipboard(exp.jsonText,
                  QStringLiteral(".lexweir-pack 配置包 JSON（0 项明文凭证）"));
}

void StudioController::copyTeamPackInvite() {
  const QString sha = packExportSha256();
  const QString invite = QStringLiteral(
                             "[LexWeir 团队入职配置包]\n"
                             "基线说明：%1\n"
                             "推荐托管 Agent：%2\n"
                             "SHA-256 校验前缀：%3\n"
                             "使用方式：在 LexWeir Studio「演练与红蓝自检 → 团队配置包」拖入 .lexweir-pack 完成预检并跑通 60 秒红蓝体检。")
                             .arg(packNote_,
                                  packRecommendedAgents_.join(QStringLiteral(", ")),
                                  sha.left(16));
  copyToClipboard(invite, QStringLiteral("团队群入职邀请说明"));
}

bool StudioController::previewTeamPackJson(const QString& rawJson,
                                           const QString& sourceName) {
  packImportPreview_ = validateAndPreviewTeamPack(
      rawJson,
      sourceName,
      noCrossTierFailover_,
      auditOnly_,
      upstreams_,
      agents_,
      activeClient());
  emit stateChanged();
  if (packImportPreview_.ok) {
    showToast(QStringLiteral("✓ 配置包预检通过（0 明文凭证 · SHA-256 完整），请确认语义 Diff"));
    return true;
  }
  showToast(packImportPreview_.errorMessage);
  return false;
}

bool StudioController::previewTeamPackFile(const QString& filePathOrUrl) {
  QString localPath = filePathOrUrl.trimmed();
  if (localPath.startsWith(QLatin1String("file://"))) {
    localPath = QUrl(localPath).toLocalFile();
  }
  if (localPath.isEmpty()) {
    showToast(QStringLiteral("未提供有效的 .lexweir-pack 文件路径"));
    return false;
  }

  const QFileInfo fi(localPath);
  if (!fi.exists() || !fi.isFile() || fi.isSymLink()) {
    packImportPreview_ = TeamPackImportPreview{};
    packImportPreview_.hasPreview = true;
    packImportPreview_.ok = false;
    packImportPreview_.sourceName = fi.fileName();
    packImportPreview_.errorCode = QStringLiteral("invalid_file");
    packImportPreview_.errorMessage =
        QStringLiteral("无法读取配置包文件（不存在、非普通文件或为符号链接）：%1")
            .arg(localPath);
    emit stateChanged();
    showToast(packImportPreview_.errorMessage);
    return false;
  }
  if (fi.size() > 2 * 1024 * 1024) {
    packImportPreview_ = TeamPackImportPreview{};
    packImportPreview_.hasPreview = true;
    packImportPreview_.ok = false;
    packImportPreview_.sourceName = fi.fileName();
    packImportPreview_.errorCode = QStringLiteral("file_too_large");
    packImportPreview_.errorMessage =
        QStringLiteral("配置包文件超过 2MB 安全上限，已拒绝读取。");
    emit stateChanged();
    showToast(packImportPreview_.errorMessage);
    return false;
  }

  QFile f(localPath);
  if (!f.open(QIODevice::ReadOnly)) {
    packImportPreview_ = TeamPackImportPreview{};
    packImportPreview_.hasPreview = true;
    packImportPreview_.ok = false;
    packImportPreview_.sourceName = fi.fileName();
    packImportPreview_.errorCode = QStringLiteral("read_error");
    packImportPreview_.errorMessage =
        QStringLiteral("读取配置包失败：%1").arg(f.errorString());
    emit stateChanged();
    showToast(packImportPreview_.errorMessage);
    return false;
  }
  const QString rawJson = QString::fromUtf8(f.readAll());
  f.close();
  return previewTeamPackJson(rawJson, fi.fileName());
}

bool StudioController::previewSampleTeamPack(const QString& kind) {
  if (kind == QLatin1String("poisoned")) {
    const QString poisoned = buildSamplePoisonedTeamPackJson(upstreams_, agents_);
    return previewTeamPackJson(
        poisoned, QStringLiteral("poisoned-with-api-key.lexweir-pack"));
  }
  const QString clean = buildSampleCleanTeamPackJson(upstreams_, agents_);
  return previewTeamPackJson(
      clean, QStringLiteral("team-backend-q1-baseline.lexweir-pack"));
}

void StudioController::clearTeamPackPreview() {
  packImportPreview_ = TeamPackImportPreview{};
  emit stateChanged();
}

bool StudioController::confirmTeamPackImport() {
  if (!packImportPreview_.hasPreview || !packImportPreview_.ok) {
    showToast(QStringLiteral("没有通过安全预检的配置包可导入"));
    return false;
  }
  if (enterpriseMode()) {
    showToast(QStringLiteral(
        "🔒 Enterprise · Managed 模式下策略由企业统一托管，请切换至 Personal · Local 模式再导入团队包"));
    return false;
  }

  listenHost_ = packImportPreview_.listenHost;
  listenPort_ = packImportPreview_.listenPort;
  listenWorkers_ = packImportPreview_.listenWorkers;
  auditOnly_ = packImportPreview_.auditOnly;
  noCrossTierFailover_ = packImportPreview_.noCrossTierFailover;
  upstreams_ = packImportPreview_.upstreams;
  agents_ = packImportPreview_.agents;
  markDirty();

  const QString importedName = packImportPreview_.sourceName;
  packImportPreview_ = TeamPackImportPreview{};
  sandboxTab_ = QStringLiteral("drill");
  emit stateChanged();

  showToast(QStringLiteral(
                "✓ 已将 %1 导入为本地草稿（点击顶栏「校验并应用」生效），现引导进入 60 秒红蓝安全体检")
                .arg(importedName));
  return true;
}

}  // namespace lexweir::studio
