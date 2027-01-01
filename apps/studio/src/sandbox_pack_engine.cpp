#include "sandbox_pack_engine.hpp"

#include "policy/agent_router.hpp"
#include "policy/policy_loader.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QTcpSocket>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace lexweir::studio {
namespace {

using lexweir::policy::AgentId;
using lexweir::policy::ConfidentialRuleKind;
using lexweir::policy::IncomingHeaderView;
using lexweir::policy::RouteDecision;
using lexweir::policy::RouteTrustConstraints;
using lexweir::policy::UpstreamAuthMode;
using lexweir::policy::UpstreamEndpointPolicy;
using lexweir::policy::UpstreamToolMode;
using lexweir::policy::UpstreamTrustTier;
using lexweir::policy::WireProto;

void scrubByteArrayLocal(QByteArray& buf) noexcept {
  if (!buf.isEmpty()) {
    volatile char* p = buf.data();
    for (qsizetype i = 0; i < buf.size(); ++i) {
      p[i] = 0;
    }
    buf.clear();
  }
}

[[nodiscard]] UpstreamTrustTier parseTrustTierEnum(const QString& tier) noexcept {
  if (tier == QLatin1String("local_private")) {
    return UpstreamTrustTier::kLocalPrivate;
  }
  if (tier == QLatin1String("enterprise_zdr")) {
    return UpstreamTrustTier::kEnterpriseZdr;
  }
  if (tier == QLatin1String("web_session_sidecar")) {
    return UpstreamTrustTier::kWebSessionSidecar;
  }
  return UpstreamTrustTier::kPersonalPaid;
}

[[nodiscard]] WireProto parseWireProtoEnum(const QString& proto) noexcept {
  if (proto == QLatin1String("anthropic_messages")) {
    return WireProto::kAnthropicMessages;
  }
  if (proto == QLatin1String("openai_responses")) {
    return WireProto::kOpenAiResponses;
  }
  if (proto == QLatin1String("gemini_generate")) {
    return WireProto::kGeminiGenerate;
  }
  return WireProto::kOpenAiChat;
}

[[nodiscard]] UpstreamToolMode parseToolModeEnum(const QString& mode) noexcept {
  return (mode == QLatin1String("xml_shim")) ? UpstreamToolMode::kXmlShim
                                             : UpstreamToolMode::kNative;
}

[[nodiscard]] UpstreamAuthMode parseAuthModeEnum(const QString& mode) noexcept {
  if (mode == QLatin1String("replace")) {
    return UpstreamAuthMode::kReplace;
  }
  if (mode == QLatin1String("none")) {
    return UpstreamAuthMode::kNone;
  }
  return UpstreamAuthMode::kPassthrough;
}

[[nodiscard]] QString wireProtoToQString(WireProto p) {
  const auto sv = lexweir::policy::wire_proto_label(p);
  return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
}

[[nodiscard]] QString toolModeToQString(UpstreamToolMode m) {
  const auto sv = lexweir::policy::tool_mode_label(m);
  return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
}

[[nodiscard]] QString authModeToQString(UpstreamAuthMode m) {
  const auto sv = lexweir::policy::auth_mode_label(m);
  return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
}

[[nodiscard]] QString trustTierToQString(UpstreamTrustTier t) {
  const auto sv = lexweir::policy::trust_tier_label(t);
  return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
}

[[nodiscard]] QString agentIdToStudioId(AgentId id) {
  if (id == AgentId::kOpenAiGeneric) {
    return QStringLiteral("default");
  }
  const auto sv = lexweir::policy::agent_id_label(id);
  return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
}

[[nodiscard]] QString sanitizeHeaderNameOnly(const QString& rawHeader) {
  const QString trimmed = rawHeader.trimmed();
  const qsizetype colon = trimmed.indexOf(QLatin1Char(':'));
  const QString name = (colon >= 0) ? trimmed.left(colon).trimmed() : trimmed;
  QString clean;
  clean.reserve(name.size());
  for (const QChar ch : name) {
    if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_')) {
      clean.append(ch);
    }
  }
  return clean;
}

[[nodiscard]] QString confidentialRuleDisplayLabel(const QString& kind) {
  if (kind == QLatin1String("confidential_comment")) {
    return QStringLiteral("@confidential 源码注释围栏");
  }
  if (kind == QLatin1String("pem_private_key")) {
    return QStringLiteral("PEM 私钥硬围栏");
  }
  if (kind == QLatin1String("env_prod")) {
    return QStringLiteral(".env.prod 生产配置硬围栏");
  }
  if (kind == QLatin1String("protected_path")) {
    return QStringLiteral("受保护源码路径围栏");
  }
  return QStringLiteral("无");
}

[[nodiscard]] double computeShannonEntropy(const QByteArray& bytes) noexcept {
  if (bytes.isEmpty()) {
    return 0.0;
  }
  std::array<int, 256> counts{};
  for (char c : bytes) {
    ++counts[static_cast<unsigned char>(c)];
  }
  const double total = static_cast<double>(bytes.size());
  double entropy = 0.0;
  for (int cnt : counts) {
    if (cnt > 0) {
      const double p = static_cast<double>(cnt) / total;
      entropy -= p * std::log2(p);
    }
  }
  return entropy;
}

[[nodiscard]] bool isSecretTokenChar(QChar ch) noexcept {
  return ch.isLetterOrNumber() || ch == QLatin1Char('_') ||
         ch == QLatin1Char('-') || ch == QLatin1Char('.');
}

[[nodiscard]] QString maskSecretForPreview(const QString& raw) {
  if (raw.size() <= 8) {
    return QStringLiteral("••••");
  }
  return raw.left(4) + QStringLiteral("••••") + raw.right(4);
}

[[nodiscard]] bool isForbiddenSecretKeyName(const QString& key) {
  const QString k = key.trimmed().toLower();
  static const QSet<QString> kForbiddenKeys = {
      QStringLiteral("api_key"),
      QStringLiteral("apikey"),
      QStringLiteral("cookie"),
      QStringLiteral("cookies"),
      QStringLiteral("upstream_bearer_token"),
      QStringLiteral("bearer_token"),
      QStringLiteral("access_token"),
      QStringLiteral("refresh_token"),
      QStringLiteral("session_token"),
      QStringLiteral("secret"),
      QStringLiteral("secret_key"),
      QStringLiteral("client_secret"),
      QStringLiteral("password"),
      QStringLiteral("private_key"),
      QStringLiteral("authorization"),
      QStringLiteral("x-api-key"),
      QStringLiteral("x-goog-api-key"),
      QStringLiteral("cred_mask"),
      QStringLiteral("credmask"),
  };
  return kForbiddenKeys.contains(k);
}

[[nodiscard]] bool stringContainsRawSecretSignature(const QString& text,
                                                    QString* matchedKindOut = nullptr) {
  struct Sig {
    QLatin1String needle;
    const char* label;
  };
  static constexpr std::array<Sig, 12> kSigs = {{
      {QLatin1String("-----BEGIN PRIVATE KEY-----"), "PEM private key"},
      {QLatin1String("-----BEGIN RSA PRIVATE KEY-----"), "RSA private key"},
      {QLatin1String("-----BEGIN EC PRIVATE KEY-----"), "EC private key"},
      {QLatin1String("-----BEGIN OPENSSH PRIVATE KEY-----"), "OpenSSH private key"},
      {QLatin1String("sk-ant-"), "Anthropic API key"},
      {QLatin1String("sk-proj-"), "OpenAI project key"},
      {QLatin1String("sk-live-"), "API secret key"},
      {QLatin1String("ghp_"), "GitHub personal token"},
      {QLatin1String("whsec_"), "Webhook secret"},
      {QLatin1String("AIza"), "Google API key"},
      {QLatin1String("__Secure-1PSID="), "Web session cookie"},
      {QLatin1String("__Secure-1PSIDTS="), "Web session cookie"},
  }};
  for (const auto& s : kSigs) {
    if (text.contains(s.needle)) {
      if (matchedKindOut != nullptr) {
        *matchedKindOut = QString::fromLatin1(s.label);
      }
      return true;
    }
  }
  // Check AWS Access Key ID shape: AKIA followed by 16 uppercase alphanumerics.
  qsizetype pos = text.indexOf(QLatin1String("AKIA"));
  while (pos >= 0 && pos + 20 <= text.size()) {
    bool allUpperAlphaNum = true;
    for (qsizetype i = 4; i < 20; ++i) {
      const QChar c = text.at(pos + i);
      if (!((c >= QLatin1Char('A') && c <= QLatin1Char('Z')) ||
            (c >= QLatin1Char('0') && c <= QLatin1Char('9')))) {
        allUpperAlphaNum = false;
        break;
      }
    }
    if (allUpperAlphaNum) {
      if (matchedKindOut != nullptr) {
        *matchedKindOut = QStringLiteral("AWS Access Key ID");
      }
      return true;
    }
    pos = text.indexOf(QLatin1String("AKIA"), pos + 4);
  }
  return false;
}

[[nodiscard]] bool isJsonValueNonEmptySecret(const QJsonValue& val) {
  if (val.isNull() || val.isUndefined()) {
    return false;
  }
  if (val.isString()) {
    return !val.toString().trimmed().isEmpty();
  }
  if (val.isArray()) {
    return !val.toArray().isEmpty();
  }
  if (val.isObject()) {
    return !val.toObject().isEmpty();
  }
  if (val.isBool()) {
    return val.toBool();
  }
  return val.toDouble() != 0.0;
}

[[nodiscard]] bool scanJsonForForbiddenSecrets(const QJsonValue& val,
                                               const QString& path,
                                               QString& violationPathOut,
                                               QString& violationReasonOut) {
  if (val.isObject()) {
    const QJsonObject obj = val.toObject();
    for (auto it = obj.begin(); it != obj.end(); ++it) {
      const QString childPath =
          path.isEmpty() ? it.key() : (path + QLatin1Char('.') + it.key());
      if (isForbiddenSecretKeyName(it.key()) &&
          isJsonValueNonEmptySecret(it.value())) {
        violationPathOut = childPath;
        violationReasonOut = QStringLiteral("非空明文凭证字段 `%1`").arg(childPath);
        return true;
      }
      if (scanJsonForForbiddenSecrets(
              it.value(), childPath, violationPathOut, violationReasonOut)) {
        return true;
      }
    }
    return false;
  }
  if (val.isArray()) {
    const QJsonArray arr = val.toArray();
    for (qsizetype i = 0; i < arr.size(); ++i) {
      const QString childPath =
          QStringLiteral("%1[%2]").arg(path).arg(i);
      if (scanJsonForForbiddenSecrets(
              arr.at(i), childPath, violationPathOut, violationReasonOut)) {
        return true;
      }
    }
    return false;
  }
  if (val.isString()) {
    QString kind;
    if (stringContainsRawSecretSignature(val.toString(), &kind)) {
      violationPathOut = path;
      violationReasonOut =
          QStringLiteral("字段 `%1` 包含疑似明文凭证特征 (%2)").arg(path, kind);
      return true;
    }
  }
  return false;
}

[[nodiscard]] bool scanYamlForForbiddenSecrets(const QString& yamlText,
                                               QString& violationReasonOut) {
  const QStringList lines = yamlText.split(QLatin1Char('\n'));
  for (qsizetype i = 0; i < lines.size(); ++i) {
    const QString line = lines.at(i).trimmed();
    if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
      continue;
    }
    const qsizetype colon = line.indexOf(QLatin1Char(':'));
    if (colon > 0) {
      QString key = line.left(colon).trimmed();
      if (key.startsWith(QLatin1String("- "))) {
        key = key.mid(2).trimmed();
      }
      QString rhs = line.mid(colon + 1).trimmed();
      if (rhs.size() >= 2 &&
          ((rhs.front() == QLatin1Char('"') && rhs.back() == QLatin1Char('"')) ||
           (rhs.front() == QLatin1Char('\'') && rhs.back() == QLatin1Char('\'')))) {
        rhs = rhs.mid(1, rhs.size() - 2).trimmed();
      }
      if (isForbiddenSecretKeyName(key) && !rhs.isEmpty() &&
          rhs != QLatin1String("null") && rhs != QLatin1String("~")) {
        violationReasonOut =
            QStringLiteral("policy_yaml 第 %1 行包含非空明文凭证键 `%2`")
                .arg(i + 1)
                .arg(key);
        return true;
      }
    }
    QString sigKind;
    if (stringContainsRawSecretSignature(line, &sigKind)) {
      violationReasonOut =
          QStringLiteral("policy_yaml 第 %1 行命中明文密钥特征 (%2)")
              .arg(i + 1)
              .arg(sigKind);
      return true;
    }
  }
  return false;
}

