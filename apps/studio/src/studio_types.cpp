#include "studio_types.hpp"

#include <QDateTime>
#include <QSet>

#include <algorithm>

namespace lexweir::studio {
namespace {

[[nodiscard]] int effortRank(const QString& effort) noexcept {
  const QString e = effort.trimmed().toLower();
  if (e == QLatin1String("low")) {
    return 1;
  }
  if (e == QLatin1String("medium")) {
    return 2;
  }
  if (e == QLatin1String("high")) {
    return 3;
  }
  if (e == QLatin1String("xhigh")) {
    return 4;
  }
  return 0;
}

[[nodiscard]] QString yamlQuote(const QString& raw) {
  QString escaped = raw;
  escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
  escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
  escaped.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
  escaped.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
  return QStringLiteral("\"%1\"").arg(escaped);
}

}  // namespace

QVariantMap UpstreamItem::toVariantMap(bool enterpriseMode) const {
  const bool locked = enterpriseMode && enterpriseOwned;
  QVariantMap m;
  m.insert(QStringLiteral("id"), id);
  m.insert(QStringLiteral("tier"), tier);
  m.insert(QStringLiteral("plugin"), plugin);
  m.insert(QStringLiteral("host"), host);
  m.insert(QStringLiteral("port"), port);
  m.insert(QStringLiteral("tls"), tls);
  m.insert(QStringLiteral("basePathPrefix"), basePathPrefix);
  m.insert(QStringLiteral("protocol"), protocol);
  m.insert(QStringLiteral("toolMode"), toolMode);
  m.insert(QStringLiteral("authMode"), authMode);
  m.insert(QStringLiteral("credMask"), credMask);
  m.insert(QStringLiteral("weight"), weight);
  m.insert(QStringLiteral("cooldownSec"), cooldownSec);
  m.insert(QStringLiteral("enabled"), enabled);
  m.insert(QStringLiteral("health"), health);
  m.insert(QStringLiteral("latencyMs"), latencyMs);
  m.insert(QStringLiteral("inCooldown"), inCooldown);
  m.insert(QStringLiteral("cooldownRemainingMs"), cooldownRemainingMs);
  m.insert(QStringLiteral("enterpriseOwned"), enterpriseOwned);
  m.insert(QStringLiteral("locked"), locked);
  m.insert(QStringLiteral("errorMsg"), errorMsg);
  m.insert(QStringLiteral("endpointSummary"),
           QStringLiteral("%1://%2:%3%4")
               .arg(tls ? QStringLiteral("https") : QStringLiteral("http"),
                    host,
                    QString::number(port),
                    basePathPrefix));
  return m;
}

QVariantMap AgentRouteItem::toVariantMap(const QString& listenHost,
                                         int listenPort,
                                         bool enterpriseMode,
                                         bool isDangling,
                                         const QString& upstreamTier) const {
  const bool entBlocked = enterpriseMode && enterpriseRestricted;
  const LiveRoutePreview preview = computeLiveRoutePreview(*this);

  QStringList summaryParts;
  summaryParts << (overrideModel.isEmpty() ? QStringLiteral("透传客户端模型")
                                           : overrideModel);
  if (!reasoningModelSuffix.isEmpty()) {
    summaryParts << reasoningModelSuffix;
  } else if (!reasoningOverrideModel.isEmpty()) {
    summaryParts << (QStringLiteral("思考→") + reasoningOverrideModel);
  }
  if (!reasoningEffortMax.isEmpty()) {
    summaryParts << (QStringLiteral("max:") + reasoningEffortMax);
  }

  QVariantMap m;
  m.insert(QStringLiteral("id"), id);
  m.insert(QStringLiteral("name"), name);
  m.insert(QStringLiteral("icon"), icon);
  m.insert(QStringLiteral("endpoint"),
           buildAgentEndpointUrl(id, listenHost, listenPort));
  m.insert(QStringLiteral("defaultUpstream"), defaultUpstream);
  m.insert(QStringLiteral("upstreamTier"), upstreamTier);
  m.insert(QStringLiteral("upstreamTierCode"),
           upstreamTier.isEmpty() ? QString() : trustTierCode(upstreamTier));
  m.insert(QStringLiteral("allowedTiers"), allowedTiers);
  m.insert(QStringLiteral("confidentialMinTier"), confidentialMinTier);
  m.insert(QStringLiteral("overrideModel"), overrideModel);
  m.insert(QStringLiteral("reasoningOverrideModel"), reasoningOverrideModel);
  m.insert(QStringLiteral("reasoningModelSuffix"), reasoningModelSuffix);
  m.insert(QStringLiteral("reasoningEffortMax"), reasoningEffortMax);
  m.insert(QStringLiteral("attachMode"), attachMode);
  m.insert(QStringLiteral("configPath"), configPath);
  m.insert(QStringLiteral("wrapCmd"), buildAgentWrapCommand(id));
  m.insert(QStringLiteral("envPreview"),
           buildAgentWrapEnvPreview(id, listenHost, listenPort));
  m.insert(QStringLiteral("backupSha"), backupSha);
  m.insert(QStringLiteral("enterpriseRestricted"), enterpriseRestricted);
  m.insert(QStringLiteral("enterpriseBlocked"), entBlocked);
  m.insert(QStringLiteral("isDangling"), isDangling);
  m.insert(QStringLiteral("modelSummary"),
           summaryParts.join(QStringLiteral(" · ")));
  m.insert(QStringLiteral("livePreview"), preview.toVariantMap());
  return m;
}

QString FieldPermissionInfo::levelLabel() const {
  const auto sv = lexweir::policy::field_permission_label(level);
  return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
}

QVariantMap FieldPermissionInfo::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("fieldPath"), fieldPath);
  m.insert(QStringLiteral("level"), levelLabel());
  m.insert(QStringLiteral("constraintSummary"), constraintSummary);
  m.insert(QStringLiteral("lockedBy"), lockedBy);
  m.insert(QStringLiteral("reason"), reason);
  return m;
}

