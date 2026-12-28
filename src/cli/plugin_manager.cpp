#include "cli/plugin_manager.hpp"

#include "core/secure_zero.hpp"
#include "net/http_message.hpp"
#include "net/upstream_pool.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <simdjson.h>

#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <random>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#if defined(__APPLE__) || defined(__linux__)
#include <termios.h>
#endif
#include <thread>
#include <unistd.h>

extern char** environ;

namespace lexweir::cli {
namespace {

static constexpr std::string_view kPinnedGeminiWebVersion = "v0.2.4";
static constexpr std::string_view kInstalledBinaryName = "gemini-web2api";
static constexpr std::string_view kLegacyBinaryName = "gemini-web2api-go";
static constexpr std::string_view kInstallManifestName = "gemini-web2api.manifest.json";

[[nodiscard]] std::string build_release_asset_endpoint(std::string_view asset_name) {
  std::string u;
  u.reserve(128);
  u.append("https");
  u.append("://");
  u.append("github");
  u.append(".com/Mag1cFall/Gemini-Web2API/releases/download/");
  u.append(kPinnedGeminiWebVersion);
  u.push_back('/');
  u.append(asset_name);
  return u;
}

[[nodiscard]] std::string generate_csprng_hex(std::size_t num_bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::vector<unsigned char> buf(num_bytes, 0);
  if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1) {
    std::random_device rd;
    for (std::size_t i = 0; i < num_bytes; ++i) {
      buf[i] = static_cast<unsigned char>(rd() & 0xFFu);
    }
  }
  std::string out;
  out.reserve(num_bytes * 2);
  for (unsigned char b : buf) {
    out.push_back(kHex[(b >> 4) & 0x0F]);
    out.push_back(kHex[b & 0x0F]);
  }
  core::secure_zero(buf.data(), buf.size());
  return out;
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

[[nodiscard]] bool write_atomic_0600_file(const std::string& dest_path,
                                          std::string_view content,
                                          std::string& error_out) {
  const std::string tmp_path = dest_path + ".tmp." + generate_csprng_hex(8);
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

[[nodiscard]] bool ensure_dir_0700(const std::filesystem::path& p,
                                   std::string& error_out) {
  std::error_code ec;
  std::filesystem::create_directories(p, ec);
  if (ec) {
    error_out = "cannot create directory '" + p.string() + "': " + ec.message();
    return false;
  }
  struct stat st {};
  if (::lstat(p.c_str(), &st) != 0) {
    error_out = "lstat failed on '" + p.string() + "': " + std::strerror(errno);
    return false;
  }
  if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
    error_out = "plugin directory '" + p.string() + "' must not be a symlink";
    return false;
  }
  if (st.st_uid != ::geteuid()) {
    error_out = "plugin directory '" + p.string() + "' is not owned by current user";
    return false;
  }
  (void)::chmod(p.c_str(), 0700);
  return true;
}

[[nodiscard]] bool validate_proxy_url_arg(std::string_view proxy_url,
                                          std::string& error_out) {
  if (proxy_url.empty()) {
    return true;
  }
  if (proxy_url.front() == '-') {
    error_out = "invalid --proxy value (must not begin with '-')";
    return false;
  }
  for (unsigned char c : proxy_url) {
    if (c <= 0x20 || c == 0x7F) {
      error_out = "invalid --proxy value (contains whitespace or control characters)";
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool constant_time_sha256_eq(std::string_view actual_hex,
                                           std::string_view expected_hex) noexcept {
  if (actual_hex.size() != 64 || expected_hex.size() != 64) {
    return false;
  }
  std::array<char, 64> a{};
  std::array<char, 64> b{};
  for (std::size_t i = 0; i < 64; ++i) {
    a[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(actual_hex[i])));
    b[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(expected_hex[i])));
  }
  return CRYPTO_memcmp(a.data(), b.data(), 64) == 0;
}

[[nodiscard]] bool cookie_contains_token_name(std::string_view raw_cookie,
                                              std::string_view want_name) noexcept {
  std::size_t pos = 0;
  while (pos < raw_cookie.size()) {
    const std::size_t semi = raw_cookie.find(';', pos);
    std::string_view seg = (semi == std::string_view::npos)
                               ? raw_cookie.substr(pos)
                               : raw_cookie.substr(pos, semi - pos);
    pos = (semi == std::string_view::npos) ? raw_cookie.size() : (semi + 1);

    while (!seg.empty() &&
           (seg.front() == ' ' || seg.front() == '\t' || seg.front() == '\r' ||
            seg.front() == '\n')) {
      seg.remove_prefix(1);
    }
    static constexpr std::string_view kCookieHdr = "cookie:";
    if (seg.size() >= kCookieHdr.size()) {
      bool hdr_match = true;
      for (std::size_t i = 0; i < kCookieHdr.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(seg[i])) != kCookieHdr[i]) {
          hdr_match = false;
          break;
        }
      }
      if (hdr_match) {
        seg.remove_prefix(kCookieHdr.size());
        while (!seg.empty() && (seg.front() == ' ' || seg.front() == '\t')) {
          seg.remove_prefix(1);
        }
      }
    }

    const std::size_t eq = seg.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string_view k = seg.substr(0, eq);
    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) {
      k.remove_suffix(1);
    }
    std::string_view v = seg.substr(eq + 1);
    while (!v.empty() &&
           (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' ||
            v.back() == '\n')) {
      v.remove_suffix(1);
    }
    if (k == want_name && !v.empty()) {
      return true;
    }
  }
  return false;
}

struct LoopbackHttpResponse {
  bool connected{false};
  std::uint16_t status{0};
  std::vector<net::HttpHeader> headers;
  std::string body;
};

[[nodiscard]] bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] LoopbackHttpResponse loopback_http_request(
    std::uint16_t port,
    std::string_view method,
    std::string_view path,
    std::string_view bearer_token,
    std::string_view json_body,
    int timeout_ms = 5000,
    std::string_view cookie_header = {}) {
  LoopbackHttpResponse res{};
  net::UpstreamPool pool;
  net::UpstreamTargetSpec spec;
  spec.host = "127.0.0.1";
  spec.port = port;
  spec.use_tls = false;
  spec.verify_peer_cert = false;

  auto acq = pool.acquire(spec, timeout_ms);
  if (!acq.conn.valid()) {
    return res;
  }
  res.connected = true;

  std::string req;
  req.reserve(256 + json_body.size() + cookie_header.size());
  req.append(method);
  req.push_back(' ');
  req.append(path);
  req.append(" HTTP/1.1\r\nHost: 127.0.0.1:");
  req.append(std::to_string(port));
  req.append("\r\nConnection: close\r\nAccept-Encoding: identity\r\n");
  if (!bearer_token.empty()) {
    req.append("Authorization: Bearer ");
    req.append(bearer_token);
    req.append("\r\n");
  }
  if (!cookie_header.empty()) {
    req.append("Cookie: ");
    req.append(cookie_header);
    req.append("\r\n");
  }
  if (!json_body.empty()) {
    req.append("Content-Type: application/json\r\n");
  }
  req.append("Content-Length: ");
  req.append(std::to_string(json_body.size()));
  req.append("\r\n\r\n");
  req.append(json_body);

  if (acq.conn.write_all(
          std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(req.data()), req.size()),
          timeout_ms) != net::StreamIoStatus::kOk) {
    core::secure_zero(req.data(), req.size());
    return res;
  }
  core::secure_zero(req.data(), req.size());

  struct Acc {
    std::string body;
    static int on_chunk(void* ctx, std::span<const std::byte> s) noexcept {
      static_cast<Acc*>(ctx)->body.append(
          reinterpret_cast<const char*>(s.data()), s.size());
      return 0;
    }
  } acc;

  net::HttpResponseStreamParser parser(&Acc::on_chunk, &acc);
  std::array<std::byte, 4096> buf{};
  while (!parser.message_complete()) {
    const auto rd = acq.conn.read_some(buf, timeout_ms);
    if (rd.status == net::StreamIoStatus::kEof) {
      (void)parser.finish_eof();
      break;
    }
    if (rd.status != net::StreamIoStatus::kOk) {
      break;
    }
    if (!parser.feed(std::span<const std::byte>(buf.data(), rd.bytes_transferred))) {
      break;
    }
  }

  res.status = parser.status_code();
  res.headers = parser.headers();
  res.body = std::move(acc.body);
  return res;
}

[[nodiscard]] int run_subprocess_blocking(const std::vector<std::string>& args) {
  if (args.empty()) {
    return -1;
  }
  std::vector<char*> argv_ptrs;
  argv_ptrs.reserve(args.size() + 1);
  for (const auto& s : args) {
    argv_ptrs.push_back(const_cast<char*>(s.c_str()));
  }
  argv_ptrs.push_back(nullptr);

  pid_t pid = -1;
  if (::posix_spawnp(&pid, argv_ptrs[0], nullptr, nullptr, argv_ptrs.data(), environ) !=
      0) {
    return -1;
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return -1;
    }
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return -1;
}

[[nodiscard]] bool is_loopback_host_str(std::string_view h) noexcept {
  return h == "127.0.0.1" || h == "localhost" || h == "::1";
}