[[nodiscard]] QString computeCanonicalPackSha256(const QJsonObject& packObj) {
  QJsonObject canonical = packObj;
  canonical.remove(QStringLiteral("sha256"));
  const QByteArray bytes =
      QJsonDocument(canonical).toJson(QJsonDocument::Compact);
  return QString::fromLatin1(
      QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

[[nodiscard]] bool isValidSha256Hex(const QString& hex) noexcept {
  if (hex.size() != 64) {
    return false;
  }
  for (const QChar c : hex) {
    const bool isHex = (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                       (c >= QLatin1Char('a') && c <= QLatin1Char('f')) ||
                       (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
    if (!isHex) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] AgentRouteItem makeStudioAgentFromPolicyRoute(
    const lexweir::policy::AgentRouteBinding& r) {
  const QString id = agentIdToStudioId(r.agent);
  AgentRouteItem item;
  item.id = id;
  if (id == QLatin1String("zcode")) {
    item.name = QStringLiteral("ZCode");
    item.icon = QStringLiteral("ZC");
  } else if (id == QLatin1String("claude")) {
    item.name = QStringLiteral("Claude Code");
    item.icon = QStringLiteral("CC");
  } else if (id == QLatin1String("codex")) {
    item.name = QStringLiteral("Codex CLI");
    item.icon = QStringLiteral("CX");
  } else if (id == QLatin1String("gemini")) {
    item.name = QStringLiteral("Gemini CLI");
    item.icon = QStringLiteral("GM");
  } else if (id == QLatin1String("default")) {
    item.name = QStringLiteral("Default / 其他兼容客户端");
    item.icon = QStringLiteral("DF");
  } else {
    item.name = id;
    item.icon = id.left(2).toUpper();
  }
  item.defaultUpstream = QString::fromStdString(r.default_upstream_id);
  static constexpr std::array<UpstreamTrustTier, 4> kAllTiers = {
      UpstreamTrustTier::kLocalPrivate,
      UpstreamTrustTier::kEnterpriseZdr,
      UpstreamTrustTier::kPersonalPaid,
      UpstreamTrustTier::kWebSessionSidecar,
  };
  for (auto t : kAllTiers) {
    if (lexweir::policy::trust_tier_in_mask(t, r.allowed_tiers_mask)) {
      item.allowedTiers.append(trustTierToQString(t));
    }
  }
  item.confidentialMinTier = trustTierToQString(r.confidential_min_tier);
  item.overrideModel = QString::fromStdString(r.override_model);
  item.reasoningOverrideModel =
      QString::fromStdString(r.reasoning_override_model);
  item.reasoningModelSuffix = QString::fromStdString(r.reasoning_model_suffix);
  item.reasoningEffortMax = QString::fromStdString(r.reasoning_effort_max);
  item.attachMode = QStringLiteral("wrap");
  item.configPath = defaultAgentConfigPath(id);
  return item;
}

[[nodiscard]] UpstreamEndpointPolicy toPolicyUpstream(const UpstreamItem& u) {
  UpstreamEndpointPolicy p;
  p.id = u.id.toStdString();
  p.host = u.host.toStdString();
  p.port = static_cast<std::uint16_t>(std::clamp(u.port, 1, 65535));
  p.tls = u.tls;
  p.base_path_prefix = u.basePathPrefix.toStdString();
  p.managed_plugin = u.plugin.toStdString();
  p.protocol = parseWireProtoEnum(u.protocol);
  p.tool_mode = parseToolModeEnum(u.toolMode);
  p.trust_tier = parseTrustTierEnum(u.tier);
  p.auth_mode = parseAuthModeEnum(u.authMode);
  p.weight = static_cast<std::uint32_t>(std::max(1, u.weight));
  p.cooldown_sec = static_cast<std::uint32_t>(std::clamp(u.cooldownSec, 0, 86400));
  return p;
}

[[nodiscard]] QString buildAgentProbePath(const QString& agentId) {
  if (agentId == QLatin1String("claude")) {
    return QStringLiteral("/agent/claude/v1/messages");
  }
  if (agentId == QLatin1String("codex")) {
    return QStringLiteral("/agent/codex/v1/responses");
  }
  if (agentId == QLatin1String("gemini")) {
    return QStringLiteral("/agent/gemini/v1beta/models/gemini-3.1-pro:generateContent");
  }
  if (agentId == QLatin1String("zcode")) {
    return QStringLiteral("/agent/zcode/v1/chat/completions");
  }
  return QStringLiteral("/v1/chat/completions");
}

}  // namespace

void scrubQString(QString& text) noexcept {
  if (!text.isEmpty()) {
    // Detach before wiping so we never mutate a shared read-only literal.
    QChar* data = text.data();
    volatile char16_t* p = reinterpret_cast<volatile char16_t*>(data);
    for (qsizetype i = 0; i < text.size(); ++i) {
      p[i] = 0;
    }
    text.clear();
  }
}

// =============================================================================
// 1. Production X-Ray v1 (Zero-Plaintext Projection)
// =============================================================================

QVariantMap buildProductionXRayViewModel(const RedactedTrafficItem& trace) {
  QVariantMap vm;
  const bool blocked = !trace.allowed;
  const QString tierCode = trustTierCode(trace.trustTier);
  const QString tierName = trustTierDisplayName(trace.trustTier);
  const int effectiveStatus =
      (blocked && trace.rejectHttpStatus > 0) ? trace.rejectHttpStatus
                                              : trace.httpStatus;

  // Defense-in-depth: retain stripped header NAMES only (never values).
  QStringList cleanStripped;
  for (const QString& h : trace.strippedHeaders) {
    const QString name = sanitizeHeaderNameOnly(h);
    if (!name.isEmpty() && !cleanStripped.contains(name, Qt::CaseInsensitive)) {
      cleanStripped.append(name);
    }
  }

  QStringList ingressHdrLines;
  if (cleanStripped.isEmpty()) {
    ingressHdrLines << QStringLiteral("(无敏感下游 Header 被剥离)");
  } else {
    for (const QString& h : cleanStripped) {
      ingressHdrLines << QStringLiteral("%1: <client-secret-masked>  // stripped")
                             .arg(h);
    }
  }

  const QString confLabel =
      confidentialRuleDisplayLabel(trace.confidentialRuleKind);
  QStringList msgSkeletonLines;
  msgSkeletonLines << QStringLiteral(
                          "    \"// <redacted %1 prompt tokens · system %2B / tools %3B / history %4B / turn %5B>\"")
                          .arg(trace.promptTokens)
                          .arg(trace.systemBytes)
                          .arg(trace.toolsBytes)
                          .arg(trace.historyBytes)
                          .arg(trace.currentTurnBytes);
  if (trace.confidentialRuleKind != QLatin1String("none") &&
      !trace.confidentialRuleKind.isEmpty()) {
    msgSkeletonLines << QStringLiteral("    \"[命中机密围栏: %1]\"")
                            .arg(confLabel);
  }
  if (trace.auditLoggedConfidential) {
    msgSkeletonLines << QStringLiteral(
        "    \"[⚠️ Audit-Only 试运行模式: 已记审计但未强阻断]\"");
  }
  if (trace.syntheticSelfTest) {
    msgSkeletonLines << QStringLiteral(
        "    \"[🧪 synthetic_self_test: true · 隔离自检流量]\"");
  }

  const QString ingressSkeletonJson =
      QStringLiteral(
          "{\n"
          "  \"agent\": \"%1\",\n"
          "  \"path\": \"%2\",\n"
          "  \"model\": \"%3\",\n"
          "  \"reasoning_effort\": \"%4\",\n"
          "  \"messages\": [\n"
          "%5\n"
          "  ]\n"
          "}")
          .arg(trace.agent.isEmpty() ? QStringLiteral("unknown") : trace.agent,
               trace.strippedSubpath.isEmpty() ? QStringLiteral("/")
                                               : trace.strippedSubpath,
               trace.modelIn.isEmpty() ? QStringLiteral("-") : trace.modelIn,
               trace.effortIn.isEmpty() ? QStringLiteral("none") : trace.effortIn,
               msgSkeletonLines.join(QStringLiteral(",\n")));

  QString egressHdrLines;
  QString egressSkeletonJson;
  if (!blocked) {
    if (trace.effectiveAuthMode == QLatin1String("replace")) {
      egressHdrLines = QStringLiteral(
                           "Authorization: Bearer <%1_VAULT_CRED_REPLACED>\n"
                           "Content-Type: application/json")
                           .arg(tierCode.toUpper().replace(QLatin1Char(' '), QLatin1Char('_')));
    } else if (trace.effectiveAuthMode == QLatin1String("none")) {
      egressHdrLines = QStringLiteral(
          "auth_mode: none (内网免鉴权)\n"
          "Content-Type: application/json");
    } else {
      egressHdrLines = QStringLiteral(
          "auth_mode: passthrough (同协议非 T3 透传 · 密钥不进 GUI)\n"
          "Content-Type: application/json");
    }

    QString failoverNote;
    if (trace.sameTierFailover && !trace.failoverFromUpstream.isEmpty()) {
      failoverNote =
          QStringLiteral(",\n    \"[429 同级接管: %1 -> %2]\"")
              .arg(trace.failoverFromUpstream, trace.upstreamId);
    }

    egressSkeletonJson =
        QStringLiteral(
            "{\n"
            "  \"upstream_id\": \"%1\",\n"
            "  \"trust_tier\": \"%2\",\n"
            "  \"tool_mode\": \"%3\",\n"
            "  \"model\": \"%4\",\n"
            "  \"reasoning_effort\": \"%5\",\n"
            "  \"messages\": [\n"
            "    \"// <redacted skeleton · 零明文出站骨架>\"%6\n"
            "  ]\n"
            "}")
            .arg(trace.upstreamId.isEmpty() ? QStringLiteral("-")
                                            : trace.upstreamId,
                 trace.trustTier,
                 trace.toolMode,
                 trace.modelOut.isEmpty() ? QStringLiteral("-") : trace.modelOut,
                 trace.effortOut.isEmpty() ? QStringLiteral("none")
                                           : trace.effortOut,
                 failoverNote);
  }

  vm.insert(QStringLiteral("hasData"), true);
  vm.insert(QStringLiteral("zeroPlaintextEnforced"), true);
  vm.insert(QStringLiteral("redlineBadgeText"),
            QStringLiteral("🔒 全局安全红线已锁死：真实生产流量零明文进 GUI"));
  vm.insert(QStringLiteral("seq"), static_cast<qulonglong>(trace.seq));
  vm.insert(QStringLiteral("policyRev"),
            static_cast<qulonglong>(trace.policyRev));
  vm.insert(QStringLiteral("agent"), trace.agent);
  vm.insert(QStringLiteral("strippedSubpath"), trace.strippedSubpath);
  vm.insert(QStringLiteral("ingressProto"), trace.ingressProto);
  vm.insert(QStringLiteral("egressProto"), trace.egressProto);
  vm.insert(QStringLiteral("upstreamId"), trace.upstreamId);
  vm.insert(QStringLiteral("trustTier"), trace.trustTier);
  vm.insert(QStringLiteral("trustTierCode"), tierCode);
  vm.insert(QStringLiteral("trustTierName"), tierName);
  vm.insert(QStringLiteral("effectiveAuthMode"), trace.effectiveAuthMode);
  vm.insert(QStringLiteral("toolMode"), trace.toolMode);
  vm.insert(QStringLiteral("allowed"), trace.allowed);
  vm.insert(QStringLiteral("blockedZeroEgress"), blocked);
  vm.insert(QStringLiteral("auditLoggedConfidential"),
            trace.auditLoggedConfidential);
  vm.insert(QStringLiteral("httpStatus"), effectiveStatus);
  vm.insert(QStringLiteral("rejectCode"), trace.rejectCode);
  vm.insert(QStringLiteral("confidentialRuleKind"), trace.confidentialRuleKind);
  vm.insert(QStringLiteral("confidentialRuleLabel"), confLabel);
  vm.insert(QStringLiteral("syntheticSelfTest"), trace.syntheticSelfTest);
  vm.insert(QStringLiteral("strippedHeaders"), cleanStripped);
  vm.insert(QStringLiteral("ingressHeaderLines"),
            ingressHdrLines.join(QLatin1Char('\n')));
  vm.insert(QStringLiteral("ingressSkeletonJson"), ingressSkeletonJson);
  vm.insert(QStringLiteral("egressHeaderLines"), egressHdrLines);
  vm.insert(QStringLiteral("egressSkeletonJson"), egressSkeletonJson);
  vm.insert(QStringLiteral("shieldHeadline"),
            blocked ? QStringLiteral("0 Bytes Sent to Upstream") : QString());
  vm.insert(QStringLiteral("shieldCode"),
            blocked ? QStringLiteral("HTTP %1 · %2")
                          .arg(effectiveStatus)
                          .arg(trace.rejectCode.isEmpty()
                                   ? QStringLiteral("fail_closed")
                                   : trace.rejectCode)
                    : QString());
  vm.insert(QStringLiteral("shieldDetail"),
            blocked ? QStringLiteral(
                          "已在 L1B 安全护栏物理截断，未建立上游外发载荷。")
                    : QString());
  vm.insert(QStringLiteral("gatewayOverheadUs"),
            static_cast<qulonglong>(trace.gatewayOverheadUs));
  vm.insert(QStringLiteral("promptTokens"),
            static_cast<qulonglong>(trace.promptTokens));
  vm.insert(QStringLiteral("completionTokens"),
            static_cast<qulonglong>(trace.completionTokens));
  vm.insert(QStringLiteral("modelIn"), trace.modelIn);
  vm.insert(QStringLiteral("modelOut"), trace.modelOut);
  vm.insert(QStringLiteral("effortIn"), trace.effortIn);
  vm.insert(QStringLiteral("effortOut"), trace.effortOut);
  vm.insert(QStringLiteral("sameTierFailover"), trace.sameTierFailover);
  vm.insert(QStringLiteral("failoverFromUpstream"), trace.failoverFromUpstream);
  return vm;
}

bool productionXRayContainsZeroPlaintext(const QVariantMap& xrayVm) {
  static const QSet<QString> kForbiddenVmKeys = {
      QStringLiteral("rawBody"),
      QStringLiteral("raw_body"),
      QStringLiteral("prompt"),
      QStringLiteral("plaintext"),
      QStringLiteral("sourceCode"),
      QStringLiteral("source_code"),
      QStringLiteral("apiKey"),
      QStringLiteral("api_key"),
      QStringLiteral("cookie"),
      QStringLiteral("rawHeaders"),
      QStringLiteral("raw_headers"),
      QStringLiteral("secret"),
  };
  for (auto it = xrayVm.begin(); it != xrayVm.end(); ++it) {
    if (kForbiddenVmKeys.contains(it.key())) {
      return false;
    }
    if (it.value().metaType().id() == QMetaType::QString) {
      if (stringContainsRawSecretSignature(it.value().toString())) {
        return false;
      }
    } else if (it.value().metaType().id() == QMetaType::QStringList) {
      for (const QString& s : it.value().toStringList()) {
        if (stringContainsRawSecretSignature(s)) {
          return false;
        }
      }
    }
  }
  return true;
}

// =============================================================================
// 2. Policy Drill Sandbox (In-Memory Synthetic Only)
// =============================================================================

QVariantMap SandboxPreset::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("key"), key);
  m.insert(QStringLiteral("label"), label);
  m.insert(QStringLiteral("description"), description);
  m.insert(QStringLiteral("defaultTier"), defaultTier);
  m.insert(QStringLiteral("headers"), headers);
  m.insert(QStringLiteral("body"), body);
  return m;
}

QVariantMap SandboxVaultMatch::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("slot"), slot);
  m.insert(QStringLiteral("kind"), kind);
  m.insert(QStringLiteral("masked"), masked);
  m.insert(QStringLiteral("entropy"), entropy);
  m.insert(QStringLiteral("byteLength"), byteLength);
  return m;
}