QVariantMap LiveRoutePreview::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("normalModel"), normalModel);
  m.insert(QStringLiteral("reasoningModel"), reasoningModel);
  m.insert(QStringLiteral("effectiveEffort"), effectiveEffort);
  m.insert(QStringLiteral("effortNote"), effortNote);
  m.insert(QStringLiteral("effortClamped"), effortClamped);
  return m;
}

QVariantMap RedactedTrafficItem::toSummaryVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("seq"), static_cast<qulonglong>(seq));
  m.insert(QStringLiteral("timestampUnixMs"), timestampUnixMs);
  m.insert(QStringLiteral("timeLabel"),
           timestampUnixMs > 0
               ? QDateTime::fromMSecsSinceEpoch(timestampUnixMs)
                     .toString(QStringLiteral("HH:mm:ss.zzz"))
               : QStringLiteral("--:--:--"));
  m.insert(QStringLiteral("policyRev"), static_cast<qulonglong>(policyRev));
  m.insert(QStringLiteral("allowed"), allowed);
  m.insert(QStringLiteral("rejectHttpStatus"), rejectHttpStatus);
  m.insert(QStringLiteral("rejectCode"), rejectCode);
  m.insert(QStringLiteral("auditLoggedConfidential"), auditLoggedConfidential);
  m.insert(QStringLiteral("agent"), agent);
  m.insert(QStringLiteral("ingressProto"), ingressProto);
  m.insert(QStringLiteral("egressProto"), egressProto);
  m.insert(QStringLiteral("toolMode"), toolMode);
  m.insert(QStringLiteral("effectiveAuthMode"), effectiveAuthMode);
  m.insert(QStringLiteral("stripClientCredentials"), stripClientCredentials);
  m.insert(QStringLiteral("strippedSubpath"), strippedSubpath);
  m.insert(QStringLiteral("forwardedTarget"), forwardedTarget);
  m.insert(QStringLiteral("upstreamId"), upstreamId);
  m.insert(QStringLiteral("trustTier"), trustTier);
  m.insert(QStringLiteral("trustTierCode"), trustTierCode(trustTier));
  m.insert(QStringLiteral("trustTierName"), trustTierDisplayName(trustTier));
  m.insert(QStringLiteral("failedOver"), failedOver);
  m.insert(QStringLiteral("sameTierFailover"), sameTierFailover);
  m.insert(QStringLiteral("failoverFromUpstream"), failoverFromUpstream);
  m.insert(QStringLiteral("blockedCrossTier"), blockedCrossTier);
  m.insert(QStringLiteral("httpStatus"),
           (!allowed && rejectHttpStatus > 0) ? rejectHttpStatus : httpStatus);
  m.insert(QStringLiteral("modelIn"), modelIn);
  m.insert(QStringLiteral("modelOut"), modelOut);
  m.insert(QStringLiteral("effortIn"), effortIn);
  m.insert(QStringLiteral("effortOut"), effortOut);
  m.insert(QStringLiteral("strippedHeaders"), strippedHeaders);
  m.insert(QStringLiteral("confidentialRuleKind"), confidentialRuleKind);
  m.insert(QStringLiteral("syntheticSelfTest"), syntheticSelfTest);
  m.insert(QStringLiteral("gatewayOverheadUs"),
           static_cast<qulonglong>(gatewayOverheadUs));
  m.insert(QStringLiteral("ttftMs"), static_cast<qulonglong>(ttftMs));
  m.insert(QStringLiteral("totalMs"), static_cast<qulonglong>(totalMs));
  m.insert(QStringLiteral("promptTokens"), static_cast<qulonglong>(promptTokens));
  m.insert(QStringLiteral("completionTokens"),
           static_cast<qulonglong>(completionTokens));
  m.insert(QStringLiteral("reasoningTokens"),
           static_cast<qulonglong>(reasoningTokens));
  m.insert(QStringLiteral("cacheReadTokens"),
           static_cast<qulonglong>(cacheReadTokens));
  m.insert(QStringLiteral("totalTokens"), static_cast<qulonglong>(totalTokens));
  m.insert(QStringLiteral("systemBytes"), static_cast<qulonglong>(systemBytes));
  m.insert(QStringLiteral("toolsBytes"), static_cast<qulonglong>(toolsBytes));
  m.insert(QStringLiteral("historyBytes"), static_cast<qulonglong>(historyBytes));
  m.insert(QStringLiteral("currentTurnBytes"),
           static_cast<qulonglong>(currentTurnBytes));
  m.insert(QStringLiteral("shimmedToolCalls"), shimmedToolCalls);
  m.insert(QStringLiteral("statusKind"),
           !allowed ? QStringLiteral("block")
                    : (auditLoggedConfidential ? QStringLiteral("audit")
                                               : QStringLiteral("ok")));
  return m;
}

