#include "cli/control_plane_store.hpp"

#include "core/secure_zero.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <rocksdb/compaction_filter.h>
#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <simdjson.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <spawn.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace lexweir::cli {
namespace {

static constexpr std::string_view kActivePolicyYamlKey = "policy:active:yaml";
static constexpr std::string_view kActivePolicyRevKey = "policy:active:rev";
static constexpr std::string_view kCredKeyPrefix = "cred:";
static constexpr std::string_view kAgentBackupKeyPrefix = "agent_backup:";

[[nodiscard]] std::int64_t current_unix_ms() noexcept {
  const auto now = std::chrono::system_clock::now();
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             now.time_since_epoch())
      .count();
}

[[nodiscard]] std::string bytes_to_hex(const std::uint8_t* data, std::size_t len) {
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

[[nodiscard]] bool hex_to_bytes(std::string_view hex, std::vector<std::uint8_t>& out) {
  if ((hex.size() % 2) != 0) {
    return false;
  }
  out.clear();
  out.reserve(hex.size() / 2);
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int hi = hex_nibble(hex[i]);
    const int lo = hex_nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      out.clear();
      return false;
    }
    out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return true;
}

void json_append_escaped(std::string& out, std::string_view sv) {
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
          char esc[8]{};
          std::snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(ch));
          out.append(esc);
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
  std::string out = bytes_to_hex(buf.data(), buf.size());
  core::secure_zero(buf.data(), buf.size());
  return out;
}

[[nodiscard]] bool ensure_secure_dir_0700(const std::filesystem::path& dir,
                                          std::string& error_out) {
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

[[nodiscard]] bool read_secret_file_checked(const std::string& path,
                                            ScrubbedSecret& out,
                                            bool& found_out,
                                            std::string& error_out) {
  found_out = false;
  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0) {
    if (errno == ENOENT) {
      return true;
    }
    error_out = "lstat failed on '" + path + "': " + std::strerror(errno);
    return false;
  }
  if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
    error_out = "master key path '" + path + "' must be a regular non-symlink file";
    return false;
  }
  if (st.st_uid != ::geteuid()) {
    error_out = "master key file '" + path + "' is not owned by current user";
    return false;
  }
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    error_out = "cannot open master key file '" + path + "': " + std::strerror(errno);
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
      (void)::close(fd);
      error_out = "read failed on '" + path + "': " + std::strerror(errno);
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
      error_out = "master key file exceeds maximum expected size";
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
  out.value = std::move(content);
  found_out = true;
  return true;
}

#if defined(__APPLE__)
// Runs `/usr/bin/security -i` with stdin pipe (`FD_CLOEXEC`) so zero secrets ever
// appear in process `argv` / `ps aux`, preserving the exact child exit code.
[[nodiscard]] KeychainCommandResult run_macos_security_stdin_cmd(
    std::string_view stdin_script) {
  KeychainCommandResult res;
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
    core::secure_zero(output.data(), output.size());
    res.exit_code = -1;
    return res;
  }
  res.exit_code = WEXITSTATUS(status);
  if (res.exit_code != 0) {
    core::secure_zero(output.data(), output.size());
    return res;
  }
  while (!output.empty() &&
         (output.back() == '\n' || output.back() == '\r' ||
          output.back() == ' ' || output.back() == '\t')) {
    output.pop_back();
  }
  res.stdout_text.value = std::move(output);
  return res;
}
#endif

// Fail-closed macOS Keychain master key protocol:
// - exit 0  => parse existing 256-bit hex key (corrupt value fails closed without overwrite)
// - exit 44 => errSecItemNotFound ONLY => generate fresh 256-bit key and store WITHOUT `-U`
// - any other exit code (Keychain locked, user denied, ACL mismatch, duplicate item)
//   => fail closed with diagnostic error; NEVER generate or overwrite existing key.
static constexpr int kMacOsSecItemNotFoundExitCode = 44;

[[nodiscard]] bool try_load_or_store_macos_keychain_master_key(
    const KeychainCommandExecutor& exec,
    std::array<std::uint8_t, 32>& key_out,
    std::string& error_out) {
  KeychainCommandResult found = exec(
      "find-generic-password -s lexweir.control_plane.master_key -a default -w\n");
  if (!found.launched) {
    error_out =
        "failed launching /usr/bin/security for macOS Keychain lookup; "
        "refusing to generate or overwrite master key";
    return false;
  }

  if (found.exit_code == 0) {
    std::vector<std::uint8_t> raw;
    if (hex_to_bytes(found.stdout_text.value, raw) && raw.size() == 32) {
      std::copy_n(raw.begin(), 32, key_out.begin());
      core::secure_zero(raw.data(), raw.size());
      return true;
    }
    if (!raw.empty()) {
      core::secure_zero(raw.data(), raw.size());
    }
    error_out =
        "corrupt master key retrieved from macOS Keychain; "
        "refusing to overwrite existing Keychain entry";
    return false;
  }

  if (found.exit_code != kMacOsSecItemNotFoundExitCode) {
    error_out =
        "macOS Keychain find-generic-password failed with exit code " +
        std::to_string(found.exit_code) +
        " (expected 44/errSecItemNotFound for first-run creation); "
        "refusing to generate or overwrite master key (unlock Keychain or check ACL)";
    return false;
  }

  // Only on explicit exit 44 (errSecItemNotFound): generate fresh 256-bit key and
  // insert WITHOUT `-U` so an existing item can never be silently overwritten.
  std::array<std::uint8_t, 32> fresh{};
  if (RAND_bytes(fresh.data(), static_cast<int>(fresh.size())) != 1) {
    error_out = "OpenSSL RAND_bytes failed generating master key";
    return false;
  }
  ScrubbedSecret hex_key(bytes_to_hex(fresh.data(), fresh.size()));
  ScrubbedSecret script;
  script.value.reserve(80 + hex_key.value.size());
  script.value.append(
      "add-generic-password -s lexweir.control_plane.master_key -a default -w ");
  script.value.append(hex_key.value);
  script.value.push_back('\n');

  KeychainCommandResult added = exec(script.value);
  if (!added.launched || added.exit_code != 0) {
    core::secure_zero(fresh.data(), fresh.size());
    error_out =
        "macOS Keychain add-generic-password failed (launched=" +
        std::string(added.launched ? "true" : "false") +
        ", exit=" + std::to_string(added.exit_code) +
        "); refusing to overwrite master key or fall back silently";
    return false;
  }

  key_out = fresh;
  core::secure_zero(fresh.data(), fresh.size());
  return true;
}

// Validates credential IDs so RocksDB key prefixes never collide or allow traversal.
[[nodiscard]] bool is_valid_credential_id(std::string_view id) noexcept {
  if (id.empty() || id.size() > 128) {
    return false;
  }
  for (unsigned char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    if (!ok) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool is_valid_credential_kind(std::string_view kind) noexcept {
  return kind == "api_key" || kind == "cookie";
}

// TTL envelope format in cf_cache: 8-byte little-endian expire_at_unix_ms + payload.
[[nodiscard]] std::string encode_ttl_cache_value(std::int64_t expire_at_unix_ms,
                                                 std::string_view payload) {
  std::string out;
  out.resize(8 + payload.size());
  const std::uint64_t ts = static_cast<std::uint64_t>(expire_at_unix_ms);
  for (std::size_t i = 0; i < 8; ++i) {
    out[i] = static_cast<char>((ts >> (i * 8)) & 0xFFu);
  }
  if (!payload.empty()) {
    std::memcpy(out.data() + 8, payload.data(), payload.size());
  }
  return out;
}

[[nodiscard]] bool decode_ttl_cache_value(std::string_view encoded,
                                          std::int64_t& expire_at_unix_ms_out,
                                          std::string_view& payload_out) noexcept {
  if (encoded.size() < 8) {
    return false;
  }
  std::uint64_t ts = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    ts |= static_cast<std::uint64_t>(static_cast<unsigned char>(encoded[i])) << (i * 8);
  }
  expire_at_unix_ms_out = static_cast<std::int64_t>(ts);
  payload_out = encoded.substr(8);
  return true;
}

class CacheTtlCompactionFilter final : public rocksdb::CompactionFilter {
 public:
  const char* Name() const override { return "LexWeirCacheTtlCompactionFilter"; }

  Decision FilterV2(int /*level*/,
                    const rocksdb::Slice& /*key*/,
                    ValueType value_type,
                    const rocksdb::Slice& existing_value,
                    std::string* /*new_value*/,
                    std::string* /*skip_until*/) const override {
    if (value_type != ValueType::kValue) {
      return Decision::kKeep;
    }
    std::int64_t expire_at = 0;
    std::string_view payload;
    if (!decode_ttl_cache_value(
            std::string_view(existing_value.data(), existing_value.size()),
            expire_at,
            payload)) {
      return Decision::kRemove;
    }
    if (expire_at > 0 && current_unix_ms() >= expire_at) {
      return Decision::kRemove;
    }
    return Decision::kKeep;
  }
};

template <typename DbType>
[[nodiscard]] rocksdb::Status open_rocksdb_compat(
    const rocksdb::DBOptions& db_options,
    const std::string& name,
    const std::vector<rocksdb::ColumnFamilyDescriptor>& descriptors,
    std::vector<rocksdb::ColumnFamilyHandle*>* handles,
    std::unique_ptr<DbType>& db_out) {
  if constexpr (requires {
                  DbType::Open(db_options, name, descriptors, handles, &db_out);
                }) {
    return DbType::Open(db_options, name, descriptors, handles, &db_out);
  } else {
    DbType* raw = nullptr;
    const rocksdb::Status st =
        DbType::Open(db_options, name, descriptors, handles, &raw);
    db_out.reset(raw);
    return st;
  }
}

[[nodiscard]] std::string agent_backup_key(policy::AgentId agent) {
  return std::string(kAgentBackupKeyPrefix) +
         std::string(policy::agent_id_label(agent));
}

[[nodiscard]] bool parse_credential_record_json(std::string_view raw_json,
                                                CredentialMetadata& meta_out,
                                                std::string& iv_hex_out,
                                                std::string& ct_hex_out,
                                                std::string& tag_hex_out,
                                                std::string& error_out) {
  simdjson::ondemand::parser parser;
  simdjson::padded_string padded(raw_json.data(), raw_json.size());
  simdjson::ondemand::document doc;
  if (parser.iterate(padded).get(doc) != simdjson::SUCCESS) {
    error_out = "corrupt credential record JSON in cf_config";
    return false;
  }
  simdjson::ondemand::object obj;
  if (doc.get_object().get(obj) != simdjson::SUCCESS) {
    error_out = "credential record is not a JSON object";
    return false;
  }
  std::string_view id_sv;
  std::string_view kind_sv;
  std::string_view mask_sv;
  std::string_view iv_sv;
  std::string_view ct_sv;
  std::string_view tag_sv;
  std::int64_t updated_ms = 0;

  if (obj["id"].get_string().get(id_sv) != simdjson::SUCCESS ||
      obj["kind"].get_string().get(kind_sv) != simdjson::SUCCESS ||
      obj["masked_preview"].get_string().get(mask_sv) != simdjson::SUCCESS ||
      obj["iv_hex"].get_string().get(iv_sv) != simdjson::SUCCESS ||
      obj["ct_hex"].get_string().get(ct_sv) != simdjson::SUCCESS ||
      obj["tag_hex"].get_string().get(tag_sv) != simdjson::SUCCESS) {
    error_out = "credential record missing required fields";
    return false;
  }
  (void)obj["updated_at_ms"].get_int64().get(updated_ms);

  meta_out.id.assign(id_sv);
  meta_out.kind.assign(kind_sv);
  meta_out.masked_preview.assign(mask_sv);
  meta_out.updated_at_ms = updated_ms;
  iv_hex_out.assign(iv_sv);
  ct_hex_out.assign(ct_sv);
  tag_hex_out.assign(tag_sv);
  return true;
}

[[nodiscard]] bool is_token_boundary_before(std::string_view s,
                                            std::size_t pos) noexcept {
  if (pos == 0) {
    return true;
  }
  const unsigned char prev = static_cast<unsigned char>(s[pos - 1]);
  return !(std::isalnum(prev) || prev == '_');
}

[[nodiscard]] std::size_t count_token_chars(std::string_view s,
                                            std::size_t start,
                                            bool uppercase_alnum_only) noexcept {
  std::size_t n = 0;
  while (start + n < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[start + n]);
    const bool ok = uppercase_alnum_only
                        ? ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                        : (std::isalnum(c) || c == '_' || c == '-');
    if (!ok) {
      break;
    }
    ++n;
  }
  return n;
}

[[nodiscard]] bool contains_prefixed_secret_token(std::string_view text,
                                                  std::string_view prefix,
                                                  std::size_t min_suffix_len,
                                                  bool uppercase_alnum_only) noexcept {
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t found = text.find(prefix, pos);
    if (found == std::string_view::npos) {
      return false;
    }
    if (is_token_boundary_before(text, found)) {
      const std::size_t suffix_len =
          count_token_chars(text, found + prefix.size(), uppercase_alnum_only);
      if (suffix_len >= min_suffix_len) {
        return true;
      }
    }
    pos = found + 1;
  }
  return false;
}

[[nodiscard]] bool contains_forbidden_json_key(std::string_view text) noexcept {
  static constexpr std::array<std::string_view, 19> kForbiddenKeys = {
      "messages",
      "prompt",
      "system_prompt",
      "raw_body",
      "request_body",
      "response_body",
      "source_code",
      "content",
      "api_key",
      "cookie",
      "authorization",
      "upstream_bearer_token",
      "plaintext",
      "raw_secret",
      "secret_value",
      "private_key",
      "password",
      "raw_prompt",
      "raw_response",
  };
  auto ascii_low = [](char c) noexcept -> char {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
  };
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '"') {
      continue;
    }
    std::size_t j = i + 1;
    while (j < text.size() && text[j] != '"' && (j - i) <= 32) {
      if (text[j] == '\\') {
        j += 2;
        continue;
      }
      ++j;
    }
    if (j >= text.size() || text[j] != '"') {
      continue;
    }
    std::size_t after = j + 1;
    while (after < text.size() &&
           (text[after] == ' ' || text[after] == '\t' || text[after] == '\r' ||
            text[after] == '\n')) {
      ++after;
    }
    if (after < text.size() && text[after] == ':') {
      const std::string_view key = text.substr(i + 1, j - i - 1);
      for (std::string_view fk : kForbiddenKeys) {
        if (key.size() == fk.size()) {
          bool eq = true;
          for (std::size_t k = 0; k < key.size(); ++k) {
            if (ascii_low(key[k]) != fk[k]) {
              eq = false;
              break;
            }
          }
          if (eq) {
            return true;
          }
        }
      }
    }
    i = j;
  }
  return false;
}