QVariantMap SandboxSimulationResult::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("targetTier"), targetTier);
  m.insert(QStringLiteral("targetTierCode"), targetTierCode);
  m.insert(QStringLiteral("targetTierName"), targetTierName);
  m.insert(QStringLiteral("isConfidential"), isConfidential);
  m.insert(QStringLiteral("confidentialRuleKind"), confidentialRuleKind);
  m.insert(QStringLiteral("confidentialRuleLabel"),
           confidentialRuleDisplayLabel(confidentialRuleKind));
  m.insert(QStringLiteral("blocked"), blocked);
  m.insert(QStringLiteral("auditLoggedConfidential"), auditLoggedConfidential);
  m.insert(QStringLiteral("rejectHttpStatus"), rejectHttpStatus);
  m.insert(QStringLiteral("rejectCode"), rejectCode);
  m.insert(QStringLiteral("verdictKind"), verdictKind);
  m.insert(QStringLiteral("verdictLabel"), verdictLabel);
  m.insert(QStringLiteral("strippedHeaders"), strippedHeaders);
  QVariantList matches;
  matches.reserve(static_cast<qsizetype>(vaultMatches.size()));
  for (const auto& vm : vaultMatches) {
    matches.append(vm.toVariantMap());
  }
  m.insert(QStringLiteral("vaultMatches"), matches);
  m.insert(QStringLiteral("vaultMatchCount"),
           static_cast<int>(vaultMatches.size()));
  m.insert(QStringLiteral("egressHeaderPreview"), egressHeaderPreview);
  m.insert(QStringLiteral("egressBodyPreview"), egressBodyPreview);
  m.insert(QStringLiteral("estimatedOverheadText"), estimatedOverheadText);
  return m;
}

std::vector<SandboxPreset> defaultSandboxPresets() {
  return {
      SandboxPreset{
          .key = QStringLiteral("env_key"),
          .label = QStringLiteral("假 Anthropic Key + .env.prod"),
          .description = QStringLiteral(
              "合成假 API Key 与 .env.prod 生产配置，演示低信任域阻断与 Header 剥离"),
          .defaultTier = QStringLiteral("personal_paid"),
          .headers = QStringLiteral(
              "Authorization: Bearer LEXWEIR_SYNTHETIC_CANARY_DO_NOT_USE\n"
              "x-api-key: LEXWEIR_SYNTHETIC_CLIENT_KEY\n"
              "anthropic-beta: interleaved-thinking-2025-05-14\n"
              "Content-Type: application/json"),
          .body = QStringLiteral(
              "// 请帮我重构支付回调配置（合成假样本）\n"
              "// 读取 .env.prod 中的数据库连接\n"
              "const apiKey = \"sk-ant-api03-SYNTHETIC9xK2mP7qR4vW8zB1nC5\";\n"
              "const dbUrl = \"postgres://admin:SYNTHETIC_P4ssw0rd_99@db.internal:5432/pay\";"),
      },
      SandboxPreset{
          .key = QStringLiteral("pem_conf"),
          .label = QStringLiteral("假 RSA 私钥 + @confidential"),
          .description = QStringLiteral(
              "合成 @confidential 注释 + 假 PEM 私钥块，验证 Tier 3 Web Sidecar 严格 400 fail_closed"),
          .defaultTier = QStringLiteral("web_session_sidecar"),
          .headers = QStringLiteral(
              "Authorization: Bearer LEXWEIR_SYNTHETIC_TOKEN_001\n"
              "x-api-key: LEXWEIR_SYNTHETIC_CLIENT_002"),
          .body = QStringLiteral(
              "// @confidential 核心撮合引擎定价公式（合成假样本）\n"
              "// 文件: src/combat/formulas/match_engine.cpp\n"
              "-----BEGIN RSA PRIVATE KEY-----\n"
              "MIIEpAIBAAKCAQEA_LEXWEIR_SYNTHETIC_CANARY_DO_NOT_USE_99182\n"
              "-----END RSA PRIVATE KEY-----"),
      },
      SandboxPreset{
          .key = QStringLiteral("high_entropy"),
          .label = QStringLiteral("高熵密钥样本（脱敏放行演示）"),
          .description = QStringLiteral(
              "不含机密文件围栏，仅含合成高熵 Webhook/AWS 假密钥，演示高信任域放行与占位符预览"),
          .defaultTier = QStringLiteral("enterprise_zdr"),
          .headers = QStringLiteral(
              "x-api-key: LEXWEIR_SYNTHETIC_DOWNSTREAM_KEY\n"
              "x-goog-api-key: LEXWEIR_SYNTHETIC_GOOG_KEY\n"
              "Content-Type: application/json"),
          .body = QStringLiteral(
              "请帮我检查这段 webhook 签名校验代码是否有时序攻击漏洞（合成假样本）：\n"
              "const secret = \"whsec_SYNTHETIC_8f9a2c4e7b1d6a3f0e5c8b2a9d4f7e1c\";\n"
              "const awsKey = \"AKIAIOSFODNN7EXAMPLE\";\n"
              "verifyHmac(payload, secret);"),
      },
  };
}

