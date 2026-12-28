#include "common/Manifest.h"
#include "common/PublicKey.h"
#include "common/Signature.h"
#include "release_test_key.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

int main() {
    using namespace DeltaRing;
    using namespace DeltaRingTest;

    const std::string hash_a(64, 'a');
    const std::string hash_b(64, 'b');

    auto sign_payload = [](std::string_view payload) {
        uint8_t sig[kSignatureSize]{};
        CHECK(SignMessage(payload, sig));
        return "signature " + Base64Encode(sig, sizeof(sig)) + "\n" + std::string(payload);
    };

    // Valid manifest.
    const std::string good = MakeSignedManifest("0.1.0", 1234, hash_a, 56789, hash_b);
    Manifest m{};
    CHECK(ParseAndVerifyManifest(good, m) == ManifestError::Ok);
    CHECK((m.version == Version{0, 1, 0}));
    CHECK(m.loader.name == "WTSAPI32.dll");
    CHECK(m.loader.size == 1234);
    CHECK(HexEncode(m.loader.sha256, kSha256Size) == hash_a);
    CHECK(m.mod.name == "DeltaRing.dll");
    CHECK(m.mod.size == 56789);
    CHECK(HexEncode(m.mod.sha256, kSha256Size) == hash_b);
    CHECK(FindFile(m, "DeltaRing.dll") == &m.mod);
    CHECK(FindFile(m, "WTSAPI32.dll") == &m.loader);
    CHECK(FindFile(m, "other.dll") == nullptr);

    // An all-zero key accepts nothing.
    const uint8_t zero_key[kPublicKeySize]{};
    CHECK(IsZeroKey(zero_key));
    CHECK(ParseAndVerifyManifest(good, m, zero_key) == ManifestError::BadSignature);

    // The release key is set, and rejects a manifest signed with the test key.
    CHECK(!IsZeroKey(kProductionPublicKey));
    CHECK(ParseAndVerifyManifest(good, m, kProductionPublicKey) == ManifestError::BadSignature);

    // Tampered payload fails signature verification.
    std::string tampered = good;
    const size_t pos = tampered.find("0.1.0");
    CHECK(pos != std::string::npos);
    tampered[pos + 4] = '1';
    CHECK(ParseAndVerifyManifest(tampered, m) == ManifestError::BadSignature);

    // Tampered signature fails.
    std::string bad_sig = good;
    bad_sig[12] = (bad_sig[12] == 'A') ? 'B' : 'A';
    CHECK(ParseAndVerifyManifest(bad_sig, m) == ManifestError::BadSignature);

    // Trailing CR rejected.
    std::string crlf = good;
    crlf.replace(crlf.find('\n'), 1, "\r\n");
    CHECK(ParseAndVerifyManifest(crlf, m) == ManifestError::BadFormat);

    // Over 4 KB rejected.
    std::string huge = good + std::string(kMaxManifestBytes, 'x');
    CHECK(ParseAndVerifyManifest(huge, m) == ManifestError::TooLarge);

    // Strict payload checks (even with a valid signature!).
    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 2\nversion 0.1.0\nfile WTSAPI32.dll 10 " + hash_a +
                           "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::BadFormat);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nunknown foo\nfile WTSAPI32.dll 10 " +
                           hash_a + "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::BadFormat);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nversion 0.2.0\nfile WTSAPI32.dll 10 " +
                           hash_a + "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::DuplicateField);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nfile WTSAPI32.dll 10 " + hash_a +
                           "\nfile WTSAPI32.dll 10 " + hash_a + "\nfile DeltaRing.dll 20 " +
                           hash_b + "\n"),
              m) == ManifestError::DuplicateField);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nfile evil.dll 10 " + hash_a +
                           "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::BadFile);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nfile WTSAPI32.dll 0 " + hash_a +
                           "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::BadFile);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nfile WTSAPI32.dll 67108865 " + hash_a +
                           "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::BadFile);

    const std::string upper_hash(64, 'A');
    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nfile WTSAPI32.dll 10 " + upper_hash +
                           "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::BadFile);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nversion 0.1.0\nfile WTSAPI32.dll 10 " + hash_a + "\n"),
              m) == ManifestError::MissingField);

    CHECK(ParseAndVerifyManifest(
              sign_payload("deltaring 1\nfile WTSAPI32.dll 10 " + hash_a +
                           "\nfile DeltaRing.dll 20 " + hash_b + "\n"),
              m) == ManifestError::MissingField);

    // Every single changed bit counts, in the signature and in the signed text.
    {
        const size_t text_at = good.find('\n') + 1;
        std::vector<uint8_t> sig;
        CHECK(Base64DecodeStrict(std::string_view(good).substr(10, text_at - 11), sig) && sig.size() == kSignatureSize);
        for (size_t bit = 0; bit < sig.size() * 8; ++bit) {
            sig[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
            CHECK(ParseAndVerifyManifest("signature " + Base64Encode(sig.data(), sig.size()) + "\n" + good.substr(text_at), m) ==
                  ManifestError::BadSignature);
            sig[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        }
        for (size_t i = text_at; i < good.size(); ++i) {
            std::string bad = good;
            bad[i] = static_cast<char>(bad[i] ^ 1);
            CHECK(ParseAndVerifyManifest(bad, m) != ManifestError::Ok);
        }
        // Another spelling of the same signature: harmless, but there is to be only one.
        const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (size_t at : {text_at - 4, text_at - 3, text_at - 2}) {
            for (char c : alphabet + "=") {
                std::string other = good;
                if (other[at] == c)
                    continue;
                other[at] = c;
                CHECK(ParseAndVerifyManifest(other, m) == ManifestError::BadSignature);
            }
        }
    }

    std::puts("release_manifest_test: PASS");
    return 0;
}
