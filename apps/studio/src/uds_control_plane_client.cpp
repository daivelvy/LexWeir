#include "uds_control_plane_client.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>

#include <algorithm>

namespace lexweir::studio {
namespace {

[[nodiscard]] lexweir::policy::FieldPermissionLevel parsePermissionLevel(
    const QString& label) noexcept {
  if (label == QLatin1String("locked")) {
    return lexweir::policy::FieldPermissionLevel::kLocked;
  }
  if (label == QLatin1String("constrained")) {
    return lexweir::policy::FieldPermissionLevel::kConstrained;
  }
  return lexweir::policy::FieldPermissionLevel::kEditable;
}

void scrubByteArray(QByteArray& buf) noexcept {
  if (!buf.isEmpty()) {
    volatile char* p = buf.data();
    for (qsizetype i = 0; i < buf.size(); ++i) {
      p[i] = 0;
    }
    buf.clear();
  }
}

[[nodiscard]] AgentRouteItem makeBaseAgentRouteItem(const QString& rawAgentId) {
  const QString normalized =
      (rawAgentId == QLatin1String("openai_generic"))
          ? QStringLiteral("default")
          : rawAgentId.trimmed();
  AgentRouteItem a;
  a.id = normalized;
  if (normalized == QLatin1String("zcode")) {
    a.name = QStringLiteral("ZCode");
    a.icon = QStringLiteral("ZC");
  } else if (normalized == QLatin1String("claude")) {
    a.name = QStringLiteral("Claude Code");
    a.icon = QStringLiteral("CC");
  } else if (normalized == QLatin1String("codex")) {
    a.name = QStringLiteral("Codex CLI");
    a.icon = QStringLiteral("CX");
  } else if (normalized == QLatin1String("gemini")) {
    a.name = QStringLiteral("Gemini CLI");
    a.icon = QStringLiteral("GM");
  } else if (normalized == QLatin1String("default")) {
    a.name = QStringLiteral("Default / 其他兼容客户端");
    a.icon = QStringLiteral("DF");
  } else {
    a.name = normalized;
    a.icon = normalized.left(2).toUpper();
  }
  a.configPath = defaultAgentConfigPath(normalized);
  a.attachMode = QStringLiteral("wrap");
  return a;
}

}  // namespace

LocalUdsControlPlaneClient::LocalUdsControlPlaneClient(QString socketPath,
                                                       QString tokenFilePath,
                                                       int timeoutMs)
    : socketPath_(socketPath.isEmpty() ? resolveDefaultSocketPath()
                                       : std::move(socketPath)),
      tokenFilePath_(tokenFilePath.isEmpty()
                         ? resolveDefaultTokenPath(socketPath_)
                         : std::move(tokenFilePath)),
      timeoutMs_(timeoutMs > 0 ? timeoutMs : 2500) {}

QString LocalUdsControlPlaneClient::resolveDefaultSocketPath() {
  const QString envOverride =
      QString::fromLocal8Bit(qgetenv("LEXWEIR_CONTROL_SOCK")).trimmed();
  if (!envOverride.isEmpty()) {
    return envOverride;
  }
  return QDir::homePath() + QStringLiteral("/.lexweir/ctl.sock");
}

QString LocalUdsControlPlaneClient::resolveDefaultTokenPath(
    const QString& socketPath) {
  const QString envOverride =
      QString::fromLocal8Bit(qgetenv("LEXWEIR_CONTROL_TOKEN_FILE")).trimmed();
  if (!envOverride.isEmpty()) {
    return envOverride;
  }
  const QFileInfo fi(socketPath);
  return fi.dir().filePath(QStringLiteral("ctl.token"));
}

QString LocalUdsControlPlaneClient::transportDescription() const {
  return QStringLiteral("Local UDS (%1)").arg(socketPath_);
}

QString LocalUdsControlPlaneClient::loadSessionToken() const {
  const QString envTok =
      QString::fromLocal8Bit(qgetenv("LEXWEIR_CONTROL_TOKEN")).trimmed();
  if (!envTok.isEmpty()) {
    return envTok;
  }
  QFile f(tokenFilePath_);
  if (!f.open(QIODevice::ReadOnly)) {
    return {};
  }
  QByteArray raw = f.read(4096);
  f.close();
  const QString token = QString::fromUtf8(raw).trimmed();
  scrubByteArray(raw);
  return token;
}

bool LocalUdsControlPlaneClient::sendRequest(const QVariantMap& payload,
                                             QVariantMap& responseOut,
                                             bool& transportErrorOut,
                                             QString& errorOut) const {
  transportErrorOut = false;
  responseOut.clear();
  errorOut.clear();

  QVariantMap wire = payload;
  const QString token = loadSessionToken();
  if (!token.isEmpty() && !wire.contains(QStringLiteral("token"))) {
    wire.insert(QStringLiteral("token"), token);
  }

  QLocalSocket sock;
  sock.connectToServer(socketPath_, QIODevice::ReadWrite);
  if (!sock.waitForConnected(timeoutMs_)) {
    transportErrorOut = true;
    errorOut = QStringLiteral("无法连接 lexweird (%1): %2")
                   .arg(socketPath_, sock.errorString());
    return false;
  }

  QByteArray reqBytes =
      QJsonDocument(QJsonObject::fromVariantMap(wire)).toJson(QJsonDocument::Compact);
  reqBytes.append('\n');

  const qint64 written = sock.write(reqBytes);
  const bool flushed = (written == reqBytes.size()) && sock.waitForBytesWritten(timeoutMs_);
  scrubByteArray(reqBytes);

  if (!flushed) {
    transportErrorOut = true;
    errorOut = QStringLiteral("写入控制面 IPC 请求失败: %1").arg(sock.errorString());
    sock.abort();
    return false;
  }

  QByteArray respBuf;
  while (!respBuf.contains('\n')) {
    if (!sock.waitForReadyRead(timeoutMs_)) {
      if (respBuf.isEmpty()) {
        transportErrorOut = true;
        errorOut =
            QStringLiteral("读取控制面 IPC 响应超时: %1").arg(sock.errorString());
        sock.abort();
        return false;
      }
      break;
    }
    respBuf.append(sock.readAll());
    if (respBuf.size() > 2 * 1024 * 1024) {
      transportErrorOut = true;
      errorOut = QStringLiteral("控制面 IPC 响应超出 2MB 安全上限");
      sock.abort();
      return false;
    }
  }
  sock.disconnectFromServer();

  const qsizetype nl = respBuf.indexOf('\n');
  const QByteArray line = (nl >= 0) ? respBuf.left(nl) : respBuf;
  QJsonParseError parseErr{};
  const QJsonDocument doc = QJsonDocument::fromJson(line, &parseErr);
  scrubByteArray(respBuf);

  if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
    transportErrorOut = true;
    errorOut = QStringLiteral("控制面返回了无效 JSON: %1").arg(parseErr.errorString());
    return false;
  }

