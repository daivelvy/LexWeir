#pragma once

#include "core/arena.hpp"
#include "core/lock_free_ring.hpp"
#include "net/proxy_session.hpp"
#include "net/upstream_pool.hpp"
#include "pipeline/context_slimming.hpp"
#include "pipeline/secret_vault.hpp"
#include "pipeline/sse_restorer.hpp"
#include "policy/control_plane_protocol.hpp"
#include "policy/policy_loader.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace lexweir::net {

inline constexpr std::uint8_t kStrippedHeaderAuthorization = 1u << 0;
inline constexpr std::uint8_t kStrippedHeaderXApiKey = 1u << 1;
inline constexpr std::uint8_t kStrippedHeaderXGoogApiKey = 1u << 2;
inline constexpr std::uint8_t kStrippedHeaderAnthropicBeta = 1u << 3;
inline constexpr std::uint8_t kStrippedHeaderAnthropicVersion = 1u << 4;
inline constexpr std::size_t kMaxInlineVaultSlotsPerTrace = 16;

// Fixed-size, trivially copyable zero-plaintext vault slot descriptor carried across
// the lock-free L3 -> L4 SPSC ring. Compile-time locked against any plaintext field.
struct FixedVaultSlotSummary {
  std::array<char, policy::kVaultSlotIdLength> slot_id{};
  std::uint8_t slot_id_len{0};
  policy::VaultDetectorKind detector_kind{policy::VaultDetectorKind::kGenericAssignment};
  policy::VaultCharsetClass charset_class{policy::VaultCharsetClass::kMixed};
  double shannon_entropy{0.0};
  std::array<char, 16> masked_preview{};
  std::uint8_t masked_preview_len{0};
  std::uint32_t original_byte_len{0};
  std::uint32_t occurrences{0};
};

static_assert(std::is_trivially_copyable_v<FixedVaultSlotSummary>,
              "FixedVaultSlotSummary must remain trivially copyable for SPSC ring");
static_assert(!policy::detail::HasPlaintextMember<FixedVaultSlotSummary>,
              "FixedVaultSlotSummary MUST NEVER declare a `plaintext` field.");

struct FixedHoldBackRestorerStats {
  std::uint64_t total_restored{0};
  std::uint64_t anthropic_text_delta_restored{0};
  std::uint64_t anthropic_input_json_delta_restored{0};
  std::uint64_t openai_delta_content_restored{0};
  std::uint64_t openai_function_arguments_restored{0};
  std::uint64_t unknown_placeholders_passthrough{0};
  std::uint64_t holdback_flushes{0};
  std::uint32_t max_hold_bytes_observed{0};
};

struct FixedSessionWipeReceipt {
  bool wiped{false};
  std::uint32_t slots_wiped{0};
  std::uint64_t plaintext_bytes_wiped{0};
  std::uint64_t arena_inline_bytes_wiped{0};
  std::uint64_t spillover_blocks_wiped{0};
  std::int64_t wiped_at_unix_ms{0};
};

struct FixedSlimmingTraceSummary {
  std::uint64_t tokens_before_estimate{0};
  std::uint64_t tokens_after_estimate{0};
  std::uint64_t tokens_saved_log_compactor{0};
  std::uint64_t tokens_saved_ast_folding{0};
  std::uint32_t log_lines_compacted{0};
  std::uint32_t ast_functions_folded{0};
  bool log_compactor_applied{false};
  bool ast_folding_applied{false};
  bool failed_open{false};
  policy::SlimmingFallbackCode fallback_reason{policy::SlimmingFallbackCode::kNone};
};

// Optional L1A redaction & slimming bridge switches for GatewayServer.
// Semantic-lossy AST folding remains strictly Opt-In (default false).
struct RedactionBridgeConfig {
  bool enable_secret_vault{false};
  bool enable_log_compactor{false};
  bool enable_ast_folding{false};
};

static_assert(!RedactionBridgeConfig{}.enable_ast_folding,
              "RedactionBridgeConfig::enable_ast_folding MUST default to false.");

// Fixed-size, trivially copyable redacted traffic event assembled on L3 hot path
// with zero heap allocations and pushed asynchronously to L4 via lock-free ring.
// NEVER stores raw source code, prompt text, API keys, cookies, or PEM private keys.
struct RedactedTraceEvent {
  std::uint64_t seq{0};
  std::int64_t timestamp_unix_ms{0};
  std::uint64_t policy_rev{0};