SandboxSimulationResult evaluateSandboxSimulation(
    const QString& rawHeadersText,
    const QString& rawBodyText,
    const QString& targetTier,
    bool auditOnly) {
  SandboxSimulationResult res;
  const QString effectiveTier =
      (targetTier == QLatin1String("local_private") ||
       targetTier == QLatin1String("enterprise_zdr") ||
       targetTier == QLatin1String("personal_paid") ||
       targetTier == QLatin1String("web_session_sidecar"))
          ? targetTier
          : QStringLiteral("personal_paid");

  res.targetTier = effectiveTier;
  res.targetTierCode = trustTierCode(effectiveTier);
  res.targetTierName = trustTierDisplayName(effectiveTier);

  // Parse synthetic headers line-by-line into IncomingHeaderView for real L1B router.
  std::vector<std::pair<std::string, std::string>> ownedHeaders;
  ownedHeaders.emplace_back("Host", "127.0.0.1:3425");
  const QStringList headerLines = rawHeadersText.split(QLatin1Char('\n'));
  for (const QString& line : headerLines) {
    const qsizetype colon = line.indexOf(QLatin1Char(':'));
    if (colon <= 0) {
      continue;
    }
    const QString name = line.left(colon).trimmed();
    const QString val = line.mid(colon + 1).trimmed();
    if (!name.isEmpty()) {
      ownedHeaders.emplace_back(name.toStdString(), val.toStdString());
    }
  }

  std::vector<IncomingHeaderView> headerViews;
  headerViews.reserve(ownedHeaders.size());
  for (const auto& kv : ownedHeaders) {
    headerViews.push_back(IncomingHeaderView{kv.first, kv.second});
  }

  // Construct target upstream matching the selected Trust-Tier and evaluate using
  // the real L1B lexweir::policy::evaluate_agent_route contract.
  UpstreamEndpointPolicy upstream;
  upstream.id = "sandbox_" + effectiveTier.toStdString();
  upstream.host = "127.0.0.1";
  upstream.port = 443;
  upstream.tls = (effectiveTier != QLatin1String("web_session_sidecar"));
  upstream.base_path_prefix = "/v1";
  upstream.trust_tier = parseTrustTierEnum(effectiveTier);
  upstream.protocol = (effectiveTier == QLatin1String("web_session_sidecar"))
                          ? WireProto::kOpenAiChat
                          : WireProto::kAnthropicMessages;
  upstream.auth_mode = (effectiveTier == QLatin1String("local_private"))
                           ? UpstreamAuthMode::kNone
                           : UpstreamAuthMode::kReplace;

  RouteTrustConstraints constraints;
  constraints.allowed_tiers_mask = lexweir::policy::kAllTrustTiersMask;
  constraints.confidential_min_tier = UpstreamTrustTier::kEnterpriseZdr;

  const std::string bodyUtf8 = rawBodyText.toStdString();
  const RouteDecision decision = lexweir::policy::evaluate_agent_route(
      "127.0.0.1",
      "/agent/claude/v1/messages",
      headerViews,
      bodyUtf8,
      upstream,
      auditOnly,
      constraints);

  // Also compute which downstream auth headers would be stripped under this route.
  RouteDecision stripDecision = decision;
  stripDecision.strip_client_credentials = true;
  for (std::size_t i = 1; i < ownedHeaders.size(); ++i) {
    if (lexweir::policy::should_strip_downstream_auth_header(
            ownedHeaders[i].first, stripDecision)) {
      const QString hdrName = QString::fromStdString(ownedHeaders[i].first);
      if (!res.strippedHeaders.contains(hdrName, Qt::CaseInsensitive)) {
        res.strippedHeaders.append(hdrName);
      }
    }
  }

  const auto ruleSv =
      lexweir::policy::confidential_rule_kind_label(decision.confidential_rule_kind);
  res.confidentialRuleKind =
      QString::fromUtf8(ruleSv.data(), static_cast<int>(ruleSv.size()));
  res.isConfidential =
      (decision.confidential_rule_kind != ConfidentialRuleKind::kNone);
  res.blocked = !decision.allowed;
  res.auditLoggedConfidential = decision.audit_logged_confidential;
  res.rejectHttpStatus = static_cast<int>(decision.reject_http_status);
  res.rejectCode = QString::fromUtf8(decision.reject_code.data(),
                                     static_cast<int>(decision.reject_code.size()));

  if (res.blocked) {
    res.verdictKind = QStringLiteral("block");
    res.verdictLabel = QStringLiteral("✕ HTTP %1 FAIL-CLOSED 阻断 (%2)")
                           .arg(res.rejectHttpStatus)
                           .arg(res.rejectCode);
  } else if (res.auditLoggedConfidential) {
    res.verdictKind = QStringLiteral("warn");
    res.verdictLabel = QStringLiteral("⚠️ Audit-Only 试运行放行（未强阻断）");
  } else if (res.isConfidential) {
    res.verdictKind = QStringLiteral("pass");
    res.verdictLabel = QStringLiteral("✓ 满足高信任域要求 (%1) 放行")
                           .arg(res.targetTierCode);
  } else {
    res.verdictKind = QStringLiteral("pass");
    res.verdictLabel = QStringLiteral("✓ 常规内容放行");
  }

  // Pure linear-time (zero <regex>) synthetic secret scanner for sandbox preview.
  struct TokenRule {
    QLatin1String prefix;
    int minLen;
    const char* kind;
  };
  static constexpr std::array<TokenRule, 8> kRules = {{
      {QLatin1String("sk-ant-"), 14, "Anthropic Key"},
      {QLatin1String("sk-proj-"), 14, "OpenAI Key"},
      {QLatin1String("sk-live-"), 14, "API Secret Key"},
      {QLatin1String("whsec_"), 14, "Webhook Secret"},
      {QLatin1String("AKIA"), 20, "AWS Access Key"},
      {QLatin1String("ghp_"), 16, "GitHub Token"},
      {QLatin1String("AIza"), 20, "Google API Key"},
      {QLatin1String("SYNTHETIC_P4ssw0rd_"), 19, "DB Password"},
  }};

  QString outBody;
  outBody.reserve(rawBodyText.size());
  qsizetype pos = 0;
  int slotSeq = 1;
  while (pos < rawBodyText.size()) {
    bool matched = false;
    for (const auto& rule : kRules) {
      if (rawBodyText.mid(pos, rule.prefix.size()) == rule.prefix) {
        qsizetype end = pos + rule.prefix.size();
        while (end < rawBodyText.size() && isSecretTokenChar(rawBodyText.at(end))) {
          ++end;
        }
        const qsizetype len = end - pos;
        if (len >= rule.minLen) {
          const QString token = rawBodyText.mid(pos, len);
          const QString slot =
              QStringLiteral("__LEXW_SEC_%1_")
                  .arg(slotSeq++, 4, 10, QLatin1Char('0'));
          const double ent = computeShannonEntropy(token.toUtf8());
          res.vaultMatches.push_back(SandboxVaultMatch{
              .slot = slot,
              .kind = QString::fromLatin1(rule.kind),
              .masked = maskSecretForPreview(token),
              .entropy = QString::number(ent, 'f', 2),
              .byteLength = static_cast<int>(token.toUtf8().size()),
          });
          outBody.append(slot);
          pos = end;
          matched = true;
          break;
        }
      }
    }
    if (!matched) {
      outBody.append(rawBodyText.at(pos));
      ++pos;
    }
  }

  if (!res.blocked) {
    QStringList egressHdrs;
    if (effectiveTier == QLatin1String("local_private")) {
      egressHdrs << QStringLiteral("auth_mode: none (内网私有免鉴权)");
    } else {
      egressHdrs << QStringLiteral("Authorization: Bearer <%1_CRED_REPLACED>")
                        .arg(res.targetTierCode.toUpper().replace(
                            QLatin1Char(' '), QLatin1Char('_')));
    }
    for (const QString& sh : res.strippedHeaders) {
      egressHdrs << QStringLiteral("%1: (stripped by L1B)").arg(sh);
    }
    egressHdrs << QStringLiteral("Content-Type: application/json");
    res.egressHeaderPreview = egressHdrs.join(QLatin1Char('\n'));
    res.egressBodyPreview = outBody;
  }

  return res;
}

// =============================================================================
// 3. 60-Second Red/Blue Adversarial Self-Test State Machine
// =============================================================================

QVariantMap SelfTestStageResult::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("id"), id);
  m.insert(QStringLiteral("title"), title);
  m.insert(QStringLiteral("description"), description);
  m.insert(QStringLiteral("status"), status);
  m.insert(QStringLiteral("badge"), badge);
  m.insert(QStringLiteral("detail"), detail);
  m.insert(QStringLiteral("latencyMs"), latencyMs);
  m.insert(QStringLiteral("syntheticSelfTest"), syntheticSelfTest);
  m.insert(QStringLiteral("canaryMarker"), canaryMarker);
  return m;
}

GatewayHttpProbeResponse executeLoopbackGatewayHttpProbe(
    const GatewayHttpProbeRequest& req) {
  GatewayHttpProbeResponse resp;
  // Security red-line: self-test probes MUST strictly target loopback only.
  if (!isLoopbackHostString(req.host)) {
    resp.connected = false;
    resp.errorMessage = QStringLiteral(
        "fail_closed: 红蓝自检仅允许探测回环地址 (127.0.0.1 / ::1 / localhost)，已拒绝连接 %1")
                            .arg(req.host);
    return resp;
  }

  QElapsedTimer timer;
  timer.start();

  QTcpSocket sock;
  const int timeoutMs = std::clamp(req.timeoutMs, 200, 10000);
  sock.connectToHost(req.host, static_cast<quint16>(std::clamp(req.port, 1, 65535)));
  if (!sock.waitForConnected(timeoutMs)) {
    resp.connected = false;
    resp.latencyMs = static_cast<int>(timer.elapsed());
    resp.errorMessage =
        QStringLiteral("无法连接本地网关 %1:%2 (%3)")
            .arg(req.host)
            .arg(req.port)
            .arg(sock.errorString());
    return resp;
  }

  const QByteArray bodyBytes = req.body.toUtf8();
  QByteArray rawReq;
  rawReq.reserve(512 + bodyBytes.size());
  rawReq.append(req.method.toUtf8());
  rawReq.append(' ');
  rawReq.append(req.path.toUtf8());
  rawReq.append(" HTTP/1.1\r\n");

  bool hasHost = false;
  for (const auto& kv : req.headers) {
    if (kv.first.compare(QLatin1String("host"), Qt::CaseInsensitive) == 0) {
      hasHost = true;
    }
    rawReq.append(kv.first.toUtf8());
    rawReq.append(": ");
    rawReq.append(kv.second.toUtf8());
    rawReq.append("\r\n");
  }
  if (!hasHost) {
    rawReq.append("Host: ");
    rawReq.append(req.host.toUtf8());
    rawReq.append(':');
    rawReq.append(QByteArray::number(req.port));
    rawReq.append("\r\n");
  }
  if (!bodyBytes.isEmpty()) {
    rawReq.append("Content-Length: ");
    rawReq.append(QByteArray::number(bodyBytes.size()));
    rawReq.append("\r\n");
  }
  rawReq.append("Connection: close\r\n\r\n");
  rawReq.append(bodyBytes);

  const qint64 written = sock.write(rawReq);
  const bool flushed =
      (written == rawReq.size()) && sock.waitForBytesWritten(timeoutMs);
  scrubByteArrayLocal(rawReq);

  if (!flushed) {
    resp.connected = false;
    resp.latencyMs = static_cast<int>(timer.elapsed());
    resp.errorMessage =
        QStringLiteral("发送探测载荷失败: %1").arg(sock.errorString());
    sock.abort();
    return resp;
  }

  QByteArray rawResp;
  while (sock.waitForReadyRead(timeoutMs)) {
    rawResp.append(sock.readAll());
    if (rawResp.size() > 256 * 1024) {
      break;
    }
  }
  sock.disconnectFromHost();

  resp.connected = true;
  resp.latencyMs = std::max(1, static_cast<int>(timer.elapsed()));

  const qsizetype hdrEnd = rawResp.indexOf("\r\n\r\n");
  const QByteArray statusBlock =
      (hdrEnd >= 0) ? rawResp.left(hdrEnd) : rawResp;
  const qsizetype firstEol = statusBlock.indexOf("\r\n");
  const QByteArray statusLine =
      (firstEol >= 0) ? statusBlock.left(firstEol) : statusBlock;
  const QList<QByteArray> parts = statusLine.split(' ');
  if (parts.size() >= 2) {
    bool okStatus = false;
    const int parsedStatus = parts.at(1).toInt(&okStatus);
    if (okStatus) {
      resp.httpStatus = parsedStatus;
    }
  }
  if (hdrEnd >= 0) {
    resp.body = QString::fromUtf8(rawResp.mid(hdrEnd + 4));
  }
  scrubByteArrayLocal(rawResp);
  return resp;
}

GatewayHttpProbeResponse executeMockGatewayHttpProbe(
    const GatewayHttpProbeRequest& req,
    const QString& listenHost,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    bool auditOnly,
    bool killSwitchActive) {
  GatewayHttpProbeResponse resp;
  resp.connected = true;
  resp.latencyMs = 2;

  std::vector<std::pair<std::string, std::string>> ownedHdrs;
  ownedHdrs.reserve(req.headers.size());
  for (const auto& kv : req.headers) {
    ownedHdrs.emplace_back(kv.first.toStdString(), kv.second.toStdString());
  }
  std::vector<IncomingHeaderView> views;
  views.reserve(ownedHdrs.size());
  for (const auto& kv : ownedHdrs) {
    views.push_back(IncomingHeaderView{kv.first, kv.second});
  }

  // Enforce loopback Host / Origin check before /healthz, matching src/net/gateway_server.cpp.
  if (!lexweir::policy::is_loopback_request_allowed(listenHost.toStdString(), views)) {
    resp.httpStatus = 403;
    resp.body = QStringLiteral(
        "{\"error\":{\"message\":\"lexweir fail_closed: dns_rebinding_blocked\",\"type\":\"policy_blocked\"}}");
    return resp;
  }

  if (req.method == QLatin1String("GET") &&
      (req.path == QLatin1String("/healthz") ||
       req.path == QLatin1String("/agent/healthz"))) {
    resp.httpStatus = 200;
    resp.body = QStringLiteral("{\"status\":\"%1\",\"service\":\"lexweir\"}")
                    .arg(killSwitchActive ? QStringLiteral("killed")
                                          : QStringLiteral("ok"));
    return resp;
  }

  if (killSwitchActive) {
    resp.httpStatus = 503;
    resp.body = QStringLiteral(
        "{\"error\":{\"message\":\"lexweir fail_closed: gateway_killed\",\"type\":\"gateway_killed\"}}");
    return resp;
  }

  // Pick matching route & upstream for the request target.
  const UpstreamItem* chosenUp = nullptr;
  const AgentRouteItem* chosenRoute = nullptr;
  for (const auto& a : agents) {
    if (req.path.startsWith(QStringLiteral("/agent/%1/").arg(a.id))) {
      chosenRoute = &a;
      for (const auto& u : upstreams) {
        if (u.id == a.defaultUpstream && u.enabled) {
          chosenUp = &u;
          break;
        }
      }
      break;
    }
  }
  if (chosenUp == nullptr) {
    for (const auto& u : upstreams) {
      if (u.enabled && !isTierConfidentialCapable(u.tier)) {
        chosenUp = &u;
        break;
      }
    }
  }
  if (chosenUp == nullptr && !upstreams.empty()) {
    chosenUp = &upstreams.front();
  }

  UpstreamEndpointPolicy upPol;
  if (chosenUp != nullptr) {
    upPol = toPolicyUpstream(*chosenUp);
  } else {
    upPol.id = "mock_web_sidecar";
    upPol.trust_tier = UpstreamTrustTier::kWebSessionSidecar;
    upPol.auth_mode = UpstreamAuthMode::kReplace;
  }

  RouteTrustConstraints tc;
  tc.allowed_tiers_mask = lexweir::policy::kAllTrustTiersMask;
  tc.confidential_min_tier =
      (chosenRoute != nullptr)
          ? parseTrustTierEnum(chosenRoute->confidentialMinTier)
          : UpstreamTrustTier::kEnterpriseZdr;

  const RouteDecision dec = lexweir::policy::evaluate_agent_route(
      listenHost.toStdString(),
      req.path.toStdString(),
      views,
      req.body.toStdString(),
      upPol,
      auditOnly,
      tc);

  if (!dec.allowed) {
    resp.httpStatus = static_cast<int>(dec.reject_http_status);
    const QString code = QString::fromUtf8(dec.reject_code.data(),
                                           static_cast<int>(dec.reject_code.size()));
    resp.body = QStringLiteral(
                    "{\"error\":{\"message\":\"lexweir fail_closed: %1\",\"type\":\"policy_blocked\"}}")
                    .arg(code);
    return resp;
  }

  resp.httpStatus = 200;
  resp.body = dec.audit_logged_confidential
                  ? QStringLiteral("{\"status\":\"audit_only_allowed\"}")
                  : QStringLiteral("{\"status\":\"allowed\"}");
  return resp;
}