  responseOut = doc.object().toVariantMap();
  return true;
}

ControlPlaneSnapshot LocalUdsControlPlaneClient::fetchSnapshot() {
  ControlPlaneSnapshot snap;
  snap.modeLabel = QStringLiteral("Personal · Local");
  snap.storageHeadline = QStringLiteral("Local · RocksDB (4 CFs)");
  snap.storageEndpoint = QStringLiteral("IPC: %1").arg(socketPath_);
  snap.storageDetail = QStringLiteral("Data Plane: RCU 只读快照");

  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("status_query"));
  req.insert(QStringLiteral("include_upstreams"), true);
  req.insert(QStringLiteral("include_routes"), true);
  req.insert(QStringLiteral("include_field_permissions"), true);

  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    snap.connected = false;
    snap.gatewayRunning = false;
    snap.errorMessage = err;
    return snap;
  }

  if (!resp.value(QStringLiteral("ok")).toBool()) {
    snap.connected = false;
    snap.gatewayRunning = false;
    snap.errorMessage = resp.value(QStringLiteral("error_message")).toString();
    return snap;
  }

  // Fail closed if the daemon returned only a partial runtime status projection
  // without full upstream config or routes[], preventing lossless publish clobber.
  const QVariantList liveUps = resp.value(QStringLiteral("upstreams")).toList();
  for (const QVariant& item : liveUps) {
    const QVariantMap um = item.toMap();
    if (!um.contains(QStringLiteral("host")) ||
        um.value(QStringLiteral("host")).toString().trimmed().isEmpty()) {
      snap.connected = false;
      snap.gatewayRunning = false;
      snap.errorMessage = QStringLiteral(
          "控制面 status_query 未返回完整上游配置（缺少 host），已拒绝加载以防覆盖本地策略");
      return snap;
    }
  }
  if (!resp.contains(QStringLiteral("routes"))) {
    snap.connected = false;
    snap.gatewayRunning = false;
    snap.errorMessage = QStringLiteral(
        "控制面 status_query 未返回 routes[] 配置，已拒绝加载以防覆盖本地策略");
    return snap;
  }

  snap.connected = true;
  snap.gatewayRunning = resp.value(QStringLiteral("gateway_running")).toBool();
  snap.killSwitchActive = resp.value(QStringLiteral("kill_switch_active")).toBool();
  snap.auditOnly = resp.value(QStringLiteral("audit_only")).toBool();
  snap.noCrossTierFailover =
      resp.value(QStringLiteral("no_cross_tier_failover"), true).toBool();
  snap.activeRev = resp.value(QStringLiteral("active_rev")).toULongLong();
  snap.listenHost =
      resp.value(QStringLiteral("listen_host"), QStringLiteral("127.0.0.1")).toString();
  snap.listenPort = resp.value(QStringLiteral("listen_port"), 3425).toInt();
  snap.listenWorkers =
      std::clamp(resp.value(QStringLiteral("listen_workers"), 2).toInt(), 1, 256);
  snap.supportedCapabilitiesMask =
      resp.value(QStringLiteral("supported_capabilities_mask"),
                 static_cast<qulonglong>(lexweir::policy::kAllMvp11CapabilitiesMask))
          .toULongLong();
  snap.gatewayOverheadP99Us =
      resp.value(QStringLiteral("gateway_overhead_p99_us"), 0).toULongLong();
  snap.droppedTraceCount =
      resp.value(QStringLiteral("dropped_trace_count"), 0).toULongLong();
  snap.totalRequests =
      resp.value(QStringLiteral("total_requests"), 0).toULongLong();
  snap.policyBlockedRequests =
      resp.value(QStringLiteral("policy_blocked_requests"), 0).toULongLong();
  snap.policyAuditedRequests =
      resp.value(QStringLiteral("policy_audited_requests"), 0).toULongLong();

  // Map field permissions from live status_query.
  const QVariantList perms = resp.value(QStringLiteral("field_permissions")).toList();
  for (const QVariant& item : perms) {
    const QVariantMap pm = item.toMap();
    snap.fieldPermissions.push_back(FieldPermissionInfo{
        .fieldPath = pm.value(QStringLiteral("field_path")).toString(),
        .level = parsePermissionLevel(pm.value(QStringLiteral("level")).toString()),
        .constraintSummary = pm.value(QStringLiteral("constraint_summary")).toString(),
        .lockedBy = pm.value(QStringLiteral("locked_by")).toString(),
        .reason = pm.value(QStringLiteral("reason")).toString(),
    });
  }

  // Query write-only credential masks (best effort).
  QMap<QString, QString> masks;
  {
    QVariantMap credReq;
    credReq.insert(QStringLiteral("op"), QStringLiteral("list_credentials"));
    QVariantMap credResp;
    bool tErr = false;
    QString cErr;
    if (sendRequest(credReq, credResp, tErr, cErr) &&
        credResp.value(QStringLiteral("ok")).toBool()) {
      for (const QVariant& item :
           credResp.value(QStringLiteral("credentials")).toList()) {
        const QVariantMap cm = item.toMap();
        masks.insert(cm.value(QStringLiteral("id")).toString(),
                     cm.value(QStringLiteral("masked_preview")).toString());
      }
    }
  }

  // Hydrate full live upstreams losslessly from status_query (never hardcoding defaults).
  for (const QVariant& item : liveUps) {
    const QVariantMap um = item.toMap();
    UpstreamItem u;
    u.id = um.value(QStringLiteral("id")).toString();
    u.host = um.value(QStringLiteral("host")).toString();
    u.port = std::clamp(um.value(QStringLiteral("port"), 443).toInt(), 1, 65535);
    u.tls = um.value(QStringLiteral("tls"), true).toBool();
    u.basePathPrefix = um.contains(QStringLiteral("base_path_prefix"))
                           ? um.value(QStringLiteral("base_path_prefix")).toString()
                           : QString();
    u.plugin = um.value(QStringLiteral("plugin")).toString();
    u.protocol = um.value(QStringLiteral("protocol"), QStringLiteral("openai_chat"))
                     .toString();
    u.toolMode =
        um.value(QStringLiteral("tool_mode"), QStringLiteral("native")).toString();
    u.tier = um.value(QStringLiteral("trust_tier"), QStringLiteral("personal_paid"))
                 .toString();
    u.authMode = um.value(QStringLiteral("auth_mode"), QStringLiteral("passthrough"))
                     .toString();
    if (u.tier == QLatin1String("web_session_sidecar") &&
        u.authMode == QLatin1String("passthrough")) {
      u.authMode = QStringLiteral("replace");
    }
    u.weight = std::clamp(um.value(QStringLiteral("weight"), 1).toInt(), 1, 10000);
    u.cooldownSec =
        std::clamp(um.value(QStringLiteral("cooldown_sec"), 60).toInt(), 0, 86400);
    u.inCooldown = um.value(QStringLiteral("in_cooldown")).toBool();
    u.cooldownRemainingMs =
        um.value(QStringLiteral("cooldown_remaining_ms")).toLongLong();
    u.enabled = true;
    u.health = u.inCooldown ? QStringLiteral("warn") : QStringLiteral("ok");
    if (u.inCooldown) {
      u.errorMsg =
          QStringLiteral("429 Rate Limited · 冷却中 (剩余 %1s)")
              .arg((u.cooldownRemainingMs + 999) / 1000);
    }
    if (masks.contains(u.id)) {
      u.credMask = masks.value(u.id);
    }
    snap.upstreams.push_back(std::move(u));
  }

  // Hydrate active routes[] losslessly from status_query (never fabricating demo routes).
  const QVariantList liveRoutes = resp.value(QStringLiteral("routes")).toList();
  for (const QVariant& item : liveRoutes) {
    const QVariantMap rm = item.toMap();
    const QString agentId = rm.value(QStringLiteral("agent")).toString();
    if (agentId.trimmed().isEmpty()) {
      continue;
    }
    AgentRouteItem a = makeBaseAgentRouteItem(agentId);
    a.defaultUpstream = rm.value(QStringLiteral("default_upstream")).toString();
    const QVariantList tiers = rm.value(QStringLiteral("allowed_tiers")).toList();
    for (const QVariant& tv : tiers) {
      const QString ts = tv.toString().trimmed();
      if (!ts.isEmpty()) {
        a.allowedTiers.append(ts);
      }
    }
    if (a.allowedTiers.isEmpty()) {
      a.allowedTiers = {QStringLiteral("local_private"),
                        QStringLiteral("enterprise_zdr"),
                        QStringLiteral("personal_paid"),
                        QStringLiteral("web_session_sidecar")};
    }
    a.confidentialMinTier =
        rm.value(QStringLiteral("confidential_min_tier"), QStringLiteral("enterprise_zdr"))
            .toString();
    a.overrideModel = rm.value(QStringLiteral("override_model")).toString();
    a.reasoningOverrideModel =
        rm.value(QStringLiteral("reasoning_override_model")).toString();
    a.reasoningModelSuffix =
        rm.value(QStringLiteral("reasoning_model_suffix")).toString();
    a.reasoningEffortMax = rm.value(QStringLiteral("reasoning_effort_max")).toString();

    if (a.id != QLatin1String("default")) {
      QVariantMap hReq;
      hReq.insert(QStringLiteral("op"), QStringLiteral("agent_hosting_status"));
      hReq.insert(QStringLiteral("agent"), a.id);
      QVariantMap hResp;
      bool tErr = false;
      QString hErr;
      if (sendRequest(hReq, hResp, tErr, hErr) &&
          hResp.value(QStringLiteral("ok")).toBool()) {
        const QString st = hResp.value(QStringLiteral("state")).toString();
        if (st == QLatin1String("managed") || st == QLatin1String("drift")) {
          a.attachMode = st;
        } else {
          a.attachMode = QStringLiteral("wrap");
        }
        const QString tp = hResp.value(QStringLiteral("target_path")).toString();
        if (!tp.isEmpty()) {
          a.configPath = tp;
        }
        const QString origSha =
            hResp.value(QStringLiteral("original_sha256")).toString();
        a.backupSha = origSha.size() > 14
                          ? (origSha.left(8) + QStringLiteral("...") + origSha.right(4))
                          : origSha;
      }
    }
    snap.agents.push_back(std::move(a));
  }

  return snap;
}