  // Full RouteDecision observability fields
  bool allowed{true};
  std::uint16_t reject_http_status{0};
  std::array<char, 64> reject_code{};
  bool audit_logged_confidential{false};
  policy::AgentId agent{policy::AgentId::kUnknown};
  policy::WireProto ingress_proto{policy::WireProto::kOpenAiChat};
  policy::WireProto egress_proto{policy::WireProto::kOpenAiChat};
  policy::UpstreamToolMode tool_mode{policy::UpstreamToolMode::kNative};
  policy::UpstreamAuthMode effective_auth_mode{policy::UpstreamAuthMode::kPassthrough};
  bool strip_client_credentials{false};
  std::array<char, 128> stripped_subpath{};
  std::array<char, 128> forwarded_target{};

  // Upstream, trust tier & 429 failover fields
  std::array<char, 64> upstream_id{};
  policy::UpstreamTrustTier trust_tier{policy::UpstreamTrustTier::kPersonalPaid};
  bool failed_over{false};
  bool same_tier_failover{false};
  std::array<char, 64> failover_from_upstream{};
  bool blocked_cross_tier{false};
  std::uint16_t http_status{0};

  // Model & reasoning effort mapping
  std::array<char, 96> model_in{};
  std::array<char, 96> model_out{};
  std::array<char, 24> effort_in{};
  std::array<char, 24> effort_out{};

  // Stripped auth header bitmask (names only), confidential rule & synthetic flag
  std::uint8_t stripped_headers_mask{0};
  policy::ConfidentialRuleKind confidential_rule_kind{
      policy::ConfidentialRuleKind::kNone};
  bool synthetic_self_test{false};

  // Timing & overhead telemetry
  std::uint64_t gateway_overhead_us{0};
  std::uint64_t ttft_ms{0};
  std::uint64_t total_ms{0};

  // SSE / non-streaming usage counters
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t cache_read_tokens{0};
  std::uint64_t total_tokens{0};

  // Request structural block byte counts
  std::uint64_t system_bytes{0};
  std::uint64_t tools_bytes{0};
  std::uint64_t history_bytes{0};
  std::uint64_t current_turn_bytes{0};

  std::uint32_t shimmed_tool_calls{0};

  // MVP 1.2 zero-plaintext SecretVault / HoldBackRestorer / SessionArena wipe /
  // ContextSlimming observability summaries bridged via lock-free SPSC ring.
  std::array<FixedVaultSlotSummary, kMaxInlineVaultSlotsPerTrace> vault_slots{};
  std::uint32_t vault_slots_count{0};
  std::uint32_t vault_slots_total{0};
  std::uint32_t vault_slots_truncated{0};
  FixedHoldBackRestorerStats restorer_stats{};
  FixedSessionWipeReceipt wipe_receipt{};
  FixedSlimmingTraceSummary slimming_summary{};
};

// Zero-heap, noexcept helper populating RedactedTraceEvent's MVP 1.2 zero-plaintext
// redaction, restoration, SessionArena wipe & slimming summaries on the L3 hot path.
void populate_trace_redaction_summary_zero_heap(
    RedactedTraceEvent& ev,
    std::span<const pipeline::SecretSlotSummary> vault_slots,
    const pipeline::RestorerChannelTelemetry& restorer_telemetry,
    const pipeline::SecretWipeReceipt& wipe_receipt,
    const pipeline::ContextSlimmingReport& slimming_report,
    std::int64_t wiped_at_unix_ms = 0) noexcept;

struct GatewayMetricsSnapshot {
  std::uint64_t total_requests{0};
  std::uint64_t protocol_bridged_requests{0};
  std::uint64_t xml_shimmed_tool_calls{0};
  std::uint64_t policy_blocked_requests{0};
  std::uint64_t policy_audited_requests{0};
  std::uint64_t kill_switch_rejected_requests{0};
  std::uint64_t failover_requests{0};
  std::uint64_t upstream_502_errors{0};
  std::uint64_t total_ttft_us{0};
  std::uint64_t total_streamed_bytes{0};
  std::uint64_t gateway_overhead_p99_us{0};
  std::uint64_t dropped_trace_count{0};
};