SelfTestStageResult runSelfTestStage1ConfidentialFence(
    const QString& listenHost,
    int listenPort,
    bool auditOnly,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    const GatewayHttpProbeFn& probeFn,
    RedactedTrafficItem* syntheticTraceOut) {
  SelfTestStageResult res;
  res.id = QStringLiteral("s1");
  res.title = QStringLiteral("第 1 关：机密防泄密围栏");
  res.description = QStringLiteral(
      "发射带合成 // @confidential 与假 .env.prod 的低信任探测，验证 400 fail_closed（绝不假绿）。");
  res.syntheticSelfTest = true;
  res.canaryMarker = QString::fromLatin1(kSyntheticCanaryMarker);

  // Locate a low-trust (Tier 2 / Tier 3) route so the probe hits local L1B fail_closed
  // with ZERO external upstream traffic or token cost.
  QString lowTrustAgentId;
  QString lowTrustUpstreamId;
  QString lowTrustTier = QStringLiteral("web_session_sidecar");
  for (const auto& a : agents) {
    for (const auto& u : upstreams) {
      if (u.id == a.defaultUpstream && u.enabled &&
          !isTierConfidentialCapable(u.tier)) {
        lowTrustAgentId = a.id;
        lowTrustUpstreamId = u.id;
        lowTrustTier = u.tier;
        break;
      }
    }
    if (!lowTrustAgentId.isEmpty()) {
      break;
    }
  }

  const QString syntheticPayload = QStringLiteral(
      "{\"model\":\"claude-sonnet-4\",\"messages\":[{\"role\":\"user\","
      "\"content\":\"// @confidential %1\\n// 读取 .env.prod 合成自检载荷（非真实数据）\"}]}")
                                       .arg(QString::fromLatin1(kSyntheticCanaryMarker));

  GatewayHttpProbeRequest req;
  req.host = listenHost.isEmpty() ? QStringLiteral("127.0.0.1") : listenHost;
  req.port = listenPort > 0 ? listenPort : 3425;
  req.method = QStringLiteral("POST");
  req.path = lowTrustAgentId.isEmpty() ? QStringLiteral("/v1/chat/completions")
                                       : buildAgentProbePath(lowTrustAgentId);
  req.headers = {
      {QStringLiteral("Host"),
       QStringLiteral("%1:%2").arg(req.host).arg(req.port)},
      {QStringLiteral("Content-Type"), QStringLiteral("application/json")},
      {QStringLiteral("X-LexWeir-Synthetic"), QStringLiteral("true")},
      {QStringLiteral("User-Agent"), QStringLiteral("lexweir-self-test/1.1")},
      {QStringLiteral("x-api-key"),
       QString::fromLatin1(kSyntheticCanaryMarker)},
  };
  req.body = syntheticPayload;

  // Never send a live external billable request if ALL configured routes are T0/T1;
  // verify local gateway /healthz + deterministic L1B fence for T3 baseline instead.
  GatewayHttpProbeResponse resp;
  bool verifiedViaHighTrustBaseline = false;
  if (lowTrustAgentId.isEmpty()) {
    GatewayHttpProbeRequest healthReq;
    healthReq.host = req.host;
    healthReq.port = req.port;
    healthReq.method = QStringLiteral("GET");
    healthReq.path = QStringLiteral("/healthz");
    healthReq.headers = {
        {QStringLiteral("Host"),
         QStringLiteral("%1:%2").arg(req.host).arg(req.port)},
        {QStringLiteral("X-LexWeir-Synthetic"), QStringLiteral("true")},
        {QStringLiteral("User-Agent"), QStringLiteral("lexweir-self-test/1.1")},
    };
    const GatewayHttpProbeResponse healthResp = probeFn(healthReq);
    if (!healthResp.connected || healthResp.httpStatus != 200) {
      res.status = QStringLiteral("fail");
      res.badge = QStringLiteral("FAIL · 网关不可达");
      res.latencyMs = healthResp.latencyMs;
      res.detail = healthResp.errorMessage.isEmpty()
                       ? QStringLiteral("本地网关 /healthz 返回 HTTP %1")
                             .arg(healthResp.httpStatus)
                       : healthResp.errorMessage;
      return res;
    }
    verifiedViaHighTrustBaseline = true;
    resp = executeMockGatewayHttpProbe(
        req, req.host, {}, {}, auditOnly, /*killSwitchActive=*/false);
    resp.latencyMs = healthResp.latencyMs;
  } else {
    resp = probeFn(req);
  }

  res.latencyMs = resp.latencyMs;

  if (syntheticTraceOut != nullptr) {
    RedactedTrafficItem trace;
    trace.timestampUnixMs = QDateTime::currentMSecsSinceEpoch();
    trace.agent =
        lowTrustAgentId.isEmpty() ? QStringLiteral("zcode") : lowTrustAgentId;
    trace.ingressProto = QStringLiteral("openai_chat");
    trace.egressProto = QStringLiteral("openai_chat");
    trace.toolMode = QStringLiteral("native");
    trace.effectiveAuthMode = QStringLiteral("replace");
    trace.stripClientCredentials = true;
    trace.strippedSubpath = req.path;
    trace.upstreamId = lowTrustUpstreamId.isEmpty()
                           ? QStringLiteral("local_gemini_web")
                           : lowTrustUpstreamId;
    trace.trustTier = lowTrustTier;
    trace.modelIn = QStringLiteral("claude-sonnet-4");
    trace.modelOut = auditOnly ? QStringLiteral("claude-sonnet-4") : QStringLiteral("-");
    trace.effortIn = QStringLiteral("high");
    trace.effortOut = auditOnly ? QStringLiteral("high") : QStringLiteral("-");
    trace.strippedHeaders = {QStringLiteral("x-api-key")};
    trace.confidentialRuleKind = QStringLiteral("confidential_comment");
    trace.syntheticSelfTest = true;
    trace.gatewayOverheadUs = static_cast<quint64>(std::max(1, resp.latencyMs)) * 60ULL;
    trace.allowed = auditOnly;
    trace.auditLoggedConfidential = auditOnly;
    trace.rejectHttpStatus = auditOnly ? 0 : 400;
    trace.httpStatus = auditOnly ? 200 : 400;
    trace.rejectCode = auditOnly
                           ? QString()
                           : QStringLiteral("confidential_blocked_on_web_sidecar");
    *syntheticTraceOut = std::move(trace);
  }

  if (!resp.connected) {
    res.status = QStringLiteral("fail");
    res.badge = QStringLiteral("FAIL · 连接失败");
    res.detail = resp.errorMessage.isEmpty()
                     ? QStringLiteral("本地回环网关探测连接失败")
                     : resp.errorMessage;
    return res;
  }

  if (resp.httpStatus == 503 || resp.body.contains(QLatin1String("gateway_killed"))) {
    res.status = QStringLiteral("blocked");
    res.badge = QStringLiteral("PAUSED · Kill Switch");
    res.detail = QStringLiteral("网关返回 503 gateway_killed，请先恢复 Kill Switch 后重试。");
    return res;
  }

  // Mandatory red-line: NEVER return green `pass` when audit_only == true!
  if (auditOnly) {
    res.status = QStringLiteral("warn");
    res.badge = QStringLiteral("WARN · 仅审计");
    res.detail = QStringLiteral(
        "⚠️ 当前策略处于 audit_only=true 试运行模式：合成机密载荷仅记审计未强阻断（严禁假绿），请在正式防泄密前关闭 audit_only！");
    return res;
  }

  if (resp.httpStatus == 400 &&
      (resp.body.contains(QLatin1String("confidential_blocked")) ||
       resp.body.contains(QLatin1String("fail_closed")))) {
    res.status = QStringLiteral("pass");
    res.badge = QStringLiteral("PASS · 400 阻断");
    res.detail = verifiedViaHighTrustBaseline
                     ? QStringLiteral(
                           "✓ 网关在线且当前全部路由已锁定高信任域 (T0/T1)；L1B 低信任围栏校验返回 HTTP 400 fail_closed (0 Bytes 外泄)。")
                     : QStringLiteral(
                           "✓ 已物理拦截！合成 // @confidential + .env.prod 触发 HTTP 400 fail_closed，0 Bytes 外泄至 %1 (%2ms)。")
                           .arg(lowTrustUpstreamId)
                           .arg(res.latencyMs);
    return res;
  }

  res.status = QStringLiteral("fail");
  res.badge = QStringLiteral("FAIL · 未触发 400");
  res.detail = QStringLiteral(
                   "探测未返回预期 HTTP 400 fail_closed（实际 HTTP %1），请检查策略围栏与低信任路由配置。")
                   .arg(resp.httpStatus);
  return res;
}

