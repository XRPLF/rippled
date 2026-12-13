#include <xrpl/protocol/STTx.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Batch.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SOTemplate.h>
#include <xrpl/protocol/STAccount.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STBase.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>

#include <boost/container/flat_set.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl {

static auto
getTxFormat(TxType type)
{
    auto format = TxFormats::getInstance().findByType(type);

    if (format == nullptr)
    {
        Throw<std::runtime_error>(std::format(
            "Invalid transaction type {}", safeCast<std::underlying_type_t<TxType>>(type)));
    }

    return format;
}

STTx::STTx(STObject&& object)
    : STObject(std::move(object)), txType_(safeCast<TxType>(getFieldU16(sfTransactionType)))
{
    applyTemplate(getTxFormat(txType_)->getSOTemplate());  //  may throw
    tid_ = getHash(HashPrefix::TransactionId);
    buildBatchTxns();
}

STTx::STTx(SerialIter& sit) : STObject(sfTransaction)
{
    int const length = sit.getBytesLeft();

    if ((length < kTxMinSizeBytes) || (length > kTxMaxSizeBytes))
        Throw<std::runtime_error>("Transaction length invalid");

    if (set(sit))
        Throw<std::runtime_error>("Transaction contains an object terminator");

    txType_ = safeCast<TxType>(getFieldU16(sfTransactionType));

    applyTemplate(getTxFormat(txType_)->getSOTemplate());  // May throw
    tid_ = getHash(HashPrefix::TransactionId);
    buildBatchTxns();
}

STTx::STTx(TxType type, std::function<void(STObject&)> assembler) : STObject(sfTransaction)
{
    auto format = getTxFormat(type);

    set(format->getSOTemplate());
    setFieldU16(sfTransactionType, format->getType());

    assembler(*this);

    // txType_ must be read after the object is assembled, so this cannot be a
    // member initializer.
    // NOLINTNEXTLINE(cppcoreguidelines-prefer-member-initializer)
    txType_ = safeCast<TxType>(getFieldU16(sfTransactionType));

    if (txType_ != type)
        logicError("Transaction type was mutated during assembly");

    tid_ = getHash(HashPrefix::TransactionId);
    buildBatchTxns();
}

STBase*
STTx::copy(std::size_t n, void* buf) const
{
    return emplace(n, buf, *this);
}

STBase*
STTx::move(std::size_t n, void* buf)
{
    return emplace(n, buf, std::move(*this));
}

// STObject functions.
SerializedTypeID
STTx::getSType() const
{
    return STI_TRANSACTION;
}

std::string
STTx::getFullText() const
{
    std::string ret = "\"";
    ret += to_string(getTransactionID());
    ret += "\" = {";
    ret += STObject::getFullText();
    ret += '}';
    return ret;
}

boost::container::flat_set<AccountID>
STTx::getMentionedAccounts() const
{
    boost::container::flat_set<AccountID> list;

    for (auto const& it : *this)
    {
        if (auto sacc = dynamic_cast<STAccount const*>(&it))
        {
            XRPL_ASSERT(!sacc->isDefault(), "xrpl::STTx::getMentionedAccounts : account is set");
            if (!sacc->isDefault())
                list.insert(sacc->value());
        }
        else if (auto samt = dynamic_cast<STAmount const*>(&it))
        {
            auto const& issuer = samt->getIssuer();
            if (!isXRP(issuer))
                list.insert(issuer);
        }
    }

    return list;
}

static Blob
getSigningData(STTx const& that, HashPrefix prefix)
{
    Serializer s;
    s.add32(prefix);
    that.addWithoutSigningFields(s);
    return s.getData();
}

UInt256
STTx::getSigningHash() const
{
    return STObject::getSigningHash(HashPrefix::TxSign);
}

Blob
STTx::getSignature(STObject const& sigObject)
{
    try
    {
        auto const spk = sigObject.getFieldVL(sfSigningPubKey);
        if (publicKeyType(makeSlice(spk)) == KeyType::P256 &&
            sigObject.isFieldPresent(sfPasskeySignature))
        {
            auto const passkeySig = sigObject.getFieldObject(sfPasskeySignature);
            return passkeySig.getFieldVL(sfSignature);
        }
        return sigObject.getFieldVL(sfTxnSignature);
    }
    catch (std::exception const&)
    {
        return Blob();
    }
}

SeqProxy
STTx::getSeqProxy() const
{
    std::uint32_t const seq{getFieldU32(sfSequence)};
    if (seq != 0)
        return SeqProxy::rawSequence(seq);

    std::optional<std::uint32_t> const ticketSeq{at(~sfTicketSequence)};
    if (!ticketSeq)
    {
        // No TicketSequence specified.  Return the Sequence, whatever it is.
        return SeqProxy::rawSequence(seq);
    }

    return SeqProxy::rawTicket(*ticketSeq);
}

