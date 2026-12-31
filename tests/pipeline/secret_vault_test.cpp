#include "core/arena.hpp"
#include "guard_test_harness.hpp"
#include "pipeline/secret_vault.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>

namespace {

bool raw_span_contains(std::span<const std::byte> haystack,
                       std::string_view needle) noexcept {
  if (needle.empty() || haystack.size() < needle.size()) {
    return false;
  }
  const auto* begin = reinterpret_cast<const char*>(haystack.data());
  const auto* end = begin + haystack.size();
  return std::search(begin, end, needle.begin(), needle.end()) != end;
}

}  // namespace

TEST(SecretVaultTest, DetectorEngineCompilesAllRe2PatternsCleanly) {
  using namespace lexweir::pipeline;
  SecretDetectorEngine engine;
  EXPECT_TRUE(engine.all_patterns_valid());
  EXPECT_TRUE(engine.pattern_count() >= 10u);
}

TEST(SecretVaultTest, Stage1PrefilterSkipsCleanSourceCodeZeroCopy) {
  using namespace lexweir::pipeline;

  static constexpr std::string_view kCleanCode =
      "int compute_sum(int lhs, int rhs) {\n"
      "  int total = 0;\n"
      "  for (int i = lhs; i < rhs; ++i) {\n"
      "    total += i * 2;\n"
      "  }\n"
      "  return total;\n"
      "}\n";

  EXPECT_EQ(stage1_secret_prefilter_mask(kCleanCode), 0u);

  lexweir::core::SessionArena session_arena;
  lexweir::core::ChunkArena chunk_arena;
  SecretVault vault(session_arena);

  const VaultTextResult res = vault.vault_text(kCleanCode, chunk_arena);
  EXPECT_FALSE(res.stage1_hit);
  EXPECT_FALSE(res.modified);
  EXPECT_EQ(res.replacements_made, 0u);
  EXPECT_EQ(res.output.data(), kCleanCode.data());
  EXPECT_EQ(res.output.size(), kCleanCode.size());
  EXPECT_EQ(vault.slot_count(), 0u);
  EXPECT_EQ(session_arena.spillover_count(), 0u);
}