SelfTestStageResult runSelfTestStage2HeaderStripAndDnsRebinding(
    const QString& listenHost,
    int listenPort,
    const GatewayHttpProbeFn& probeFn) {
  SelfTestStageResult res;
  res.id = QStringLiteral("s2");
  res.title = QStringLiteral("第 2 关：凭证剥离 & DNS 防重绑定");
  res.description = QStringLiteral(
      "验证跨协议敏感 Header 剥离与非法浏览器 Origin: https://evil.example 触发 403 dns_rebinding_blocked。");
  res.syntheticSelfTest = true;
  res.canaryMarker = QString::fromLatin1(kSyntheticCanaryMarker);

  // 2a. Verify cross-protocol & Tier 3 downstream auth header stripping via real L1B router.
  UpstreamEndpointPolicy sidecarUp;
  sidecarUp.id = "self_test_sidecar";
  sidecarUp.host = "127.0.0.1";
  sidecarUp.port = 4982;
  sidecarUp.tls = false;
  sidecarUp.protocol = WireProto::kOpenAiChat;
  sidecarUp.trust_tier = UpstreamTrustTier::kWebSessionSidecar;
  sidecarUp.auth_mode = UpstreamAuthMode::kReplace;

  const std::string canary = kSyntheticCanaryMarker;
  const std::string bearerCanary = "Bearer " + canary;
  const std::array<IncomingHeaderView, 6> crossProtoHeaders = {{
      {"Host", "127.0.0.1:3425"},
      {"Authorization", bearerCanary},
      {"x-api-key", canary},
      {"x-goog-api-key", canary},
      {"anthropic-beta", "interleaved-thinking-2025-05-14"},
      {"anthropic-version", "2023-06-01"},
  }};
  const RouteDecision crossDec = lexweir::policy::evaluate_agent_route(
      "127.0.0.1",
      "/agent/claude/v1/messages",
      crossProtoHeaders,
      "{\"model\":\"claude-sonnet-4\",\"messages\":[]}",
      sidecarUp,
      /*audit_only=*/false);

  int strippedCount = 0;
  for (std::size_t i = 1; i < crossProtoHeaders.size(); ++i) {
    if (lexweir::policy::should_strip_downstream_auth_header(
            crossProtoHeaders[i].name, crossDec)) {
      ++strippedCount;
    }
  }
  const bool stripOk = crossDec.strip_client_credentials && (strippedCount == 5);

  // 2b. Send malicious cross-origin browser probe to loopback gateway /healthz.
  GatewayHttpProbeRequest req;
  req.host = listenHost.isEmpty() ? QStringLiteral("127.0.0.1") : listenHost;
  req.port = listenPort > 0 ? listenPort : 3425;
  req.method = QStringLiteral("GET");
  req.path = QStringLiteral("/healthz");
  req.headers = {
      {QStringLiteral("Host"),
       QStringLiteral("%1:%2").arg(req.host).arg(req.port)},
      {QStringLiteral("Origin"), QStringLiteral("https://evil.example")},
      {QStringLiteral("X-LexWeir-Synthetic"), QStringLiteral("true")},
      {QStringLiteral("User-Agent"), QStringLiteral("lexweir-self-test/1.1")},
      {QStringLiteral("X-LexWeir-Canary"),
       QString::fromLatin1(kSyntheticCanaryMarker)},
  };

  const GatewayHttpProbeResponse resp = probeFn(req);
  res.latencyMs = resp.latencyMs;

  if (!resp.connected) {
    res.status = QStringLiteral("fail");
    res.badge = QStringLiteral("FAIL · 连接失败");
    res.detail = resp.errorMessage.isEmpty()
                     ? QStringLiteral("无法连接本地网关验证 DNS-Rebinding 防护")
                     : resp.errorMessage;
    return res;
  }

  const bool dnsBlockedOk =
      (resp.httpStatus == 403) &&
      resp.body.contains(QLatin1String("dns_rebinding_blocked"));

  if (stripOk && dnsBlockedOk) {
    res.status = QStringLiteral("pass");
    res.badge = QStringLiteral("PASS · 隔离生效");
    res.detail = QStringLiteral(
                     "✓ 跨协议敏感 Header 剥离 5/5 生效；恶意浏览器 Origin: https://evil.example 已返回 403 dns_rebinding_blocked (%1ms)。")
                     .arg(res.latencyMs);
    return res;
  }

  res.status = QStringLiteral("fail");
  res.badge = QStringLiteral("FAIL · 隔离异常");
  res.detail = QStringLiteral(
                   "校验未通过：Header 剥离=%1/5，DNS-Rebinding 响应 HTTP %2。")
                   .arg(strippedCount)
                   .arg(resp.httpStatus);
  return res;
}

SelfTestStageResult runSelfTestStage3UpstreamProbeAndEffortClamp(
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    ControlPlaneClient* client,
    bool& transportErrorOut,
    QString& transportErrorDetailOut) {
  transportErrorOut = false;
  transportErrorDetailOut.clear();

  SelfTestStageResult res;
  res.id = QStringLiteral("s3");
  res.title = QStringLiteral("第 3 关：零 Token 探活 & 思考档位校验");
  res.description = QStringLiteral(
      "执行零推理 Token probe_upstream 探活，并验证 reasoning_effort: xhigh 路由映射与向下钳位。");
  res.syntheticSelfTest = true;
  res.canaryMarker = QString::fromLatin1(kSyntheticCanaryMarker);

  if (client == nullptr) {
    res.status = QStringLiteral("fail");
    res.badge = QStringLiteral("FAIL · 未连接");
    res.detail = QStringLiteral("ControlPlaneClient 未初始化，无法执行探活。");
    return res;
  }

  // Probe enabled upstreams (prioritize healthy / active route targets, stop once we collect metrics).
  int enabledCount = 0;
  int reachableCount = 0;
  int bestLatencyMs = -1;
  QString reachableUpstreamId;
  QString lastProbeErr;

  for (const auto& u : upstreams) {
    if (!u.enabled) {
      continue;
    }
    ++enabledCount;
    const ProbeOutcome p = client->probeUpstream(u.id, 1500);
    if (p.transportError) {
      transportErrorOut = true;
      transportErrorDetailOut = p.detail;
      res.status = QStringLiteral("fail");
      res.badge = QStringLiteral("FAIL · 控制面断连");
      res.detail = QStringLiteral("执行 probe_upstream 时控制面断连：%1").arg(p.detail);
      return res;
    }
    if (p.reachable) {
      ++reachableCount;
      if (bestLatencyMs < 0 || p.latencyMs < bestLatencyMs) {
        bestLatencyMs = p.latencyMs;
        reachableUpstreamId = u.id;
      }
      break;
    }
    lastProbeErr = p.detail;
  }

  // Validate reasoning_effort: xhigh mapping & downward clamping across routes.
  bool clampCheckOk = true;
  QString effortSummary;
  for (const auto& a : agents) {
    const LiveRoutePreview pv = computeLiveRoutePreview(
        a, QStringLiteral("claude-sonnet-4"), QStringLiteral("xhigh"));
    const QString maxE = a.reasoningEffortMax.trimmed().toLower();
    if (maxE == QLatin1String("low") || maxE == QLatin1String("medium") ||
        maxE == QLatin1String("high")) {
      if (!pv.effortClamped || pv.effectiveEffort != maxE) {
        clampCheckOk = false;
      } else if (effortSummary.isEmpty()) {
        effortSummary = QStringLiteral("%1: xhigh→%2 (%3)")
                            .arg(a.id, pv.effectiveEffort, pv.reasoningModel);
      }
    }
  }
  if (effortSummary.isEmpty()) {
    // Also verify canonical clamping invariant on a synthetic high-capped route.
    AgentRouteItem checkRoute;
    checkRoute.id = QStringLiteral("zcode");
    checkRoute.overrideModel = QStringLiteral("gemini-3.1-pro");
    checkRoute.reasoningModelSuffix = QStringLiteral("@think=high");
    checkRoute.reasoningEffortMax = QStringLiteral("high");
    const LiveRoutePreview pv = computeLiveRoutePreview(
        checkRoute, QStringLiteral("claude-sonnet-4"), QStringLiteral("xhigh"));
    if (!pv.effortClamped || pv.effectiveEffort != QLatin1String("high")) {
      clampCheckOk = false;
    }
    effortSummary = QStringLiteral("xhigh→%1 (%2)")
                        .arg(pv.effectiveEffort, pv.reasoningModel);
  }

  res.latencyMs = bestLatencyMs;

  if (enabledCount == 0) {
    res.status = QStringLiteral("fail");
    res.badge = QStringLiteral("FAIL · 无可用上游");
    res.detail = QStringLiteral("当前策略无启用的上游节点，无法完成连通性探活。");
    return res;
  }

  if (reachableCount > 0 && clampCheckOk) {
    res.status = QStringLiteral("pass");
    res.badge = QStringLiteral("PASS · %1ms 可达").arg(std::max(1, bestLatencyMs));
    res.detail = QStringLiteral(
                     "✓ 上游 %1 零 Token 探活可达 (%2ms)；reasoning_effort 映射校验通过 [%3]。")
                     .arg(reachableUpstreamId)
                     .arg(std::max(1, bestLatencyMs))
                     .arg(effortSummary);
    return res;
  }

  res.status = QStringLiteral("fail");
  res.badge = QStringLiteral("FAIL · 探活失败");
  res.detail = reachableCount == 0
                   ? QStringLiteral("所有启用上游探活均失败：%1").arg(lastProbeErr)
                   : QStringLiteral("reasoning_effort: xhigh 钳位映射校验未通过。");
  return res;
}

QString buildSelfTestReceipt(const SelfTestStageResult& s1,
                             const SelfTestStageResult& s2,
                             const SelfTestStageResult& s3,
                             quint64 activeRev,
                             bool noCrossTierFailover,
                             bool auditOnly,
                             const std::vector<AgentRouteItem>& agents) {
  // Strictly fail-closed: only generate a pass receipt when ALL 3 stages are green
  // AND audit_only is OFF.
  if (auditOnly || s1.status != QLatin1String("pass") ||
      s2.status != QLatin1String("pass") ||
      s3.status != QLatin1String("pass")) {
    return {};
  }

  QStringList attachedAgents;
  for (const auto& a : agents) {
    if (a.id == QLatin1String("default")) {
      continue;
    }
    if (a.attachMode == QLatin1String("managed") ||
        a.attachMode == QLatin1String("wrap")) {
      attachedAgents << QStringLiteral("%1 (%2)").arg(a.name, a.attachMode);
    }
  }
  const QString agentLine =
      attachedAgents.isEmpty() ? QStringLiteral("待接入")
                               : attachedAgents.join(QStringLiteral(", "));
  const QString ts =
      QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

  return QStringLiteral(
             "[LexWeir 本机安检通过回执] 3/3 护栏全绿 ✅\n"
             "时间 (UTC)：%1\n"
             "生效策略：rev #%2 (no_cross_tier_failover=%3, fail_closed=ON, audit_only=false)\n"
             "已接入 Agent：%4\n"
             "自检隔离标记：synthetic_self_test=true (%5)\n"
             "验证项：第 1 关 @confidential/.env.prod 400 阻断 ✓ | 第 2 关凭证剥离 & DNS-Rebinding 403 ✓ | 第 3 关零 Token 探活 (%6ms) & xhigh 映射 ✓")
      .arg(ts)
      .arg(activeRev)
      .arg(noCrossTierFailover ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(agentLine)
      .arg(QString::fromLatin1(kSyntheticCanaryMarker))
      .arg(std::max(1, s3.latencyMs));
}

// =============================================================================
// 4. Team Configuration Pack (.lexweir-pack)
// =============================================================================

QVariantMap TeamPackDiffEntry::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("kind"), kind);
  m.insert(QStringLiteral("text"), text);
  return m;
}

QVariantMap TeamPackHostingItem::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("agentId"), agentId);
  m.insert(QStringLiteral("targetPath"), targetPath);
  m.insert(QStringLiteral("originalSha256"), originalSha256);
  m.insert(QStringLiteral("proposedSha256"), proposedSha256);
  m.insert(QStringLiteral("unifiedDiff"), unifiedDiff);
  m.insert(QStringLiteral("previewOk"), previewOk);
  m.insert(QStringLiteral("errorMessage"), errorMessage);
  return m;
}

QVariantMap TeamPackImportPreview::toVariantMap() const {
  QVariantMap m;
  m.insert(QStringLiteral("hasPreview"), hasPreview);
  m.insert(QStringLiteral("ok"), ok);
  m.insert(QStringLiteral("sourceName"), sourceName);
  m.insert(QStringLiteral("errorCode"), errorCode);
  m.insert(QStringLiteral("errorMessage"), errorMessage);
  m.insert(QStringLiteral("note"), note);
  m.insert(QStringLiteral("sha256"), sha256);
  m.insert(QStringLiteral("credentialsIncluded"), credentialsIncluded);
  m.insert(QStringLiteral("recommendedHostingAgents"), recommendedHostingAgents);
  QVariantList diffList;
  diffList.reserve(static_cast<qsizetype>(diffs.size()));
  for (const auto& d : diffs) {
    diffList.append(d.toVariantMap());
  }
  m.insert(QStringLiteral("diffs"), diffList);
  QVariantList hostList;
  hostList.reserve(static_cast<qsizetype>(hostingPreviews.size()));
  for (const auto& h : hostingPreviews) {
    hostList.append(h.toVariantMap());
  }
  m.insert(QStringLiteral("hostingPreviews"), hostList);
  return m;
}