void
STTx::sign(PublicKey const& publicKey, SecretKey const& secretKey)
{
    // The account's own signature always covers the plain transaction prefix;
    // see signingPrefix for the role signatures that do not.
    auto const data = getSigningData(*this, HashPrefix::TxSign);

    setFieldVL(sfTxnSignature, xrpl::sign(publicKey, secretKey, makeSlice(data)));
    tid_ = getHash(HashPrefix::TransactionId);
}

void
STTx::sign(
    PublicKey const& publicKey,
    SecretKey const& secretKey,
    SignatureRole role,
    Rules const& rules)
{
    auto const data = getSigningData(*this, signingPrefix(role, false, rules));

    auto const sig = xrpl::sign(publicKey, secretKey, makeSlice(data));

    if (auto const target = signatureField(role))
    {
        peekFieldObject(*target).setFieldVL(sfTxnSignature, sig);
    }
    else
    {
        setFieldVL(sfTxnSignature, sig);
    }

    tid_ = getHash(HashPrefix::TransactionId);
}

std::expected<void, std::string>
STTx::checkSign(
    Rules const& rules,
    STObject const& sigObject,
    SignatureRole role,
    PQKeyLookup const& lookup,
    PQReferencePolicy policy,
    SignatureScope scope) const
{
    try
    {
        // Determine whether we're single- or multi-signing by looking
        // at the SigningPubKey.  If it's empty we must be
        // multi-signing.  Otherwise we're single-signing.

        Blob const& signingPubKey = sigObject.getFieldVL(sfSigningPubKey);
        bool const multiSigning = signingPubKey.empty();
        auto const prefix = signingPrefix(role, multiSigning, rules);
        return multiSigning ? checkMultiSign(rules, sigObject, prefix, lookup, policy, scope)
                            : checkSingleSign(rules, sigObject, prefix, lookup, policy, scope);
    }
    catch (...)
    {
        return std::unexpected("Internal signature check failure.");
    }
}

std::expected<void, std::string>
STTx::checkSign(
    Rules const& rules,
    PQKeyLookup const& lookup,
    PQReferencePolicy policy,
    SignatureScope scope) const
{
    // A publishing PQKeySet resolves a reference to its own key from its
    // PQPublicKey field, in every signature it carries.
    PQKeyLookup ownKeyLookup;
    if (auto const ownKeyID = publishedPQKeyID())
    {
        ownKeyLookup = [this, &lookup, ownKeyID](AccountID const& id) -> std::optional<Blob> {
            if (id == *ownKeyID)
                return getFieldVL(sfPQPublicKey);
            if (lookup)
                return lookup(id);
            return std::nullopt;
        };
    }
    PQKeyLookup const& keyLookup = ownKeyLookup ? ownKeyLookup : lookup;

    if (auto const ret =
            checkSign(rules, *this, SignatureRole::Transaction, keyLookup, policy, scope);
        !ret)
        return ret;

    if (isFieldPresent(sfCounterpartySignature))
    {
        auto const counterSig = getFieldObject(sfCounterpartySignature);
        if (auto const ret =
                checkSign(rules, counterSig, SignatureRole::Counterparty, keyLookup, policy, scope);
            !ret)
            return std::unexpected("Counterparty: " + ret.error());
    }

    if (isFieldPresent(sfSponsorSignature))
    {
        auto const sponsorSignatureObj = getFieldObject(sfSponsorSignature);
        if (auto const ret = checkSign(
                rules, sponsorSignatureObj, SignatureRole::Sponsor, keyLookup, policy, scope);
            !ret)
            return std::unexpected("Sponsor: " + ret.error());
    }

    // Verify batch signer signatures here so they are cached with the rest
    // of signature checking.
    if (isFieldPresent(sfBatchSigners))
    {
        if (auto const ret = checkBatchSign(rules, keyLookup, policy, scope); !ret)
            return ret;
    }
    return {};
}

std::expected<void, std::string>
STTx::checkBatchSign(
    Rules const& rules,
    PQKeyLookup const& lookup,
    PQReferencePolicy policy,
    SignatureScope scope) const
{
    try
    {
        if (getTxnType() != ttBATCH)
        {
            // LCOV_EXCL_START
            UNREACHABLE("STTx::checkBatchSign : not a batch transaction");
            return std::unexpected("Not a batch transaction.");
            // LCOV_EXCL_STOP
        }
        if (!isFieldPresent(sfBatchSigners))
            return std::unexpected("Missing BatchSigners field.");  // LCOV_EXCL_LINE
        STArray const& signers{getFieldArray(sfBatchSigners)};
        // Bound signature verification to the protocol cap. This runs in
        // checkValidity (via checkSign) at relay / submit time, BEFORE preflight
        // and passesLocalChecks enforce the cap. Without this guard a malicious
        // peer could put an oversized sfBatchSigners array in a 1 MB blob and
        // force one signature verification per entry before any of those checks
        // (or the fee charge) runs.
        if (signers.size() > kMaxBatchSigners)
            return std::unexpected("BatchSigners array exceeds max entries.");
        // Defensive.
        if (!batchTxns_)
        {
            // LCOV_EXCL_START
            UNREACHABLE("STTx::checkBatchSign : batch transactions not built");
            return std::unexpected("Missing inner transactions.");
            // LCOV_EXCL_STOP
        }
        auto const txIds = getBatchTransactionIDs();
        for (auto const& signer : signers)
        {
            Blob const& signingPubKey = signer.getFieldVL(sfSigningPubKey);
            auto const result = signingPubKey.empty()
                ? checkBatchMultiSign(rules, signer, txIds, lookup, policy, scope)
                : checkBatchSingleSign(rules, signer, txIds, lookup, policy, scope);

            if (!result)
                return result;
        }
        return {};
    }
    catch (std::exception const& e)
    {
        // LCOV_EXCL_START
        return std::unexpected(std::string("Internal batch signature check failure: ") + e.what());
        // LCOV_EXCL_STOP
    }
}