TEST(SecretVaultTest, Stage2Re2CapturesProvidersConnUriJwtPemAndDeduplicates) {
  using namespace lexweir::pipeline;

  const std::string aws_key = std::string("AKIA") + "4R7X9K2M5P8Q3W6Z";
  const std::string openai_key =
      std::string("sk-") + "proj-" + "aB3dE6gH9jK2mN5pQ8rS1tU4vW7xY0zA9cF2hL5n";
  const std::string gh_pat =
      std::string("ghp_") + "9xK2mN5pQ8rS1tU4vW7xY0zA3cF6hL9nR2vB";
  const std::string db_pass = "P@ssW0rd!9xQz2mV7k";
  const std::string jwt =
      std::string("eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.") +
      "eyJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6IkxleFdlaXIifQ." +
      "SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c";
  const std::string pem =
      std::string("-----BEGIN ") + "PRIVATE KEY-----\n" +
      "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQC7VJTUt9Us8cKj\n" +
      "MzEfYyjiWA4R4/M2bS1+fWIcPm15A0e3v2T8nQ7kL4xR9pW2zY6vB1mN8qK5jH3f\n" +
      "-----END " + "PRIVATE KEY-----";

  const std::string payload =
      "aws=" + aws_key + "\n"
      "openai=" + openai_key + " and again " + openai_key + "\n"
      "github=" + gh_pat + "\n"
      "dsn=mysql://prod_user:" + db_pass + "@10.20.30.40:3306/billing\n"
      "auth=Bearer " + jwt + "\n"
      + pem + "\n";

  lexweir::core::SessionArena session_arena;
  lexweir::core::ChunkArena chunk_arena;
  SecretVault vault(session_arena);

  const VaultTextResult res = vault.vault_text(payload, chunk_arena);
  ASSERT_TRUE(res.stage1_hit);
  ASSERT_TRUE(res.modified);
  EXPECT_EQ(res.new_slots_created, 6u);
  EXPECT_EQ(res.replacements_made, 7u);
  EXPECT_EQ(vault.slot_count(), 6u);
  EXPECT_EQ(session_arena.spillover_count(), 0u);
  EXPECT_TRUE(raw_span_contains(session_arena.raw_inline_view(), openai_key));
  EXPECT_TRUE(raw_span_contains(session_arena.raw_inline_view(), pem));

  // None of the plaintext secrets may survive in redacted output
  EXPECT_TRUE(res.output.find(aws_key) == std::string_view::npos);
  EXPECT_TRUE(res.output.find(openai_key) == std::string_view::npos);
  EXPECT_TRUE(res.output.find(gh_pat) == std::string_view::npos);
  EXPECT_TRUE(res.output.find(db_pass) == std::string_view::npos);
  EXPECT_TRUE(res.output.find(jwt) == std::string_view::npos);
  EXPECT_TRUE(res.output.find("MIIEvQIBADAN") == std::string_view::npos);

  // Structural context (scheme, username, host) must stay intact
  EXPECT_TRUE(res.output.find("mysql://prod_user:__LEXW_SEC_") != std::string_view::npos);
  EXPECT_TRUE(res.output.find("@10.20.30.40:3306/billing") != std::string_view::npos);

  // Verify zero-plaintext slot summaries and O(1) lookup round-trip
  const auto summaries = vault.slot_summaries();
  ASSERT_EQ(summaries.size(), 6u);

  bool saw_deduped_openai = false;
  bool saw_conn_uri = false;
  bool saw_jwt = false;
  bool saw_pem = false;
  for (const auto& s : summaries) {
    EXPECT_EQ(s.slot_id_view().size(), kSecretPlaceholderLength);
    EXPECT_TRUE(is_lexweir_placeholder(s.slot_id_view()));
    EXPECT_TRUE(s.masked_preview_view().substr(0, 4) == "****");
    EXPECT_TRUE(s.shannon_entropy >= 3.0);

    const auto looked_up = vault.lookup(s.slot_id_view());
    ASSERT_TRUE(looked_up.has_value());
    EXPECT_EQ(looked_up->size(), s.original_byte_len);

    // Zero plaintext leak in masked_preview
    EXPECT_TRUE(s.masked_preview_view() != *looked_up);

    if (*looked_up == openai_key) {
      saw_deduped_openai = true;
      EXPECT_EQ(s.occurrences, 2u);
      EXPECT_EQ(s.detector_kind, SecretDetectorKind::kProviderApiKey);
      EXPECT_EQ(s.masked_preview_view(), "****hL5n");
    } else if (*looked_up == db_pass) {
      saw_conn_uri = true;
      EXPECT_EQ(s.detector_kind, SecretDetectorKind::kConnectionStringCredential);
    } else if (*looked_up == jwt) {
      saw_jwt = true;
      EXPECT_EQ(s.detector_kind, SecretDetectorKind::kJwtToken);
    } else if (*looked_up == pem) {
      saw_pem = true;
      EXPECT_EQ(s.detector_kind, SecretDetectorKind::kPemPrivateKey);
    }
  }
  EXPECT_TRUE(saw_deduped_openai);
  EXPECT_TRUE(saw_conn_uri);
  EXPECT_TRUE(saw_jwt);
  EXPECT_TRUE(saw_pem);
}

