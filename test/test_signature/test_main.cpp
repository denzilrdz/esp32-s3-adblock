// Tests for lib/core/update/signature: the trailer of a release file, and what may be installed. The
// signatures come from a stand-in here; tools/test_firmware_signature.py checks this code with openssl's.

#include <unity.h>

#include <algorithm>
#include <cstring>

#include <string>
#include <vector>

#include "update/signature.h"

using update::Allow;
using update::Signature;
using Bytes = std::vector<uint8_t>;

namespace {

uint8_t gMain[update::kPublicKeySize], gSpare[update::kPublicKeySize], gOther[update::kPublicKeySize];

// "Signature" of a digest by a key: 0x30, length, then the SHA-256 of both, twice (66 bytes).
Bytes fakeSign(const uint8_t* key, const uint8_t* digest) {
  uint8_t h[32];
  util::Sha256 s;
  s.update(key, update::kPublicKeySize);
  s.update(digest, 32);
  s.finish(h);
  Bytes der = {0x30, 64};
  der.insert(der.end(), h, h + 32);
  der.insert(der.end(), h, h + 32);
  return der;
}

class FakeVerifier final : public hal::ISignatureVerifier {
 public:
  hal::Verdict verify(const uint8_t* key, const uint8_t* digest, const uint8_t* sig, size_t len) override {
    calls++;
    if (key == broken || allBroken) return hal::Verdict::kFailed;
    const Bytes want = fakeSign(key, digest);
    return len == want.size() && memcmp(sig, want.data(), len) == 0 ? hal::Verdict::kValid
                                                                    : hal::Verdict::kWrong;
  }
  int calls = 0;
  const uint8_t* broken = nullptr;  // checking with this key fails
  bool allBroken = false;
};

Bytes image(size_t len) {
  Bytes b(len);
  for (size_t i = 0; i < len; i++) b[i] = static_cast<uint8_t>(i * 31 + (i >> 8));
  return b;
}

// Written out here on purpose, not shared with the code under test.
Bytes sign(const Bytes& img, std::string version, const uint8_t* key, std::string target = "esp32s3") {
  uint8_t h[32], digest[32];
  util::sha256(img.data(), img.size(), h);
  std::string m = "esp32-s3-adblock firmware v1";
  m.resize(32, '\0');
  target.resize(16, '\0');
  version.resize(16, '\0');
  m += target + version;
  m.append(reinterpret_cast<const char*>(h), 32);
  util::sha256(reinterpret_cast<const uint8_t*>(m.data()), m.size(), digest);
  Bytes sig = fakeSign(key, digest);
  sig.resize(80, 0);
  const std::string magic = "S3ADBLOCK-SIG-1\n";
  Bytes f = img;
  f.insert(f.end(), target.begin(), target.end());
  f.insert(f.end(), version.begin(), version.end());
  f.insert(f.end(), sig.begin(), sig.end());
  f.insert(f.end(), magic.begin(), magic.end());
  return f;
}

struct Result {
  Signature found;
  std::string target, version;
  int calls;
};

Result check(const Bytes& file, size_t piece = 1436, update::SigningKeys keys = {gMain, gSpare}) {
  update::SignedFile f;
  for (size_t i = 0; i < file.size(); i += piece) f.feed(file.data() + i, std::min(file.size() - i, piece));
  FakeVerifier v;
  const Signature s = f.check(keys, v);
  return {s, f.target(), f.version(), v.calls};
}

void expect(Signature want, const Bytes& file) {
  TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(check(file).found));
}

// The answer for a file on a board that runs 1.2.3 for the esp32s3.
std::string problem(const Bytes& file, Allow allow, const char* running = "1.2.3") {
  update::SignedFile f;
  f.feed(file.data(), file.size());
  FakeVerifier v;
  const Signature s = f.check({gMain, gSpare}, v);
  const char* text = update::signatureProblem(s, f, "esp32s3", running, allow);
  return text ? text : "";
}

}  // namespace

void setUp() {
  memset(gMain, 1, sizeof(gMain));
  memset(gSpare, 2, sizeof(gSpare));
  memset(gOther, 3, sizeof(gOther));
}
void tearDown() {}

