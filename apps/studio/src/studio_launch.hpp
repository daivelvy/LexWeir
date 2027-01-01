#pragma once

#include <QString>

namespace lexweir::studio {

struct StudioLaunchDecision {
  int exitCode{0};
  bool useMockPersonal{false};
  QString socketPath;
  QString errorMessage;
};

// Pure fail-closed launch guardrail deciding whether Personal · Local may fall
// back to MockControlPlaneClient or MUST attach strictly to a live lexweird UDS.
[[nodiscard]] inline StudioLaunchDecision decidePersonalBackendLaunch(
    bool mockFlag,
    bool requireLiveUdsFlag,
    const QString& socketPath,
    bool socketExists) {
  StudioLaunchDecision dec;
  dec.socketPath = socketPath;

  if (mockFlag && requireLiveUdsFlag) {
    dec.exitCode = 2;
    dec.useMockPersonal = false;
    dec.errorMessage = QStringLiteral(
        "参数冲突：--mock 与 --require-live-uds 互斥，已 fail-closed 退出（禁止静默回退 Mock）");
    return dec;
  }

  if (requireLiveUdsFlag) {
    if (!socketExists) {
      dec.exitCode = 2;
      dec.useMockPersonal = false;
      dec.errorMessage = QStringLiteral(
          "未检测到真实 lexweird UDS Socket（%1）；--require-live-uds 已拒绝静默回退 Mock")
                             .arg(socketPath);
      return dec;
    }
    dec.exitCode = 0;
    dec.useMockPersonal = false;
    return dec;
  }

  dec.exitCode = 0;
  dec.useMockPersonal = mockFlag || !socketExists;
  return dec;
}

}  // namespace lexweir::studio