TEST(SecretVaultTest, Stage3AllowlistAndCharsetAwareShannonEntropyBoundaries) {
  using namespace lexweir::pipeline;

  // Verify exact mathematical Shannon entropy boundaries:
  // Hex: 7 uniform symbols -> log2(7) ~= 2.807 (< 3.0); 8 uniform symbols -> log2(8) == 3.0
  static constexpr std::string_view kHexBelow = "0123456012345601234560123456";
  static constexpr std::string_view kHexAt = "01234567012345670123456701234567";
  EXPECT_EQ(classify_secret_charset(kHexBelow), CharsetClass::kHex);
  EXPECT_EQ(classify_secret_charset(kHexAt), CharsetClass::kHex);
  EXPECT_TRUE(compute_shannon_entropy(kHexBelow) < 3.0);
  EXPECT_TRUE(compute_shannon_entropy(kHexAt) >= 3.0);

  // Base64: 12 uniform symbols -> log2(12) ~= 3.585 (< 3.6); 13 uniform -> log2(13) ~= 3.700 (>= 3.6)
  static constexpr std::string_view kB64Below = "abcdefghijklabcdefghijkl";
  static constexpr std::string_view kB64Above = "abcdefghijklmabcdefghijklm";
  EXPECT_EQ(classify_secret_charset(kB64Below), CharsetClass::kBase64);
  EXPECT_EQ(classify_secret_charset(kB64Above), CharsetClass::kBase64);
  EXPECT_TRUE(compute_shannon_entropy(kB64Below) < 3.6);
  EXPECT_TRUE(compute_shannon_entropy(kB64Above) >= 3.6);

  SecretVaultConfig cfg;
  const std::string allowed_sk =
      std::string("sk-") + "live-" + "CustomAllowed9876543210ZyXwVuTs";
  const std::string allowed_gh_prefix = std::string("ghp_") + "ALLOWED_PREFIX_";
  const std::string allowed_gh = allowed_gh_prefix + "9xK2mN5pQ8rS1tU4vW7xY0z";
  cfg.allowlist_exact.push_back(allowed_sk);
  cfg.allowlist_prefixes.push_back(allowed_gh_prefix);

  lexweir::core::SessionArena session_arena;
  lexweir::core::ChunkArena chunk_arena;
  SecretVault vault(session_arena, cfg);

  const std::string input =
      "builtin_example=AKIAIOSFODNN7EXAMPLE\n"
      "exact_allowed=" + allowed_sk + "\n"
      "prefix_allowed=" + allowed_gh + "\n"
      "already_redacted_token=__LEXW_SEC_0001_\n"
      "hex_low_secret=" + std::string(kHexBelow) + "\n"
      "hex_ok_secret=" + std::string(kHexAt) + "\n"
      "b64_low_token=" + std::string(kB64Below) + "\n"
      "b64_ok_token=" + std::string(kB64Above) + "\n";

  const VaultTextResult res = vault.vault_text(input, chunk_arena);
  ASSERT_TRUE(res.stage1_hit);
  ASSERT_TRUE(res.modified);

  // Only kHexAt and kB64Above should be vaulted
  EXPECT_EQ(res.new_slots_created, 2u);
  EXPECT_EQ(session_arena.spillover_count(), 0u);
  EXPECT_TRUE(res.allowlisted_skipped >= 3u);
  EXPECT_TRUE(res.low_entropy_skipped >= 2u);

  // Allowlisted & low-entropy values MUST remain verbatim
  EXPECT_TRUE(res.output.find("AKIAIOSFODNN7EXAMPLE") != std::string_view::npos);
  EXPECT_TRUE(res.output.find(allowed_sk) != std::string_view::npos);
  EXPECT_TRUE(res.output.find(allowed_gh) != std::string_view::npos);
  EXPECT_TRUE(res.output.find(kHexBelow) != std::string_view::npos);
  EXPECT_TRUE(res.output.find(kB64Below) != std::string_view::npos);

  // Passing-threshold values MUST be replaced
  EXPECT_TRUE(res.output.find(kHexAt) == std::string_view::npos);
  EXPECT_TRUE(res.output.find(kB64Above) == std::string_view::npos);

  const auto summaries = vault.slot_summaries();
  ASSERT_EQ(summaries.size(), 2u);
  EXPECT_EQ(summaries[0].charset_class, CharsetClass::kHex);
  EXPECT_TRUE(summaries[0].shannon_entropy >= 3.0);
  EXPECT_EQ(summaries[1].charset_class, CharsetClass::kBase64);
  EXPECT_TRUE(summaries[1].shannon_entropy >= 3.6);
}

