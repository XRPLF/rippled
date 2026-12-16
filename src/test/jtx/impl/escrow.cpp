#include <test/jtx/escrow.h>

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <cstdint>
#include <vector>

/**
 * Escrow operations.
 */
namespace xrpl::test::jtx::escrow {

namespace {

// Appends one DER value to `out`: the identifier octet, the length octets and
// the bytes of `value`.
void
appendDer(std::vector<std::uint8_t>& out, std::uint8_t identifier, Slice value)
{
    out.push_back(identifier);
    if (value.size() < 0x80)
    {
        out.push_back(static_cast<std::uint8_t>(value.size()));
    }
    else
    {
        std::size_t count = 0;
        for (auto rest = value.size(); rest != 0; rest >>= 8)
            ++count;
        out.push_back(static_cast<std::uint8_t>(0x80 | count));
        while (count-- != 0)
            out.push_back(static_cast<std::uint8_t>(value.size() >> (8 * count)));
    }
    out.insert(out.end(), value.data(), value.data() + value.size());
}

}  // namespace

json::Value
create(AccountID const& account, AccountID const& to, STAmount const& amount)
{
    json::Value jv;
    jv[jss::TransactionType] = jss::EscrowCreate;
    jv[jss::Flags] = tfFullyCanonicalSig;
    jv[jss::Account] = to_string(account);
    jv[jss::Destination] = to_string(to);
    jv[jss::Amount] = amount.getJson(JsonOptions::Values::None);
    return jv;
}

json::Value
finish(AccountID const& account, AccountID const& from, std::uint32_t seq)
{
    json::Value jv;
    jv[jss::TransactionType] = jss::EscrowFinish;
    jv[jss::Flags] = tfFullyCanonicalSig;
    jv[jss::Account] = to_string(account);
    jv[sfOwner.jsonName] = to_string(from);
    jv[sfOfferSequence.jsonName] = seq;
    return jv;
}

json::Value
cancel(AccountID const& account, Account const& from, std::uint32_t seq)
{
    json::Value jv;
    jv[jss::TransactionType] = jss::EscrowCancel;
    jv[jss::Flags] = tfFullyCanonicalSig;
    jv[jss::Account] = to_string(account);
    jv[sfOwner.jsonName] = from.human();
    jv[sfOfferSequence.jsonName] = seq;
    return jv;
}

Rate
rate(Env const& env, Account const& account, std::uint32_t const& seq)
{
    auto const sle = env.le(keylet::escrow(account.id(), SeqProxy::rawSequence(seq)));
    if (sle->isFieldPresent(sfTransferRate))
        return xrpl::Rate((*sle)[sfTransferRate]);
    return Rate{0};
}

Buffer
keyCondition(PublicKey const& pk)
{
    // The fingerprint is the SHA-256 of the sequence that holds the key.
    std::vector<std::uint8_t> key;
    appendDer(key, 0x80, pk.slice());
    std::vector<std::uint8_t> sequence;
    appendDer(sequence, 0x30, makeSlice(key));
    Sha256Hasher hasher;
    hasher(sequence.data(), sequence.size());
    auto const fingerprint = static_cast<Sha256Hasher::result_type>(hasher);

    // The cost is the size of the key, as a DER integer: the fewest octets,
    // with a zero octet first when the top bit of the value is set.
    std::vector<std::uint8_t> cost;
    for (auto rest = pk.size(); rest != 0; rest >>= 8)
        cost.insert(cost.begin(), static_cast<std::uint8_t>(rest));
    if ((cost.front() & 0x80) != 0)
        cost.insert(cost.begin(), 0x00);

    std::vector<std::uint8_t> fields;
    appendDer(fields, 0x80, makeSlice(fingerprint));
    appendDer(fields, 0x81, makeSlice(cost));
    std::vector<std::uint8_t> condition;
    appendDer(condition, 0xA5, makeSlice(fields));
    return {condition.data(), condition.size()};
}

Buffer
keyFulfillment(
    PublicKey const& pk,
    SecretKey const& sk,
    AccountID const& owner,
    std::uint32_t seq,
    std::uint32_t networkID)
{
    Serializer msg;
    msg.add32(HashPrefix::EscrowCondition);
    msg.add32(networkID);
    msg.addBitString(keylet::escrow(owner, SeqProxy::rawSequence(seq)).key);
    auto const signature = xrpl::sign(pk, sk, msg.slice());

    std::vector<std::uint8_t> fields;
    appendDer(fields, 0x80, pk.slice());
    appendDer(fields, 0x81, signature);
    std::vector<std::uint8_t> fulfillment;
    appendDer(fulfillment, 0xA5, makeSlice(fields));
    return {fulfillment.data(), fulfillment.size()};
}

}  // namespace xrpl::test::jtx::escrow