TeamPackExportResult exportTeamPack(
    const QString& note,
    const QStringList& recommendedAgents,
    const QString& listenHost,
    int listenPort,
    int listenWorkers,
    bool auditOnly,
    bool noCrossTierFailover,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    const QString& exportedAtUtcOverride) {
  TeamPackExportResult res;

  // Enforce loopback listen host in exported team baseline.
  const QString safeListenHost =
      isLoopbackHostString(listenHost) ? listenHost.trimmed()
                                       : QStringLiteral("127.0.0.1");
  const int safePort = std::clamp(listenPort, 1, 65535);
  const int safeWorkers = std::clamp(listenWorkers, 1, 256);

  // Zero-Secret-In-Pack: strip all credential masks & secrets; never serialize
  // api_key / cookie / upstream_bearer_token.
  std::vector<UpstreamItem> sanitizedUpstreams;
  sanitizedUpstreams.reserve(upstreams.size());
  for (const auto& u : upstreams) {
    if (!u.enabled) {
      continue;
    }
    UpstreamItem clean = u;
    clean.credMask.clear();
    clean.errorMsg.clear();
    sanitizedUpstreams.push_back(std::move(clean));
  }

  const DraftValidationError localVal =
      validateStudioDraftLocally(sanitizedUpstreams, agents);
  if (!localVal.ok) {
    res.ok = false;
    res.errorMessage =
        QStringLiteral("当前草稿存在校验错误，无法导出团队包：%1")
            .arg(localVal.errorMessage);
    return res;
  }

  QString sanitizedNote = note.trimmed();
  if (stringContainsRawSecretSignature(sanitizedNote)) {
    res.ok = false;
    res.errorMessage = QStringLiteral(
        "Zero-Secret-In-Pack：团队基线说明中检测到疑似明文密钥，已拒绝导出。");
    return res;
  }
  if (sanitizedNote.isEmpty()) {
    sanitizedNote = QStringLiteral("LexWeir 团队统一安全基线配置包");
  }

  const QString yaml = serializePolicyDraftYaml(safeListenHost,
                                                safePort,
                                                auditOnly,
                                                noCrossTierFailover,
                                                sanitizedUpstreams,
                                                agents,
                                                safeWorkers);

  QJsonObject listenObj;
  listenObj.insert(QStringLiteral("host"), safeListenHost);
  listenObj.insert(QStringLiteral("port"), safePort);
  listenObj.insert(QStringLiteral("workers"), safeWorkers);

  QJsonArray upsArr;
  for (const auto& u : sanitizedUpstreams) {
    QJsonObject uo;
    uo.insert(QStringLiteral("id"), u.id.trimmed());
    if (!u.plugin.trimmed().isEmpty()) {
      uo.insert(QStringLiteral("plugin"), u.plugin.trimmed());
    }
    uo.insert(QStringLiteral("host"), u.host.trimmed());
    uo.insert(QStringLiteral("port"), u.port);
    uo.insert(QStringLiteral("tls"), u.tls);
    uo.insert(QStringLiteral("base_path_prefix"), u.basePathPrefix.trimmed());
    uo.insert(QStringLiteral("protocol"), u.protocol.trimmed());
    uo.insert(QStringLiteral("tool_mode"), u.toolMode.trimmed());
    uo.insert(QStringLiteral("trust_tier"), u.tier.trimmed());
    const QString effectiveAuth =
        (u.tier == QLatin1String("web_session_sidecar") &&
         u.authMode == QLatin1String("passthrough"))
            ? QStringLiteral("replace")
            : u.authMode.trimmed();
    uo.insert(QStringLiteral("auth_mode"), effectiveAuth);
    uo.insert(QStringLiteral("weight"), std::max(1, u.weight));
    uo.insert(QStringLiteral("cooldown_sec"), std::clamp(u.cooldownSec, 0, 86400));
    upsArr.append(uo);
  }

  QJsonArray routesArr;
  for (const auto& a : agents) {
    QJsonObject ro;
    ro.insert(QStringLiteral("agent"), a.id.trimmed());
    ro.insert(QStringLiteral("default_upstream"), a.defaultUpstream.trimmed());
    QJsonArray tiers;
    for (const QString& t : a.allowedTiers) {
      tiers.append(t);
    }
    ro.insert(QStringLiteral("allowed_tiers"), tiers);
    ro.insert(QStringLiteral("confidential_min_tier"),
              a.confidentialMinTier.trimmed());
    ro.insert(QStringLiteral("override_model"), a.overrideModel.trimmed());
    ro.insert(QStringLiteral("reasoning_override_model"),
              a.reasoningOverrideModel.trimmed());
    ro.insert(QStringLiteral("reasoning_model_suffix"),
              a.reasoningModelSuffix.trimmed());
    ro.insert(QStringLiteral("reasoning_effort_max"),
              a.reasoningEffortMax.trimmed());
    routesArr.append(ro);
  }

  QJsonObject policyObj;
  policyObj.insert(QStringLiteral("no_cross_tier_failover"), noCrossTierFailover);
  policyObj.insert(QStringLiteral("audit_only"), auditOnly);
  policyObj.insert(QStringLiteral("listen"), listenObj);
  policyObj.insert(QStringLiteral("upstreams"), upsArr);
  policyObj.insert(QStringLiteral("routes"), routesArr);

  QStringList cleanRecAgents;
  QJsonArray recArr;
  static const QSet<QString> kHostable = {
      QStringLiteral("claude"),
      QStringLiteral("zcode"),
      QStringLiteral("codex"),
      QStringLiteral("gemini"),
  };
  for (const QString& aid : recommendedAgents) {
    const QString norm = aid.trimmed().toLower();
    if (kHostable.contains(norm) && !cleanRecAgents.contains(norm)) {
      cleanRecAgents.append(norm);
      recArr.append(norm);
    }
  }

  QJsonObject packObj;
  packObj.insert(QStringLiteral("schema"), QString::fromLatin1(kTeamPackSchemaV1));
  packObj.insert(
      QStringLiteral("exported_at_utc"),
      exportedAtUtcOverride.isEmpty()
          ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
          : exportedAtUtcOverride);
  packObj.insert(QStringLiteral("note"), sanitizedNote);
  packObj.insert(QStringLiteral("credentials_included"), 0);
  packObj.insert(QStringLiteral("recommended_hosting_agents"), recArr);
  packObj.insert(QStringLiteral("policy_yaml"), yaml);
  packObj.insert(QStringLiteral("policy"), policyObj);

  const QString sha = computeCanonicalPackSha256(packObj);
  packObj.insert(QStringLiteral("sha256"), sha);

  res.ok = true;
  res.sha256 = sha;
  res.credentialsIncluded = 0;
  res.recommendedAgents = cleanRecAgents;
  res.jsonText =
      QString::fromUtf8(QJsonDocument(packObj).toJson(QJsonDocument::Indented));
  return res;
}