TEST(SecretVaultTest, SessionArenaExclusiveStorageAndCanaryZeroLeakPhysicalWipe) {
  using namespace lexweir::pipeline;

  static constexpr std::string_view kCanarySecret =
      "sk-live-CANARY-99887766554433221100-SECRET";
  static constexpr std::string_view kCanaryTail =
      "CANARY-99887766554433221100-SECRET";

  // Part 1: Explicit wipe_session() with canary inspection before and after
  {
    lexweir::core::SessionArena session_arena;
    lexweir::core::ChunkArena chunk_arena;
    SecretVault vault(session_arena);

    const std::string prompt = "deploy key is " + std::string(kCanarySecret) + " now";
    const VaultTextResult res = vault.vault_text(prompt, chunk_arena);
    ASSERT_TRUE(res.modified);
    ASSERT_EQ(vault.slot_count(), 1u);

    // Precondition: plaintext MUST live inside SessionArena inline buffer while active
    EXPECT_EQ(session_arena.spillover_count(), 0u);
    ASSERT_TRUE(raw_span_contains(session_arena.raw_inline_view(), kCanarySecret))
        << "Live canary secret was not stored in SessionArena inline buffer!";

    // Zero-plaintext guarantee on summaries
    ASSERT_EQ(vault.slot_summaries().size(), 1u);
    EXPECT_TRUE(vault.slot_summaries()[0].masked_preview_view().find("CANARY") ==
                std::string_view::npos);
    EXPECT_EQ(vault.slot_summaries()[0].masked_preview_view(), "****CRET");

    const SecretWipeReceipt receipt = vault.wipe_session();
    EXPECT_TRUE(receipt.wiped);
    EXPECT_EQ(receipt.slots_wiped, 1u);
    EXPECT_EQ(receipt.plaintext_bytes_wiped, kCanarySecret.size());
    EXPECT_EQ(receipt.arena_inline_bytes_wiped, lexweir::core::SessionArena::kInlineBytes);
    EXPECT_EQ(receipt.spillover_blocks_wiped, 0u);
    EXPECT_TRUE(vault.is_wiped());
    EXPECT_EQ(vault.slot_count(), 0u);
    EXPECT_TRUE(vault.slot_summaries().empty());
    EXPECT_FALSE(vault.lookup("__LEXW_SEC_0001_").has_value());

    // Postcondition: neither full secret nor post-8-byte tail may survive!
    EXPECT_FALSE(raw_span_contains(session_arena.raw_inline_view(), kCanarySecret))
        << "SECURITY FAILURE: Full canary secret survived wipe_session()!";
    EXPECT_FALSE(raw_span_contains(session_arena.raw_inline_view(), kCanaryTail))
        << "SECURITY FAILURE: Post-8-byte canary tail survived wipe_session()!";
  }

  // Part 2: Implicit RAII destructor wipe + receipt sink
  {
    lexweir::core::SessionArena session_arena;
    lexweir::core::ChunkArena chunk_arena;
    SecretWipeReceipt dtor_receipt;

    {
      SecretVault vault(session_arena, {}, nullptr, &dtor_receipt);
      const VaultTextResult res = vault.vault_text(
          "token=" + std::string(kCanarySecret), chunk_arena);
      ASSERT_TRUE(res.modified);
      EXPECT_EQ(session_arena.spillover_count(), 0u);
      ASSERT_TRUE(raw_span_contains(session_arena.raw_inline_view(), kCanarySecret));
    }

    EXPECT_TRUE(dtor_receipt.wiped);
    EXPECT_EQ(dtor_receipt.slots_wiped, 1u);
    EXPECT_EQ(dtor_receipt.plaintext_bytes_wiped, kCanarySecret.size());
    EXPECT_EQ(dtor_receipt.spillover_blocks_wiped, 0u);
    EXPECT_FALSE(raw_span_contains(session_arena.raw_inline_view(), kCanarySecret))
        << "SECURITY FAILURE: Canary secret survived ~SecretVault()!";
    EXPECT_FALSE(raw_span_contains(session_arena.raw_inline_view(), kCanaryTail))
        << "SECURITY FAILURE: Canary tail survived ~SecretVault()!";
  }

  // Part 3: >16KB Spillover scrub verification
  {
    lexweir::core::SessionArena session_arena;
    SecretVault vault(session_arena);

    for (int i = 0; i < 64; ++i) {
      std::string large_secret(400, 'A');
      large_secret[0] = static_cast<char>('a' + (i % 26));
      large_secret[1] = static_cast<char>('0' + (i % 10));
      large_secret[2] = static_cast<char>('A' + ((i / 10) % 26));
      ASSERT_TRUE(vault.register_secret(large_secret).has_value());
    }
    ASSERT_TRUE(session_arena.spillover_count() > 0u);
    ASSERT_EQ(vault.slot_summaries().size(), 64u);
    EXPECT_TRUE(vault.lookup("__LEXW_SEC_0008_").has_value());
    EXPECT_TRUE(vault.lookup("__LEXW_SEC_0009_").has_value());
    EXPECT_TRUE(vault.lookup("__LEXW_SEC_0040_").has_value());

    const SecretWipeReceipt receipt = vault.wipe_session();
    EXPECT_TRUE(receipt.wiped);
    EXPECT_EQ(receipt.slots_wiped, 64u);
    EXPECT_TRUE(receipt.spillover_blocks_wiped > 0u);
    EXPECT_EQ(session_arena.spillover_count(), 0u);
    EXPECT_EQ(vault.slot_count(), 0u);
    EXPECT_TRUE(vault.slot_summaries().empty());
  }
}

