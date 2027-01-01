#include "cli/agent_hosting.hpp"

#include <openssl/rand.h>
#include <simdjson.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace lexweir::cli {
namespace {

[[nodiscard]] std::int64_t current_unix_ms() noexcept {
  const auto now = std::chrono::system_clock::now();
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             now.time_since_epoch())
      .count();
}

[[nodiscard]] std::string base64_encode(std::string_view input) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((input.size() + 2) / 3) * 4);
  std::size_t i = 0;
  while (i + 3 <= input.size()) {
    const std::uint32_t triple =
        (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 1])) << 8) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 2]));
    out.push_back(kAlphabet[(triple >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3Fu]);
    out.push_back(kAlphabet[triple & 0x3Fu]);
    i += 3;
  }
  const std::size_t rem = input.size() - i;
  if (rem == 1) {
    const std::uint32_t v =
        static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16;
    out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2) {
    const std::uint32_t v =
        (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 1])) << 8);
    out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 6) & 0x3Fu]);
    out.push_back('=');
  }
  return out;
}

[[nodiscard]] int b64_val(unsigned char c) noexcept {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return 26 + (c - 'a');
  }
  if (c >= '0' && c <= '9') {
    return 52 + (c - '0');
  }
  if (c == '+') {
    return 62;
  }
  if (c == '/') {
    return 63;
  }
  return -1;
}

[[nodiscard]] bool base64_decode(std::string_view input, std::string& out) {
  out.clear();
  if (input.empty()) {
    return true;
  }
  if ((input.size() % 4) != 0) {
    return false;
  }
  out.reserve((input.size() / 4) * 3);
  for (std::size_t i = 0; i < input.size(); i += 4) {
    const int a = b64_val(static_cast<unsigned char>(input[i]));
    const int b = b64_val(static_cast<unsigned char>(input[i + 1]));
    if (a < 0 || b < 0) {
      out.clear();
      return false;
    }
    const bool pad_c = (input[i + 2] == '=');
    const bool pad_d = (input[i + 3] == '=');
    const int c = pad_c ? 0 : b64_val(static_cast<unsigned char>(input[i + 2]));
    const int d = pad_d ? 0 : b64_val(static_cast<unsigned char>(input[i + 3]));
    if ((!pad_c && c < 0) || (!pad_d && d < 0) || (pad_c && !pad_d)) {
      out.clear();
      return false;
    }
    const std::uint32_t triple = (static_cast<std::uint32_t>(a) << 18) |
                                 (static_cast<std::uint32_t>(b) << 12) |
                                 (static_cast<std::uint32_t>(c) << 6) |
                                 static_cast<std::uint32_t>(d);
    out.push_back(static_cast<char>((triple >> 16) & 0xFFu));
    if (!pad_c) {
      out.push_back(static_cast<char>((triple >> 8) & 0xFFu));
    }
    if (!pad_d) {
      out.push_back(static_cast<char>(triple & 0xFFu));
    }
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

[[nodiscard]] bool read_regular_file_no_symlink(const std::string& path,
                                                bool& existed_out,
                                                std::string& content_out,
                                                std::string& error_out) {
  existed_out = false;
  content_out.clear();

  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0) {
    if (errno == ENOENT) {
      return true;
    }
    error_out = "lstat failed on '" + path + "': " + std::strerror(errno);
    return false;
  }
  if (S_ISLNK(st.st_mode)) {
    error_out = "refusing to read symlink agent config '" + path + "'";
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    error_out = "agent config path '" + path + "' is not a regular file";
    return false;
  }

  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    error_out = "cannot open '" + path + "': " + std::strerror(errno);
    return false;
  }
  std::array<char, 4096> buf{};
  for (;;) {
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      (void)::close(fd);
      error_out = "read failed on '" + path + "': " + std::strerror(errno);
      return false;
    }
    if (n == 0) {
      break;
    }
    content_out.append(buf.data(), static_cast<std::size_t>(n));
    if (content_out.size() > 2 * 1024 * 1024) {
      (void)::close(fd);
      error_out = "agent config file exceeds 2 MiB safety cap";
      return false;
    }
  }
  (void)::close(fd);
  existed_out = true;
  return true;
}

