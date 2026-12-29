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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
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

}  // namespace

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

bool ControlPlaneStore::put_audit_meta_entry(std::string_view key,
                                             std::string_view json_meta,
                                             std::string& error_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  const rocksdb::Status st = db_->Put(
      rocksdb::WriteOptions(),
      cf_audit_meta_,
      rocksdb::Slice(key.data(), key.size()),
      rocksdb::Slice(json_meta.data(), json_meta.size()));
  if (!st.ok()) {
    error_out = "failed writing cf_audit_meta: " + st.ToString();
    return false;
  }
  return true;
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

bool ControlPlaneStore::put_redacted_traffic_summary(
    std::string_view key,
    std::string_view redacted_summary,
    std::string& error_out) {
  // Defense-in-depth: refuse unredacted private key blocks in cf_traffic_redacted.
  if (redacted_summary.find("-----BEGIN ") != std::string_view::npos &&
      redacted_summary.find("PRIVATE KEY-----") != std::string_view::npos) {
    error_out = "cf_traffic_redacted rejects unredacted private key plaintext";
    return false;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (db_ == nullptr) {
    error_out = "ControlPlaneStore is not open";
    return false;
  }
  const rocksdb::Status st = db_->Put(
      rocksdb::WriteOptions(),
      cf_traffic_redacted_,
      rocksdb::Slice(key.data(), key.size()),
      rocksdb::Slice(redacted_summary.data(), redacted_summary.size()));
  if (!st.ok()) {
    error_out = "failed writing cf_traffic_redacted: " + st.ToString();
    return false;
  }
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