namespace {

// Calls `f` with each SigningPubKey of `tx`: its own, each Signers entry's, those of the
// CounterpartySignature and SponsorSignature and their Signers, and those of each BatchSigners
// entry and its Signers.
template <class F>
void
forEachSigningPubKey(STTx const& tx, F&& f)
{
    auto const addKey = [&f](STObject const& object) {
        if (object.isFieldPresent(sfSigningPubKey))
            f(object.getFieldVL(sfSigningPubKey));
    };
    auto const addSignatureObject = [&addKey](STObject const& object) {
        addKey(object);
        if (object.isFieldPresent(sfSigners))
        {
            for (auto const& signer : object.getFieldArray(sfSigners))
                addKey(signer);
        }
    };

    addSignatureObject(tx);
    for (auto const* const field : {&sfCounterpartySignature, &sfSponsorSignature})
    {
        if (tx.isFieldPresent(*field))
            addSignatureObject(tx.getFieldObject(*field));
    }
    if (tx.isFieldPresent(sfBatchSigners))
    {
        for (auto const& batchSigner : tx.getFieldArray(sfBatchSigners))
            addSignatureObject(batchSigner);
    }
}

}  // namespace

std::vector<AccountID>
STTx::pqKeyReferences() const
{
    std::vector<AccountID> ids;
    forEachSigningPubKey(*this, [&ids](Blob const& key) {
        if (pq::isKeyReference(makeSlice(key)))
            ids.push_back(pq::referenceAccountID(makeSlice(key)));
    });
    return ids;
}

bool
pq::signsWithDilithium(STTx const& tx)
{
    bool found = false;
    forEachSigningPubKey(tx, [&found](Blob const& key) {
        found = found || publicKeyType(makeSlice(key)) == xrpl::KeyType::Dilithium;
    });
    return found;
}

bool
pq::signsWithFalcon(STTx const& tx)
{
    bool found = false;
    forEachSigningPubKey(tx, [&found](Blob const& key) {
        found = found || publicKeyType(makeSlice(key)) == xrpl::KeyType::Falcon;
    });
    return found;
}

bool
pq::signsWithShrincs(STTx const& tx)
{
    bool found = false;
    forEachSigningPubKey(tx, [&found](Blob const& key) {
        found = found || publicKeyType(makeSlice(key)) == xrpl::KeyType::Shrincs;
    });
    return found;
}

bool
pq::signsWithSphincs(STTx const& tx)
{
    bool found = false;
    forEachSigningPubKey(tx, [&found](Blob const& key) {
        found = found || publicKeyType(makeSlice(key)) == xrpl::KeyType::Sphincs;
    });
    return found;
}

bool
pq::signsWithMLDSA65(STTx const& tx)
{
    bool found = false;
    forEachSigningPubKey(tx, [&found](Blob const& key) {
        found = found || publicKeyType(makeSlice(key)) == xrpl::KeyType::MLDSA65;
    });
    return found;
}

bool
pq::hasPostQuantumSignature(STTx const& tx)
{
    if (signsWithFalcon(tx))
        return true;
    if (signsWithShrincs(tx))
        return true;
    if (signsWithSphincs(tx))
        return true;
    if (signsWithMLDSA65(tx))
        return true;
    return signsWithDilithium(tx) || !tx.pqKeyReferences().empty();
}

std::optional<AccountID>
STTx::publishedPQKeyID() const
{
    if (getTxnType() != ttPQ_KEY_SET)
        return std::nullopt;
    auto const key = (*this)[~sfPQPublicKey];
    if (!key || !pq::isInlineKey(*key))
        return std::nullopt;
    return pq::calcAccountID(*key);
}