[[nodiscard]] bool write_atomic_file_no_symlink(const std::string& dest_path,
                                                std::string_view content,
                                                std::string& error_out) {
  const std::filesystem::path p(dest_path);
  if (p.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    if (ec) {
      error_out = "cannot create parent directory for '" + dest_path +
                  "': " + ec.message();
      return false;
    }
  }

  struct stat dst_st {};
  mode_t target_mode = 0600;
  if (::lstat(dest_path.c_str(), &dst_st) == 0) {
    if (S_ISLNK(dst_st.st_mode)) {
      error_out = "refusing to overwrite symlink '" + dest_path + "'";
      return false;
    }
    if (!S_ISREG(dst_st.st_mode)) {
      error_out = "destination '" + dest_path + "' is not a regular file";
      return false;
    }
    target_mode = static_cast<mode_t>(dst_st.st_mode & 0777);
  }

  std::array<unsigned char, 8> rnd{};
  if (RAND_bytes(rnd.data(), static_cast<int>(rnd.size())) != 1) {
    error_out = "RAND_bytes failed for atomic temp file";
    return false;
  }
  static constexpr char kHex[] = "0123456789abcdef";
  std::string suffix;
  suffix.reserve(16);
  for (unsigned char b : rnd) {
    suffix.push_back(kHex[(b >> 4) & 0x0Fu]);
    suffix.push_back(kHex[b & 0x0Fu]);
  }
  const std::string tmp_path = dest_path + ".lexw.tmp." + suffix;
  const int fd = ::open(
      tmp_path.c_str(),
      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
      target_mode);
  if (fd < 0) {
    error_out = "failed opening exclusive temp file '" + tmp_path +
                "': " + std::strerror(errno);
    return false;
  }
  (void)::fchmod(fd, target_mode);

  std::size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      error_out = "write failed on '" + tmp_path + "': " + std::strerror(errno);
      (void)::close(fd);
      (void)::unlink(tmp_path.c_str());
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  (void)::fsync(fd);
  (void)::close(fd);

  if (::lstat(dest_path.c_str(), &dst_st) == 0 && S_ISLNK(dst_st.st_mode)) {
    (void)::unlink(tmp_path.c_str());
    error_out = "refusing to overwrite symlink '" + dest_path + "'";
    return false;
  }
  if (::rename(tmp_path.c_str(), dest_path.c_str()) != 0) {
    error_out = "rename failed '" + tmp_path + "' -> '" + dest_path +
                "': " + std::strerror(errno);
    (void)::unlink(tmp_path.c_str());
    return false;
  }
  return true;
}

[[nodiscard]] std::vector<std::string> split_lines(std::string_view text) {
  std::vector<std::string> lines;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos) {
      lines.emplace_back(text.substr(pos));
      break;
    }
    lines.emplace_back(text.substr(pos, nl - pos));
    pos = nl + 1;
  }
  return lines;
}