[[nodiscard]] bool try_load_existing_plugin_secrets(const std::string& plugin_dir,
                                                    ManagedPluginSecrets& secrets_out) {
  const std::filesystem::path secrets_path = std::filesystem::path(plugin_dir) / "secrets.json";
  struct stat st {};
  if (::lstat(secrets_path.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
    return false;
  }
  std::ifstream ifs(secrets_path, std::ios::binary);
  if (!ifs.is_open()) {
    return false;
  }
  std::string raw((std::istreambuf_iterator<char>(ifs)),
                  std::istreambuf_iterator<char>());
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  std::string_view ak{};
  std::string_view at{};
  bool loaded = false;
  if (parser.parse(raw).get(doc) == simdjson::SUCCESS &&
      doc["api_key"].get_string().get(ak) == simdjson::SUCCESS &&
      (doc["admin_password"].get_string().get(at) == simdjson::SUCCESS ||
       doc["admin_token"].get_string().get(at) == simdjson::SUCCESS) &&
      ak.size() >= 16 && at.size() >= 16) {
    secrets_out.api_key.assign(ak);
    secrets_out.admin_token.assign(at);
    loaded = true;
  }
  core::secure_zero(raw.data(), raw.size());
  return loaded;
}

// Loads or creates 0600 secrets.json without touching config.json (used during
// side-effect-safe policy token binding on SIGHUP reloads).
[[nodiscard]] bool load_or_create_plugin_secrets(const std::string& plugin_dir,
                                                 ManagedPluginSecrets& secrets_out,
                                                 std::string& error_out) {
  const std::filesystem::path root(plugin_dir);
  if (!ensure_dir_0700(root, error_out)) {
    return false;
  }
  const std::string secrets_path = (root / "secrets.json").string();
  if (try_load_existing_plugin_secrets(plugin_dir, secrets_out)) {
    (void)::chmod(secrets_path.c_str(), 0600);
    return true;
  }

  secrets_out.api_key = "sk-lexw-sidecar-" + generate_csprng_hex(16);
  secrets_out.admin_token = "adm-lexw-" + generate_csprng_hex(16);
  std::string sec_json = "{\n  \"api_key\": ";
  json_append_escaped(sec_json, secrets_out.api_key);
  sec_json.append(",\n  \"admin_password\": ");
  json_append_escaped(sec_json, secrets_out.admin_token);
  sec_json.append("\n}\n");
  const bool ok = write_atomic_0600_file(secrets_path, sec_json, error_out);
  core::secure_zero(sec_json.data(), sec_json.size());
  return ok;
}

static constexpr std::size_t kMaxCookieInputBytes = 65536;

void trim_cookie_input_inplace(std::string& s) {
  std::size_t start = 0;
  while (start < s.size() &&
         (static_cast<unsigned char>(s[start]) <= 0x20 ||
          static_cast<unsigned char>(s[start]) == 0x7F)) {
    ++start;
  }
  std::size_t end = s.size();
  while (end > start &&
         (static_cast<unsigned char>(s[end - 1]) <= 0x20 ||
          static_cast<unsigned char>(s[end - 1]) == 0x7F)) {
    --end;
  }
  if (start == 0 && end == s.size()) {
    return;
  }
  std::string trimmed(s.data() + start, end - start);
  core::secure_zero(s.data(), s.size());
  s = std::move(trimmed);
}

struct ScopedStringWipe {
  std::string& ref;
  ~ScopedStringWipe() noexcept {
    if (!ref.empty()) {
      core::secure_zero(ref.data(), ref.size());
      ref.clear();
    }
  }
};

#if defined(__APPLE__) || defined(__linux__)
class TermiosRawLineGuard {
 public:
  explicit TermiosRawLineGuard(int fd) noexcept : fd_(fd) {
    if (::tcgetattr(fd_, &orig_) != 0) {
      return;
    }
    struct termios raw = orig_;
    raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (::tcsetattr(fd_, TCSANOW, &raw) == 0) {
      active_ = true;
    }
  }

  TermiosRawLineGuard(const TermiosRawLineGuard&) = delete;
  TermiosRawLineGuard& operator=(const TermiosRawLineGuard&) = delete;

  ~TermiosRawLineGuard() noexcept {
    if (active_) {
      (void)::tcsetattr(fd_, TCSANOW, &orig_);
    }
  }

 private:
  int fd_{-1};
  struct termios orig_{};
  bool active_{false};
};
#endif

[[nodiscard]] bool read_cookie_from_stdin(std::string& out,
                                          std::string& error_out) {
  out.clear();
#if defined(__APPLE__) || defined(__linux__)
  if (::isatty(STDIN_FILENO) != 0) {
    TermiosRawLineGuard guard(STDIN_FILENO);
    const bool ok = read_raw_multiline_paste_from_fd(STDIN_FILENO, out, error_out, 25);
    std::fputc('\n', stderr);
    return ok;
  }
#endif

  std::array<char, 4096> buf{};
  while (std::cin.read(buf.data(), static_cast<std::streamsize>(buf.size())) ||
         std::cin.gcount() > 0) {
    const auto n = static_cast<std::size_t>(std::cin.gcount());
    if (out.size() + n > kMaxCookieInputBytes) {
      core::secure_zero(buf.data(), buf.size());
      core::secure_zero(out.data(), out.size());
      out.clear();
      error_out = "cookie input exceeds 65536-byte safety limit";
      return false;
    }
    out.append(buf.data(), n);
  }
  core::secure_zero(buf.data(), buf.size());
  trim_cookie_input_inplace(out);
  return true;
}

[[nodiscard]] bool read_cookie_from_clipboard(std::string& out,
                                              std::string& error_out) {
  out.clear();
#if defined(__APPLE__)
  int pipefd[2]{-1, -1};
  if (::pipe(pipefd) != 0) {
    error_out = std::string("pipe failed: ") + std::strerror(errno);
    return false;
  }
  (void)::fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    (void)::close(pipefd[0]);
    (void)::close(pipefd[1]);
    error_out = "posix_spawn_file_actions_init failed";
    return false;
  }

  int act_rc = posix_spawn_file_actions_addopen(
      &actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
  }
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_addopen(
        &actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  }
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_addclose(&actions, pipefd[0]);
  }
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_addclose(&actions, pipefd[1]);
  }
  if (act_rc != 0) {
    posix_spawn_file_actions_destroy(&actions);
    (void)::close(pipefd[0]);
    (void)::close(pipefd[1]);
    error_out = "posix_spawn_file_actions setup failed for /usr/bin/pbpaste";
    return false;
  }

  char prog[] = "/usr/bin/pbpaste";
  char* argv_ptrs[] = {prog, nullptr};
  pid_t pid = -1;
  const int spawn_rc = ::posix_spawn(
      &pid, prog, &actions, nullptr, argv_ptrs, environ);
  posix_spawn_file_actions_destroy(&actions);
  (void)::close(pipefd[1]);

  if (spawn_rc != 0 || pid <= 0) {
    (void)::close(pipefd[0]);
    error_out = std::string("failed to spawn /usr/bin/pbpaste: ") +
                std::strerror(spawn_rc);
    return false;
  }

  std::array<char, 4096> buf{};
  bool too_large = false;
  for (;;) {
    const ssize_t n = ::read(pipefd[0], buf.data(), buf.size());
    if (n > 0) {
      const auto un = static_cast<std::size_t>(n);
      if (out.size() + un > kMaxCookieInputBytes) {
        too_large = true;
        break;
      }
      out.append(buf.data(), un);
      continue;
    }
    if (n == 0) {
      break;
    }
    if (errno == EINTR) {
      continue;
    }
    break;
  }
  core::secure_zero(buf.data(), buf.size());
  (void)::close(pipefd[0]);

  int wstatus = 0;
  while (::waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
  }

  if (too_large) {
    core::secure_zero(out.data(), out.size());
    out.clear();
    error_out = "clipboard cookie exceeds 65536-byte safety limit";
    return false;
  }
  if (!WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
    core::secure_zero(out.data(), out.size());
    out.clear();
    error_out = "/usr/bin/pbpaste exited with an error";
    return false;
  }
  trim_cookie_input_inplace(out);
  return true;
#else
  error_out =
      "--clipboard is only supported on macOS (/usr/bin/pbpaste); "
      "use --cookie-file <file> or pipe stdin instead";
  return false;
#endif
}

[[nodiscard]] bool extract_gw_admin_cookie(const std::vector<net::HttpHeader>& headers,
                                           std::string& cookie_out) {
  cookie_out.clear();
  for (const auto& h : headers) {
    if (!ascii_iequals(h.name, "set-cookie")) {
      continue;
    }
    std::string_view v = h.value;
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) {
      v.remove_prefix(1);
    }
    const std::size_t semi = v.find(';');
    if (semi != std::string_view::npos) {
      v = v.substr(0, semi);
    }
    static constexpr std::string_view kPrefix = "gw_admin=";
    if (v.size() > kPrefix.size() && v.substr(0, kPrefix.size()) == kPrefix) {
      cookie_out.assign(v);
      return true;
    }
  }
  return false;
}

[[nodiscard]] bool admin_login_cookie(std::uint16_t sidecar_port,
                                      std::string_view admin_password,
                                      std::string& cookie_out,
                                      std::string& error_out) {
  cookie_out.clear();
  const std::uint16_t port = (sidecar_port == 0) ? 4982 : sidecar_port;
  std::string body = "{\"username\":\"admin\",\"password\":";
  json_append_escaped(body, admin_password);
  body.push_back('}');

  const auto res = loopback_http_request(
      port, "POST", "/api/auth/login", {}, body, 5000);
  core::secure_zero(body.data(), body.size());

  if (!res.connected) {
    error_out = "failed connecting to sidecar admin API on 127.0.0.1:" +
                std::to_string(port);
    return false;
  }
  if (res.status != 200) {
    error_out = "sidecar admin login failed (HTTP " + std::to_string(res.status) +
                "): " + res.body;
    return false;
  }
  if (!extract_gw_admin_cookie(res.headers, cookie_out)) {
    error_out = "sidecar admin login succeeded but omitted gw_admin session cookie";
    return false;
  }
  return true;
}

[[nodiscard]] bool sync_sidecar_proxy_if_running(std::uint16_t sidecar_port,
                                                 std::string_view admin_password,
                                                 std::string_view proxy_url) {
  const std::uint16_t port = (sidecar_port == 0) ? 4982 : sidecar_port;
  std::string admin_cookie;
  std::string login_err;
  if (!admin_login_cookie(port, admin_password, admin_cookie, login_err)) {
    return false;
  }

  std::string pbody = "{\"proxy\":";
  json_append_escaped(pbody, proxy_url);
  pbody.push_back('}');
  const auto put_res = loopback_http_request(
      port, "PUT", "/api/config", {}, pbody, 5000, admin_cookie);
  core::secure_zero(pbody.data(), pbody.size());
  core::secure_zero(admin_cookie.data(), admin_cookie.size());
  return put_res.connected && put_res.status == 200;
}

[[nodiscard]] std::string_view trim_ascii_ws(std::string_view sv) noexcept {
  while (!sv.empty() &&
         (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' ||
          sv.front() == '\n')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() &&
         (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' ||
          sv.back() == '\n')) {
    sv.remove_suffix(1);
  }
  return sv;
}

[[nodiscard]] bool ascii_istarts_with(std::string_view sv,
                                      std::string_view prefix) noexcept {
  if (sv.size() < prefix.size()) {
    return false;
  }
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(sv[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i]))) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] std::string_view strip_cookie_header_prefix(
    std::string_view sv) noexcept {
  sv = trim_ascii_ws(sv);
  if (ascii_istarts_with(sv, "cookie:")) {
    sv.remove_prefix(7);
    sv = trim_ascii_ws(sv);
  }
  return sv;
}

void append_cookie_segment(std::string& out, std::string_view seg) {
  seg = trim_ascii_ws(seg);
  while (!seg.empty() && (seg.front() == ';' || seg.front() == ' ' || seg.front() == '\t')) {
    seg.remove_prefix(1);
  }
  while (!seg.empty() && (seg.back() == ';' || seg.back() == ' ' || seg.back() == '\t')) {
    seg.remove_suffix(1);
  }
  if (seg.empty()) {
    return;
  }
  if (!out.empty()) {
    out.append("; ");
  }
  out.append(seg);
}

