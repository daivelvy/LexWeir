#include "mock_control_plane_client.hpp"

#include <QCryptographicHash>

namespace lexweir::studio {
namespace {

[[nodiscard]] QString computeMaskedSecretPreview(const QString& kind,
                                                 const QString& secret) {
  const QString trimmed = secret.trimmed();
  const QString prefix =
      (kind == QLatin1String("cookie")) ? QStringLiteral("cookie-••••")
                                        : QStringLiteral("sk-••••");
  if (trimmed.size() <= 8) {
    return prefix + QStringLiteral("****");
  }
  return prefix + trimmed.right(4);
}

[[nodiscard]] QString shortSha(const QString& seed) {
  const QByteArray hex =
      QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Sha256).toHex();
  return QString::fromLatin1(hex.left(8)) + QStringLiteral("...") +
         QString::fromLatin1(hex.right(4));
}

}  // namespace

MockControlPlaneClient::MockControlPlaneClient(StudioMode mode)
    : mode_(mode),
      upstreams_(defaultDemoUpstreams()),
      agents_(defaultDemoAgents()),
      trafficTraces_(defaultDemoTrafficTraces()) {
  for (const auto& u : upstreams_) {
    credentialMasks_.insert(u.id, u.credMask);
  }
}

QString MockControlPlaneClient::transportDescription() const {
  if (mode_ == StudioMode::kEnterpriseManaged) {
    return QStringLiteral("Enterprise ControlPlane (Mock · corp-sec-v4)");
  }
  return QStringLiteral("Local UDS Mock (~/.lexweir/ctl.sock)");
}