static void test_main_and_spare_key_are_accepted() {
  const Bytes img = image(5000);
  Result r = check(sign(img, "1.0.0", gMain));
  TEST_ASSERT_TRUE(r.found == Signature::kMain);
  TEST_ASSERT_EQUAL_STRING("1.0.0", r.version.c_str());
  TEST_ASSERT_EQUAL_STRING("esp32s3", r.target.c_str());
  TEST_ASSERT_EQUAL(1, r.calls);
  r = check(sign(img, "1234.10.1234", gSpare, "abcdefghij-0189"));
  TEST_ASSERT_TRUE(r.found == Signature::kSpare);
  TEST_ASSERT_EQUAL_STRING("1234.10.1234", r.version.c_str());
  TEST_ASSERT_EQUAL_STRING("abcdefghij-0189", r.target.c_str());
}

static void test_pieces_of_any_size_give_the_same_answer() {
  for (const size_t len : {0u, 1u, 127u, 128u, 129u, 700u}) {
    const Bytes f = sign(image(len), "1.0.0", gMain);
    for (size_t piece = 1; piece <= f.size() + 1; piece++)
      TEST_ASSERT_TRUE(check(f, piece).found == Signature::kMain);
  }
  // Pieces that differ within one file, empty ones too.
  const Bytes f = sign(image(4000), "1.0.0", gMain);
  update::SignedFile s;
  size_t at = 0, n = 0;
  while (at < f.size()) {
    const size_t len = std::min(f.size() - at, n);
    s.feed(f.data() + at, len);
    at += len;
    n = (n * 7 + 3) % 331;
  }
  FakeVerifier v;
  TEST_ASSERT_TRUE(s.check({gMain, gSpare}, v) == Signature::kMain);
}

static void test_a_file_in_two_pieces_cut_anywhere() {
  const Bytes f = sign(image(500), "1.0.0", gMain);
  for (size_t cut = 0; cut <= f.size(); cut++) {
    update::SignedFile s;
    s.feed(f.data(), cut);
    s.feed(f.data() + cut, f.size() - cut);
    FakeVerifier v;
    TEST_ASSERT_TRUE(s.check({gMain, gSpare}, v) == Signature::kMain);
  }
}

static void test_a_wrong_key_is_refused_after_both_were_tried() {
  const Result r = check(sign(image(300), "1.0.0", gOther));
  TEST_ASSERT_TRUE(r.found == Signature::kWrong);
  TEST_ASSERT_EQUAL_STRING("", r.version.c_str());  // nothing to rely on
  TEST_ASSERT_EQUAL_STRING("", r.target.c_str());
  TEST_ASSERT_EQUAL(2, r.calls);
}

static void test_every_flipped_bit_is_noticed() {
  const Bytes good = sign(image(200), "1.0.0", gMain);
  for (size_t i = 0; i < good.size() * 8; i++) {
    Bytes f = good;
    f[i / 8] ^= static_cast<uint8_t>(1 << (i % 8));
    const Signature s = check(f).found;
    if (i / 8 < good.size() - 16)
      TEST_ASSERT_TRUE(s == Signature::kWrong);
    else  // without its last line it is a file without a trailer, or with one of a later format
      TEST_ASSERT_TRUE(s == Signature::kMissing || s == Signature::kNewer);
  }
}

static void test_a_cut_or_longer_file_is_refused() {
  const Bytes good = sign(image(400), "1.0.0", gMain);
  for (size_t len = 0; len < good.size(); len++)
    expect(Signature::kMissing, Bytes(good.begin(), good.begin() + static_cast<long>(len)));
  // Shorter than a trailer, but with its last line.
  for (size_t len = 16; len < 128; len++)
    expect(Signature::kMissing, Bytes(good.end() - static_cast<long>(len), good.end()));
  Bytes f = good;
  f.push_back(0);
  expect(Signature::kMissing, f);
  f = good;
  f.insert(f.begin(), 0);
  expect(Signature::kWrong, f);
  f = good;
  f.erase(f.begin() + 100);
  expect(Signature::kWrong, f);
}

static void test_target_and_version_belong_to_the_signature() {
  const Bytes img = image(400);
  Bytes f = sign(img, "1.0.0", gMain);
  f[416] = '9';
  expect(Signature::kWrong, f);
  f = sign(img, "1.0.0", gMain);
  f[406] = '2';  // esp32s2
  expect(Signature::kWrong, f);
  // A trailer from another release.
  const Bytes other = sign(image(401), "1.0.1", gMain);
  f = img;
  f.insert(f.end(), other.end() - 128, other.end());
  expect(Signature::kWrong, f);
}