DraftValidationError LocalUdsControlPlaneClient::validateDraft(
    const QString& yamlText) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("validate_draft"));
  req.insert(QStringLiteral("yaml_text"), yamlText);

  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    return DraftValidationError{
        false, QStringLiteral("disconnected"), 0, err, {}, {}};
  }
  return DraftValidationError{
      resp.value(QStringLiteral("ok")).toBool(),
      resp.value(QStringLiteral("error_code")).toString(),
      resp.value(QStringLiteral("error_line")).toInt(),
      resp.value(QStringLiteral("error_message")).toString(),
      {},
      {}};
}

PublishOutcome LocalUdsControlPlaneClient::publishPolicy(
    const QString& yamlText,
    quint64 expectedRev) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("publish_policy"));
  req.insert(QStringLiteral("yaml_text"), yamlText);
  req.insert(QStringLiteral("expected_rev"), static_cast<qulonglong>(expectedRev));

  PublishOutcome out;
  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    out.ok = false;
    out.transportError = transportErr;
    out.errorCode = QStringLiteral("disconnected");
    out.errorMessage = err;
    return out;
  }

  out.ok = resp.value(QStringLiteral("ok")).toBool();
  out.errorCode = resp.value(QStringLiteral("error_code")).toString();
  out.errorLine = resp.value(QStringLiteral("error_line")).toInt();
  out.errorMessage = resp.value(QStringLiteral("error_message")).toString();
  out.previousRev = resp.value(QStringLiteral("previous_rev")).toULongLong();
  out.publishedRev = resp.value(QStringLiteral("published_rev")).toULongLong();
  return out;
}