std::vector<FieldPermissionInfo> MockControlPlaneClient::buildFieldPermissions() const {
  using lexweir::policy::FieldPermissionLevel;
  if (mode_ == StudioMode::kPersonalLocal) {
    return {
        {QStringLiteral("no_cross_tier_failover"),
         FieldPermissionLevel::kEditable,
         QStringLiteral("boolean (recommended true)"),
         {},
         {}},
        {QStringLiteral("upstreams[].trust_tier"),
         FieldPermissionLevel::kEditable,
         QStringLiteral("Tier 0..3"),
         {},
         {}},
        {QStringLiteral("routes[].default_upstream"),
         FieldPermissionLevel::kEditable,
         QStringLiteral("any enabled upstream"),
         {},
         {}},
        {QStringLiteral("routes[].confidential_min_tier"),
         FieldPermissionLevel::kEditable,
         QStringLiteral("local_private | enterprise_zdr"),
         {},
         {}},
        {QStringLiteral("routes[].reasoning_effort_max"),
         FieldPermissionLevel::kEditable,
         QStringLiteral("low | medium | high | xhigh"),
         {},
         {}},
    };
  }

  // Enterprise · Managed mode: explicit editable / constrained / locked descriptors
  // matching src/policy/control_plane_protocol.hpp FieldPermissionLevel.
  return {
      {QStringLiteral("no_cross_tier_failover"),
       FieldPermissionLevel::kLocked,
       QStringLiteral("true (enforced)"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("由企业策略 [corp-sec-v4] 强制锁定，仅管理员可修改")},
      {QStringLiteral("upstreams[enterpriseOwned].*"),
       FieldPermissionLevel::kLocked,
       QStringLiteral("read-only corporate upstream"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("企业下发的高信任域上游不可本地修改、停用或删除")},
      {QStringLiteral("upstreams[personal].trust_tier"),
       FieldPermissionLevel::kConstrained,
       QStringLiteral("personal_paid | web_session_sidecar only"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("本地自建上游禁止提权至 Tier 0 / Tier 1 企业高信任域")},
      {QStringLiteral("routes[claude].default_upstream"),
       FieldPermissionLevel::kConstrained,
       QStringLiteral("Tier 0..1 confidential-capable upstreams only"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("企业策略限制 Claude Code 仅使用 Tier 0~1 高信任域上游")},
      {QStringLiteral("routes[claude].allowed_tiers"),
       FieldPermissionLevel::kConstrained,
       QStringLiteral("local_private | enterprise_zdr only"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("企业策略禁止 Claude Code 路由至非 ZDR 信任域")},
      {QStringLiteral("routes[].confidential_min_tier"),
       FieldPermissionLevel::kLocked,
       QStringLiteral("enterprise_zdr or higher"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("高敏流量最低信任域由企业策略锁定")},
      {QStringLiteral("routes[].reasoning_effort_max"),
       FieldPermissionLevel::kLocked,
       QStringLiteral("managed cost ceiling"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("思考档位上限由企业策略锁定")},
      {QStringLiteral("routes[gemini].*"),
       FieldPermissionLevel::kLocked,
       QStringLiteral("client disabled by enterprise policy"),
       QStringLiteral("corp-sec-v4"),
       QStringLiteral("企业策略 [corp-sec-v4] 禁止使用未审批客户端 Gemini CLI")},
      {QStringLiteral("routes[].override_model"),
       FieldPermissionLevel::kEditable,
       QStringLiteral("editable on approved agents"),
       {},
       {}},
  };
}

ControlPlaneSnapshot MockControlPlaneClient::fetchSnapshot() {
  ControlPlaneSnapshot snap;
  snap.listenHost = listenHost_;
  snap.listenPort = listenPort_;
  snap.activeRev = activeRev_;
  snap.auditOnly = auditOnly_;
  snap.noCrossTierFailover = noCrossTierFailover_;
  snap.killSwitchActive = killSwitchActive_;
  snap.fieldPermissions = buildFieldPermissions();

  if (mode_ == StudioMode::kEnterpriseManaged) {
    snap.modeLabel = QStringLiteral("Enterprise · Managed");
    snap.storageHeadline = QStringLiteral("Enterprise · Managed");
    snap.storageEndpoint = QStringLiteral("Policy: corp-sec-v4 (SSO)");
    snap.storageDetail = QStringLiteral("后端: ControlPlane → MongoDB");
    snap.policyBundleName = QStringLiteral("corp-sec-v4");
  } else {
    snap.modeLabel = QStringLiteral("Personal · Local");
    snap.storageHeadline = QStringLiteral("Local · RocksDB (4 CFs)");
    snap.storageEndpoint = QStringLiteral("IPC: ~/.lexweir/ctl.sock");
    snap.storageDetail = QStringLiteral("Data Plane: RCU 只读快照");
  }

  if (disconnected_) {
    snap.connected = false;
    snap.gatewayRunning = false;
    snap.errorMessage = disconnectReason_;
    return snap;
  }

  snap.connected = true;
  snap.gatewayRunning = true;
  snap.upstreams = upstreams_;
  for (auto& u : snap.upstreams) {
    if (credentialMasks_.contains(u.id)) {
      u.credMask = credentialMasks_.value(u.id);
    }
  }
  snap.agents = agents_;
  return snap;
}

DraftValidationError MockControlPlaneClient::validateDraft(const QString& yamlText) {
  if (disconnected_) {
    return DraftValidationError{
        false,
        QStringLiteral("disconnected"),
        0,
        disconnectReason_,
        {},
        {}};
  }
  if (yamlText.trimmed().isEmpty()) {
    return DraftValidationError{
        false,
        QStringLiteral("policy_syntax_error"),
        1,
        QStringLiteral("策略草稿 YAML 不能为空"),
        {},
        {}};
  }
  if (yamlText.contains(QLatin1Char('\t'))) {
    return DraftValidationError{
        false,
        QStringLiteral("policy_syntax_error"),
        1,
        QStringLiteral("YAML 缩进不允许包含 Tab 字符"),
        {},
        {}};
  }
  return DraftValidationError{};
}

PublishOutcome MockControlPlaneClient::publishPolicy(const QString& yamlText,
                                                     quint64 expectedRev) {
  PublishOutcome out;
  out.previousRev = activeRev_;
  out.publishedRev = activeRev_;

  if (disconnected_) {
    out.ok = false;
    out.transportError = true;
    out.errorCode = QStringLiteral("disconnected");
    out.errorMessage = disconnectReason_;
    return out;
  }

  if (rejectNextPublish_) {
    rejectNextPublish_ = false;
    out.ok = false;
    out.errorCode = rejectCode_;
    out.errorLine = rejectLine_;
    out.errorMessage = rejectMsg_;
    return out;
  }

  const auto val = validateDraft(yamlText);
  if (!val.ok) {
    out.ok = false;
    out.errorCode = val.errorCode;
    out.errorLine = val.errorLine;
    out.errorMessage = val.errorMessage;
    return out;
  }

  if (expectedRev != 0 && expectedRev != activeRev_) {
    out.ok = false;
    out.errorCode = QStringLiteral("revision_conflict");
    out.errorMessage =
        QStringLiteral("revision_conflict: expected_rev=%1 != active_rev=%2")
            .arg(expectedRev)
            .arg(activeRev_);
    return out;
  }

  ++publishCalls_;
  lastPublishedYaml_ = yamlText;
  ++activeRev_;
  out.ok = true;
  out.errorCode = QStringLiteral("ok");
  out.publishedRev = activeRev_;
  return out;
}

bool MockControlPlaneClient::setKillSwitch(bool active,
                                           const QString& /*reason*/,
                                           bool& activeOut,
                                           quint64& activeRevOut,
                                           QString& errorOut) {
  if (disconnected_) {
    activeOut = killSwitchActive_;
    activeRevOut = activeRev_;
    errorOut = disconnectReason_;
    return false;
  }
  killSwitchActive_ = active;
  activeOut = killSwitchActive_;
  activeRevOut = activeRev_;
  errorOut.clear();
  return true;
}

ProbeOutcome MockControlPlaneClient::probeUpstream(const QString& upstreamId,
                                                   int /*timeoutMs*/) {
  ProbeOutcome out;
  if (disconnected_) {
    out.ok = false;
    out.transportError = true;
    out.reachable = false;
    out.detail = disconnectReason_;
    return out;
  }

  for (auto& u : upstreams_) {
    if (u.id == upstreamId) {
      if (u.health == QLatin1String("err")) {
        out.ok = true;
        out.reachable = false;
        out.httpStatus = 401;
        out.latencyMs = 0;
        out.detail = QStringLiteral("401 Unauthorized · Web Session Cookie 可能已过期");
        return out;
      }
      const int deterministicLatency =
          (u.latencyMs > 0) ? u.latencyMs : (42 + static_cast<int>(upstreamId.size() * 7));
      u.latencyMs = deterministicLatency;
      u.health = QStringLiteral("ok");
      u.inCooldown = false;
      u.cooldownRemainingMs = 0;
      u.errorMsg.clear();

      out.ok = true;
      out.reachable = true;
      out.httpStatus = 200;
      out.latencyMs = deterministicLatency;
      out.detail = QStringLiteral("200 OK (zero inference tokens)");
      return out;
    }
  }

  // Newly added draft upstream not yet persisted in mock store: succeed cleanly.
  out.ok = true;
  out.reachable = true;
  out.httpStatus = 200;
  out.latencyMs = 88;
  out.detail = QStringLiteral("200 OK (draft probe)");
  return out;
}

CredentialWriteOutcome MockControlPlaneClient::putCredential(
    const QString& upstreamId,
    const QString& kind,
    const QString& secret) {
  CredentialWriteOutcome out;
  if (disconnected_) {
    out.ok = false;
    out.transportError = true;
    out.errorMessage = disconnectReason_;
    return out;
  }
  if (secret.trimmed().isEmpty()) {
    out.ok = false;
    out.errorMessage = QStringLiteral("凭证内容不能为空");
    return out;
  }

  // Write-only contract: return masked preview only, never plaintext.
  const QString mask = computeMaskedSecretPreview(kind, secret);
  credentialMasks_.insert(upstreamId, mask);
  for (auto& u : upstreams_) {
    if (u.id == upstreamId) {
      u.credMask = mask;
      if (u.health == QLatin1String("err")) {
        u.health = QStringLiteral("ok");
        u.latencyMs = 136;
        u.errorMsg.clear();
      }
    }
  }
  out.ok = true;
  out.maskedPreview = mask;
  return out;
}

HostingPreviewOutcome MockControlPlaneClient::previewAgentHosting(
    const QString& agentId,
    bool inspectDriftDiff) {
  HostingPreviewOutcome out;
  out.agentId = agentId;
  if (disconnected_) {
    out.ok = false;
    out.transportError = true;
    out.errorMessage = disconnectReason_;
    return out;
  }

  out.targetPath = defaultAgentConfigPath(agentId);
  const QString endpoint = buildAgentEndpointUrl(agentId, listenHost_, listenPort_);
  out.originalSha256 = shortSha(agentId + QStringLiteral(":orig"));
  out.proposedSha256 = shortSha(agentId + QStringLiteral(":managed"));

  if (inspectDriftDiff) {
    out.unifiedDiff =
        QStringLiteral(
            "--- %1 (LexWeir 托管预期)\n"
            "+++ %1 (当前磁盘文件)\n"
            "@@ -1,2 +1,2 @@\n"
            "- base_url = \"%2\"  # LexWeir 托管预期\n"
            "+ base_url = \"https://api.openai.com/v1\"  # 检测到外部手动修改")
            .arg(out.targetPath, endpoint);
  } else {
    out.unifiedDiff =
        QStringLiteral(
            "--- %1 (原始配置)\n"
            "+++ %1 (托管配置)\n"
            "@@ -1,2 +1,2 @@\n"
            "- \"baseUrl\": \"https://api.anthropic.com\"\n"
            "+ \"baseUrl\": \"%2\"")
            .arg(out.targetPath, endpoint);
  }
  out.ok = true;
  return out;
}

HostingActionOutcome MockControlPlaneClient::applyAgentHosting(
    const QString& agentId,
    bool forceOverwriteDrift) {
  HostingActionOutcome out;
  out.agentId = agentId;
  if (disconnected_) {
    out.ok = false;
    out.transportError = true;
    out.errorMessage = disconnectReason_;
    return out;
  }

  for (auto& a : agents_) {
    if (a.id == agentId) {
      if (a.attachMode == QLatin1String("drift") && !forceOverwriteDrift) {
        out.ok = false;
        out.attachMode = QStringLiteral("drift");
        out.errorMessage =
            QStringLiteral("revision_conflict: 外部配置已漂移，需确认覆盖或还原备份");
        return out;
      }
      a.attachMode = QStringLiteral("managed");
      if (a.backupSha.isEmpty()) {
        a.backupSha = shortSha(agentId + QStringLiteral(":backup"));
      }
      out.ok = true;
      out.attachMode = a.attachMode;
      out.targetPath = a.configPath;
      out.backupSha = a.backupSha;
      return out;
    }
  }

  out.ok = false;
  out.errorMessage = QStringLiteral("未知 Agent: %1").arg(agentId);
  return out;
}

HostingActionOutcome MockControlPlaneClient::restoreAgentHosting(
    const QString& agentId) {
  HostingActionOutcome out;
  out.agentId = agentId;
  if (disconnected_) {
    out.ok = false;
    out.transportError = true;
    out.errorMessage = disconnectReason_;
    return out;
  }

  for (auto& a : agents_) {
    if (a.id == agentId) {
      a.attachMode = QStringLiteral("wrap");
      a.backupSha.clear();
      out.ok = true;
      out.attachMode = a.attachMode;
      out.targetPath = a.configPath;
      return out;
    }
  }

  out.ok = false;
  out.errorMessage = QStringLiteral("未知 Agent: %1").arg(agentId);
  return out;
}

TrafficListOutcome MockControlPlaneClient::queryTrafficList(
    const TrafficListQueryFilter& filter) {
  TrafficListOutcome out;
  out.activeRev = activeRev_;
  if (disconnected_) {
    out.ok = false;
    out.transportError = true;
    out.errorMessage = disconnectReason_;
    return out;
  }

  out.ok = true;
  const int limit = std::clamp(filter.limit, 1, 500);
  for (const auto& t : trafficTraces_) {
    if (filter.hideSynthetic && t.syntheticSelfTest) {
      continue;
    }
    if (!filter.agent.isEmpty() && filter.agent != QLatin1String("all") &&
        t.agent != filter.agent) {
      continue;
    }
    if (filter.statusFilter == QLatin1String("blocked") && t.allowed) {
      continue;
    }
    if (filter.statusFilter == QLatin1String("failover_429") &&
        !t.sameTierFailover) {
      continue;
    }
    if (filter.statusFilter == QLatin1String("confidential") &&
        t.confidentialRuleKind == QLatin1String("none")) {
      continue;
    }
    if (filter.afterSeq > 0 && t.seq >= filter.afterSeq) {
      continue;
    }
    ++out.totalMatched;
    if (static_cast<int>(out.items.size()) < limit) {
      out.items.push_back(t);
    } else {
      out.hasMore = true;
    }
  }
  if (!out.items.empty()) {
    out.nextAfterSeq = out.items.back().seq;
  }
  return out;
}

void MockControlPlaneClient::recordSyntheticTraceForMock(
    const RedactedTrafficItem& trace) {
  RedactedTrafficItem item = trace;
  quint64 maxSeq = 9842;
  for (const auto& existing : trafficTraces_) {
    if (existing.seq > maxSeq) {
      maxSeq = existing.seq;
    }
  }
  item.seq = maxSeq + 1;
  item.policyRev = activeRev_;
  item.syntheticSelfTest = true;
  trafficTraces_.insert(trafficTraces_.begin(), std::move(item));
  if (trafficTraces_.size() > 100) {
    trafficTraces_.resize(100);
  }
}

void MockControlPlaneClient::setDisconnected(bool disconnected, QString reason) {
  disconnected_ = disconnected;
  disconnectReason_ = std::move(reason);
}

void MockControlPlaneClient::setRejectNextPublish(QString errorCode,
                                                  int errorLine,
                                                  QString errorMessage) {
  rejectNextPublish_ = true;
  rejectCode_ = std::move(errorCode);
  rejectLine_ = errorLine;
  rejectMsg_ = std::move(errorMessage);
}

}  // namespace lexweir::studio