[[nodiscard]] bool looks_like_non_cookie_http_header(std::string_view line) noexcept {
  const std::string_view trimmed = trim_ascii_ws(line);
  if (trimmed.empty() || ascii_istarts_with(trimmed, "cookie:")) {
    return false;
  }
  const std::size_t colon = trimmed.find(':');
  if (colon == std::string_view::npos || colon == 0) {
    return false;
  }
  const std::size_t eq = trimmed.find('=');
  if (eq != std::string_view::npos && eq < colon) {
    return false;
  }
  for (std::size_t i = 0; i < colon; ++i) {
    const unsigned char c = static_cast<unsigned char>(trimmed[i]);
    if (!(std::isalnum(c) || c == '-' || c == '_')) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] std::string fold_multiline_cookie_lines(std::string_view raw) {
  std::vector<std::string_view> lines;
  std::size_t pos = 0;
  while (pos <= raw.size()) {
    const std::size_t nl = raw.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? raw.substr(pos)
                                : raw.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.push_back(line);
    if (nl == std::string_view::npos) {
      break;
    }
    pos = nl + 1;
  }

  bool has_cookie_hdr = false;
  bool has_other_hdr = false;
  for (std::string_view line : lines) {
    const std::string_view t = trim_ascii_ws(line);
    if (t.empty()) {
      continue;
    }
    if (ascii_istarts_with(t, "cookie:")) {
      has_cookie_hdr = true;
    } else if (looks_like_non_cookie_http_header(t)) {
      has_other_hdr = true;
    }
  }

  std::string out;
  out.reserve(raw.size());
  bool in_cookie_hdr = false;
  for (std::string_view line : lines) {
    const std::string_view t = trim_ascii_ws(line);
    if (t.empty()) {
      in_cookie_hdr = false;
      continue;
    }
    if (has_cookie_hdr && has_other_hdr) {
      if (ascii_istarts_with(t, "cookie:")) {
        in_cookie_hdr = true;
        append_cookie_segment(out, strip_cookie_header_prefix(t));
      } else if (in_cookie_hdr && !line.empty() &&
                 (line.front() == ' ' || line.front() == '\t')) {
        append_cookie_segment(out, t);
      } else {
        in_cookie_hdr = false;
      }
    } else {
      append_cookie_segment(out, strip_cookie_header_prefix(t));
    }
  }
  return out;
}

[[nodiscard]] bool is_curl_command_input(std::string_view raw) noexcept {
  const std::string_view t = trim_ascii_ws(raw);
  if (ascii_istarts_with(t, "curl.exe")) {
    return t.size() > 8 &&
           (t[8] == ' ' || t[8] == '\t' || t[8] == '\r' || t[8] == '\n');
  }
  if (ascii_istarts_with(t, "curl")) {
    return t.size() > 4 &&
           (t[4] == ' ' || t[4] == '\t' || t[4] == '\r' || t[4] == '\n');
  }
  return false;
}

[[nodiscard]] int hex_digit_val(char c) noexcept {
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

[[nodiscard]] std::string extract_cookies_from_curl(std::string_view raw) {
  std::vector<std::string> tokens;
  std::string cur;
  bool has_token = false;
  std::size_t i = 0;
  const std::size_t n = raw.size();

  auto flush_token = [&]() {
    if (has_token) {
      tokens.push_back(std::move(cur));
      cur.clear();
      has_token = false;
    }
  };

  while (i < n) {
    const char c = raw[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      flush_token();
      ++i;
      continue;
    }
    if ((c == '\\' || c == '^') && i + 1 < n) {
      if (raw[i + 1] == '\n') {
        i += 2;
        continue;
      }
      if (raw[i + 1] == '\r' && i + 2 < n && raw[i + 2] == '\n') {
        i += 3;
        continue;
      }
    }
    if (c == '$' && i + 1 < n && raw[i + 1] == '\'') {
      has_token = true;
      i += 2;
      while (i < n && raw[i] != '\'') {
        if (raw[i] == '\\' && i + 1 < n) {
          const char esc = raw[i + 1];
          switch (esc) {
            case 'n':
              cur.push_back('\n');
              i += 2;
              break;
            case 'r':
              cur.push_back('\r');
              i += 2;
              break;
            case 't':
              cur.push_back('\t');
              i += 2;
              break;
            case '\\':
            case '\'':
            case '"':
              cur.push_back(esc);
              i += 2;
              break;
            case 'x': {
              if (i + 3 < n) {
                const int hi = hex_digit_val(raw[i + 2]);
                const int lo = hex_digit_val(raw[i + 3]);
                if (hi >= 0 && lo >= 0) {
                  cur.push_back(static_cast<char>((hi << 4) | lo));
                  i += 4;
                  break;
                }
              }
              cur.push_back(esc);
              i += 2;
              break;
            }
            default:
              cur.push_back(esc);
              i += 2;
              break;
          }
        } else {
          cur.push_back(raw[i]);
          ++i;
        }
      }
      if (i < n && raw[i] == '\'') {
        ++i;
      }
      continue;
    }
    if (c == '\'') {
      has_token = true;
      ++i;
      while (i < n && raw[i] != '\'') {
        cur.push_back(raw[i]);
        ++i;
      }
      if (i < n && raw[i] == '\'') {
        ++i;
      }
      continue;
    }
    if (c == '"') {
      has_token = true;
      ++i;
      while (i < n && raw[i] != '"') {
        if (raw[i] == '\\' && i + 1 < n) {
          if (raw[i + 1] == '\n') {
            i += 2;
            continue;
          }
          if (raw[i + 1] == '\r' && i + 2 < n && raw[i + 2] == '\n') {
            i += 3;
            continue;
          }
          const char esc = raw[i + 1];
          if (esc == '"' || esc == '\\' || esc == '$' || esc == '`') {
            cur.push_back(esc);
            i += 2;
            continue;
          }
        }
        cur.push_back(raw[i]);
        ++i;
      }
      if (i < n && raw[i] == '"') {
        ++i;
      }
      continue;
    }
    if (c == '\\' && i + 1 < n) {
      has_token = true;
      cur.push_back(raw[i + 1]);
      i += 2;
      continue;
    }
    has_token = true;
    cur.push_back(c);
    ++i;
  }
  flush_token();

  std::string out;
  auto append_header_if_cookie = [&](std::string_view hdr_val) {
    const std::string_view t = trim_ascii_ws(hdr_val);
    if (ascii_istarts_with(t, "cookie:")) {
      std::string folded = fold_multiline_cookie_lines(strip_cookie_header_prefix(t));
      append_cookie_segment(out, folded);
      core::secure_zero(folded.data(), folded.size());
    }
  };
  auto append_cookie_flag_val = [&](std::string_view cookie_val) {
    std::string folded = fold_multiline_cookie_lines(strip_cookie_header_prefix(cookie_val));
    append_cookie_segment(out, folded);
    core::secure_zero(folded.data(), folded.size());
  };

  for (std::size_t idx = 1; idx < tokens.size(); ++idx) {
    const std::string_view tok = tokens[idx];
    if ((tok == "-H" || tok == "--header") && idx + 1 < tokens.size()) {
      append_header_if_cookie(tokens[++idx]);
    } else if (tok.rfind("--header=", 0) == 0) {
      append_header_if_cookie(tok.substr(9));
    } else if (tok.size() > 2 && tok[0] == '-' && tok[1] == 'H') {
      append_header_if_cookie(tok.substr(2));
    } else if ((tok == "-b" || tok == "--cookie") && idx + 1 < tokens.size()) {
      append_cookie_flag_val(tokens[++idx]);
    } else if (tok.rfind("--cookie=", 0) == 0) {
      append_cookie_flag_val(tok.substr(9));
    } else if (tok.size() > 2 && tok[0] == '-' && tok[1] == 'b') {
      append_cookie_flag_val(tok.substr(2));
    }
  }

  for (auto& tok : tokens) {
    core::secure_zero(tok.data(), tok.size());
  }
  core::secure_zero(cur.data(), cur.size());
  return out;
}

[[nodiscard]] bool read_persisted_proxy_from_config(const std::string& plugin_dir,
                                                    std::string& proxy_out) {
  proxy_out.clear();
  const std::filesystem::path cfg_path = std::filesystem::path(plugin_dir) / "config.json";
  struct stat st {};
  if (::lstat(cfg_path.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
    return false;
  }
  std::ifstream cifs(cfg_path, std::ios::binary);
  if (!cifs.is_open()) {
    return false;
  }
  std::string craw((std::istreambuf_iterator<char>(cifs)),
                   std::istreambuf_iterator<char>());
  simdjson::dom::parser cp;
  simdjson::dom::element cdoc;
  std::string_view psv{};
  bool ok = false;
  if (cp.parse(craw).get(cdoc) == simdjson::SUCCESS &&
      cdoc["proxy"].get_string().get(psv) == simdjson::SUCCESS) {
    proxy_out.assign(psv);
    ok = true;
  }
  core::secure_zero(craw.data(), craw.size());
  return ok;
}

[[nodiscard]] bool run_subprocess_capture_stdout(const std::vector<std::string>& args,
                                                 std::string& stdout_out,
                                                 int& exit_code_out,
                                                 std::size_t max_bytes = 262144) {
  stdout_out.clear();
  exit_code_out = -1;
  if (args.empty()) {
    return false;
  }

  int pipefd[2]{-1, -1};
  if (::pipe(pipefd) != 0) {
    return false;
  }
  (void)::fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    (void)::close(pipefd[0]);
    (void)::close(pipefd[1]);
    return false;
  }

  int act_rc = posix_spawn_file_actions_addopen(
      &actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
  }
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_addopen(
        &actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  }
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_addclose(&actions, pipefd[0]);
  }
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_addclose(&actions, pipefd[1]);
  }
  if (act_rc != 0) {
    posix_spawn_file_actions_destroy(&actions);
    (void)::close(pipefd[0]);
    (void)::close(pipefd[1]);
    return false;
  }

  std::vector<char*> argv_ptrs;
  argv_ptrs.reserve(args.size() + 1);
  for (const auto& s : args) {
    argv_ptrs.push_back(const_cast<char*>(s.c_str()));
  }
  argv_ptrs.push_back(nullptr);

  pid_t pid = -1;
  const int spawn_rc = ::posix_spawnp(
      &pid, argv_ptrs[0], &actions, nullptr, argv_ptrs.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  (void)::close(pipefd[1]);

  if (spawn_rc != 0 || pid <= 0) {
    (void)::close(pipefd[0]);
    return false;
  }

  std::array<char, 4096> buf{};
  bool too_large = false;
  for (;;) {
    const ssize_t n = ::read(pipefd[0], buf.data(), buf.size());
    if (n > 0) {
      const auto un = static_cast<std::size_t>(n);
      if (stdout_out.size() + un > max_bytes) {
        too_large = true;
        break;
      }
      stdout_out.append(buf.data(), un);
      continue;
    }
    if (n == 0) {
      break;
    }
    if (errno == EINTR) {
      continue;
    }
    break;
  }
  (void)::close(pipefd[0]);

  int wstatus = 0;
  while (::waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
  }
  if (too_large) {
    stdout_out.clear();
    return false;
  }
  if (WIFEXITED(wstatus)) {
    exit_code_out = WEXITSTATUS(wstatus);
    return true;
  }
  return false;
}

[[nodiscard]] bool file_has_gzip_magic(const std::string& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  unsigned char magic[2]{0, 0};
  const ssize_t n = ::read(fd, magic, sizeof(magic));
  (void)::close(fd);
  return n == 2 && magic[0] == 0x1Fu && magic[1] == 0x8Bu;
}

[[nodiscard]] bool is_safe_tar_member_path(std::string_view member) noexcept {
  if (member.empty() || member.size() > 512) {
    return false;
  }
  if (member.front() == '/' || member.front() == '-') {
    return false;
  }
  for (unsigned char c : member) {
    if (c < 0x20 || c == 0x7F || c == '\\') {
      return false;
    }
  }
  std::size_t pos = 0;
  while (pos < member.size()) {
    const std::size_t slash = member.find('/', pos);
    const std::string_view seg = (slash == std::string_view::npos)
                                     ? member.substr(pos)
                                     : member.substr(pos, slash - pos);
    if (seg == "..") {
      return false;
    }
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1;
  }
  return true;
}

[[nodiscard]] bool extract_verified_tar_gz_binary(const std::string& archive_path,
                                                  const std::filesystem::path& bin_dir,
                                                  std::string_view expected_asset_filename,
                                                  const std::string& dest_tmp_bin,
                                                  std::string& error_out) {
  std::error_code ec;
  const std::string tar_bin =
      std::filesystem::is_regular_file("/usr/bin/tar", ec) ? "/usr/bin/tar" : "tar";

  std::string listing;
  int list_rc = -1;
  if (!run_subprocess_capture_stdout(
          {tar_bin, "-tzf", archive_path}, listing, list_rc) ||
      list_rc != 0) {
    error_out = "failed listing .tar.gz archive members (tar exit=" +
                std::to_string(list_rc) + ")";
    return false;
  }

  std::string expected_prefix;
  static constexpr std::string_view kTarGzExt = ".tar.gz";
  if (expected_asset_filename.size() > kTarGzExt.size() &&
      expected_asset_filename.substr(expected_asset_filename.size() - kTarGzExt.size()) ==
          kTarGzExt) {
    expected_prefix.assign(
        expected_asset_filename.substr(0, expected_asset_filename.size() - kTarGzExt.size()));
  }
  const std::string expected_nested =
      expected_prefix.empty() ? std::string()
                              : (expected_prefix + "/" + std::string(kInstalledBinaryName));

  std::string matched_member;
  std::size_t pos = 0;
  while (pos < listing.size()) {
    const std::size_t nl = listing.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? std::string_view(listing).substr(pos)
                                : std::string_view(listing).substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? listing.size() : (nl + 1);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    if (line.empty()) {
      continue;
    }
    if (!is_safe_tar_member_path(line)) {
      error_out = "refusing unsafe tar archive member path '" + std::string(line) + "'";
      return false;
    }

    std::string_view normalized = line;
    while (normalized.rfind("./", 0) == 0) {
      normalized.remove_prefix(2);
    }
    if (!normalized.empty() && normalized.back() == '/') {
      continue;
    }

    const bool exact_nested = !expected_nested.empty() && normalized == expected_nested;
    const bool exact_root = (normalized == kInstalledBinaryName);
    bool single_subdir_match = false;
    if (!exact_nested && !exact_root) {
      const std::size_t slash = normalized.find('/');
      if (slash != std::string_view::npos &&
          normalized.find('/', slash + 1) == std::string_view::npos &&
          normalized.substr(slash + 1) == kInstalledBinaryName) {
        single_subdir_match = true;
      }
    }
    if (exact_nested || exact_root || single_subdir_match) {
      if (!matched_member.empty()) {
        error_out = "tar archive contains ambiguous multiple gemini-web2api binaries";
        return false;
      }
      matched_member.assign(line);
    }
  }

  if (matched_member.empty()) {
    error_out = "tar archive does not contain expected 'gemini-web2api' binary";
    return false;
  }

  const std::filesystem::path stage_dir =
      bin_dir / (".stage." + generate_csprng_hex(8));
  if (!ensure_dir_0700(stage_dir, error_out)) {
    return false;
  }

  const int ext_rc = run_subprocess_blocking(
      {tar_bin, "-xzf", archive_path, "-C", stage_dir.string(), "--", matched_member});
  if (ext_rc != 0) {
    std::filesystem::remove_all(stage_dir, ec);
    error_out = "tar extraction failed (exit=" + std::to_string(ext_rc) + ")";
    return false;
  }

  // Verify every component inside stage_dir is non-symlink and target is regular file.
  std::filesystem::path cur = stage_dir;
  std::string_view rem(matched_member);
  while (rem.rfind("./", 0) == 0) {
    rem.remove_prefix(2);
  }
  std::size_t cpos = 0;
  while (cpos < rem.size()) {
    const std::size_t slash = rem.find('/', cpos);
    const bool is_last = (slash == std::string_view::npos);
    const std::string_view part = is_last ? rem.substr(cpos) : rem.substr(cpos, slash - cpos);
    cur /= std::string(part);
    struct stat st {};
    if (::lstat(cur.c_str(), &st) != 0) {
      std::filesystem::remove_all(stage_dir, ec);
      error_out = "extracted path missing: " + cur.string();
      return false;
    }
    if (S_ISLNK(st.st_mode)) {
      std::filesystem::remove_all(stage_dir, ec);
      error_out = "refusing symlink extracted from tar archive: " + cur.string();
      return false;
    }
    if (st.st_uid != ::geteuid()) {
      std::filesystem::remove_all(stage_dir, ec);
      error_out = "extracted archive entry has unexpected owner: " + cur.string();
      return false;
    }
    if (is_last) {
      if (!S_ISREG(st.st_mode) || st.st_size <= 0) {
        std::filesystem::remove_all(stage_dir, ec);
        error_out = "extracted gemini-web2api entry is not a non-empty regular file";
        return false;
      }
      break;
    }
    if (!S_ISDIR(st.st_mode)) {
      std::filesystem::remove_all(stage_dir, ec);
      error_out = "extracted parent path is not a directory: " + cur.string();
      return false;
    }
    cpos = slash + 1;
  }

  if (::rename(cur.c_str(), dest_tmp_bin.c_str()) != 0) {
    std::filesystem::remove_all(stage_dir, ec);
    error_out = "failed moving extracted binary to '" + dest_tmp_bin +
                "': " + std::strerror(errno);
    return false;
  }
  std::filesystem::remove_all(stage_dir, ec);
  return true;
}

}  // namespace

