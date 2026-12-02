#include <test/jtx/Env.h>
#include <test/jtx/ReorderFields.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Peer.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/resource/Fees.h>

#include <xrpl.pb.h>

#include <cstdint>
#include <memory>

namespace xrpl::test {

using namespace jtx;

// Drives PeerImp::onMessage(TMValidation) directly to prove that a validation
// delivered in a non-canonical wire encoding (fields reordered) is rejected:
// the peer is charged a fee and the message is dropped before its suppression
// key is registered. Accepting such encodings would let a malicious relay
// bypass duplicate detection by reordering the fields of a valid validation.
class ValidationRelay_test : public beast::unit_test::Suite
{
    // Build a signed validation whose sign time is current relative to the
    // environment, so that PeerImp::onMessage passes the isCurrent() gate.
    static std::shared_ptr<STValidation>
    makeValidation(
        jtx::Env& env,
        std::uint32_t ledgerSeq,
        UInt256 const& ledgerHash,
        UInt256 const& consensusHash)
    {
        auto const keys = randomKeyPair(KeyType::Secp256k1);
        return std::make_shared<STValidation>(
            env.app().getTimeKeeper().closeTime(),
            keys.first,
            keys.second,
            calcNodeID(keys.first),
            [&](STValidation& v) {
                v.setFieldH256(sfLedgerHash, ledgerHash);
                v.setFieldU32(sfLedgerSequence, ledgerSeq);
                v.setFieldH256(sfConsensusHash, consensusHash);
                v.setFlag(kVfFullValidation);
            });
    }

    static std::shared_ptr<protocol::TMValidation>
    makeMessage(Blob const& blob)
    {
        auto m = std::make_shared<protocol::TMValidation>();
        m->set_validation(blob.data(), blob.size());
        return m;
    }

    void
    testCanonicalValidationAccepted()
    {
        testcase("Canonical validation is accepted without penalty");

        Env env{*this};
        auto const peer = makeCapturePeer(env);

        // An honest, already-canonical validation must pass the canonical-form
        // check, incur no punitive fee, and reach the suppression stage. This
        // positive control confirms the harness drives onMessage past its
        // early-return gates.
        auto const val = makeValidation(env, 1, UInt256{1}, UInt256{2});
        Blob const canonical = val->getSerialized();
        UInt256 const canonicalKey = sha512Half(makeSlice(canonical));

        peer->onMessage(makeMessage(canonical));

        // No punitive charge: the fee remains at the default trivial level.
        BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);

        // A probe peer id distinct from the one used by onMessage; only the
        // presence of the key entry matters for the returned status.
        Peer::ID constexpr kProbe = 0xFFFF;

        // The handler registered the key, so this probe finds it already
        // present (addSuppressionPeer returns false).
        BEAST_EXPECT(!env.app().getHashRouter().addSuppressionPeer(canonicalKey, kProbe));
    }

    void
    testNonCanonicalValidationCharged()
    {
        testcase("Non-canonical validation is charged and dropped");

        Env env{*this};
        auto const peer = makeCapturePeer(env);

        // A fresh validation delivered with its fields reordered on the wire.
        // The signature is still valid (it is computed over the canonically
        // sorted fields), but the encoding itself is not canonical.
        auto const val = makeValidation(env, 2, UInt256{3}, UInt256{4});
        Blob const canonical = val->getSerialized();
        Blob const reordered = reverseFieldOrder(*val);
        UInt256 const canonicalKey = sha512Half(makeSlice(canonical));
        UInt256 const reorderedKey = sha512Half(makeSlice(reordered));

        // Sanity: the reordered encoding is genuinely different bytes.
        BEAST_EXPECT(reordered != canonical);
        BEAST_EXPECT(reorderedKey != canonicalKey);

        peer->onMessage(makeMessage(reordered));

        // The peer is charged the invalid-data fee for the non-canonical
        // encoding.
        BEAST_EXPECT(peer->feeCharge() == resource::kFeeInvalidData);

        // A probe peer id distinct from the one used by onMessage; only the
        // presence of the key entry matters for the returned status.
        Peer::ID constexpr kProbe = 0xFFFF;

        // The handler returned before registering any suppression key, so
        // neither the canonical nor the reordered key was recorded: both probes
        // create a new entry (addSuppressionPeer returns true).
        BEAST_EXPECT(env.app().getHashRouter().addSuppressionPeer(canonicalKey, kProbe));
        BEAST_EXPECT(env.app().getHashRouter().addSuppressionPeer(reorderedKey, kProbe));
    }

public:
    void
    run() override
    {
        testCanonicalValidationAccepted();
        testNonCanonicalValidationCharged();
    }
};

BEAST_DEFINE_TESTSUITE(ValidationRelay, overlay, xrpl);

}  // namespace xrpl::test