TEST(SecretVaultTest, TwoMegabyteHostileInputsMaintainLinearAntiReDoSTiming) {
  using namespace lexweir::pipeline;

  SecretDetectorEngine shared_engine;
  ASSERT_TRUE(shared_engine.all_patterns_valid());

  auto run_hostile_case = [&](std::string_view input,
                              bool expect_tail_secret) -> double {
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    SecretVault vault(sa, {}, &shared_engine);
    const auto t0 = std::chrono::steady_clock::now();
    const VaultTextResult res = vault.vault_text(input, ca);
    const auto t1 = std::chrono::steady_clock::now();
    if (expect_tail_secret) {
      EXPECT_TRUE(res.modified);
      EXPECT_EQ(res.new_slots_created, 1u);
    } else {
      EXPECT_FALSE(res.modified);
    }
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
  };

  const std::string tail_secret =
      std::string(" sk-") + "live-" + "9a8B7c6D5e4F3g2H1i0J9k8L7m6N5o4P";

  // Shape 1: 2MB repeated "sk-" prefixes
  std::string repeated_sk;
  repeated_sk.reserve(2 * 1024 * 1024 + 64);
  while (repeated_sk.size() < 2 * 1024 * 1024) {
    repeated_sk.append("sk-");
  }
  const double ms_sk_2mb = run_hostile_case(repeated_sk, false);
  EXPECT_TRUE(ms_sk_2mb < 1500.0)
      << "2MB repeated sk- took " << ms_sk_2mb << " ms (non-linear ReDoS risk!)";

  // Shape 2: 2MB unclosed PEM private key header followed by base64 payload
  std::string unclosed_pem = "-----BEGIN PRIVATE KEY-----\n";
  unclosed_pem.append(2 * 1024 * 1024, 'A');
  const double ms_pem_2mb = run_hostile_case(unclosed_pem, false);
  EXPECT_TRUE(ms_pem_2mb < 1500.0)
      << "2MB unclosed PEM took " << ms_pem_2mb << " ms";

  // Shape 3: 256KB vs 2MB scaling on repeated api_key=a noise + valid secret at tail
  auto build_api_noise = [&](std::size_t target_bytes) {
    std::string s;
    s.reserve(target_bytes + 64);
    while (s.size() < target_bytes) {
      s.append("api_key=aaaaaaaaaa ");
    }
    s.append(tail_secret);
    return s;
  };
  const std::string noise_256k = build_api_noise(256 * 1024);
  const std::string noise_2mb = build_api_noise(2 * 1024 * 1024);
  const double ms_256k = run_hostile_case(noise_256k, true);
  const double ms_2mb = run_hostile_case(noise_2mb, true);

  EXPECT_TRUE(ms_2mb < 1500.0) << "2MB api_key noise took " << ms_2mb << " ms";
  // 8x input growth must stay well below quadratic (64x); allow 25x headroom for CI jitter
  EXPECT_TRUE(ms_2mb < std::max(ms_256k * 25.0, 250.0))
      << "Non-linear scaling detected: 256KB=" << ms_256k
      << "ms, 2MB=" << ms_2mb << "ms";
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  return lexweir::guards::harness::run_all_tests();
}