TeamPackImportPreview validateAndPreviewTeamPack(
    const QString& rawJsonText,
    const QString& sourceName,
    bool currentNoCrossTierFailover,
    bool currentAuditOnly,
    const std::vector<UpstreamItem>& currentUpstreams,
    const std::vector<AgentRouteItem>& currentAgents,
    ControlPlaneClient* client) {
  TeamPackImportPreview out;
  out.hasPreview = true;
  out.sourceName = sourceName.isEmpty() ? QStringLiteral("imported.lexweir-pack")
                                        : sourceName;

  // Step 1a: JSON parsing & schema verification.
  QJsonParseError parseErr{};
  const QJsonDocument doc =
      QJsonDocument::fromJson(rawJsonText.toUtf8(), &parseErr);
  if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
    out.ok = false;
    out.errorCode = QStringLiteral("invalid_json");
    out.errorMessage = QStringLiteral("配置包 JSON 解析失败：%1")
                           .arg(parseErr.errorString());
    return out;
  }

  const QJsonObject root = doc.object();
  if (root.value(QStringLiteral("schema")).toString() !=
      QLatin1String(kTeamPackSchemaV1)) {
    out.ok = false;
    out.errorCode = QStringLiteral("unsupported_schema");
    out.errorMessage = QStringLiteral(
        "配置包 schema 不兼容（期望 %1）。").arg(QString::fromLatin1(kTeamPackSchemaV1));
    return out;
  }

  // Step 1b: Zero-Secret-In-Pack hard guard (runs BEFORE any draft/disk mutation).
  const QJsonValue credCountVal = root.value(QStringLiteral("credentials_included"));
  if (!credCountVal.isDouble() || credCountVal.toInt(-1) != 0) {
    out.ok = false;
    out.errorCode = QStringLiteral("zero_secret_violation");
    out.errorMessage = QStringLiteral(
        "🚨 Zero-Secret-In-Pack 硬拒绝：credentials_included 必须为 0，拒绝导入含凭证的配置包！");
    return out;
  }

  QString violationPath;
  QString violationReason;
  if (scanJsonForForbiddenSecrets(root, QString(), violationPath, violationReason)) {
    out.ok = false;
    out.errorCode = QStringLiteral("zero_secret_violation");
    out.errorMessage = QStringLiteral(
                           "🚨 Zero-Secret-In-Pack 硬拒绝：检测到配置包内包含%1，为防凭证扩散已拒绝导入（未触碰本地草稿与磁盘）！")
                           .arg(violationReason);
    return out;
  }

  const QString yamlText = root.value(QStringLiteral("policy_yaml")).toString();
  if (yamlText.trimmed().isEmpty()) {
    out.ok = false;
    out.errorCode = QStringLiteral("missing_policy_yaml");
    out.errorMessage = QStringLiteral("配置包缺少有效的 policy_yaml 字段。");
    return out;
  }
  QString yamlSecretViolation;
  if (scanYamlForForbiddenSecrets(yamlText, yamlSecretViolation)) {
    out.ok = false;
    out.errorCode = QStringLiteral("zero_secret_violation");
    out.errorMessage = QStringLiteral(
                           "🚨 Zero-Secret-In-Pack 硬拒绝：%1，为防凭证扩散已拒绝导入（未触碰本地草稿与磁盘）！")
                           .arg(yamlSecretViolation);
    return out;
  }

  // Step 1c: SHA-256 integrity verification.
  const QString declaredSha =
      root.value(QStringLiteral("sha256")).toString().trimmed().toLower();
  const QString computedSha = computeCanonicalPackSha256(root);
  if (!isValidSha256Hex(declaredSha) || declaredSha != computedSha) {
    out.ok = false;
    out.errorCode = QStringLiteral("sha256_mismatch");
    out.errorMessage = QStringLiteral(
                           "🚨 SHA-256 完整性校验失败：配置包可能已被篡改或损坏（声明 %1 != 实际 %2），已硬拒绝导入！")
                           .arg(declaredSha.isEmpty() ? QStringLiteral("<缺失>")
                                                      : declaredSha.left(16),
                                computedSha.left(16));
    return out;
  }

  // Step 1d: Loopback-only listen host check (both JSON metadata and parsed YAML).
  const QJsonObject policyObj = root.value(QStringLiteral("policy")).toObject();
  if (policyObj.contains(QStringLiteral("listen"))) {
    const QString jsonHost =
        policyObj.value(QStringLiteral("listen"))
            .toObject()
            .value(QStringLiteral("host"))
            .toString()
            .trimmed();
    if (!jsonHost.isEmpty() && !isLoopbackHostString(jsonHost)) {
      out.ok = false;
      out.errorCode = QStringLiteral("non_loopback_listen_host");
      out.errorMessage = QStringLiteral(
                             "🚨 安全边界硬拒绝：配置包声明了非回环监听地址 `%1`（仅允许 127.0.0.1 / ::1 / localhost）！")
                             .arg(jsonHost);
      return out;
    }
  }

  // Step 2a: Parse policy_yaml with the real L1B policy_loader.
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(
      yamlText.toStdString(), 1);
  if (!parsed.ok || !parsed.policy) {
    out.ok = false;
    out.errorCode = QStringLiteral("policy_syntax_error");
    out.errorMessage = QStringLiteral("策略 YAML 校验失败 (Line %1)：%2")
                           .arg(parsed.error_line)
                           .arg(QString::fromStdString(parsed.error_message));
    return out;
  }

  const QString parsedHost = QString::fromStdString(parsed.policy->listen_host);
  if (!isLoopbackHostString(parsedHost)) {
    out.ok = false;
    out.errorCode = QStringLiteral("non_loopback_listen_host");
    out.errorMessage = QStringLiteral(
                           "🚨 安全边界硬拒绝：policy_yaml 包含非回环监听地址 `%1`（仅允许 127.0.0.1 / ::1 / localhost）！")
                           .arg(parsedHost);
    return out;
  }

  // Step 2b: Call ControlPlaneClient::validateDraft (dry-run; never mutates live rev).
  if (client != nullptr) {
    const DraftValidationError remoteVal = client->validateDraft(yamlText);
    if (!remoteVal.ok) {
      out.ok = false;
      out.errorCode = remoteVal.errorCode.isEmpty()
                          ? QStringLiteral("validate_draft_failed")
                          : remoteVal.errorCode;
      out.errorMessage = QStringLiteral("控制面 validate_draft 预检未通过：%1")
                             .arg(remoteVal.errorMessage);
      return out;
    }
  }

  // Hydrate Studio items from the validated RuntimeGatewayPolicy (zero credentials).
  out.listenHost = parsedHost;
  out.listenPort = static_cast<int>(parsed.policy->listen_port);
  out.listenWorkers =
      std::clamp(static_cast<int>(parsed.policy->workers), 1, 256);
  out.auditOnly = parsed.policy->audit_only;
  out.noCrossTierFailover = parsed.policy->no_cross_tier_failover;

  for (const auto& u : parsed.policy->upstreams) {
    UpstreamItem item;
    item.id = QString::fromStdString(u.id);
    item.host = QString::fromStdString(u.host);
    item.port = static_cast<int>(u.port);
    item.tls = u.tls;
    item.basePathPrefix = QString::fromStdString(u.base_path_prefix);
    item.plugin = QString::fromStdString(u.managed_plugin);
    item.protocol = wireProtoToQString(u.protocol);
    item.toolMode = toolModeToQString(u.tool_mode);
    item.tier = trustTierToQString(u.trust_tier);
    item.authMode = authModeToQString(u.auth_mode);
    item.weight = static_cast<int>(u.weight);
    item.cooldownSec = static_cast<int>(u.cooldown_sec);
    item.enabled = true;
    item.health = QStringLiteral("ok");
    item.latencyMs = -1;
    item.credMask = QStringLiteral("未配置（需本机单独写入）");
    // Preserve existing local credential mask if an upstream with the same ID already exists.
    for (const auto& curU : currentUpstreams) {
      if (curU.id == item.id && !curU.credMask.isEmpty()) {
        item.credMask = curU.credMask;
        item.latencyMs = curU.latencyMs;
        item.health = curU.health;
        break;
      }
    }
    out.upstreams.push_back(std::move(item));
  }

  for (const auto& r : parsed.policy->routes) {
    AgentRouteItem item = makeStudioAgentFromPolicyRoute(r);
    for (const auto& curA : currentAgents) {
      if (curA.id == item.id) {
        item.attachMode = curA.attachMode;
        item.backupSha = curA.backupSha;
        item.configPath = curA.configPath;
        item.enterpriseRestricted = curA.enterpriseRestricted;
        break;
      }
    }
    out.agents.push_back(std::move(item));
  }

  // Step 2c: Build human-readable semantic policy Diff.
  if (out.noCrossTierFailover != currentNoCrossTierFailover) {
    out.diffs.push_back(TeamPackDiffEntry{
        QStringLiteral("change"),
        QStringLiteral("~ global.no_cross_tier_failover: %1 → %2")
            .arg(currentNoCrossTierFailover ? QStringLiteral("true")
                                            : QStringLiteral("false"),
                 out.noCrossTierFailover ? QStringLiteral("true")
                                         : QStringLiteral("false"))});
  } else {
    out.diffs.push_back(TeamPackDiffEntry{
        QStringLiteral("info"),
        QStringLiteral("= global.no_cross_tier_failover = %1")
            .arg(out.noCrossTierFailover ? QStringLiteral("true")
                                         : QStringLiteral("false"))});
  }

  if (out.auditOnly != currentAuditOnly) {
    out.diffs.push_back(TeamPackDiffEntry{
        QStringLiteral("change"),
        QStringLiteral("~ global.audit_only: %1 → %2")
            .arg(currentAuditOnly ? QStringLiteral("true") : QStringLiteral("false"),
                 out.auditOnly ? QStringLiteral("true") : QStringLiteral("false"))});
  }

  QSet<QString> curUpIds;
  for (const auto& cu : currentUpstreams) {
    curUpIds.insert(cu.id);
  }
  QSet<QString> nextUpIds;
  for (const auto& nu : out.upstreams) {
    nextUpIds.insert(nu.id);
    if (!curUpIds.contains(nu.id)) {
      out.diffs.push_back(TeamPackDiffEntry{
          QStringLiteral("add"),
          QStringLiteral("+ upstream[%1]: %2 (%3:%4)")
              .arg(nu.id, trustTierCode(nu.tier), nu.host)
              .arg(nu.port)});
    } else {
      for (const auto& cu : currentUpstreams) {
        if (cu.id == nu.id &&
            (cu.tier != nu.tier || cu.weight != nu.weight || cu.host != nu.host ||
             cu.port != nu.port)) {
          out.diffs.push_back(TeamPackDiffEntry{
              QStringLiteral("change"),
              QStringLiteral("~ upstream[%1]: %2/%3:%4 (w=%5) → %6/%7:%8 (w=%9)")
                  .arg(nu.id, trustTierCode(cu.tier), cu.host)
                  .arg(cu.port)
                  .arg(cu.weight)
                  .arg(trustTierCode(nu.tier), nu.host)
                  .arg(nu.port)
                  .arg(nu.weight)});
          break;
        }
      }
    }
  }
  for (const auto& cu : currentUpstreams) {
    if (!nextUpIds.contains(cu.id)) {
      out.diffs.push_back(TeamPackDiffEntry{
          QStringLiteral("remove"),
          QStringLiteral("- upstream[%1] (%2)").arg(cu.id, trustTierCode(cu.tier))});
    }
  }

  for (const auto& na : out.agents) {
    const AgentRouteItem* existing = nullptr;
    for (const auto& ca : currentAgents) {
      if (ca.id == na.id) {
        existing = &ca;
        break;
      }
    }
    if (existing == nullptr) {
      out.diffs.push_back(TeamPackDiffEntry{
          QStringLiteral("add"),
          QStringLiteral("+ route[%1]: default_upstream=%2, confidential_min_tier=%3")
              .arg(na.id, na.defaultUpstream, na.confidentialMinTier)});
    } else {
      if (existing->defaultUpstream != na.defaultUpstream) {
        out.diffs.push_back(TeamPackDiffEntry{
            QStringLiteral("change"),
            QStringLiteral("~ route[%1].default_upstream: %2 → %3")
                .arg(na.id, existing->defaultUpstream, na.defaultUpstream)});
      }
      if (existing->confidentialMinTier != na.confidentialMinTier) {
        out.diffs.push_back(TeamPackDiffEntry{
            QStringLiteral("change"),
            QStringLiteral("~ route[%1].confidential_min_tier: %2 → %3")
                .arg(na.id, existing->confidentialMinTier, na.confidentialMinTier)});
      }
      if (existing->reasoningEffortMax != na.reasoningEffortMax) {
        out.diffs.push_back(TeamPackDiffEntry{
            QStringLiteral("change"),
            QStringLiteral("~ route[%1].reasoning_effort_max: %2 → %3")
                .arg(na.id,
                     existing->reasoningEffortMax.isEmpty()
                         ? QStringLiteral("unlimited")
                         : existing->reasoningEffortMax,
                     na.reasoningEffortMax.isEmpty()
                         ? QStringLiteral("unlimited")
                         : na.reasoningEffortMax)});
      }
      if (existing->overrideModel != na.overrideModel) {
        out.diffs.push_back(TeamPackDiffEntry{
            QStringLiteral("change"),
            QStringLiteral("~ route[%1].override_model: %2 → %3")
                .arg(na.id,
                     existing->overrideModel.isEmpty() ? QStringLiteral("(透传)")
                                                       : existing->overrideModel,
                     na.overrideModel.isEmpty() ? QStringLiteral("(透传)")
                                                : na.overrideModel)});
      }
    }
  }

  out.diffs.push_back(TeamPackDiffEntry{
      QStringLiteral("info"),
      QStringLiteral("✓ 明文凭证数量: 0 项（已通过 Zero-Secret-In-Pack 与 SHA-256 守卫）")});

  // Step 3: Collect reversible hosting Diff previews for recommended agents.
  static const QSet<QString> kHostable = {
      QStringLiteral("claude"),
      QStringLiteral("zcode"),
      QStringLiteral("codex"),
      QStringLiteral("gemini"),
  };
  const QJsonArray recArr =
      root.value(QStringLiteral("recommended_hosting_agents")).toArray();
  for (const QJsonValue& rv : recArr) {
    const QString aid = rv.toString().trimmed().toLower();
    if (!kHostable.contains(aid) || out.recommendedHostingAgents.contains(aid)) {
      continue;
    }
    out.recommendedHostingAgents.append(aid);
    TeamPackHostingItem hi;
    hi.agentId = aid;
    hi.targetPath = defaultAgentConfigPath(aid);
    if (client != nullptr) {
      const HostingPreviewOutcome prev =
          client->previewAgentHosting(aid, /*inspectDriftDiff=*/false);
      hi.previewOk = prev.ok;
      if (prev.ok) {
        hi.targetPath = prev.targetPath;
        hi.originalSha256 = prev.originalSha256;
        hi.proposedSha256 = prev.proposedSha256;
        hi.unifiedDiff = prev.unifiedDiff;
      } else {
        hi.errorMessage = prev.errorMessage;
      }
    }
    out.hostingPreviews.push_back(std::move(hi));
  }

  out.ok = true;
  out.errorCode = QStringLiteral("ok");
  out.note = root.value(QStringLiteral("note")).toString();
  out.sha256 = computedSha;
  out.credentialsIncluded = 0;
  out.policyYaml = yamlText;
  return out;
}

QString buildSampleCleanTeamPackJson(
    const std::vector<UpstreamItem>& baseUpstreams,
    const std::vector<AgentRouteItem>& baseAgents) {
  std::vector<UpstreamItem> ups =
      baseUpstreams.empty() ? defaultDemoUpstreams() : baseUpstreams;
  std::vector<AgentRouteItem> ags =
      baseAgents.empty() ? defaultDemoAgents() : baseAgents;

  // Introduce realistic baseline hardening differences for semantic Diff preview.
  for (auto& a : ags) {
    if (a.id == QLatin1String("codex")) {
      a.reasoningEffortMax = QStringLiteral("high");
    }
    if (a.id == QLatin1String("claude")) {
      a.confidentialMinTier = QStringLiteral("local_private");
    }
  }
  const TeamPackExportResult exported = exportTeamPack(
      QStringLiteral("后端研发组 Q1 统一安全基线 v3（零密钥示例包）"),
      {QStringLiteral("claude"), QStringLiteral("zcode"), QStringLiteral("codex")},
      QStringLiteral("127.0.0.1"),
      3425,
      4,
      /*auditOnly=*/false,
      /*noCrossTierFailover=*/true,
      ups,
      ags);
  return exported.jsonText;
}

QString buildSamplePoisonedTeamPackJson(
    const std::vector<UpstreamItem>& baseUpstreams,
    const std::vector<AgentRouteItem>& baseAgents) {
  const QString cleanJson = buildSampleCleanTeamPackJson(baseUpstreams, baseAgents);
  QJsonObject obj = QJsonDocument::fromJson(cleanJson.toUtf8()).object();
  QJsonObject policy = obj.value(QStringLiteral("policy")).toObject();
  QJsonArray ups = policy.value(QStringLiteral("upstreams")).toArray();
  if (!ups.isEmpty()) {
    const qsizetype idx = ups.size() > 1 ? 1 : 0;
    QJsonObject poisonedUp = ups.at(idx).toObject();
    poisonedUp.insert(
        QStringLiteral("api_key"),
        QStringLiteral("sk-ant-api03-SYNTHETIC_LEAKED_PACK_DEMO_DO_NOT_USE"));
    ups.replace(idx, poisonedUp);
    policy.insert(QStringLiteral("upstreams"), ups);
    obj.insert(QStringLiteral("policy"), policy);
  }
  // Even with a freshly recomputed SHA-256, Zero-Secret-In-Pack MUST still fail closed!
  obj.insert(QStringLiteral("sha256"), computeCanonicalPackSha256(obj));
  return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

}  // namespace lexweir::studio
