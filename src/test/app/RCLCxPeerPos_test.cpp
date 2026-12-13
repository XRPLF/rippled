#include <test/jtx/UOVValidatorKey.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace xrpl::test {

class RCLCxPeerPos_test : public beast::unit_test::Suite
{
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
    testFalconProposalSignature()
    {
        testcase("Falcon proposal signature verification");

        // Generate falcon keypair
        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Falcon);

        // Verify key type
        BEAST_EXPECT(publicKeyType(publicKey) == KeyType::Falcon);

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
        BEAST_EXPECT(signature.size() == PublicKey::kFalconSignatureSize);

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

        // The whole 666-byte signature is kept, and it verifies
        BEAST_EXPECT(peerPos.signature().size() == PublicKey::kFalconSignatureSize);
        BEAST_EXPECT(peerPos.checkSign());
    }

    void
    testInvalidFalconSignature()
    {
        testcase("Invalid falcon proposal signature");

        // Generate falcon keypair
        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Falcon);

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
    testShrincsProposalSignature()
    {
        testcase("SHRINCS proposal signature verification");

        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Shrincs);
        BEAST_EXPECT(publicKeyType(publicKey) == KeyType::Shrincs);

        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        RCLCxPeerPos::Proposal const proposal{
            uint256{42}, 5, uint256{100}, closeTime, closeTime, calcNodeID(publicKey)};
        auto const signature = signDigest(publicKey, secretKey, proposal.signingHash());
        BEAST_EXPECT(signature.size() == PublicKey::kShrincsStatelessSignatureSize);

        Slice const sigSlice{signature.data(), signature.size()};
        uint256 const suppression = proposalUniqueId(
            proposal.position(),
            proposal.prevLedger(),
            proposal.proposeSeq(),
            proposal.closeTime(),
            publicKey.slice(),
            sigSlice);
        RCLCxPeerPos const peerPos{publicKey, sigSlice, suppression, proposal};

        // The whole 5,777-byte signature is kept, and it verifies.
        BEAST_EXPECTS(
            peerPos.signature().size() == PublicKey::kShrincsStatelessSignatureSize,
            std::to_string(peerPos.signature().size()));
        BEAST_EXPECT(peerPos.checkSign());
    }

    void
    testSphincsProposalSignature()
    {
        testcase("SLH-DSA proposal signature verification");

        auto const [publicKey, secretKey] = randomKeyPair(KeyType::Sphincs);
        BEAST_EXPECT(publicKeyType(publicKey) == KeyType::Sphincs);

        auto const closeTime = NetClock::time_point{NetClock::duration{123456}};
        RCLCxPeerPos::Proposal const proposal{
            uint256{42}, 5, uint256{100}, closeTime, closeTime, calcNodeID(publicKey)};
        auto const signature = signDigest(publicKey, secretKey, proposal.signingHash());
        BEAST_EXPECT(signature.size() == 7856);

        Slice const sigSlice{signature.data(), signature.size()};
        uint256 const suppression = proposalUniqueId(
            proposal.position(),
            proposal.prevLedger(),
            proposal.proposeSeq(),
            proposal.closeTime(),
            publicKey.slice(),
            sigSlice);
        RCLCxPeerPos const peerPos{publicKey, sigSlice, suppression, proposal};

        // The whole 7,856-byte signature is kept, and it verifies.
        BEAST_EXPECTS(
            peerPos.signature().size() == 7856, std::to_string(peerPos.signature().size()));
        BEAST_EXPECT(peerPos.checkSign());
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

public:
    void
    run() override
    {
        testDilithiumProposalSignature();
        testInvalidDilithiumSignature();
        testFalconProposalSignature();
        testInvalidFalconSignature();
        testShrincsProposalSignature();
        testSphincsProposalSignature();
        testWrongKeyProposalSignature();
        testSecp256k1ProposalSignature();
        testUovProposalSignature();
    }
};

BEAST_DEFINE_TESTSUITE(RCLCxPeerPos, app, xrpl);

}  // namespace xrpl::test