bool isLoopbackHostString(const QString& host) noexcept {
  const QString normalized = host.trimmed().toLower();
  return normalized == QLatin1String("127.0.0.1") ||
         normalized == QLatin1String("::1") ||
         normalized == QLatin1String("[::1]") ||
         normalized == QLatin1String("localhost");
}

bool isTierConfidentialCapable(const QString& tierId) noexcept {
  return tierId == QLatin1String("local_private") ||
         tierId == QLatin1String("enterprise_zdr");
}

int trustTierRank(const QString& tierId) noexcept {
  if (tierId == QLatin1String("local_private")) {
    return 0;
  }
  if (tierId == QLatin1String("enterprise_zdr")) {
    return 1;
  }
  if (tierId == QLatin1String("personal_paid")) {
    return 2;
  }
  if (tierId == QLatin1String("web_session_sidecar")) {
    return 3;
  }
  return 99;
}

QString trustTierCode(const QString& tierId) {
  if (tierId == QLatin1String("local_private")) {
    return QStringLiteral("Tier 0");
  }
  if (tierId == QLatin1String("enterprise_zdr")) {
    return QStringLiteral("Tier 1");
  }
  if (tierId == QLatin1String("personal_paid")) {
    return QStringLiteral("Tier 2");
  }
  if (tierId == QLatin1String("web_session_sidecar")) {
    return QStringLiteral("Tier 3");
  }
  return QStringLiteral("Unknown");
}

QString trustTierDisplayName(const QString& tierId) {
  if (tierId == QLatin1String("local_private")) {
    return QStringLiteral("本地 / 内网私有");
  }
  if (tierId == QLatin1String("enterprise_zdr")) {
    return QStringLiteral("企业零留存 (ZDR)");
  }
  if (tierId == QLatin1String("personal_paid")) {
    return QStringLiteral("个人付费账号池");
  }
  if (tierId == QLatin1String("web_session_sidecar")) {
    return QStringLiteral("免费 / Web Sidecar 白嫖池");
  }
  return tierId;
}

LiveRoutePreview computeLiveRoutePreview(const AgentRouteItem& route,
                                         const QString& sampleClientModel,
                                         const QString& sampleEffort) {
  LiveRoutePreview out;

  const QString trimmedOverride = route.overrideModel.trimmed();
  const QString trimmedReasoningOverride = route.reasoningOverrideModel.trimmed();
  const QString trimmedSuffix = route.reasoningModelSuffix.trimmed();
  const QString trimmedMax = route.reasoningEffortMax.trimmed().toLower();
  const QString normalizedInputEffort = sampleEffort.trimmed().toLower();

  // Normal (non-reasoning) request: override_model or client passthrough.
  if (!trimmedOverride.isEmpty()) {
    out.normalModel = trimmedOverride;
  } else {
    out.normalModel = QStringLiteral("%1 (客户端原值)").arg(sampleClientModel);
  }

  // Reasoning request precedence (docs/subsystems/agent-wiring-and-routing.md §2):
  //   1. reasoning_override_model takes precedence over override_model.
  //   2. Fall back to override_model, then client model.
  //   3. Append reasoning_model_suffix if non-empty and not already present.
  QString thinkBase;
  if (!trimmedReasoningOverride.isEmpty()) {
    thinkBase = trimmedReasoningOverride;
  } else if (!trimmedOverride.isEmpty()) {
    thinkBase = trimmedOverride;
  } else {
    thinkBase = sampleClientModel;
  }

  if (!trimmedSuffix.isEmpty() && !thinkBase.endsWith(trimmedSuffix)) {
    thinkBase.append(trimmedSuffix);
  }
  out.reasoningModel = thinkBase;

  // Effort clamping: clamp strictly downward when input rank > max rank;
  // never upgrade a lower client effort (e.g. medium with max=high stays medium).
  const int inRank = effortRank(normalizedInputEffort);
  const int maxRank = effortRank(trimmedMax);
  if (maxRank > 0 && inRank > maxRank) {
    out.effectiveEffort = trimmedMax;
    out.effortClamped = true;
    out.effortNote =
        QStringLiteral("clamped %1 → %2").arg(normalizedInputEffort, trimmedMax);
  } else {
    out.effectiveEffort = normalizedInputEffort;
    out.effortClamped = false;
    out.effortNote =
        QStringLiteral("保持 %1 (不钳位)").arg(normalizedInputEffort);
  }

  return out;
}

QString buildAgentEndpointUrl(const QString& agentId,
                              const QString& listenHost,
                              int listenPort) {
  const QString host =
      listenHost.isEmpty() ? QStringLiteral("127.0.0.1") : listenHost;
  const QString origin =
      QStringLiteral("http://%1:%2").arg(host, QString::number(listenPort));
  if (agentId == QLatin1String("zcode")) {
    return origin + QStringLiteral("/agent/zcode/v1");
  }
  if (agentId == QLatin1String("claude")) {
    // Red-line contract: NO /v1 suffix for Claude Code (prevents 400 duplicate_v1_prefix).
    return origin + QStringLiteral("/agent/claude");
  }
  if (agentId == QLatin1String("codex")) {
    // Red-line contract: MUST include /v1 for Codex CLI.
    return origin + QStringLiteral("/agent/codex/v1");
  }
  if (agentId == QLatin1String("gemini")) {
    return origin + QStringLiteral("/agent/gemini/v1beta");
  }
  return origin + QStringLiteral("/v1");
}

