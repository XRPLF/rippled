#include <test/jtx/UOVValidatorKey.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/jss.h>

#include <memory>
#include <string>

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
    testClassicalProposalSignature()
    {
        testcase("Classical proposal signature verification");

        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Secp256k1);

        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        RCLCxPeerPos::Proposal const proposal{
            uint256{42}, 5, uint256{100}, closeTime, closeTime, calcNodeID(publicKey)};

        auto const sig = signDigest(publicKey, secretKey, proposal.signingHash());
        Slice const sigSlice{sig.data(), sig.size()};
        uint256 const suppression{7};

        // A position with no key form verifies with its public key.
        BEAST_EXPECT((RCLCxPeerPos{publicKey, sigSlice, suppression, proposal}.checkSign()));

        // A changed signature does not verify.
        auto tampered = Blob(sig.data(), sig.data() + sig.size());
        tampered.back() ^= 0x01;
        BEAST_EXPECT(
            !(RCLCxPeerPos{publicKey, makeSlice(tampered), suppression, proposal}.checkSign()));

        // 73 bytes that are no signature are kept and do not verify.
        Blob const notASignature(73, 0x01);
        RCLCxPeerPos const longer{publicKey, makeSlice(notASignature), suppression, proposal};
        BEAST_EXPECTS(longer.signature().size() == 73, std::to_string(longer.signature().size()));
        BEAST_EXPECT(!longer.checkSign());
    }

    void
    testPeerIdText()
    {
        testcase("Peer id text of a UOV validator reference");

        auto const reference =
            strUnHex("F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7");
        if (!BEAST_EXPECT(reference))
            return;
        PublicKey const publicKey{makeSlice(*reference)};

        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        RCLCxPeerPos::Proposal const proposal{
            uint256{42}, 5, uint256{100}, closeTime, closeTime, calcNodeID(publicKey)};

        // The signature is not read: any bytes of a valid size do.
        Blob const signature(135, 0x01);
        RCLCxPeerPos const position{publicKey, makeSlice(signature), uint256{7}, proposal};

        // A UOV reference is shown as hex, not as a base58 node public key.
        auto const peerID = position.getJson()[jss::peer_id].asString();
        BEAST_EXPECTS(
            peerID == "F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7", peerID);
    }

public:
    void
    run() override
    {
        testUovProposalSignature();
        testClassicalProposalSignature();
        testPeerIdText();
    }
};

BEAST_DEFINE_TESTSUITE(RCLCxPeerPos, app, xrpl);

}  // namespace xrpl::test
