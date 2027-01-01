#include "cli/audit_writer.hpp"

#include "core/secure_zero.hpp"
#include "policy/agent_router.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <spawn.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace lexweir::cli {
namespace {

// Compile-time proof that L2 AuditTrustTier numbering and labels remain 100% locked
// to L1B policy::UpstreamTrustTier without creating any L2 -> L1B reverse include.
static_assert(
    audit::audit_trust_tier_rank(audit::AuditTrustTier::kLocalPrivate) ==
    policy::trust_tier_rank(policy::UpstreamTrustTier::kLocalPrivate));
static_assert(
    audit::audit_trust_tier_rank(audit::AuditTrustTier::kEnterpriseZdr) ==
    policy::trust_tier_rank(policy::UpstreamTrustTier::kEnterpriseZdr));
static_assert(
    audit::audit_trust_tier_rank(audit::AuditTrustTier::kPersonalPaid) ==
    policy::trust_tier_rank(policy::UpstreamTrustTier::kPersonalPaid));
static_assert(
    audit::audit_trust_tier_rank(audit::AuditTrustTier::kWebSessionSidecar) ==
    policy::trust_tier_rank(policy::UpstreamTrustTier::kWebSessionSidecar));

static_assert(
    audit::audit_trust_tier_label(audit::AuditTrustTier::kLocalPrivate) ==
    policy::trust_tier_label(policy::UpstreamTrustTier::kLocalPrivate));
static_assert(
    audit::audit_trust_tier_label(audit::AuditTrustTier::kEnterpriseZdr) ==
    policy::trust_tier_label(policy::UpstreamTrustTier::kEnterpriseZdr));
static_assert(
    audit::audit_trust_tier_label(audit::AuditTrustTier::kPersonalPaid) ==
    policy::trust_tier_label(policy::UpstreamTrustTier::kPersonalPaid));
static_assert(
    audit::audit_trust_tier_label(audit::AuditTrustTier::kWebSessionSidecar) ==
    policy::trust_tier_label(policy::UpstreamTrustTier::kWebSessionSidecar));

constexpr std::size_t kMaxAuditLineBytes = 16384;
constexpr int kMacOsSecItemNotFoundExitCode = 44;

[[nodiscard]] std::string resolve_lexweir_home_data_dir() {
  const char* home = std::getenv("HOME");
  if (home != nullptr && home[0] != '\0') {
    return (std::filesystem::path(home) / ".lexweir").string();
  }
  return (std::filesystem::temp_directory_path() / "lexweir").string();
}

[[nodiscard]] std::string bytes_to_lower_hex(const std::uint8_t* data,
                                             std::size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (std::size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
    out.push_back(kHex[data[i] & 0x0Fu]);
  }
  return out;
}

[[nodiscard]] int hex_nibble(char c) noexcept {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + (c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + (c - 'A');
  }
  return -1;
}

[[nodiscard]] bool decode_32byte_hex_key(std::string_view hex,
                                         ScrubbedAuditKey& out) noexcept {
  out.wipe();
  if (hex.size() != audit::kAuditKeyBytes * 2) {
    return false;
  }
  for (std::size_t i = 0; i < audit::kAuditKeyBytes; ++i) {
    const int hi = hex_nibble(hex[i * 2]);
    const int lo = hex_nibble(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) {
      out.wipe();
      return false;
    }
    out.bytes[i] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  out.loaded = true;
  return true;
}

void json_append_escaped(std::string& out, std::string_view sv) {
  static constexpr char kHex[] = "0123456789abcdef";
  out.push_back('"');
  for (unsigned char ch : sv) {
    switch (ch) {
      case '"':
        out.append("\\\"");
        break;
      case '\\':
        out.append("\\\\");
        break;
      case '\b':
        out.append("\\b");
        break;
      case '\f':
        out.append("\\f");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        if (ch < 0x20) {
          out.append("\\u00");
          out.push_back(kHex[(ch >> 4) & 0x0Fu]);
          out.push_back(kHex[ch & 0x0Fu]);
        } else {
          out.push_back(static_cast<char>(ch));
        }
        break;
    }
  }
  out.push_back('"');
}

[[nodiscard]] std::string generate_random_hex(std::size_t num_bytes) {
  std::vector<std::uint8_t> buf(num_bytes, 0);
  if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1) {
    core::secure_zero(buf.data(), buf.size());
    return {};
  }
  std::string out = bytes_to_lower_hex(buf.data(), buf.size());
  core::secure_zero(buf.data(), buf.size());
  return out;
}

[[nodiscard]] bool ensure_secure_dir_0700(const std::filesystem::path& dir,
                                          std::string& error_out) {
  if (dir.empty()) {
    return true;
  }
  struct stat pre_st {};
  if (::lstat(dir.c_str(), &pre_st) == 0) {
    if (S_ISLNK(pre_st.st_mode) || !S_ISDIR(pre_st.st_mode)) {
      error_out = "directory '" + dir.string() + "' must not be a symlink";
      return false;
    }
  }
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    error_out = "cannot create directory '" + dir.string() + "': " + ec.message();
    return false;
  }
  struct stat st {};
  if (::lstat(dir.c_str(), &st) != 0) {
    error_out = "lstat failed on '" + dir.string() + "': " + std::strerror(errno);
    return false;
  }
  if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
    error_out = "directory '" + dir.string() + "' must not be a symlink";
    return false;
  }
  if (st.st_uid != ::geteuid()) {
    error_out = "directory '" + dir.string() + "' is not owned by current user";
    return false;
  }
  (void)::chmod(dir.c_str(), 0700);
  return true;
}

