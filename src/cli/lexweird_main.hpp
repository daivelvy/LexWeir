#pragma once

namespace lexweir::cli {

// Entrypoint for standalone `lexweird` personal control-plane daemon
// (single-writer RocksDB 4-CF storage + UDS IPC + optional embedded GatewayServer).
[[nodiscard]] int run_lexweird_main(int argc, char** argv);

}  // namespace lexweir::cli
