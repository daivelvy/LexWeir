#pragma once

#include "studio_types.hpp"

#include <QString>

namespace lexweir::studio {

// Strict ControlPlane transport abstraction for LexWeir Studio.
// Studio NEVER accesses RocksDB or MongoDB directly — every read, validation,
// atomic SIGHUP publish, Kill Switch toggle, probe, credential write, and
// reversible Agent hosting action flows through this interface.
class ControlPlaneClient {
 public:
  virtual ~ControlPlaneClient() = default;

  [[nodiscard]] virtual StudioMode mode() const noexcept = 0;
  [[nodiscard]] virtual QString transportDescription() const = 0;

  [[nodiscard]] virtual ControlPlaneSnapshot fetchSnapshot() = 0;

  [[nodiscard]] virtual DraftValidationError validateDraft(
      const QString& yamlText) = 0;

  [[nodiscard]] virtual PublishOutcome publishPolicy(
      const QString& yamlText,
      quint64 expectedRev) = 0;

  [[nodiscard]] virtual bool setKillSwitch(bool active,
                                           const QString& reason,
                                           bool& activeOut,
                                           quint64& activeRevOut,
                                           QString& errorOut) = 0;

  [[nodiscard]] virtual ProbeOutcome probeUpstream(const QString& upstreamId,
                                                   int timeoutMs = 2000) = 0;

  // Write-only credential transport: returns maskedPreview only, never plaintext.
  [[nodiscard]] virtual CredentialWriteOutcome putCredential(
      const QString& upstreamId,
      const QString& kind,
      const QString& secret) = 0;

  [[nodiscard]] virtual HostingPreviewOutcome previewAgentHosting(
      const QString& agentId,
      bool inspectDriftDiff = false) = 0;

  [[nodiscard]] virtual HostingActionOutcome applyAgentHosting(
      const QString& agentId,
      bool forceOverwriteDrift = false) = 0;

  [[nodiscard]] virtual HostingActionOutcome restoreAgentHosting(
      const QString& agentId) = 0;

  [[nodiscard]] virtual TrafficListOutcome queryTrafficList(
      const TrafficListQueryFilter& filter = {}) = 0;

  // Optional hook used only by in-memory MockControlPlaneClient to reflect
  // synthetic self-test traces immediately in the production X-Ray drawer.
  virtual void recordSyntheticTraceForMock(const RedactedTrafficItem& /*trace*/) {}
};

}  // namespace lexweir::studio
