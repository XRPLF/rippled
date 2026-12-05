#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/detail/KeyOperations.h>

namespace xrpl::detail {

namespace {

// A validator reference names a UovIp key, the only uov type; `sk` holds its
// 32 byte seed.

Buffer
signDigest(SecretKey const& sk, UInt256 const& digest)
{
    auto const sig = pq::sign(
        pq::KeyType::UovIp, Slice(sk.data(), sk.size()), Slice(digest.data(), digest.size()));
    if (!sig)
        logicError("signDigest: uov signing failed");
    return Buffer{sig->data(), sig->size()};
}

Buffer
signMessage(PublicKey const&, SecretKey const& sk, Slice const& m)
{
    auto const sig = pq::sign(pq::KeyType::UovIp, Slice(sk.data(), sk.size()), m);
    if (!sig)
        logicError("sign: uov signing failed");
    return Buffer{sig->data(), sig->size()};
}

}  // namespace

// A validator reference is the hash of a key form. It verifies no signature:
// pq::verify() takes the key form.
constinit KeyOperations const kUOVOperations{
    .signDigest = &signDigest,
    .verifyDigest = nullptr,
    .signMessage = &signMessage,
    .verifyMessage = nullptr,
    .derivePublic = nullptr,
};

}  // namespace xrpl::detail