QString buildAgentWrapCommand(const QString& agentId) {
  if (agentId == QLatin1String("zcode")) {
    return QStringLiteral("lexweir wrap -- zcode");
  }
  if (agentId == QLatin1String("claude")) {
    return QStringLiteral("lexweir wrap -- claude");
  }
  if (agentId == QLatin1String("codex")) {
    return QStringLiteral("lexweir wrap -- codex");
  }
  if (agentId == QLatin1String("gemini")) {
    return QStringLiteral("lexweir wrap -- gemini");
  }
  return QStringLiteral("lexweir wrap -- <your-agent-cmd>");
}

QString buildAgentWrapEnvPreview(const QString& agentId,
                                 const QString& listenHost,
                                 int listenPort) {
  const QString host =
      listenHost.isEmpty() ? QStringLiteral("127.0.0.1") : listenHost;
  const QString origin =
      QStringLiteral("http://%1:%2").arg(host, QString::number(listenPort));

  if (agentId == QLatin1String("zcode")) {
    return QStringLiteral(
               "OPENAI_BASE_URL=%1/agent/zcode/v1\n"
               "ANTHROPIC_BASE_URL=%1/agent/zcode\n"
               "LEXWEIR_WRAPPED_AGENT=zcode")
        .arg(origin);
  }
  if (agentId == QLatin1String("claude")) {
    return QStringLiteral(
               "ANTHROPIC_BASE_URL=%1/agent/claude  # 不带 /v1，防 400 duplicate_v1_prefix\n"
               "LEXWEIR_WRAPPED_AGENT=claude")
        .arg(origin);
  }
  if (agentId == QLatin1String("codex")) {
    return QStringLiteral(
               "OPENAI_BASE_URL=%1/agent/codex/v1\n"
               "LEXWEIR_WRAPPED_AGENT=codex")
        .arg(origin);
  }
  if (agentId == QLatin1String("gemini")) {
    return QStringLiteral(
               "GEMINI_API_BASE_URL=%1/agent/gemini\n"
               "LEXWEIR_WRAPPED_AGENT=gemini")
        .arg(origin);
  }
  return QStringLiteral(
             "OPENAI_BASE_URL=%1/v1\n"
             "LEXWEIR_WRAPPED_AGENT=openai_generic")
      .arg(origin);
}

QString defaultAgentConfigPath(const QString& agentId) {
  if (agentId == QLatin1String("zcode")) {
    return QStringLiteral("~/.zcode/v2/config.json");
  }
  if (agentId == QLatin1String("claude")) {
    return QStringLiteral("~/.claude/settings.json");
  }
  if (agentId == QLatin1String("codex")) {
    return QStringLiteral("~/.codex/config.toml");
  }
  if (agentId == QLatin1String("gemini")) {
    return QStringLiteral("~/.gemini/settings.json");
  }
  return QStringLiteral("环境变量注入 (OpenAI Generic)");
}

DraftValidationError validateStudioDraftLocally(
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents) {
  QSet<QString> seenIds;
  QSet<QString> enabledIds;

  for (std::size_t i = 0; i < upstreams.size(); ++i) {
    const auto& u = upstreams[i];
    const QString trimmedId = u.id.trimmed();
    if (trimmedId.isEmpty()) {
      return DraftValidationError{
          false,
          QStringLiteral("policy_syntax_error"),
          static_cast<int>(i + 1),
          QStringLiteral("upstreams[%1].id 不能为空").arg(i),
          {},
          {}};
    }
    if (seenIds.contains(trimmedId)) {
      return DraftValidationError{
          false,
          QStringLiteral("policy_constraint_violation"),
          static_cast<int>(i + 1),
          QStringLiteral("重复的上游 ID: '%1'").arg(trimmedId),
          {},
          trimmedId};
    }
    seenIds.insert(trimmedId);
    if (u.host.trimmed().isEmpty()) {
      return DraftValidationError{
          false,
          QStringLiteral("policy_constraint_violation"),
          static_cast<int>(i + 1),
          QStringLiteral("上游 '%1' 的 host 不能为空").arg(trimmedId),
          {},
          trimmedId};
    }
    if (u.port < 1 || u.port > 65535) {
      return DraftValidationError{
          false,
          QStringLiteral("policy_constraint_violation"),
          static_cast<int>(i + 1),
          QStringLiteral("上游 '%1' 端口超出合法范围 (1..65535): %2")
              .arg(trimmedId)
              .arg(u.port),
          {},
          trimmedId};
    }
    if (u.weight < 1 || u.weight > 10000) {
      return DraftValidationError{
          false,
          QStringLiteral("policy_constraint_violation"),
          static_cast<int>(i + 1),
          QStringLiteral("上游 '%1' 权重超出合法范围 (1..10000): %2")
              .arg(trimmedId)
              .arg(u.weight),
          {},
          trimmedId};
    }
    if (u.enabled) {
      enabledIds.insert(trimmedId);
    }
  }

  for (std::size_t i = 0; i < agents.size(); ++i) {
    const auto& a = agents[i];
    if (a.allowedTiers.isEmpty()) {
      return DraftValidationError{
          false,
          QStringLiteral("policy_constraint_violation"),
          static_cast<int>(i + 1),
          QStringLiteral("routes[agent=%1].allowed_tiers 不能为空").arg(a.id),
          a.id,
          a.defaultUpstream};
    }
    if (!enabledIds.contains(a.defaultUpstream)) {
      const bool existsDisabled = seenIds.contains(a.defaultUpstream);
      return DraftValidationError{
          false,
          QStringLiteral("policy_reference_error"),
          static_cast<int>(i + 1),
          QStringLiteral("routes[agent=%1].default_upstream = \"%2\" → %3")
              .arg(a.id,
                   a.defaultUpstream,
                   existsDisabled ? QStringLiteral("已被停用")
                                  : QStringLiteral("上游不存在")),
          a.id,
          a.defaultUpstream};
    }
  }

  return DraftValidationError{};
}