[[nodiscard]] bool is_jwt_b64url_char(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '-';
}

[[nodiscard]] bool contains_plaintext_jwt(std::string_view text) noexcept {
  std::size_t pos = 0;
  while ((pos = text.find("eyJ", pos)) != std::string_view::npos) {
    if (is_token_boundary_before(text, pos)) {
      std::size_t p = pos + 3;
      std::size_t seg1 = 3;
      while (p < text.size() && is_jwt_b64url_char(static_cast<unsigned char>(text[p]))) {
        ++p;
        ++seg1;
      }
      if (seg1 >= 10 && p + 4 < text.size() && text[p] == '.' &&
          text.substr(p + 1, 3) == "eyJ") {
        ++p;
        std::size_t seg2 = 0;
        while (p < text.size() &&
               is_jwt_b64url_char(static_cast<unsigned char>(text[p]))) {
          ++p;
          ++seg2;
        }
        if (seg2 >= 10 && p < text.size() && text[p] == '.') {
          ++p;
          std::size_t seg3 = 0;
          while (p < text.size() &&
                 is_jwt_b64url_char(static_cast<unsigned char>(text[p]))) {
            ++p;
            ++seg3;
          }
          if (seg3 >= 8) {
            return true;
          }
        }
      }
    }
    ++pos;
  }
  return false;
}

[[nodiscard]] bool contains_connection_uri_secret(std::string_view text) noexcept {
  static constexpr std::array<std::string_view, 7> kSchemes = {
      "postgres://",
      "postgresql://",
      "mysql://",
      "redis://",
      "mongodb://",
      "mongodb+srv://",
      "amqp://",
  };
  for (std::string_view scheme : kSchemes) {
    std::size_t pos = 0;
    while ((pos = text.find(scheme, pos)) != std::string_view::npos) {
      const std::size_t auth_start = pos + scheme.size();
      std::size_t end = auth_start;
      while (end < text.size() && text[end] != '"' && text[end] != ' ' &&
             text[end] != '\n' && text[end] != '\r' && text[end] != '\t') {
        ++end;
      }
      const std::string_view rest = text.substr(auth_start, end - auth_start);
      const std::size_t at = rest.find('@');
      if (at != std::string_view::npos) {
        const std::string_view userinfo = rest.substr(0, at);
        const std::size_t colon = userinfo.find(':');
        if (colon != std::string_view::npos) {
          const std::string_view pw = userinfo.substr(colon + 1);
          if (!pw.empty() && pw.rfind("__LEXW_SEC_", 0) != 0 &&
              pw.rfind("[REDACTED", 0) != 0 && pw.rfind("****", 0) != 0) {
            return true;
          }
        }
      }
      pos = auth_start;
    }
  }
  return false;
}

// Inspects JSON string literals to reject:
//   1. Oversized single string values (> 1024B raw prompt/source body)
//   2. Multi-line string bodies (raw '\n'/'\r' or >= 3 escaped "\\n" sequences)
//   3. Any "masked_preview" field violating canonical "****" / "****XXXX" rules
[[nodiscard]] bool inspect_json_strings_for_leaks(std::string_view text,
                                                  std::string& reason_out) {
  static constexpr std::size_t kMaxSingleStringValueBytes = 1024;

  auto ascii_ieq_local = [](std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
      return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      const char ca =
          (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
      const char cb =
          (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
      if (ca != cb) {
        return false;
      }
    }
    return true;
  };

  std::string_view last_key;
  bool expect_value_for_key = false;

  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '"') {
      const std::size_t val_start = i + 1;
      std::size_t j = val_start;
      std::size_t escaped_newlines = 0;
      bool raw_newline = false;
      while (j < text.size() && text[j] != '"') {
        if (text[j] == '\\') {
          if (j + 1 < text.size()) {
            if (text[j + 1] == 'n' || text[j + 1] == 'r') {
              ++escaped_newlines;
            }
            j += 2;
            continue;
          }
          ++j;
          break;
        }
        if (text[j] == '\n' || text[j] == '\r') {
          raw_newline = true;
        }
        ++j;
      }
      if (j >= text.size() || text[j] != '"') {
        break;
      }
      const std::string_view str_val = text.substr(val_start, j - val_start);

      std::size_t after = j + 1;
      while (after < text.size() &&
             (text[after] == ' ' || text[after] == '\t' || text[after] == '\r' ||
              text[after] == '\n')) {
        ++after;
      }
      const bool is_key = (after < text.size() && text[after] == ':');
      if (is_key) {
        last_key = str_val;
        expect_value_for_key = true;
      } else {
        if (str_val.size() > kMaxSingleStringValueBytes) {
          reason_out =
              "plaintext_leak_blocked (redaction_violation): single JSON string field exceeds 1024B metadata cap";
          return false;
        }
        if (raw_newline || escaped_newlines >= 3) {
          reason_out =
              "plaintext_leak_blocked (redaction_violation): multi-line raw body rejected in redacted storage";
          return false;
        }
        if (expect_value_for_key && ascii_ieq_local(last_key, "masked_preview")) {
          std::string unescaped;
          unescaped.reserve(16);
          bool valid_escape = true;
          for (std::size_t u = 0; u < str_val.size() && unescaped.size() <= 16; ++u) {
            if (str_val[u] == '\\') {
              if (u + 1 >= str_val.size()) {
                valid_escape = false;
                break;
              }
              const char esc = str_val[++u];
              if (esc == '"' || esc == '\\' || esc == '/') {
                unescaped.push_back(esc);
              } else {
                // Control-char escapes (\n, \r, \t, \b, \f, \uXXXX) are invalid in masked_preview.
                valid_escape = false;
                break;
              }
            } else {
              unescaped.push_back(str_val[u]);
            }
          }
          if (!valid_escape || !policy::is_valid_masked_preview(unescaped)) {
            reason_out =
                "plaintext_leak_blocked (redaction_violation): invalid masked_preview (must be '****' or '****' + 4 printable ASCII bytes)";
            return false;
          }
        }
        expect_value_for_key = false;
      }
      i = j;
    } else if (c == ',' || c == '{' || c == '}' || c == '[' || c == ']') {
      expect_value_for_key = false;
    }
  }
  return true;
}

[[nodiscard]] bool is_reverse_trace_key_format(std::string_view key) noexcept {
  if (key.size() != 41 || key[20] != ':') {
    return false;
  }
  for (std::size_t i = 0; i < 41; ++i) {
    if (i == 20) {
      continue;
    }
    if (key[i] < '0' || key[i] > '9') {
      return false;
    }
  }
  return true;
}

[[nodiscard]] policy::AgentId parse_trace_agent_label(std::string_view s) noexcept {
  if (s == "zcode") {
    return policy::AgentId::kZCode;
  }
  if (s == "claude") {
    return policy::AgentId::kClaudeCode;
  }
  if (s == "codex") {
    return policy::AgentId::kCodexCli;
  }
  if (s == "gemini") {
    return policy::AgentId::kGeminiCli;
  }
  if (s == "openai_generic" || s == "default") {
    return policy::AgentId::kOpenAiGeneric;
  }
  return policy::AgentId::kUnknown;
}

[[nodiscard]] policy::WireProto parse_trace_wire_proto(std::string_view s) noexcept {
  if (s == "anthropic_messages") {
    return policy::WireProto::kAnthropicMessages;
  }
  if (s == "openai_responses") {
    return policy::WireProto::kOpenAiResponses;
  }
  if (s == "gemini_generate") {
    return policy::WireProto::kGeminiGenerate;
  }
  return policy::WireProto::kOpenAiChat;
}

[[nodiscard]] policy::UpstreamToolMode parse_trace_tool_mode(std::string_view s) noexcept {
  if (s == "xml_shim") {
    return policy::UpstreamToolMode::kXmlShim;
  }
  return policy::UpstreamToolMode::kNative;
}

[[nodiscard]] policy::UpstreamAuthMode parse_trace_auth_mode(std::string_view s) noexcept {
  if (s == "replace") {
    return policy::UpstreamAuthMode::kReplace;
  }
  if (s == "none") {
    return policy::UpstreamAuthMode::kNone;
  }
  return policy::UpstreamAuthMode::kPassthrough;
}

[[nodiscard]] policy::UpstreamTrustTier parse_trace_trust_tier(std::string_view s) noexcept {
  if (s == "local_private" || s == "internal_trusted") {
    return policy::UpstreamTrustTier::kLocalPrivate;
  }
  if (s == "enterprise_zdr") {
    return policy::UpstreamTrustTier::kEnterpriseZdr;
  }
  if (s == "web_session_sidecar") {
    return policy::UpstreamTrustTier::kWebSessionSidecar;
  }
  return policy::UpstreamTrustTier::kPersonalPaid;
}

[[nodiscard]] policy::ConfidentialRuleKind parse_trace_conf_rule_kind(
    std::string_view s) noexcept {
  if (s == "confidential_comment") {
    return policy::ConfidentialRuleKind::kConfidentialCommentTag;
  }
  if (s == "pem_private_key") {
    return policy::ConfidentialRuleKind::kPemPrivateKey;
  }
  if (s == "env_prod") {
    return policy::ConfidentialRuleKind::kEnvProd;
  }
  if (s == "protected_path") {
    return policy::ConfidentialRuleKind::kProtectedPath;
  }
  return policy::ConfidentialRuleKind::kNone;
}

[[nodiscard]] bool matches_traffic_status_filter(
    const policy::TrafficTraceSummary& item,
    policy::TrafficStatusFilter filter,
    std::uint64_t slow_threshold_ms) noexcept {
  switch (filter) {
    case policy::TrafficStatusFilter::kAll:
      return true;
    case policy::TrafficStatusFilter::kBlocked:
      return !item.allowed;
    case policy::TrafficStatusFilter::kFailover429:
      return item.failed_over || item.http_status == 429;
    case policy::TrafficStatusFilter::kConfidential:
      return item.confidential_rule_kind != policy::ConfidentialRuleKind::kNone ||
             item.audit_logged_confidential;
    case policy::TrafficStatusFilter::kSlow:
      return item.total_ms >= slow_threshold_ms || item.ttft_ms >= slow_threshold_ms;
  }
  return true;
}

void accumulate_prompt_breakdown(policy::PromptCompositionBreakdown& dst,
                                 const policy::TrafficTraceSummary& item) noexcept {
  const std::array<std::uint64_t, 4> bytes = {
      item.system_bytes,
      item.tools_bytes,
      item.history_bytes,
      item.current_turn_bytes,
  };
  const std::uint64_t total_b = bytes[0] + bytes[1] + bytes[2] + bytes[3];
  if (total_b == 0) {
    return;
  }
  dst.system_bytes += bytes[0];
  dst.tools_bytes += bytes[1];
  dst.history_bytes += bytes[2];
  dst.current_turn_bytes += bytes[3];

  const std::uint64_t alloc_tokens =
      (item.prompt_tokens > 0) ? item.prompt_tokens : ((total_b + 3ULL) / 4ULL);
  const auto tok_parts = policy::distribute_conserved_u64<4>(bytes, alloc_tokens);
  dst.system_tokens += tok_parts[0];
  dst.tools_tokens += tok_parts[1];
  dst.history_tokens += tok_parts[2];
  dst.current_turn_tokens += tok_parts[3];
}

}  // namespace