// Re-serializes a top-level JSON object while updating/inserting string keys in
// either the root object or a nested `"env"` object without dropping unrelated keys.
[[nodiscard]] bool patch_json_config_object(
    std::string_view existing_json,
    const std::vector<std::pair<std::string, std::string>>& root_string_updates,
    const std::vector<std::pair<std::string, std::string>>& env_string_updates,
    std::string& patched_out,
    std::string& error_out) {
  std::vector<std::pair<std::string, std::string>> preserved_root_raw;
  std::vector<std::pair<std::string, std::string>> preserved_env_raw;

  std::string trimmed(existing_json);
  while (!trimmed.empty() &&
         (trimmed.front() == ' ' || trimmed.front() == '\t' ||
          trimmed.front() == '\r' || trimmed.front() == '\n')) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() &&
         (trimmed.back() == ' ' || trimmed.back() == '\t' ||
          trimmed.back() == '\r' || trimmed.back() == '\n')) {
    trimmed.pop_back();
  }

  if (!trimmed.empty()) {
    simdjson::dom::parser dom_parser;
    simdjson::dom::element root_el;
    if (dom_parser.parse(trimmed).get(root_el) != simdjson::SUCCESS ||
        !root_el.is_object()) {
      error_out = "existing agent JSON config must be a valid JSON object";
      return false;
    }
    simdjson::dom::object root_obj = root_el.get_object().value();
    for (auto [k, v] : root_obj) {
      const std::string key(k);
      if (key == "env" && !env_string_updates.empty()) {
        if (v.is_object()) {
          simdjson::dom::object env_obj = v.get_object().value();
          for (auto [ek, ev] : env_obj) {
            const std::string env_key(ek);
            const bool overridden = std::any_of(
                env_string_updates.begin(),
                env_string_updates.end(),
                [&](const auto& kv) { return kv.first == env_key; });
            if (!overridden) {
              preserved_env_raw.emplace_back(env_key, simdjson::minify(ev));
            }
          }
        }
        // Always omit the old "env" key (even when null/non-object) because a
        // fresh "env" object is serialized below; prevents duplicate "env" keys.
        continue;
      }
      const bool overridden = std::any_of(
          root_string_updates.begin(),
          root_string_updates.end(),
          [&](const auto& kv) { return kv.first == key; });
      if (!overridden) {
        preserved_root_raw.emplace_back(key, simdjson::minify(v));
      }
    }
  }

  std::string out = "{\n";
  bool first_root = true;
  auto append_root_entry = [&](std::string_view k, std::string_view raw_json_val) {
    if (!first_root) {
      out.append(",\n");
    }
    first_root = false;
    out.append("  ");
    json_append_escaped(out, k);
    out.append(": ");
    out.append(raw_json_val);
  };

  for (const auto& [k, raw_v] : preserved_root_raw) {
    append_root_entry(k, raw_v);
  }
  for (const auto& [k, str_v] : root_string_updates) {
    std::string quoted;
    json_append_escaped(quoted, str_v);
    append_root_entry(k, quoted);
  }

  if (!env_string_updates.empty()) {
    if (!first_root) {
      out.append(",\n");
    }
    first_root = false;
    out.append("  \"env\": {\n");
    bool first_env = true;
    for (const auto& [ek, raw_ev] : preserved_env_raw) {
      if (!first_env) {
        out.append(",\n");
      }
      first_env = false;
      out.append("    ");
      json_append_escaped(out, ek);
      out.append(": ");
      out.append(raw_ev);
    }
    for (const auto& [ek, str_ev] : env_string_updates) {
      if (!first_env) {
        out.append(",\n");
      }
      first_env = false;
      out.append("    ");
      json_append_escaped(out, ek);
      out.append(": ");
      json_append_escaped(out, str_ev);
    }
    out.append("\n  }");
  }

  out.append("\n}\n");
  patched_out = std::move(out);
  return true;
}

[[nodiscard]] std::string patch_codex_toml(std::string_view existing_toml,
                                           std::string_view codex_base_url) {
  const std::vector<std::string> lines = split_lines(existing_toml);
  std::ostringstream oss;
  bool replaced = false;
  bool in_top_level = true;
  for (const std::string& line : lines) {
    std::string_view sv(line);
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
      sv.remove_prefix(1);
    }
    if (!sv.empty() && sv.front() == '[') {
      if (in_top_level && !replaced) {
        oss << "openai_base_url = \"" << codex_base_url << "\"\n";
        replaced = true;
      }
      in_top_level = false;
    }
    if (in_top_level &&
        (sv.rfind("openai_base_url", 0) == 0 || sv.rfind("base_url", 0) == 0)) {
      const std::size_t eq = sv.find('=');
      if (eq != std::string_view::npos) {
        std::string_view key = sv.substr(0, eq);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) {
          key.remove_suffix(1);
        }
        if (key == "openai_base_url" || key == "base_url") {
          if (!replaced) {
            oss << key << " = \"" << codex_base_url << "\"\n";
            replaced = true;
          }
          continue;
        }
      }
    }
    oss << line << "\n";
  }
  if (!replaced) {
    oss << "openai_base_url = \"" << codex_base_url << "\"\n";
  }
  return oss.str();
}