static void test_a_signed_trailer_has_one_valid_form() {
  const auto refused = [](const Bytes& f, const char* what) {
    const Result r = check(f);
    TEST_ASSERT_TRUE_MESSAGE(r.found == Signature::kWrong, what);
    TEST_ASSERT_EQUAL_MESSAGE(0, r.calls, what);
  };
  for (const char* v : {"", "1", "1.0", "1.0.0.0", "v1.0.0", "1.0.0-rc1", "1..0", "1.0.", " 1.0.0",
                        "12345.0.0", "1.0.0123456789ab", "1.0.0000000000000"})
    refused(sign(image(300), v, gMain), v);
  refused(sign(image(300), std::string("1.0.0\0x", 7), gMain), "behind the version");
  for (const char* t :
       {"", "ESP32S3", "esp32 s3", "esp32_s3", "esp32s3\n", "esp32s3\xff", "a234567890123456"})
    refused(sign(image(300), "1.0.0", gMain, t), t);
  refused(sign(image(300), "1.0.0", gMain, std::string("esp32s3\0\0\0\0\0\0\0\0x", 16)), "behind the target");
}

static void test_a_field_that_is_no_signature_never_reaches_the_verifier() {
  const Bytes good = sign(image(300), "1.0.0", gMain);
  const size_t sig = good.size() - 96;
  for (const int len : {0, 5, 71, 78, 127, 255}) {
    Bytes f = good;
    f[sig + 1] = static_cast<uint8_t>(len);
    const Result r = check(f);
    TEST_ASSERT_TRUE(r.found == Signature::kWrong);
    TEST_ASSERT_EQUAL(0, r.calls);
  }
  Bytes f = good;
  f[sig] = 0x31;
  TEST_ASSERT_EQUAL(0, check(f).calls);
  for (size_t i = sig + 66; i < sig + 80; i++) {  // something behind it
    f = good;
    f[i] = 1;
    TEST_ASSERT_TRUE(check(f).found == Signature::kWrong);
    TEST_ASSERT_EQUAL(0, check(f).calls);
  }
}

static void test_a_later_format_is_told_apart() {
  // Whatever it holds and however long it is: the last line says so.
  for (const size_t len : {0u, 40u, 5000u}) {
    Bytes f = image(len);
    const std::string magic = "S3ADBLOCK-SIG-2\n";
    f.insert(f.end(), magic.begin(), magic.end());
    expect(Signature::kNewer, f);
  }
  Bytes f = sign(image(300), "1.0.0", gMain);
  f[f.size() - 2] = '9';
  expect(Signature::kNewer, f);
  for (const char c : {'0', 'x', '\0'}) {
    f[f.size() - 2] = static_cast<uint8_t>(c);
    expect(Signature::kMissing, f);
  }
}

static void test_one_key_or_none() {
  const Bytes f = sign(image(300), "1.0.0", gSpare);
  TEST_ASSERT_TRUE(check(f, 100, {gMain, nullptr}).found == Signature::kWrong);
  TEST_ASSERT_TRUE(check(f, 100, {nullptr, gSpare}).found == Signature::kSpare);
  TEST_ASSERT_TRUE(check(f, 100, {}).found == Signature::kWrong);
  TEST_ASSERT_EQUAL(0, check(f, 100, {}).calls);
  TEST_ASSERT_FALSE(update::SigningKeys{}.any());
  TEST_ASSERT_TRUE((update::SigningKeys{gMain, nullptr}).any());
}

static void test_what_may_be_installed() {
  const Bytes img = image(300);
  for (const uint8_t* key : {gMain, gSpare}) {
    for (const char* v : {"1.2.3", "1.2.4", "1.3.0", "2.0.0", "1.10.0"})
      TEST_ASSERT_EQUAL_STRING("", problem(sign(img, v, key), Allow::kSigned).c_str());
    for (const char* v : {"1.2.2", "1.1.9", "0.99.99"}) {
      const Bytes f = sign(img, v, key);
      TEST_ASSERT_EQUAL_STRING("This version is older than the one you have. Nothing changed.",
                               problem(f, Allow::kSigned).c_str());
      TEST_ASSERT_EQUAL_STRING("", problem(f, Allow::kOlder).c_str());
      TEST_ASSERT_EQUAL_STRING("", problem(f, Allow::kUnsigned).c_str());
    }
  }
  // A fork that names its versions differently must stay able to update.
  TEST_ASSERT_EQUAL_STRING("", problem(sign(img, "1.0.0", gMain), Allow::kSigned, "0.0.0-dev").c_str());
}

