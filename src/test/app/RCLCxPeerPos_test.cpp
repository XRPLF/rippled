#include <test/jtx/UOVValidatorKey.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>

#include <cstddef>
#include <memory>

namespace xrpl::test {

class RCLCxPeerPos_test : public beast::unit_test::Suite
{
    void
    testUovProposalSignature()
    {
        testcase("uov proposal signature verification");

        auto const signing = jtx::randomUOVValidatorKey();
        auto const keyForm = std::make_shared<Blob const>(signing.keyForm);

        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        RCLCxPeerPos::Proposal const proposal{
            uint256{42}, 5, uint256{100}, closeTime, closeTime, calcNodeID(signing.reference)};

        auto const sig = signDigest(signing.reference, signing.seed, proposal.signingHash());
        BEAST_EXPECT(sig.size() == 135);
        Slice const sigSlice{sig.data(), sig.size()};
        uint256 const suppression = proposalUniqueId(
            proposal.position(),
            proposal.prevLedger(),
            proposal.proposeSeq(),
            proposal.closeTime(),
            signing.reference.slice(),
            sigSlice);

        // The reference verifies with the key form it resolved to.
        BEAST_EXPECT((
            RCLCxPeerPos{signing.reference, sigSlice, suppression, proposal, keyForm}.checkSign()));

        // Without a key form, or with another key's, it does not.
        BEAST_EXPECT(
            !(RCLCxPeerPos{signing.reference, sigSlice, suppression, proposal}.checkSign()));
        auto const other = std::make_shared<Blob const>(jtx::randomUOVValidatorKey().keyForm);
        BEAST_EXPECT(
            !(RCLCxPeerPos{signing.reference, sigSlice, suppression, proposal, other}.checkSign()));

        // A changed signature does not verify.
        auto tampered = Blob(sig.data(), sig.data() + sig.size());
        tampered[10] ^= 0xFF;
        BEAST_EXPECT(
            !(RCLCxPeerPos{signing.reference, makeSlice(tampered), suppression, proposal, keyForm}
                  .checkSign()));
    }

    void
    testSigningVector()
    {
        testcase("Fixed proposal signature");

        // RFC 6979 makes the signature a function of the key and the signing
        // hash alone, so the signature of a fixed proposal is fixed.
        auto const [pk, sk] = generateKeyPair(KeyType::Secp256k1, generateSeed("masterpassphrase"));
        UInt256 prevLedger;
        UInt256 position;
        if (!BEAST_EXPECT(
                prevLedger.parseHex(
                    "4BC50C1B9E3F6A2D7C8E5F1A0B9D8C7E6F5A4B3C2D1E0F9A8B7C6D5E4F3A2B1C") &&
                position.parseHex(
                    "00000000000000000000000000000000000000000000000000000000000000FF")))
            return;

        NetClock::time_point const closeTime{NetClock::duration{800'000'000}};
        RCLCxPeerPos::Proposal const proposal{
            prevLedger, 3, position, closeTime, closeTime, calcNodeID(pk)};

        auto const hash = proposal.signingHash();
        BEAST_EXPECTS(
            to_string(hash) == "6F763A6D3E9B2519C6AF7679CD0DB1D864553347D3D425015D40D77E324431A8",
            to_string(hash));

        Buffer const sig = signDigest(pk, sk, hash);
        auto const hex = strHex(Slice{sig.data(), sig.size()});
        BEAST_EXPECTS(
            hex ==
                "30440220397B4956B4D01B66F3CD884523C5F3DCC13D32C44F97DEE53A25E119C1EFBCF10220163D17"
                "270A3BA651A7566DC49BF09D6C39109A4B4C2146F9112822500DD500AA",
            hex);

        UInt256 const suppression{1};
        BEAST_EXPECT((RCLCxPeerPos{pk, sig, suppression, proposal}.checkSign()));

        // A changed byte anywhere in the signature fails the check.
        for (std::size_t i = 0; i < sig.size(); ++i)
        {
            Buffer changed{sig.data(), sig.size()};
            changed.data()[i] ^= 1;
            BEAST_EXPECT(!(RCLCxPeerPos{pk, changed, suppression, proposal}.checkSign()));
        }
    }

public:
    void
    run() override
    {
        testSigningVector();
        testUovProposalSignature();
    }
};

BEAST_DEFINE_TESTSUITE(RCLCxPeerPos, app, xrpl);

}  // namespace xrpl::test