[[nodiscard]] bool generate_proposed_agent_config(
    policy::AgentId agent,
    std::string_view listen_host,
    std::uint16_t listen_port,
    std::string_view existing_content,
    std::string& proposed_out,
    std::string& error_out) {
  const std::string host =
      listen_host.empty() ? "127.0.0.1" : std::string(listen_host);
  const std::string base = "http://" + host + ":" + std::to_string(listen_port);

  switch (agent) {
    case policy::AgentId::kZCode:
      return patch_json_config_object(
          existing_content,
          {
              {"openaiBaseUrl", base + "/agent/zcode/v1"},
              {"anthropicBaseUrl", base + "/agent/zcode"},
          },
          {},
          proposed_out,
          error_out);
    case policy::AgentId::kClaudeCode:
      return patch_json_config_object(
          existing_content,
          {},
          {{"ANTHROPIC_BASE_URL", base + "/agent/claude"}},
          proposed_out,
          error_out);
    case policy::AgentId::kCodexCli:
      proposed_out = patch_codex_toml(existing_content, base + "/agent/codex/v1");
      return true;
    case policy::AgentId::kGeminiCli:
      return patch_json_config_object(
          existing_content,
          {},
          {{"GEMINI_API_BASE_URL", base + "/agent/gemini"}},
          proposed_out,
          error_out);
    case policy::AgentId::kOpenAiGeneric:
    case policy::AgentId::kUnknown:
      error_out = "unsupported agent for reversible config hosting";
      return false;
  }
  error_out = "unsupported agent";
  return false;
}

}  // namespace

std::string resolve_agent_config_path(policy::AgentId agent,
                                      const AgentHostingOptions& opts) {
  if (!opts.target_path_override.empty()) {
    return opts.target_path_override;
  }
  std::filesystem::path home;
  if (!opts.home_dir_override.empty()) {
    home = std::filesystem::path(opts.home_dir_override);
  } else {
    const char* env_home = std::getenv("HOME");
    home = (env_home != nullptr && env_home[0] != '\0')
               ? std::filesystem::path(env_home)
               : std::filesystem::temp_directory_path();
  }

  switch (agent) {
    case policy::AgentId::kZCode:
      return (home / ".zcode" / "v2" / "config.json").string();
    case policy::AgentId::kClaudeCode:
      return (home / ".claude" / "settings.json").string();
    case policy::AgentId::kCodexCli:
      return (home / ".codex" / "config.toml").string();
    case policy::AgentId::kGeminiCli:
      return (home / ".gemini" / "settings.json").string();
    case policy::AgentId::kOpenAiGeneric:
    case policy::AgentId::kUnknown:
      return {};
  }
  return {};
}

std::string build_unified_diff(std::string_view label_before,
                               std::string_view label_after,
                               std::string_view before_text,
                               std::string_view after_text) {
  const auto a = split_lines(before_text);
  const auto b = split_lines(after_text);

  std::ostringstream oss;
  oss << "--- " << label_before << "\n";
  oss << "+++ " << label_after << "\n";

  if (a == b) {
    return oss.str();
  }

  // LCS-based unified diff for clean exact line-by-line additions/deletions.
  const std::size_t n = a.size();
  const std::size_t m = b.size();
  std::vector<std::vector<std::size_t>> dp(n + 1, std::vector<std::size_t>(m + 1, 0));
  for (std::size_t i = n; i > 0; --i) {
    for (std::size_t j = m; j > 0; --j) {
      if (a[i - 1] == b[j - 1]) {
        dp[i - 1][j - 1] = dp[i][j] + 1;
      } else {
        dp[i - 1][j - 1] = std::max(dp[i][j - 1], dp[i - 1][j]);
      }
    }
  }

  oss << "@@ -1," << n << " +1," << m << " @@\n";
  std::size_t i = 0;
  std::size_t j = 0;
  while (i < n || j < m) {
    if (i < n && j < m && a[i] == b[j]) {
      oss << " " << a[i] << "\n";
      ++i;
      ++j;
    } else if (i < n && (j == m || dp[i + 1][j] >= dp[i][j + 1])) {
      oss << "-" << a[i] << "\n";
      ++i;
    } else {
      oss << "+" << b[j] << "\n";
      ++j;
    }
  }
  return oss.str();
}