// Shared-Nothing Multi-Agent Local Streaming Gateway Server (L3).
// - Zero mutexes on the data plane (atomic listener accept + worker-local pools & arenas).
// - Wires L1B AgentRouter & SIGHUP RcuGatewayPolicyManager + L1A ProtocolBridgeHook &
//   PromptToolShimHook (including chained Claude Code -> Gemini Web XML Tool Shim!)
//   + L3 dual-mode HTTP/TLS 1.3 zero-buffering streaming relay.
class GatewayServer {
 public:
  explicit GatewayServer(policy::RcuGatewayPolicyManager& policy_mgr,
                         UpstreamPool::DialCallback custom_dialer = {},
                         int io_timeout_ms = 180000,
                         int keepalive_idle_timeout_ms = 15000,
                         std::size_t trace_queue_capacity = 1024);

  GatewayServer(const GatewayServer&) = delete;
  GatewayServer& operator=(const GatewayServer&) = delete;

  ~GatewayServer();

  // Binds TCP listener on bind_host:bind_port (pass port == 0 for ephemeral
  // port assignment in `lexweir wrap`) and starts Shared-Nothing worker threads.
  [[nodiscard]] bool start_tcp_listener(std::string_view bind_host,
                                        std::uint16_t bind_port,
                                        std::uint32_t worker_count = 1);

  void stop() noexcept;

  [[nodiscard]] std::uint16_t bound_port() const noexcept { return bound_port_; }
  [[nodiscard]] bool is_running() const noexcept {
    return running_.load(std::memory_order_acquire);
  }

  // Lock-free atomic emergency Kill Switch: when active, every new proxied
  // request fails closed with 503 gateway_killed; disabling restores forwarding
  // immediately without restarting listeners or dropping policy snapshots.
  void set_kill_switch(bool active) noexcept {
    kill_switch_active_.store(active, std::memory_order_release);
  }
  [[nodiscard]] bool is_kill_switch_active() const noexcept {
    return kill_switch_active_.load(std::memory_order_acquire);
  }

  // Lock-free per-upstream 429 cooldown tracking (zero mutex, fixed capacity,
  // steady_clock milliseconds).
  [[nodiscard]] static std::int64_t current_steady_ms() noexcept;
  void mark_upstream_cooldown(std::string_view upstream_id,
                              std::uint32_t cooldown_sec,
                              std::int64_t now_steady_ms) noexcept;
  [[nodiscard]] std::int64_t upstream_cooldown_until_ms(
      std::string_view upstream_id) const noexcept;
  void clear_upstream_cooldowns() noexcept;

  // Services an accepted client stream FD through the full L1B -> L1A -> L3 pipeline.
  // Public so zero-network AF_UNIX socketpair E2E tests exercise 100% identical logic.
  void serve_client_connection(int client_fd,
                               UpstreamPool& worker_pool,
                               core::SessionArena& session_arena,
                               core::ChunkArena& chunk_arena) noexcept;

  // Single-producer variant emitting redacted summaries via the dedicated wait-free
  // SPSC ring buffer (zero CAS, zero mutex, zero steady-state heap allocations).
  void serve_client_connection_spsc(int client_fd,
                                    UpstreamPool& worker_pool,
                                    core::SessionArena& session_arena,
                                    core::ChunkArena& chunk_arena) noexcept;

  // Configures optional L1A SecretVault / HoldBackRestorer / ContextSlimmer bridge
  // (call before starting workers; AST folding stays strictly Opt-In).
  void set_redaction_bridge_config(RedactionBridgeConfig config);
  [[nodiscard]] RedactionBridgeConfig redaction_bridge_config() const noexcept;

  [[nodiscard]] GatewayMetricsSnapshot metrics_snapshot() const noexcept;

  // Lock-free redacted trace queue controls (L3 -> L4 asynchronous delivery).
  // Enabled by L4 control plane when attached; overflow drops non-critically
  // without ever blocking L3 request forwarding.
  void set_trace_emission_enabled(bool enabled) noexcept {
    trace_emission_enabled_.store(enabled, std::memory_order_release);
  }
  [[nodiscard]] bool is_trace_emission_enabled() const noexcept {
    return trace_emission_enabled_.load(std::memory_order_acquire);
  }

