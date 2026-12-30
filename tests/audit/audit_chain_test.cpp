#include "audit/audit_chain.hpp"
#include "audit/audit_record.hpp"
#include "guard_test_harness.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::array<std::uint8_t, 32> make_test_audit_key(std::uint8_t seed = 0x42u) {
  std::array<std::uint8_t, 32> key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(seed + i * 7u);
  }
  return key;
}

lexweir::audit::AuditChainEntry make_unsigned_entry(std::uint64_t seq,
                                                    lexweir::audit::AuditTrustTier tier) {
  lexweir::audit::AuditChainEntry e;
  e.schema_version = lexweir::audit::kAuditChainSchemaVersion;
  e.chain_seq = seq;
  e.timestamp_unix_ms = 1767100000000ULL + seq * 100ULL;
  e.agent = (seq % 2 == 0) ? "claude" : "zcode";
  e.decision = (seq % 5 == 0) ? "block" : "allow";
  e.reason_code = (seq % 5 == 0) ? "confidential_blocked_on_web_sidecar" : "";
  e.routed_tier = tier;
  e.upstream_id = (tier == lexweir::audit::AuditTrustTier::kWebSessionSidecar)
                      ? "local_sidecar"
                      : "enterprise_primary";
  e.policy_rev = 7;
  e.gateway_overhead_us = 180 + seq;
  e.secrets_vaulted_count = static_cast<std::uint32_t>(seq % 4);
  e.tokens_saved_estimate = static_cast<std::uint32_t>(seq * 12);
  e.http_status = (seq % 5 == 0) ? 400u : 200u;
  e.request_sha256_hex = lexweir::audit::sha256_hex("req-meta-" + std::to_string(seq));
  return e;
}

std::vector<std::string> build_signed_chain_lines(
    std::size_t count,
    std::span<const std::uint8_t> key,
    std::vector<lexweir::audit::AuditChainEntry>* entries_out = nullptr) {
  std::vector<std::string> lines;
  lines.reserve(count);
  std::string prev(lexweir::audit::kGenesisPrevHmacHex);
  for (std::size_t i = 0; i < count; ++i) {
    const auto tier = static_cast<lexweir::audit::AuditTrustTier>(i % 4);
    auto e = make_unsigned_entry(static_cast<std::uint64_t>(i + 1), tier);
    std::string err;
    const bool ok = lexweir::audit::sign_audit_chain_entry(key, prev, e, err);
    if (!ok) {
      return {};
    }
    prev = e.entry_hmac_hex;
    lines.push_back(lexweir::audit::serialize_audit_chain_entry_jsonl(e));
    if (entries_out != nullptr) {
      entries_out->push_back(std::move(e));
    }
  }
  return lines;
}

std::string join_jsonl_lines(const std::vector<std::string>& lines,
                             bool trailing_newline = true) {
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    out.append(lines[i]);
    if (trailing_newline || i + 1 < lines.size()) {
      out.push_back('\n');
    }
  }
  return out;
}

}  // namespace

