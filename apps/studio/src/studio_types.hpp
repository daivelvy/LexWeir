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
  std::vector<UpstreamItem> upstreams;
  std::vector<AgentRouteItem> agents;
  std::vector<FieldPermissionInfo> fieldPermissions;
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
[[nodiscard]] QString trustTierDisplayName(const QString& tierId);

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

}  // namespace lexweir::studio
