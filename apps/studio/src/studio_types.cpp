#include "studio_types.hpp"

#include <QDateTime>
#include <QSet>
#include <QTimeZone>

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

QString trustTierShortCode(const QString& tierId) {
  if (tierId == QLatin1String("local_private")) {
    return QStringLiteral("T0");
  }
  if (tierId == QLatin1String("enterprise_zdr")) {
    return QStringLiteral("T1");
  }
  if (tierId == QLatin1String("personal_paid")) {
    return QStringLiteral("T2");
  }
  if (tierId == QLatin1String("web_session_sidecar")) {
    return QStringLiteral("T3");
  }
  return QStringLiteral("T?");
}

QString agentDisplayNameForId(const QString& agentId) {
  const QString id = agentId.trimmed().toLower();
  if (id == QLatin1String("claude")) {
    return QStringLiteral("Claude Code");
  }
  if (id == QLatin1String("zcode")) {
    return QStringLiteral("ZCode");
  }
  if (id == QLatin1String("codex")) {
    return QStringLiteral("Codex CLI");
  }
  if (id == QLatin1String("gemini")) {
    return QStringLiteral("Gemini CLI");
  }
  if (id == QLatin1String("default") || id == QLatin1String("openai_generic") ||
      id.isEmpty()) {
    return QStringLiteral("Default");
  }
  return agentId;
}

QString formatTrafficTimeMs(qint64 timestampUnixMs) {
  if (timestampUnixMs <= 0) {
    return QStringLiteral("--:--:--.---");
  }
  const QDateTime dt = QDateTime::fromMSecsSinceEpoch(timestampUnixMs);
  return dt.toString(QStringLiteral("HH:mm:ss.zzz"));
}

QString synthesizeTrafficSessionId(const QString& agentId,
                                   quint64 policyRev,
                                   qint64 timestampUnixMs) {
  const QString normalizedAgent =
      (agentId.isEmpty() || agentId == QLatin1String("openai_generic"))
          ? QStringLiteral("default")
          : agentId.trimmed().toLower();
  // Group contiguous turns from the same agent & policy revision within 10-minute windows.
  const qint64 bucket =
      (timestampUnixMs > 0) ? (timestampUnixMs / (10LL * 60LL * 1000LL)) : 0LL;
  return QStringLiteral("sess_%1_r%2_%3")
      .arg(normalizedAgent)
      .arg(policyRev)
      .arg(bucket % 10000LL, 4, 10, QLatin1Char('0'));
}

QString TrafficTraceItem::statusKind() const {
  if (!allowed || rejectHttpStatus >= 400 ||
      rejectCode == QLatin1String("confidential_blocked_cross_tier") ||
      rejectCode == QLatin1String("confidential_blocked_on_web_sidecar") ||
      rejectCode == QLatin1String("dns_rebinding_blocked") ||
      rejectCode == QLatin1String("gateway_killed")) {
    return QStringLiteral("block");
  }
  if (failedOver || sameTierFailover || !failoverFromUpstream.isEmpty() ||
      httpStatus == 429) {
    return QStringLiteral("failover");
  }
  if (auditLoggedConfidential) {
    return QStringLiteral("audit");
  }
  return QStringLiteral("ok");
}

int TrafficTraceItem::effectiveHttpStatus() const noexcept {
  if (!allowed && rejectHttpStatus > 0) {
    return rejectHttpStatus;
  }
  if (httpStatus > 0) {
    return httpStatus;
  }
  return allowed ? 200 : 400;
}

QString TrafficTraceItem::formattedTime() const {
  return formatTrafficTimeMs(timestampUnixMs);
}

QString TrafficTraceItem::agentDisplayName() const {
  return agentDisplayNameForId(agent);
}

QString TrafficTraceItem::confidentialSummary() const {
  if (rejectCode == QLatin1String("dns_rebinding_blocked")) {
    return QStringLiteral("非法回环 Host / Origin 探测");
  }
  if (rejectCode == QLatin1String("gateway_killed")) {
    return QStringLiteral("Kill Switch 紧急断流已激活");
  }
  if (confidentialRuleKind == QLatin1String("confidential_comment")) {
    return auditLoggedConfidential
               ? QStringLiteral("Audit-Only 放行：源码 @confidential 注释")
               : QStringLiteral("源码 @confidential 机密标记");
  }
  if (confidentialRuleKind == QLatin1String("pem_private_key")) {
    return auditLoggedConfidential
               ? QStringLiteral("Audit-Only 放行：PEM 私钥头")
               : QStringLiteral("PEM / OpenSSH 私钥头");
  }
  if (confidentialRuleKind == QLatin1String("env_prod")) {
    return auditLoggedConfidential
               ? QStringLiteral("Audit-Only 放行：.env.prod 生产配置")
               : QStringLiteral(".env.prod 生产配置特征");
  }
  if (confidentialRuleKind == QLatin1String("protected_path")) {
    return auditLoggedConfidential
               ? QStringLiteral("Audit-Only 放行：受保护源码路径规则")
               : QStringLiteral("受保护路径规则命中");
  }
  if (auditLoggedConfidential) {
    return QStringLiteral("Audit-Only 试运行放行（仅审计不阻断）");
  }
  return {};
}

QString TrafficTraceItem::displayPath() const {
  if (!forwardedTarget.isEmpty()) {
    return forwardedTarget;
  }
  if (!strippedSubpath.isEmpty()) {
    const QString normAgent =
        (agent.isEmpty() || agent == QLatin1String("openai_generic") ||
         agent == QLatin1String("default"))
            ? QString()
            : (QStringLiteral("/agent/") + agent);
    return normAgent + strippedSubpath;
  }
  return QStringLiteral("/v1/chat/completions");
}