[[nodiscard]] bool write_atomic_secret_file_0600(const std::string& dest_path,
                                                 std::string_view content,
                                                 std::string& error_out) {
  const std::string suffix = generate_random_hex(8);
  if (suffix.empty()) {
    error_out = "CSPRNG failed generating temp file suffix";
    return false;
  }
  const std::string tmp_path = dest_path + ".tmp." + suffix;
  const int fd = ::open(
      tmp_path.c_str(),
      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
      0600);
  if (fd < 0) {
    error_out = "failed to open exclusive temp file '" + tmp_path +
                "': " + std::strerror(errno);
    return false;
  }
  (void)::fchmod(fd, 0600);

  std::size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      error_out = "failed writing '" + tmp_path + "': " + std::strerror(errno);
      (void)::close(fd);
      (void)::unlink(tmp_path.c_str());
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  (void)::fsync(fd);
  (void)::close(fd);

  struct stat dst_st {};
  if (::lstat(dest_path.c_str(), &dst_st) == 0 && S_ISLNK(dst_st.st_mode)) {
    (void)::unlink(tmp_path.c_str());
    error_out = "refusing to overwrite symlink at '" + dest_path + "'";
    return false;
  }
  if (::rename(tmp_path.c_str(), dest_path.c_str()) != 0) {
    error_out = "failed renaming '" + tmp_path + "' -> '" + dest_path +
                "': " + std::strerror(errno);
    (void)::unlink(tmp_path.c_str());
    return false;
  }
  return true;
}

[[nodiscard]] bool read_audit_key_file_internal(const std::string& path,
                                                ScrubbedAuditKey& key_out,
                                                bool& found_out,
                                                std::string& error_out) {
  found_out = false;
  key_out.wipe();

  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0) {
    if (errno == ENOENT) {
      return true;
    }
    error_out = "lstat failed on audit key '" + path + "': " + std::strerror(errno);
    return false;
  }
  if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
    error_out = "audit key path '" + path + "' must be a regular non-symlink file";
    return false;
  }
  if (st.st_uid != ::geteuid()) {
    error_out = "audit key file '" + path + "' is not owned by current user";
    return false;
  }

  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    error_out = "cannot open audit key file '" + path + "': " + std::strerror(errno);
    return false;
  }
  struct stat fst {};
  if (::fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode)) {
    (void)::close(fd);
    error_out = "audit key file '" + path + "' is not a regular file";
    return false;
  }

  std::string content;
  std::array<char, 256> buf{};
  for (;;) {
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      core::secure_zero(buf.data(), buf.size());
      if (!content.empty()) {
        core::secure_zero(content.data(), content.size());
      }
      (void)::close(fd);
      error_out = "read failed on audit key file '" + path + "': " + std::strerror(errno);
      return false;
    }
    if (n == 0) {
      break;
    }
    content.append(buf.data(), static_cast<std::size_t>(n));
    if (content.size() > 1024) {
      core::secure_zero(buf.data(), buf.size());
      core::secure_zero(content.data(), content.size());
      (void)::close(fd);
      error_out = "audit key file exceeds maximum expected size";
      return false;
    }
  }
  core::secure_zero(buf.data(), buf.size());
  (void)::close(fd);

  while (!content.empty() &&
         (content.back() == '\n' || content.back() == '\r' ||
          content.back() == ' ' || content.back() == '\t')) {
    content.pop_back();
  }

  const bool decoded = decode_32byte_hex_key(content, key_out);
  if (!content.empty()) {
    core::secure_zero(content.data(), content.size());
  }
  if (!decoded) {
    error_out = "corrupt audit key file '" + path + "' (expected 64 hex characters)";
    return false;
  }
  found_out = true;
  return true;
}

