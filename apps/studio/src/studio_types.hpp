#pragma once

#include "policy/control_plane_protocol.hpp"

#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <cstdint>
#include <string>
#include <vector>

namespace lexweir::studio {

enum class StudioMode {
  kPersonalLocal = 0,
  kEnterpriseManaged = 1,
};

struct UpstreamItem {
  QString id;
  QString tier{"personal_paid"};
  QString plugin;
  QString host{"api.example.com"};
  int port{443};
  bool tls{true};
  QString basePathPrefix{"/v1"};
  QString protocol{"openai_chat"};
  QString toolMode{"native"};
  QString authMode{"replace"};
  QString credMask{"未配置"};
  int weight{100};
  int cooldownSec{60};
  bool enabled{true};
  QString health{"ok"};  // "ok" | "warn" | "err"
  int latencyMs{-1};     // <0 means "--"
  bool inCooldown{false};
  qint64 cooldownRemainingMs{0};
  bool enterpriseOwned{false};
  QString errorMsg;

  [[nodiscard]] QVariantMap toVariantMap(bool enterpriseMode) const;
};

struct AgentRouteItem {
  QString id;    // zcode | claude | codex | gemini | default
  QString name;
  QString icon;
  QString defaultUpstream;
  QStringList allowedTiers;
  QString confidentialMinTier{"enterprise_zdr"};
  QString overrideModel;
  QString reasoningOverrideModel;
  QString reasoningModelSuffix;
  QString reasoningEffortMax;
  QString attachMode{"unattached"};  // wrap | managed | drift | unattached
  QString configPath;
  QString backupSha;
  bool enterpriseRestricted{false};

  [[nodiscard]] QVariantMap toVariantMap(const QString& listenHost,
                                         int listenPort,
                                         bool enterpriseMode,
                                         bool isDangling,
                                         const QString& upstreamTier) const;
};

struct FieldPermissionInfo {
  QString fieldPath;
  lexweir::policy::FieldPermissionLevel level{
      lexweir::policy::FieldPermissionLevel::kEditable};
  QString constraintSummary;
  QString lockedBy;
  QString reason;