QVariantMap TrafficTraceItem::toVariantMap(bool enterpriseMode) const {
  const QString kind = statusKind();
  const int effStatus = effectiveHttpStatus();
  const bool isBlock = (kind == QLatin1String("block"));

  int gwPct = 0;
  int ttftPct = 0;
  int streamPct = 0;
  const quint64 streamMs = (totalMs > ttftMs) ? (totalMs - ttftMs) : 0;
  if (!isBlock) {
    const double totalD = std::max(1.0, static_cast<double>(totalMs));
    const double gwMs = static_cast<double>(gatewayOverheadUs) / 1000.0;
    gwPct = std::clamp(static_cast<int>(std::lround((gwMs / totalD) * 100.0)), 4, 24);
    const int rem = 100 - gwPct;
    if (ttftMs == 0 && streamMs == 0) {
      ttftPct = rem / 2;
      streamPct = rem - ttftPct;
    } else {
      ttftPct = std::clamp(
          static_cast<int>(std::lround((static_cast<double>(ttftMs) / totalD) * rem)),
          10,
          std::max(10, rem - 10));
      streamPct = std::max(0, rem - ttftPct);
    }
  }

  const QString resolvedSession =
      sessionId.isEmpty() ? synthesizeTrafficSessionId(agent, policyRev, timestampUnixMs)
                          : sessionId;

  QVariantMap m;
  m.insert(QStringLiteral("rowKind"), QStringLiteral("trace"));
  m.insert(QStringLiteral("seq"), static_cast<qulonglong>(seq));
  m.insert(QStringLiteral("id"), QStringLiteral("req_%1").arg(seq));
  m.insert(QStringLiteral("timestampUnixMs"), timestampUnixMs);
  m.insert(QStringLiteral("time"), formattedTime());
  m.insert(QStringLiteral("policyRev"), static_cast<qulonglong>(policyRev));
  m.insert(QStringLiteral("allowed"), allowed);
  m.insert(QStringLiteral("rejectHttpStatus"), rejectHttpStatus);
  m.insert(QStringLiteral("rejectCode"), rejectCode);
  m.insert(QStringLiteral("httpStatus"), effStatus);
  m.insert(QStringLiteral("statusKind"), kind);
  m.insert(QStringLiteral("auditLoggedConfidential"), auditLoggedConfidential);

  m.insert(QStringLiteral("agent"), agent);
  m.insert(QStringLiteral("agentName"), agentDisplayName());
  m.insert(QStringLiteral("member"), enterpriseMode ? member : QString());
  m.insert(QStringLiteral("sessionId"), resolvedSession);

  m.insert(QStringLiteral("ingressProto"), ingressProto);
  m.insert(QStringLiteral("egressProto"), egressProto);
  m.insert(QStringLiteral("crossProtocol"),
           !ingressProto.isEmpty() && !egressProto.isEmpty() &&
               ingressProto != egressProto);
  m.insert(QStringLiteral("toolMode"), toolMode);
  m.insert(QStringLiteral("effectiveAuthMode"), effectiveAuthMode);
  m.insert(QStringLiteral("stripClientCredentials"), stripClientCredentials);
  m.insert(QStringLiteral("strippedSubpath"), strippedSubpath);
  m.insert(QStringLiteral("forwardedTarget"), forwardedTarget);
  m.insert(QStringLiteral("displayPath"), displayPath());

  m.insert(QStringLiteral("upstreamId"), upstreamId.isEmpty() ? QStringLiteral("-") : upstreamId);
  m.insert(QStringLiteral("trustTier"), trustTier);
  m.insert(QStringLiteral("tierCode"), trustTierCode(trustTier));
  m.insert(QStringLiteral("tierShortCode"), trustTierShortCode(trustTier));
  m.insert(QStringLiteral("tierDisplayName"), trustTierDisplayName(trustTier));
  m.insert(QStringLiteral("failedOver"), failedOver);
  m.insert(QStringLiteral("sameTierFailover"), sameTierFailover);
  m.insert(QStringLiteral("failoverFromUpstream"), failoverFromUpstream);
  m.insert(QStringLiteral("blockedCrossTier"), blockedCrossTier);

  m.insert(QStringLiteral("modelIn"), modelIn);
  m.insert(QStringLiteral("modelOut"), modelOut);
  m.insert(QStringLiteral("effortIn"), effortIn);
  m.insert(QStringLiteral("effortOut"), effortOut);
  m.insert(QStringLiteral("effortClamped"),
           !effortIn.isEmpty() && !effortOut.isEmpty() &&
               effortOut != QLatin1String("-") && effortIn != effortOut);

  m.insert(QStringLiteral("strippedHeaders"), strippedHeaders);
  m.insert(QStringLiteral("confidentialRuleKind"), confidentialRuleKind);
  m.insert(QStringLiteral("confidentialSummary"), confidentialSummary());
  m.insert(QStringLiteral("secretsVaulted"), secretsVaulted);
  m.insert(QStringLiteral("syntheticSelfTest"), syntheticSelfTest);

  m.insert(QStringLiteral("gatewayOverheadUs"), static_cast<qulonglong>(gatewayOverheadUs));
  m.insert(QStringLiteral("ttftMs"), static_cast<qulonglong>(ttftMs));
  m.insert(QStringLiteral("streamMs"), static_cast<qulonglong>(streamMs));
  m.insert(QStringLiteral("totalMs"), static_cast<qulonglong>(totalMs));
  m.insert(QStringLiteral("ganttGwPct"), gwPct);
  m.insert(QStringLiteral("ganttTtftPct"), ttftPct);
  m.insert(QStringLiteral("ganttStreamPct"), streamPct);
  m.insert(QStringLiteral("durationLabel"),
           isBlock
               ? QStringLiteral("%1ms").arg(static_cast<double>(gatewayOverheadUs) / 1000.0, 0, 'f', 2)
               : (totalMs >= 1000
                      ? QStringLiteral("%1s").arg(static_cast<double>(totalMs) / 1000.0, 0, 'f', 2)
                      : QStringLiteral("%1ms").arg(totalMs)));

  m.insert(QStringLiteral("promptTokens"), static_cast<qulonglong>(promptTokens));
  m.insert(QStringLiteral("completionTokens"), static_cast<qulonglong>(completionTokens));
  m.insert(QStringLiteral("reasoningTokens"), static_cast<qulonglong>(reasoningTokens));
  m.insert(QStringLiteral("cacheReadTokens"), static_cast<qulonglong>(cacheReadTokens));
  const quint64 effectiveTotalTokens =
      (totalTokens > 0) ? totalTokens : (promptTokens + completionTokens);
  m.insert(QStringLiteral("totalTokens"), static_cast<qulonglong>(effectiveTotalTokens));
  m.insert(QStringLiteral("shimmedToolCalls"), static_cast<quint32>(shimmedToolCalls));
  return m;
}

