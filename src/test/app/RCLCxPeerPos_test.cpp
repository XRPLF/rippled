#include <test/jtx/UOVValidatorKey.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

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

    void
    testDilithiumProposalSignature()
    {
        testcase("Dilithium proposal signature verification");

        // Generate dilithium keypair
        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Dilithium);

        // Verify key type
        BEAST_EXPECT(publicKeyType(publicKey) == KeyType::Dilithium);

        // Create a proposal with test data
        uint256 const prevLedger{42};
        uint256 const position{100};
        std::uint32_t const proposeSeq = 5;
        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        auto const now = NetClock::time_point{NetClock::duration{123456}};
        NodeID const nodeID = calcNodeID(publicKey);

        RCLCxPeerPos::Proposal const proposal{
            prevLedger, proposeSeq, position, closeTime, now, nodeID};

        // Calculate signing hash (same as ConsensusProposal::signingHash())
        uint256 const signingHash = sha512Half(
            HashPrefix::Proposal,
            std::uint32_t(proposal.proposeSeq()),
            proposal.closeTime().time_since_epoch().count(),
            proposal.prevLedger(),
            proposal.position());

        // Sign the proposal
        auto signature = signDigest(publicKey, secretKey, signingHash);

        BEAST_EXPECT(!signature.empty());
        BEAST_EXPECT(signature.size() <= 2420);  // Dilithium sig max size

        // Create unique suppression ID
        Slice const sigSlice{signature.data(), signature.size()};
        uint256 const suppression = proposalUniqueId(
            proposal.position(),
            proposal.prevLedger(),
            proposal.proposeSeq(),
            proposal.closeTime(),
            publicKey.slice(),
            sigSlice);

        // Construct RCLCxPeerPos with the signature
        RCLCxPeerPos const peerPos{publicKey, sigSlice, suppression, proposal};

        // Verify the signature
        BEAST_EXPECT(peerPos.checkSign());
    }

    void
    testInvalidDilithiumSignature()
    {
        testcase("Invalid dilithium proposal signature");

        // Generate dilithium keypair
        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Dilithium);

        // Create a proposal
        uint256 const prevLedger{42};
        uint256 const position{100};
        std::uint32_t const proposeSeq = 5;
        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        auto const now = NetClock::time_point{NetClock::duration{123456}};
        NodeID const nodeID = calcNodeID(publicKey);

        RCLCxPeerPos::Proposal const proposal{
            prevLedger, proposeSeq, position, closeTime, now, nodeID};

        // Calculate signing hash
        uint256 const signingHash = sha512Half(
            HashPrefix::Proposal,
            std::uint32_t(proposal.proposeSeq()),
            proposal.closeTime().time_since_epoch().count(),
            proposal.prevLedger(),
            proposal.position());

        // Sign the proposal
        auto signature = signDigest(publicKey, secretKey, signingHash);

        // Corrupt the signature
        if (signature.size() > 10)
        {
            *const_cast<uint8_t*>(signature.data() + 10) ^= 0xFF;  // Flip bits
        }

        // Create unique suppression ID
        Slice const sigSlice{signature.data(), signature.size()};
        uint256 const suppression = proposalUniqueId(
            proposal.position(),
            proposal.prevLedger(),
            proposal.proposeSeq(),
            proposal.closeTime(),
            publicKey.slice(),
            sigSlice);

        // Construct RCLCxPeerPos with the corrupted signature
        RCLCxPeerPos const peerPos{publicKey, sigSlice, suppression, proposal};

        // Verify the signature should fail
        BEAST_EXPECT(!peerPos.checkSign());
    }

    void
    testWrongKeyProposalSignature()
    {
        testcase("Proposal signed with wrong key");

        // Generate two different dilithium keypairs
        auto const [publicKey1, secretKey1] = randomKeyPair(KeyType::Dilithium);
        auto const [publicKey2, secretKey2] = randomKeyPair(KeyType::Dilithium);

        // Create a proposal
        uint256 const prevLedger{42};
        uint256 const position{100};
        std::uint32_t const proposeSeq = 5;
        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        auto const now = NetClock::time_point{NetClock::duration{123456}};
        NodeID const nodeID = calcNodeID(publicKey1);

        RCLCxPeerPos::Proposal const proposal{
            prevLedger, proposeSeq, position, closeTime, now, nodeID};

        // Calculate signing hash
        uint256 const signingHash = sha512Half(
            HashPrefix::Proposal,
            std::uint32_t(proposal.proposeSeq()),
            proposal.closeTime().time_since_epoch().count(),
            proposal.prevLedger(),
            proposal.position());

        // Sign with the WRONG secret key
        auto signature = signDigest(publicKey2, secretKey2, signingHash);

        // Create unique suppression ID
        Slice const sigSlice{signature.data(), signature.size()};
        uint256 const suppression = proposalUniqueId(
            proposal.position(),
            proposal.prevLedger(),
            proposal.proposeSeq(),
            proposal.closeTime(),
            publicKey1.slice(),  // Using publicKey1
            sigSlice);

        // Construct RCLCxPeerPos with publicKey1 but signature from secretKey2
        RCLCxPeerPos const peerPos{
            publicKey1,  // Wrong public key for this signature
            sigSlice,
            suppression,
            proposal};

        // Verify the signature should fail
        BEAST_EXPECT(!peerPos.checkSign());
    }

    void
    testSecp256k1ProposalSignature()
    {
        testcase("secp256k1 proposal signature verification");

        // Generate secp256k1 keypair
        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Secp256k1);

        // Verify key type
        BEAST_EXPECT(publicKeyType(publicKey) == KeyType::Secp256k1);

        // Create a proposal
        uint256 const prevLedger{42};
        uint256 const position{100};
        std::uint32_t const proposeSeq = 5;
        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        auto const now = NetClock::time_point{NetClock::duration{123456}};
        NodeID const nodeID = calcNodeID(publicKey);

        RCLCxPeerPos::Proposal const proposal{
            prevLedger, proposeSeq, position, closeTime, now, nodeID};

        // Calculate signing hash
        uint256 const signingHash = sha512Half(
            HashPrefix::Proposal,
            std::uint32_t(proposal.proposeSeq()),
            proposal.closeTime().time_since_epoch().count(),
            proposal.prevLedger(),
            proposal.position());

        // Sign the proposal
        auto signature = signDigest(publicKey, secretKey, signingHash);

        BEAST_EXPECT(!signature.empty());
        BEAST_EXPECT(signature.size() <= 72);  // secp256k1 sig max size

        // Create unique suppression ID
        Slice const sigSlice{signature.data(), signature.size()};
        uint256 const suppression = proposalUniqueId(
            proposal.position(),
            proposal.prevLedger(),
            proposal.proposeSeq(),
            proposal.closeTime(),
            publicKey.slice(),
            sigSlice);

        // Construct RCLCxPeerPos with the signature
        RCLCxPeerPos const peerPos{publicKey, sigSlice, suppression, proposal};

        // Verify the signature
        BEAST_EXPECT(peerPos.checkSign());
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
        testUovProposalSignature();
        testClassicalProposalSignature();
        testPeerIdText();
        testDilithiumProposalSignature();
        testInvalidDilithiumSignature();
        testWrongKeyProposalSignature();
        testSecp256k1ProposalSignature();
        testSigningVector();
    }
};

BEAST_DEFINE_TESTSUITE(RCLCxPeerPos, app, xrpl);

}  // namespace xrpl::test