AgentHostingDiffPreview preview_agent_hosting(policy::AgentId agent,
                                              std::string_view listen_host,
                                              std::uint16_t listen_port,
                                              const AgentHostingOptions& opts) {
  AgentHostingDiffPreview out;
  out.agent = agent;
  out.target_path = resolve_agent_config_path(agent, opts);
  if (out.target_path.empty()) {
    out.error_message = "unsupported agent for reversible hosting";
    return out;
  }

  std::string current_bytes;
  if (!read_regular_file_no_symlink(
          out.target_path, out.file_existed, current_bytes, out.error_message)) {
    return out;
  }
  out.original_sha256 = compute_bytes_sha256_hex(current_bytes);

  if (!generate_proposed_agent_config(agent,
                                      listen_host,
                                      listen_port,
                                      current_bytes,
                                      out.proposed_content,
                                      out.error_message)) {
    return out;
  }
  out.proposed_sha256 = compute_bytes_sha256_hex(out.proposed_content);
  out.unified_diff = build_unified_diff(out.target_path + " (original)",
                                        out.target_path + " (lexweir-managed)",
                                        current_bytes,
                                        out.proposed_content);
  out.ok = true;
  return out;
}

AgentHostingApplyResult apply_agent_hosting(ControlPlaneStore& store,
                                            policy::AgentId agent,
                                            std::string_view listen_host,
                                            std::uint16_t listen_port,
                                            const AgentHostingOptions& opts) {
  AgentHostingApplyResult out;
  out.agent = agent;

  const AgentHostingStatusReport current_status =
      inspect_agent_hosting_status(store, agent, opts);
  if (!current_status.ok) {
    out.error_message = current_status.error_message;
    return out;
  }
  if (current_status.state == AgentHostingState::kDrift && !opts.force_overwrite_drift) {
    out.state = AgentHostingState::kDrift;
    out.target_path = current_status.target_path;
    out.original_sha256 = current_status.original_sha256;
    out.managed_sha256 = current_status.managed_sha256;
    out.error_message =
        "external agent config has drifted since hosting; restore or pass force_overwrite_drift";
    return out;
  }

  const AgentHostingDiffPreview preview =
      preview_agent_hosting(agent, listen_host, listen_port, opts);
  if (!preview.ok) {
    out.error_message = preview.error_message;
    return out;
  }

  // Preserve original unhosted backup if already hosted, otherwise capture fresh original backup.
  std::string err;
  auto existing_backup = store.load_agent_backup(agent, err);
  if (!err.empty()) {
    out.error_message = err;
    return out;
  }

  AgentHostingBackupRecord backup;
  if (existing_backup.has_value()) {
    backup = *existing_backup;
    backup.target_path = preview.target_path;
    backup.managed_sha256 = preview.proposed_sha256;
    backup.hosted_at_ms = current_unix_ms();
  } else {
    bool existed = false;
    std::string raw_orig;
    if (!read_regular_file_no_symlink(
            preview.target_path, existed, raw_orig, out.error_message)) {
      return out;
    }
    backup.agent = agent;
    backup.target_path = preview.target_path;
    backup.existed = existed;
    backup.original_sha256 = compute_bytes_sha256_hex(raw_orig);
    backup.managed_sha256 = preview.proposed_sha256;
    backup.original_content_b64 = base64_encode(raw_orig);
    backup.hosted_at_ms = current_unix_ms();
  }

  // CRITICAL ORDER: persist backup + SHA-256 into cf_config BEFORE modifying disk!
  if (!store.save_agent_backup(backup, out.error_message)) {
    return out;
  }

  if (!write_atomic_file_no_symlink(
          preview.target_path, preview.proposed_content, out.error_message)) {
    std::string rollback_err;
    if (existing_backup.has_value()) {
      (void)store.save_agent_backup(*existing_backup, rollback_err);
    } else {
      (void)store.delete_agent_backup(agent, rollback_err);
    }
    return out;
  }

  out.ok = true;
  out.state = AgentHostingState::kManaged;
  out.target_path = preview.target_path;
  out.original_sha256 = backup.original_sha256;
  out.managed_sha256 = backup.managed_sha256;
  out.unified_diff = preview.unified_diff;
  return out;
}