QString serializePolicyDraftYaml(
    const QString& listenHost,
    int listenPort,
    bool auditOnly,
    bool noCrossTierFailover,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    int listenWorkers) {
  QString out;
  out.reserve(4096);
  out += QStringLiteral("no_cross_tier_failover: %1\n")
             .arg(noCrossTierFailover ? QStringLiteral("true")
                                      : QStringLiteral("false"));
  out += QStringLiteral("audit_only: %1\n")
             .arg(auditOnly ? QStringLiteral("true") : QStringLiteral("false"));
  out += QStringLiteral("\nlisten:\n");
  const QString effectiveListenHost =
      listenHost.trimmed().isEmpty() ? QStringLiteral("127.0.0.1")
                                     : listenHost.trimmed();
  out += QStringLiteral("  host: %1\n").arg(yamlQuote(effectiveListenHost));
  out += QStringLiteral("  port: %1\n").arg(listenPort);
  out += QStringLiteral("  workers: %1\n").arg(std::clamp(listenWorkers, 1, 256));

  out += QStringLiteral("\nupstreams:\n");
  for (const auto& u : upstreams) {
    if (!u.enabled) {
      continue;
    }
    out += QStringLiteral("  - id: %1\n").arg(yamlQuote(u.id.trimmed()));
    if (!u.plugin.trimmed().isEmpty()) {
      out += QStringLiteral("    plugin: %1\n").arg(yamlQuote(u.plugin.trimmed()));
    }
    out += QStringLiteral("    host: %1\n").arg(yamlQuote(u.host.trimmed()));
    out += QStringLiteral("    port: %1\n").arg(u.port);
    out += QStringLiteral("    tls: %1\n")
               .arg(u.tls ? QStringLiteral("true") : QStringLiteral("false"));
    if (!u.basePathPrefix.trimmed().isEmpty()) {
      out += QStringLiteral("    base_path_prefix: %1\n")
                 .arg(yamlQuote(u.basePathPrefix.trimmed()));
    }
    out += QStringLiteral("    protocol: %1\n").arg(u.protocol.trimmed());
    out += QStringLiteral("    tool_mode: %1\n").arg(u.toolMode.trimmed());
    out += QStringLiteral("    trust_tier: %1\n").arg(u.tier.trimmed());
    const QString effectiveAuth =
        (u.tier == QLatin1String("web_session_sidecar") &&
         u.authMode == QLatin1String("passthrough"))
            ? QStringLiteral("replace")
            : u.authMode.trimmed();
    out += QStringLiteral("    auth_mode: %1\n").arg(effectiveAuth);
    out += QStringLiteral("    weight: %1\n").arg(std::max(1, u.weight));
    out += QStringLiteral("    cooldown_sec: %1\n")
               .arg(std::clamp(u.cooldownSec, 0, 86400));
  }

  if (!agents.empty()) {
    out += QStringLiteral("\nroutes:\n");
    for (const auto& a : agents) {
      out += QStringLiteral("  - agent: %1\n").arg(yamlQuote(a.id.trimmed()));
      out += QStringLiteral("    default_upstream: %1\n")
                 .arg(yamlQuote(a.defaultUpstream.trimmed()));
      if (!a.allowedTiers.isEmpty()) {
        out += QStringLiteral("    allowed_tiers: [%1]\n")
                   .arg(a.allowedTiers.join(QStringLiteral(", ")));
      }
      if (!a.confidentialMinTier.trimmed().isEmpty()) {
        out += QStringLiteral("    confidential_min_tier: %1\n")
                   .arg(a.confidentialMinTier.trimmed());
      }
      if (!a.overrideModel.trimmed().isEmpty()) {
        out += QStringLiteral("    override_model: %1\n")
                   .arg(yamlQuote(a.overrideModel.trimmed()));
      }
      if (!a.reasoningOverrideModel.trimmed().isEmpty()) {
        out += QStringLiteral("    reasoning_override_model: %1\n")
                   .arg(yamlQuote(a.reasoningOverrideModel.trimmed()));
      }
      if (!a.reasoningModelSuffix.trimmed().isEmpty()) {
        out += QStringLiteral("    reasoning_model_suffix: %1\n")
                   .arg(yamlQuote(a.reasoningModelSuffix.trimmed()));
      }
      if (!a.reasoningEffortMax.trimmed().isEmpty()) {
        out += QStringLiteral("    reasoning_effort_max: %1\n")
                   .arg(a.reasoningEffortMax.trimmed());
      }
    }
  }

  return out;
}