  // Wait-free single-producer SPSC trace submission (zero heap, zero CAS, zero lock).
  // Returns true when enqueued, false when disabled or ring is full (increments dropped).
  [[nodiscard]] bool emit_spsc_trace_event(RedactedTraceEvent& ev) noexcept;

  [[nodiscard]] bool pop_trace_event(RedactedTraceEvent& out) noexcept;
  [[nodiscard]] std::uint64_t dropped_trace_count() const noexcept;
  [[nodiscard]] std::uint64_t gateway_overhead_p99_us() const noexcept;
  [[nodiscard]] std::size_t spsc_worker_ring_count() const noexcept {
    return worker_spsc_rings_ready_.load(std::memory_order_acquire)
               ? worker_spsc_rings_.size()
               : 0u;
  }

 private:
  static constexpr std::size_t kMaxCooldownSlots = 64;
  static constexpr std::size_t kOverheadSampleWindow = 512;

  struct AtomicCooldownSlot {
    std::atomic<std::uint64_t> id_hash{0};
    std::atomic<std::int64_t> until_steady_ms{0};
  };

  void worker_accept_loop(std::size_t worker_idx) noexcept;
  void serve_client_connection_impl(int client_fd,
                                    UpstreamPool& worker_pool,
                                    core::SessionArena& session_arena,
                                    core::ChunkArena& chunk_arena,
                                    std::optional<std::size_t> spsc_worker_idx,
                                    bool use_primary_spsc) noexcept;
  [[nodiscard]] bool emit_trace_event(
      RedactedTraceEvent& ev,
      std::optional<std::size_t> spsc_worker_idx = std::nullopt,
      bool use_primary_spsc = false) noexcept;

  policy::RcuGatewayPolicyManager& policy_mgr_;
  UpstreamPool::DialCallback custom_dialer_;
  int io_timeout_ms_;
  int keepalive_idle_timeout_ms_;
  std::size_t trace_queue_capacity_{1024};

  std::uint64_t nonce_k0_{0};
  std::uint64_t nonce_k1_{0};

  std::atomic<std::uint8_t> redaction_bridge_flags_{0};
  std::unique_ptr<pipeline::SecretDetectorEngine> secret_detector_engine_;

  std::atomic<int> listen_fd_{-1};
  std::string active_listen_host_{"127.0.0.1"};
  std::uint16_t bound_port_{0};
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> kill_switch_active_{false};
  std::vector<std::thread> workers_{};

  std::array<AtomicCooldownSlot, kMaxCooldownSlots> cooldown_slots_{};
  std::atomic<std::uint64_t> failover_rr_counter_{0};

  std::atomic<std::uint64_t> total_requests_{0};
  std::atomic<std::uint64_t> bridged_requests_{0};
  std::atomic<std::uint64_t> shimmed_tool_calls_{0};
  std::atomic<std::uint64_t> blocked_requests_{0};
  std::atomic<std::uint64_t> policy_audited_requests_{0};
  std::atomic<std::uint64_t> kill_switch_rejected_requests_{0};
  std::atomic<std::uint64_t> failover_requests_{0};
  std::atomic<std::uint64_t> upstream_502_errors_{0};
  std::atomic<std::uint64_t> total_ttft_us_{0};
  std::atomic<std::uint64_t> total_streamed_bytes_{0};

  std::array<std::atomic<std::uint64_t>, kOverheadSampleWindow> overhead_samples_{};
  std::atomic<std::uint64_t> overhead_sample_seq_{0};
  std::atomic<std::uint64_t> trace_seq_{0};
  std::atomic<std::int64_t> last_trace_ts_ms_{0};
  std::atomic<bool> trace_emission_enabled_{false};
  std::atomic<bool> worker_spsc_rings_ready_{false};
  std::vector<std::unique_ptr<core::SpscRingBuffer<RedactedTraceEvent>>>
      worker_spsc_rings_{};
  std::size_t pop_spsc_cursor_{0};
  std::unique_ptr<core::SpscRingBuffer<RedactedTraceEvent>> primary_spsc_queue_;
  std::unique_ptr<core::LockFreeRingBuffer<RedactedTraceEvent>> trace_queue_;
};

}  // namespace lexweir::net