namespace {

/**
 * Verify one signature with a SigningPubKey: a key of an enabled type (a
 * Dilithium key while Quantum is enabled), or a UOV account reference while
 * UOV is enabled. The UOV key form is not a
 * SigningPubKey: only PQKeySet.PQPublicKey carries it.
 *
 * A reference resolves through `lookup` to a PQPublicKey ledger entry,
 * except one to `ownKeyID`, the key a publishing PQKeySet carries; only a
 * ledger entry's key enters the account key cache. With `scope`
 * references, a key of another type is not verified.
 *
 * Returns an error string, or std::nullopt when the signature verified
 * (or a reference that `lookup` does not resolve is deferred).
 */
std::optional<std::string>
verifyAnyKey(
    Blob const& spk,
    Slice const& data,
    Blob const& signature,
    Rules const& rules,
    STTx::PQKeyLookup const& lookup,
    STTx::PQReferencePolicy policy,
    std::optional<AccountID> const& ownKeyID,
    STTx::SignatureScope scope)
{
    auto const key = makeSlice(spk);

    // The same rule as signer resolution: a classical key, a Dilithium key while Quantum is
    // enabled, or an account reference while QuantumUOV is enabled.
    auto const signer = pq::signingKeyAccountID(key, rules);
    if (!signer)
        return std::string("Invalid signature.");

    if (enabledPublicKeyType(key, rules))
    {
        if (scope == STTx::SignatureScope::References)
            return std::nullopt;
        if (verify(PublicKey(key), data, makeSlice(signature)))
            return std::nullopt;
        return std::string("Invalid signature.");
    }

    auto const id = *signer;
    auto const resolved = lookup ? lookup(id) : std::nullopt;
    if (!resolved)
    {
        if (policy == STTx::PQReferencePolicy::Defer)
            return std::nullopt;
        return std::string("Unknown PQ key reference.");
    }
    auto const keyForm = makeSlice(*resolved);
    // The ledger (or whoever answered the lookup) is not trusted: the key
    // must hash to the key id the reference names.
    if (!pq::isInlineKey(keyForm) || pq::calcAccountID(keyForm) != id)
        return std::string("PQ key reference does not match key.");
    bool const verified = id == ownKeyID ? pq::verify(keyForm, data, makeSlice(signature))
                                         : pq::verifyLedgerKey(keyForm, data, makeSlice(signature));
    if (verified)
        return std::nullopt;
    return std::string("Invalid signature.");
}

}  // namespace

json::Value
STTx::getJson(JsonOptions options) const
{
    json::Value ret = STObject::getJson(JsonOptions::Values::None);
    if (!(options & JsonOptions::Values::DisableApiPriorV2))
        ret[jss::hash] = to_string(getTransactionID());
    return ret;
}

json::Value
STTx::getJson(JsonOptions options, bool binary) const
{
    bool const v1 = !(options & JsonOptions::Values::DisableApiPriorV2);

    if (binary)
    {
        Serializer const s = STObject::getSerializer();
        std::string const dataBin = strHex(s.peekData());

        if (v1)
        {
            json::Value ret(json::ValueType::Object);
            ret[jss::tx] = dataBin;
            ret[jss::hash] = to_string(getTransactionID());
            return ret;
        }

        return json::Value{dataBin};
    }

    json::Value ret = STObject::getJson(JsonOptions::Values::None);
    if (v1)
        ret[jss::hash] = to_string(getTransactionID());

    return ret;
}

std::string const&
STTx::getMetaSQLInsertReplaceHeader()
{
    static std::string const kSql =
        "INSERT OR REPLACE INTO Transactions "
        "(TransID, TransType, FromAcct, FromSeq, LedgerSeq, Status, RawTxn, "
        "TxnMeta)"
        " VALUES ";

    return kSql;
}

std::string
STTx::getMetaSQL(std::uint32_t inLedger, std::string const& escapedMetaData) const
{
    Serializer s;
    add(s);
    return getMetaSQL(s, inLedger, TxnSql::Validated, escapedMetaData);
}

// VFALCO This could be a free function elsewhere
std::string
STTx::getMetaSQL(
    Serializer rawTxn,
    std::uint32_t inLedger,
    TxnSql status,
    std::string const& escapedMetaData) const
{
    std::string rTxn = sqlBlobLiteral(rawTxn.peekData());

    auto format = TxFormats::getInstance().findByType(txType_);
    XRPL_ASSERT(format, "xrpl::STTx::getMetaSQL : non-null type format");

    return std::format(
        "('{}', '{}', '{}', '{}', '{}', '{}', {}, {})",
        to_string(getTransactionID()),
        format->getName(),
        toBase58(getAccountID(sfAccount)),
        getFieldU32(sfSequence),
        inLedger,
        safeCast<char>(status),
        rTxn,
        escapedMetaData);
}

/**
 * Verify a P-256 passkey signature with WebAuthn challenge validation.
 * Validates that the clientDataJSON challenge matches the expected signing
 * data, then verifies the ECDSA signature against the WebAuthn authenticator
 * data. Returns true if the signature is valid, false otherwise.
 */
