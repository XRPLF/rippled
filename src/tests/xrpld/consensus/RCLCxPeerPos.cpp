#include <xrpld/app/consensus/RCLCxPeerPos.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>

#include <gtest/gtest.h>

#include <cstddef>

namespace xrpl {

TEST(RCLCxPeerPos, fixed_proposal_has_a_fixed_signature)
{
    // RFC 6979 makes the signature a function of the key and the signing
    // hash alone, so the signature of a fixed proposal is fixed.
    auto const [pk, sk] = generateKeyPair(KeyType::Secp256k1, generateSeed("masterpassphrase"));
    UInt256 prevLedger;
    UInt256 position;
    ASSERT_TRUE(
        prevLedger.parseHex("4BC50C1B9E3F6A2D7C8E5F1A0B9D8C7E6F5A4B3C2D1E0F9A8B7C6D5E4F3A2B1C"));
    ASSERT_TRUE(
        position.parseHex("00000000000000000000000000000000000000000000000000000000000000FF"));

    NetClock::time_point const closeTime{NetClock::duration{800'000'000}};
    RCLCxPeerPos::Proposal const proposal{
        prevLedger, 3, position, closeTime, closeTime, calcNodeID(pk)};

    auto const hash = proposal.signingHash();
    EXPECT_EQ(to_string(hash), "6F763A6D3E9B2519C6AF7679CD0DB1D864553347D3D425015D40D77E324431A8");

    Buffer const sig = signDigest(pk, sk, hash);
    EXPECT_EQ(
        strHex(Slice{sig.data(), sig.size()}),
        "30440220397B4956B4D01B66F3CD884523C5F3DCC13D32C44F97DEE53A25E119C1EFBCF10220163D17"
        "270A3BA651A7566DC49BF09D6C39109A4B4C2146F9112822500DD500AA");

    UInt256 const suppression{1};
    EXPECT_TRUE((RCLCxPeerPos{pk, sig, suppression, proposal}.checkSign()));

    // A changed byte anywhere in the signature fails the check.
    for (std::size_t i = 0; i < sig.size(); ++i)
    {
        Buffer changed{sig.data(), sig.size()};
        changed.data()[i] ^= 1;
        EXPECT_FALSE((RCLCxPeerPos{pk, changed, suppression, proposal}.checkSign())) << i;
    }
}

}  // namespace xrpl
