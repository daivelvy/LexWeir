#pragma once

#include "control_plane_client.hpp"

#include <QString>

namespace lexweir::studio {

// Real Personal·Local ControlPlaneClient speaking newline-delimited JSON
// over local Unix Domain Socket (`~/.lexweir/ctl.sock` + `0600` `ctl.token`,
// or Windows Named Pipe via QLocalSocket) to `lexweird` / `lexweir serve --control-plane`.
// Zero direct RocksDB access.
class LocalUdsControlPlaneClient final : public ControlPlaneClient {
 public:
  explicit LocalUdsControlPlaneClient(QString socketPath = {},
                                      QString tokenFilePath = {},
                                      int timeoutMs = 2500);

  [[nodiscard]] StudioMode mode() const noexcept override {
    return StudioMode::kPersonalLocal;
  }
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
  [[nodiscard]] TrafficListOutcome queryTrafficList(
      const TrafficListQueryFilter& filter = {}) override;

  [[nodiscard]] static QString resolveDefaultSocketPath();
  [[nodiscard]] static QString resolveDefaultTokenPath(const QString& socketPath);

 private:
  [[nodiscard]] bool sendRequest(const QVariantMap& payload,
                                 QVariantMap& responseOut,
                                 bool& transportErrorOut,
                                 QString& errorOut) const;
  [[nodiscard]] QString loadSessionToken() const;

  QString socketPath_;
  QString tokenFilePath_;
  int timeoutMs_;
};

}  // namespace lexweir::studio