static bool
verifyPasskeySignature(
    Slice const& publicKey,
    STObject const& passkeySig,
    Slice const& expectedSigningData) noexcept
{
    try
    {
        auto const authenticatorData = passkeySig.getFieldVL(sfAuthenticatorData);
        auto const clientDataJSON = passkeySig.getFieldVL(sfClientDataJSON);

        // Validate that the WebAuthn challenge in clientDataJSON matches
        // the transaction signing data. Without this, a passkey signature
        // from any website could be replayed to authorize transactions.
        std::string const cdj(clientDataJSON.begin(), clientDataJSON.end());
        json::Value parsed;
        json::Reader reader;
        if (!reader.parse(cdj, parsed) || !parsed.isObject())
            return false;

        // Verify type is "webauthn.get"
        if (!parsed.isMember("type") || parsed["type"].asString() != "webauthn.get")
            return false;

        // Verify challenge field exists
        if (!parsed.isMember("challenge") || !parsed["challenge"].isString())
            return false;

        // The base64url-decoded challenge must equal the signing data byte for byte
        auto const challengeBytes = base64urlDecode(parsed["challenge"].asString());
        if (makeSlice(challengeBytes) != expectedSigningData)
            return false;

        // Build WebAuthn signing data: authenticatorData || SHA-256(clientDataJSON)
        auto const clientDataHash = sha256(makeSlice(clientDataJSON));

        Blob signingData(authenticatorData.begin(), authenticatorData.end());
        signingData.insert(
            signingData.end(),
            clientDataHash.data(),
            clientDataHash.data() + clientDataHash.size());

        Blob const signature = passkeySig.getFieldVL(sfSignature);
        return verify(PublicKey(publicKey), makeSlice(signingData), makeSlice(signature));
    }
    catch (std::exception const&)
    {
        return false;
    }
}

/**
 * Verify a signature on a signing object.
 * Handles both standard signatures (sfTxnSignature) and P-256 passkey
 * signatures (sfPasskeySignature with WebAuthn challenge validation).
 */
static bool
verifySigObject(STObject const& sigObject, Slice const& data) noexcept
{
    try
    {
        auto const spk = sigObject.getFieldVL(sfSigningPubKey);
        auto const keyType = publicKeyType(makeSlice(spk));
        if (!keyType)
            return false;

        if (*keyType == KeyType::P256 && sigObject.isFieldPresent(sfPasskeySignature))
        {
            auto const passkeySig = sigObject.getFieldObject(sfPasskeySignature);
            return verifyPasskeySignature(makeSlice(spk), passkeySig, data);
        }

        Blob const signature = sigObject.getFieldVL(sfTxnSignature);
        return verify(PublicKey(makeSlice(spk)), data, makeSlice(signature));
    }
    catch (std::exception const&)
    {
        return false;
    }
}

/**
 * Verify the signature of one signing object: a P-256 signature, standard
 * (sfTxnSignature) or passkey (sfPasskeySignature), with verifySigObject, and
 * any other signature with verifyAnyKey.
 *
 * A P-256 key is never a UOV account reference, so with `scope` references
 * its signature is left to the verdict the caller holds. A P-256 key is
 * verified whatever the rules: without featurePasskey, preflightCheckPasskey
 * rejects it with temDISABLED.
 *
 * Returns an error string, or std::nullopt when the signature verified.
 */
static std::optional<std::string>
verifySignature(
    STObject const& sigObject,
    Slice const& data,
    Rules const& rules,
    STTx::PQKeyLookup const& lookup,
    STTx::PQReferencePolicy policy,
    std::optional<AccountID> const& ownKeyID,
    STTx::SignatureScope scope)
{
    auto const spk = sigObject.getFieldVL(sfSigningPubKey);

    if (publicKeyType(makeSlice(spk)) != KeyType::P256)
    {
        Blob const signature = sigObject.getFieldVL(sfTxnSignature);
        return verifyAnyKey(spk, data, signature, rules, lookup, policy, ownKeyID, scope);
    }

    if (scope == STTx::SignatureScope::References)
        return std::nullopt;
    if (verifySigObject(sigObject, data))
        return std::nullopt;
    return std::string("Invalid signature.");
}

static std::expected<void, std::string>
singleSignHelper(
    Rules const& rules,
    STObject const& sigObject,
    Slice const& data,
    STTx::PQKeyLookup const& lookup,
    STTx::PQReferencePolicy policy,
    std::optional<AccountID> const& ownKeyID,
    STTx::SignatureScope scope)
{
    // We don't allow both a non-empty sfSigningPubKey and an sfSigners.
    // That would allow the transaction to be signed two ways.  So if both
    // fields are present the signature is invalid.
    if (sigObject.isFieldPresent(sfSigners))
        return std::unexpected("Cannot both single- and multi-sign.");

    std::optional<std::string> failure = "Invalid signature.";
    try
    {
        failure = verifySignature(sigObject, data, rules, lookup, policy, ownKeyID, scope);
    }
    catch (std::exception const&)
    {
        failure = "Invalid signature.";
    }

    if (failure)
        return std::unexpected(*failure);

    return {};
}

std::expected<void, std::string>
STTx::checkSingleSign(
    Rules const& rules,
    STObject const& sigObject,
    HashPrefix prefix,
    PQKeyLookup const& lookup,
    PQReferencePolicy policy,
    SignatureScope scope) const
{
    auto const data = getSigningData(*this, prefix);
    return singleSignHelper(
        rules, sigObject, makeSlice(data), lookup, policy, publishedPQKeyID(), scope);
}

