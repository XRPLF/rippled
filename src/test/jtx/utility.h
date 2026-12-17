#pragma once

#include <test/jtx/Account.h>

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/Sign.h>

#include <stdexcept>
#include <string>
#include <vector>

namespace xrpl::test::jtx {

/**
 * Thrown when parse fails.
 */
struct ParseError : std::logic_error
{
    template <class String>
    explicit ParseError(String const& s) : logic_error(s)
    {
    }
};

/**
 * Convert JSON to STObject.
 * This throws on failure, the JSON must be correct.
 * @note Testing malformed JSON is beyond the scope of
 *       this set of unit test routines.
 */
STObject
parse(json::Value const& jv);

/**
 * The role that signs into an optional signature subfield.
 *
 * @param subField The signature field, or nullptr for the transaction's own
 * signature. Throws if the field does not hold a transaction signature.
 */
SignatureRole
signatureRole(SField const* subField);

/**
 * Sign automatically into a specific Json field of the jv object.
 *
 * @param prefix Prefix to insert before the serialized transaction when
 * hashing. Use signingPrefix to get the prefix that matches the field that
 * holds sigObject.
 * @note This only works on accounts with multi-signing off.
 */
void
sign(
    json::Value const& jv,
    Account const& account,
    json::Value& sigObject,
    HashPrefix prefix = HashPrefix::TxSign);

/**
 * Sign automatically.
 * @note This only works on accounts with multi-signing off.
 */
void
sign(json::Value& jv, Account const& account);

/**
 * Set the fee automatically.
 */
void
fillFee(json::Value& jv, ReadView const& view);

/**
 * Set the sequence number automatically.
 */
void
fillSeq(json::Value& jv, ReadView const& view);

/**
 * Given an xrpld unit test rpc command, return the corresponding JSON.
 */
json::Value
cmdToJSONRPC(std::vector<std::string> const& args, beast::Journal j, unsigned int apiVersion);

/**
 * Name the default account key type in a signing request.
 *
 * A request with `secret` and no `key_type` makes a secp256k1 key on the
 * server, and the server refuses `secret` with `key_type`. When the default
 * account key type is another type, and the secret gives the account of the
 * request with that type, this moves the secret to `passphrase` and adds
 * `key_type`. The account of the request is `account` when the request has
 * it, else the `Delegate` of the transaction, else its `Account`. Every other
 * request stays as it is. A secret of a regular key or of a signer that is not
 * the account of the request is not changed.
 *
 * @param params The parameters of the request.
 * @return true if the request was changed.
 */
bool
nameDefaultKeyType(json::Value& params);

}  // namespace xrpl::test::jtx