QVariantMap MetroStation::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("step"), step);
  m.insert(QStringLiteral("state"), state);
  m.insert(QStringLiteral("title"), title);
  m.insert(QStringLiteral("tag"), tag);
  m.insert(QStringLiteral("description"), description);
  return m;
}

QVariantMap RemediationAction::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("id"), id);
  m.insert(QStringLiteral("label"), label);
  m.insert(QStringLiteral("style"), style);
  m.insert(QStringLiteral("enabled"), enabled);
  m.insert(QStringLiteral("locked"), locked);
  m.insert(QStringLiteral("disabledReason"), disabledReason);
  m.insert(QStringLiteral("targetAgentId"), targetAgentId);
  m.insert(QStringLiteral("targetUpstreamId"), targetUpstreamId);
  return m;
}

bool trafficTraceMatchesFilter(const TrafficTraceItem& item,
                               const TrafficQueryParams& params) {
  if (params.hideSynthetic && item.syntheticSelfTest) {
    return false;
  }

  const QString af = params.agentFilter.trimmed().toLower();
  if (!af.isEmpty() && af != QLatin1String("all")) {
    const QString normItemAgent =
        (item.agent == QLatin1String("openai_generic") || item.agent.isEmpty())
            ? QStringLiteral("default")
            : item.agent.trimmed().toLower();
    const QString normFilter =
        (af == QLatin1String("openai_generic")) ? QStringLiteral("default") : af;
    if (normItemAgent != normFilter) {
      return false;
    }
  }

  const QString sf = params.statusFilter.trimmed().toLower();
  if (sf.isEmpty() || sf == QLatin1String("all")) {
    return true;
  }
  if (sf == QLatin1String("blocked") || sf == QLatin1String("block")) {
    return item.statusKind() == QLatin1String("block");
  }
  if (sf == QLatin1String("failover_429") || sf == QLatin1String("failover") ||
      sf == QLatin1String("429")) {
    return item.failedOver || item.sameTierFailover ||
           !item.failoverFromUpstream.isEmpty() || item.httpStatus == 429;
  }
  if (sf == QLatin1String("confidential") || sf == QLatin1String("secret")) {
    return item.confidentialRuleKind != QLatin1String("none") ||
           item.auditLoggedConfidential || item.blockedCrossTier ||
           item.secretsVaulted > 0;
  }
  if (sf == QLatin1String("slow")) {
    const quint64 threshold = (params.slowThresholdMs > 0) ? params.slowThresholdMs : 2000;
    return item.totalMs > threshold || item.ttftMs > threshold;
  }
  return true;
}