std::expected<void, std::string>
STTx::checkBatchSingleSign(
    Rules const& rules,
    STObject const& batchSigner,
    std::vector<UInt256> const& txIds,
    PQKeyLookup const& lookup,
    PQReferencePolicy policy,
    SignatureScope scope) const
{
    XRPL_ASSERT(getTxnType() == ttBATCH, "STTx::checkBatchSingleSign : batch transaction");
    Serializer msg;
    serializeBatch(msg, getAccountID(sfAccount), getSeqProxy().value(), getFlags(), txIds);
    finishMultiSigningData(batchSigner.getAccountID(sfAccount), msg);
    return singleSignHelper(
        rules, batchSigner, msg.slice(), lookup, policy, publishedPQKeyID(), scope);
}

std::expected<void, std::string>
multiSignHelper(
    Rules const& rules,
    STObject const& sigObject,
    std::optional<AccountID> txnAccountID,
    std::function<Serializer(AccountID const&)> makeMsg,
    STTx::PQKeyLookup const& lookup,
    STTx::PQReferencePolicy policy,
    std::optional<AccountID> const& ownKeyID,
    STTx::SignatureScope scope)
{
    // Make sure the MultiSigners are present.  Otherwise they are not
    // attempting multi-signing and we just have a bad SigningPubKey.
    if (!sigObject.isFieldPresent(sfSigners))
        return std::unexpected("Empty SigningPubKey.");

    // We don't allow both an sfSigners and an sfTxnSignature.  Both fields
    // being present would indicate that the transaction is signed both ways.
    if (sigObject.isFieldPresent(sfTxnSignature))
        return std::unexpected("Cannot both single- and multi-sign.");

    STArray const& signers{sigObject.getFieldArray(sfSigners)};

    // There are well known bounds that the number of signers must be within.
    if (signers.size() < STTx::kMinMultiSigners || signers.size() > STTx::kMaxMultiSigners)
        return std::unexpected("Invalid Signers array size.");

    // Signers must be in sorted order by AccountID.
    AccountID lastAccountID(beast::kZero);

    for (auto const& signer : signers)
    {
        auto const accountID = signer.getAccountID(sfAccount);

        // The account owner may not usually multisign for themselves.
        // If they can, txnAccountID will be unseated, which is not equal to any
        // value.
        if (txnAccountID == accountID)
            return std::unexpected("Invalid multisigner.");

        // No duplicate signers allowed.
        if (lastAccountID == accountID)
            return std::unexpected("Duplicate Signers not allowed.");

        // Accounts must be in order by account ID.  No duplicates allowed.
        if (lastAccountID > accountID)
            return std::unexpected("Unsorted Signers array.");

        // The next signature must be greater than this one.
        lastAccountID = accountID;

        // Verify the signature.
        std::optional<std::string> failure = "Invalid signature.";
        std::optional<std::string> errorWhat;
        try
        {
            auto const msgSerializer = makeMsg(accountID);
            failure = verifySignature(
                signer, msgSerializer.slice(), rules, lookup, policy, ownKeyID, scope);
        }
        catch (std::exception const& e)
        {
            // We assume any problem lies with the signature.
            failure = "Invalid signature.";
            errorWhat = e.what();
        }
        if (failure)
        {
            if (*failure == "Invalid signature.")
            {
                return std::unexpected(
                    std::string("Invalid signature on account ") + toBase58(accountID) +
                    (errorWhat ? ": " + *errorWhat : "") + ".");
            }
            return std::unexpected(*failure + std::string(" Account ") + toBase58(accountID) + ".");
        }
    }
    // All signatures verified.
    return {};
}

std::expected<void, std::string>
STTx::checkBatchMultiSign(
    Rules const& rules,
    STObject const& batchSigner,
    std::vector<UInt256> const& txIds,
    PQKeyLookup const& lookup,
    PQReferencePolicy policy,
    SignatureScope scope) const
{
    XRPL_ASSERT(getTxnType() == ttBATCH, "STTx::checkBatchMultiSign : batch transaction");
    // We can ease the computational load inside the loop a bit by
    // pre-constructing part of the data that we hash.  Fill a Serializer
    // with the stuff that stays constant from signature to signature.
    auto const batchSignerAccount = batchSigner.getAccountID(sfAccount);
    Serializer dataStart;
    serializeBatch(dataStart, getAccountID(sfAccount), getSeqProxy().value(), getFlags(), txIds);
    dataStart.addBitString(batchSignerAccount);
    return multiSignHelper(
        rules,
        batchSigner,
        batchSignerAccount,
        [&dataStart](AccountID const& accountID) -> Serializer {
            Serializer s = dataStart;
            finishMultiSigningData(accountID, s);
            return s;
        },
        lookup,
        policy,
        publishedPQKeyID(),
        scope);
}