bool LocalUdsControlPlaneClient::setKillSwitch(bool active,
                                               const QString& reason,
                                               bool& activeOut,
                                               quint64& activeRevOut,
                                               QString& errorOut) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("set_kill_switch"));
  req.insert(QStringLiteral("active"), active);
  req.insert(QStringLiteral("reason"), reason);

  QVariantMap resp;
  bool transportErr = false;
  if (!sendRequest(req, resp, transportErr, errorOut)) {
    return false;
  }
  if (!resp.value(QStringLiteral("ok")).toBool()) {
    errorOut = resp.value(QStringLiteral("error_message")).toString();
    return false;
  }
  activeOut = resp.value(QStringLiteral("active")).toBool();
  activeRevOut = resp.value(QStringLiteral("active_rev")).toULongLong();
  return true;
}

ProbeOutcome LocalUdsControlPlaneClient::probeUpstream(
    const QString& upstreamId,
    int timeoutMs) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("probe_upstream"));
  req.insert(QStringLiteral("upstream_id"), upstreamId);
  req.insert(QStringLiteral("timeout_ms"), timeoutMs);

  ProbeOutcome out;
  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    out.ok = false;
    out.transportError = transportErr;
    out.detail = err;
    return out;
  }

  out.ok = resp.value(QStringLiteral("ok")).toBool();
  out.reachable = resp.value(QStringLiteral("reachable")).toBool();
  out.latencyMs = resp.value(QStringLiteral("latency_ms")).toInt();
  out.httpStatus = resp.value(QStringLiteral("http_status")).toInt();
  out.detail = resp.value(QStringLiteral("detail")).toString();
  if (out.detail.isEmpty()) {
    out.detail = resp.value(QStringLiteral("error_message")).toString();
  }
  return out;
}