PinnedPluginReleaseAsset current_platform_gemini_web_asset() noexcept {
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__arm64__))
  return PinnedPluginReleaseAsset{
      "darwin_arm64",
      "gemini-web2api-v0.2.4-darwin-arm64.tar.gz",
      "f96f9bb3fb87ef809173805d0b2ca5d2cf9f207cd81a8c726c42c8de7733bdf8"};
#elif defined(__APPLE__) && defined(__x86_64__)
  return PinnedPluginReleaseAsset{
      "darwin_amd64",
      "gemini-web2api-v0.2.4-darwin-amd64.tar.gz",
      "0b9bd7a376d1a00bbcc0c61cad03f063f74086747ceeb2ffae1a1645a920907e"};
#elif defined(__linux__) && (defined(__aarch64__) || defined(__arm64__))
  return PinnedPluginReleaseAsset{
      "linux_arm64",
      "gemini-web2api-v0.2.4-linux-arm64.tar.gz",
      "3a8ff1b2206d7bcbf5aacd36a312cb99ad28107f4395965ab281edd52e81bbf8"};
#elif defined(__linux__) && defined(__x86_64__)
  return PinnedPluginReleaseAsset{
      "linux_amd64",
      "gemini-web2api-v0.2.4-linux-amd64.tar.gz",
      "2db1f240a6b5c9984fcaaf8939d50e3230161fcd65aa7b886a7b5b13e432856c"};
#else
  return PinnedPluginReleaseAsset{{}, {}, {}};
#endif
}

std::string resolve_gemini_web_plugin_dir() {
  if (const char* override_dir = std::getenv("LEXWEIR_PLUGIN_DIR");
      override_dir != nullptr && override_dir[0] != '\0') {
    return std::string(override_dir);
  }
  const char* home = std::getenv("HOME");
  if (home == nullptr || home[0] == '\0') {
    return "/tmp/lexweir-plugins-uid-" + std::to_string(::geteuid()) +
           "/gemini-web";
  }
  return std::string(home) + "/.local/share/lexweir/plugins/gemini-web";
}

std::string compute_file_sha256_hex(const std::string& file_path) {
  const int fd = ::open(file_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    return {};
  }

  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (ctx == nullptr) {
    (void)::close(fd);
    return {};
  }
  if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
    EVP_MD_CTX_free(ctx);
    (void)::close(fd);
    return {};
  }

  std::array<unsigned char, 32768> buf{};
  for (;;) {
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n > 0) {
      if (EVP_DigestUpdate(ctx, buf.data(), static_cast<std::size_t>(n)) != 1) {
        EVP_MD_CTX_free(ctx);
        (void)::close(fd);
        return {};
      }
      continue;
    }
    if (n == 0) {
      break;
    }
    if (errno == EINTR) {
      continue;
    }
    EVP_MD_CTX_free(ctx);
    (void)::close(fd);
    return {};
  }
  (void)::close(fd);

  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned int digest_len = 0;
  if (EVP_DigestFinal_ex(ctx, digest.data(), &digest_len) != 1 ||
      digest_len != 32) {
    EVP_MD_CTX_free(ctx);
    return {};
  }
  EVP_MD_CTX_free(ctx);

  static constexpr char kHex[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(64);
  for (unsigned int i = 0; i < 32; ++i) {
    hex.push_back(kHex[(digest[i] >> 4) & 0x0F]);
    hex.push_back(kHex[digest[i] & 0x0F]);
  }
  return hex;
}

std::string make_default_gemini_web_policy_yaml(
    std::string_view sidecar_host,
    std::uint16_t sidecar_port,
    std::uint16_t listen_port,
    bool use_managed_plugin) {
  std::string y;
  y.reserve(896);
  y.append("no_cross_tier_failover: true\n\nlisten:\n  host: 127.0.0.1\n  port: ");
  y.append(std::to_string(listen_port == 0 ? 3425 : listen_port));
  y.append("\n  workers: 4\n\nupstreams:\n  - id: local_gemini_web\n");
  if (use_managed_plugin) {
    y.append("    plugin: gemini-web\n");
  }
  y.append("    host: ");
  y.append(sidecar_host);
  y.append("\n    port: ");
  y.append(std::to_string(sidecar_port));
  y.append(
      "\n    tls: false\n"
      "    base_path_prefix: /v1\n"
      "    protocol: openai_chat\n"
      "    tool_mode: xml_shim\n"
      "    trust_tier: web_session_sidecar\n"
      "    auth_mode: ");
  y.append(use_managed_plugin ? "replace\n" : "none\n");
  y.append(
      "    weight: 1\n"
      "    cooldown_sec: 60\n\n"
      "routes:\n"
      "  - agent: zcode\n"
      "    default_upstream: local_gemini_web\n"
      "    allowed_tiers: [web_session_sidecar]\n"
      "    confidential_min_tier: enterprise_zdr\n"
      "    reasoning_effort_max: high\n"
      "  - agent: claude\n"
      "    default_upstream: local_gemini_web\n"
      "    allowed_tiers: [web_session_sidecar]\n"
      "    confidential_min_tier: enterprise_zdr\n"
      "    reasoning_effort_max: high\n"
      "  - agent: codex\n"
      "    default_upstream: local_gemini_web\n"
      "    allowed_tiers: [web_session_sidecar]\n"
      "    confidential_min_tier: enterprise_zdr\n"
      "    reasoning_effort_max: high\n"
      "  - agent: default\n"
      "    default_upstream: local_gemini_web\n"
      "    allowed_tiers: [web_session_sidecar]\n"
      "    confidential_min_tier: enterprise_zdr\n"
      "    reasoning_effort_max: high\n");
  return y;
}

std::string normalize_gemini_web_cookie_input(std::string_view raw_input) {
  const std::string_view trimmed = trim_ascii_ws(raw_input);
  if (trimmed.empty()) {
    return {};
  }
  if (is_curl_command_input(trimmed)) {
    return extract_cookies_from_curl(trimmed);
  }
  return fold_multiline_cookie_lines(trimmed);
}