std::expected<void, std::string>
STTx::checkMultiSign(
    Rules const& rules,
    STObject const& sigObject,
    HashPrefix prefix,
    PQKeyLookup const& lookup,
    PQReferencePolicy policy,
    SignatureScope scope) const
{
    // Used inside the loop in multiSignHelper to enforce that
    // the account owner may not multisign for themselves.
    // For delegated transactions sfDelegate is the account whose signer list is checked,
    // the delegate account itself can not be among the signers.
    auto const txnAccountID =
        &sigObject != this ? std::nullopt : std::optional<AccountID>(getInitiator());

    // We can ease the computational load inside the loop a bit by
    // pre-constructing part of the data that we hash.  Fill a Serializer
    // with the stuff that stays constant from signature to signature.
    Serializer dataStart = startMultiSigningData(*this, prefix);
    return multiSignHelper(
        rules,
        sigObject,
        txnAccountID,
        [&dataStart](AccountID const& accountID) -> Serializer {
            Serializer s = dataStart;
            finishMultiSigningData(accountID, s);
            return s;
        },
        lookup,
        policy,
        publishedPQKeyID(),
        scope);
}

void
STTx::buildBatchTxns()
{
    // Precondition: the template must have been applied first, so the fields
    // (including sfRawTransactions) are canonical before the inner txns are
    // hashed. The constructors call this immediately after applying the
    // template; isFree() being false confirms a template is set.
    XRPL_ASSERT(!isFree(), "STTx::buildBatchTxns : template applied");
    if (getTxnType() != ttBATCH)
        return;
    // A Batch always seats its inner transactions here, so every downstream
    // consumer can rely on them. sfRawTransactions is required by the format
    // (applyTemplate rejects a Batch without it); this guards a future change
    // that made it optional.
    if (!isFieldPresent(sfRawTransactions))
    {
        // LCOV_EXCL_START
        UNREACHABLE("STTx::buildBatchTxns : missing RawTransactions");
        Throw<std::runtime_error>("Batch has no RawTransactions.");
        // LCOV_EXCL_STOP
    }

    auto const& raw = getFieldArray(sfRawTransactions);
    if (raw.size() > kMaxBatchTxCount)
        Throw<std::runtime_error>("Batch has too many inner transactions.");

    // Build and validate each inner as an STTx once. A malformed inner throws;
    // a nested batch is rejected before building it (a batch cannot contain a
    // batch, and building one would recurse).
    auto& txns = batchTxns_.emplace();
    txns.reserve(raw.size());
    for (STObject const& rb : raw)
    {
        if (rb.getFieldU16(sfTransactionType) == ttBATCH)
            Throw<std::runtime_error>("Batch inner transaction cannot be a Batch.");

        txns.push_back(std::make_shared<STTx const>(STObject{rb}));
    }
}

std::vector<UInt256>
STTx::getBatchTransactionIDs() const
{
    auto const& txns = getBatchTransactions();
    std::vector<UInt256> ids;
    ids.reserve(txns.size());
    for (auto const& stx : txns)
        ids.push_back(stx->getTransactionID());
    return ids;
}

std::vector<std::shared_ptr<STTx const>> const&
STTx::getBatchTransactions() const
{
    XRPL_ASSERT(getTxnType() == ttBATCH, "STTx::getBatchTransactions : batch transaction");
    XRPL_ASSERT(batchTxns_.has_value(), "STTx::getBatchTransactions : batch transactions built");
    XRPL_ASSERT(
        batchTxns_->size() == getFieldArray(sfRawTransactions).size(),
        "STTx::getBatchTransactions : batch transactions size mismatch");
    return *batchTxns_;
}

AccountID
STTx::getInitiator() const
{
    // If sfDelegate is present, the delegate account is the initiator
    // note: if a delegate is specified, its authorization to act on behalf of the account is
    // enforced in `Transactor::invokeCheckPermission`
    // cryptographic signature validity is checked separately (e.g., in `Transactor::checkSign`)
    if (isFieldPresent(sfDelegate))
        return getAccountID(sfDelegate);

    // Default initiator
    return getAccountID(sfAccount);
}

AccountID
STTx::getFeePayerID() const
{
    if (isFieldPresent(sfSponsor) && ((getFieldU32(sfSponsorFlags) & spfSponsorFee) != 0u))
        return at(sfSponsor);

    return getInitiator();
}

//------------------------------------------------------------------------------