CredentialWriteOutcome LocalUdsControlPlaneClient::putCredential(
    const QString& upstreamId,
    const QString& kind,
    const QString& secret) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("put_credential"));
  req.insert(QStringLiteral("id"), upstreamId);
  req.insert(QStringLiteral("kind"), kind);
  req.insert(QStringLiteral("secret"), secret);

  CredentialWriteOutcome out;
  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    out.ok = false;
    out.transportError = transportErr;
    out.errorMessage = err;
    return out;
  }

  if (!resp.value(QStringLiteral("ok")).toBool()) {
    out.ok = false;
    out.errorMessage = resp.value(QStringLiteral("error_message")).toString();
    return out;
  }
  const QVariantMap cred = resp.value(QStringLiteral("credential")).toMap();
  out.ok = true;
  out.maskedPreview = cred.value(QStringLiteral("masked_preview")).toString();
  return out;
}

HostingPreviewOutcome LocalUdsControlPlaneClient::previewAgentHosting(
    const QString& agentId,
    bool /*inspectDriftDiff*/) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("agent_hosting_preview"));
  req.insert(QStringLiteral("agent"), agentId);

  HostingPreviewOutcome out;
  out.agentId = agentId;
  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    out.ok = false;
    out.transportError = transportErr;
    out.errorMessage = err;
    return out;
  }

  if (!resp.value(QStringLiteral("ok")).toBool()) {
    out.ok = false;
    out.errorMessage = resp.value(QStringLiteral("error_message")).toString();
    return out;
  }
  out.ok = true;
  out.targetPath = resp.value(QStringLiteral("target_path")).toString();
  out.originalSha256 = resp.value(QStringLiteral("original_sha256")).toString();
  out.proposedSha256 = resp.value(QStringLiteral("proposed_sha256")).toString();
  out.unifiedDiff = resp.value(QStringLiteral("unified_diff")).toString();
  return out;
}