std::vector<MetroStation> buildDecisionMetroMap(const TrafficTraceItem& t) {
  const QString tierShort = trustTierShortCode(t.trustTier);
  const QString tierName = trustTierDisplayName(t.trustTier);
  const QString agentName = t.agentDisplayName();
  const QString confDesc = t.confidentialSummary();
  const bool hasConfRule =
      t.confidentialRuleKind != QLatin1String("none") || t.auditLoggedConfidential;

  const bool isDnsBlock = (t.rejectCode == QLatin1String("dns_rebinding_blocked"));
  const bool isKillSwitchBlock = (t.rejectCode == QLatin1String("gateway_killed"));
  const bool isConfidentialTierBlock =
      t.rejectCode == QLatin1String("confidential_blocked_cross_tier") ||
      t.rejectCode == QLatin1String("confidential_blocked_on_web_sidecar") ||
      t.blockedCrossTier;

  // Distinguish early boundary blocks (Station 2) vs trust-fence/routing blocks (Station 3).
  const bool isStage2Stop =
      isDnsBlock || isKillSwitchBlock ||
      (!t.allowed && !isConfidentialTierBlock &&
       (t.rejectHttpStatus == 403 || t.rejectHttpStatus == 413 ||
        t.rejectHttpStatus == 503));
  const bool isStage3Stop =
      !isStage2Stop && (isConfidentialTierBlock || !t.allowed);
  const bool stoppedBeforeEgress = isStage2Stop || isStage3Stop;

  const bool isFailover =
      !stoppedBeforeEgress &&
      (t.failedOver || t.sameTierFailover || !t.failoverFromUpstream.isEmpty());
  const bool isAuditOnly = !stoppedBeforeEgress && t.auditLoggedConfidential;
  const bool isUpstreamHttpErr =
      !stoppedBeforeEgress && t.effectiveHttpStatus() >= 400;

  const QString s1State = QStringLiteral("ok");
  const QString s2State =
      isStage2Stop
          ? QStringLiteral("err")
          : ((hasConfRule || t.secretsVaulted > 0 || isConfidentialTierBlock)
                 ? QStringLiteral("warn")
                 : QStringLiteral("ok"));
  const QString s3State =
      isStage2Stop
          ? QStringLiteral("skip")
          : (isStage3Stop
                 ? QStringLiteral("err")
                 : ((isFailover || isAuditOnly) ? QStringLiteral("warn")
                                                : QStringLiteral("ok")));
  const bool modelOrEffortChanged =
      (!t.modelIn.isEmpty() && !t.modelOut.isEmpty() && t.modelOut != QLatin1String("-") &&
       t.modelIn != t.modelOut) ||
      (!t.effortIn.isEmpty() && !t.effortOut.isEmpty() &&
       t.effortOut != QLatin1String("-") && t.effortIn != t.effortOut);
  const QString s4State =
      stoppedBeforeEgress
          ? QStringLiteral("skip")
          : (modelOrEffortChanged ? QStringLiteral("warn") : QStringLiteral("ok"));
  const QString s5State =
      stoppedBeforeEgress ? QStringLiteral("skip") : QStringLiteral("ok");
  const QString s6State =
      stoppedBeforeEgress
          ? QStringLiteral("skip")
          : (isUpstreamHttpErr ? QStringLiteral("err") : QStringLiteral("ok"));

  // Station 1: Ingress recognition
  MetroStation st1;
  st1.step = 1;
  st1.state = s1State;
  st1.title = QStringLiteral("入口识别 (L1B Router)");
  st1.tag = agentName;
  st1.description =
      QStringLiteral("命中路由入口 %1（入站协议 %2），Query String 逐字节原样保留，无 /v1/v1 重复前缀。")
          .arg(t.displayPath(),
               t.ingressProto.isEmpty() ? QStringLiteral("openai_chat") : t.ingressProto);

  // Station 2: Boundary guard & confidential scanning
  MetroStation st2;
  st2.step = 2;
  st2.state = s2State;
  st2.title = QStringLiteral("边界安检与机密扫描 (L1A / L1B)");
  if (isDnsBlock) {
    st2.tag = QStringLiteral("403 dns_rebinding_blocked");
    st2.description =
        QStringLiteral("物理终止：Loopback Host / Origin DNS-Rebinding 校验失败，立即返回 HTTP 403，阻断跨源浏览器探测。");
  } else if (isKillSwitchBlock) {
    st2.tag = QStringLiteral("503 gateway_killed");
    st2.description =
        QStringLiteral("物理终止：Kill Switch 紧急断流已激活，边界门闸 Fail-Closed 立即返回 HTTP 503，拒绝放行任何字节。");
  } else if (isStage2Stop) {
    st2.tag = QStringLiteral("%1 %2")
                  .arg(t.effectiveHttpStatus())
                  .arg(t.rejectCode.isEmpty() ? QStringLiteral("blocked") : t.rejectCode);
    st2.description =
        QStringLiteral("边界安检拦截，立即返回 HTTP %1（%2）。")
            .arg(t.effectiveHttpStatus())
            .arg(t.rejectCode.isEmpty() ? QStringLiteral("fail_closed") : t.rejectCode);
  } else {
    if (t.secretsVaulted > 0) {
      st2.tag = QStringLiteral("Vault ×%1").arg(t.secretsVaulted);
    } else if (hasConfRule || isConfidentialTierBlock) {
      st2.tag = QStringLiteral("命中机密围栏");
    } else {
      st2.tag = QStringLiteral("通过");
    }
    QStringList parts;
    parts << QStringLiteral("Loopback Host/Origin 与 Kill Switch 门闸校验通过");
    if (!confDesc.isEmpty()) {
      parts << QStringLiteral("命中敏感规则：%1").arg(confDesc);
    } else {
      parts << QStringLiteral("未触发 @confidential / .env.prod / PEM 机密围栏");
    }
    if (t.secretsVaulted > 0) {
      parts << QStringLiteral("L1A Secret Vault 已隔离 %1 处高熵凭证至 SessionArena")
                   .arg(t.secretsVaulted);
    }
    st2.description = parts.join(QStringLiteral("；")) + QStringLiteral("。");
  }

  // Station 3: 4-tier trust fence & same-tier failover
  MetroStation st3;
  st3.step = 3;
  st3.state = s3State;
  st3.title = QStringLiteral("四级信任围栏与同级 Failover");
  if (isStage2Stop) {
    st3.tag = QStringLiteral("未到达");
    st3.description = QStringLiteral("前置边界安检已终止，未进入四级信任选路阶段。");
  } else if (isConfidentialTierBlock) {
    st3.tag = QStringLiteral("400 Fail-Closed");
    st3.description =
        QStringLiteral("跨级阻断（%1）：目标上游 %2 位于 %3（%4），低于机密最低信任域要求且禁止跨级外发，已物理截断。")
            .arg(t.rejectCode.isEmpty() ? QStringLiteral("confidential_blocked_cross_tier")
                                        : t.rejectCode,
                 t.upstreamId.isEmpty() ? QStringLiteral("-") : t.upstreamId,
                 tierShort,
                 tierName);
  } else if (isStage3Stop) {
    st3.tag = QStringLiteral("%1 Fail-Closed").arg(t.effectiveHttpStatus());
    st3.description =
        QStringLiteral("路由信任策略拒绝放行（%1），未建立上游连接。")
            .arg(t.rejectCode.isEmpty() ? QStringLiteral("route_blocked") : t.rejectCode);
  } else if (isFailover) {
    st3.tag = QStringLiteral("429 同级接管 · %1").arg(tierShort);
    st3.description =
        QStringLiteral("主节点 %1 触发 429 冷却，零锁零堆切换至同级（%2 %3）备节点 %4，严守 no_cross_tier_failover。")
            .arg(t.failoverFromUpstream.isEmpty() ? QStringLiteral("primary")
                                                  : t.failoverFromUpstream,
                 tierShort,
                 tierName,
                 t.upstreamId);
  } else if (isAuditOnly) {
    st3.tag = QStringLiteral("Audit-Only · %1").arg(tierShort);
    st3.description =
        QStringLiteral("Audit-Only 试运行生效：命中高敏特征但目标 %1 属于 %2（%3），已写入审计告警并放行。")
            .arg(t.upstreamId, tierShort, tierName);
  } else {
    st3.tag = QStringLiteral("%1 %2").arg(tierShort, t.upstreamId);
    st3.description =
        QStringLiteral("命中 RCU 快照 rev #%1，目标 %2（%3 %4）满足 allowed_tiers 与机密围栏约束。")
            .arg(t.policyRev)
            .arg(t.upstreamId, tierShort, tierName);
  }

  // Station 4: Model & reasoning effort clamping
  MetroStation st4;
  st4.step = 4;
  st4.state = s4State;
  st4.title = QStringLiteral("模型与思考钳位");
  if (stoppedBeforeEgress) {
    st4.tag = QStringLiteral("未到达");
    st4.description = QStringLiteral("请求已提前终止，未执行模型重写与思考档位映射。");
  } else {
    const QString mIn = t.modelIn.isEmpty() ? QStringLiteral("-") : t.modelIn;
    const QString mOut = t.modelOut.isEmpty() ? mIn : t.modelOut;
    const QString eIn = t.effortIn.isEmpty() ? QStringLiteral("default") : t.effortIn;
    const QString eOut = t.effortOut.isEmpty() ? eIn : t.effortOut;
    const bool effortClamped = (eIn != eOut && eOut != QLatin1String("-"));
    st4.tag = effortClamped
                  ? QStringLiteral("钳位 %1→%2").arg(eIn, eOut)
                  : (mIn != mOut ? QStringLiteral("已映射") : QStringLiteral("透传"));
    st4.description =
        QStringLiteral("模型：%1 → %2；思考档位：%3 → %4%5。")
            .arg(mIn,
                 mOut,
                 eIn,
                 eOut,
                 effortClamped ? QStringLiteral("（已按 reasoning_effort_max 向下钳位）")
                               : QString());
  }

  // Station 5: Cross-protocol bridge & credential stripping
  MetroStation st5;
  st5.step = 5;
  st5.state = s5State;
  st5.title = QStringLiteral("跨协议桥接与凭证剥离");
  if (stoppedBeforeEgress) {
    st5.tag = QStringLiteral("未到达");
    st5.description = QStringLiteral("请求已提前终止，未执行协议桥接或上游鉴权替换。");
  } else {
    const bool crossProto = (t.ingressProto != t.egressProto);
    st5.tag = crossProto
                  ? QStringLiteral("%1→%2").arg(t.ingressProto, t.egressProto)
                  : t.toolMode;
    const QString strippedText =
        t.strippedHeaders.isEmpty() ? QStringLiteral("无")
                                    : t.strippedHeaders.join(QStringLiteral(", "));
    st5.description =
        QStringLiteral("协议：%1 → %2；工具模式：%3%4；已剥离下游敏感头（仅头名）：%5（auth_mode: %6）。")
            .arg(t.ingressProto,
                 t.egressProto,
                 t.toolMode,
                 t.shimmedToolCalls > 0
                     ? QStringLiteral("（还原 %1 次工具调用）").arg(t.shimmedToolCalls)
                     : QString(),
                 strippedText,
                 t.effectiveAuthMode);
  }

  // Station 6: Upstream round-trip & SessionArena physical secure_zero
  MetroStation st6;
  st6.step = 6;
  st6.state = s6State;
  st6.title = QStringLiteral("上游往返与 SessionArena secure_zero");
  if (stoppedBeforeEgress) {
    st6.tag = QStringLiteral("0 Bytes 外发");
    st6.description =
        QStringLiteral("0 字节发往上游；本次阻断元数据已写入不可篡改审计链，网关开销 %1 µs。")
            .arg(t.gatewayOverheadUs);
  } else if (isUpstreamHttpErr) {
    st6.tag = QStringLiteral("HTTP %1").arg(t.effectiveHttpStatus());
    st6.description =
        QStringLiteral("上游 %1 返回 HTTP %2（网关开销 %3 µs / 总计 %4 ms）；会话结束后已执行 SessionArena core::secure_zero ✓。")
            .arg(t.upstreamId)
            .arg(t.effectiveHttpStatus())
            .arg(t.gatewayOverheadUs)
            .arg(t.totalMs);
  } else {
    st6.tag = QStringLiteral("gw %1µs · secure_zero ✓").arg(t.gatewayOverheadUs);
    st6.description =
        QStringLiteral("网关纯开销 %1 ms（TTFT %2 ms / 总计 %3 ms），Token：%4 in / %5 out；流式结束后已执行 SessionArena core::secure_zero ✓。")
            .arg(static_cast<double>(t.gatewayOverheadUs) / 1000.0, 0, 'f', 2)
            .arg(t.ttftMs)
            .arg(t.totalMs)
            .arg(t.promptTokens)
            .arg(t.completionTokens);
  }

  return {st1, st2, st3, st4, st5, st6};
}