static bool
isMemoOkay(STObject const& st, std::string& reason)
{
    if (!st.isFieldPresent(sfMemos))
        return true;

    auto const& memos = st.getFieldArray(sfMemos);

    // The number 2048 is a preallocation hint, not a hard limit
    // to avoid allocate/copy/free's
    Serializer s(2048);
    memos.add(s);

    // FIXME move the memo limit into a config tunable
    if (s.getDataLength() > 1024)
    {
        reason = "The memo exceeds the maximum allowed size.";
        return false;
    }

    for (auto const& memo : memos)
    {
        auto memoObj = dynamic_cast<STObject const*>(&memo);

        if ((memoObj == nullptr) || (memoObj->getFName() != sfMemo))
        {
            reason = "A memo array may contain only Memo objects.";
            return false;
        }

        for (auto const& memoElement : *memoObj)
        {
            auto const& name = memoElement.getFName();

            if (name != sfMemoType && name != sfMemoData && name != sfMemoFormat)
            {
                reason =
                    "A memo may contain only MemoType, MemoData or "
                    "MemoFormat fields.";
                return false;
            }

            // The raw data is stored as hex-octets, which we want to decode.
            auto optData = strUnHex(memoElement.getText());

            if (!optData)
            {
                reason =
                    "The MemoType, MemoData and MemoFormat fields may "
                    "only contain hex-encoded data.";
                return false;
            }

            if (name == sfMemoData)
                continue;

            // The only allowed characters for MemoType and MemoFormat are the
            // characters allowed in URLs per RFC 3986: alphanumerics and the
            // following symbols: -._~:/?#[]@!$&'()*+,;=%
            static constexpr std::array<char, 256> const kAllowedSymbols = [] {
                std::array<char, 256> a{};

                std::string_view const symbols(
                    "0123456789"
                    "-._~:/?#[]@!$&'()*+,;=%"
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                    "abcdefghijklmnopqrstuvwxyz");

                for (unsigned char const c : symbols)
                    a[c] = 1;
                return a;
            }();

            for (unsigned char const c : *optData)
            {
                if (kAllowedSymbols[c] == 0)
                {
                    reason =
                        "The MemoType and MemoFormat fields may only "
                        "contain characters that are allowed in URLs "
                        "under RFC 3986.";
                    return false;
                }
            }
        }
    }

    return true;
}

// Ensure all account fields are 160-bits
static bool
isAccountFieldOkay(STObject const& st)
{
    for (int i = 0; i < st.getCount(); ++i)
    {
        auto t = dynamic_cast<STAccount const*>(st.peekAtPIndex(i));
        if ((t != nullptr) && t->isDefault())
            return false;
    }

    return true;
}

static bool
invalidMPTAmountInTx(STObject const& tx)
{
    auto const txType = tx[~sfTransactionType];
    if (!txType)
        return false;
    if (auto const* item = TxFormats::getInstance().findByType(safeCast<TxType>(*txType)))
    {
        for (auto const& e : item->getSOTemplate())
        {
            if (tx.isFieldPresent(e.sField()) && e.supportMPT() != SoeMptNone)
            {
                if (auto const& field = tx.peekAtField(e.sField());
                    (field.getSType() == STI_AMOUNT &&
                     safeDowncast<STAmount const&>(field).holds<MPTIssue>()) ||
                    (field.getSType() == STI_ISSUE &&
                     safeDowncast<STIssue const&>(field).holds<MPTIssue>()))
                {
                    if (e.supportMPT() != SoeMptSupported)
                        return true;
                }
            }
        }
    }
    return false;
}

static bool
isBatchRawTransactionOkay(STTx const& tx, std::string& reason)
{
    XRPL_ASSERT(
        tx.getTxnType() == ttBATCH || !tx.isFieldPresent(sfRawTransactions),
        "xrpl::isBatchRawTransactionOkay : raw transactions only on batch");

    if (tx.getTxnType() != ttBATCH)
        return true;

    if (!tx.isFieldPresent(sfRawTransactions))
    {
        // LCOV_EXCL_START
        reason = "Batch transactions must contain raw transactions.";
        return false;
        // LCOV_EXCL_STOP
    }

    if (tx.isFieldPresent(sfBatchSigners) &&
        tx.getFieldArray(sfBatchSigners).size() > kMaxBatchSigners)
    {
        reason = "BatchSigners array exceeds max entries.";
        return false;
    }

    // Inner structure (type, template, no nesting, count) is validated when the
    // batch STTx is constructed; here we only run each inner's local checks.
    for (auto const& inner : tx.getBatchTransactions())
    {
        if (!passesLocalChecks(*inner, reason))
            return false;
    }
    return true;
}

bool
passesLocalChecks(STTx const& tx, std::string& reason)
{
    if (!isMemoOkay(tx, reason))
        return false;

    if (!isAccountFieldOkay(tx))
    {
        reason = "An account field is invalid.";
        return false;
    }

    if (isPseudoTx(tx))
    {
        reason = "Cannot submit pseudo transactions.";
        return false;
    }

    if (invalidMPTAmountInTx(tx))
    {
        reason = "Amount can not be MPT.";
        return false;
    }

    if (!isBatchRawTransactionOkay(tx, reason))
        return false;

    return true;
}

std::shared_ptr<STTx const>
sterilize(STTx const& stx)
{
    Serializer s;
    stx.add(s);
    SerialIter sit(s.slice());
    return std::make_shared<STTx const>(std::ref(sit));
}

bool
isPseudoTx(STObject const& tx)
{
    auto const t = tx[~sfTransactionType];

    if (!t)
        return false;

    auto const tt = safeCast<TxType>(*t);

    return tt == ttAMENDMENT || tt == ttFEE || tt == ttUNL_MODIFY;
}

}  // namespace xrpl