bool read_raw_multiline_paste_from_fd(int fd,
                                      std::string& out,
                                      std::string& error_out,
                                      int idle_drain_timeout_ms) {
  out.clear();
  const int drain_ms = (idle_drain_timeout_ms > 0) ? idle_drain_timeout_ms : 25;
  char ch = 0;
  for (;;) {
    const ssize_t n = ::read(fd, &ch, 1);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      core::secure_zero(out.data(), out.size());
      out.clear();
      error_out = std::string("failed reading cookie from terminal: ") +
                  std::strerror(errno);
      return false;
    }
    if (n == 0 || ch == 0x04) {
      break;
    }
    if (ch == 0x03) {
      core::secure_zero(out.data(), out.size());
      out.clear();
      error_out = "cookie input canceled by user";
      return false;
    }
    if (out.size() >= kMaxCookieInputBytes) {
      core::secure_zero(out.data(), out.size());
      out.clear();
      // Drain any remaining immediate paste burst so overflow bytes never leak to the shell.
      std::array<char, 4096> discard{};
      for (;;) {
        struct pollfd dpfd {};
        dpfd.fd = fd;
        dpfd.events = POLLIN;
        const int pr = ::poll(&dpfd, 1, drain_ms);
        if (pr < 0 && errno == EINTR) {
          continue;
        }
        if (pr <= 0 || (dpfd.revents & POLLIN) == 0) {
          break;
        }
        const ssize_t dn = ::read(fd, discard.data(), discard.size());
        if (dn <= 0) {
          break;
        }
      }
      core::secure_zero(discard.data(), discard.size());
      error_out = "cookie input exceeds 65536-byte safety limit";
      return false;
    }
    out.push_back(ch);
    if (ch == '\n' || ch == '\r') {
      int pr = 0;
      struct pollfd pfd {};
      pfd.fd = fd;
      pfd.events = POLLIN;
      do {
        pr = ::poll(&pfd, 1, drain_ms);
      } while (pr < 0 && errno == EINTR);
      if (pr <= 0 || (pfd.revents & POLLIN) == 0) {
        break;
      }
    }
  }
  trim_cookie_input_inplace(out);
  return true;
}

bool validate_gemini_web_cookie_header(std::string_view raw_cookie,
                                       std::string& error_out) {
  if (raw_cookie.empty()) {
    error_out = "cookie string is empty";
    return false;
  }
  if (!cookie_contains_token_name(raw_cookie, "__Secure-1PSID")) {
    error_out =
        "cookie is missing '__Secure-1PSID' (copy the full request Cookie header after signing in)";
    return false;
  }
  if (!cookie_contains_token_name(raw_cookie, "OSID")) {
    error_out =
        "cookie is missing 'OSID' (copy the Cookie header from a Gemini Web request in an incognito browser tab)";
    return false;
  }
  return true;
}

bool ensure_plugin_runtime_files(const std::string& plugin_dir,
                                 std::uint16_t sidecar_port,
                                 std::string_view proxy_url,
                                 ManagedPluginSecrets& secrets_out,
                                 std::string& error_out,
                                 bool clear_proxy) {
  if (clear_proxy && !proxy_url.empty()) {
    error_out = "cannot combine --proxy and --clear-proxy";
    return false;
  }
  if (!validate_proxy_url_arg(proxy_url, error_out)) {
    return false;
  }
  const std::filesystem::path root(plugin_dir);
  if (!ensure_dir_0700(root, error_out) ||
      !ensure_dir_0700(root / "bin", error_out) ||
      !ensure_dir_0700(root / "auth", error_out) ||
      !ensure_dir_0700(root / "data", error_out) ||
      !ensure_dir_0700(root / "logs", error_out)) {
    return false;
  }
  if (!load_or_create_plugin_secrets(plugin_dir, secrets_out, error_out)) {
    return false;
  }

  const std::string cfg_path = (root / "config.json").string();
  std::string effective_proxy(clear_proxy ? std::string_view{} : proxy_url);
  if (!clear_proxy && effective_proxy.empty()) {
    (void)read_persisted_proxy_from_config(plugin_dir, effective_proxy);
  }

  const std::uint16_t eff_port = (sidecar_port == 0) ? 4982 : sidecar_port;
  const std::string listen_addr = "127.0.0.1:" + std::to_string(eff_port);
  const std::string auth_dir = (root / "auth").string();
  std::string cfg_json;
  cfg_json.reserve(512);
  cfg_json.append("{\n  \"backend\": \"gemini-web2api\",\n  \"version\": ");
  json_append_escaped(cfg_json, kPinnedGeminiWebVersion);
  cfg_json.append(",\n  \"host\": \"127.0.0.1\",\n  \"port\": ");
  cfg_json.append(std::to_string(eff_port));
  cfg_json.append(",\n  \"listen_addr\": ");
  json_append_escaped(cfg_json, listen_addr);
  cfg_json.append(",\n  \"auth_dir\": ");
  json_append_escaped(cfg_json, auth_dir);
  cfg_json.append(",\n  \"open_ui\": false,\n  \"save_history\": false,\n  \"proxy\": ");
  json_append_escaped(cfg_json, effective_proxy);
  cfg_json.append("\n}\n");

  const bool ok = write_atomic_0600_file(cfg_path, cfg_json, error_out);
  core::secure_zero(cfg_json.data(), cfg_json.size());
  core::secure_zero(effective_proxy.data(), effective_proxy.size());
  return ok;
}

bool verify_installed_gemini_web_binary(
    const std::string& plugin_dir,
    std::string_view expected_sha256_override,
    std::string& binary_path_out,
    std::string& error_out) {
  const auto asset = current_platform_gemini_web_asset();
  const std::string_view expected_archive_sha =
      expected_sha256_override.empty() ? asset.expected_sha256_hex
                                       : expected_sha256_override;
  if (expected_archive_sha.empty()) {
    error_out = "unsupported OS/CPU architecture for prebuilt gemini-web2api";
    return false;
  }

  const std::filesystem::path bin_dir = std::filesystem::path(plugin_dir) / "bin";
  const std::filesystem::path bin_path = bin_dir / std::string(kInstalledBinaryName);
  struct stat bin_st {};
  if (::lstat(bin_path.c_str(), &bin_st) != 0 || S_ISLNK(bin_st.st_mode) ||
      !S_ISREG(bin_st.st_mode) || bin_st.st_uid != ::geteuid()) {
    error_out = "plugin binary not installed at '" + bin_path.string() + "'";
    return false;
  }

  const std::string actual_bin_sha = compute_file_sha256_hex(bin_path.string());
  if (actual_bin_sha.size() != 64) {
    error_out = "failed computing SHA-256 on '" + bin_path.string() + "'";
    return false;
  }

  // Direct match when expected_sha256_override is the binary's own digest.
  if (!expected_sha256_override.empty() &&
      constant_time_sha256_eq(actual_bin_sha, expected_sha256_override)) {
    binary_path_out = bin_path.string();
    return true;
  }

  // Otherwise verify against the 0600 install manifest binding archive_sha256 -> binary_sha256.
  const std::filesystem::path manifest_path = bin_dir / std::string(kInstallManifestName);
  struct stat man_st {};
  if (::lstat(manifest_path.c_str(), &man_st) != 0 || S_ISLNK(man_st.st_mode) ||
      !S_ISREG(man_st.st_mode) || man_st.st_uid != ::geteuid()) {
    error_out = "missing or invalid install manifest at '" + manifest_path.string() + "'";
    return false;
  }

  std::ifstream mifs(manifest_path, std::ios::binary);
  if (!mifs.is_open()) {
    error_out = "cannot read install manifest '" + manifest_path.string() + "'";
    return false;
  }
  const std::string mraw((std::istreambuf_iterator<char>(mifs)),
                         std::istreambuf_iterator<char>());
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  std::string_view m_ver{};
  std::string_view m_arch_sha{};
  std::string_view m_bin_sha{};
  if (parser.parse(mraw).get(doc) != simdjson::SUCCESS ||
      doc["version"].get_string().get(m_ver) != simdjson::SUCCESS ||
      doc["archive_sha256"].get_string().get(m_arch_sha) != simdjson::SUCCESS ||
      doc["binary_sha256"].get_string().get(m_bin_sha) != simdjson::SUCCESS) {
    error_out = "corrupted install manifest at '" + manifest_path.string() + "'";
    return false;
  }

  if (m_ver != kPinnedGeminiWebVersion) {
    error_out = "installed gemini-web2api version mismatch (expected " +
                std::string(kPinnedGeminiWebVersion) + ", got " + std::string(m_ver) + ")";
    return false;
  }
  if (!constant_time_sha256_eq(m_arch_sha, expected_archive_sha)) {
    error_out = "archive SHA-256 mismatch in manifest (expected " +
                std::string(expected_archive_sha) + ", got " + std::string(m_arch_sha) + ")";
    return false;
  }
  if (!constant_time_sha256_eq(actual_bin_sha, m_bin_sha)) {
    error_out = "SHA-256 mismatch on '" + bin_path.string() + "' (expected " +
                std::string(m_bin_sha) + ", got " + actual_bin_sha + ")";
    return false;
  }

  binary_path_out = bin_path.string();
  return true;
}

