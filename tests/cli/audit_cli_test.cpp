#include "audit/audit_chain.hpp"
#include "cli/audit_writer.hpp"
#include "guard_test_harness.hpp"

#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

extern char** environ;

namespace fs = std::filesystem;

namespace {

fs::path g_test_exe_path;

struct TempDirGuard {
  fs::path path;

  explicit TempDirGuard(std::string_view tag) {
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    path = fs::temp_directory_path() /
           ("lexw_audit_" + std::string(tag) + "_" + std::to_string(::getpid()) + "_" +
            std::to_string(ts));
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path, ec);
  }

  ~TempDirGuard() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string bytes_to_hex(const unsigned char* data, std::size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (std::size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
    out.push_back(kHex[data[i] & 0x0Fu]);
  }
  return out;
}

std::string openssl_hmac_sha256_hex(std::span<const std::uint8_t> key,
                                    std::string_view msg) {
  std::array<unsigned char, EVP_MAX_MD_SIZE> mac{};
  unsigned int mac_len = 0;
  (void)HMAC(EVP_sha256(),
             key.data(),
             static_cast<int>(key.size()),
             reinterpret_cast<const unsigned char*>(msg.data()),
             msg.size(),
             mac.data(),
             &mac_len);
  return bytes_to_hex(mac.data(), mac_len);
}

std::string read_file_text(const fs::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

void write_file_text(const fs::path& p, std::string_view data) {
  std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
  ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::vector<std::string> split_lines(const std::string& content) {
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (start < content.size()) {
    const std::size_t nl = content.find('\n', start);
    if (nl == std::string::npos) {
      lines.push_back(content.substr(start));
      break;
    }
    lines.push_back(content.substr(start, nl - start));
    start = nl + 1;
  }
  return lines;
}

struct SubprocessResult {
  int exit_code{-1};
  std::string output;
};

SubprocessResult run_subprocess_capture(const std::string& bin,
                                        const std::vector<std::string>& args) {
  SubprocessResult res;
  int pipefd[2]{-1, -1};
  if (::pipe(pipefd) != 0) {
    return res;
  }
  (void)::fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

  posix_spawn_file_actions_t actions{};
  if (posix_spawn_file_actions_init(&actions) != 0) {
    (void)::close(pipefd[0]);
    (void)::close(pipefd[1]);
    return res;
  }
  (void)posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
  (void)posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDERR_FILENO);
  (void)posix_spawn_file_actions_addclose(&actions, pipefd[0]);
  (void)posix_spawn_file_actions_addclose(&actions, pipefd[1]);

  std::vector<std::string> owned_args;
  owned_args.reserve(1 + args.size());
  owned_args.push_back(bin);
  for (const auto& a : args) {
    owned_args.push_back(a);
  }
  std::vector<char*> argv_ptrs;
  argv_ptrs.reserve(owned_args.size() + 1);
  for (auto& s : owned_args) {
    argv_ptrs.push_back(s.data());
  }
  argv_ptrs.push_back(nullptr);

  pid_t pid = -1;
  const int rc = posix_spawn(
      &pid, bin.c_str(), &actions, nullptr, argv_ptrs.data(), environ);
  (void)posix_spawn_file_actions_destroy(&actions);
  (void)::close(pipefd[1]);

  if (rc != 0 || pid <= 0) {
    (void)::close(pipefd[0]);
    return res;
  }

  std::array<char, 512> buf{};
  for (;;) {
    const ssize_t n = ::read(pipefd[0], buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (n == 0) {
      break;
    }
    res.output.append(buf.data(), static_cast<std::size_t>(n));
  }
  (void)::close(pipefd[0]);

  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  res.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  return res;
}

lexweir::audit::AuditDecisionRecord make_sample_decision_record(std::uint64_t idx) {
  lexweir::audit::AuditDecisionRecord rec{};
  rec.timestamp_unix_ms = 1767200000000ULL + idx * 50ULL;
  rec.gateway_overhead_us = 125 + idx;
  rec.policy_rev = 4;
  rec.secrets_vaulted_count = static_cast<std::uint32_t>(idx % 3);
  rec.tokens_saved_estimate = static_cast<std::uint32_t>(idx * 10);
  rec.http_status = (idx % 4 == 0) ? 400u : 200u;
  rec.routed_tier = static_cast<std::uint8_t>(idx % 4);
  lexweir::audit::copy_audit_fixed_string(rec.agent, (idx % 2 == 0) ? "claude" : "zcode");
  lexweir::audit::copy_audit_fixed_string(rec.decision, (idx % 4 == 0) ? "block" : "allow");
  lexweir::audit::copy_audit_fixed_string(
      rec.reason_code, (idx % 4 == 0) ? "confidential_blocked_on_web_sidecar" : "");
  lexweir::audit::copy_audit_fixed_string(rec.upstream_id, "enterprise_zdr_pool");
  const std::string sha = lexweir::audit::sha256_hex("cli-rec-" + std::to_string(idx));
  lexweir::audit::copy_audit_fixed_string(rec.request_sha256_hex, sha);
  return rec;
}

}  // namespace

TEST(AuditCliAndWriter, PureL2HmacMatchesOpenSslBitForBit) {
  using namespace lexweir::audit;

  for (std::size_t key_len : {std::size_t{16}, std::size_t{32}, std::size_t{64}, std::size_t{131}}) {
    std::vector<std::uint8_t> key(key_len, 0);
    for (std::size_t i = 0; i < key_len; ++i) {
      key[i] = static_cast<std::uint8_t>((i * 13u + 5u) & 0xFFu);
    }
    const std::string msg =
        "0000000000000000000000000000000000000000000000000000000000000000"
        "{\"agent\":\"zcode\",\"chain_seq\":1,\"decision\":\"allow\"}";
    EXPECT_EQ(hmac_sha256_hex(key, msg), openssl_hmac_sha256_hex(key, msg));
  }
}

TEST(AuditCliAndWriter, SingleWriterPersists0600AuditChainResumesAndRejectsTamperedRestart) {
  TempDirGuard tmp("writer");
  const fs::path audit_path = tmp.path / "audit.jsonl";
  const fs::path key_path = tmp.path / "audit.key";

  std::vector<std::pair<std::string, std::string>> indexed_entries;

  {
    lexweir::cli::AuditLogWriterOptions opts;
    opts.audit_jsonl_path = audit_path.string();
    opts.audit_key_file = key_path.string();
    opts.key_mode = lexweir::cli::AuditKeyMode::kLocalFileOnly;
    opts.sync_on_write = true;
    opts.index_sink = [&](std::string_view key,
                          std::string_view canonical_json,
                          std::string& /*err*/) {
      indexed_entries.emplace_back(std::string(key), std::string(canonical_json));
      return true;
    };

    lexweir::cli::AuditLogWriter writer;
    std::string err;
    ASSERT_TRUE(writer.start(opts, err)) << err;

    // Enqueue 30 records across 3 producer threads concurrently.
    std::vector<std::thread> workers;
    for (int t = 0; t < 3; ++t) {
      workers.emplace_back([&, t]() {
        for (int i = 0; i < 10; ++i) {
          const auto rec = make_sample_decision_record(static_cast<std::uint64_t>(t * 10 + i + 1));
          while (!writer.enqueue(rec)) {
            std::this_thread::yield();
          }
        }
      });
    }
    for (auto& w : workers) {
      w.join();
    }

    ASSERT_TRUE(writer.flush());
    EXPECT_EQ(writer.written_count(), 30u);
    EXPECT_EQ(writer.dropped_count(), 0u);
    EXPECT_EQ(writer.last_chain_seq(), 30u);
    writer.stop();
  }

  // Verify strict 0600 permissions on both audit.jsonl and audit.key
  struct stat log_st {};
  ASSERT_EQ(::lstat(audit_path.c_str(), &log_st), 0);
  EXPECT_EQ(log_st.st_mode & 0777, 0600u);

  struct stat key_st {};
  ASSERT_EQ(::lstat(key_path.c_str(), &key_st), 0);
  EXPECT_EQ(key_st.st_mode & 0777, 0600u);

  ASSERT_EQ(indexed_entries.size(), 30u);
  EXPECT_EQ(indexed_entries.front().first, "chain:00000000000000000001");
  EXPECT_EQ(indexed_entries.back().first, "chain:00000000000000000030");

  // Reopen writer on existing intact chain and append 10 more records (seq 31..40).
  {
    lexweir::cli::AuditLogWriterOptions opts;
    opts.audit_jsonl_path = audit_path.string();
    opts.audit_key_file = key_path.string();
    opts.key_mode = lexweir::cli::AuditKeyMode::kLocalFileOnly;

    lexweir::cli::AuditLogWriter writer2;
    std::string err;
    ASSERT_TRUE(writer2.start(opts, err)) << err;
    EXPECT_EQ(writer2.last_chain_seq(), 30u);
    for (std::uint64_t i = 31; i <= 40; ++i) {
      ASSERT_TRUE(writer2.enqueue(make_sample_decision_record(i)));
    }
    ASSERT_TRUE(writer2.flush());
    EXPECT_EQ(writer2.last_chain_seq(), 40u);
    writer2.stop();
  }

  // Verify intact 40-record file via verify_audit_jsonl_file
  lexweir::cli::AuditVerifyFileOptions vopts;
  vopts.key_file_path = key_path.string();
  const auto ok_res = lexweir::cli::verify_audit_jsonl_file(audit_path.string(), vopts);
  EXPECT_EQ(ok_res.exit_code, 0);
  EXPECT_TRUE(ok_res.verify.chain_intact);
  EXPECT_EQ(ok_res.verify.verified_records, 40u);
  EXPECT_EQ(ok_res.verify.first_chain_seq, 1u);
  EXPECT_EQ(ok_res.verify.last_chain_seq, 40u);

  // Tamper line 3 by 1 byte -> writer startup MUST fail closed (refuse to append on broken chain).
  auto lines = split_lines(read_file_text(audit_path));
  ASSERT_EQ(lines.size(), 40u);
  const std::size_t pos = lines[2].find("\"enterprise_zdr_pool\"");
  ASSERT_TRUE(pos != std::string::npos);
  lines[2][pos + 2] = 'X';
  std::string broken_content;
  for (const auto& l : lines) {
    broken_content.append(l);
    broken_content.push_back('\n');
  }
  write_file_text(audit_path, broken_content);

  {
    lexweir::cli::AuditLogWriterOptions opts;
    opts.audit_jsonl_path = audit_path.string();
    opts.audit_key_file = key_path.string();
    opts.key_mode = lexweir::cli::AuditKeyMode::kLocalFileOnly;

    lexweir::cli::AuditLogWriter writer3;
    std::string err;
    EXPECT_FALSE(writer3.start(opts, err));
    EXPECT_TRUE(err.find("line 3") != std::string::npos) << err;
  }
}

TEST(AuditCliAndWriter, FailClosedOnSymlinksMissingKeysAndKeychainErrors) {
  TempDirGuard tmp("sec");
  const fs::path real_log = tmp.path / "real_audit.jsonl";
  const fs::path symlink_log = tmp.path / "symlink_audit.jsonl";
  const fs::path real_key = tmp.path / "real_audit.key";
  const fs::path symlink_key = tmp.path / "symlink_audit.key";
  write_file_text(real_log, "");
  write_file_text(
      real_key,
      "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n");
  fs::create_symlink(real_log, symlink_log);
  fs::create_symlink(real_key, symlink_key);

  // 1. Writer refuses symlink audit.jsonl target
  {
    lexweir::cli::AuditLogWriterOptions opts;
    opts.audit_jsonl_path = symlink_log.string();
    opts.audit_key_file = real_key.string();
    opts.key_mode = lexweir::cli::AuditKeyMode::kLocalFileOnly;
    lexweir::cli::AuditLogWriter writer;
    std::string err;
    EXPECT_FALSE(writer.start(opts, err));
    EXPECT_TRUE(err.find("symlink") != std::string::npos) << err;
  }

  // 2. Writer refuses symlink audit.key
  {
    lexweir::cli::AuditLogWriterOptions opts;
    opts.audit_jsonl_path = (tmp.path / "new.jsonl").string();
    opts.audit_key_file = symlink_key.string();
    opts.key_mode = lexweir::cli::AuditKeyMode::kLocalFileOnly;
    lexweir::cli::AuditLogWriter writer;
    std::string err;
    EXPECT_FALSE(writer.start(opts, err));
    EXPECT_TRUE(err.find("symlink") != std::string::npos) << err;
  }

  // 3. Verifier refuses symlink audit.jsonl
  {
    lexweir::cli::AuditVerifyFileOptions vopts;
    vopts.key_file_path = real_key.string();
    const auto res = lexweir::cli::verify_audit_jsonl_file(symlink_log.string(), vopts);
    EXPECT_EQ(res.exit_code, 2);
    EXPECT_TRUE(res.error_message.find("symlink") != std::string::npos)
        << res.error_message;
  }

  // 4. Verifier refuses missing key file (and never creates it)
  {
    const fs::path missing_key = tmp.path / "does_not_exist.key";
    lexweir::cli::AuditVerifyFileOptions vopts;
    vopts.key_file_path = missing_key.string();
    const auto res = lexweir::cli::verify_audit_jsonl_file(real_log.string(), vopts);
    EXPECT_EQ(res.exit_code, 2);
    EXPECT_FALSE(fs::exists(missing_key));
    EXPECT_TRUE(res.error_message.find("missing audit key file") != std::string::npos)
        << res.error_message;
  }

  // 5. Verifier refuses symlink key file
  {
    lexweir::cli::AuditVerifyFileOptions vopts;
    vopts.key_file_path = symlink_key.string();
    const auto res = lexweir::cli::verify_audit_jsonl_file(real_log.string(), vopts);
    EXPECT_EQ(res.exit_code, 2);
    EXPECT_TRUE(res.error_message.find("symlink") != std::string::npos)
        << res.error_message;
  }

  // 6. Keychain fail-closed protocol: non-44 errors refuse to create; read-only verify
  //    never invokes add-generic-password even on exit 44.
  {
    std::vector<std::string> cmds;
    lexweir::cli::AuditLogWriterOptions opts;
    opts.audit_jsonl_path = (tmp.path / "kc.jsonl").string();
    opts.key_mode = lexweir::cli::AuditKeyMode::kSystemKeychainOrLocalFile;
    opts.keychain_executor_for_test = [&](std::string_view script) {
      cmds.emplace_back(script);
      lexweir::cli::AuditKeychainCommandResult r;
      r.launched = true;
      r.exit_code = 36;  // Keychain locked
      return r;
    };
    lexweir::cli::AuditLogWriter writer;
    std::string err;
    EXPECT_FALSE(writer.start(opts, err));
    ASSERT_EQ(cmds.size(), 1u);
    EXPECT_TRUE(cmds[0].rfind("find-generic-password", 0) == 0);
  }
  {
    std::vector<std::string> cmds;
    lexweir::cli::AuditVerifyFileOptions vopts;
    vopts.use_keychain = true;
    vopts.keychain_executor_for_test = [&](std::string_view script) {
      cmds.emplace_back(script);
      lexweir::cli::AuditKeychainCommandResult r;
      r.launched = true;
      r.exit_code = 44;  // Not found
      return r;
    };
    const auto res = lexweir::cli::verify_audit_jsonl_file(real_log.string(), vopts);
    EXPECT_EQ(res.exit_code, 2);
    ASSERT_EQ(cmds.size(), 1u);
    EXPECT_TRUE(cmds[0].rfind("find-generic-password", 0) == 0);
  }
}

TEST(AuditCliAndWriter, LexweirAuditVerifySubprocessEndToEnd) {
  const fs::path lexweir_bin =
      g_test_exe_path.parent_path().parent_path().parent_path() / "lexweir";
  if (!fs::exists(lexweir_bin)) {
    // Only skip subprocess check when built without gateway/lexweir binary.
    return;
  }

  TempDirGuard tmp("cli_e2e");
  const fs::path audit_path = tmp.path / "audit.jsonl";
  const fs::path key_path = tmp.path / "audit.key";

  {
    lexweir::cli::AuditLogWriterOptions opts;
    opts.audit_jsonl_path = audit_path.string();
    opts.audit_key_file = key_path.string();
    opts.key_mode = lexweir::cli::AuditKeyMode::kLocalFileOnly;

    lexweir::cli::AuditLogWriter writer;
    std::string err;
    ASSERT_TRUE(writer.start(opts, err)) << err;
    for (std::uint64_t i = 1; i <= 6; ++i) {
      ASSERT_TRUE(writer.enqueue(make_sample_decision_record(i)));
    }
    ASSERT_TRUE(writer.flush());
    writer.stop();
  }

  // 1. Intact chain exits 0 (using auto-discovered sibling audit.key + explicit --key-file + --json)
  {
    const auto r = run_subprocess_capture(
        lexweir_bin.string(), {"audit-verify", audit_path.string()});
    EXPECT_EQ(r.exit_code, 0) << r.output;
    EXPECT_TRUE(r.output.find("OK: chain intact") != std::string::npos) << r.output;
    EXPECT_TRUE(r.output.find("verified_records=6") != std::string::npos) << r.output;
  }
  {
    const auto r = run_subprocess_capture(
        lexweir_bin.string(),
        {"audit-verify", audit_path.string(), "--key-file", key_path.string(), "--json"});
    EXPECT_EQ(r.exit_code, 0) << r.output;
    EXPECT_TRUE(r.output.find("\"chain_intact\":true") != std::string::npos) << r.output;
    EXPECT_TRUE(r.output.find("\"verified_records\":6") != std::string::npos) << r.output;
  }

  // 2. Empty audit.jsonl exits 0 safely
  {
    const fs::path empty_path = tmp.path / "empty.jsonl";
    write_file_text(empty_path, "");
    const auto r = run_subprocess_capture(
        lexweir_bin.string(),
        {"audit-verify", empty_path.string(), "--key-file", key_path.string()});
    EXPECT_EQ(r.exit_code, 0) << r.output;
    EXPECT_TRUE(r.output.find("empty audit chain") != std::string::npos) << r.output;
  }

  const auto orig_lines = split_lines(read_file_text(audit_path));
  ASSERT_EQ(orig_lines.size(), 6u);

  // 3. Single-byte edit on line 3 -> exits 1 and pinpoints line 3
  {
    const fs::path tampered_path = tmp.path / "tampered_line3.jsonl";
    auto lines = orig_lines;
    const std::size_t pos = lines[2].find("\"allow\"");
    ASSERT_TRUE(pos != std::string::npos);
    lines[2][pos + 5] = 'z';
    std::string body;
    for (const auto& l : lines) {
      body.append(l);
      body.push_back('\n');
    }
    write_file_text(tampered_path, body);

    const auto r = run_subprocess_capture(
        lexweir_bin.string(),
        {"audit-verify", tampered_path.string(), "--key-file", key_path.string()});
    EXPECT_EQ(r.exit_code, 1) << r.output;
    EXPECT_TRUE(r.output.find("line:               3") != std::string::npos) << r.output;
    EXPECT_TRUE(r.output.find("hmac_mismatch") != std::string::npos) << r.output;
  }

  // 4. Delete middle line (line 3 of 6) -> exits 1, pinpoints line 3 + expected/actual prev_hmac
  {
    const fs::path deleted_path = tmp.path / "deleted_line3.jsonl";
    auto lines = orig_lines;
    lines.erase(lines.begin() + 2);
    std::string body;
    for (const auto& l : lines) {
      body.append(l);
      body.push_back('\n');
    }
    write_file_text(deleted_path, body);

    const auto r = run_subprocess_capture(
        lexweir_bin.string(),
        {"audit-verify", deleted_path.string(), "--key-file", key_path.string()});
    EXPECT_EQ(r.exit_code, 1) << r.output;
    EXPECT_TRUE(r.output.find("line:               3") != std::string::npos) << r.output;
    EXPECT_TRUE(r.output.find("prev_hmac_mismatch") != std::string::npos) << r.output;
    EXPECT_TRUE(r.output.find("expected_prev_hmac:") != std::string::npos) << r.output;
    EXPECT_TRUE(r.output.find("actual_prev_hmac:") != std::string::npos) << r.output;
  }

  // 5. Truncated / corrupt JSON on line 4 -> exits 1, pinpoints line 4
  {
    const fs::path trunc_path = tmp.path / "truncated_line4.jsonl";
    auto lines = orig_lines;
    lines[3] = lines[3].substr(0, 24);
    std::string body;
    for (std::size_t i = 0; i < 4; ++i) {
      body.append(lines[i]);
      if (i < 3) {
        body.push_back('\n');
      }
    }
    write_file_text(trunc_path, body);

    const auto r = run_subprocess_capture(
        lexweir_bin.string(),
        {"audit-verify", trunc_path.string(), "--key-file", key_path.string()});
    EXPECT_EQ(r.exit_code, 1) << r.output;
    EXPECT_TRUE(r.output.find("line:               4") != std::string::npos) << r.output;
    EXPECT_TRUE(r.output.find("malformed_json") != std::string::npos) << r.output;
  }

  // 6. Missing key file -> fail closed exit 2
  {
    const auto r = run_subprocess_capture(
        lexweir_bin.string(),
        {"audit-verify", audit_path.string(), "--key-file", (tmp.path / "nope.key").string()});
    EXPECT_EQ(r.exit_code, 2) << r.output;
    EXPECT_TRUE(r.output.find("ERROR:") != std::string::npos) << r.output;
  }

  // 7. Symlink audit file -> fail closed exit 2
  {
    const fs::path sym_path = tmp.path / "sym.jsonl";
    fs::create_symlink(audit_path, sym_path);
    const auto r = run_subprocess_capture(
        lexweir_bin.string(),
        {"audit-verify", sym_path.string(), "--key-file", key_path.string()});
    EXPECT_EQ(r.exit_code, 2) << r.output;
    EXPECT_TRUE(r.output.find("symlink") != std::string::npos) << r.output;
  }
}

int main(int argc, char** argv) {
  if (argc > 0 && argv[0] != nullptr) {
    std::error_code ec;
    g_test_exe_path = fs::weakly_canonical(fs::path(argv[0]), ec);
    if (ec) {
      g_test_exe_path = fs::path(argv[0]);
    }
  }
  return lexweir::guards::harness::run_all_tests();
}