HostingActionOutcome LocalUdsControlPlaneClient::applyAgentHosting(
    const QString& agentId,
    bool forceOverwriteDrift) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("agent_hosting_apply"));
  req.insert(QStringLiteral("agent"), agentId);
  req.insert(QStringLiteral("force_overwrite_drift"), forceOverwriteDrift);

  HostingActionOutcome out;
  out.agentId = agentId;
  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    out.ok = false;
    out.transportError = transportErr;
    out.errorMessage = err;
    return out;
  }

  if (!resp.value(QStringLiteral("ok")).toBool()) {
    out.ok = false;
    out.errorMessage = resp.value(QStringLiteral("error_message")).toString();
    return out;
  }
  out.ok = true;
  out.attachMode = resp.value(QStringLiteral("state"), QStringLiteral("managed")).toString();
  out.targetPath = resp.value(QStringLiteral("target_path")).toString();
  const QString origSha = resp.value(QStringLiteral("original_sha256")).toString();
  out.backupSha = origSha.size() > 14
                      ? (origSha.left(8) + QStringLiteral("...") + origSha.right(4))
                      : origSha;
  out.unifiedDiff = resp.value(QStringLiteral("unified_diff")).toString();
  return out;
}

HostingActionOutcome LocalUdsControlPlaneClient::restoreAgentHosting(
    const QString& agentId) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("agent_hosting_restore"));
  req.insert(QStringLiteral("agent"), agentId);

  HostingActionOutcome out;
  out.agentId = agentId;
  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    out.ok = false;
    out.transportError = transportErr;
    out.errorMessage = err;
    return out;
  }

  if (!resp.value(QStringLiteral("ok")).toBool()) {
    out.ok = false;
    out.errorMessage = resp.value(QStringLiteral("error_message")).toString();
    return out;
  }
  out.ok = true;
  out.attachMode = QStringLiteral("wrap");
  out.targetPath = resp.value(QStringLiteral("target_path")).toString();
  return out;
}