bool install_gemini_web_plugin(const PluginInstallOptions& opts,
                               std::string& error_out) {
  if (opts.clear_proxy && !opts.proxy_url.empty()) {
    error_out = "cannot combine --proxy and --clear-proxy";
    return false;
  }
  if (!validate_proxy_url_arg(opts.proxy_url, error_out)) {
    return false;
  }
  const std::string dir =
      opts.plugin_dir.empty() ? resolve_gemini_web_plugin_dir() : opts.plugin_dir;
  const auto asset = current_platform_gemini_web_asset();
  const std::string_view expected_sha =
      opts.expected_sha256_override.empty()
          ? asset.expected_sha256_hex
          : std::string_view(opts.expected_sha256_override);

  if (expected_sha.empty()) {
    error_out = "unsupported platform for Mag1cFall/Gemini-Web2API v0.2.4";
    return false;
  }

  ManagedPluginSecrets secrets{};
  if (!ensure_plugin_runtime_files(
          dir, opts.sidecar_port, opts.proxy_url, secrets, error_out, opts.clear_proxy)) {
    return false;
  }

  auto sync_proxy_after_install = [&]() {
    if (!opts.clear_proxy && opts.proxy_url.empty()) {
      return;
    }
    const std::string_view target_proxy =
        opts.clear_proxy ? std::string_view{} : std::string_view(opts.proxy_url);
    if (sync_sidecar_proxy_if_running(
            opts.sidecar_port, secrets.admin_token, target_proxy)) {
      return;
    }
    if (!opts.clear_proxy) {
      return;
    }
    std::error_code state_ec;
    const bool has_persisted_state =
        std::filesystem::exists(
            std::filesystem::path(dir) / "auth" / "config.json", state_ec) ||
        std::filesystem::exists(
            std::filesystem::path(dir) / "data" / "gemini.db", state_ec);
    if (!has_persisted_state) {
      return;
    }
    policy::RuntimeGatewayPolicy temp_policy;
    policy::UpstreamEndpointPolicy up;
    up.id = "local_gemini_web";
    up.host = "127.0.0.1";
    up.port = opts.sidecar_port;
    up.managed_plugin = "gemini-web";
    temp_policy.upstreams.push_back(up);

    ManagedSidecarSupervisor temp_sup;
    std::string temp_err;
    if (temp_sup.start_for_policy(
            temp_policy, dir, false, temp_err, {}, expected_sha)) {
      (void)sync_sidecar_proxy_if_running(
          opts.sidecar_port, secrets.admin_token, {});
      temp_sup.stop();
    }
  };

  std::string existing_bin;
  std::string verify_err;
  if (opts.local_archive_path.empty() &&
      verify_installed_gemini_web_binary(
          dir, expected_sha, existing_bin, verify_err)) {
    // Ensure any stale legacy binary is removed so old/new backends cannot conflict.
    const std::filesystem::path legacy_bin =
        std::filesystem::path(dir) / "bin" / std::string(kLegacyBinaryName);
    (void)::unlink(legacy_bin.c_str());
    sync_proxy_after_install();
    secrets.wipe();
    return true;
  }

  const std::filesystem::path bin_dir = std::filesystem::path(dir) / "bin";
  const std::string dest_bin = (bin_dir / std::string(kInstalledBinaryName)).string();
  const std::string tmp_archive =
      dest_bin + ".archive." + generate_csprng_hex(8);

  // Pre-create tmp_archive exclusively with O_EXCL | O_NOFOLLOW to prevent symlink attacks!
  {
    const int tfd = ::open(
        tmp_archive.c_str(),
        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
        0600);
    if (tfd < 0) {
      error_out = "failed creating exclusive temp archive '" + tmp_archive +
                  "': " + std::strerror(errno);
      return false;
    }
    (void)::close(tfd);
  }

  if (!opts.local_archive_path.empty()) {
    std::error_code ec;
    std::filesystem::copy_file(
        opts.local_archive_path,
        tmp_archive,
        std::filesystem::copy_options::overwrite_existing,
        ec);
    if (ec) {
      (void)::unlink(tmp_archive.c_str());
      error_out = "failed copying local archive '" + opts.local_archive_path +
                  "': " + ec.message();
      return false;
    }
  } else {
    const std::string endpoint =
        build_release_asset_endpoint(asset.asset_filename);

    std::fprintf(stderr,
                 "[lexweir plugin] Downloading Mag1cFall/Gemini-Web2API %.*s (%.*s)...\n",
                 static_cast<int>(kPinnedGeminiWebVersion.size()),
                 kPinnedGeminiWebVersion.data(),
                 static_cast<int>(asset.platform_key.size()),
                 asset.platform_key.data());

    std::error_code ec;
    const std::string curl_bin =
        std::filesystem::is_regular_file("/usr/bin/curl", ec) ? "/usr/bin/curl"
                                                              : "curl";
    std::vector<std::string> curl_args = {
        curl_bin, "-fSL", "--connect-timeout", "15", "--max-time", "300"};
    if (!opts.proxy_url.empty()) {
      curl_args.emplace_back("-x");
      curl_args.push_back(opts.proxy_url);
    }
    curl_args.emplace_back("-o");
    curl_args.push_back(tmp_archive);
    curl_args.push_back(endpoint);

    const int rc = run_subprocess_blocking(curl_args);
    if (rc != 0) {
      (void)::unlink(tmp_archive.c_str());
      error_out = "curl download failed (exit=" + std::to_string(rc) +
                  "); pass --proxy <proxy_url> if GitHub requires a proxy";
      return false;
    }
  }

  const std::string actual_archive_sha = compute_file_sha256_hex(tmp_archive);
  if (!constant_time_sha256_eq(actual_archive_sha, expected_sha)) {
    (void)::unlink(tmp_archive.c_str());
    error_out = "SHA-256 verification FAILED (expected " +
                std::string(expected_sha) + ", got " +
                (actual_archive_sha.empty() ? "<empty>" : actual_archive_sha) +
                "); corrupted or tampered download deleted";
    return false;
  }

  const std::string tmp_bin = dest_bin + ".part." + generate_csprng_hex(8);
  if (file_has_gzip_magic(tmp_archive)) {
    const bool extracted = extract_verified_tar_gz_binary(
        tmp_archive, bin_dir, asset.asset_filename, tmp_bin, error_out);
    (void)::unlink(tmp_archive.c_str());
    if (!extracted) {
      (void)::unlink(tmp_bin.c_str());
      return false;
    }
  } else {
    if (::rename(tmp_archive.c_str(), tmp_bin.c_str()) != 0) {
      error_out = "rename failed to '" + tmp_bin + "': " + std::strerror(errno);
      (void)::unlink(tmp_archive.c_str());
      return false;
    }
  }

  if (::chmod(tmp_bin.c_str(), 0755) != 0) {
    error_out = "chmod 0755 failed on '" + tmp_bin + "': " + std::strerror(errno);
    (void)::unlink(tmp_bin.c_str());
    return false;
  }

  struct stat dst_st {};
  if (::lstat(dest_bin.c_str(), &dst_st) == 0 && S_ISLNK(dst_st.st_mode)) {
    (void)::unlink(tmp_bin.c_str());
    error_out = "refusing to overwrite symlink at '" + dest_bin + "'";
    return false;
  }

  const std::string installed_bin_sha = compute_file_sha256_hex(tmp_bin);
  if (installed_bin_sha.size() != 64) {
    (void)::unlink(tmp_bin.c_str());
    error_out = "failed computing SHA-256 on extracted binary";
    return false;
  }

  if (::rename(tmp_bin.c_str(), dest_bin.c_str()) != 0) {
    error_out = "rename failed to '" + dest_bin + "': " + std::strerror(errno);
    (void)::unlink(tmp_bin.c_str());
    return false;
  }

  std::string manifest_json = "{\n  \"version\": ";
  json_append_escaped(manifest_json, kPinnedGeminiWebVersion);
  manifest_json.append(",\n  \"archive_sha256\": ");
  json_append_escaped(manifest_json, actual_archive_sha);
  manifest_json.append(",\n  \"binary_sha256\": ");
  json_append_escaped(manifest_json, installed_bin_sha);
  manifest_json.append("\n}\n");
  const std::string manifest_path = (bin_dir / std::string(kInstallManifestName)).string();
  if (!write_atomic_0600_file(manifest_path, manifest_json, error_out)) {
    return false;
  }

  // Remove legacy gemini-web2api-go binary if present so old/new processes cannot coexist.
  const std::filesystem::path legacy_bin = bin_dir / std::string(kLegacyBinaryName);
  (void)::unlink(legacy_bin.c_str());

#if defined(__APPLE__)
  (void)run_subprocess_blocking(
      {"/usr/bin/xattr", "-d", "com.apple.quarantine", dest_bin});
#endif
  sync_proxy_after_install();
  secrets.wipe();
  return true;
}

bool bind_managed_plugin_tokens_to_policy(
    const std::string& plugin_dir,
    std::uint16_t /*default_port*/,
    policy::RuntimeGatewayPolicy& policy_mut,
    std::string& error_out) {
  // Pass 1: pure validation (zero disk mutations if any upstream fails!)
  bool has_managed = false;
  for (const auto& up : policy_mut.upstreams) {
    if (up.managed_plugin.empty()) {
      continue;
    }
    has_managed = true;
    if (!is_loopback_host_str(up.host)) {
      error_out = "managed plugin '" + up.managed_plugin +
                  "' refuses non-loopback upstream host '" + up.host + "'";
      return false;
    }
  }
  if (!has_managed) {
    return true;
  }

  // Pass 2: load/init secrets.json ONLY (do NOT mutate config.json port here;
  // ManagedSidecarSupervisor updates config.json only when actually starting/reconciling!)
  const std::string dir =
      plugin_dir.empty() ? resolve_gemini_web_plugin_dir() : plugin_dir;
  ManagedPluginSecrets secrets{};
  if (!load_or_create_plugin_secrets(dir, secrets, error_out)) {
    return false;
  }

  for (auto& up : policy_mut.upstreams) {
    if (!up.managed_plugin.empty()) {
      up.upstream_bearer_token = secrets.api_key;
    }
  }
  return true;
}

ManagedSidecarSupervisor::~ManagedSidecarSupervisor() {
  stop();
  secrets_.wipe();
}

bool ManagedSidecarSupervisor::start_for_policy(
    const policy::RuntimeGatewayPolicy& policy_snap,
    const std::string& plugin_dir,
    bool auto_install_if_missing,
    std::string& error_out,
    std::string_view custom_binary_override,
    std::string_view expected_sha256_override) {
  const policy::UpstreamEndpointPolicy* managed_up = nullptr;
  for (const auto& up : policy_snap.upstreams) {
    if (up.managed_plugin == "gemini-web") {
      managed_up = &up;
      break;
    }
  }
  if (managed_up == nullptr) {
    return true;
  }
  if (!is_loopback_host_str(managed_up->host)) {
    error_out = "managed plugin 'gemini-web' must bind strictly to loopback 127.0.0.1";
    return false;
  }

  plugin_dir_ = plugin_dir.empty() ? resolve_gemini_web_plugin_dir() : plugin_dir;
  port_ = (managed_up->port != 0) ? managed_up->port : 4982;
  expected_sha256_override_.assign(expected_sha256_override);

  if (!ensure_plugin_runtime_files(plugin_dir_, port_, {}, secrets_, error_out)) {
    return false;
  }

  config_path_ = (std::filesystem::path(plugin_dir_) / "config.json").string();
  auth_dir_ = (std::filesystem::path(plugin_dir_) / "auth").string();
  log_path_ = (std::filesystem::path(plugin_dir_) / "logs" / "sidecar.log").string();
  (void)read_persisted_proxy_from_config(plugin_dir_, proxy_url_);

  if (!custom_binary_override.empty()) {
    using_custom_test_binary_ = true;
    binary_path_.assign(custom_binary_override);
  } else {
    using_custom_test_binary_ = false;
    std::string verify_err;
    if (!verify_installed_gemini_web_binary(
            plugin_dir_, expected_sha256_override_, binary_path_, verify_err)) {
      if (!auto_install_if_missing) {
        error_out = verify_err +
                    " (run 'lexweir plugin install gemini-web' first)";
        return false;
      }
      PluginInstallOptions iopts{};
      iopts.plugin_dir = plugin_dir_;
      iopts.sidecar_port = port_;
      iopts.expected_sha256_override = expected_sha256_override_;
      if (!install_gemini_web_plugin(iopts, error_out)) {
        return false;
      }
      if (!verify_installed_gemini_web_binary(
              plugin_dir_, expected_sha256_override_, binary_path_, error_out)) {
        return false;
      }
    }
  }

  // Only reuse an already-running sidecar if it exposes Mag1cFall/Gemini-Web2API's
  // /readyz probe (200 or 503) AND accepts our PROXY_API_KEY on /v1/models.
  const auto ready_probe = loopback_http_request(port_, "GET", "/readyz", {}, {}, 800);
  if (ready_probe.connected &&
      (ready_probe.status == 200 || ready_probe.status == 503)) {
    const auto existing =
        loopback_http_request(port_, "GET", "/v1/models", secrets_.api_key, {}, 800);
    if (existing.connected && existing.status == 200) {
      active_ = true;
      return true;
    }
  }

  return spawn_once(error_out);
}

bool ManagedSidecarSupervisor::reconcile_after_policy_reload(
    const policy::RuntimeGatewayPolicy& next_policy,
    const std::string& plugin_dir,
    std::string& error_out) {
  const policy::UpstreamEndpointPolicy* managed_up = nullptr;
  for (const auto& up : next_policy.upstreams) {
    if (up.managed_plugin == "gemini-web") {
      managed_up = &up;
      break;
    }
  }
  if (managed_up == nullptr) {
    stop();
    return true;
  }
  const std::uint16_t next_port = (managed_up->port != 0) ? managed_up->port : 4982;
  if (active_ && port_ == next_port) {
    return true;
  }
  stop();
  return start_for_policy(next_policy, plugin_dir, true, error_out);
}

bool ManagedSidecarSupervisor::spawn_once(std::string& error_out) {
  if (!using_custom_test_binary_) {
    std::string verified_path;
    if (!verify_installed_gemini_web_binary(
            plugin_dir_, expected_sha256_override_, verified_path, error_out)) {
      return false;
    }
    binary_path_ = std::move(verified_path);
  }

  const int log_fd = ::open(
      log_path_.c_str(),
      O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC,
      0600);
  if (log_fd < 0) {
    error_out = "cannot open sidecar log '" + log_path_ + "': " + std::strerror(errno);
    return false;
  }
  (void)::fchmod(log_fd, 0600);

  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    (void)::close(log_fd);
    error_out = "posix_spawn_file_actions_init failed";
    return false;
  }

  int act_rc = posix_spawn_file_actions_addopen(
      &actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_adddup2(&actions, log_fd, STDOUT_FILENO);
  }
  if (act_rc == 0) {
    act_rc = posix_spawn_file_actions_adddup2(&actions, log_fd, STDERR_FILENO);
  }
  if (act_rc == 0 && log_fd > STDERR_FILENO) {
    act_rc = posix_spawn_file_actions_addclose(&actions, log_fd);
  }