std::vector<UpstreamItem> defaultDemoUpstreams() {
  return {
      UpstreamItem{
          .id = QStringLiteral("corp_vllm_internal"),
          .tier = QStringLiteral("local_private"),
          .plugin = QString(),
          .host = QStringLiteral("10.18.0.42"),
          .port = 8000,
          .tls = true,
          .basePathPrefix = QStringLiteral("/v1"),
          .protocol = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("native"),
          .authMode = QStringLiteral("replace"),
          .credMask = QStringLiteral("sk-corp-••••91a0"),
          .weight = 100,
          .cooldownSec = 30,
          .enabled = true,
          .health = QStringLiteral("ok"),
          .latencyMs = 38,
          .inCooldown = false,
          .cooldownRemainingMs = 0,
          .enterpriseOwned = true,
          .errorMsg = QString(),
      },
      UpstreamItem{
          .id = QStringLiteral("anthropic_zdr_prod"),
          .tier = QStringLiteral("enterprise_zdr"),
          .plugin = QString(),
          .host = QStringLiteral("api.anthropic.com"),
          .port = 443,
          .tls = true,
          .basePathPrefix = QStringLiteral("/v1"),
          .protocol = QStringLiteral("anthropic_messages"),
          .toolMode = QStringLiteral("native"),
          .authMode = QStringLiteral("replace"),
          .credMask = QStringLiteral("sk-ant-••••7f2c"),
          .weight = 100,
          .cooldownSec = 60,
          .enabled = true,
          .health = QStringLiteral("ok"),
          .latencyMs = 184,
          .inCooldown = false,
          .cooldownRemainingMs = 0,
          .enterpriseOwned = true,
          .errorMsg = QString(),
      },
      UpstreamItem{
          .id = QStringLiteral("openai_zdr_backup"),
          .tier = QStringLiteral("enterprise_zdr"),
          .plugin = QString(),
          .host = QStringLiteral("api.openai.com"),
          .port = 443,
          .tls = true,
          .basePathPrefix = QStringLiteral("/v1"),
          .protocol = QStringLiteral("openai_responses"),
          .toolMode = QStringLiteral("native"),
          .authMode = QStringLiteral("replace"),
          .credMask = QStringLiteral("sk-proj-••••3d8b"),
          .weight = 80,
          .cooldownSec = 60,
          .enabled = true,
          .health = QStringLiteral("ok"),
          .latencyMs = 210,
          .inCooldown = false,
          .cooldownRemainingMs = 0,
          .enterpriseOwned = true,
          .errorMsg = QString(),
      },
      UpstreamItem{
          .id = QStringLiteral("personal_claude_max"),
          .tier = QStringLiteral("personal_paid"),
          .plugin = QString(),
          .host = QStringLiteral("api.anthropic.com"),
          .port = 443,
          .tls = true,
          .basePathPrefix = QStringLiteral("/v1"),
          .protocol = QStringLiteral("anthropic_messages"),
          .toolMode = QStringLiteral("native"),
          .authMode = QStringLiteral("replace"),
          .credMask = QStringLiteral("sk-ant-••••441e"),
          .weight = 100,
          .cooldownSec = 120,
          .enabled = true,
          .health = QStringLiteral("warn"),
          .latencyMs = 245,
          .inCooldown = true,
          .cooldownRemainingMs = 48000,
          .enterpriseOwned = false,
          .errorMsg = QStringLiteral(
              "429 Rate Limited · 冷却中 (剩余 48s)，已自动跳过至同级可用账号"),
      },
      UpstreamItem{
          .id = QStringLiteral("local_gemini_web"),
          .tier = QStringLiteral("web_session_sidecar"),
          .plugin = QStringLiteral("gemini-web"),
          .host = QStringLiteral("127.0.0.1"),
          .port = 4982,
          .tls = false,
          .basePathPrefix = QStringLiteral("/v1"),
          .protocol = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("xml_shim"),
          .authMode = QStringLiteral("replace"),
          .credMask = QStringLiteral("__Secure-1PSID=••••x9kQ"),
          .weight = 100,
          .cooldownSec = 30,
          .enabled = true,
          .health = QStringLiteral("ok"),
          .latencyMs = 142,
          .inCooldown = false,
          .cooldownRemainingMs = 0,
          .enterpriseOwned = false,
          .errorMsg = QString(),
      },
      UpstreamItem{
          .id = QStringLiteral("external_web2api_high"),
          .tier = QStringLiteral("web_session_sidecar"),
          .plugin = QString(),
          .host = QStringLiteral("127.0.0.1"),
          .port = 8888,
          .tls = false,
          .basePathPrefix = QStringLiteral("/v1"),
          .protocol = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("native"),
          .authMode = QStringLiteral("replace"),
          .credMask = QStringLiteral("cookie-••••882a"),
          .weight = 90,
          .cooldownSec = 30,
          .enabled = true,
          .health = QStringLiteral("err"),
          .latencyMs = -1,
          .inCooldown = false,
          .cooldownRemainingMs = 0,
          .enterpriseOwned = false,
          .errorMsg = QStringLiteral("401 Unauthorized · Web Session Cookie 可能已过期"),
      },
  };
}