  [[nodiscard]] QString levelLabel() const;
  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct LiveRoutePreview {
  QString normalModel;
  QString reasoningModel;
  QString effectiveEffort;
  QString effortNote;
  bool effortClamped{false};

  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct ControlPlaneSnapshot {
  bool connected{false};
  bool gatewayRunning{false};
  bool killSwitchActive{false};
  bool auditOnly{false};
  bool noCrossTierFailover{true};
  quint64 activeRev{1};
  QString listenHost{"127.0.0.1"};
  int listenPort{3425};
  int listenWorkers{4};
  QString modeLabel;
  QString storageHeadline;
  QString storageEndpoint;
  QString storageDetail;
  QString policyBundleName;
  QString errorMessage;
  quint64 supportedCapabilitiesMask{lexweir::policy::kAllMvp11CapabilitiesMask};
  quint64 gatewayOverheadP99Us{0};
  quint64 droppedTraceCount{0};
  quint64 totalRequests{0};
  quint64 policyBlockedRequests{0};
  quint64 policyAuditedRequests{0};
  std::vector<UpstreamItem> upstreams;
  std::vector<AgentRouteItem> agents;
  std::vector<FieldPermissionInfo> fieldPermissions;
};

// Strictly redacted per-request trace metadata mirroring TrafficTraceSummary (zero plaintext).
struct TrafficTraceItem {
  quint64 seq{0};
  qint64 timestampUnixMs{0};
  quint64 policyRev{0};

  bool allowed{true};
  int rejectHttpStatus{0};
  QString rejectCode;
  bool auditLoggedConfidential{false};
  QString agent{QStringLiteral("default")};
  QString member;
  QString sessionId;

  QString ingressProto{QStringLiteral("openai_chat")};
  QString egressProto{QStringLiteral("openai_chat")};
  QString toolMode{QStringLiteral("native")};
  QString effectiveAuthMode{QStringLiteral("replace")};
  bool stripClientCredentials{false};
  QString strippedSubpath;
  QString forwardedTarget;

  QString upstreamId;
  QString trustTier{QStringLiteral("personal_paid")};
  bool failedOver{false};
  bool sameTierFailover{false};
  QString failoverFromUpstream;
  bool blockedCrossTier{false};
  int httpStatus{200};

  QString modelIn;
  QString modelOut;
  QString effortIn;
  QString effortOut;

  // Header NAMES only; NEVER values or prompt/source plaintext.
  QStringList strippedHeaders;
  QString confidentialRuleKind{QStringLiteral("none")};
  int secretsVaulted{0};
  bool syntheticSelfTest{false};

  quint64 gatewayOverheadUs{0};
  quint64 ttftMs{0};
  quint64 totalMs{0};

  quint64 promptTokens{0};
  quint64 completionTokens{0};
  quint64 reasoningTokens{0};
  quint64 cacheReadTokens{0};
  quint64 totalTokens{0};

  quint64 systemBytes{0};
  quint64 toolsBytes{0};
  quint64 historyBytes{0};
  quint64 currentTurnBytes{0};
  quint32 shimmedToolCalls{0};

  [[nodiscard]] QString statusKind() const;
  [[nodiscard]] int effectiveHttpStatus() const noexcept;
  [[nodiscard]] QString formattedTime() const;
  [[nodiscard]] QString agentDisplayName() const;
  [[nodiscard]] QString confidentialSummary() const;
  [[nodiscard]] QString displayPath() const;
  [[nodiscard]] QVariantMap toVariantMap(bool enterpriseMode) const;
};

struct TrafficQueryParams {
  QString agentFilter{QStringLiteral("all")};
  QString statusFilter{QStringLiteral("all")};  // all|blocked|failover_429|confidential|slow
  bool hideSynthetic{false};
  quint64 afterSeq{0};
  int limit{100};
  quint64 slowThresholdMs{2000};
};

struct TrafficQueryOutcome {
  bool ok{false};
  bool transportError{false};
  QString errorCode;
  QString errorMessage;
  quint64 activeRev{0};
  quint64 totalMatched{0};
  quint64 nextAfterSeq{0};
  bool hasMore{false};
  quint64 droppedTraceCount{0};
  std::vector<TrafficTraceItem> items;
};

struct MetroStation {
  int step{1};
  QString state{QStringLiteral("ok")};  // ok | warn | err | skip
  QString title;
  QString tag;
  QString description;

  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct RemediationAction {
  QString id;
  QString label;
  QString style{QStringLiteral("default")};  // primary | amber | danger | default
  bool enabled{true};
  bool locked{false};
  QString disabledReason;
  QString targetAgentId;
  QString targetUpstreamId;

  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct DraftValidationError {
  bool ok{true};
  QString errorCode{"ok"};
  int errorLine{0};
  QString errorMessage;
  QString offendingAgentId;
  QString offendingUpstreamId;
};

struct PublishOutcome {
  bool ok{false};
  bool transportError{false};
  QString errorCode;
  int errorLine{0};
  QString errorMessage;
  quint64 previousRev{0};
  quint64 publishedRev{0};
  QString offendingAgentId;
  QString offendingUpstreamId;
};

struct ProbeOutcome {
  bool ok{false};
  bool transportError{false};
  bool reachable{false};
  int latencyMs{0};
  int httpStatus{0};
  QString detail;
};

struct CredentialWriteOutcome {
  bool ok{false};
  bool transportError{false};
  QString maskedPreview;
  QString errorMessage;
};

struct HostingPreviewOutcome {
  bool ok{false};
  bool transportError{false};
  QString agentId;
  QString targetPath;
  QString originalSha256;
  QString proposedSha256;
  QString unifiedDiff;
  QString errorMessage;
};

struct HostingActionOutcome {
  bool ok{false};
  bool transportError{false};
  QString agentId;
  QString attachMode;  // managed | wrap | drift | unattached
  QString targetPath;
  QString backupSha;
  QString unifiedDiff;
  QString errorMessage;
};

// Pure helpers shared between ViewModel, IPC clients, and QtTest unit tests.
[[nodiscard]] bool isTierConfidentialCapable(const QString& tierId) noexcept;
[[nodiscard]] int trustTierRank(const QString& tierId) noexcept;
[[nodiscard]] QString trustTierCode(const QString& tierId);
[[nodiscard]] QString trustTierShortCode(const QString& tierId);
[[nodiscard]] QString trustTierDisplayName(const QString& tierId);
[[nodiscard]] QString agentDisplayNameForId(const QString& agentId);
[[nodiscard]] QString formatTrafficTimeMs(qint64 timestampUnixMs);
[[nodiscard]] QString synthesizeTrafficSessionId(const QString& agentId,
                                                 quint64 policyRev,
                                                 qint64 timestampUnixMs);
[[nodiscard]] bool trafficTraceMatchesFilter(const TrafficTraceItem& item,
                                             const TrafficQueryParams& params);
[[nodiscard]] std::vector<MetroStation> buildDecisionMetroMap(
    const TrafficTraceItem& trace);
[[nodiscard]] std::vector<RemediationAction> buildRemediationActions(
    const TrafficTraceItem& trace,
    bool enterpriseMode,
    bool connected,
    bool auditOnly,
    bool auditOnlyLocked,
    bool targetUpstreamLocked);

[[nodiscard]] LiveRoutePreview computeLiveRoutePreview(
    const AgentRouteItem& route,
    const QString& sampleClientModel = QStringLiteral("claude-sonnet-4"),
    const QString& sampleEffort = QStringLiteral("xhigh"));

[[nodiscard]] QString buildAgentEndpointUrl(const QString& agentId,
                                            const QString& listenHost,
                                            int listenPort);
[[nodiscard]] QString buildAgentWrapCommand(const QString& agentId);
[[nodiscard]] QString buildAgentWrapEnvPreview(const QString& agentId,
                                               const QString& listenHost,
                                               int listenPort);
[[nodiscard]] QString defaultAgentConfigPath(const QString& agentId);

[[nodiscard]] DraftValidationError validateStudioDraftLocally(
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents);

[[nodiscard]] QString serializePolicyDraftYaml(
    const QString& listenHost,
    int listenPort,
    bool auditOnly,
    bool noCrossTierFailover,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    int listenWorkers = 4);

[[nodiscard]] std::vector<UpstreamItem> defaultDemoUpstreams();
[[nodiscard]] std::vector<AgentRouteItem> defaultDemoAgents();
[[nodiscard]] std::vector<TrafficTraceItem> defaultDemoTrafficTraces();

}  // namespace lexweir::studio