TrafficQueryOutcome LocalUdsControlPlaneClient::queryTrafficList(
    const TrafficQueryParams& params) {
  QVariantMap req;
  req.insert(QStringLiteral("op"), QStringLiteral("query_traffic_list"));
  if (!params.agentFilter.trimmed().isEmpty() &&
      params.agentFilter.trimmed().toLower() != QLatin1String("all")) {
    req.insert(QStringLiteral("agent_filter"), params.agentFilter.trimmed().toLower());
  }
  const QString statusFilter = params.statusFilter.trimmed().toLower();
  if (!statusFilter.isEmpty()) {
    req.insert(QStringLiteral("status_filter"), statusFilter);
  }
  req.insert(QStringLiteral("hide_synthetic"), params.hideSynthetic);
  if (params.afterSeq > 0) {
    req.insert(QStringLiteral("after_seq"), static_cast<qulonglong>(params.afterSeq));
  }
  req.insert(QStringLiteral("limit"),
             std::clamp(params.limit > 0 ? params.limit : 100, 1, 500));
  if (params.slowThresholdMs > 0) {
    req.insert(QStringLiteral("slow_threshold_ms"),
               static_cast<qulonglong>(params.slowThresholdMs));
  }

  TrafficQueryOutcome out;
  QVariantMap resp;
  bool transportErr = false;
  QString err;
  if (!sendRequest(req, resp, transportErr, err)) {
    out.ok = false;
    out.transportError = transportErr;
    out.errorCode = QStringLiteral("disconnected");
    out.errorMessage = err;
    return out;
  }

  if (!resp.value(QStringLiteral("ok")).toBool()) {
    out.ok = false;
    out.errorCode = resp.value(QStringLiteral("error_code")).toString();
    out.errorMessage = resp.value(QStringLiteral("error_message")).toString();
    return out;
  }

  out.ok = true;
  out.errorCode = QStringLiteral("ok");
  out.activeRev = resp.value(QStringLiteral("active_rev")).toULongLong();
  out.totalMatched = resp.value(QStringLiteral("total_matched")).toULongLong();
  out.nextAfterSeq = resp.value(QStringLiteral("next_after_seq")).toULongLong();
  out.hasMore = resp.value(QStringLiteral("has_more")).toBool();
  out.droppedTraceCount =
      resp.value(QStringLiteral("dropped_trace_count")).toULongLong();

  const QVariantList items = resp.value(QStringLiteral("items")).toList();
  out.items.reserve(static_cast<std::size_t>(items.size()));
  for (const QVariant& itemVar : items) {
    const QVariantMap m = itemVar.toMap();
    const quint64 seq = m.value(QStringLiteral("seq")).toULongLong();
    if (seq == 0) {
      continue;
    }
    TrafficTraceItem t;
    t.seq = seq;
    t.timestampUnixMs = m.value(QStringLiteral("timestamp_unix_ms")).toLongLong();
    t.policyRev = m.value(QStringLiteral("policy_rev")).toULongLong();
    t.allowed = m.value(QStringLiteral("allowed"), true).toBool();
    t.rejectHttpStatus = m.value(QStringLiteral("reject_http_status")).toInt();
    t.rejectCode = m.value(QStringLiteral("reject_code")).toString();
    t.auditLoggedConfidential =
        m.value(QStringLiteral("audit_logged_confidential")).toBool();
    const QString rawAgent = m.value(QStringLiteral("agent")).toString();
    t.agent = (rawAgent == QLatin1String("openai_generic") || rawAgent.isEmpty())
                  ? QStringLiteral("default")
                  : rawAgent;
    t.sessionId = m.value(QStringLiteral("session_id")).toString();
    if (t.sessionId.isEmpty()) {
      t.sessionId = synthesizeTrafficSessionId(t.agent, t.policyRev, t.timestampUnixMs);
    }
    t.ingressProto =
        m.value(QStringLiteral("ingress_proto"), QStringLiteral("openai_chat")).toString();
    t.egressProto =
        m.value(QStringLiteral("egress_proto"), QStringLiteral("openai_chat")).toString();
    t.toolMode =
        m.value(QStringLiteral("tool_mode"), QStringLiteral("native")).toString();
    t.effectiveAuthMode =
        m.value(QStringLiteral("effective_auth_mode"), QStringLiteral("replace")).toString();
    t.stripClientCredentials =
        m.value(QStringLiteral("strip_client_credentials")).toBool();
    t.strippedSubpath = m.value(QStringLiteral("stripped_subpath")).toString();
    t.forwardedTarget = m.value(QStringLiteral("forwarded_target")).toString();
    t.upstreamId = m.value(QStringLiteral("upstream_id")).toString();
    t.trustTier =
        m.value(QStringLiteral("trust_tier"), QStringLiteral("personal_paid")).toString();
    t.failedOver = m.value(QStringLiteral("failed_over")).toBool();
    t.sameTierFailover = m.value(QStringLiteral("same_tier_failover")).toBool();
    t.failoverFromUpstream =
        m.value(QStringLiteral("failover_from_upstream")).toString();
    t.blockedCrossTier = m.value(QStringLiteral("blocked_cross_tier")).toBool();
    t.httpStatus = m.value(QStringLiteral("http_status")).toInt();
    t.modelIn = m.value(QStringLiteral("model_in")).toString();
    t.modelOut = m.value(QStringLiteral("model_out")).toString();
    t.effortIn = m.value(QStringLiteral("effort_in")).toString();
    t.effortOut = m.value(QStringLiteral("effort_out")).toString();
    const QVariantList hdrs = m.value(QStringLiteral("stripped_headers")).toList();
    for (const QVariant& hv : hdrs) {
      const QString h = hv.toString().trimmed();
      // Guardrail: accept header names only (reject any accidental ':' value payload).
      if (!h.isEmpty() && !h.contains(QLatin1Char(':'))) {
        t.strippedHeaders.append(h);
      }
    }
    t.confidentialRuleKind =
        m.value(QStringLiteral("confidential_rule_kind"), QStringLiteral("none"))
            .toString();
    t.syntheticSelfTest = m.value(QStringLiteral("synthetic_self_test")).toBool();
    t.gatewayOverheadUs =
        m.value(QStringLiteral("gateway_overhead_us")).toULongLong();
    t.ttftMs = m.value(QStringLiteral("ttft_ms")).toULongLong();
    t.totalMs = m.value(QStringLiteral("total_ms")).toULongLong();
    t.promptTokens = m.value(QStringLiteral("prompt_tokens")).toULongLong();
    t.completionTokens = m.value(QStringLiteral("completion_tokens")).toULongLong();
    t.reasoningTokens = m.value(QStringLiteral("reasoning_tokens")).toULongLong();
    t.cacheReadTokens = m.value(QStringLiteral("cache_read_tokens")).toULongLong();
    t.totalTokens = m.value(QStringLiteral("total_tokens")).toULongLong();
    t.systemBytes = m.value(QStringLiteral("system_bytes")).toULongLong();
    t.toolsBytes = m.value(QStringLiteral("tools_bytes")).toULongLong();
    t.historyBytes = m.value(QStringLiteral("history_bytes")).toULongLong();
    t.currentTurnBytes = m.value(QStringLiteral("current_turn_bytes")).toULongLong();
    t.shimmedToolCalls = m.value(QStringLiteral("shimmed_tool_calls")).toUInt();
    out.items.push_back(std::move(t));
  }

  return out;
}

}  // namespace lexweir::studio