#if defined(__APPLE__) && defined(__MAC_OS_X_VERSION_MIN_REQUIRED) &&          \
    (__MAC_OS_X_VERSION_MIN_REQUIRED >= 260000)
  if (act_rc == 0 && !plugin_dir_.empty()) {
    act_rc = posix_spawn_file_actions_addchdir(&actions, plugin_dir_.c_str());
  }
#elif defined(__APPLE__) ||                                                     \
    (defined(__linux__) && defined(__GLIBC__) &&                                \
     (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29)))
  if (act_rc == 0 && !plugin_dir_.empty()) {
    act_rc = posix_spawn_file_actions_addchdir_np(&actions, plugin_dir_.c_str());
  }
#endif
  if (act_rc != 0) {
    posix_spawn_file_actions_destroy(&actions);
    (void)::close(log_fd);
    error_out = "posix_spawn_file_actions setup failed";
    return false;
  }

  // Pass ZERO credentials on argv (`ps aux` clean!). PROXY_API_KEY and ADMIN_PASSWORD
  // are injected via sanitized child environment variables supported natively by
  // Mag1cFall/Gemini-Web2API v0.2.4 headless CLI.
  const std::string listen_addr = "127.0.0.1:" + std::to_string(port_);
  std::vector<std::string> args = {
      binary_path_,
      "--listen",
      listen_addr,
      "--auth",
      auth_dir_,
      "--open-ui=false"};

  std::vector<char*> argv_ptrs;
  argv_ptrs.reserve(args.size() + 1);
  for (const auto& a : args) {
    argv_ptrs.push_back(const_cast<char*>(a.c_str()));
  }
  argv_ptrs.push_back(nullptr);

  std::vector<std::string> child_env;
  for (char** ep = environ; ep != nullptr && *ep != nullptr; ++ep) {
    const std::string_view kv(*ep);
    if (kv.rfind("PROXY_API_KEY=", 0) == 0 ||
        kv.rfind("ADMIN_AUTH_ENABLED=", 0) == 0 ||
        kv.rfind("ADMIN_USERNAME=", 0) == 0 ||
        kv.rfind("ADMIN_PASSWORD=", 0) == 0 ||
        kv.rfind("GEMINI_SAVE_HISTORY=", 0) == 0 ||
        kv.rfind("OPEN_UI=", 0) == 0 ||
        kv.rfind("LISTEN_ADDR=", 0) == 0 ||
        kv.rfind("GEMINI_AUTH_STATES=", 0) == 0 ||
        kv.rfind("PROXY=", 0) == 0 ||
        kv.rfind("API_KEY=", 0) == 0 ||
        kv.rfind("ADMIN_TOKEN=", 0) == 0) {
      continue;
    }
    child_env.emplace_back(kv);
  }
  child_env.push_back("PROXY_API_KEY=" + secrets_.api_key);
  child_env.push_back("ADMIN_AUTH_ENABLED=true");
  child_env.push_back("ADMIN_USERNAME=admin");
  child_env.push_back("ADMIN_PASSWORD=" + secrets_.admin_token);
  child_env.push_back("GEMINI_SAVE_HISTORY=false");
  child_env.push_back("OPEN_UI=false");
  child_env.push_back("LISTEN_ADDR=" + listen_addr);
  child_env.push_back("GEMINI_AUTH_STATES=" + auth_dir_);
  if (!proxy_url_.empty()) {
    child_env.push_back("PROXY=" + proxy_url_);
  }

  std::vector<char*> envp_ptrs;
  envp_ptrs.reserve(child_env.size() + 1);
  for (auto& e : child_env) {
    envp_ptrs.push_back(e.data());
  }
  envp_ptrs.push_back(nullptr);

  pid_t pid = -1;
  const int spawn_rc = ::posix_spawnp(
      &pid, argv_ptrs[0], &actions, nullptr, argv_ptrs.data(), envp_ptrs.data());
  posix_spawn_file_actions_destroy(&actions);
  (void)::close(log_fd);

  // Immediately wipe secret environment buffers in parent memory!
  for (auto& e : child_env) {
    core::secure_zero(e.data(), e.size());
  }

  if (spawn_rc != 0 || pid <= 0) {
    error_out = "posix_spawnp failed for '" + binary_path_ + "': " +
                std::strerror(spawn_rc);
    return false;
  }

  child_pid_ = pid;
  active_ = true;

  for (int tick = 0; tick < 200; ++tick) {
    int wstatus = 0;
    const pid_t w = ::waitpid(child_pid_, &wstatus, WNOHANG);
    if (w == child_pid_ || (w < 0 && errno == ECHILD)) {
      child_pid_ = -1;
      active_ = false;
      error_out = "managed gemini-web sidecar exited prematurely during startup (see " +
                  log_path_ + ")";
      return false;
    }

    // /readyz returns 200 when accounts/guest sessions are ready and 503 before login.
    const auto probe = loopback_http_request(port_, "GET", "/readyz", {}, {}, 400);
    if (probe.connected && (probe.status == 200 || probe.status == 503)) {
      restart_attempts_ = 0;
      next_restart_at_ = {};
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  stop();
  error_out = "timed out waiting for managed gemini-web sidecar on 127.0.0.1:" +
              std::to_string(port_) + " (see " + log_path_ + ")";
  return false;
}

void ManagedSidecarSupervisor::check_and_heal() noexcept {
  try {
    if (!active_ || child_pid_ <= 0) {
      return;
    }
    int wstatus = 0;
    const pid_t w = ::waitpid(child_pid_, &wstatus, WNOHANG);
    if (w != child_pid_ && !(w < 0 && errno == ECHILD)) {
      return;
    }
    child_pid_ = -1;
    if (restart_attempts_ >= 5) {
      active_ = false;
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (next_restart_at_ != std::chrono::steady_clock::time_point{} &&
        now < next_restart_at_) {
      return;
    }
    const std::uint32_t shift = (restart_attempts_ < 4) ? restart_attempts_ : 4;
    next_restart_at_ = now + std::chrono::milliseconds(200u << shift);
    ++restart_attempts_;

    std::string err;
    if (spawn_once(err)) {
      std::fprintf(stderr,
                   "[lexweir plugin] Restarted crashed gemini-web sidecar (pid=%d)\n",
                   static_cast<int>(child_pid_));
    }
  } catch (...) {
  }
}

void ManagedSidecarSupervisor::stop() noexcept {
  active_ = false;
  if (child_pid_ <= 0) {
    return;
  }
  const pid_t pid = child_pid_;
  child_pid_ = -1;

  (void)::kill(pid, SIGTERM);
  for (int i = 0; i < 30; ++i) {
    int st = 0;
    const pid_t w = ::waitpid(pid, &st, WNOHANG);
    if (w == pid || (w < 0 && errno == ECHILD)) {
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  (void)::kill(pid, SIGKILL);
  int st = 0;
  while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
  }
}

bool login_gemini_web_plugin(const PluginLoginOptions& opts,
                             std::vector<std::string>& unlocked_models_out,
                             std::string& error_out) {
  if (opts.auth_user < 0 || opts.auth_user > 9) {
    error_out = "--authuser must be between 0 and 9";
    return false;
  }
  if (opts.clear_proxy && !opts.proxy_url.empty()) {
    error_out = "cannot combine --proxy and --clear-proxy";
    return false;
  }
  if (!validate_proxy_url_arg(opts.proxy_url, error_out)) {
    return false;
  }
  std::string normalized_cookie = normalize_gemini_web_cookie_input(opts.raw_cookie);
  ScopedStringWipe normalized_wipe{normalized_cookie};
  if (!validate_gemini_web_cookie_header(normalized_cookie, error_out)) {
    return false;
  }

  const std::string dir =
      opts.plugin_dir.empty() ? resolve_gemini_web_plugin_dir() : opts.plugin_dir;
  ManagedPluginSecrets secrets{};
  if (!ensure_plugin_runtime_files(
          dir, opts.sidecar_port, opts.proxy_url, secrets, error_out, opts.clear_proxy)) {
    return false;
  }

  policy::RuntimeGatewayPolicy temp_policy;
  policy::UpstreamEndpointPolicy up;
  up.id = "local_gemini_web";
  up.host = "127.0.0.1";
  up.port = opts.sidecar_port;
  up.managed_plugin = "gemini-web";
  temp_policy.upstreams.push_back(up);

  ManagedSidecarSupervisor temp_sup;
  if (!temp_sup.start_for_policy(
          temp_policy, dir, true, error_out, opts.custom_binary_override)) {
    return false;
  }

  std::string admin_cookie;
  if (!admin_login_cookie(
          opts.sidecar_port, secrets.admin_token, admin_cookie, error_out)) {
    return false;
  }

  if (opts.clear_proxy) {
    std::string pbody = "{\"proxy\":\"\"}";
    (void)loopback_http_request(
        opts.sidecar_port, "PUT", "/api/config", {}, pbody, 5000, admin_cookie);
    core::secure_zero(pbody.data(), pbody.size());
  } else if (!opts.proxy_url.empty()) {
    std::string pbody = "{\"proxy\":";
    json_append_escaped(pbody, opts.proxy_url);
    pbody.push_back('}');
    (void)loopback_http_request(
        opts.sidecar_port, "PUT", "/api/config", {}, pbody, 5000, admin_cookie);
    core::secure_zero(pbody.data(), pbody.size());
  }

  std::string cbody;
  cbody.reserve(normalized_cookie.size() + 128);
  cbody.append("{\"label\":");
  json_append_escaped(cbody, opts.label.empty() ? "default" : opts.label);
  cbody.append(",\"cookie\":");
  json_append_escaped(cbody, normalized_cookie);
  cbody.append(",\"authuser\":");
  cbody.append(std::to_string(opts.auth_user));
  cbody.push_back('}');

  const auto add_res = loopback_http_request(
      opts.sidecar_port,
      "POST",
      "/api/accounts/import/cookie",
      {},
      cbody,
      10000,
      admin_cookie);
  core::secure_zero(cbody.data(), cbody.size());
  core::secure_zero(admin_cookie.data(), admin_cookie.size());

  if (!add_res.connected || (add_res.status != 200 && add_res.status != 201)) {
    error_out = "sidecar rejected cookie import (HTTP " +
                std::to_string(add_res.status) + "): " + add_res.body;
    return false;
  }

  const auto models_res = loopback_http_request(
      opts.sidecar_port, "GET", "/v1/models", secrets.api_key, {}, 5000);
  if (models_res.connected && models_res.status == 200) {
    simdjson::dom::parser parser;
    simdjson::dom::element doc;
    simdjson::dom::array arr;
    if (parser.parse(models_res.body).get(doc) == simdjson::SUCCESS &&
        doc["data"].get_array().get(arr) == simdjson::SUCCESS) {
      for (simdjson::dom::element item : arr) {
        std::string_view mid{};
        if (item["id"].get_string().get(mid) == simdjson::SUCCESS) {
          unlocked_models_out.emplace_back(mid);
        }
      }
    }
  }
  return true;
}

int print_gemini_web_plugin_status(const std::string& plugin_dir,
                                   std::uint16_t sidecar_port,
                                   std::string_view expected_sha256_override) {
  const std::string dir =
      plugin_dir.empty() ? resolve_gemini_web_plugin_dir() : plugin_dir;
  std::string bin_path;
  std::string err;
  const bool verified =
      verify_installed_gemini_web_binary(dir, expected_sha256_override, bin_path, err);

  std::printf("Plugin:        gemini-web (Mag1cFall/Gemini-Web2API %.*s)\n",
              static_cast<int>(kPinnedGeminiWebVersion.size()),
              kPinnedGeminiWebVersion.data());
  std::printf("Data dir:      %s\n", dir.c_str());
  std::printf("Binary:        %s\n",
              verified ? (bin_path + " [SHA-256 OK]").c_str()
                       : ("NOT INSTALLED (" + err + ")").c_str());

  ManagedPluginSecrets secrets{};
  const bool has_sec = try_load_existing_plugin_secrets(dir, secrets);

  const auto ready_probe =
      loopback_http_request(sidecar_port, "GET", "/readyz", {}, {}, 800);
  if (!ready_probe.connected ||
      (ready_probe.status != 200 && ready_probe.status != 503)) {
    std::printf(
        "Daemon (:%u): stopped (starts automatically with 'lexweir serve' or 'lexweir wrap')\n",
        static_cast<unsigned>(sidecar_port));
    return verified ? 0 : 1;
  }

  std::printf("Daemon (:%u): running (loopback 127.0.0.1, readyz=%u)\n",
              static_cast<unsigned>(sidecar_port),
              static_cast<unsigned>(ready_probe.status));

  bool printed_accounts = false;
  {
    simdjson::dom::parser p;
    simdjson::dom::element d;
    if (p.parse(ready_probe.body).get(d) == simdjson::SUCCESS) {
      std::uint64_t accounts = 0;
      std::uint64_t available = 0;
      std::string_view ver{};
      const bool has_acc = (d["accounts"].get_uint64().get(accounts) == simdjson::SUCCESS);
      const bool has_avail = (d["available"].get_uint64().get(available) == simdjson::SUCCESS);
      if (d["version"].get_string().get(ver) == simdjson::SUCCESS && !ver.empty()) {
        std::printf("Runtime ver:   %.*s\n", static_cast<int>(ver.size()), ver.data());
      }
      if (has_acc || has_avail) {
        std::printf("Accounts:      %llu available / %llu total\n",
                    static_cast<unsigned long long>(available),
                    static_cast<unsigned long long>(accounts));
        printed_accounts = true;
      }
    }
  }

  if (has_sec) {
    if (!printed_accounts) {
      std::string admin_cookie;
      std::string login_err;
      if (admin_login_cookie(sidecar_port, secrets.admin_token, admin_cookie, login_err)) {
        const auto st_res = loopback_http_request(
            sidecar_port, "GET", "/api/status", {}, {}, 1500, admin_cookie);
        core::secure_zero(admin_cookie.data(), admin_cookie.size());
        if (st_res.connected && st_res.status == 200) {
          simdjson::dom::parser p;
          simdjson::dom::element d;
          if (p.parse(st_res.body).get(d) == simdjson::SUCCESS) {
            std::uint64_t accounts = 0;
            std::uint64_t available = 0;
            (void)d["accounts"].get_uint64().get(accounts);
            (void)d["available"].get_uint64().get(available);
            std::printf("Accounts:      %llu available / %llu total\n",
                        static_cast<unsigned long long>(available),
                        static_cast<unsigned long long>(accounts));
          }
        }
      }
    }
    const auto mr = loopback_http_request(
        sidecar_port, "GET", "/v1/models", secrets.api_key, {}, 1500);
    if (mr.connected && mr.status == 200) {
      simdjson::dom::parser p;
      simdjson::dom::element d;
      simdjson::dom::array arr;
      if (p.parse(mr.body).get(d) == simdjson::SUCCESS &&
          d["data"].get_array().get(arr) == simdjson::SUCCESS) {
        std::printf("Models:        ");
        bool first = true;
        for (simdjson::dom::element m : arr) {
          std::string_view mid{};
          if (m["id"].get_string().get(mid) == simdjson::SUCCESS) {
            if (!first) {
              std::printf(", ");
            }
            first = false;
            std::printf("%.*s", static_cast<int>(mid.size()), mid.data());
          }
        }
        std::printf("\n");
      }
    }
  }
  return verified ? 0 : 1;
}

int run_plugin_cli_command(int argc, char** argv) {
  if (argc < 3 || std::string_view(argv[2]) == "--help" ||
      std::string_view(argv[2]) == "-h") {
    std::puts(
        "Usage:\n"
        "  lexweir plugin install gemini-web [--proxy <proxy_url> | --clear-proxy] [--from-file <tar.gz|bin>]\n"
        "  lexweir plugin login   gemini-web [--clipboard | --cookie-file <file>] [--authuser 0..9] [--proxy <proxy_url> | --clear-proxy]\n"
        "  lexweir plugin status  [gemini-web]");
    return (argc < 3) ? 2 : 0;
  }

  const std::string_view action(argv[2]);
  if (action == "status") {
    return print_gemini_web_plugin_status({}, 4982);
  }

  if (action == "install") {
    const std::string_view name = (argc >= 4) ? std::string_view(argv[3]) : "gemini-web";
    if (name != "gemini-web") {
      std::fprintf(stderr, "[lexweir plugin] Unsupported plugin '%.*s' (supported: gemini-web)\n",
                   static_cast<int>(name.size()), name.data());
      return 2;
    }
    PluginInstallOptions opts{};
    for (int i = 4; i < argc; ++i) {
      const std::string_view arg(argv[i]);
      if (arg == "--proxy" && i + 1 < argc) {
        opts.proxy_url = argv[++i];
      } else if (arg == "--clear-proxy") {
        opts.clear_proxy = true;
      } else if (arg == "--from-file" && i + 1 < argc) {
        opts.local_archive_path = argv[++i];
      }
    }
    if (opts.clear_proxy && !opts.proxy_url.empty()) {
      std::fputs("[lexweir plugin install] Error: cannot combine --proxy and --clear-proxy\n", stderr);
      return 2;
    }
    std::string err;
    if (!install_gemini_web_plugin(opts, err)) {
      std::fprintf(stderr, "[lexweir plugin install] Error: %s\n", err.c_str());
      return 1;
    }
    std::fprintf(stderr,
                 "[lexweir plugin install] gemini-web (%.*s) installed & SHA-256 verified.\n"
                 "Next:\n"
                 "  1. Optional signed-in Gemini 4 models: ./build/lexweir plugin login gemini-web\n"
                 "  2. Start gateway + managed plugin:     ./build/lexweir serve\n",
                 static_cast<int>(kPinnedGeminiWebVersion.size()),
                 kPinnedGeminiWebVersion.data());
    return 0;
  }

  if (action == "login") {
    const std::string_view name = (argc >= 4) ? std::string_view(argv[3]) : "gemini-web";
    if (name != "gemini-web") {
      std::fprintf(stderr, "[lexweir plugin] Unsupported plugin '%.*s'\n",
                   static_cast<int>(name.size()), name.data());
      return 2;
    }
    PluginLoginOptions opts{};
    std::string cookie_file_path;
    bool use_clipboard = false;
    for (int i = 4; i < argc; ++i) {
      const std::string_view arg(argv[i]);
      if (arg == "--cookie-file" && i + 1 < argc) {
        cookie_file_path = argv[++i];
      } else if (arg == "--clipboard") {
        use_clipboard = true;
      } else if (arg == "--cookie" && i + 1 < argc) {
        char* raw_arg = argv[++i];
        opts.raw_cookie.assign(raw_arg);
        core::secure_zero(raw_arg, std::strlen(raw_arg));
      } else if (arg == "--proxy" && i + 1 < argc) {
        opts.proxy_url = argv[++i];
      } else if (arg == "--clear-proxy") {
        opts.clear_proxy = true;
      } else if (arg == "--label" && i + 1 < argc) {
        opts.label = argv[++i];
      } else if (arg == "--authuser" && i + 1 < argc) {
        const std::string_view av(argv[++i]);
        int parsed = -1;
        auto [p, ec] = std::from_chars(av.data(), av.data() + av.size(), parsed);
        if (ec != std::errc{} || p != av.data() + av.size() || parsed < 0 || parsed > 9) {
          core::secure_zero(opts.raw_cookie.data(), opts.raw_cookie.size());
          std::fputs("[lexweir plugin login] Error: --authuser must be 0..9\n", stderr);
          return 2;
        }
        opts.auth_user = parsed;
      }
    }

    if (opts.clear_proxy && !opts.proxy_url.empty()) {
      core::secure_zero(opts.raw_cookie.data(), opts.raw_cookie.size());
      std::fputs("[lexweir plugin login] Error: cannot combine --proxy and --clear-proxy\n", stderr);
      return 2;
    }

    if (use_clipboard) {
      std::string clip_err;
      if (!read_cookie_from_clipboard(opts.raw_cookie, clip_err)) {
        core::secure_zero(opts.raw_cookie.data(), opts.raw_cookie.size());
        std::fprintf(stderr, "[lexweir plugin login] Error: %s\n", clip_err.c_str());
        return 1;
      }
    } else if (!cookie_file_path.empty()) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(cookie_file_path, ec) || ec) {
        core::secure_zero(opts.raw_cookie.data(), opts.raw_cookie.size());
        std::fprintf(stderr,
                     "[lexweir plugin login] Error: --cookie-file '%s' is not a regular file\n",
                     cookie_file_path.c_str());
        return 1;
      }
      std::ifstream ifs(cookie_file_path, std::ios::binary);
      opts.raw_cookie.assign((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
      trim_cookie_input_inplace(opts.raw_cookie);
    } else if (opts.raw_cookie.empty()) {
      std::fputs(
          "[lexweir plugin login] Sign in to Gemini Web in an incognito browser tab,\n"
          "open DevTools Network, click any Gemini Web request, copy the full 'cookie' header\n"
          "(or Firefox multi-line Cookie / Copy as cURL; must include OSID and __Secure-1PSID),\n"
          "paste below (hidden), and press Enter (or pass --clipboard on macOS):\n> ",
          stderr);
      std::string read_err;
      if (!read_cookie_from_stdin(opts.raw_cookie, read_err)) {
        core::secure_zero(opts.raw_cookie.data(), opts.raw_cookie.size());
        std::fprintf(stderr, "[lexweir plugin login] Error: %s\n", read_err.c_str());
        return 1;
      }
    }

    std::vector<std::string> models;
    std::string err;
    const bool ok = login_gemini_web_plugin(opts, models, err);
    core::secure_zero(opts.raw_cookie.data(), opts.raw_cookie.size());

    if (!ok) {
      std::fprintf(stderr, "[lexweir plugin login] Error: %s\n", err.c_str());
      return 1;
    }
    std::fprintf(stderr, "[lexweir plugin login] Cookie imported into local vault!\n");
    if (!models.empty()) {
      std::fputs("Unlocked models: ", stderr);
      for (std::size_t i = 0; i < models.size(); ++i) {
        if (i > 0) {
          std::fputs(", ", stderr);
        }
        std::fputs(models[i].c_str(), stderr);
      }
      std::fputc('\n', stderr);
    }
    return 0;
  }

  std::fprintf(stderr, "[lexweir plugin] Unknown subcommand '%.*s'\n",
               static_cast<int>(action.size()), action.data());
  return 2;
}

}  // namespace lexweir::cli