AgentHostingStatusReport inspect_agent_hosting_status(
    const ControlPlaneStore& store,
    policy::AgentId agent,
    const AgentHostingOptions& opts) {
  AgentHostingStatusReport out;
  out.agent = agent;

  std::string err;
  const auto backup = store.load_agent_backup(agent, err);
  if (!err.empty()) {
    out.error_message = err;
    return out;
  }

  if (!backup.has_value()) {
    out.target_path = resolve_agent_config_path(agent, opts);
    if (out.target_path.empty()) {
      out.error_message = "unsupported agent";
      return out;
    }
    std::string raw;
    if (!read_regular_file_no_symlink(
            out.target_path, out.file_exists, raw, out.error_message)) {
      return out;
    }
    out.current_sha256 = compute_bytes_sha256_hex(raw);
    out.state = AgentHostingState::kUnmanaged;
    out.ok = true;
    return out;
  }

  out.target_path = opts.target_path_override.empty() ? backup->target_path
                                                     : opts.target_path_override;
  out.original_sha256 = backup->original_sha256;
  out.managed_sha256 = backup->managed_sha256;

  std::string raw;
  if (!read_regular_file_no_symlink(
          out.target_path, out.file_exists, raw, out.error_message)) {
    return out;
  }
  out.current_sha256 = compute_bytes_sha256_hex(raw);

  if (!out.file_exists || out.current_sha256 != backup->managed_sha256) {
    out.state = AgentHostingState::kDrift;
  } else {
    out.state = AgentHostingState::kManaged;
  }
  out.ok = true;
  return out;
}

AgentHostingRestoreResult restore_agent_hosting(ControlPlaneStore& store,
                                                policy::AgentId agent,
                                                const AgentHostingOptions& opts) {
  AgentHostingRestoreResult out;
  out.agent = agent;

  std::string err;
  const auto backup = store.load_agent_backup(agent, err);
  if (!err.empty()) {
    out.error_message = err;
    return out;
  }
  if (!backup.has_value()) {
    out.error_message = "no hosting backup found in cf_config for agent";
    return out;
  }

  out.target_path = opts.target_path_override.empty() ? backup->target_path
                                                     : opts.target_path_override;
  out.restored_file_existed = backup->existed;
  out.expected_original_sha256 = backup->original_sha256;

  if (backup->existed) {
    std::string orig_bytes;
    if (!base64_decode(backup->original_content_b64, orig_bytes)) {
      out.error_message = "corrupt base64 original content in cf_config backup";
      return out;
    }
    if (compute_bytes_sha256_hex(orig_bytes) != backup->original_sha256) {
      out.error_message = "backup SHA-256 integrity mismatch before restore";
      return out;
    }
    if (!write_atomic_file_no_symlink(
            out.target_path, orig_bytes, out.error_message)) {
      return out;
    }

    bool verify_exists = false;
    std::string verify_bytes;
    if (!read_regular_file_no_symlink(
            out.target_path, verify_exists, verify_bytes, out.error_message)) {
      return out;
    }
    out.restored_sha256 = compute_bytes_sha256_hex(verify_bytes);
    if (!verify_exists || out.restored_sha256 != backup->original_sha256) {
      out.error_message = "post-restore SHA-256 verification mismatch";
      return out;
    }
  } else {
    struct stat st {};
    if (::lstat(out.target_path.c_str(), &st) == 0) {
      if (S_ISLNK(st.st_mode)) {
        out.error_message = "refusing to unlink symlink during restore";
        return out;
      }
      if (::unlink(out.target_path.c_str()) != 0 && errno != ENOENT) {
        out.error_message = "failed removing hosted config '" + out.target_path +
                            "': " + std::strerror(errno);
        return out;
      }
    }
    out.restored_sha256 = compute_bytes_sha256_hex("");
  }

  if (!store.delete_agent_backup(agent, out.error_message)) {
    return out;
  }

  out.ok = true;
  return out;
}

}  // namespace lexweir::cli