std::vector<AgentRouteItem> defaultDemoAgents() {
  return {
      AgentRouteItem{
          .id = QStringLiteral("zcode"),
          .name = QStringLiteral("ZCode"),
          .icon = QStringLiteral("ZC"),
          .defaultUpstream = QStringLiteral("external_web2api_high"),
          .allowedTiers = {QStringLiteral("local_private"),
                           QStringLiteral("enterprise_zdr"),
                           QStringLiteral("personal_paid"),
                           QStringLiteral("web_session_sidecar")},
          .confidentialMinTier = QStringLiteral("enterprise_zdr"),
          .overrideModel = QStringLiteral("gemini-3.1-pro"),
          .reasoningOverrideModel = QString(),
          .reasoningModelSuffix = QStringLiteral("@think=high"),
          .reasoningEffortMax = QStringLiteral("high"),
          .attachMode = QStringLiteral("managed"),
          .configPath = defaultAgentConfigPath(QStringLiteral("zcode")),
          .backupSha = QStringLiteral("9f3c2a1e...74b2"),
          .enterpriseRestricted = false,
      },
      AgentRouteItem{
          .id = QStringLiteral("claude"),
          .name = QStringLiteral("Claude Code"),
          .icon = QStringLiteral("CC"),
          .defaultUpstream = QStringLiteral("anthropic_zdr_prod"),
          .allowedTiers = {QStringLiteral("local_private"),
                           QStringLiteral("enterprise_zdr"),
                           QStringLiteral("personal_paid")},
          .confidentialMinTier = QStringLiteral("enterprise_zdr"),
          .overrideModel = QString(),
          .reasoningOverrideModel = QString(),
          .reasoningModelSuffix = QString(),
          .reasoningEffortMax = QStringLiteral("high"),
          .attachMode = QStringLiteral("wrap"),
          .configPath = defaultAgentConfigPath(QStringLiteral("claude")),
          .backupSha = QString(),
          .enterpriseRestricted = false,
      },
      AgentRouteItem{
          .id = QStringLiteral("codex"),
          .name = QStringLiteral("Codex CLI"),
          .icon = QStringLiteral("CX"),
          .defaultUpstream = QStringLiteral("openai_zdr_backup"),
          .allowedTiers = {QStringLiteral("local_private"),
                           QStringLiteral("enterprise_zdr"),
                           QStringLiteral("personal_paid")},
          .confidentialMinTier = QStringLiteral("enterprise_zdr"),
          .overrideModel = QString(),
          .reasoningOverrideModel = QString(),
          .reasoningModelSuffix = QString(),
          .reasoningEffortMax = QStringLiteral("xhigh"),
          .attachMode = QStringLiteral("drift"),
          .configPath = defaultAgentConfigPath(QStringLiteral("codex")),
          .backupSha = QStringLiteral("4d19c8aa...10e9"),
          .enterpriseRestricted = false,
      },
      AgentRouteItem{
          .id = QStringLiteral("gemini"),
          .name = QStringLiteral("Gemini CLI"),
          .icon = QStringLiteral("GM"),
          .defaultUpstream = QStringLiteral("local_gemini_web"),
          .allowedTiers = {QStringLiteral("local_private"),
                           QStringLiteral("enterprise_zdr"),
                           QStringLiteral("personal_paid"),
                           QStringLiteral("web_session_sidecar")},
          .confidentialMinTier = QStringLiteral("enterprise_zdr"),
          .overrideModel = QString(),
          .reasoningOverrideModel = QStringLiteral("gemini-3.1-pro-thinking"),
          .reasoningModelSuffix = QString(),
          .reasoningEffortMax = QStringLiteral("high"),
          .attachMode = QStringLiteral("unattached"),
          .configPath = defaultAgentConfigPath(QStringLiteral("gemini")),
          .backupSha = QString(),
          .enterpriseRestricted = true,
      },
      AgentRouteItem{
          .id = QStringLiteral("default"),
          .name = QStringLiteral("Default / 其他兼容客户端"),
          .icon = QStringLiteral("DF"),
          .defaultUpstream = QStringLiteral("local_gemini_web"),
          .allowedTiers = {QStringLiteral("local_private"),
                           QStringLiteral("enterprise_zdr"),
                           QStringLiteral("personal_paid"),
                           QStringLiteral("web_session_sidecar")},
          .confidentialMinTier = QStringLiteral("enterprise_zdr"),
          .overrideModel = QString(),
          .reasoningOverrideModel = QString(),
          .reasoningModelSuffix = QString(),
          .reasoningEffortMax = QString(),
          .attachMode = QStringLiteral("wrap"),
          .configPath = defaultAgentConfigPath(QStringLiteral("default")),
          .backupSha = QString(),
          .enterpriseRestricted = false,
      },
  };
}