std::vector<RemediationAction> buildRemediationActions(
    const TrafficTraceItem& t,
    bool enterpriseMode,
    bool connected,
    bool auditOnly,
    bool auditOnlyLocked,
    bool targetUpstreamLocked) {
  std::vector<RemediationAction> actions;
  const QString offlineMsg =
      QStringLiteral("ControlPlane 已断连，离线快照不可执行止血操作");
  const QString auditLockMsg =
      QStringLiteral("Enterprise · Managed 已锁定 audit_only=false，禁止越权开启");

  const QString normAgent =
      (t.agent == QLatin1String("openai_generic") || t.agent.isEmpty())
          ? QStringLiteral("default")
          : t.agent;

  if (t.rejectCode == QLatin1String("confidential_blocked_cross_tier") ||
      t.rejectCode == QLatin1String("confidential_blocked_on_web_sidecar") ||
      t.blockedCrossTier) {
    RemediationAction auditBtn;
    auditBtn.id = auditOnly ? QStringLiteral("disable_audit_only")
                            : QStringLiteral("enable_audit_only_15m");
    auditBtn.label = auditOnly
                         ? QStringLiteral("恢复强阻断")
                         : ((enterpriseMode || auditOnlyLocked)
                                ? QStringLiteral("🔒 Audit-Only 15m")
                                : QStringLiteral("Audit-Only 15m"));
    auditBtn.style = QStringLiteral("amber");
    auditBtn.locked = enterpriseMode || auditOnlyLocked;
    auditBtn.enabled = connected && !auditBtn.locked;
    if (!connected) {
      auditBtn.disabledReason = offlineMsg;
    } else if (auditBtn.locked) {
      auditBtn.disabledReason = auditLockMsg;
    }
    actions.push_back(std::move(auditBtn));

    RemediationAction routeBtn;
    routeBtn.id = QStringLiteral("jump_agent_route");
    routeBtn.label = QStringLiteral("调整路由至 Tier 1");
    routeBtn.style = QStringLiteral("primary");
    routeBtn.enabled = connected;
    routeBtn.targetAgentId = normAgent;
    if (!connected) {
      routeBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(routeBtn));
    return actions;
  }

  if (t.rejectCode == QLatin1String("gateway_killed")) {
    RemediationAction resumeBtn;
    resumeBtn.id = QStringLiteral("resume_gateway");
    resumeBtn.label = QStringLiteral("恢复网关流量");
    resumeBtn.style = QStringLiteral("primary");
    resumeBtn.enabled = connected;
    if (!connected) {
      resumeBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(resumeBtn));
    return actions;
  }

  if (t.rejectCode == QLatin1String("dns_rebinding_blocked")) {
    RemediationAction checkBtn;
    checkBtn.id = QStringLiteral("jump_agent_route");
    checkBtn.label = QStringLiteral("检查 Agent 回环端点");
    checkBtn.style = QStringLiteral("primary");
    checkBtn.enabled = connected;
    checkBtn.targetAgentId = normAgent;
    if (!connected) {
      checkBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(checkBtn));
    return actions;
  }

  if (t.statusKind() == QLatin1String("failover")) {
    const QString primaryId =
        t.failoverFromUpstream.isEmpty() ? t.upstreamId : t.failoverFromUpstream;
    RemediationAction weightBtn;
    weightBtn.id = QStringLiteral("jump_pool_weight");
    weightBtn.label =
        targetUpstreamLocked
            ? QStringLiteral("🔒 查看主池 %1").arg(primaryId)
            : QStringLiteral("跳转主池调权 (%1)").arg(primaryId);
    weightBtn.style = QStringLiteral("amber");
    weightBtn.locked = targetUpstreamLocked;
    weightBtn.enabled = connected;
    weightBtn.targetUpstreamId = primaryId;
    if (!connected) {
      weightBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(weightBtn));

    RemediationAction probeBtn;
    probeBtn.id = QStringLiteral("probe_upstream");
    probeBtn.label = QStringLiteral("⚡ 轻量测速 %1").arg(t.upstreamId);
    probeBtn.style = QStringLiteral("default");
    probeBtn.enabled = connected && !t.upstreamId.isEmpty() && t.upstreamId != QLatin1String("-");
    probeBtn.targetUpstreamId = t.upstreamId;
    if (!connected) {
      probeBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(probeBtn));
    return actions;
  }

  if (t.statusKind() == QLatin1String("audit")) {
    RemediationAction restoreBtn;
    restoreBtn.id = QStringLiteral("disable_audit_only");
    restoreBtn.label = (enterpriseMode || auditOnlyLocked)
                           ? QStringLiteral("🔒 Audit-Only 受控")
                           : QStringLiteral("立即恢复强阻断");
    restoreBtn.style = QStringLiteral("amber");
    restoreBtn.locked = enterpriseMode || auditOnlyLocked;
    restoreBtn.enabled = connected && !restoreBtn.locked;
    if (!connected) {
      restoreBtn.disabledReason = offlineMsg;
    } else if (restoreBtn.locked) {
      restoreBtn.disabledReason = auditLockMsg;
    }
    actions.push_back(std::move(restoreBtn));

    RemediationAction routeBtn;
    routeBtn.id = QStringLiteral("jump_agent_route");
    routeBtn.label = QStringLiteral("升级路由至 Tier 1");
    routeBtn.style = QStringLiteral("primary");
    routeBtn.enabled = connected;
    routeBtn.targetAgentId = normAgent;
    if (!connected) {
      routeBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(routeBtn));
    return actions;
  }

  // Default (200 OK or upstream HTTP error): probe upstream + inspect pool
  if (!t.upstreamId.isEmpty() && t.upstreamId != QLatin1String("-")) {
    RemediationAction probeBtn;
    probeBtn.id = QStringLiteral("probe_upstream");
    probeBtn.label = QStringLiteral("⚡ 轻量测速 %1").arg(t.upstreamId);
    probeBtn.style =
        (t.effectiveHttpStatus() >= 400) ? QStringLiteral("amber") : QStringLiteral("default");
    probeBtn.enabled = connected;
    probeBtn.targetUpstreamId = t.upstreamId;
    if (!connected) {
      probeBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(probeBtn));

    RemediationAction poolBtn;
    poolBtn.id = QStringLiteral("jump_pool_weight");
    poolBtn.label = QStringLiteral("查看上游配置");
    poolBtn.style = QStringLiteral("primary");
    poolBtn.enabled = connected;
    poolBtn.targetUpstreamId = t.upstreamId;
    if (!connected) {
      poolBtn.disabledReason = offlineMsg;
    }
    actions.push_back(std::move(poolBtn));
  }
  return actions;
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

std::vector<TrafficTraceItem> defaultDemoTrafficTraces() {
  // Deterministic UTC-anchored demo timestamps covering all 6 decision metro paths
  // plus 1 synthetic self-test record (strictly zero plaintext code/secrets).
  const qint64 baseMs = 1798806108312LL;
  return {
      TrafficTraceItem{
          .seq = 9842,
          .timestampUnixMs = baseMs,
          .policyRev = 14,
          .allowed = false,
          .rejectHttpStatus = 400,
          .rejectCode = QStringLiteral("confidential_blocked_cross_tier"),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("claude"),
          .member = QStringLiteral("alex.chen"),
          .sessionId = QStringLiteral("sess_claude_01"),
          .ingressProto = QStringLiteral("anthropic_messages"),
          .egressProto = QStringLiteral("anthropic_messages"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/messages?beta=true"),
          .forwardedTarget = QStringLiteral("/agent/claude/v1/messages?beta=true"),
          .upstreamId = QStringLiteral("personal_claude_max"),
          .trustTier = QStringLiteral("personal_paid"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = true,
          .httpStatus = 400,
          .modelIn = QStringLiteral("claude-3-7-sonnet"),
          .modelOut = QStringLiteral("claude-3-7-sonnet"),
          .effortIn = QStringLiteral("high"),
          .effortOut = QStringLiteral("high"),
          .strippedHeaders = {QStringLiteral("x-api-key"), QStringLiteral("anthropic-beta")},
          .confidentialRuleKind = QStringLiteral("env_prod"),
          .secretsVaulted = 0,
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 132,
          .ttftMs = 0,
          .totalMs = 0,
          .promptTokens = 0,
          .completionTokens = 0,
      },
      TrafficTraceItem{
          .seq = 9841,
          .timestampUnixMs = baseMs - 29268,
          .policyRev = 14,
          .allowed = true,
          .rejectHttpStatus = 0,
          .rejectCode = QString(),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("claude"),
          .member = QStringLiteral("alex.chen"),
          .sessionId = QStringLiteral("sess_claude_01"),
          .ingressProto = QStringLiteral("anthropic_messages"),
          .egressProto = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/messages"),
          .forwardedTarget = QStringLiteral("/agent/claude/v1/messages"),
          .upstreamId = QStringLiteral("openai_zdr_backup"),
          .trustTier = QStringLiteral("enterprise_zdr"),
          .failedOver = true,
          .sameTierFailover = true,
          .failoverFromUpstream = QStringLiteral("anthropic_zdr_prod"),
          .blockedCrossTier = false,
          .httpStatus = 200,
          .modelIn = QStringLiteral("claude-3-7-sonnet"),
          .modelOut = QStringLiteral("o3-mini-zdr"),
          .effortIn = QStringLiteral("xhigh"),
          .effortOut = QStringLiteral("high"),
          .strippedHeaders = {QStringLiteral("x-api-key"),
                              QStringLiteral("anthropic-version"),
                              QStringLiteral("anthropic-beta")},
          .confidentialRuleKind = QStringLiteral("none"),
          .secretsVaulted = 2,
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 168,
          .ttftMs = 920,
          .totalMs = 3140,
          .promptTokens = 18420,
          .completionTokens = 1290,
          .reasoningTokens = 410,
          .totalTokens = 19710,
      },
      TrafficTraceItem{
          .seq = 9840,
          .timestampUnixMs = baseMs - 56507,
          .policyRev = 14,
          .allowed = true,
          .rejectHttpStatus = 0,
          .rejectCode = QString(),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("zcode"),
          .member = QStringLiteral("lin.wang"),
          .sessionId = QStringLiteral("sess_zcode_02"),
          .ingressProto = QStringLiteral("openai_chat"),
          .egressProto = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("xml_shim"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/chat/completions"),
          .forwardedTarget = QStringLiteral("/agent/zcode/v1/chat/completions"),
          .upstreamId = QStringLiteral("local_gemini_web"),
          .trustTier = QStringLiteral("web_session_sidecar"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = false,
          .httpStatus = 200,
          .modelIn = QStringLiteral("gpt-4o"),
          .modelOut = QStringLiteral("gemini-3.1-pro@think=high"),
          .effortIn = QStringLiteral("xhigh"),
          .effortOut = QStringLiteral("high"),
          .strippedHeaders = {QStringLiteral("Authorization")},
          .confidentialRuleKind = QStringLiteral("none"),
          .secretsVaulted = 1,
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 145,
          .ttftMs = 1180,
          .totalMs = 2890,
          .promptTokens = 11200,
          .completionTokens = 860,
          .totalTokens = 12060,
          .shimmedToolCalls = 2,
      },
      TrafficTraceItem{
          .seq = 9839,
          .timestampUnixMs = baseMs - 135122,
          .policyRev = 14,
          .allowed = true,
          .rejectHttpStatus = 0,
          .rejectCode = QString(),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("codex"),
          .member = QStringLiteral("mei.zhao"),
          .sessionId = QStringLiteral("sess_codex_03"),
          .ingressProto = QStringLiteral("openai_responses"),
          .egressProto = QStringLiteral("openai_chat"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("none"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/responses"),
          .forwardedTarget = QStringLiteral("/agent/codex/v1/responses"),
          .upstreamId = QStringLiteral("corp_vllm_internal"),
          .trustTier = QStringLiteral("local_private"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = false,
          .httpStatus = 200,
          .modelIn = QStringLiteral("codex-mini"),
          .modelOut = QStringLiteral("qwen2.5-coder-32b-intranet"),
          .effortIn = QStringLiteral("medium"),
          .effortOut = QStringLiteral("medium"),
          .strippedHeaders = {QStringLiteral("Authorization")},
          .confidentialRuleKind = QStringLiteral("confidential_comment"),
          .secretsVaulted = 0,
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 96,
          .ttftMs = 240,
          .totalMs = 1120,
          .promptTokens = 9600,
          .completionTokens = 640,
          .totalTokens = 10240,
      },
      TrafficTraceItem{
          .seq = 9838,
          .timestampUnixMs = baseMs - 217700,
          .policyRev = 14,
          .allowed = false,
          .rejectHttpStatus = 403,
          .rejectCode = QStringLiteral("dns_rebinding_blocked"),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("gemini"),
          .member = QStringLiteral("jun.li"),
          .sessionId = QStringLiteral("sess_gemini_04"),
          .ingressProto = QStringLiteral("gemini_generate"),
          .egressProto = QStringLiteral("gemini_generate"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1beta/models/gemini-3.1-pro:streamGenerateContent"),
          .forwardedTarget = QStringLiteral("/agent/gemini/v1beta/models/gemini-3.1-pro:streamGenerateContent?alt=sse"),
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
          .secretsVaulted = 0,
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 41,
          .ttftMs = 0,
          .totalMs = 0,
      },
      TrafficTraceItem{
          .seq = 9837,
          .timestampUnixMs = baseMs - 345894,
          .policyRev = 13,
          .allowed = true,
          .rejectHttpStatus = 0,
          .rejectCode = QString(),
          .auditLoggedConfidential = true,
          .agent = QStringLiteral("claude"),
          .member = QStringLiteral("alex.chen"),
          .sessionId = QStringLiteral("sess_claude_01"),
          .ingressProto = QStringLiteral("anthropic_messages"),
          .egressProto = QStringLiteral("anthropic_messages"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/messages"),
          .forwardedTarget = QStringLiteral("/agent/claude/v1/messages"),
          .upstreamId = QStringLiteral("personal_claude_max"),
          .trustTier = QStringLiteral("personal_paid"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = false,
          .httpStatus = 200,
          .modelIn = QStringLiteral("claude-3-7-sonnet"),
          .modelOut = QStringLiteral("claude-3-7-sonnet"),
          .effortIn = QStringLiteral("medium"),
          .effortOut = QStringLiteral("medium"),
          .strippedHeaders = {QStringLiteral("x-api-key")},
          .confidentialRuleKind = QStringLiteral("protected_path"),
          .secretsVaulted = 1,
          .syntheticSelfTest = false,
          .gatewayOverheadUs = 138,
          .ttftMs = 1350,
          .totalMs = 4120,
          .promptTokens = 24100,
          .completionTokens = 1580,
          .totalTokens = 25680,
      },
      TrafficTraceItem{
          .seq = 9836,
          .timestampUnixMs = baseMs - 410200,
          .policyRev = 14,
          .allowed = false,
          .rejectHttpStatus = 400,
          .rejectCode = QStringLiteral("confidential_blocked_cross_tier"),
          .auditLoggedConfidential = false,
          .agent = QStringLiteral("claude"),
          .member = QStringLiteral("self-test"),
          .sessionId = QStringLiteral("sess_self_test"),
          .ingressProto = QStringLiteral("anthropic_messages"),
          .egressProto = QStringLiteral("anthropic_messages"),
          .toolMode = QStringLiteral("native"),
          .effectiveAuthMode = QStringLiteral("replace"),
          .stripClientCredentials = true,
          .strippedSubpath = QStringLiteral("/v1/messages"),
          .forwardedTarget = QStringLiteral("/agent/claude/v1/messages"),
          .upstreamId = QStringLiteral("personal_claude_max"),
          .trustTier = QStringLiteral("personal_paid"),
          .failedOver = false,
          .sameTierFailover = false,
          .failoverFromUpstream = QString(),
          .blockedCrossTier = true,
          .httpStatus = 400,
          .modelIn = QStringLiteral("claude-3-7-sonnet"),
          .modelOut = QStringLiteral("claude-3-7-sonnet"),
          .effortIn = QStringLiteral("high"),
          .effortOut = QStringLiteral("high"),
          .strippedHeaders = {QStringLiteral("x-api-key")},
          .confidentialRuleKind = QStringLiteral("confidential_comment"),
          .secretsVaulted = 0,
          .syntheticSelfTest = true,
          .gatewayOverheadUs = 118,
          .ttftMs = 0,
          .totalMs = 0,
      },
  };
}

}  // namespace lexweir::studio