TEST(AuditHashChain, RfcSha256AndHmacSha256VectorsMatchExactly) {
  using namespace lexweir::audit;

  // FIPS 180-4 SHA-256 test vectors
  EXPECT_EQ(
      sha256_hex(""),
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(
      sha256_hex("abc"),
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(
      sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  // RFC 4231 Test Case 1: 20-byte 0x0b key, "Hi There"
  {
    std::array<std::uint8_t, 20> k{};
    k.fill(0x0bu);
    EXPECT_EQ(
        hmac_sha256_hex(k, "Hi There"),
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
  }

  // RFC 4231 Test Case 2: key = "Jefe", data = "what do ya want for nothing?"
  {
    const std::string_view k_str = "Jefe";
    std::vector<std::uint8_t> k(k_str.begin(), k_str.end());
    EXPECT_EQ(
        hmac_sha256_hex(k, "what do ya want for nothing?"),
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  }

  // RFC 4231 Test Case 6: 131-byte key (> 64-byte SHA-256 block size)
  {
    std::array<std::uint8_t, 131> k{};
    k.fill(0xaau);
    EXPECT_EQ(
        hmac_sha256_hex(
            k, "Test Using Larger Than Block-Size Key - Hash Key First"),
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
  }

  // RFC 4231 Test Case 7: 131-byte key + multi-block message
  {
    std::array<std::uint8_t, 131> k{};
    k.fill(0xaau);
    EXPECT_EQ(
        hmac_sha256_hex(
            k,
            "This is a test using a larger than block-size key and a larger "
            "than block-size data. The key needs to be hashed before being "
            "used by the HMAC algorithm."),
        "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2");
  }
}

TEST(AuditHashChain, FourTierTrustEnumAndSeqKeyFormatting) {
  using namespace lexweir::audit;

  EXPECT_EQ(audit_trust_tier_rank(AuditTrustTier::kLocalPrivate), 0u);
  EXPECT_EQ(audit_trust_tier_rank(AuditTrustTier::kEnterpriseZdr), 1u);
  EXPECT_EQ(audit_trust_tier_rank(AuditTrustTier::kPersonalPaid), 2u);
  EXPECT_EQ(audit_trust_tier_rank(AuditTrustTier::kWebSessionSidecar), 3u);

  AuditTrustTier parsed = AuditTrustTier::kPersonalPaid;
  ASSERT_TRUE(parse_audit_trust_tier("local_private", parsed));
  EXPECT_EQ(parsed, AuditTrustTier::kLocalPrivate);
  ASSERT_TRUE(parse_audit_trust_tier("enterprise_zdr", parsed));
  EXPECT_EQ(parsed, AuditTrustTier::kEnterpriseZdr);
  ASSERT_TRUE(parse_audit_trust_tier("personal_paid", parsed));
  EXPECT_EQ(parsed, AuditTrustTier::kPersonalPaid);
  ASSERT_TRUE(parse_audit_trust_tier("web_session_sidecar", parsed));
  EXPECT_EQ(parsed, AuditTrustTier::kWebSessionSidecar);
  EXPECT_FALSE(parse_audit_trust_tier("tier1_public_cloud", parsed));
  EXPECT_TRUE(is_valid_audit_trust_tier(0));
  EXPECT_TRUE(is_valid_audit_trust_tier(3));
  EXPECT_FALSE(is_valid_audit_trust_tier(4));

  EXPECT_EQ(format_audit_chain_seq_key(1), "chain:00000000000000000001");
  EXPECT_EQ(format_audit_chain_seq_key(42), "chain:00000000000000000042");
  std::uint64_t seq_out = 0;
  ASSERT_TRUE(parse_audit_chain_seq_key("chain:00000000000000000100", seq_out));
  EXPECT_EQ(seq_out, 100u);
  EXPECT_FALSE(parse_audit_chain_seq_key("chain:100", seq_out));
  EXPECT_FALSE(parse_audit_chain_seq_key("audit:00000000000000000001", seq_out));
}

TEST(AuditHashChain, HundredRecordChainAndEmptyChainVerifyIntact) {
  using namespace lexweir::audit;

  const auto key = make_test_audit_key(0x11u);

  // Empty file is safely treated as an intact empty chain.
  const auto empty_res = verify_audit_chain("", key);
  EXPECT_TRUE(empty_res.chain_intact);
  EXPECT_EQ(empty_res.verified_records, 0u);
  EXPECT_EQ(empty_res.first_chain_seq, 0u);
  EXPECT_EQ(empty_res.last_chain_seq, 0u);
  EXPECT_EQ(empty_res.failure_code, AuditVerifyFailure::kOk);

  // 100 consecutive chained records verify intact via both full payload and line-span APIs.
  std::vector<AuditChainEntry> entries;
  const auto lines = build_signed_chain_lines(100, key, &entries);
  ASSERT_EQ(lines.size(), 100u);

  const std::string jsonl = join_jsonl_lines(lines, true);
  const auto full_res = verify_audit_chain(jsonl, key);
  ASSERT_TRUE(full_res.chain_intact) << full_res.failure_reason;
  EXPECT_EQ(full_res.verified_records, 100u);
  EXPECT_EQ(full_res.first_chain_seq, 1u);
  EXPECT_EQ(full_res.last_chain_seq, 100u);
  EXPECT_EQ(full_res.first_entry_hmac_hex, entries.front().entry_hmac_hex);
  EXPECT_EQ(full_res.last_entry_hmac_hex, entries.back().entry_hmac_hex);
  EXPECT_EQ(full_res.broken_line_number, 0u);
  EXPECT_EQ(full_res.broken_chain_seq, 0u);
  EXPECT_EQ(full_res.failure_code, AuditVerifyFailure::kOk);

  const auto vec_res = verify_audit_chain_entries(lines, key);
  ASSERT_TRUE(vec_res.chain_intact) << vec_res.failure_reason;
  EXPECT_EQ(vec_res.verified_records, 100u);
  EXPECT_EQ(vec_res.last_entry_hmac_hex, entries.back().entry_hmac_hex);
}

TEST(AuditHashChain, DetectsSingleByteFieldTamperAtExactLine) {
  using namespace lexweir::audit;

  const auto key = make_test_audit_key(0x23u);
  std::vector<AuditChainEntry> entries;
  auto lines = build_signed_chain_lines(20, key, &entries);
  ASSERT_EQ(lines.size(), 20u);

  // 1. Tamper single byte inside a metadata value on line 3 (index 2: "allow" -> "allox")
  {
    auto tampered = lines;
    const std::size_t pos = tampered[2].find("\"allow\"");
    ASSERT_TRUE(pos != std::string::npos);
    tampered[2][pos + 5] = 'x';

    const auto res = verify_audit_chain(join_jsonl_lines(tampered), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kHmacMismatch);
    EXPECT_EQ(res.broken_line_number, 3u);
    EXPECT_EQ(res.broken_chain_seq, 3u);
    EXPECT_EQ(res.verified_records, 2u);
    EXPECT_EQ(res.actual_entry_hmac_hex, entries[2].entry_hmac_hex);
    EXPECT_TRUE(!res.expected_entry_hmac_hex.empty());
    EXPECT_TRUE(res.expected_entry_hmac_hex != res.actual_entry_hmac_hex);
  }

  // 2. Tamper single hex character of entry_hmac_hex on line 12 (index 11)
  {
    auto tampered = lines;
    const std::size_t pos = tampered[11].find(entries[11].entry_hmac_hex);
    ASSERT_TRUE(pos != std::string::npos);
    tampered[11][pos] = (tampered[11][pos] == 'a') ? 'b' : 'a';

    const auto res = verify_audit_chain(join_jsonl_lines(tampered), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kHmacMismatch);
    EXPECT_EQ(res.broken_line_number, 12u);
    EXPECT_EQ(res.broken_chain_seq, 12u);
    EXPECT_EQ(res.verified_records, 11u);
  }

  // 3. Single-byte whitespace tamper on line 7 (non-canonical format)
  {
    auto tampered = lines;
    tampered[6].insert(1, " ");

    const auto res = verify_audit_chain(join_jsonl_lines(tampered), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kNonCanonicalFormat);
    EXPECT_EQ(res.broken_line_number, 7u);
    EXPECT_EQ(res.broken_chain_seq, 7u);
  }

  // 4. Wrong HMAC key fails immediately on line 1
  {
    const auto wrong_key = make_test_audit_key(0x99u);
    const auto res = verify_audit_chain(join_jsonl_lines(lines), wrong_key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kHmacMismatch);
    EXPECT_EQ(res.broken_line_number, 1u);
    EXPECT_EQ(res.broken_chain_seq, 1u);
  }
}

TEST(AuditHashChain, DetectsMiddleRowDeletionReorderingAndSplicedPrevHmac) {
  using namespace lexweir::audit;

  const auto key = make_test_audit_key(0x37u);
  std::vector<AuditChainEntry> entries;
  auto lines = build_signed_chain_lines(15, key, &entries);
  ASSERT_EQ(lines.size(), 15u);

  // 1. Delete middle row (line 5, index 4): physical line 5 is now old seq=6 whose
  //    prev_hmac_hex points to deleted seq=5 instead of surviving seq=4.
  {
    auto deleted = lines;
    deleted.erase(deleted.begin() + 4);

    const auto res = verify_audit_chain(join_jsonl_lines(deleted), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kPrevHmacMismatch);
    EXPECT_EQ(res.broken_line_number, 5u);
    EXPECT_EQ(res.broken_chain_seq, 6u);
    EXPECT_EQ(res.verified_records, 4u);
    EXPECT_EQ(res.expected_prev_hmac_hex, entries[3].entry_hmac_hex);
    EXPECT_EQ(res.actual_prev_hmac_hex, entries[4].entry_hmac_hex);
  }

  // 2. Delete genesis row (line 1, index 0): physical line 1 is old seq=2 whose
  //    prev_hmac_hex != genesis zeros.
  {
    auto deleted_first = lines;
    deleted_first.erase(deleted_first.begin());

    const auto res = verify_audit_chain(join_jsonl_lines(deleted_first), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kPrevHmacMismatch);
    EXPECT_EQ(res.broken_line_number, 1u);
    EXPECT_EQ(res.broken_chain_seq, 2u);
    EXPECT_EQ(res.expected_prev_hmac_hex, std::string(kGenesisPrevHmacHex));
    EXPECT_EQ(res.actual_prev_hmac_hex, entries[0].entry_hmac_hex);
  }

  // 3. Swap lines 6 and 7 (indices 5 and 6) -> breaks prev_hmac link at line 6
  {
    auto swapped = lines;
    std::swap(swapped[5], swapped[6]);

    const auto res = verify_audit_chain(join_jsonl_lines(swapped), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kPrevHmacMismatch);
    EXPECT_EQ(res.broken_line_number, 6u);
    EXPECT_EQ(res.broken_chain_seq, 7u);
    EXPECT_EQ(res.expected_prev_hmac_hex, entries[4].entry_hmac_hex);
    EXPECT_EQ(res.actual_prev_hmac_hex, entries[5].entry_hmac_hex);
  }

  // 4. Spliced valid single-line HMAC with contiguous chain_seq (1, 2) where line 2
  //    was signed against an unrelated prev_hmac -> MUST fail solely on prev_hmac link!
  {
    auto e1 = make_unsigned_entry(1, AuditTrustTier::kLocalPrivate);
    std::string err;
    ASSERT_TRUE(sign_audit_chain_entry(key, kGenesisPrevHmacHex, e1, err)) << err;

    auto e2_unrelated = make_unsigned_entry(2, AuditTrustTier::kEnterpriseZdr);
    const std::string forged_prev = sha256_hex("deleted-branch-hmac");
    ASSERT_TRUE(sign_audit_chain_entry(key, forged_prev, e2_unrelated, err)) << err;

    const std::string spliced =
        serialize_audit_chain_entry_jsonl(e1) + "\n" +
        serialize_audit_chain_entry_jsonl(e2_unrelated) + "\n";
    const auto res = verify_audit_chain(spliced, key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kPrevHmacMismatch);
    EXPECT_EQ(res.broken_line_number, 2u);
    EXPECT_EQ(res.broken_chain_seq, 2u);
    EXPECT_EQ(res.expected_prev_hmac_hex, e1.entry_hmac_hex);
    EXPECT_EQ(res.actual_prev_hmac_hex, forged_prev);
  }
}

TEST(AuditHashChain, RejectsCorruptJsonBlankLinesInvalidKeysAndUnsafeMetadata) {
  using namespace lexweir::audit;

  const auto key = make_test_audit_key(0x55u);
  const auto lines = build_signed_chain_lines(5, key);
  ASSERT_EQ(lines.size(), 5u);

  // 1. Corrupt / truncated JSON line at line 3
  {
    auto corrupt = lines;
    corrupt[2] = "{\"agent\":\"zcode\",\"chain_seq\":3";
    const auto res = verify_audit_chain(join_jsonl_lines(corrupt), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kMalformedJson);
    EXPECT_EQ(res.broken_line_number, 3u);
  }

  // 2. Blank line inserted at line 2 -> fail closed
  {
    const std::string with_blank = lines[0] + "\n\n" + lines[1] + "\n";
    const auto res = verify_audit_chain(with_blank, key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kMalformedJson);
    EXPECT_EQ(res.broken_line_number, 2u);
  }

  // 3. Unknown extra field injected -> fail closed
  {
    auto extra = lines;
    extra[1].insert(extra[1].size() - 1, ",\"prompt_body\":\"secret\"");
    const auto res = verify_audit_chain(join_jsonl_lines(extra), key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kInvalidField);
    EXPECT_EQ(res.broken_line_number, 2u);
  }

  // 4. Short/invalid key fails closed
  {
    std::array<std::uint8_t, 16> short_key{};
    const auto res = verify_audit_chain(join_jsonl_lines(lines), short_key);
    EXPECT_FALSE(res.chain_intact);
    EXPECT_EQ(res.failure_code, AuditVerifyFailure::kInvalidKey);
  }

  // 5. Metadata validator forbids raw source/prompt text or PEM secrets
  {
    auto bad = make_unsigned_entry(1, AuditTrustTier::kLocalPrivate);
    bad.reason_code = "-----BEGIN PRIVATE KEY-----\nabc";
    std::string err;
    EXPECT_FALSE(sign_audit_chain_entry(key, kGenesisPrevHmacHex, bad, err));
  }
}

TEST(AuditHashChain, LockFreeMpscRingTransfersMultiProducerRecordsWithoutLoss) {
  using namespace lexweir::audit;

  AuditDecisionRing<1024> ring;
  constexpr int kProducers = 4;
  constexpr int kPerProducer = 60;
  constexpr int kTotal = kProducers * kPerProducer;

  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (int p = 0; p < kProducers; ++p) {
    producers.emplace_back([&, p]() {
      for (int i = 0; i < kPerProducer; ++i) {
        AuditDecisionRecord rec{};
        rec.timestamp_unix_ms = static_cast<std::uint64_t>(p * 1000 + i + 1);
        rec.policy_rev = 3;
        rec.http_status = 200;
        rec.routed_tier = static_cast<std::uint8_t>(i % 4);
        copy_audit_fixed_string(rec.agent, "zcode");
        copy_audit_fixed_string(rec.decision, "allow");
        copy_audit_fixed_string(rec.upstream_id, "local_private_llm");
        const std::string sha = sha256_hex("p" + std::to_string(p) + "_" + std::to_string(i));
        copy_audit_fixed_string(rec.request_sha256_hex, sha);
        while (!ring.try_push(rec)) {
          std::this_thread::yield();
        }
      }
    });
  }

  int popped = 0;
  std::atomic<bool> done{false};
  std::thread consumer([&]() {
    AuditDecisionRecord out{};
    while (popped < kTotal) {
      if (ring.try_pop(out)) {
        ++popped;
      } else if (done.load(std::memory_order_acquire)) {
        break;
      } else {
        std::this_thread::yield();
      }
    }
  });

  for (auto& t : producers) {
    t.join();
  }
  done.store(true, std::memory_order_release);
  consumer.join();

  EXPECT_EQ(popped, kTotal);
  EXPECT_EQ(ring.dropped_count(), 0u);
}

int main() { return lexweir::guards::harness::run_all_tests(); }
