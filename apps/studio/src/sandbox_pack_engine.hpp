#pragma once

#include "control_plane_client.hpp"
#include "studio_types.hpp"

#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <utility>
#include <vector>

namespace lexweir::studio {

inline constexpr const char* kSyntheticCanaryMarker =
    "LEXWEIR_SYNTHETIC_CANARY_DO_NOT_USE";
inline constexpr const char* kTeamPackSchemaV1 = "lexweir-team-pack/v1";

// Physical memory scrubbing helper for ephemeral sandbox plaintext buffers.
void scrubQString(QString& text) noexcept;

// -----------------------------------------------------------------------------
// 1. Production X-Ray v1 (Zero-Plaintext Projection)
// -----------------------------------------------------------------------------

// Builds a strictly zero-plaintext QVariantMap for XRayInspectorView.qml from a
// RedactedTrafficItem. Never emits raw prompts, source code, or secret values.
[[nodiscard]] QVariantMap buildProductionXRayViewModel(
    const RedactedTrafficItem& trace);

// Defense-in-depth verification helper asserting a production X-Ray ViewModel
// contains zero plaintext secret tokens, PEM headers, cookies, or raw bodies.
[[nodiscard]] bool productionXRayContainsZeroPlaintext(
    const QVariantMap& xrayVm);

// -----------------------------------------------------------------------------
// 2. Policy Drill Sandbox (In-Memory Synthetic Only — Never Persisted)
// -----------------------------------------------------------------------------

struct SandboxPreset {
  QString key;
  QString label;
  QString description;
  QString defaultTier;
  QString headers;
  QString body;

  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct SandboxVaultMatch {
  QString slot;
  QString kind;
  QString masked;
  QString entropy;
  int byteLength{0};

  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct SandboxSimulationResult {
  QString targetTier;
  QString targetTierCode;
  QString targetTierName;
  bool isConfidential{false};
  QString confidentialRuleKind{QStringLiteral("none")};
  bool blocked{false};
  bool auditLoggedConfidential{false};
  int rejectHttpStatus{0};
  QString rejectCode;
  QString verdictKind{QStringLiteral("pass")};  // pass | warn | block
  QString verdictLabel;
  QStringList strippedHeaders;
  std::vector<SandboxVaultMatch> vaultMatches;
  QString egressHeaderPreview;
  QString egressBodyPreview;
  QString estimatedOverheadText{QStringLiteral("0.11ms")};

  [[nodiscard]] QVariantMap toVariantMap() const;
};

[[nodiscard]] std::vector<SandboxPreset> defaultSandboxPresets();

[[nodiscard]] SandboxSimulationResult evaluateSandboxSimulation(
    const QString& rawHeadersText,
    const QString& rawBodyText,
    const QString& targetTier,
    bool auditOnly);

// -----------------------------------------------------------------------------
// 3. 60-Second Red/Blue Adversarial Self-Test State Machine
// -----------------------------------------------------------------------------

struct GatewayHttpProbeRequest {
  QString host{QStringLiteral("127.0.0.1")};
  int port{3425};
  QString method{QStringLiteral("POST")};
  QString path{QStringLiteral("/v1/chat/completions")};
  std::vector<std::pair<QString, QString>> headers;
  QString body;
  int timeoutMs{2000};
};

struct GatewayHttpProbeResponse {
  bool connected{false};
  int httpStatus{0};
  int latencyMs{0};
  QString body;
  QString errorMessage;
};

using GatewayHttpProbeFn =
    std::function<GatewayHttpProbeResponse(const GatewayHttpProbeRequest&)>;

struct SelfTestStageResult {
  QString id;  // s1 | s2 | s3
  QString title;
  QString description;
  QString status{QStringLiteral("idle")};  // idle | running | pass | warn | fail | blocked
  QString badge{QStringLiteral("待运行")};
  QString detail;
  int latencyMs{-1};
  bool syntheticSelfTest{true};
  QString canaryMarker{QString::fromLatin1(kSyntheticCanaryMarker)};

  [[nodiscard]] QVariantMap toVariantMap() const;
};

// Real loopback-only HTTP/1.1 probe using QTcpSocket (fails closed on non-loopback host).
[[nodiscard]] GatewayHttpProbeResponse executeLoopbackGatewayHttpProbe(
    const GatewayHttpProbeRequest& req);

// Deterministic in-memory gateway probe backed by real L1B evaluate_agent_route
// & is_loopback_request_allowed (used in Mock mode / offline demos).
[[nodiscard]] GatewayHttpProbeResponse executeMockGatewayHttpProbe(
    const GatewayHttpProbeRequest& req,
    const QString& listenHost,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    bool auditOnly,
    bool killSwitchActive);

[[nodiscard]] SelfTestStageResult runSelfTestStage1ConfidentialFence(
    const QString& listenHost,
    int listenPort,
    bool auditOnly,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    const GatewayHttpProbeFn& probeFn,
    RedactedTrafficItem* syntheticTraceOut = nullptr);

[[nodiscard]] SelfTestStageResult runSelfTestStage2HeaderStripAndDnsRebinding(
    const QString& listenHost,
    int listenPort,
    const GatewayHttpProbeFn& probeFn);

[[nodiscard]] SelfTestStageResult runSelfTestStage3UpstreamProbeAndEffortClamp(
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    ControlPlaneClient* client,
    bool& transportErrorOut,
    QString& transportErrorDetailOut);

[[nodiscard]] QString buildSelfTestReceipt(
    const SelfTestStageResult& s1,
    const SelfTestStageResult& s2,
    const SelfTestStageResult& s3,
    quint64 activeRev,
    bool noCrossTierFailover,
    bool auditOnly,
    const std::vector<AgentRouteItem>& agents);

// -----------------------------------------------------------------------------
// 4. Team Configuration Pack (.lexweir-pack) — Zero-Secret Export & 3-Step Import
// -----------------------------------------------------------------------------

struct TeamPackDiffEntry {
  QString kind;  // add | change | remove | info
  QString text;

  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct TeamPackHostingItem {
  QString agentId;
  QString targetPath;
  QString originalSha256;
  QString proposedSha256;
  QString unifiedDiff;
  bool previewOk{false};
  QString errorMessage;

  [[nodiscard]] QVariantMap toVariantMap() const;
};

struct TeamPackExportResult {
  bool ok{false};
  QString jsonText;
  QString sha256;
  int credentialsIncluded{0};
  QStringList recommendedAgents;
  QString errorMessage;
};

struct TeamPackImportPreview {
  bool hasPreview{false};
  bool ok{false};
  QString sourceName;
  QString errorCode;
  QString errorMessage;
  QString note;
  QString sha256;
  int credentialsIncluded{0};
  QString policyYaml;
  QString listenHost{QStringLiteral("127.0.0.1")};
  int listenPort{3425};
  int listenWorkers{4};
  bool auditOnly{false};
  bool noCrossTierFailover{true};
  std::vector<UpstreamItem> upstreams;
  std::vector<AgentRouteItem> agents;
  QStringList recommendedHostingAgents;
  std::vector<TeamPackDiffEntry> diffs;
  std::vector<TeamPackHostingItem> hostingPreviews;

  [[nodiscard]] QVariantMap toVariantMap() const;
};

[[nodiscard]] TeamPackExportResult exportTeamPack(
    const QString& note,
    const QStringList& recommendedAgents,
    const QString& listenHost,
    int listenPort,
    int listenWorkers,
    bool auditOnly,
    bool noCrossTierFailover,
    const std::vector<UpstreamItem>& upstreams,
    const std::vector<AgentRouteItem>& agents,
    const QString& exportedAtUtcOverride = {});

[[nodiscard]] TeamPackImportPreview validateAndPreviewTeamPack(
    const QString& rawJsonText,
    const QString& sourceName,
    bool currentNoCrossTierFailover,
    bool currentAuditOnly,
    const std::vector<UpstreamItem>& currentUpstreams,
    const std::vector<AgentRouteItem>& currentAgents,
    ControlPlaneClient* client);

// Deterministic sample packs for interactive Studio QA & unit tests.
[[nodiscard]] QString buildSampleCleanTeamPackJson(
    const std::vector<UpstreamItem>& baseUpstreams,
    const std::vector<AgentRouteItem>& baseAgents);

[[nodiscard]] QString buildSamplePoisonedTeamPackJson(
    const std::vector<UpstreamItem>& baseUpstreams,
    const std::vector<AgentRouteItem>& baseAgents);

}  // namespace lexweir::studio