#if defined(__APPLE__)
[[nodiscard]] AuditKeychainCommandResult run_macos_security_stdin_cmd(
    std::string_view stdin_script) {
  AuditKeychainCommandResult res;
  int in_pipe[2]{-1, -1};
  int out_pipe[2]{-1, -1};
  if (::pipe(in_pipe) != 0) {
    return res;
  }
  if (::pipe(out_pipe) != 0) {
    (void)::close(in_pipe[0]);
    (void)::close(in_pipe[1]);
    return res;
  }
  (void)::fcntl(in_pipe[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(out_pipe[1], F_SETFD, FD_CLOEXEC);

  posix_spawn_file_actions_t actions{};
  if (posix_spawn_file_actions_init(&actions) != 0) {
    (void)::close(in_pipe[0]);
    (void)::close(in_pipe[1]);
    (void)::close(out_pipe[0]);
    (void)::close(out_pipe[1]);
    return res;
  }
  (void)posix_spawn_file_actions_adddup2(&actions, in_pipe[0], STDIN_FILENO);
  (void)posix_spawn_file_actions_adddup2(&actions, out_pipe[1], STDOUT_FILENO);
  (void)posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  (void)posix_spawn_file_actions_addclose(&actions, in_pipe[0]);
  (void)posix_spawn_file_actions_addclose(&actions, in_pipe[1]);
  (void)posix_spawn_file_actions_addclose(&actions, out_pipe[0]);
  (void)posix_spawn_file_actions_addclose(&actions, out_pipe[1]);

  std::string bin = "/usr/bin/security";
  std::string flag = "-i";
  char* argv_exec[] = {bin.data(), flag.data(), nullptr};

  pid_t pid = -1;
  const int rc = posix_spawn(&pid, bin.c_str(), &actions, nullptr, argv_exec, environ);
  (void)posix_spawn_file_actions_destroy(&actions);
  (void)::close(in_pipe[0]);
  (void)::close(out_pipe[1]);

  if (rc != 0 || pid <= 0) {
    (void)::close(in_pipe[1]);
    (void)::close(out_pipe[0]);
    return res;
  }

  std::size_t off = 0;
  while (off < stdin_script.size()) {
    const ssize_t n = ::write(in_pipe[1], stdin_script.data() + off, stdin_script.size() - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    off += static_cast<std::size_t>(n);
  }
  (void)::close(in_pipe[1]);

  std::string output;
  std::array<char, 256> buf{};
  for (;;) {
    const ssize_t n = ::read(out_pipe[0], buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (n == 0) {
      break;
    }
    output.append(buf.data(), static_cast<std::size_t>(n));
    if (output.size() > 4096) {
      break;
    }
  }
  core::secure_zero(buf.data(), buf.size());
  (void)::close(out_pipe[0]);

  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }

  res.launched = true;
  if (!WIFEXITED(status)) {
    if (!output.empty()) {
      core::secure_zero(output.data(), output.size());
    }
    res.exit_code = -1;
    return res;
  }
  res.exit_code = WEXITSTATUS(status);
  if (res.exit_code != 0) {
    if (!output.empty()) {
      core::secure_zero(output.data(), output.size());
    }
    return res;
  }
  while (!output.empty() &&
         (output.back() == '\n' || output.back() == '\r' ||
          output.back() == ' ' || output.back() == '\t')) {
    output.pop_back();
  }
  res.stdout_text = std::move(output);
  return res;
}
#endif

[[nodiscard]] bool try_load_or_store_macos_keychain_audit_key(
    const AuditKeychainExecutor& exec,
    bool allow_create,
    ScrubbedAuditKey& key_out,
    std::string& error_out) {
  key_out.wipe();
  AuditKeychainCommandResult found = exec(
      "find-generic-password -s lexweir.audit.hmac_key -a default -w\n");
  if (!found.launched) {
    error_out =
        "failed launching /usr/bin/security for macOS Keychain audit key lookup; "
        "refusing to generate or overwrite audit key";
    return false;
  }

  if (found.exit_code == 0) {
    if (decode_32byte_hex_key(found.stdout_text, key_out)) {
      return true;
    }
    error_out =
        "corrupt audit key retrieved from macOS Keychain; "
        "refusing to overwrite existing Keychain entry";
    return false;
  }

  if (found.exit_code != kMacOsSecItemNotFoundExitCode) {
    error_out =
        "macOS Keychain find-generic-password for audit key failed with exit code " +
        std::to_string(found.exit_code) +
        " (expected 44/errSecItemNotFound); refusing to overwrite or fall back silently";
    return false;
  }

  if (!allow_create) {
    error_out = "audit HMAC key not found in macOS Keychain (read-only verify mode)";
    return false;
  }

  ScrubbedAuditKey fresh;
  if (RAND_bytes(fresh.bytes.data(), static_cast<int>(fresh.bytes.size())) != 1) {
    error_out = "OpenSSL RAND_bytes failed generating audit HMAC key";
    return false;
  }
  fresh.loaded = true;

  std::string hex_key = bytes_to_lower_hex(fresh.bytes.data(), fresh.bytes.size());
  std::string script;
  script.reserve(80 + hex_key.size());
  script.append("add-generic-password -s lexweir.audit.hmac_key -a default -w ");
  script.append(hex_key);
  script.push_back('\n');

  AuditKeychainCommandResult added = exec(script);
  core::secure_zero(hex_key.data(), hex_key.size());
  core::secure_zero(script.data(), script.size());

  if (!added.launched || added.exit_code != 0) {
    fresh.wipe();
    error_out =
        "macOS Keychain add-generic-password for audit key failed (launched=" +
        std::string(added.launched ? "true" : "false") +
        ", exit=" + std::to_string(added.exit_code) + ")";
    return false;
  }

  key_out = std::move(fresh);
  return true;
}

// Streams an open regular file descriptor through L2 AuditChainStreamVerifier in O(1) RAM.
[[nodiscard]] bool stream_verify_audit_fd(int fd,
                                          std::span<const std::uint8_t> audit_key,
                                          audit::AuditChainVerifyResult& result_out,
                                          std::string& io_error_out) {
  audit::AuditChainStreamVerifier verifier(audit_key);
  if (verifier.has_failed()) {
    result_out = verifier.finish();
    return true;
  }

  std::array<char, 65536> buf{};
  std::string pending_line;
  pending_line.reserve(1024);
  bool line_too_long = false;

  for (;;) {
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      io_error_out = std::string("read failed on audit log: ") + std::strerror(errno);
      return false;
    }
    if (n == 0) {
      break;
    }

    std::size_t pos = 0;
    const std::size_t len = static_cast<std::size_t>(n);
    while (pos < len) {
      const char* nl_ptr = static_cast<const char*>(
          std::memchr(buf.data() + pos, '\n', len - pos));
      if (nl_ptr == nullptr) {
        const std::size_t chunk_len = len - pos;
        if (pending_line.size() + chunk_len > kMaxAuditLineBytes) {
          line_too_long = true;
          (void)verifier.verify_line("");
          result_out = verifier.finish();
          result_out.failure_reason = "audit JSONL line exceeds 16KB metadata cap";
          return true;
        }
        pending_line.append(buf.data() + pos, chunk_len);
        pos = len;
      } else {
        const std::size_t chunk_len = static_cast<std::size_t>(nl_ptr - (buf.data() + pos));
        if (pending_line.size() + chunk_len > kMaxAuditLineBytes) {
          line_too_long = true;
          (void)verifier.verify_line("");
          result_out = verifier.finish();
          result_out.failure_reason = "audit JSONL line exceeds 16KB metadata cap";
          return true;
        }
        pending_line.append(buf.data() + pos, chunk_len);
        if (!verifier.verify_line(pending_line)) {
          result_out = verifier.finish();
          return true;
        }
        pending_line.clear();
        pos += chunk_len + 1;
      }
    }
  }

  if (!line_too_long && !pending_line.empty()) {
    (void)verifier.verify_line(pending_line);
  }
  result_out = verifier.finish();
  return true;
}

[[nodiscard]] bool write_all_fd(int fd,
                                std::string_view data,
                                std::string& error_out) {
  std::size_t off = 0;
  while (off < data.size()) {
    const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      error_out = std::string("write failed on audit log: ") + std::strerror(errno);
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  return true;
}

[[nodiscard]] std::string format_verify_json(const AuditVerifyCliResult& res,
                                             std::string_view path) {
  std::string out;
  out.reserve(512);
  out.push_back('{');
  out.append("\"ok\":");
  out.append(res.exit_code == 0 ? "true" : "false");
  out.append(",\"chain_intact\":");
  out.append(res.verify.chain_intact ? "true" : "false");
  out.append(",\"file\":");
  json_append_escaped(out, path);
  if (res.exit_code == 2) {
    out.append(",\"error\":");
    json_append_escaped(out, res.error_message);
  } else {
    out.append(",\"verified_records\":");
    out.append(std::to_string(res.verify.verified_records));
    out.append(",\"first_chain_seq\":");
    out.append(std::to_string(res.verify.first_chain_seq));
    out.append(",\"last_chain_seq\":");
    out.append(std::to_string(res.verify.last_chain_seq));
    out.append(",\"first_entry_hmac_hex\":");
    json_append_escaped(out, res.verify.first_entry_hmac_hex);
    out.append(",\"last_entry_hmac_hex\":");
    json_append_escaped(out, res.verify.last_entry_hmac_hex);
    if (!res.verify.chain_intact) {
      out.append(",\"broken_line_number\":");
      out.append(std::to_string(res.verify.broken_line_number));
      out.append(",\"broken_chain_seq\":");
      out.append(std::to_string(res.verify.broken_chain_seq));
      out.append(",\"failure_code\":");
      json_append_escaped(out, audit::audit_verify_failure_label(res.verify.failure_code));
      out.append(",\"failure_reason\":");
      json_append_escaped(out, res.verify.failure_reason);
      out.append(",\"expected_prev_hmac_hex\":");
      json_append_escaped(out, res.verify.expected_prev_hmac_hex);
      out.append(",\"actual_prev_hmac_hex\":");
      json_append_escaped(out, res.verify.actual_prev_hmac_hex);
      out.append(",\"expected_entry_hmac_hex\":");
      json_append_escaped(out, res.verify.expected_entry_hmac_hex);
      out.append(",\"actual_entry_hmac_hex\":");
      json_append_escaped(out, res.verify.actual_entry_hmac_hex);
    }
  }
  out.push_back('}');
  return out;
}

[[nodiscard]] std::string format_verify_text(const AuditVerifyCliResult& res,
                                             std::string_view path) {
  std::ostringstream oss;
  if (res.exit_code == 2) {
    oss << "[lexweir audit-verify] ERROR: " << res.error_message;
    return oss.str();
  }
  if (res.verify.chain_intact) {
    if (res.verify.verified_records == 0) {
      oss << "[lexweir audit-verify] OK: empty audit chain (verified_records=0, file="
          << path << ")";
    } else {
      oss << "[lexweir audit-verify] OK: chain intact (verified_records="
          << res.verify.verified_records << ", seq=" << res.verify.first_chain_seq
          << ".." << res.verify.last_chain_seq
          << ", first_hmac=" << res.verify.first_entry_hmac_hex
          << ", last_hmac=" << res.verify.last_entry_hmac_hex << ")";
    }
    return oss.str();
  }

  oss << "[lexweir audit-verify] FAIL: audit chain integrity violation\n"
      << "  file:               " << path << "\n"
      << "  line:               " << res.verify.broken_line_number << "\n"
      << "  chain_seq:          " << res.verify.broken_chain_seq << "\n"
      << "  failure_code:       "
      << audit::audit_verify_failure_label(res.verify.failure_code) << "\n"
      << "  reason:             " << res.verify.failure_reason << "\n"
      << "  verified_before:    " << res.verify.verified_records << "\n"
      << "  expected_prev_hmac: " << res.verify.expected_prev_hmac_hex << "\n"
      << "  actual_prev_hmac:   " << res.verify.actual_prev_hmac_hex;
  if (!res.verify.expected_entry_hmac_hex.empty()) {
    oss << "\n  expected_entry_hmac:" << res.verify.expected_entry_hmac_hex;
  }
  if (!res.verify.actual_entry_hmac_hex.empty()) {
    oss << "\n  actual_entry_hmac:  " << res.verify.actual_entry_hmac_hex;
  }
  return oss.str();
}

}  // namespace

std::string resolve_default_audit_jsonl_path() {
  return (std::filesystem::path(resolve_lexweir_home_data_dir()) / "audit.jsonl").string();
}

std::string resolve_default_audit_key_path() {
  return (std::filesystem::path(resolve_lexweir_home_data_dir()) / "audit.key").string();
}

bool load_audit_key_from_file(std::string_view key_file_path,
                              ScrubbedAuditKey& key_out,
                              std::string& error_out) {
  if (key_file_path.empty()) {
    error_out = "audit key file path must not be empty";
    return false;
  }
  bool found = false;
  if (!read_audit_key_file_internal(std::string(key_file_path), key_out, found, error_out)) {
    return false;
  }
  if (!found) {
    error_out = "missing audit key file '" + std::string(key_file_path) + "'";
    return false;
  }
  return true;
}

AuditLogWriter::~AuditLogWriter() { stop(); }

bool AuditLogWriter::load_or_create_audit_key(std::string& error_out) {
  using_system_keychain_ = false;
  audit_key_.wipe();

  if (opts_.key_mode == AuditKeyMode::kInMemoryForTest) {
    audit_key_.bytes = opts_.test_audit_key;
    audit_key_.loaded = true;
    return true;
  }

  if (opts_.key_mode == AuditKeyMode::kSystemKeychainOrLocalFile) {
    if (opts_.keychain_executor_for_test) {
      if (!try_load_or_store_macos_keychain_audit_key(
              opts_.keychain_executor_for_test, true, audit_key_, error_out)) {
        return false;
      }
      using_system_keychain_ = true;
      return true;
    }
#if defined(__APPLE__)
    if (!try_load_or_store_macos_keychain_audit_key(
            run_macos_security_stdin_cmd, true, audit_key_, error_out)) {
      return false;
    }
    using_system_keychain_ = true;
    return true;
#endif
  }

  std::string key_file = opts_.audit_key_file;
  if (key_file.empty()) {
    const std::filesystem::path log_p(opts_.audit_jsonl_path);
    key_file = log_p.has_parent_path()
                   ? (log_p.parent_path() / "audit.key").string()
                   : resolve_default_audit_key_path();
  }
  const std::filesystem::path key_p(key_file);
  if (key_p.has_parent_path() &&
      !ensure_secure_dir_0700(key_p.parent_path(), error_out)) {
    return false;
  }

  bool found = false;
  if (!read_audit_key_file_internal(key_file, audit_key_, found, error_out)) {
    return false;
  }
  if (found) {
    return true;
  }

  ScrubbedAuditKey fresh;
  if (RAND_bytes(fresh.bytes.data(), static_cast<int>(fresh.bytes.size())) != 1) {
    error_out = "OpenSSL RAND_bytes failed generating audit HMAC key";
    return false;
  }
  fresh.loaded = true;

  std::string hex_line = bytes_to_lower_hex(fresh.bytes.data(), fresh.bytes.size());
  hex_line.push_back('\n');
  const bool wrote = write_atomic_secret_file_0600(key_file, hex_line, error_out);
  core::secure_zero(hex_line.data(), hex_line.size());
  if (!wrote) {
    fresh.wipe();
    return false;
  }
  audit_key_ = std::move(fresh);
  return true;
}

bool AuditLogWriter::start(const AuditLogWriterOptions& opts,
                           std::string& error_out) {
  if (running_.load(std::memory_order_acquire)) {
    error_out = "AuditLogWriter is already running";
    return false;
  }
  if (opts.audit_jsonl_path.empty()) {
    error_out = "audit_jsonl_path must not be empty";
    return false;
  }

  opts_ = opts;
  const std::filesystem::path log_path(opts_.audit_jsonl_path);
  if (log_path.has_parent_path() &&
      !ensure_secure_dir_0700(log_path.parent_path(), error_out)) {
    return false;
  }

  // Symlink / regular-file / owner check before opening audit.jsonl
  bool existing_file = false;
  struct stat st {};
  if (::lstat(opts_.audit_jsonl_path.c_str(), &st) == 0) {
    if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
      error_out = "refusing symlink or non-regular audit log path '" +
                  opts_.audit_jsonl_path + "'";
      return false;
    }
    if (st.st_uid != ::geteuid()) {
      error_out = "audit log file '" + opts_.audit_jsonl_path +
                  "' is not owned by current user";
      return false;
    }
    existing_file = true;
  } else if (errno != ENOENT) {
    error_out = "lstat failed on '" + opts_.audit_jsonl_path +
                "': " + std::strerror(errno);
    return false;
  }

  if (!load_or_create_audit_key(error_out)) {
    return false;
  }

  next_seq_ = 1;
  prev_hmac_hex_ = std::string(audit::kGenesisPrevHmacHex);
  last_chain_seq_.store(0, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    last_entry_hmac_hex_.clear();
    last_write_error_.clear();
  }

  // If an existing audit.jsonl is present, verify full chain integrity before
  // appending so restarts seamlessly continue the chain and fail closed on tamper.
  if (existing_file) {
    const int rfd = ::open(opts_.audit_jsonl_path.c_str(),
                           O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (rfd < 0) {
      audit_key_.wipe();
      error_out = "cannot open existing audit log '" + opts_.audit_jsonl_path +
                  "' for startup verification: " + std::strerror(errno);
      return false;
    }
    struct stat rfst {};
    if (::fstat(rfd, &rfst) != 0 || !S_ISREG(rfst.st_mode)) {
      (void)::close(rfd);
      audit_key_.wipe();
      error_out = "existing audit log '" + opts_.audit_jsonl_path +
                  "' is not a regular file";
      return false;
    }

    audit::AuditChainVerifyResult existing_res;
    std::string io_err;
    const bool read_ok =
        stream_verify_audit_fd(rfd, audit_key_.span(), existing_res, io_err);
    (void)::close(rfd);
    if (!read_ok) {
      audit_key_.wipe();
      error_out = io_err;
      return false;
    }
    if (!existing_res.chain_intact) {
      audit_key_.wipe();
      error_out = "refusing to append onto tampered/corrupt audit log '" +
                  opts_.audit_jsonl_path + "' (line " +
                  std::to_string(existing_res.broken_line_number) + ": " +
                  existing_res.failure_reason + ")";
      return false;
    }
    if (existing_res.verified_records > 0) {
      next_seq_ = existing_res.last_chain_seq + 1;
      prev_hmac_hex_ = existing_res.last_entry_hmac_hex;
      last_chain_seq_.store(existing_res.last_chain_seq, std::memory_order_release);
      std::lock_guard<std::mutex> lk(state_mu_);
      last_entry_hmac_hex_ = existing_res.last_entry_hmac_hex;
    }
  }

  const int fd = ::open(
      opts_.audit_jsonl_path.c_str(),
      O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC,
      0600);
  if (fd < 0) {
    audit_key_.wipe();
    error_out = "cannot open audit log '" + opts_.audit_jsonl_path +
                "' for append: " + std::strerror(errno);
    return false;
  }
  struct stat wfst {};
  if (::fstat(fd, &wfst) != 0 || !S_ISREG(wfst.st_mode)) {
    (void)::close(fd);
    audit_key_.wipe();
    error_out = "audit log '" + opts_.audit_jsonl_path + "' is not a regular file";
    return false;
  }
  (void)::fchmod(fd, 0600);

  audit_fd_ = fd;
  stop_requested_.store(false, std::memory_order_release);
  running_.store(true, std::memory_order_release);
  writer_thread_ = std::thread([this]() { writer_loop(); });
  return true;
}

void AuditLogWriter::stop() noexcept {
  if (!running_.exchange(false, std::memory_order_acq_rel)) {
    if (writer_thread_.joinable()) {
      writer_thread_.join();
    }
    if (audit_fd_ >= 0) {
      (void)::close(audit_fd_);
      audit_fd_ = -1;
    }
    audit_key_.wipe();
    return;
  }

  stop_requested_.store(true, std::memory_order_release);
  if (writer_thread_.joinable()) {
    writer_thread_.join();
  }
  if (audit_fd_ >= 0) {
    if (opts_.sync_on_write) {
      (void)::fsync(audit_fd_);
    }
    (void)::close(audit_fd_);
    audit_fd_ = -1;
  }
  audit_key_.wipe();
}

bool AuditLogWriter::enqueue(const audit::AuditDecisionRecord& record) noexcept {
  if (!running_.load(std::memory_order_acquire)) {
    return false;
  }
  if (!ring_.try_push(record)) {
    return false;
  }
  enqueued_count_.fetch_add(1, std::memory_order_release);
  return true;
}

bool AuditLogWriter::flush(std::chrono::milliseconds timeout) {
  const std::uint64_t target = enqueued_count_.load(std::memory_order_acquire);
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (processed_count_.load(std::memory_order_acquire) < target) {
    if (!running_.load(std::memory_order_acquire)) {
      return processed_count_.load(std::memory_order_acquire) >= target;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

std::string AuditLogWriter::last_entry_hmac_hex() const {
  std::lock_guard<std::mutex> lk(state_mu_);
  return last_entry_hmac_hex_;
}

std::string AuditLogWriter::last_write_error() const {
  std::lock_guard<std::mutex> lk(state_mu_);
  return last_write_error_;
}

void AuditLogWriter::persist_record(const audit::AuditDecisionRecord& rec) noexcept {
  try {
    audit::AuditChainEntry entry =
        audit::make_audit_chain_entry(rec, next_seq_, prev_hmac_hex_);

    std::string sign_err;
    if (!audit::sign_audit_chain_entry(
            audit_key_.span(), prev_hmac_hex_, entry, sign_err)) {
      rejected_count_.fetch_add(1, std::memory_order_release);
      std::lock_guard<std::mutex> lk(state_mu_);
      last_write_error_ = "rejected audit record: " + sign_err;
      return;
    }

    const std::string canonical_line = audit::serialize_audit_chain_entry_jsonl(entry);
    std::string wire_line;
    wire_line.reserve(canonical_line.size() + 1);
    wire_line.append(canonical_line);
    wire_line.push_back('\n');

    std::string io_err;
    if (!write_all_fd(audit_fd_, wire_line, io_err)) {
      std::lock_guard<std::mutex> lk(state_mu_);
      last_write_error_ = io_err;
      return;
    }
    if (opts_.sync_on_write) {
      (void)::fsync(audit_fd_);
    }

    prev_hmac_hex_ = entry.entry_hmac_hex;
    ++next_seq_;
    last_chain_seq_.store(entry.chain_seq, std::memory_order_release);
    written_count_.fetch_add(1, std::memory_order_release);
    {
      std::lock_guard<std::mutex> lk(state_mu_);
      last_entry_hmac_hex_ = entry.entry_hmac_hex;
    }

    if (opts_.index_sink) {
      const std::string index_key = audit::format_audit_chain_seq_key(entry.chain_seq);
      std::string sink_err;
      if (!opts_.index_sink(index_key, canonical_line, sink_err)) {
        index_error_count_.fetch_add(1, std::memory_order_release);
        std::lock_guard<std::mutex> lk(state_mu_);
        last_write_error_ = "cf_audit_meta index sink failed: " + sink_err;
      }
    }
  } catch (const std::exception& ex) {
    std::lock_guard<std::mutex> lk(state_mu_);
    last_write_error_ = std::string("unexpected audit writer error: ") + ex.what();
  } catch (...) {
    std::lock_guard<std::mutex> lk(state_mu_);
    last_write_error_ = "unexpected non-standard exception in audit writer";
  }
}

void AuditLogWriter::writer_loop() noexcept {
  for (;;) {
    audit::AuditDecisionRecord rec{};
    bool drained_any = false;
    while (ring_.try_pop(rec)) {
      drained_any = true;
      persist_record(rec);
      processed_count_.fetch_add(1, std::memory_order_release);
    }
    if (stop_requested_.load(std::memory_order_acquire)) {
      // One final drain after observing stop_requested_ so records enqueued
      // prior to stop() are never left behind.
      while (ring_.try_pop(rec)) {
        persist_record(rec);
        processed_count_.fetch_add(1, std::memory_order_release);
      }
      break;
    }
    if (!drained_any) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
}

AuditVerifyCliResult verify_audit_jsonl_file(std::string_view audit_jsonl_path,
                                             const AuditVerifyFileOptions& opts) {
  AuditVerifyCliResult res;
  const auto finalize = [&](int code) -> AuditVerifyCliResult {
    res.exit_code = code;
    res.formatted_output =
        opts.json_output ? format_verify_json(res, audit_jsonl_path)
                         : format_verify_text(res, audit_jsonl_path);
    return res;
  };

  if (audit_jsonl_path.empty()) {
    res.error_message = "audit.jsonl file path must not be empty";
    return finalize(2);
  }
  if (!opts.key_file_path.empty() && opts.use_keychain) {
    res.error_message = "--key-file and --keychain are mutually exclusive";
    return finalize(2);
  }

  // Fail closed on symlink or non-regular audit log targets.
  const std::string log_path_str(audit_jsonl_path);
  struct stat st {};
  if (::lstat(log_path_str.c_str(), &st) != 0) {
    res.error_message = "cannot stat audit log '" + log_path_str +
                        "': " + std::strerror(errno);
    return finalize(2);
  }
  if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
    res.error_message = "refusing symlink or non-regular audit log '" + log_path_str + "'";
    return finalize(2);
  }

  const int fd = ::open(log_path_str.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    res.error_message = "cannot open audit log '" + log_path_str +
                        "': " + std::strerror(errno);
    return finalize(2);
  }
  struct stat fst {};
  if (::fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode)) {
    (void)::close(fd);
    res.error_message = "audit log '" + log_path_str + "' is not a regular file";
    return finalize(2);
  }

  // Resolve K_audit strictly read-only (NEVER creates a missing key file or Keychain entry).
  ScrubbedAuditKey audit_key;
  std::string key_err;
  bool key_loaded = false;

  if (opts.use_in_memory_key) {
    audit_key.bytes = opts.in_memory_key;
    audit_key.loaded = true;
    key_loaded = true;
  } else if (!opts.key_file_path.empty()) {
    key_loaded = load_audit_key_from_file(opts.key_file_path, audit_key, key_err);
  } else if (opts.use_keychain) {
    if (opts.keychain_executor_for_test) {
      key_loaded = try_load_or_store_macos_keychain_audit_key(
          opts.keychain_executor_for_test, false, audit_key, key_err);
    } else {
#if defined(__APPLE__)
      key_loaded = try_load_or_store_macos_keychain_audit_key(
          run_macos_security_stdin_cmd, false, audit_key, key_err);
#else
      key_err = "--keychain is only supported on macOS";
      key_loaded = false;
#endif
    }
  } else {
    const char* env_key = std::getenv("LEXWEIR_AUDIT_KEY_FILE");
    if (env_key != nullptr && env_key[0] != '\0') {
      key_loaded = load_audit_key_from_file(env_key, audit_key, key_err);
    } else {
      std::vector<std::string> candidate_paths;
      const std::filesystem::path log_p(log_path_str);
      if (log_p.has_parent_path()) {
        candidate_paths.push_back((log_p.parent_path() / "audit.key").string());
      }
      const std::string default_key = resolve_default_audit_key_path();
      if (candidate_paths.empty() || candidate_paths.front() != default_key) {
        candidate_paths.push_back(default_key);
      }

      bool hard_error = false;
      for (const auto& cand : candidate_paths) {
        bool found = false;
        if (!read_audit_key_file_internal(cand, audit_key, found, key_err)) {
          hard_error = true;
          break;
        }
        if (found) {
          key_loaded = true;
          break;
        }
      }

      if (!key_loaded && !hard_error && opts.allow_keychain_fallback) {
        if (opts.keychain_executor_for_test) {
          key_loaded = try_load_or_store_macos_keychain_audit_key(
              opts.keychain_executor_for_test, false, audit_key, key_err);
        }
#if defined(__APPLE__)
        else {
          key_loaded = try_load_or_store_macos_keychain_audit_key(
              run_macos_security_stdin_cmd, false, audit_key, key_err);
        }
#endif
      }

      if (!key_loaded && key_err.empty()) {
        key_err = "missing audit key file (checked sibling audit.key and " +
                  default_key + "); pass --key-file <path>";
      }
    }
  }

  if (!key_loaded) {
    (void)::close(fd);
    audit_key.wipe();
    res.error_message = key_err;
    return finalize(2);
  }

  std::string io_err;
  const bool io_ok =
      stream_verify_audit_fd(fd, audit_key.span(), res.verify, io_err);
  (void)::close(fd);
  audit_key.wipe();

  if (!io_ok) {
    res.error_message = io_err;
    return finalize(2);
  }
  return finalize(res.verify.chain_intact ? 0 : 1);
}

int run_audit_verify_cli_command(int argc, char** argv) {
  AuditVerifyFileOptions opts;
  std::string audit_path;

  for (int i = 2; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "-h" || arg == "--help") {
      std::puts(
          "Usage:\n"
          "  lexweir audit-verify <audit.jsonl> [--key-file <path>] [--keychain] [--json]");
      return 0;
    }
    if (arg == "--key-file") {
      if (i + 1 >= argc) {
        std::fputs("[lexweir audit-verify] Error: --key-file requires a path\n", stderr);
        return 2;
      }
      opts.key_file_path = argv[++i];
    } else if (arg == "--keychain") {
      opts.use_keychain = true;
    } else if (arg == "--json") {
      opts.json_output = true;
    } else if (!arg.empty() && arg.front() == '-') {
      std::fprintf(stderr, "[lexweir audit-verify] Error: unknown option '%s'\n", argv[i]);
      return 2;
    } else if (audit_path.empty()) {
      audit_path = argv[i];
    } else {
      std::fprintf(stderr,
                   "[lexweir audit-verify] Error: unexpected extra argument '%s'\n",
                   argv[i]);
      return 2;
    }
  }

  if (audit_path.empty()) {
    std::fputs(
        "[lexweir audit-verify] Error: missing <audit.jsonl> path\n"
        "Usage: lexweir audit-verify <audit.jsonl> [--key-file <path>] [--keychain] [--json]\n",
        stderr);
    return 2;
  }

  const AuditVerifyCliResult res = verify_audit_jsonl_file(audit_path, opts);
  if (opts.json_output) {
    std::fprintf(stdout, "%s\n", res.formatted_output.c_str());
  } else if (res.exit_code == 0) {
    std::fprintf(stdout, "%s\n", res.formatted_output.c_str());
  } else {
    std::fprintf(stderr, "%s\n", res.formatted_output.c_str());
  }
  return res.exit_code;
}

}  // namespace lexweir::cli