std::vector<RedactedTrafficItem> defaultDemoTrafficTraces() {
  const qint64 baseMs = QDateTime::currentMSecsSinceEpoch();
  return {
      RedactedTrafficItem{
          .seq = 9842,
          .timestampUnixMs = baseMs - 12000,
          .policyRev = 14,
          .allowed = false,
          .rejectHttpStatus = 400,
          .rejectCode = QStringLiteral("confidential_blocked_on_web_sidecar"),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("zcode"),
          .ingressProto = QStringLiteral("openai_chat"),
          .egressProto = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("xml_shim"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/chat/completions"),
          .forwardedTarget = QString(),
          .upstreamId = QStringLiteral("local_gemini_web"),
          .trustTier = QStringLiteral("web_session_sidecar"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = true,
          .httpStatus = 400,
          .modelIn = QStringLiteral("claude-sonnet-4"),
          .modelOut = QStringLiteral("-"),
          .effortIn = QStringLiteral("xhigh"),
          .effortOut = QStringLiteral("-"),
          .strippedHeaders = {QStringLiteral("Authorization"),
                              QStringLiteral("x-api-key")},
          .confidentialRuleKind = QStringLiteral("confidential_comment"),
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 118,
          .ttftMs = 0,
          .totalMs = 0,
          .promptTokens = 0,
          .completionTokens = 0,
          .reasoningTokens = 0,
          .cacheReadTokens = 0,
          .totalTokens = 0,
          .systemBytes = 3420,
          .toolsBytes = 6180,
          .historyBytes = 8420,
          .currentTurnBytes = 1240,
          .shimmedToolCalls = 0,
      },
      RedactedTrafficItem{
          .seq = 9841,
          .timestampUnixMs = baseMs - 45000,
          .policyRev = 14,
          .allowed = true,
          .rejectHttpStatus = 0,
          .rejectCode = QString(),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("claude"),
          .ingressProto = QStringLiteral("anthropic_messages"),
          .egressProto = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/messages"),
          .forwardedTarget = QStringLiteral("/v1/chat/completions"),
          .upstreamId = QStringLiteral("openai_zdr_backup"),
          .trustTier = QStringLiteral("enterprise_zdr"),
          .failedOver = true,
          .sameTierFailover = true,
          .failoverFromUpstream = QStringLiteral("anthropic_zdr_prod"),
          .blockedCrossTier = false,
          .httpStatus = 200,
          .modelIn = QStringLiteral("claude-sonnet-4"),
          .modelOut = QStringLiteral("gpt-5.3"),
          .effortIn = QStringLiteral("xhigh"),
          .effortOut = QStringLiteral("high"),
          .strippedHeaders = {QStringLiteral("x-api-key"),
                              QStringLiteral("anthropic-beta"),
                              QStringLiteral("anthropic-version")},
          .confidentialRuleKind = QStringLiteral("none"),
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 164,
          .ttftMs = 640,
          .totalMs = 2480,
          .promptTokens = 14200,
          .completionTokens = 1120,
          .reasoningTokens = 480,
          .cacheReadTokens = 9600,
          .totalTokens = 15320,
          .systemBytes = 4200,
          .toolsBytes = 11800,
          .historyBytes = 18600,
          .currentTurnBytes = 2150,
          .shimmedToolCalls = 2,
      },
      RedactedTrafficItem{
          .seq = 9840,
          .timestampUnixMs = baseMs - 95000,
          .policyRev = 14,
          .allowed = false,
          .rejectHttpStatus = 403,
          .rejectCode = QStringLiteral("dns_rebinding_blocked"),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("gemini"),
          .ingressProto = QStringLiteral("gemini_generate"),
          .egressProto = QStringLiteral("gemini_generate"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath =
              QStringLiteral("/v1beta/models/gemini-3.1-pro:streamGenerateContent"),
          .forwardedTarget = QString(),
          .upstreamId = QStringLiteral("local_gemini_web"),
          .trustTier = QStringLiteral("web_session_sidecar"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = false,
          .httpStatus = 403,
          .modelIn = QStringLiteral("gemini-3.1-pro"),
          .modelOut = QStringLiteral("-"),
          .effortIn = QStringLiteral("none"),
          .effortOut = QStringLiteral("-"),
          .strippedHeaders = {QStringLiteral("x-goog-api-key")},
          .confidentialRuleKind = QStringLiteral("none"),
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 38,
          .ttftMs = 0,
          .totalMs = 0,
          .promptTokens = 0,
          .completionTokens = 0,
          .reasoningTokens = 0,
          .cacheReadTokens = 0,
          .totalTokens = 0,
          .systemBytes = 0,
          .toolsBytes = 0,
          .historyBytes = 0,
          .currentTurnBytes = 0,
          .shimmedToolCalls = 0,
      },
      RedactedTrafficItem{
          .seq = 9839,
          .timestampUnixMs = baseMs - 140000,
          .policyRev = 14,
          .allowed = true,
          .rejectHttpStatus = 0,
          .rejectCode = QString(),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("codex"),
          .ingressProto = QStringLiteral("openai_responses"),
          .egressProto = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("none"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/responses"),
          .forwardedTarget = QStringLiteral("/v1/chat/completions"),
          .upstreamId = QStringLiteral("corp_vllm_internal"),
          .trustTier = QStringLiteral("local_private"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = false,
          .httpStatus = 200,
          .modelIn = QStringLiteral("gpt-5.3"),
          .modelOut = QStringLiteral("qwen3-coder-32b"),
          .effortIn = QStringLiteral("medium"),
          .effortOut = QStringLiteral("medium"),
          .strippedHeaders = {QStringLiteral("Authorization")},
          .confidentialRuleKind = QStringLiteral("confidential_comment"),
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 92,
          .ttftMs = 210,
          .totalMs = 1090,
          .promptTokens = 9600,
          .completionTokens = 640,
          .reasoningTokens = 0,
          .cacheReadTokens = 4100,
          .totalTokens = 10240,
          .systemBytes = 2800,
          .toolsBytes = 3100,
          .historyBytes = 12400,
          .currentTurnBytes = 1650,
          .shimmedToolCalls = 0,
      },
  };
}

}  // namespace lexweir::studio