policy::ControlPlaneErrorCode validate_redacted_traffic_payload_code(
    std::string_view payload,
    std::string& reason_out) {
  static constexpr std::size_t kMaxRedactedRecordBytes = 16 * 1024;
  if (payload.size() > kMaxRedactedRecordBytes) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted record exceeds 16 KiB metadata cap";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }

  // 1. Reject PEM private key headers unconditionally.
  if (payload.find("-----BEGIN ") != std::string_view::npos &&
      payload.find("PRIVATE KEY-----") != std::string_view::npos) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects PEM private key plaintext";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }

  // 2. Reject plaintext API keys, personal access tokens, JWTs, connection URIs,
  //    Bearer tokens & cookies.
  if (contains_prefixed_secret_token(payload, "sk-ant-", 4, false) ||
      contains_prefixed_secret_token(payload, "sk-", 10, false)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects sk-/sk-ant- plaintext API key";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (contains_prefixed_secret_token(payload, "ghp_", 8, false) ||
      contains_prefixed_secret_token(payload, "gho_", 8, false) ||
      contains_prefixed_secret_token(payload, "ghu_", 8, false) ||
      contains_prefixed_secret_token(payload, "ghs_", 8, false) ||
      contains_prefixed_secret_token(payload, "ghr_", 8, false) ||
      contains_prefixed_secret_token(payload, "github_pat_", 8, false)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects GitHub plaintext token";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (contains_prefixed_secret_token(payload, "AKIA", 12, true) ||
      contains_prefixed_secret_token(payload, "ASIA", 12, true)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects AWS plaintext access key";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (contains_prefixed_secret_token(payload, "AIza", 16, false)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects Google API key plaintext";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (contains_prefixed_secret_token(payload, "xoxb-", 8, false) ||
      contains_prefixed_secret_token(payload, "xoxp-", 8, false) ||
      contains_prefixed_secret_token(payload, "xoxa-", 8, false) ||
      contains_prefixed_secret_token(payload, "xoxr-", 8, false) ||
      contains_prefixed_secret_token(payload, "glpat-", 8, false)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects Slack/GitLab plaintext token";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (contains_plaintext_jwt(payload)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects plaintext JWT token";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (contains_connection_uri_secret(payload)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects plaintext connection URI password";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  {
    std::size_t pos = 0;
    while ((pos = payload.find("Bearer ", pos)) != std::string_view::npos) {
      const std::size_t tok_start = pos + 7;
      std::size_t tok_end = tok_start;
      while (tok_end < payload.size() &&
             payload[tok_end] != '"' && payload[tok_end] != ' ' &&
             payload[tok_end] != '\n' && payload[tok_end] != '\r') {
        ++tok_end;
      }
      const std::string_view tok = payload.substr(tok_start, tok_end - tok_start);
      if (tok.size() >= 12 &&
          tok.rfind("[REDACTED", 0) != 0 &&
          tok.rfind("__LEXW_SEC_", 0) != 0 &&
          tok.rfind("****", 0) != 0) {
        reason_out =
            "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects plaintext Bearer token";
        return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
      }
      pos = tok_start;
    }
  }
  if (payload.find("__Secure-1PSID=") != std::string_view::npos ||
      payload.find("__Secure-1PSIDTS=") != std::string_view::npos ||
      payload.find("OSID=") != std::string_view::npos) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects plaintext session cookie";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }

  // 3. Reject raw prompt/source/secret JSON keys, oversized single-field strings,
  //    multi-line bodies, invalid masked_preview values & raw source-code signatures.
  if (contains_forbidden_json_key(payload)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects raw prompt/source/secret JSON fields";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (!inspect_json_strings_for_leaks(payload, reason_out)) {
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  static constexpr std::array<std::string_view, 6> kRawSourceSignatures = {
      "#include <",
      "#include \"",
      "int main(",
      "fn main(",
      "def main(",
      "SELECT * FROM",
  };
  for (std::string_view sig : kRawSourceSignatures) {
    if (payload.find(sig) != std::string_view::npos) {
      reason_out =
          "plaintext_leak_blocked (redaction_violation): cf_traffic_redacted rejects raw source code payload";
      return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
    }
  }
  return policy::ControlPlaneErrorCode::kOk;
}

bool validate_redacted_traffic_payload(std::string_view payload,
                                       std::string& reason_out) {
  return validate_redacted_traffic_payload_code(payload, reason_out) ==
         policy::ControlPlaneErrorCode::kOk;
}

policy::ControlPlaneErrorCode validate_vault_slot_summary(
    const policy::VaultSlotSummary& slot,
    std::string& reason_out) {
  if (!policy::is_valid_vault_slot_id(slot.slot_id)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): VaultSlotSummary has invalid slot_id (expected __LEXW_SEC_XXXX_)";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (!policy::is_valid_masked_preview(slot.masked_preview, slot.original_byte_len)) {
    reason_out =
        "plaintext_leak_blocked (redaction_violation): VaultSlotSummary masked_preview violates <=8B '****' / >8B '****XXXX' invariant";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  if (validate_redacted_traffic_payload_code(slot.masked_preview, reason_out) !=
      policy::ControlPlaneErrorCode::kOk) {
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  return policy::ControlPlaneErrorCode::kOk;
}

policy::ControlPlaneErrorCode validate_traffic_trace_summary(
    const policy::TrafficTraceSummary& summary,
    std::string& reason_out) {
  for (const auto& slot : summary.vault_slots) {
    const auto slot_code = validate_vault_slot_summary(slot, reason_out);
    if (slot_code != policy::ControlPlaneErrorCode::kOk) {
      return slot_code;
    }
  }
  const std::string trace_json = serialize_traffic_trace_summary_json(summary);
  return validate_redacted_traffic_payload_code(trace_json, reason_out);
}

std::string format_reverse_trace_key(std::int64_t timestamp_unix_ms,
                                     std::uint64_t seq) {
  const std::uint64_t clamped_ts =
      (timestamp_unix_ms > 0) ? static_cast<std::uint64_t>(timestamp_unix_ms) : 0ULL;
  const std::uint64_t rev_ts = std::numeric_limits<std::uint64_t>::max() - clamped_ts;
  const std::uint64_t rev_seq = std::numeric_limits<std::uint64_t>::max() - seq;
  char buf[48]{};
  std::snprintf(buf,
                sizeof(buf),
                "%020llu:%020llu",
                static_cast<unsigned long long>(rev_ts),
                static_cast<unsigned long long>(rev_seq));
  return std::string(buf);
}

std::string serialize_traffic_trace_summary_json(
    const policy::TrafficTraceSummary& s) {
  std::string out;
  out.reserve(768);
  out.append("{\"seq\":");
  out.append(std::to_string(s.seq));
  out.append(",\"timestamp_unix_ms\":");
  out.append(std::to_string(s.timestamp_unix_ms));
  out.append(",\"policy_rev\":");
  out.append(std::to_string(s.policy_rev));
  out.append(",\"allowed\":");
  out.append(s.allowed ? "true" : "false");
  out.append(",\"reject_http_status\":");
  out.append(std::to_string(s.reject_http_status));
  out.append(",\"reject_code\":");
  json_append_escaped(out, s.reject_code);
  out.append(",\"audit_logged_confidential\":");
  out.append(s.audit_logged_confidential ? "true" : "false");
  out.append(",\"agent\":");
  json_append_escaped(out, policy::agent_id_label(s.agent));
  out.append(",\"ingress_proto\":");
  json_append_escaped(out, policy::wire_proto_label(s.ingress_proto));
  out.append(",\"egress_proto\":");
  json_append_escaped(out, policy::wire_proto_label(s.egress_proto));
  out.append(",\"tool_mode\":");
  json_append_escaped(out, policy::tool_mode_label(s.tool_mode));
  out.append(",\"effective_auth_mode\":");
  json_append_escaped(out, policy::auth_mode_label(s.effective_auth_mode));
  out.append(",\"strip_client_credentials\":");
  out.append(s.strip_client_credentials ? "true" : "false");
  out.append(",\"stripped_subpath\":");
  json_append_escaped(out, s.stripped_subpath);
  out.append(",\"forwarded_target\":");
  json_append_escaped(out, s.forwarded_target);
  out.append(",\"upstream_id\":");
  json_append_escaped(out, s.upstream_id);
  out.append(",\"trust_tier\":");
  json_append_escaped(out, policy::trust_tier_label(s.trust_tier));
  out.append(",\"failed_over\":");
  out.append(s.failed_over ? "true" : "false");
  out.append(",\"same_tier_failover\":");
  out.append(s.same_tier_failover ? "true" : "false");
  out.append(",\"failover_from_upstream\":");
  json_append_escaped(out, s.failover_from_upstream);
  out.append(",\"blocked_cross_tier\":");
  out.append(s.blocked_cross_tier ? "true" : "false");
  out.append(",\"http_status\":");
  out.append(std::to_string(s.http_status));
  out.append(",\"model_in\":");
  json_append_escaped(out, s.model_in);
  out.append(",\"model_out\":");
  json_append_escaped(out, s.model_out);
  out.append(",\"effort_in\":");
  json_append_escaped(out, s.effort_in);
  out.append(",\"effort_out\":");
  json_append_escaped(out, s.effort_out);
  out.append(",\"stripped_headers\":[");
  for (std::size_t i = 0; i < s.stripped_headers.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    json_append_escaped(out, s.stripped_headers[i]);
  }
  out.append("],\"confidential_rule_kind\":");
  json_append_escaped(
      out, policy::confidential_rule_kind_label(s.confidential_rule_kind));
  out.append(",\"synthetic_self_test\":");
  out.append(s.synthetic_self_test ? "true" : "false");
  out.append(",\"gateway_overhead_us\":");
  out.append(std::to_string(s.gateway_overhead_us));
  out.append(",\"ttft_ms\":");
  out.append(std::to_string(s.ttft_ms));
  out.append(",\"total_ms\":");
  out.append(std::to_string(s.total_ms));
  out.append(",\"prompt_tokens\":");
  out.append(std::to_string(s.prompt_tokens));
  out.append(",\"completion_tokens\":");
  out.append(std::to_string(s.completion_tokens));
  out.append(",\"reasoning_tokens\":");
  out.append(std::to_string(s.reasoning_tokens));
  out.append(",\"cache_read_tokens\":");
  out.append(std::to_string(s.cache_read_tokens));
  out.append(",\"total_tokens\":");
  out.append(std::to_string(s.total_tokens));
  out.append(",\"system_bytes\":");
  out.append(std::to_string(s.system_bytes));
  out.append(",\"tools_bytes\":");
  out.append(std::to_string(s.tools_bytes));
  out.append(",\"history_bytes\":");
  out.append(std::to_string(s.history_bytes));
  out.append(",\"current_turn_bytes\":");
  out.append(std::to_string(s.current_turn_bytes));
  out.append(",\"shimmed_tool_calls\":");
  out.append(std::to_string(s.shimmed_tool_calls));

  // MVP 1.2 zero-plaintext redaction, restoration, SessionArena wipe & slimming fields
  out.append(",\"vault_slots\":[");
  for (std::size_t i = 0; i < s.vault_slots.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    const auto& slot = s.vault_slots[i];
    out.append("{\"slot_id\":");
    json_append_escaped(out, slot.slot_id);
    out.append(",\"detector_kind\":");
    json_append_escaped(out, policy::vault_detector_kind_label(slot.detector_kind));
    out.append(",\"charset_class\":");
    json_append_escaped(out, policy::vault_charset_class_label(slot.charset_class));
    out.append(",\"shannon_entropy\":");
    char ent_buf[32]{};
    const double safe_ent =
        std::isfinite(slot.shannon_entropy) ? slot.shannon_entropy : 0.0;
    std::snprintf(ent_buf, sizeof(ent_buf), "%.4f", safe_ent);
    out.append(ent_buf);
    out.append(",\"masked_preview\":");
    json_append_escaped(out, slot.masked_preview);
    out.append(",\"original_byte_len\":");
    out.append(std::to_string(slot.original_byte_len));
    out.append(",\"occurrences\":");
    out.append(std::to_string(slot.occurrences));
    out.push_back('}');
  }
  out.append("],\"vault_slots_total\":");
  out.append(std::to_string(
      s.vault_slots_total > 0 ? s.vault_slots_total
                              : static_cast<std::uint32_t>(s.vault_slots.size())));
  out.append(",\"vault_slots_truncated\":");
  out.append(std::to_string(s.vault_slots_truncated));

  out.append(",\"restorer_stats\":{\"total_restored\":");
  out.append(std::to_string(s.restorer_stats.total_restored));
  out.append(",\"anthropic_text_delta_restored\":");
  out.append(std::to_string(s.restorer_stats.anthropic_text_delta_restored));
  out.append(",\"anthropic_input_json_delta_restored\":");
  out.append(std::to_string(s.restorer_stats.anthropic_input_json_delta_restored));
  out.append(",\"openai_delta_content_restored\":");
  out.append(std::to_string(s.restorer_stats.openai_delta_content_restored));
  out.append(",\"openai_function_arguments_restored\":");
  out.append(std::to_string(s.restorer_stats.openai_function_arguments_restored));
  out.append(",\"unknown_placeholders_passthrough\":");
  out.append(std::to_string(s.restorer_stats.unknown_placeholders_passthrough));
  out.append(",\"holdback_flushes\":");
  out.append(std::to_string(s.restorer_stats.holdback_flushes));
  out.append(",\"max_hold_bytes_observed\":");
  out.append(std::to_string(s.restorer_stats.max_hold_bytes_observed));

  out.append("},\"wipe_receipt\":{\"wiped\":");
  out.append(s.wipe_receipt.wiped ? "true" : "false");
  out.append(",\"slots_wiped\":");
  out.append(std::to_string(s.wipe_receipt.slots_wiped));
  out.append(",\"plaintext_bytes_wiped\":");
  out.append(std::to_string(s.wipe_receipt.plaintext_bytes_wiped));
  out.append(",\"arena_inline_bytes_wiped\":");
  out.append(std::to_string(s.wipe_receipt.arena_inline_bytes_wiped));
  out.append(",\"spillover_blocks_wiped\":");
  out.append(std::to_string(s.wipe_receipt.spillover_blocks_wiped));
  out.append(",\"wiped_at_unix_ms\":");
  out.append(std::to_string(s.wipe_receipt.wiped_at_unix_ms));

  out.append("},\"slimming_summary\":{\"tokens_before_estimate\":");
  out.append(std::to_string(s.slimming_summary.tokens_before_estimate));
  out.append(",\"tokens_after_estimate\":");
  out.append(std::to_string(s.slimming_summary.tokens_after_estimate));
  out.append(",\"tokens_saved_log_compactor\":");
  out.append(std::to_string(s.slimming_summary.tokens_saved_log_compactor));
  out.append(",\"tokens_saved_ast_folding\":");
  out.append(std::to_string(s.slimming_summary.tokens_saved_ast_folding));
  out.append(",\"log_lines_compacted\":");
  out.append(std::to_string(s.slimming_summary.log_lines_compacted));
  out.append(",\"ast_functions_folded\":");
  out.append(std::to_string(s.slimming_summary.ast_functions_folded));
  out.append(",\"log_compactor_applied\":");
  out.append(s.slimming_summary.log_compactor_applied ? "true" : "false");
  out.append(",\"ast_folding_applied\":");
  out.append(s.slimming_summary.ast_folding_applied ? "true" : "false");
  out.append(",\"failed_open\":");
  out.append(s.slimming_summary.failed_open ? "true" : "false");
  out.append(",\"fallback_reason\":");
  json_append_escaped(
      out, policy::slimming_fallback_code_label(s.slimming_summary.fallback_reason));
  out.append("}}");
  return out;
}

bool parse_traffic_trace_summary_json(std::string_view raw_json,
                                      policy::TrafficTraceSummary& out,
                                      std::string& error_out) {
  out = policy::TrafficTraceSummary{};
  simdjson::dom::parser parser;
  simdjson::dom::element root;
  if (parser.parse(raw_json).get(root) != simdjson::SUCCESS || !root.is_object()) {
    error_out = "invalid traffic trace JSON";
    return false;
  }
  simdjson::dom::object obj = root.get_object().value();

  std::uint64_t u64_val = 0;
  std::int64_t i64_val = 0;
  bool b_val = false;
  std::string_view sv;

  if (obj["seq"].get_uint64().get(u64_val) != simdjson::SUCCESS || u64_val == 0) {
    error_out = "traffic trace missing positive seq";
    return false;
  }
  out.seq = u64_val;
  if (obj["timestamp_unix_ms"].get_int64().get(i64_val) == simdjson::SUCCESS) {
    out.timestamp_unix_ms = i64_val;
  }
  if (obj["policy_rev"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.policy_rev = u64_val;
  }
  if (obj["allowed"].get_bool().get(b_val) == simdjson::SUCCESS) {
    out.allowed = b_val;
  }
  if (obj["reject_http_status"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.reject_http_status = static_cast<std::uint16_t>(u64_val);
  }
  if (obj["reject_code"].get_string().get(sv) == simdjson::SUCCESS) {
    out.reject_code.assign(sv);
  }
  if (obj["audit_logged_confidential"].get_bool().get(b_val) == simdjson::SUCCESS) {
    out.audit_logged_confidential = b_val;
  }
  if (obj["agent"].get_string().get(sv) == simdjson::SUCCESS) {
    out.agent = parse_trace_agent_label(sv);
  }
  if (obj["ingress_proto"].get_string().get(sv) == simdjson::SUCCESS) {
    out.ingress_proto = parse_trace_wire_proto(sv);
  }
  if (obj["egress_proto"].get_string().get(sv) == simdjson::SUCCESS) {
    out.egress_proto = parse_trace_wire_proto(sv);
  }
  if (obj["tool_mode"].get_string().get(sv) == simdjson::SUCCESS) {
    out.tool_mode = parse_trace_tool_mode(sv);
  }
  if (obj["effective_auth_mode"].get_string().get(sv) == simdjson::SUCCESS) {
    out.effective_auth_mode = parse_trace_auth_mode(sv);
  }
  if (obj["strip_client_credentials"].get_bool().get(b_val) == simdjson::SUCCESS) {
    out.strip_client_credentials = b_val;
  }
  if (obj["stripped_subpath"].get_string().get(sv) == simdjson::SUCCESS) {
    out.stripped_subpath.assign(sv);
  }
  if (obj["forwarded_target"].get_string().get(sv) == simdjson::SUCCESS) {
    out.forwarded_target.assign(sv);
  }
  if (obj["upstream_id"].get_string().get(sv) == simdjson::SUCCESS) {
    out.upstream_id.assign(sv);
  }
  if (obj["trust_tier"].get_string().get(sv) == simdjson::SUCCESS) {
    out.trust_tier = parse_trace_trust_tier(sv);
  }
  if (obj["failed_over"].get_bool().get(b_val) == simdjson::SUCCESS) {
    out.failed_over = b_val;
  }
  if (obj["same_tier_failover"].get_bool().get(b_val) == simdjson::SUCCESS) {
    out.same_tier_failover = b_val;
  }
  if (obj["failover_from_upstream"].get_string().get(sv) == simdjson::SUCCESS) {
    out.failover_from_upstream.assign(sv);
  }
  if (obj["blocked_cross_tier"].get_bool().get(b_val) == simdjson::SUCCESS) {
    out.blocked_cross_tier = b_val;
  }
  if (obj["http_status"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.http_status = static_cast<std::uint16_t>(u64_val);
  }
  if (obj["model_in"].get_string().get(sv) == simdjson::SUCCESS) {
    out.model_in.assign(sv);
  }
  if (obj["model_out"].get_string().get(sv) == simdjson::SUCCESS) {
    out.model_out.assign(sv);
  }
  if (obj["effort_in"].get_string().get(sv) == simdjson::SUCCESS) {
    out.effort_in.assign(sv);
  }
  if (obj["effort_out"].get_string().get(sv) == simdjson::SUCCESS) {
    out.effort_out.assign(sv);
  }
  simdjson::dom::array hdrs_arr;
  if (obj["stripped_headers"].get_array().get(hdrs_arr) == simdjson::SUCCESS) {
    for (simdjson::dom::element h : hdrs_arr) {
      std::string_view hs;
      if (h.get_string().get(hs) == simdjson::SUCCESS) {
        out.stripped_headers.emplace_back(hs);
      }
    }
  }
  if (obj["confidential_rule_kind"].get_string().get(sv) == simdjson::SUCCESS) {
    out.confidential_rule_kind = parse_trace_conf_rule_kind(sv);
  }
  if (obj["synthetic_self_test"].get_bool().get(b_val) == simdjson::SUCCESS) {
    out.synthetic_self_test = b_val;
  }
  if (obj["gateway_overhead_us"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.gateway_overhead_us = u64_val;
  }
  if (obj["ttft_ms"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.ttft_ms = u64_val;
  }
  if (obj["total_ms"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.total_ms = u64_val;
  }
  if (obj["prompt_tokens"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.prompt_tokens = u64_val;
  }
  if (obj["completion_tokens"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.completion_tokens = u64_val;
  }
  if (obj["reasoning_tokens"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.reasoning_tokens = u64_val;
  }
  if (obj["cache_read_tokens"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.cache_read_tokens = u64_val;
  }
  if (obj["total_tokens"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.total_tokens = u64_val;
  }
  if (obj["system_bytes"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.system_bytes = u64_val;
  }
  if (obj["tools_bytes"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.tools_bytes = u64_val;
  }
  if (obj["history_bytes"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.history_bytes = u64_val;
  }
  if (obj["current_turn_bytes"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.current_turn_bytes = u64_val;
  }
  if (obj["shimmed_tool_calls"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.shimmed_tool_calls = static_cast<std::uint32_t>(u64_val);
  }

  // Optional MVP 1.2 fields (absent on legacy MVP 1.1 records -> clean defaults).
  simdjson::dom::array slots_arr;
  if (obj["vault_slots"].get_array().get(slots_arr) == simdjson::SUCCESS) {
    for (simdjson::dom::element el : slots_arr) {
      simdjson::dom::object sobj;
      if (el.get_object().get(sobj) != simdjson::SUCCESS) {
        continue;
      }
      policy::VaultSlotSummary slot{};
      if (sobj["slot_id"].get_string().get(sv) == simdjson::SUCCESS) {
        slot.slot_id.assign(sv);
      }
      if (sobj["detector_kind"].get_string().get(sv) == simdjson::SUCCESS) {
        (void)policy::parse_vault_detector_kind(sv, slot.detector_kind);
      }
      if (sobj["charset_class"].get_string().get(sv) == simdjson::SUCCESS) {
        (void)policy::parse_vault_charset_class(sv, slot.charset_class);
      }
      double dv = 0.0;
      if (sobj["shannon_entropy"].get_double().get(dv) == simdjson::SUCCESS) {
        slot.shannon_entropy = dv;
      }
      if (sobj["masked_preview"].get_string().get(sv) == simdjson::SUCCESS) {
        slot.masked_preview.assign(sv);
      }
      if (sobj["original_byte_len"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
        slot.original_byte_len = static_cast<std::uint32_t>(u64_val);
      }
      if (sobj["occurrences"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
        slot.occurrences = static_cast<std::uint32_t>(u64_val);
      }
      out.vault_slots.push_back(std::move(slot));
    }
  }
  if (obj["vault_slots_total"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.vault_slots_total = static_cast<std::uint32_t>(u64_val);
  } else {
    out.vault_slots_total = static_cast<std::uint32_t>(out.vault_slots.size());
  }
  if (obj["vault_slots_truncated"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
    out.vault_slots_truncated = static_cast<std::uint32_t>(u64_val);
  }

  simdjson::dom::object rest_obj;
  if (obj["restorer_stats"].get_object().get(rest_obj) == simdjson::SUCCESS) {
    if (rest_obj["total_restored"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
      out.restorer_stats.total_restored = u64_val;
    }
    if (rest_obj["anthropic_text_delta_restored"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.restorer_stats.anthropic_text_delta_restored = u64_val;
    }
    if (rest_obj["anthropic_input_json_delta_restored"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.restorer_stats.anthropic_input_json_delta_restored = u64_val;
    }
    if (rest_obj["openai_delta_content_restored"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.restorer_stats.openai_delta_content_restored = u64_val;
    }
    if (rest_obj["openai_function_arguments_restored"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.restorer_stats.openai_function_arguments_restored = u64_val;
    }
    if (rest_obj["unknown_placeholders_passthrough"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.restorer_stats.unknown_placeholders_passthrough = u64_val;
    }
    if (rest_obj["holdback_flushes"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
      out.restorer_stats.holdback_flushes = u64_val;
    }
    if (rest_obj["max_hold_bytes_observed"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.restorer_stats.max_hold_bytes_observed = static_cast<std::uint32_t>(u64_val);
    }
  }

  simdjson::dom::object wipe_obj;
  if (obj["wipe_receipt"].get_object().get(wipe_obj) == simdjson::SUCCESS) {
    if (wipe_obj["wiped"].get_bool().get(b_val) == simdjson::SUCCESS) {
      out.wipe_receipt.wiped = b_val;
    }
    if (wipe_obj["slots_wiped"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
      out.wipe_receipt.slots_wiped = static_cast<std::uint32_t>(u64_val);
    }
    if (wipe_obj["plaintext_bytes_wiped"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.wipe_receipt.plaintext_bytes_wiped = u64_val;
    }
    if (wipe_obj["arena_inline_bytes_wiped"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.wipe_receipt.arena_inline_bytes_wiped = u64_val;
    }
    if (wipe_obj["spillover_blocks_wiped"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.wipe_receipt.spillover_blocks_wiped = u64_val;
    }
    if (wipe_obj["wiped_at_unix_ms"].get_int64().get(i64_val) == simdjson::SUCCESS) {
      out.wipe_receipt.wiped_at_unix_ms = i64_val;
    }
  }

  simdjson::dom::object slim_obj;
  if (obj["slimming_summary"].get_object().get(slim_obj) == simdjson::SUCCESS) {
    if (slim_obj["tokens_before_estimate"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.slimming_summary.tokens_before_estimate = u64_val;
    }
    if (slim_obj["tokens_after_estimate"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.slimming_summary.tokens_after_estimate = u64_val;
    }
    if (slim_obj["tokens_saved_log_compactor"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.slimming_summary.tokens_saved_log_compactor = u64_val;
    }
    if (slim_obj["tokens_saved_ast_folding"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.slimming_summary.tokens_saved_ast_folding = u64_val;
    }
    if (slim_obj["log_lines_compacted"].get_uint64().get(u64_val) == simdjson::SUCCESS) {
      out.slimming_summary.log_lines_compacted = static_cast<std::uint32_t>(u64_val);
    }
    if (slim_obj["ast_functions_folded"].get_uint64().get(u64_val) ==
        simdjson::SUCCESS) {
      out.slimming_summary.ast_functions_folded = static_cast<std::uint32_t>(u64_val);
    }
    if (slim_obj["log_compactor_applied"].get_bool().get(b_val) == simdjson::SUCCESS) {
      out.slimming_summary.log_compactor_applied = b_val;
    }
    if (slim_obj["ast_folding_applied"].get_bool().get(b_val) == simdjson::SUCCESS) {
      out.slimming_summary.ast_folding_applied = b_val;
    }
    if (slim_obj["failed_open"].get_bool().get(b_val) == simdjson::SUCCESS) {
      out.slimming_summary.failed_open = b_val;
    }
    if (slim_obj["fallback_reason"].get_string().get(sv) == simdjson::SUCCESS) {
      (void)policy::parse_slimming_fallback_code(sv, out.slimming_summary.fallback_reason);
    }
  }
  return true;
}

std::string mask_secret_tail(std::string_view plaintext) {
  if (plaintext.size() <= 8) {
    return "****";
  }
  std::string out = "****";
  out.append(plaintext.substr(plaintext.size() - 4));
  return out;
}

std::string compute_bytes_sha256_hex(std::string_view data) {
  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned int digest_len = 0;
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (ctx == nullptr) {
    return {};
  }
  const bool ok =
      EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
      (data.empty() || EVP_DigestUpdate(ctx, data.data(), data.size()) == 1) &&
      EVP_DigestFinal_ex(ctx, digest.data(), &digest_len) == 1;
  EVP_MD_CTX_free(ctx);
  if (!ok || digest_len != 32) {
    return {};
  }
  return bytes_to_hex(digest.data(), digest_len);
}

std::string resolve_lexweir_data_dir() {
  const char* home = std::getenv("HOME");
  if (home != nullptr && home[0] != '\0') {
    return (std::filesystem::path(home) / ".lexweir").string();
  }
  return (std::filesystem::temp_directory_path() / "lexweir").string();
}

ControlPlaneStore::ControlPlaneStore() = default;

ControlPlaneStore::~ControlPlaneStore() { close(); }

bool ControlPlaneStore::load_or_create_master_key(std::string& error_out) {
  using_system_keychain_ = false;
  if (opts_.master_key_mode == MasterKeyMode::kInMemoryForTest) {
    master_key_ = opts_.test_master_key;
    master_key_loaded_ = true;
    return true;
  }

  if (opts_.master_key_mode == MasterKeyMode::kSystemKeychainOrLocalFile) {
    if (opts_.keychain_executor_for_test) {
      if (!try_load_or_store_macos_keychain_master_key(
              opts_.keychain_executor_for_test, master_key_, error_out)) {
        return false;
      }
      master_key_loaded_ = true;
      using_system_keychain_ = true;
      return true;
    }
#if defined(__APPLE__)
    if (!try_load_or_store_macos_keychain_master_key(
            run_macos_security_stdin_cmd, master_key_, error_out)) {
      return false;
    }
    master_key_loaded_ = true;
    using_system_keychain_ = true;
    return true;
#endif
  }

  std::string key_file = opts_.master_key_file;
  if (key_file.empty()) {
    key_file = (std::filesystem::path(opts_.db_dir).parent_path() / "master.key").string();
  }
  if (!ensure_secure_dir_0700(std::filesystem::path(key_file).parent_path(), error_out)) {
    return false;
  }

  ScrubbedSecret existing;
  bool found = false;
  if (!read_secret_file_checked(key_file, existing, found, error_out)) {
    return false;
  }
  if (found) {
    std::vector<std::uint8_t> raw;
    if (!hex_to_bytes(existing.value, raw) || raw.size() != 32) {
      if (!raw.empty()) {
        core::secure_zero(raw.data(), raw.size());
      }
      error_out = "corrupt master key file '" + key_file + "'";
      return false;
    }
    std::copy_n(raw.begin(), 32, master_key_.begin());
    core::secure_zero(raw.data(), raw.size());
    master_key_loaded_ = true;
    return true;
  }

  std::array<std::uint8_t, 32> fresh{};
  if (RAND_bytes(fresh.data(), static_cast<int>(fresh.size())) != 1) {
    error_out = "OpenSSL RAND_bytes failed generating master key";
    return false;
  }
  ScrubbedSecret hex_key(bytes_to_hex(fresh.data(), fresh.size()));
  ScrubbedSecret file_line;
  file_line.value.reserve(hex_key.value.size() + 1);
  file_line.value.append(hex_key.value);
  file_line.value.push_back('\n');
  const bool wrote = write_atomic_secret_file_0600(key_file, file_line.value, error_out);
  if (wrote) {
    master_key_ = fresh;
    master_key_loaded_ = true;
  }
  core::secure_zero(fresh.data(), fresh.size());
  return wrote;
}

bool ControlPlaneStore::open(const ControlPlaneStoreOptions& opts,
                             std::string& error_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ != nullptr) {
    error_out = "ControlPlaneStore is already open";
    return false;
  }

  opts_ = opts;
  if (opts_.db_dir.empty()) {
    opts_.db_dir = (std::filesystem::path(resolve_lexweir_data_dir()) / "control-plane.db").string();
  }
  if (opts_.traffic_redacted_fifo_max_bytes == 0) {
    opts_.traffic_redacted_fifo_max_bytes = 64ULL * 1024ULL * 1024ULL;
  }
  if (opts_.cache_default_ttl_sec == 0) {
    opts_.cache_default_ttl_sec = 3600;
  }

  const std::filesystem::path db_path(opts_.db_dir);
  if (db_path.has_parent_path() &&
      !ensure_secure_dir_0700(db_path.parent_path(), error_out)) {
    return false;
  }
  if (!ensure_secure_dir_0700(db_path, error_out)) {
    return false;
  }

  if (!load_or_create_master_key(error_out)) {
    return false;
  }

  cache_ttl_filter_ = std::make_unique<CacheTtlCompactionFilter>();

  rocksdb::DBOptions db_options;
  db_options.create_if_missing = true;
  db_options.create_missing_column_families = true;
  db_options.keep_log_file_num = 4;
  db_options.max_log_file_size = 4 * 1024 * 1024;

  rocksdb::ColumnFamilyOptions default_cf_opts;
  rocksdb::ColumnFamilyOptions config_cf_opts;
  rocksdb::ColumnFamilyOptions audit_cf_opts;

  rocksdb::ColumnFamilyOptions traffic_cf_opts;
  traffic_cf_opts.compaction_style = rocksdb::kCompactionStyleFIFO;
  traffic_cf_opts.compaction_options_fifo.max_table_files_size =
      opts_.traffic_redacted_fifo_max_bytes;
  traffic_cf_opts.compaction_options_fifo.allow_compaction = false;

  rocksdb::ColumnFamilyOptions cache_cf_opts;
  cache_cf_opts.compaction_filter = cache_ttl_filter_.get();

  std::vector<rocksdb::ColumnFamilyDescriptor> descriptors;
  descriptors.emplace_back(rocksdb::kDefaultColumnFamilyName, default_cf_opts);
  descriptors.emplace_back(std::string(kCfConfig), config_cf_opts);
  descriptors.emplace_back(std::string(kCfAuditMeta), audit_cf_opts);
  descriptors.emplace_back(std::string(kCfTrafficRedacted), traffic_cf_opts);
  descriptors.emplace_back(std::string(kCfCache), cache_cf_opts);

  std::vector<rocksdb::ColumnFamilyHandle*> handles;
  std::unique_ptr<rocksdb::DB> opened_db;
  const rocksdb::Status st =
      open_rocksdb_compat(db_options, opts_.db_dir, descriptors, &handles, opened_db);
  if (!st.ok() || opened_db == nullptr || handles.size() != descriptors.size()) {
    for (auto* h : handles) {
      if (opened_db != nullptr && h != nullptr) {
        (void)opened_db->DestroyColumnFamilyHandle(h);
      }
    }
    opened_db.reset();
    core::secure_zero(master_key_.data(), master_key_.size());
    master_key_loaded_ = false;
    error_out = "RocksDB open failed for '" + opts_.db_dir + "': " + st.ToString();
    return false;
  }

  db_ = opened_db.release();
  cf_default_ = handles[0];
  cf_config_ = handles[1];
  cf_audit_meta_ = handles[2];
  cf_traffic_redacted_ = handles[3];
  cf_cache_ = handles[4];
  return true;
}

void ControlPlaneStore::close() noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ != nullptr) {
    const std::array<rocksdb::ColumnFamilyHandle**, 5> handles = {
        &cf_default_, &cf_config_, &cf_audit_meta_, &cf_traffic_redacted_, &cf_cache_};
    for (auto** h : handles) {
      if (*h != nullptr) {
        (void)db_->DestroyColumnFamilyHandle(*h);
        *h = nullptr;
      }
    }
    (void)db_->Close();
    delete db_;
    db_ = nullptr;
  }
  cache_ttl_filter_.reset();
  core::secure_zero(master_key_.data(), master_key_.size());
  master_key_loaded_ = false;
  using_system_keychain_ = false;
}

bool ControlPlaneStore::is_open() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return db_ != nullptr;
}

std::string ControlPlaneStore::db_path() const {
  std::lock_guard<std::mutex> lock(mu_);
  return opts_.db_dir;
}

std::vector<std::string> ControlPlaneStore::column_family_names() const {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    return {};
  }
  return {
      cf_config_->GetName(),
      cf_audit_meta_->GetName(),
      cf_traffic_redacted_->GetName(),
      cf_cache_->GetName(),
  };
}

bool ControlPlaneStore::encrypt_secret_aes256_gcm(std::string_view aad,
                                                  std::string_view plaintext,
                                                  std::string& iv_hex_out,
                                                  std::string& ct_hex_out,
                                                  std::string& tag_hex_out,
                                                  std::string& error_out) const {
  if (!master_key_loaded_) {
    error_out = "master key not initialized";
    return false;
  }
  std::array<std::uint8_t, 12> iv{};
  if (RAND_bytes(iv.data(), static_cast<int>(iv.size())) != 1) {
    error_out = "RAND_bytes failed generating GCM nonce";
    return false;
  }

  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (ctx == nullptr) {
    error_out = "EVP_CIPHER_CTX_new failed";
    return false;
  }

  std::vector<std::uint8_t> ct(plaintext.size() + 16, 0);
  std::array<std::uint8_t, 16> tag{};
  int len = 0;
  int total_len = 0;

  bool ok =
      EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) == 1 &&
      EVP_EncryptInit_ex(ctx, nullptr, nullptr, master_key_.data(), iv.data()) == 1;
  if (ok && !aad.empty()) {
    ok = EVP_EncryptUpdate(ctx,
                           nullptr,
                           &len,
                           reinterpret_cast<const unsigned char*>(aad.data()),
                           static_cast<int>(aad.size())) == 1;
  }
  if (ok && !plaintext.empty()) {
    ok = EVP_EncryptUpdate(ctx,
                           ct.data(),
                           &len,
                           reinterpret_cast<const unsigned char*>(plaintext.data()),
                           static_cast<int>(plaintext.size())) == 1;
    total_len += len;
  }
  if (ok) {
    ok = EVP_EncryptFinal_ex(ctx, ct.data() + total_len, &len) == 1;
    total_len += len;
  }
  if (ok) {
    ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, static_cast<int>(tag.size()), tag.data()) == 1;
  }
  EVP_CIPHER_CTX_free(ctx);

  if (!ok) {
    core::secure_zero(ct.data(), ct.size());
    error_out = "AES-256-GCM encryption failed";
    return false;
  }

  iv_hex_out = bytes_to_hex(iv.data(), iv.size());
  ct_hex_out = bytes_to_hex(ct.data(), static_cast<std::size_t>(total_len));
  tag_hex_out = bytes_to_hex(tag.data(), tag.size());
  core::secure_zero(ct.data(), ct.size());
  return true;
}

bool ControlPlaneStore::decrypt_secret_aes256_gcm(std::string_view aad,
                                                  std::string_view iv_hex,
                                                  std::string_view ct_hex,
                                                  std::string_view tag_hex,
                                                  ScrubbedSecret& plaintext_out,
                                                  std::string& error_out) const {
  if (!master_key_loaded_) {
    error_out = "master key not initialized";
    return false;
  }
  std::vector<std::uint8_t> iv;
  std::vector<std::uint8_t> ct;
  std::vector<std::uint8_t> tag;
  if (!hex_to_bytes(iv_hex, iv) || iv.size() != 12 ||
      !hex_to_bytes(ct_hex, ct) ||
      !hex_to_bytes(tag_hex, tag) || tag.size() != 16) {
    error_out = "malformed AES-256-GCM ciphertext envelope";
    return false;
  }

  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (ctx == nullptr) {
    error_out = "EVP_CIPHER_CTX_new failed";
    return false;
  }

  std::string pt(ct.size(), '\0');
  int len = 0;
  int total_len = 0;
  bool ok =
      EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) == 1 &&
      EVP_DecryptInit_ex(ctx, nullptr, nullptr, master_key_.data(), iv.data()) == 1;
  if (ok && !aad.empty()) {
    ok = EVP_DecryptUpdate(ctx,
                           nullptr,
                           &len,
                           reinterpret_cast<const unsigned char*>(aad.data()),
                           static_cast<int>(aad.size())) == 1;
  }
  if (ok && !ct.empty()) {
    ok = EVP_DecryptUpdate(ctx,
                           reinterpret_cast<unsigned char*>(pt.data()),
                           &len,
                           ct.data(),
                           static_cast<int>(ct.size())) == 1;
    total_len += len;
  }
  if (ok) {
    ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, static_cast<int>(tag.size()), tag.data()) == 1;
  }
  if (ok) {
    ok = EVP_DecryptFinal_ex(
             ctx, reinterpret_cast<unsigned char*>(pt.data()) + total_len, &len) == 1;
    total_len += len;
  }
  EVP_CIPHER_CTX_free(ctx);

  if (!ok) {
    core::secure_zero(pt.data(), pt.size());
    error_out = "AES-256-GCM authentication failed (wrong master key or tampered ciphertext)";
    return false;
  }

  pt.resize(static_cast<std::size_t>(total_len));
  plaintext_out.wipe();
  plaintext_out.value = std::move(pt);
  return true;
}

bool ControlPlaneStore::save_active_policy(std::string_view yaml_text,
                                           std::uint64_t rev,
                                           std::string& error_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  rocksdb::WriteBatch batch;
  batch.Put(cf_config_,
            rocksdb::Slice(kActivePolicyYamlKey.data(), kActivePolicyYamlKey.size()),
            rocksdb::Slice(yaml_text.data(), yaml_text.size()));
  const std::string rev_str = std::to_string(rev);
  batch.Put(cf_config_,
            rocksdb::Slice(kActivePolicyRevKey.data(), kActivePolicyRevKey.size()),
            rev_str);

  rocksdb::WriteOptions wo;
  wo.sync = true;
  const rocksdb::Status st = db_->Write(wo, &batch);
  if (!st.ok()) {
    error_out = "failed writing active policy to cf_config: " + st.ToString();
    return false;
  }
  return true;
}

bool ControlPlaneStore::delete_active_policy(std::string& error_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  rocksdb::WriteBatch batch;
  batch.Delete(cf_config_,
               rocksdb::Slice(kActivePolicyYamlKey.data(), kActivePolicyYamlKey.size()));
  batch.Delete(cf_config_,
               rocksdb::Slice(kActivePolicyRevKey.data(), kActivePolicyRevKey.size()));
  rocksdb::WriteOptions wo;
  wo.sync = true;
  const rocksdb::Status st = db_->Write(wo, &batch);
  if (!st.ok()) {
    error_out = "failed deleting active policy from cf_config: " + st.ToString();
    return false;
  }
  return true;
}

ActivePolicyLoadStatus ControlPlaneStore::load_active_policy_status(
    std::string& yaml_out,
    std::uint64_t& rev_out,
    std::string& error_out) const {
  yaml_out.clear();
  rev_out = 0;
  error_out.clear();

  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return ActivePolicyLoadStatus::kError;
  }
  std::string yaml_val;
  const rocksdb::Status st_yaml = db_->Get(
      rocksdb::ReadOptions(),
      cf_config_,
      rocksdb::Slice(kActivePolicyYamlKey.data(), kActivePolicyYamlKey.size()),
      &yaml_val);
  if (st_yaml.IsNotFound()) {
    return ActivePolicyLoadStatus::kNotFound;
  }
  if (!st_yaml.ok()) {
    error_out = "failed reading active policy from cf_config: " + st_yaml.ToString();
    return ActivePolicyLoadStatus::kError;
  }

  std::string rev_val;
  std::uint64_t parsed_rev = 1;
  const rocksdb::Status st_rev = db_->Get(
      rocksdb::ReadOptions(),
      cf_config_,
      rocksdb::Slice(kActivePolicyRevKey.data(), kActivePolicyRevKey.size()),
      &rev_val);
  if (!st_rev.ok() && !st_rev.IsNotFound()) {
    error_out = "failed reading active policy rev from cf_config: " + st_rev.ToString();
    return ActivePolicyLoadStatus::kError;
  }
  if (st_rev.ok() && !rev_val.empty()) {
    std::uint64_t tmp = 0;
    auto [ptr, ec] = std::from_chars(rev_val.data(), rev_val.data() + rev_val.size(), tmp);
    if (ec != std::errc{} || ptr != rev_val.data() + rev_val.size()) {
      error_out = "corrupt active policy rev in cf_config";
      return ActivePolicyLoadStatus::kError;
    }
    parsed_rev = tmp;
  }

  yaml_out = std::move(yaml_val);
  rev_out = parsed_rev;
  return ActivePolicyLoadStatus::kLoaded;
}

bool ControlPlaneStore::load_active_policy(std::string& yaml_out,
                                           std::uint64_t& rev_out,
                                           std::string& error_out) const {
  return load_active_policy_status(yaml_out, rev_out, error_out) ==
         ActivePolicyLoadStatus::kLoaded;
}

bool ControlPlaneStore::put_credential(std::string_view id,
                                       std::string_view kind,
                                       std::string_view plaintext_secret,
                                       CredentialMetadata& meta_out,
                                       std::string& error_out) {
  if (!is_valid_credential_id(id)) {
    error_out = "invalid credential id (allowed: [A-Za-z0-9_.-], 1..128 chars)";
    return false;
  }
  if (!is_valid_credential_kind(kind)) {
    error_out = "invalid credential kind (expected 'api_key' or 'cookie')";
    return false;
  }
  if (plaintext_secret.empty()) {
    error_out = "credential secret must not be empty";
    return false;
  }

  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }

  const std::string aad = std::string(id) + "|" + std::string(kind);
  std::string iv_hex;
  std::string ct_hex;
  std::string tag_hex;
  if (!encrypt_secret_aes256_gcm(
          aad, plaintext_secret, iv_hex, ct_hex, tag_hex, error_out)) {
    return false;
  }

  const std::string masked = mask_secret_tail(plaintext_secret);
  const std::int64_t now_ms = current_unix_ms();

  std::string record_json;
  record_json.reserve(160 + id.size() + ct_hex.size());
  record_json.append("{\"id\":");
  json_append_escaped(record_json, id);
  record_json.append(",\"kind\":");
  json_append_escaped(record_json, kind);
  record_json.append(",\"masked_preview\":");
  json_append_escaped(record_json, masked);
  record_json.append(",\"iv_hex\":");
  json_append_escaped(record_json, iv_hex);
  record_json.append(",\"ct_hex\":");
  json_append_escaped(record_json, ct_hex);
  record_json.append(",\"tag_hex\":");
  json_append_escaped(record_json, tag_hex);
  record_json.append(",\"updated_at_ms\":");
  record_json.append(std::to_string(now_ms));
  record_json.push_back('}');

  const std::string key = std::string(kCredKeyPrefix) + std::string(id);
  rocksdb::WriteOptions wo;
  wo.sync = true;
  const rocksdb::Status st = db_->Put(wo, cf_config_, key, record_json);
  if (!st.ok()) {
    error_out = "failed storing encrypted credential in cf_config: " + st.ToString();
    return false;
  }

  meta_out.id.assign(id);
  meta_out.kind.assign(kind);
  meta_out.masked_preview = masked;
  meta_out.updated_at_ms = now_ms;
  return true;
}

std::optional<CredentialMetadata> ControlPlaneStore::get_credential_meta(
    std::string_view id,
    std::string& error_out) const {
  if (!is_valid_credential_id(id)) {
    error_out = "invalid credential id";
    return std::nullopt;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return std::nullopt;
  }
  std::string raw;
  const std::string key = std::string(kCredKeyPrefix) + std::string(id);
  const rocksdb::Status st = db_->Get(rocksdb::ReadOptions(), cf_config_, key, &raw);
  if (st.IsNotFound()) {
    return std::nullopt;
  }
  if (!st.ok()) {
    error_out = "failed reading credential metadata: " + st.ToString();
    return std::nullopt;
  }
  CredentialMetadata meta;
  std::string iv_hex;
  std::string ct_hex;
  std::string tag_hex;
  if (!parse_credential_record_json(raw, meta, iv_hex, ct_hex, tag_hex, error_out)) {
    return std::nullopt;
  }
  return meta;
}

std::vector<CredentialMetadata> ControlPlaneStore::list_credentials(
    std::string& error_out) const {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<CredentialMetadata> out;
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return out;
  }
  std::unique_ptr<rocksdb::Iterator> it(
      db_->NewIterator(rocksdb::ReadOptions(), cf_config_));
  for (it->Seek(rocksdb::Slice(kCredKeyPrefix.data(), kCredKeyPrefix.size()));
       it->Valid();
       it->Next()) {
    const std::string_view k(it->key().data(), it->key().size());
    if (k.size() < kCredKeyPrefix.size() ||
        k.substr(0, kCredKeyPrefix.size()) != kCredKeyPrefix) {
      break;
    }
    CredentialMetadata meta;
    std::string iv_hex;
    std::string ct_hex;
    std::string tag_hex;
    std::string parse_err;
    if (parse_credential_record_json(
            std::string_view(it->value().data(), it->value().size()),
            meta,
            iv_hex,
            ct_hex,
            tag_hex,
            parse_err)) {
      out.push_back(std::move(meta));
    }
  }
  if (!it->status().ok()) {
    error_out = "failed iterating credentials in cf_config: " + it->status().ToString();
  }
  return out;
}

bool ControlPlaneStore::delete_credential(std::string_view id,
                                          bool& existed_out,
                                          std::string& error_out) {
  existed_out = false;
  if (!is_valid_credential_id(id)) {
    error_out = "invalid credential id";
    return false;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  const std::string key = std::string(kCredKeyPrefix) + std::string(id);
  std::string existing;
  const rocksdb::Status get_st =
      db_->Get(rocksdb::ReadOptions(), cf_config_, key, &existing);
  if (get_st.ok()) {
    existed_out = true;
  } else if (!get_st.IsNotFound()) {
    error_out = "failed checking credential existence: " + get_st.ToString();
    return false;
  }
  rocksdb::WriteOptions wo;
  wo.sync = true;
  const rocksdb::Status del_st = db_->Delete(wo, cf_config_, key);
  if (!del_st.ok()) {
    error_out = "failed deleting credential: " + del_st.ToString();
    return false;
  }
  return true;
}

bool ControlPlaneStore::decrypt_credential_internal(std::string_view id,
                                                    ScrubbedSecret& secret_out,
                                                    std::string& error_out) const {
  if (!is_valid_credential_id(id)) {
    error_out = "invalid credential id";
    return false;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  std::string raw;
  const std::string key = std::string(kCredKeyPrefix) + std::string(id);
  const rocksdb::Status st = db_->Get(rocksdb::ReadOptions(), cf_config_, key, &raw);
  if (st.IsNotFound()) {
    error_out = "credential not found";
    return false;
  }
  if (!st.ok()) {
    error_out = "failed reading encrypted credential: " + st.ToString();
    return false;
  }
  CredentialMetadata meta;
  std::string iv_hex;
  std::string ct_hex;
  std::string tag_hex;
  if (!parse_credential_record_json(raw, meta, iv_hex, ct_hex, tag_hex, error_out)) {
    return false;
  }
  const std::string aad = meta.id + "|" + meta.kind;
  return decrypt_secret_aes256_gcm(aad, iv_hex, ct_hex, tag_hex, secret_out, error_out);
}

bool ControlPlaneStore::save_agent_backup(const AgentHostingBackupRecord& record,
                                          std::string& error_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  std::string json;
  json.reserve(256 + record.target_path.size() + record.original_content_b64.size());
  json.append("{\"agent\":");
  json_append_escaped(json, policy::agent_id_label(record.agent));
  json.append(",\"target_path\":");
  json_append_escaped(json, record.target_path);
  json.append(",\"existed\":");
  json.append(record.existed ? "true" : "false");
  json.append(",\"original_sha256\":");
  json_append_escaped(json, record.original_sha256);
  json.append(",\"managed_sha256\":");
  json_append_escaped(json, record.managed_sha256);
  json.append(",\"original_content_b64\":");
  json_append_escaped(json, record.original_content_b64);
  json.append(",\"hosted_at_ms\":");
  json.append(std::to_string(record.hosted_at_ms));
  json.push_back('}');

  rocksdb::WriteOptions wo;
  wo.sync = true;
  const rocksdb::Status st =
      db_->Put(wo, cf_config_, agent_backup_key(record.agent), json);
  if (!st.ok()) {
    error_out = "failed writing agent backup to cf_config: " + st.ToString();
    return false;
  }
  return true;
}

std::optional<AgentHostingBackupRecord> ControlPlaneStore::load_agent_backup(
    policy::AgentId agent,
    std::string& error_out) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return std::nullopt;
  }
  std::string raw;
  const rocksdb::Status st = db_->Get(
      rocksdb::ReadOptions(), cf_config_, agent_backup_key(agent), &raw);
  if (st.IsNotFound()) {
    return std::nullopt;
  }
  if (!st.ok()) {
    error_out = "failed reading agent backup: " + st.ToString();
    return std::nullopt;
  }

  simdjson::ondemand::parser parser;
  simdjson::padded_string padded(raw.data(), raw.size());
  simdjson::ondemand::document doc;
  simdjson::ondemand::object obj;
  if (parser.iterate(padded).get(doc) != simdjson::SUCCESS ||
      doc.get_object().get(obj) != simdjson::SUCCESS) {
    error_out = "corrupt agent backup JSON in cf_config";
    return std::nullopt;
  }

  AgentHostingBackupRecord rec;
  rec.agent = agent;
  std::string_view path_sv;
  std::string_view orig_sha_sv;
  std::string_view managed_sha_sv;
  std::string_view content_b64_sv;
  bool existed = false;
  std::int64_t hosted_at = 0;

  if (obj["target_path"].get_string().get(path_sv) != simdjson::SUCCESS ||
      obj["existed"].get_bool().get(existed) != simdjson::SUCCESS ||
      obj["original_sha256"].get_string().get(orig_sha_sv) != simdjson::SUCCESS ||
      obj["managed_sha256"].get_string().get(managed_sha_sv) != simdjson::SUCCESS ||
      obj["original_content_b64"].get_string().get(content_b64_sv) != simdjson::SUCCESS) {
    error_out = "agent backup JSON missing required fields";
    return std::nullopt;
  }
  (void)obj["hosted_at_ms"].get_int64().get(hosted_at);

  rec.target_path.assign(path_sv);
  rec.existed = existed;
  rec.original_sha256.assign(orig_sha_sv);
  rec.managed_sha256.assign(managed_sha_sv);
  rec.original_content_b64.assign(content_b64_sv);
  rec.hosted_at_ms = hosted_at;
  return rec;
}

bool ControlPlaneStore::delete_agent_backup(policy::AgentId agent,
                                            std::string& error_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  rocksdb::WriteOptions wo;
  wo.sync = true;
  const rocksdb::Status st =
      db_->Delete(wo, cf_config_, agent_backup_key(agent));
  if (!st.ok()) {
    error_out = "failed deleting agent backup: " + st.ToString();
    return false;
  }
  return true;
}

policy::ControlPlaneErrorCode ControlPlaneStore::put_audit_meta_entry_checked(
    std::string_view key,
    std::string_view json_meta,
    std::string& error_out) {
  if (json_meta.find('\n') != std::string_view::npos ||
      json_meta.find('\r') != std::string_view::npos) {
    error_out =
        "plaintext_leak_blocked (redaction_violation): cf_audit_meta rejects multi-line payloads";
    return policy::ControlPlaneErrorCode::kPlaintextLeakBlocked;
  }
  const auto guard_code = validate_redacted_traffic_payload_code(json_meta, error_out);
  if (guard_code != policy::ControlPlaneErrorCode::kOk) {
    return guard_code;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return policy::ControlPlaneErrorCode::kInternalError;
  }
  rocksdb::WriteOptions wo;
  if (key.size() >= audit::kAuditMetaChainKeyPrefix.size() &&
      key.substr(0, audit::kAuditMetaChainKeyPrefix.size()) ==
          audit::kAuditMetaChainKeyPrefix) {
    wo.sync = true;
  }
  const rocksdb::Status st = db_->Put(
      wo,
      cf_audit_meta_,
      rocksdb::Slice(key.data(), key.size()),
      rocksdb::Slice(json_meta.data(), json_meta.size()));
  if (!st.ok()) {
    error_out = "failed writing cf_audit_meta: " + st.ToString();
    return policy::ControlPlaneErrorCode::kInternalError;
  }
  return policy::ControlPlaneErrorCode::kOk;
}

bool ControlPlaneStore::put_audit_meta_entry(std::string_view key,
                                             std::string_view json_meta,
                                             std::string& error_out) {
  return put_audit_meta_entry_checked(key, json_meta, error_out) ==
         policy::ControlPlaneErrorCode::kOk;
}

bool ControlPlaneStore::get_audit_meta_entry(std::string_view key,
                                             std::string& value_out,
                                             std::string& error_out) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  const rocksdb::Status st = db_->Get(
      rocksdb::ReadOptions(),
      cf_audit_meta_,
      rocksdb::Slice(key.data(), key.size()),
      &value_out);
  if (st.IsNotFound()) {
    return false;
  }
  if (!st.ok()) {
    error_out = "failed reading cf_audit_meta: " + st.ToString();
    return false;
  }
  return true;
}

bool ControlPlaneStore::put_audit_chain_entry(const audit::AuditChainEntry& entry,
                                              std::string& error_out) {
  if (!audit::validate_audit_chain_entry_metadata(entry, error_out)) {
    return false;
  }
  if (!audit::is_lowercase_hex_64(entry.prev_hmac_hex) ||
      !audit::is_lowercase_hex_64(entry.entry_hmac_hex)) {
    error_out = "audit chain entry must carry valid 64-hex prev_hmac_hex and entry_hmac_hex";
    return false;
  }
  const std::string key = audit::format_audit_chain_seq_key(entry.chain_seq);
  const std::string canonical_json = audit::serialize_audit_chain_entry_jsonl(entry);
  return put_audit_meta_entry(key, canonical_json, error_out);
}

bool ControlPlaneStore::get_audit_chain_entry(std::uint64_t chain_seq,
                                              std::string& canonical_json_out,
                                              std::string& error_out) const {
  if (chain_seq == 0) {
    error_out = "chain_seq must be >= 1";
    return false;
  }
  const std::string key = audit::format_audit_chain_seq_key(chain_seq);
  return get_audit_meta_entry(key, canonical_json_out, error_out);
}

bool ControlPlaneStore::list_audit_chain_entries(std::uint64_t start_seq,
                                                 std::size_t max_entries,
                                                 std::vector<std::string>& entries_out,
                                                 std::string& error_out) const {
  entries_out.clear();
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  const std::string seek_key =
      audit::format_audit_chain_seq_key(start_seq == 0 ? 1 : start_seq);
  std::unique_ptr<rocksdb::Iterator> it(
      db_->NewIterator(rocksdb::ReadOptions(), cf_audit_meta_));
  for (it->Seek(rocksdb::Slice(seek_key.data(), seek_key.size()));
       it->Valid();
       it->Next()) {
    const std::string_view k(it->key().data(), it->key().size());
    std::uint64_t seq = 0;
    if (!audit::parse_audit_chain_seq_key(k, seq)) {
      if (k.size() < audit::kAuditMetaChainKeyPrefix.size() ||
          k.substr(0, audit::kAuditMetaChainKeyPrefix.size()) !=
              audit::kAuditMetaChainKeyPrefix) {
        break;
      }
      continue;
    }
    entries_out.emplace_back(it->value().data(), it->value().size());
    if (max_entries > 0 && entries_out.size() >= max_entries) {
      break;
    }
  }
  if (!it->status().ok()) {
    error_out = "failed iterating cf_audit_meta chain entries: " + it->status().ToString();
    entries_out.clear();
    return false;
  }
  return true;
}

bool ControlPlaneStore::load_latest_audit_chain_tip(std::uint64_t& last_seq_out,
                                                    std::string& last_hmac_hex_out,
                                                    bool& found_out,
                                                    std::string& error_out) const {
  last_seq_out = 0;
  last_hmac_hex_out.clear();
  found_out = false;
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  // ASCII '9' (0x39) < ':' (0x3A), so seeking for prev of "chain::" lands directly
  // on the highest numeric "chain:<20-digit-seq>" key if any exists.
  const std::string upper_bound =
      std::string(audit::kAuditMetaChainKeyPrefix) + ":";
  std::unique_ptr<rocksdb::Iterator> it(
      db_->NewIterator(rocksdb::ReadOptions(), cf_audit_meta_));
  it->SeekForPrev(rocksdb::Slice(upper_bound.data(), upper_bound.size()));
  while (it->Valid()) {
    const std::string_view k(it->key().data(), it->key().size());
    if (k.size() < audit::kAuditMetaChainKeyPrefix.size() ||
        k.substr(0, audit::kAuditMetaChainKeyPrefix.size()) !=
            audit::kAuditMetaChainKeyPrefix) {
      break;
    }
    std::uint64_t seq = 0;
    if (audit::parse_audit_chain_seq_key(k, seq)) {
      audit::AuditChainEntry parsed;
      audit::AuditVerifyFailure fail_code = audit::AuditVerifyFailure::kOk;
      std::string parse_err;
      if (!audit::parse_audit_chain_entry_jsonl(
              std::string_view(it->value().data(), it->value().size()),
              parsed,
              fail_code,
              parse_err)) {
        error_out = "corrupt audit chain tip in cf_audit_meta at " +
                    std::string(k) + ": " + parse_err;
        return false;
      }
      if (parsed.chain_seq != seq) {
        error_out = "mismatched chain_seq in cf_audit_meta key '" + std::string(k) + "'";
        return false;
      }
      last_seq_out = parsed.chain_seq;
      last_hmac_hex_out = parsed.entry_hmac_hex;
      found_out = true;
      return true;
    }
    it->Prev();
  }
  if (!it->status().ok()) {
    error_out = "failed reading latest cf_audit_meta tip: " + it->status().ToString();
    return false;
  }
  return true;
}

policy::ControlPlaneErrorCode ControlPlaneStore::put_redacted_traffic_summary_checked(
    std::string_view key,
    std::string_view redacted_summary,
    std::string& error_out) {
  // Mandatory zero-plaintext guard: refuse PEM private keys, sk-/ghp_/AKIA tokens,
  // invalid masked_preview values, raw prompts/source code before touching RocksDB.
  const auto guard_code =
      validate_redacted_traffic_payload_code(redacted_summary, error_out);
  if (guard_code != policy::ControlPlaneErrorCode::kOk) {
    return guard_code;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return policy::ControlPlaneErrorCode::kInternalError;
  }
  const rocksdb::Status st = db_->Put(
      rocksdb::WriteOptions(),
      cf_traffic_redacted_,
      rocksdb::Slice(key.data(), key.size()),
      rocksdb::Slice(redacted_summary.data(), redacted_summary.size()));
  if (!st.ok()) {
    error_out = "failed writing cf_traffic_redacted: " + st.ToString();
    return policy::ControlPlaneErrorCode::kInternalError;
  }
  return policy::ControlPlaneErrorCode::kOk;
}

bool ControlPlaneStore::put_redacted_traffic_summary(
    std::string_view key,
    std::string_view redacted_summary,
    std::string& error_out) {
  return put_redacted_traffic_summary_checked(key, redacted_summary, error_out) ==
         policy::ControlPlaneErrorCode::kOk;
}

policy::ControlPlaneErrorCode ControlPlaneStore::write_traffic_trace_checked(
    const policy::TrafficTraceSummary& summary,
    std::string& error_out) {
  if (summary.seq == 0) {
    error_out = "traffic trace seq must be > 0";
    return policy::ControlPlaneErrorCode::kInvalidRequest;
  }
  const std::int64_t ts_ms =
      (summary.timestamp_unix_ms > 0) ? summary.timestamp_unix_ms : current_unix_ms();

  policy::TrafficTraceSummary normalized = summary;
  normalized.timestamp_unix_ms = ts_ms;

  for (const auto& slot : normalized.vault_slots) {
    const auto slot_code = validate_vault_slot_summary(slot, error_out);
    if (slot_code != policy::ControlPlaneErrorCode::kOk) {
      return slot_code;
    }
  }

  const std::string trace_json = serialize_traffic_trace_summary_json(normalized);
  const auto trace_guard =
      validate_redacted_traffic_payload_code(trace_json, error_out);
  if (trace_guard != policy::ControlPlaneErrorCode::kOk) {
    return trace_guard;
  }

  const std::uint32_t vaulted_cnt =
      normalized.vault_slots_total > 0
          ? normalized.vault_slots_total
          : static_cast<std::uint32_t>(normalized.vault_slots.size());
  const std::uint64_t tokens_saved_total =
      normalized.slimming_summary.tokens_saved_log_compactor +
      normalized.slimming_summary.tokens_saved_ast_folding;

  std::string audit_json;
  audit_json.reserve(448);
  audit_json.append("{\"seq\":");
  audit_json.append(std::to_string(normalized.seq));
  audit_json.append(",\"timestamp_unix_ms\":");
  audit_json.append(std::to_string(normalized.timestamp_unix_ms));
  audit_json.append(",\"policy_rev\":");
  audit_json.append(std::to_string(normalized.policy_rev));
  audit_json.append(",\"agent\":");
  json_append_escaped(audit_json, policy::agent_id_label(normalized.agent));
  audit_json.append(",\"upstream_id\":");
  json_append_escaped(audit_json, normalized.upstream_id);
  audit_json.append(",\"trust_tier\":");
  json_append_escaped(audit_json, policy::trust_tier_label(normalized.trust_tier));
  audit_json.append(",\"allowed\":");
  audit_json.append(normalized.allowed ? "true" : "false");
  audit_json.append(",\"reject_code\":");
  json_append_escaped(audit_json, normalized.reject_code);
  audit_json.append(",\"confidential_rule_kind\":");
  json_append_escaped(
      audit_json,
      policy::confidential_rule_kind_label(normalized.confidential_rule_kind));
  audit_json.append(",\"audit_logged_confidential\":");
  audit_json.append(normalized.audit_logged_confidential ? "true" : "false");
  audit_json.append(",\"failed_over\":");
  audit_json.append(normalized.failed_over ? "true" : "false");
  audit_json.append(",\"http_status\":");
  audit_json.append(std::to_string(normalized.http_status));
  audit_json.append(",\"gateway_overhead_us\":");
  audit_json.append(std::to_string(normalized.gateway_overhead_us));
  audit_json.append(",\"synthetic_self_test\":");
  audit_json.append(normalized.synthetic_self_test ? "true" : "false");
  audit_json.append(",\"secrets_vaulted_count\":");
  audit_json.append(std::to_string(vaulted_cnt));
  audit_json.append(",\"restored_placeholders_count\":");
  audit_json.append(std::to_string(normalized.restorer_stats.total_restored));
  audit_json.append(",\"wipe_verified\":");
  audit_json.append(normalized.wipe_receipt.wiped ? "true" : "false");
  audit_json.append(",\"tokens_saved_estimate\":");
  audit_json.append(std::to_string(tokens_saved_total));
  audit_json.push_back('}');

  const auto audit_guard =
      validate_redacted_traffic_payload_code(audit_json, error_out);
  if (audit_guard != policy::ControlPlaneErrorCode::kOk) {
    return audit_guard;
  }

  const std::string key = format_reverse_trace_key(normalized.timestamp_unix_ms, normalized.seq);

  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return policy::ControlPlaneErrorCode::kInternalError;
  }

  rocksdb::WriteBatch batch;
  batch.Put(cf_traffic_redacted_, key, trace_json);
  batch.Put(cf_audit_meta_, key, audit_json);

  rocksdb::WriteOptions wo;
  wo.sync = false;
  const rocksdb::Status st = db_->Write(wo, &batch);
  if (!st.ok()) {
    error_out = "failed writing traffic trace batch: " + st.ToString();
    return policy::ControlPlaneErrorCode::kInternalError;
  }
  return policy::ControlPlaneErrorCode::kOk;
}

bool ControlPlaneStore::write_traffic_trace(
    const policy::TrafficTraceSummary& summary,
    std::string& error_out) {
  return write_traffic_trace_checked(summary, error_out) ==
         policy::ControlPlaneErrorCode::kOk;
}

bool ControlPlaneStore::query_traffic_list(
    const policy::TrafficListQueryRequest& req,
    policy::TrafficListQueryResponse& resp_out,
    std::string& error_out) const {
  resp_out = policy::TrafficListQueryResponse{};
  const std::uint32_t limit =
      std::clamp<std::uint32_t>(req.limit == 0 ? 50u : req.limit, 1u, 500u);
  const std::uint64_t slow_ms =
      (req.slow_threshold_ms == 0) ? 3000ULL : req.slow_threshold_ms;

  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    resp_out.error_code = policy::ControlPlaneErrorCode::kInternalError;
    resp_out.error_message = error_out;
    return false;
  }

  std::unique_ptr<rocksdb::Iterator> it(
      db_->NewIterator(rocksdb::ReadOptions(), cf_traffic_redacted_));

  std::optional<std::string> cursor_key;
  if (req.after_seq > 0) {
    const std::uint64_t target_rev_seq =
        std::numeric_limits<std::uint64_t>::max() - req.after_seq;
    char rev_seq_buf[24]{};
    std::snprintf(rev_seq_buf,
                  sizeof(rev_seq_buf),
                  "%020llu",
                  static_cast<unsigned long long>(target_rev_seq));
    const std::string_view target_rev_seq_sv(rev_seq_buf, 20);

    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      const std::string_view key_sv(it->key().data(), it->key().size());
      if (is_reverse_trace_key_format(key_sv) &&
          key_sv.substr(21, 20) != target_rev_seq_sv) {
        continue;
      }
      policy::TrafficTraceSummary candidate;
      std::string parse_err;
      if (!parse_traffic_trace_summary_json(
              std::string_view(it->value().data(), it->value().size()),
              candidate,
              parse_err)) {
        continue;
      }
      if (candidate.seq == req.after_seq) {
        cursor_key.emplace(key_sv);
        break;
      }
    }
    if (!it->status().ok()) {
      error_out =
          "failed iterating cf_traffic_redacted: " + it->status().ToString();
      resp_out.error_code = policy::ControlPlaneErrorCode::kInternalError;
      resp_out.error_message = error_out;
      return false;
    }
  }

  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    policy::TrafficTraceSummary item;
    std::string parse_err;
    if (!parse_traffic_trace_summary_json(
            std::string_view(it->value().data(), it->value().size()),
            item,
            parse_err)) {
      continue;
    }
    if (req.hide_synthetic && item.synthetic_self_test) {
      continue;
    }
    if (req.agent_filter != policy::AgentId::kUnknown &&
        item.agent != req.agent_filter) {
      continue;
    }
    if (!matches_traffic_status_filter(item, req.status_filter, slow_ms)) {
      continue;
    }

    ++resp_out.total_matched;

    if (req.after_seq > 0) {
      if (cursor_key.has_value()) {
        if (it->key().compare(rocksdb::Slice(*cursor_key)) <= 0) {
          continue;
        }
      } else if (item.seq >= req.after_seq) {
        continue;
      }
    }
    if (resp_out.items.size() < limit) {
      resp_out.items.push_back(std::move(item));
    } else {
      resp_out.has_more = true;
    }
  }

  if (!it->status().ok()) {
    error_out =
        "failed iterating cf_traffic_redacted: " + it->status().ToString();
    resp_out.error_code = policy::ControlPlaneErrorCode::kInternalError;
    resp_out.error_message = error_out;
    return false;
  }

  if (!resp_out.items.empty()) {
    resp_out.next_after_seq = resp_out.items.back().seq;
  }
  resp_out.ok = true;
  resp_out.error_code = policy::ControlPlaneErrorCode::kOk;
  return true;
}

bool ControlPlaneStore::query_traffic_xray_detail(
    std::uint64_t seq,
    policy::TrafficXRayDetailResponse& resp_out,
    std::string& error_out) const {
  resp_out = policy::TrafficXRayDetailResponse{};
  if (seq == 0) {
    error_out = "traffic trace seq must be > 0";
    resp_out.error_code = policy::ControlPlaneErrorCode::kInvalidRequest;
    resp_out.error_message = error_out;
    return false;
  }

  const std::uint64_t target_rev_seq =
      std::numeric_limits<std::uint64_t>::max() - seq;
  char rev_seq_buf[24]{};
  std::snprintf(rev_seq_buf,
                sizeof(rev_seq_buf),
                "%020llu",
                static_cast<unsigned long long>(target_rev_seq));
  const std::string_view target_rev_seq_sv(rev_seq_buf, 20);

  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    resp_out.error_code = policy::ControlPlaneErrorCode::kInternalError;
    resp_out.error_message = error_out;
    return false;
  }

  std::unique_ptr<rocksdb::Iterator> it(
      db_->NewIterator(rocksdb::ReadOptions(), cf_traffic_redacted_));
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    const std::string_view key_sv(it->key().data(), it->key().size());
    if (is_reverse_trace_key_format(key_sv) &&
        key_sv.substr(21, 20) != target_rev_seq_sv) {
      continue;
    }
    policy::TrafficTraceSummary item;
    std::string parse_err;
    if (!parse_traffic_trace_summary_json(
            std::string_view(it->value().data(), it->value().size()),
            item,
            parse_err)) {
      continue;
    }
    if (item.seq == seq) {
      resp_out.ok = true;
      resp_out.error_code = policy::ControlPlaneErrorCode::kOk;
      resp_out.summary = std::move(item);
      return true;
    }
  }
  if (!it->status().ok()) {
    error_out = "failed iterating cf_traffic_redacted: " + it->status().ToString();
    resp_out.error_code = policy::ControlPlaneErrorCode::kInternalError;
    resp_out.error_message = error_out;
    return false;
  }

  error_out = "traffic trace seq not found";
  resp_out.error_code = policy::ControlPlaneErrorCode::kInvalidRequest;
  resp_out.error_message = error_out;
  return false;
}

bool ControlPlaneStore::query_cost_and_quota_metrics(
    const policy::CostAndQuotaMetricsRequest& req,
    policy::CostAndQuotaMetricsResponse& resp_out,
    std::string& error_out) const {
  resp_out = policy::CostAndQuotaMetricsResponse{};
  resp_out.window = req.window;
  resp_out.group_by = req.group_by;

  static constexpr std::array<policy::UpstreamTrustTier, 4> kOrderedTiers = {
      policy::UpstreamTrustTier::kLocalPrivate,
      policy::UpstreamTrustTier::kEnterpriseZdr,
      policy::UpstreamTrustTier::kPersonalPaid,
      policy::UpstreamTrustTier::kWebSessionSidecar,
  };
  resp_out.tier_distribution.resize(4);
  for (std::size_t i = 0; i < 4; ++i) {
    resp_out.tier_distribution[i].trust_tier = kOrderedTiers[i];
  }

  const std::int64_t now_ms =
      (req.now_unix_ms_override > 0) ? req.now_unix_ms_override : current_unix_ms();
  const std::int64_t cutoff_ms = now_ms - policy::metrics_time_window_ms(req.window);

  std::map<std::uint8_t, policy::AgentPromptBreakdownEntry> agent_map;
  std::map<std::string, policy::MetricsGroupEntry> group_map;
  if (req.group_by == policy::MetricsGroupBy::kTier) {
    for (const auto tier : kOrderedTiers) {
      const std::string key(policy::trust_tier_label(tier));
      group_map[key].group_key = key;
    }
  }
  std::vector<std::uint64_t> overhead_samples;

  {
    std::lock_guard<std::mutex> lock(mu_);
    if (db_ == nullptr) {
      error_out = "ControlPlaneStore is not open";
      resp_out.error_code = policy::ControlPlaneErrorCode::kInternalError;
      resp_out.error_message = error_out;
      return false;
    }

    std::unique_ptr<rocksdb::Iterator> it(
        db_->NewIterator(rocksdb::ReadOptions(), cf_traffic_redacted_));
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      const std::string_view key_sv(it->key().data(), it->key().size());
      policy::TrafficTraceSummary item;
      std::string parse_err;
      if (!parse_traffic_trace_summary_json(
              std::string_view(it->value().data(), it->value().size()),
              item,
              parse_err)) {
        continue;
      }
      if (item.timestamp_unix_ms < cutoff_ms) {
        if (is_reverse_trace_key_format(key_sv)) {
          break;
        }
        continue;
      }
      if (item.timestamp_unix_ms > now_ms + 60000LL) {
        continue;
      }
      if (req.hide_synthetic && item.synthetic_self_test) {
        continue;
      }

      const std::uint64_t item_total_tokens =
          (item.total_tokens > 0)
              ? item.total_tokens
              : (item.prompt_tokens + item.completion_tokens);

      ++resp_out.total_requests;
      if (!item.allowed) {
        ++resp_out.blocked_requests;
      }
      if (item.confidential_rule_kind != policy::ConfidentialRuleKind::kNone ||
          item.audit_logged_confidential) {
        ++resp_out.confidential_requests;
      }
      if (item.http_status == 429) {
        ++resp_out.upstream_429_count;
      }
      if (item.same_tier_failover) {
        ++resp_out.same_tier_failover_attempts;
        if (item.allowed && item.http_status >= 200 && item.http_status < 400) {
          ++resp_out.same_tier_failover_successes;
        }
      }

      resp_out.total_prompt_tokens += item.prompt_tokens;
      resp_out.total_completion_tokens += item.completion_tokens;
      resp_out.total_reasoning_tokens += item.reasoning_tokens;
      resp_out.total_cache_read_tokens += item.cache_read_tokens;
      resp_out.total_tokens += item_total_tokens;
      overhead_samples.push_back(item.gateway_overhead_us);

      accumulate_prompt_breakdown(resp_out.overall_composition, item);

      if (!item.upstream_id.empty()) {
        const std::size_t tier_idx =
            static_cast<std::size_t>(policy::trust_tier_rank(item.trust_tier));
        if (tier_idx < resp_out.tier_distribution.size()) {
          auto& td = resp_out.tier_distribution[tier_idx];
          ++td.request_count;
          td.prompt_tokens += item.prompt_tokens;
          td.completion_tokens += item.completion_tokens;
          td.reasoning_tokens += item.reasoning_tokens;
          td.cache_read_tokens += item.cache_read_tokens;
          td.total_tokens += item_total_tokens;
        }
      }

      const auto agent_key = static_cast<std::uint8_t>(item.agent);
      auto& ae = agent_map[agent_key];
      ae.agent = item.agent;
      ++ae.request_count;
      ae.prompt_tokens += item.prompt_tokens;
      ae.completion_tokens += item.completion_tokens;
      ae.reasoning_tokens += item.reasoning_tokens;
      ae.total_tokens += item_total_tokens;
      accumulate_prompt_breakdown(ae.composition, item);

      std::string grp_key;
      switch (req.group_by) {
        case policy::MetricsGroupBy::kTier:
          grp_key.assign(policy::trust_tier_label(item.trust_tier));
          break;
        case policy::MetricsGroupBy::kAgent:
          grp_key.assign(policy::agent_id_label(item.agent));
          break;
        case policy::MetricsGroupBy::kUpstream:
          grp_key = item.upstream_id.empty() ? "(blocked)" : item.upstream_id;
          break;
      }
      auto& ge = group_map[grp_key];
      ge.group_key = grp_key;
      ++ge.request_count;
      if (!item.allowed) {
        ++ge.blocked_count;
      }
      if (item.http_status == 429) {
        ++ge.upstream_429_count;
      }
      if (item.same_tier_failover) {
        ++ge.failover_attempts;
        if (item.allowed && item.http_status >= 200 && item.http_status < 400) {
          ++ge.failover_successes;
        }
      }
      ge.prompt_tokens += item.prompt_tokens;
      ge.completion_tokens += item.completion_tokens;
      ge.reasoning_tokens += item.reasoning_tokens;
      ge.cache_read_tokens += item.cache_read_tokens;
      ge.total_tokens += item_total_tokens;
      accumulate_prompt_breakdown(ge.composition, item);
    }

    if (!it->status().ok()) {
      error_out =
          "failed iterating cf_traffic_redacted for metrics: " +
          it->status().ToString();
      resp_out.error_code = policy::ControlPlaneErrorCode::kInternalError;
      resp_out.error_message = error_out;
      return false;
    }
  }

  // Finalize 429 same-tier failover success rate
  if (resp_out.same_tier_failover_attempts > 0) {
    const std::uint64_t bps =
        (resp_out.same_tier_failover_successes * 10000ULL +
         resp_out.same_tier_failover_attempts / 2ULL) /
        resp_out.same_tier_failover_attempts;
    resp_out.same_tier_failover_success_rate_bps = static_cast<std::uint32_t>(bps);
    resp_out.same_tier_failover_success_rate_pct = static_cast<double>(bps) / 100.0;
  }

  // Finalize window P99 gateway overhead
  if (!overhead_samples.empty()) {
    std::sort(overhead_samples.begin(), overhead_samples.end());
    const std::size_t n = overhead_samples.size();
    const std::size_t rank = (99u * n + 99u) / 100u;
    const std::size_t idx = (rank > 0) ? (rank - 1u) : 0u;
    resp_out.gateway_overhead_p99_us = overhead_samples[idx];
  }

  // Finalize overall composition (conserved 100.00% = 10000 bps)
  policy::finalize_prompt_composition_breakdown(resp_out.overall_composition);

  // Finalize 4-tier distribution shares (conserved 100.00% = 10000 bps)
  std::array<std::uint64_t, 4> tier_tokens{};
  for (std::size_t i = 0; i < 4; ++i) {
    tier_tokens[i] = resp_out.tier_distribution[i].total_tokens;
  }
  const auto tier_bps = policy::compute_conserved_ratio_bps<4>(tier_tokens);
  for (std::size_t i = 0; i < 4; ++i) {
    resp_out.tier_distribution[i].token_share_bps = tier_bps[i];
    resp_out.tier_distribution[i].token_share_pct =
        static_cast<double>(tier_bps[i]) / 100.0;
  }

  // Finalize per-Agent prompt composition breakdowns (conserved 100.00% per agent)
  resp_out.agent_breakdowns.reserve(agent_map.size());
  for (auto& [k, entry] : agent_map) {
    (void)k;
    policy::finalize_prompt_composition_breakdown(entry.composition);
    resp_out.agent_breakdowns.push_back(std::move(entry));
  }

  // Finalize dimension groups in deterministic order
  if (req.group_by == policy::MetricsGroupBy::kTier) {
    resp_out.groups.reserve(4);
    for (const auto tier : kOrderedTiers) {
      const std::string key(policy::trust_tier_label(tier));
      resp_out.groups.push_back(std::move(group_map[key]));
    }
  } else {
    resp_out.groups.reserve(group_map.size());
    for (auto& [k, entry] : group_map) {
      (void)k;
      resp_out.groups.push_back(std::move(entry));
    }
  }
  std::vector<std::uint64_t> grp_tokens;
  grp_tokens.reserve(resp_out.groups.size());
  for (auto& g : resp_out.groups) {
    policy::finalize_prompt_composition_breakdown(g.composition);
    grp_tokens.push_back(g.total_tokens);
  }
  const auto grp_bps = policy::compute_conserved_ratio_bps_vec(grp_tokens);
  for (std::size_t i = 0; i < resp_out.groups.size(); ++i) {
    resp_out.groups[i].token_share_bps = grp_bps[i];
    resp_out.groups[i].token_share_pct = static_cast<double>(grp_bps[i]) / 100.0;
  }

  resp_out.ok = true;
  resp_out.error_code = policy::ControlPlaneErrorCode::kOk;
  return true;
}

bool ControlPlaneStore::get_redacted_traffic_summary(std::string_view key,
                                                     std::string& value_out,
                                                     std::string& error_out) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  const rocksdb::Status st = db_->Get(
      rocksdb::ReadOptions(),
      cf_traffic_redacted_,
      rocksdb::Slice(key.data(), key.size()),
      &value_out);
  if (st.IsNotFound()) {
    return false;
  }
  if (!st.ok()) {
    error_out = "failed reading cf_traffic_redacted: " + st.ToString();
    return false;
  }
  return true;
}

bool ControlPlaneStore::put_cache_entry(std::string_view key,
                                        std::string_view value,
                                        std::uint32_t ttl_sec,
                                        std::string& error_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  const std::uint32_t effective_ttl =
      (ttl_sec == 0) ? opts_.cache_default_ttl_sec : ttl_sec;
  const std::int64_t expire_at =
      current_unix_ms() + static_cast<std::int64_t>(effective_ttl) * 1000LL;
  const std::string encoded = encode_ttl_cache_value(expire_at, value);
  const rocksdb::Status st = db_->Put(
      rocksdb::WriteOptions(),
      cf_cache_,
      rocksdb::Slice(key.data(), key.size()),
      rocksdb::Slice(encoded.data(), encoded.size()));
  if (!st.ok()) {
    error_out = "failed writing cf_cache: " + st.ToString();
    return false;
  }
  return true;
}

bool ControlPlaneStore::get_cache_entry(std::string_view key,
                                        std::string& value_out,
                                        std::string& error_out,
                                        std::int64_t now_unix_ms_override) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  std::string raw;
  const rocksdb::Status st = db_->Get(
      rocksdb::ReadOptions(),
      cf_cache_,
      rocksdb::Slice(key.data(), key.size()),
      &raw);
  if (st.IsNotFound()) {
    return false;
  }
  if (!st.ok()) {
    error_out = "failed reading cf_cache: " + st.ToString();
    return false;
  }
  std::int64_t expire_at = 0;
  std::string_view payload;
  if (!decode_ttl_cache_value(raw, expire_at, payload)) {
    return false;
  }
  const std::int64_t now_ms =
      (now_unix_ms_override > 0) ? now_unix_ms_override : current_unix_ms();
  if (expire_at > 0 && now_ms >= expire_at) {
    return false;
  }
  value_out.assign(payload);
  return true;
}

}  // namespace lexweir::cli