static void test_only_the_last_question_lets_other_files_in() {
  const Bytes img = image(300);
  Bytes newer = img;
  const std::string magic = "S3ADBLOCK-SIG-2\n";
  newer.insert(newer.end(), magic.begin(), magic.end());
  const struct {
    Bytes file;
    const char* text;
  } cases[] = {
      {img, "This file isn't signed by the project. Nothing changed."},
      {{}, "This file isn't signed by the project. Nothing changed."},
      {newer, "This file is made for a newer version: this one can't check its signature. Nothing changed."},
      {sign(img, "2.0.0", gOther),
       "The signature doesn't match: the file was changed, or somebody else signed it. Nothing changed."},
      {sign(img, "2.0.0", gMain, "esp32s3-stick"),
       "This file is for another kind of board. Nothing changed."},
      {sign(img, "1.0.0", gMain, "esp32s"), "This file is for another kind of board. Nothing changed."},
  };
  for (const auto& c : cases) {
    TEST_ASSERT_EQUAL_STRING(c.text, problem(c.file, Allow::kSigned).c_str());
    TEST_ASSERT_EQUAL_STRING(c.text, problem(c.file, Allow::kOlder).c_str());
    TEST_ASSERT_EQUAL_STRING("", problem(c.file, Allow::kUnsigned).c_str());
  }
}

static void test_a_check_that_fails_is_no_verdict_and_no_permission() {
  const auto found = [](const Bytes& f, const uint8_t* broken, bool all, const char* text) {
    update::SignedFile s;
    s.feed(f.data(), f.size());
    FakeVerifier v;
    v.broken = broken;
    v.allBroken = all;
    const Signature r = s.check({gMain, gSpare}, v);
    for (const Allow a : {Allow::kSigned, Allow::kOlder}) {
      const char* problem = update::signatureProblem(r, s, "esp32s3", "1.0.0", a);
      TEST_ASSERT_EQUAL_STRING(text, problem ? problem : "");
    }
    return r;
  };
  const char* const kTryAgain =
      "The signature couldn't be checked, probably because memory is short. Nothing changed; try again.";
  const Bytes byMain = sign(image(300), "1.0.0", gMain), bySpare = sign(image(300), "1.0.0", gSpare);
  const Bytes byOther = sign(image(300), "1.0.0", gOther);
  TEST_ASSERT_TRUE(found(byMain, nullptr, true, kTryAgain) == Signature::kFailed);
  TEST_ASSERT_TRUE(found(byMain, gMain, false, kTryAgain) == Signature::kFailed);
  TEST_ASSERT_TRUE(found(bySpare, gSpare, false, kTryAgain) == Signature::kFailed);
  // Whose it is can't be said while one key wasn't tried.
  TEST_ASSERT_TRUE(found(byOther, gMain, false, kTryAgain) == Signature::kFailed);
  TEST_ASSERT_TRUE(found(byOther, gSpare, false, kTryAgain) == Signature::kFailed);
  // The other key fits: that is enough.
  TEST_ASSERT_TRUE(found(bySpare, gMain, false, "") == Signature::kSpare);
}

static void test_only_the_exact_words_allow_anything() {
  TEST_ASSERT_TRUE(update::parseAllow("older") == Allow::kOlder);
  TEST_ASSERT_TRUE(update::parseAllow("unsigned") == Allow::kUnsigned);
  for (const char* t : {"", "1", "true", "Older", "unsigned ", "unsignedx", "older,unsigned"})
    TEST_ASSERT_TRUE(update::parseAllow(t) == Allow::kSigned);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_main_and_spare_key_are_accepted);
  RUN_TEST(test_pieces_of_any_size_give_the_same_answer);
  RUN_TEST(test_a_file_in_two_pieces_cut_anywhere);
  RUN_TEST(test_a_wrong_key_is_refused_after_both_were_tried);
  RUN_TEST(test_every_flipped_bit_is_noticed);
  RUN_TEST(test_a_cut_or_longer_file_is_refused);
  RUN_TEST(test_target_and_version_belong_to_the_signature);
  RUN_TEST(test_a_signed_trailer_has_one_valid_form);
  RUN_TEST(test_a_field_that_is_no_signature_never_reaches_the_verifier);
  RUN_TEST(test_a_later_format_is_told_apart);
  RUN_TEST(test_one_key_or_none);
  RUN_TEST(test_what_may_be_installed);
  RUN_TEST(test_only_the_last_question_lets_other_files_in);
  RUN_TEST(test_a_check_that_fails_is_no_verdict_and_no_permission);
  RUN_TEST(test_only_the_exact_words_allow_anything);
  return UNITY_END();
}
