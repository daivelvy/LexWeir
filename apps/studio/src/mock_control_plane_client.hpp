#pragma once

#include "control_plane_client.hpp"

#include <QMap>

namespace lexweir::studio {

// Deterministic in-memory ControlPlaneClient supporting both:
//   - StudioMode::kPersonalLocal (simulating local lexweird UDS + RocksDB 4-CF)
//   - StudioMode::kEnterpriseManaged (simulating Enterprise ControlPlane with
//     editable / constrained / locked field governance policies).
class MockControlPlaneClient final : public ControlPlaneClient {
 public:
  explicit MockControlPlaneClient(StudioMode mode = StudioMode::kPersonalLocal);

  [[nodiscard]] StudioMode mode() const noexcept override { return mode_; }
  [[nodiscard]] QString transportDescription() const override;

  [[nodiscard]] ControlPlaneSnapshot fetchSnapshot() override;
  [[nodiscard]] DraftValidationError validateDraft(
      const QString& yamlText) override;
  [[nodiscard]] PublishOutcome publishPolicy(const QString& yamlText,
                                             quint64 expectedRev) override;
  [[nodiscard]] bool setKillSwitch(bool active,
                                   const QString& reason,
                                   bool& activeOut,
                                   quint64& activeRevOut,
                                   QString& errorOut) override;
  [[nodiscard]] ProbeOutcome probeUpstream(const QString& upstreamId,
                                           int timeoutMs = 2000) override;
  [[nodiscard]] CredentialWriteOutcome putCredential(
      const QString& upstreamId,
      const QString& kind,
      const QString& secret) override;
  [[nodiscard]] HostingPreviewOutcome previewAgentHosting(
      const QString& agentId,
      bool inspectDriftDiff = false) override;
  [[nodiscard]] HostingActionOutcome applyAgentHosting(
      const QString& agentId,
      bool forceOverwriteDrift = false) override;
  [[nodiscard]] HostingActionOutcome restoreAgentHosting(
      const QString& agentId) override;
  [[nodiscard]] TrafficQueryOutcome queryTrafficList(
      const TrafficQueryParams& params) override;

  // Deterministic fault injection & trace injection hooks for QtTest & Demo UX.
  void setDisconnected(bool disconnected,
                       QString reason = QStringLiteral("lexweird UDS socket unreachable"));
  void setRejectNextPublish(QString errorCode, int errorLine, QString errorMessage);
  void setTrafficTraces(std::vector<TrafficTraceItem> traces);
  void pushTrafficTrace(TrafficTraceItem trace);
  TrafficTraceItem appendSimulatedTrace();
  void setDroppedTraceCount(quint64 dropped) noexcept { droppedTraceCount_ = dropped; }
  void setGatewayOverheadP99Us(quint64 p99Us) noexcept { gatewayOverheadP99Us_ = p99Us; }
  [[nodiscard]] int publishCallCount() const noexcept { return publishCalls_; }
  [[nodiscard]] QString lastPublishedYaml() const { return lastPublishedYaml_; }

 private:
  [[nodiscard]] std::vector<FieldPermissionInfo> buildFieldPermissions() const;

  StudioMode mode_;
  bool disconnected_{false};
  QString disconnectReason_;
  bool rejectNextPublish_{false};
  QString rejectCode_;
  int rejectLine_{0};
  QString rejectMsg_;

  bool killSwitchActive_{false};
  bool auditOnly_{false};
  bool noCrossTierFailover_{true};
  quint64 activeRev_{14};
  QString listenHost_{QStringLiteral("127.0.0.1")};
  int listenPort_{3425};

  std::vector<UpstreamItem> upstreams_;
  std::vector<AgentRouteItem> agents_;
  std::vector<TrafficTraceItem> trafficTraces_;
  quint64 nextTrafficSeq_{9843};
  quint64 gatewayOverheadP99Us_{140};
  quint64 droppedTraceCount_{0};
  QMap<QString, QString> credentialMasks_;
  int publishCalls_{0};
  QString lastPublishedYaml_;
};

}  // namespace lexweir::studio
