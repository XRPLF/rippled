#include <test/jtx/AMM.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/batch.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/regkey.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/txflags.h>
#include <test/jtx/utility.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Batch.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/PQKeyLedger.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace xrpl::test {

namespace {

/**
 * A UOV key from a seed of data/uov-vectors.json, with the key id that
 * pqov fac2ec1 gives for it.
 */
struct UOVTestKey
{
    Blob seed;
    Blob keyForm;
    AccountID keyID;
};

UOVTestKey
makeKey(std::string_view seedHex, std::string_view keyIDHex)
{
    auto seed = strUnHex(seedHex);
    AccountID keyID;
    if (!seed || !keyID.parseHex(keyIDHex))
        Throw<std::runtime_error>("makeKey: not hex");
    auto keyForm = jtx::uovKeyForm(makeSlice(*seed));
    return {
        .seed = std::move(*seed),
        .keyForm = std::move(keyForm),
        .keyID = keyID,
    };
}

UOVTestKey
key0()
{
    return makeKey(
        "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F",
        "6CC356BC0F87F99450C66C29043BC4EC314B4CDD");
}

UOVTestKey
key1()
{
    return makeKey(
        "FFFEFDFCFBFAF9F8F7F6F5F4F3F2F1F0EFEEEDECEBEAE9E8E7E6E5E4E3E2E1E0",
        "41EF5307956C374A7F5F65ACE840BB520DB772F9");
}

UOVTestKey
key2()
{
    return makeKey(
        "5A0F3C96E1278B44D2196EA370BD08C531F49A572CE863B00D864FDA157BC922",
        "5A66A1F04CD0EAA38D098A5A5CE68AF152D2300C");
}

/**
 * A key that no other test uses, so the process's key caches have not seen
 * it: its 32 byte seed is `fill` repeated.
 */
UOVTestKey
unusedKey(std::uint8_t fill)
{
    Blob const seed(32, fill);
    auto const keyForm = jtx::uovKeyForm(makeSlice(seed));
    return {.seed = seed, .keyForm = keyForm, .keyID = pq::calcAccountID(makeSlice(keyForm))};
}

/**
 * The family seed the RPC methods take for walletKey(), whose 32 byte UOV
 * seed is SHA-512-half of the seed's bytes BE6A670A19B209E112146D0A7ED2AAD7.
 */
constexpr char const* kWalletSeed = "snMwVWs2hZzfDUF3p2tHZ3EgmyhFs";

/**
 * The key of kWalletSeed, with the key id that pqov fac2ec1 gives for it.
 */
UOVTestKey
walletKey()
{
    return makeKey(
        "77AAED2698D56D6676323629160F4EEF21CFD9EE3D0745CC78FA291461F98278",
        "B828679F57F8DD6C7B3AC9672C7BACF3985CD473");
}

// The size of an OV-Ip key form.
constexpr std::int64_t kKeyFormBytes = 46'593;

/**
 * The base fee of the open ledger, which the build sets with
 * UNIT_TEST_REFERENCE_FEE.
 */
XRPAmount
baseFee(jtx::Env const& env)
{
    return env.current()->fees().base;
}

/**
 * The fee of a PQKeySet that publishes a key: the base fee and one drop for
 * each byte of the key form.
 */
jtx::Fee
publishFee(jtx::Env const& env)
{
    return jtx::Fee{jtx::drops(baseFee(env) + XRPAmount{kKeyFormBytes})};
}

json::Value
publish(jtx::Account const& account, Blob const& keyForm)
{
    json::Value jv;
    jv[jss::TransactionType] = jss::PQKeySet;
    jv[jss::Account] = account.human();
    jv[sfPQPublicKey.jsonName] = strHex(keyForm);
    return jv;
}

/**
 * A Batch inner PQKeySet that publishes `key`, with the key's
 * PQKeySignature over the inner transaction.
 */
jtx::batch::Inner
innerPublish(jtx::Account const& account, UOVTestKey const& key, std::uint32_t sequence)
{
    auto jv = publish(account, key.keyForm);
    // The fields batch::Inner sets, so the signature covers the final form.
    jv[jss::SigningPubKey] = "";
    jv[jss::Sequence] = sequence;
    jv[jss::Fee] = "0";
    jv[jss::Flags] = tfInnerBatchTxn;
    auto const data = buildMultiSigningData(jtx::parse(jv), account.id(), HashPrefix::TxMultiSign);
    jv[sfPQKeySignature.jsonName] = strHex(jtx::uovSign(makeSlice(key.seed), data.slice()));
    return {jv, sequence};
}

json::Value
remove(jtx::Account const& account, AccountID const& keyID)
{
    json::Value jv;
    jv[jss::TransactionType] = jss::PQKeySet;
    jv[jss::Account] = account.human();
    jv[sfPQKeyID.jsonName] = strHex(keyID);
    return jv;
}

/**
 * Sign a transaction with a UOV key as a single signer, by default with the
 * key's account reference as SigningPubKey: as the transaction's signer, or
 * in a role signature field such as SponsorSignature.
 */
class UOVSig
{
private:
    UOVTestKey key_;
    SField const* subField_;
    Blob signingPubKey_;
    Blob signingSeed_;

public:
    explicit UOVSig(UOVTestKey key, SField const* subField = nullptr)
        : key_(std::move(key))
        , subField_(subField)
        , signingPubKey_(pq::makeReference(key_.keyID))
        , signingSeed_(key_.seed)
    {
    }

    /**
     * Sign with another seed under this key's reference: a signature that
     * does not verify with the key.
     */
    [[nodiscard]] UOVSig
    signedWith(Blob seed) const
    {
        UOVSig sig = *this;
        sig.signingSeed_ = std::move(seed);
        return sig;
    }

    /**
     * Put the key form in SigningPubKey in place of the reference.
     */
    [[nodiscard]] UOVSig
    withKeyForm() const
    {
        UOVSig sig = *this;
        sig.signingPubKey_ = key_.keyForm;
        return sig;
    }

    void
    operator()(jtx::Env&, jtx::JTx& jt) const
    {
        auto const callback = [subField = subField_,
                               signingPubKey = signingPubKey_,
                               seed = signingSeed_](jtx::Env& env, jtx::JTx& jtx) {
            auto& sigObject = subField != nullptr ? jtx[*subField] : jtx.jv;
            sigObject[jss::SigningPubKey] = strHex(signingPubKey);
            Serializer data;
            data.add32(signingPrefix(jtx::signatureRole(subField), false, env.current()->rules()));
            jtx::parse(jtx.jv).addWithoutSigningFields(data);
            sigObject[jss::TxnSignature] = strHex(jtx::uovSign(makeSlice(seed), data.slice()));
        };
        if (subField_ == nullptr)
        {
            jt.fillSig = false;
            jt.mainSigners.emplace_back(callback);
        }
        else
        {
            jt.postSigners.emplace_back(callback);
        }
    }
};

/**
 * One signer of a multi-signed transaction: an account key, or a UOV key by
 * its account reference (or, with keyForm, by its key form).
 */
struct MultiSigner
{
    jtx::Account account;
    std::variant<jtx::Account, UOVTestKey> key;
    bool keyForm = false;
};

/**
 * Multi-sign a transaction with signers of any key type.
 */
class MixedMsig
{
private:
    std::vector<MultiSigner> signers_;

public:
    explicit MixedMsig(std::vector<MultiSigner> signers) : signers_(std::move(signers))
    {
        std::ranges::sort(signers_, {}, [](MultiSigner const& s) { return s.account.id(); });
    }

    void
    operator()(jtx::Env&, jtx::JTx& jt) const
    {
        jt.mainSigners.emplace_back([signers = signers_](jtx::Env& env, jtx::JTx& jtx) {
            jtx.jv[jss::SigningPubKey] = "";
            auto const st = jtx::parse(jtx.jv);
            auto const prefix =
                signingPrefix(SignatureRole::Transaction, true, env.current()->rules());
            auto& js = jtx.jv[sfSigners.jsonName];
            for (std::size_t i = 0; i < signers.size(); ++i)
            {
                auto const& signer = signers[i];
                auto& jo = js[static_cast<json::UInt>(i)][sfSigner.jsonName];
                jo[jss::Account] = signer.account.human();
                auto const data = buildMultiSigningData(st, signer.account.id(), prefix);
                if (auto const* const account = std::get_if<jtx::Account>(&signer.key))
                {
                    jo[jss::SigningPubKey] = strHex(account->pk().slice());
                    auto const sig = xrpl::sign(account->pk(), account->sk(), data.slice());
                    jo[sfTxnSignature.jsonName] = strHex(Slice{sig.data(), sig.size()});
                    continue;
                }
                auto const& key = std::get<UOVTestKey>(signer.key);
                jo[jss::SigningPubKey] =
                    strHex(signer.keyForm ? key.keyForm : pq::makeReference(key.keyID));
                jo[sfTxnSignature.jsonName] =
                    strHex(jtx::uovSign(makeSlice(key.seed), data.slice()));
            }
        });
    }
};

/**
 * Add a BatchSigners entry signed by a UOV key, by its account reference.
 */
class UOVBatchSig
{
private:
    jtx::Account account_;
    UOVTestKey key_;

public:
    UOVBatchSig(jtx::Account account, UOVTestKey key)
        : account_(std::move(account)), key_(std::move(key))
    {
    }

    void
    operator()(jtx::Env&, jtx::JTx& jt) const
    {
        jt.jv[jss::SigningPubKey] = "";
        STTx const stx{jtx::parse(jt.jv)};
        Serializer msg;
        serializeBatch(
            msg,
            stx.getAccountID(sfAccount),
            stx.getSeqProxy().value(),
            stx.getFlags(),
            stx.getBatchTransactionIDs());
        finishMultiSigningData(account_.id(), msg);

        auto& signers = jt.jv[sfBatchSigners.jsonName];
        auto& jo = signers[signers.size()][sfBatchSigner.jsonName];
        jo[jss::Account] = account_.human();
        jo[jss::SigningPubKey] = strHex(pq::makeReference(key_.keyID));
        jo[sfTxnSignature.jsonName] = strHex(jtx::uovSign(makeSlice(key_.seed), msg.slice()));
    }
};

/**
 * Add PQKeySignature: the key's signature over the transaction's
 * multi-signing data for `signedFor`, by default the transaction's Account.
 */
class PQKeySig
{
private:
    UOVTestKey key_;
    std::optional<AccountID> signedFor_;

public:
    explicit PQKeySig(UOVTestKey key, std::optional<AccountID> signedFor = std::nullopt)
        : key_(std::move(key)), signedFor_(signedFor)
    {
    }

    void
    operator()(jtx::Env&, jtx::JTx& jt) const
    {
        jt.postSigners.emplace_back([key = key_, signedFor = signedFor_](jtx::Env&, jtx::JTx& jtx) {
            auto const tx = jtx::parse(jtx.jv);
            auto const data = buildMultiSigningData(
                tx, signedFor.value_or(tx[sfAccount]), HashPrefix::TxMultiSign);
            jtx.jv[sfPQKeySignature.jsonName] =
                strHex(jtx::uovSign(makeSlice(key.seed), data.slice()));
        });
    }
};

/**
 * Set a field of the transaction to raw hex, for malformed values.
 */
class Field
{
private:
    SField const& field_;
    std::string hex_;

public:
    Field(SField const& field, std::string hex) : field_(field), hex_(std::move(hex))
    {
    }

    void
    operator()(jtx::Env&, jtx::JTx& jt) const
    {
        jt.jv[field_.jsonName] = hex_;
    }
};

}  // namespace

class UOVKey_test : public beast::unit_test::Suite
{
    /**
     * Fund the account whose AccountID is the key id, so that the key is
     * the account's master key and its only key.
     */
    static jtx::Account
    fundKeyAccount(jtx::Env& env, UOVTestKey const& key)
    {
        jtx::Account const account{"uov", key.keyID};
        env(jtx::pay(env.master, account, jtx::XRP(10'000)));
        env.close();
        return account;
    }

    /**
     * Fund the account of a key and publish the key, signed by the key.
     */
    static jtx::Account
    fundAndPublish(jtx::Env& env, UOVTestKey const& key)
    {
        auto const account = fundKeyAccount(env, key);
        env(publish(account, key.keyForm), UOVSig(key), publishFee(env));
        env.close();
        return account;
    }

    /**
     * The preflight result of a transaction.
     */
    static TER
    preflightResult(jtx::Env& env, jtx::JTx const& jt)
    {
        return preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal).ter;
    }

    /**
     * Apply a transaction to the open ledger directly, without the screen
     * that submit runs before it.
     */
    static TER
    applyDirect(jtx::Env& env, jtx::JTx const& jt)
    {
        TER ter = tefINTERNAL;
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
            auto const result = xrpl::apply(env.app(), view, *jt.stx, TapNone, j);
            ter = result.ter;
            return result.applied;
        });
        return ter;
    }

    void
    testPublishSelfSigned()
    {
        testcase("Publish signed by the key itself");
        using namespace jtx;

        Env env{*this};

        // The key is the account's master key.
        auto const key = key0();
        auto const account = fundKeyAccount(env, key);
        auto const before = env.balance(account).value();

        env(publish(account, key.keyForm), UOVSig(key), publishFee(env));
        env.close();

        auto const sle = env.le(keylet::pqPublicKey(key.keyID));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(sfOwner) == account.id());
        BEAST_EXPECT(sle->at(sfPQPublicKeyType) == 0x01);
        BEAST_EXPECT(sle->at(sfPQPublicKeyData) == pq::rawKey(makeSlice(key.keyForm)));
        BEAST_EXPECTS(env.ownerCount(account) == 1, std::to_string(env.ownerCount(account)));
        auto const paid = before - env.balance(account).value();
        BEAST_EXPECTS(paid == drops(baseFee(env) + XRPAmount{46'593}).value(), paid.getText());

        // The key is the regular key of an account whose master key is
        // secp256k1.
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        auto const regular = key1();
        env(regkey(alice, Account{"regular", regular.keyID}));
        env.close();

        env(publish(alice, regular.keyForm), UOVSig(regular), publishFee(env));
        env.close();
        auto const sleRegular = env.le(keylet::pqPublicKey(regular.keyID));
        if (!BEAST_EXPECT(sleRegular))
            return;
        BEAST_EXPECT(sleRegular->at(sfOwner) == alice.id());
    }

    void
    testPublishWithKeySignature()
    {
        testcase("Publish with PQKeySignature");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = key1();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();

        auto const sle = env.le(keylet::pqPublicKey(key.keyID));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(sfOwner) == alice.id());
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
    }

    void
    testCopiedKey()
    {
        testcase("A key copied without its secret is refused");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const key = key1();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();
        env(remove(alice, key.keyID));
        env.close();

        // Bob holds the key form that alice published, not its secret.
        env(publish(bob, key.keyForm), publishFee(env), Ter(temMALFORMED));
        env(publish(bob, key.keyForm), PQKeySig(key2()), publishFee(env), Ter(tefBAD_SIGNATURE));
        env(publish(bob, key.keyForm),
            PQKeySig(key, alice.id()),
            publishFee(env),
            Ter(tefBAD_SIGNATURE));
        env.close();

        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(bob) == 0, std::to_string(env.ownerCount(bob)));
    }

    void
    testMalformed()
    {
        testcase("Malformed PQKeySet");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = key1();
        // A signature of the right length, so that only the field under test
        // is wrong.
        std::string const anySignature(2 * 135, 'A');

        // Neither field, and both.
        json::Value neither;
        neither[jss::TransactionType] = jss::PQKeySet;
        neither[jss::Account] = alice.human();
        env(neither, Ter(temMALFORMED));
        env(publish(alice, key.keyForm),
            Field(sfPQKeyID, strHex(key.keyID)),
            PQKeySig(key),
            publishFee(env),
            Ter(temMALFORMED));

        // A key form one byte short, and one with an unknown type byte.
        Blob shortKey = key.keyForm;
        shortKey.pop_back();
        env(publish(alice, shortKey),
            Field(sfPQKeySignature, anySignature),
            publishFee(env),
            Ter(temMALFORMED));
        Blob unknownType = key.keyForm;
        unknownType[1] = 0x02;
        env(publish(alice, unknownType),
            Field(sfPQKeySignature, anySignature),
            publishFee(env),
            Ter(temMALFORMED));

        // A PQKeySignature one byte short, and one on a deletion.
        env(publish(alice, key.keyForm),
            Field(sfPQKeySignature, std::string(2 * 134, 'A')),
            publishFee(env),
            Ter(temMALFORMED));
        env(remove(alice, key.keyID), Field(sfPQKeySignature, anySignature), Ter(temMALFORMED));
        env.close();

        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
    }

    void
    testLedgerResults()
    {
        testcase("Duplicate, missing and foreign entries");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const key = key1();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();

        // The holder publishes the same key again, from either account.
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env), Ter(tecDUPLICATE));
        env(publish(bob, key.keyForm), PQKeySig(key), publishFee(env), Ter(tecDUPLICATE));

        // A key id with no entry, and alice's entry deleted by bob.
        env(remove(alice, key2().keyID), Ter(tecNO_ENTRY));
        env(remove(bob, key.keyID), Ter(tecNO_PERMISSION));
        env.close();

        BEAST_EXPECT(env.le(keylet::pqPublicKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
        BEAST_EXPECTS(env.ownerCount(bob) == 0, std::to_string(env.ownerCount(bob)));
    }

    void
    testLedgerEntry()
    {
        testcase("ledger_entry pq_public_key");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = key1();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();

        auto const request = [&env](std::string const& value) {
            json::Value params;
            params[jss::pq_public_key] = value;
            params[jss::ledger_index] = jss::validated;
            return env.rpc("json", "ledger_entry", json::to_string(params))[jss::result];
        };

        // The key id as an address and as hex, and the account reference.
        for (auto const& value : {
                 toBase58(key.keyID),
                 std::string("41EF5307956C374A7F5F65ACE840BB520DB772F9"),
                 std::string("F141EF5307956C374A7F5F65ACE840BB520DB772F9"),
             })
        {
            auto const result = request(value);
            BEAST_EXPECTS(
                result[jss::node][sfOwner.jsonName] == alice.human(), result.toStyledString());
        }

        // A 33-byte validator reference names no account key.
        auto const result = request(strHex(pq::makeValidatorReference(makeSlice(key.keyForm))));
        BEAST_EXPECTS(result[jss::error] == "malformedRequest", result.toStyledString());
    }

    void
    testDeleteByOwner()
    {
        testcase("Delete by owner");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = key1();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));

        auto const before = env.balance(alice).value();
        env(remove(alice, key.keyID));
        env.close();

        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
        // A deletion pays the base fee only.
        auto const paid = before - env.balance(alice).value();
        BEAST_EXPECTS(paid == drops(baseFee(env)).value(), paid.getText());
    }

    void
    testAccountDelete()
    {
        testcase("AccountDelete removes the account's entries");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const key = key1();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();

        incLgrSeqForAccDel(env, alice);
        env(acctdelete(alice, bob), Fee{drops(env.current()->fees().increment)});
        env.close();

        BEAST_EXPECT(!env.le(keylet::account(alice.id())));
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));
    }

    void
    testByteFee()
    {
        testcase("Byte fee");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = key1();
        env(publish(alice, key.keyForm),
            PQKeySig(key),
            Fee{drops(baseFee(env) + XRPAmount{46'593 - 1})},
            Ter(telINSUF_FEE_P));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));

        auto const before = env.balance(alice).value();
        env(publish(alice, key.keyForm),
            PQKeySig(key),
            Fee{drops(baseFee(env) + XRPAmount{46'593})});
        env.close();
        BEAST_EXPECT(env.le(keylet::pqPublicKey(key.keyID)));
        auto const paid = before - env.balance(alice).value();
        BEAST_EXPECTS(paid == drops(baseFee(env) + XRPAmount{46'593}).value(), paid.getText());
    }

    void
    testReserve()
    {
        testcase("Owner reserve");
        using namespace jtx;

        Env env{*this};
        Account const carol{"carol"};
        auto const fees = env.current()->fees();
        // After the fee, carol holds the account reserve and nothing for an
        // owned entry.
        env.fund(drops(fees.accountReserve(0, 1) + fees.base + XRPAmount{46'593}), noripple(carol));
        env.close();

        auto const key = key1();
        env(publish(carol, key.keyForm),
            PQKeySig(key),
            publishFee(env),
            Ter(tecINSUFFICIENT_RESERVE));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(carol) == 0, std::to_string(env.ownerCount(carol)));

        env(pay(env.master, carol, drops(fees.increment + fees.base + XRPAmount{46'593})));
        env.close();
        env(publish(carol, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();
        BEAST_EXPECT(env.le(keylet::pqPublicKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(carol) == 1, std::to_string(env.ownerCount(carol)));
    }

    void
    testDisabled()
    {
        using namespace jtx;

        {
            testcase("Disabled without QuantumUOV");

            Env env{*this, testableAmendments() - featureQuantumUOV};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();

            auto const key = key1();
            env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env), Ter(temDISABLED));
            env(remove(alice, key.keyID), Ter(temDISABLED));
            env.close();

            BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));
            BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
        }
    }

    void
    testSingleSign()
    {
        testcase("Single-sign by reference");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const account = fundAndPublish(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        env(pay(account, bob, XRP(100)), UOVSig(key));
        env.close();
        env.require(Balance(bob, XRP(10'100)));

        // The reference names the master key: a flag that only the master key
        // may set.
        env(fset(account, asfNoFreeze), UOVSig(key));
        env.close();
        env.require(Flags(account, asfNoFreeze));
    }

    void
    testCacheTakesLedgerKeys()
    {
        testcase("The account key cache takes only keys of ledger entries that verified");
        using namespace jtx;

        Env env{*this};

        // A key that signs the PQKeySet that publishes it is not read from a
        // ledger entry.
        auto const key = unusedKey(0xB1);
        auto const account = fundAndPublish(env, key);
        BEAST_EXPECT(env.le(keylet::pqPublicKey(key.keyID)));
        BEAST_EXPECT(!pq::isExpansionCached(makeSlice(key.keyForm)));

        // A PQKeySignature that does not verify.
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();
        auto const junk = unusedKey(0xB2);
        env(publish(alice, junk.keyForm),
            PQKeySig(unusedKey(0xB3)),
            publishFee(env),
            Ter(tefBAD_SIGNATURE));
        env.close();
        BEAST_EXPECT(!pq::isExpansionCached(makeSlice(junk.keyForm)));

        // A signature by reference to the published key.
        env(noop(account), UOVSig(key));
        env.close();
        BEAST_EXPECT(pq::isExpansionCached(makeSlice(key.keyForm)));
    }

    void
    testMultiSignMixed()
    {
        testcase("Multi-sign with secp256k1, Ed25519 and UOV signers");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const secp{"secp", KeyType::Secp256k1};
        Account const ed{"ed", KeyType::Ed25519};
        auto const key = key1();
        Account const uov{"uovSigner", key.keyID};
        env.fund(XRP(10'000), alice);
        env.close();

        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env(signers(alice, 3, {{secp, 1}, {ed, 1}, {uov, 1}}));
        env.close();

        auto const seq = env.seq(alice);
        env(noop(alice),
            MixedMsig({
                {.account = secp, .key = secp},
                {.account = ed, .key = ed},
                {.account = uov, .key = key},
            }),
            Fee(drops(baseFee(env) * (1 + 3))));
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
    }

    void
    testBatchSigner()
    {
        testcase("Batch inner signer by reference");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const account = fundAndPublish(env, key);
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const seq = env.seq(alice);
        env(batch::outer(alice, seq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(account, bob, XRP(2)), env.seq(account)),
            UOVBatchSig(account, key));
        env.close();
        env.require(Balance(bob, XRP(10'003)));
    }

    void
    testSponsor()
    {
        testcase("Sponsor signature by reference");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const sponsor = fundAndPublish(env, key);
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const aliceBefore = env.balance(alice).value();
        auto const sponsorBefore = env.balance(sponsor).value();
        env(noop(alice),
            sponsor::As(sponsor, spfSponsorFee),
            UOVSig(key, &sfSponsorSignature),
            Fee(drops(baseFee(env))));
        env.close();

        // The sponsor paid the fee.
        BEAST_EXPECTS(
            env.balance(alice).value() == aliceBefore, env.balance(alice).value().getText());
        auto const paid = sponsorBefore - env.balance(sponsor).value();
        BEAST_EXPECTS(paid == drops(baseFee(env)).value(), paid.getText());
    }

    void
    testCounterparty()
    {
        testcase("Counterparty signature by reference");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const counterparty = fundKeyAccount(env, key);
        Account const lender{"lender"};
        env.fund(XRP(10'000), lender);
        env.close();

        // No loan broker: once the signatures pass, LoanSet stops at its
        // missing broker.
        auto const loanSet = [&] {
            auto jv = loan::set(lender, UInt256{1}, Number{100});
            jv[sfCounterparty.jsonName] = counterparty.human();
            return jv;
        };
        env(loanSet(),
            UOVSig(key, &sfCounterpartySignature),
            Fee(drops(baseFee(env) * 2)),
            Ter(terNO_PQ_KEY));
        env.close();

        env(publish(counterparty, key.keyForm), UOVSig(key), publishFee(env));
        env.close();
        env(loanSet(),
            UOVSig(key, &sfCounterpartySignature),
            Fee(drops(baseFee(env) * 2)),
            Ter(tecNO_ENTRY));
        env.close();
    }

    void
    testAccountDeleteByReference()
    {
        testcase("A UOV-only account deletes itself by reference");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const account = fundAndPublish(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        incLgrSeqForAccDel(env, account);
        env(acctdelete(account, bob), UOVSig(key), Fee{drops(env.current()->fees().increment)});
        env.close();

        BEAST_EXPECT(!env.le(keylet::account(account.id())));
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));
    }

    void
    testNoKeyThenPublish()
    {
        testcase("terNO_PQ_KEY, then the same blob applies after publication");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = key2();
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();

        // The local submission is held.
        auto const seq = env.seq(bob);
        auto const jt = env.jt(noop(bob), UOVSig(key));
        Serializer blob;
        jt.stx->add(blob);
        auto const submitted = env.rpc("submit", strHex(blob.slice()))[jss::result];
        BEAST_EXPECTS(submitted[jss::engine_result] == "terNO_PQ_KEY", submitted.toStyledString());
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq, std::to_string(env.seq(bob)));

        // After publication, the held blob applies with its own signature.
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq + 1, std::to_string(env.seq(bob)));
        auto const [tx, meta] = env.closed()->txRead(jt.stx->getTransactionID());
        if (!BEAST_EXPECT(tx && meta))
            return;
        BEAST_EXPECTS(
            meta->getFieldU8(sfTransactionResult) == TERtoInt(tesSUCCESS),
            std::to_string(meta->getFieldU8(sfTransactionResult)));
    }

    void
    testBadSignature()
    {
        testcase("A signature that does not verify");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = key2();
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();

        // Applied without the screen of submit: preflight2 cannot verify the
        // reference, and preclaim does.
        auto const seq = env.seq(bob);
        BEAST_EXPECT(
            applyDirect(env, env.jt(noop(bob), UOVSig(key).signedWith(key0().seed))) ==
            tefBAD_SIGNATURE);

        // Submitted: the screen refuses it.
        env(noop(bob), UOVSig(key).signedWith(key0().seed), Ter(telENV_RPC_FAILED));
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq, std::to_string(env.seq(bob)));
    }

    void
    testScreening()
    {
        testcase("Screening keeps a good or bad verdict, never a miss");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = key2();
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();

        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const rules = env.current()->rules();
        auto const good = env.jt(noop(bob), UOVSig(key));
        auto const bad = env.jt(noop(bob), UOVSig(key).signedWith(key0().seed));

        // The key is not published: a miss is neither bad nor kept.
        BEAST_EXPECT(
            checkValidity(router, *bad.stx, rules, networkID, env.current()).first ==
            Validity::Valid);
        BEAST_EXPECT(
            checkValidity(router, *good.stx, rules, networkID, env.current()).first ==
            Validity::Valid);

        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();

        auto const [badValidity, badReason] =
            checkValidity(router, *bad.stx, rules, networkID, env.current());
        BEAST_EXPECTS(badValidity == Validity::SigBad, badReason);
        BEAST_EXPECT(
            checkValidity(router, *good.stx, rules, networkID, env.current()).first ==
            Validity::Valid);

        // Without a ledger the bad verdict is kept.
        auto const [keptValidity, keptReason] = checkValidity(router, *bad.stx, rules, networkID);
        BEAST_EXPECTS(
            keptValidity == Validity::SigBad && keptReason == "Transaction has bad signature.",
            keptReason);
    }

    void
    testVerdictPerAmendment()
    {
        testcase("A signature verdict holds only for its QuantumUOV value");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const account = fundAndPublish(env, key);
        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const on = env.current()->rules();
        // Rules keeps a reference to its presets, so they outlive it.
        std::unordered_set<UInt256, beast::Uhash<>> const none;
        Rules const off{none};

        // A bad verdict reached without QuantumUOV is not read with it.
        auto const first = env.jt(noop(account), UOVSig(key));
        BEAST_EXPECT(checkValidity(router, *first.stx, off, networkID).first == Validity::SigBad);
        auto const [firstOn, firstReason] =
            checkValidity(router, *first.stx, on, networkID, env.current());
        BEAST_EXPECTS(firstOn == Validity::Valid, firstReason);

        // A good verdict reached with QuantumUOV is not read without it.
        auto const second = env.jt(noop(account), UOVSig(key), Seq(env.seq(account) + 1));
        BEAST_EXPECT(
            checkValidity(router, *second.stx, on, networkID, env.current()).first ==
            Validity::Valid);
        BEAST_EXPECT(checkValidity(router, *second.stx, off, networkID).first == Validity::SigBad);

        // A bad verdict on a reference is final only with QuantumUOV.
        BEAST_EXPECT(!sigBadIsFinal(*first.stx, off));
        BEAST_EXPECT(sigBadIsFinal(*first.stx, on));

        // A bad verdict on a role signature is final only with fixCleanup3_4_0, which `off`
        // does not hold.
        Account const alice{"alice"};
        Account const other{"other"};
        env.fund(XRP(10'000), alice, other);
        env.close();
        auto const sponsored =
            env.jt(noop(alice), sponsor::As(other, spfSponsorFee), Sig(sfSponsorSignature, other));
        BEAST_EXPECT(!sigBadIsFinal(*sponsored.stx, off));
        BEAST_EXPECT(sigBadIsFinal(*sponsored.stx, on));
        auto loanSet = loan::set(alice, UInt256{1}, Number{100});
        loanSet[sfCounterparty.jsonName] = other.human();
        auto const countersigned =
            env.jt(loanSet, Sig(sfCounterpartySignature, other), Fee(drops(baseFee(env) * 2)));
        BEAST_EXPECT(!sigBadIsFinal(*countersigned.stx, off));

        // A bad verdict on a classical signature is final under any rules.
        BEAST_EXPECT(sigBadIsFinal(*env.jt(noop(alice)).stx, off));
    }

    void
    testRefusedBeforeActivationIsNotBad()
    {
        testcase("A transaction refused before QuantumUOV is not BAD after it");
        using namespace jtx;

        // alice names the account of a UOV key as her regular key before QuantumUOV, and
        // signs two payments with that key: one submitted to this server, one relayed by a
        // peer. Both are refused, and neither is marked BAD, so both apply once QuantumUOV
        // is enabled and the key is published.
        Env env{*this, testableAmendments() - featureQuantumUOV};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = key1();
        Account const uov{"uovSigner", key.keyID};
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(alice, uov));
        env.close();

        auto const seq = env.seq(alice);
        auto const fee = Fee(drops(baseFee(env)));
        auto const submitted = env.jt(pay(alice, bob, XRP(1)), UOVSig(key), Seq(seq + 1), fee);
        auto const relayed = env.jt(pay(alice, bob, XRP(2)), UOVSig(key), Seq(seq + 2), fee);
        auto const blobOf = [](JTx const& jt) {
            Serializer s;
            jt.stx->add(s);
            return s;
        };
        auto const submit = [&](JTx const& jt) {
            return env.rpc("submit", strHex(blobOf(jt).slice()))[jss::result];
        };

        auto const before = submit(submitted);
        BEAST_EXPECTS(before[jss::engine_result] != "tesSUCCESS", to_string(before));

        auto const peer = makeCapturePeer(env);
        auto const message = std::make_shared<protocol::TMTransaction>();
        auto const relayedBlob = blobOf(relayed);
        message->set_rawtransaction(relayedBlob.data(), relayedBlob.size());
        message->set_status(protocol::tsNEW);
        peer->onMessage(message);
        env.app().getJobQueue().rendezvous();

        // The peer can hold a newer validated ledger: it is charged as for useless data.
        if (BEAST_EXPECTS(peer->charges().size() == 1, std::to_string(peer->charges().size())))
        {
            BEAST_EXPECTS(
                peer->charges().back() == resource::kFeeUselessData,
                peer->charges().back().label());
        }

        auto& router = env.app().getHashRouter();
        for (auto const& [name, jt] : {std::pair{"submitted", &submitted}, {"relayed", &relayed}})
        {
            BEAST_EXPECTS(
                !any(router.getFlags(jt->stx->getTransactionID()) & HashRouterFlags::BAD), name);
        }

        env.enableFeature(featureQuantumUOV);
        env.close();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env), Sig(alice));
        env.close();

        for (auto const& [name, jt] : {std::pair{"submitted", &submitted}, {"relayed", &relayed}})
        {
            auto const after = submit(*jt);
            BEAST_EXPECTS(
                after[jss::engine_result] == "tesSUCCESS",
                std::string(name) + " " + after[jss::engine_result].asString());
        }
        env.close();
        env.require(Balance(bob, XRP(10'003)));
    }

    void
    testClusterPeerUovSignature()
    {
        testcase("A cluster peer cannot stand in for a UOV signature");
        using namespace jtx;

        // A server that is not a validator, with the peer's node key in [cluster_nodes].
        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        Env env{*this, envconfig([&nodeKey](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kClusterNodes)
                        .append(toBase58(TokenType::NodePublic, nodeKey));
                    return cfg;
                })};
        auto const key = key0();
        auto const account = fundAndPublish(env, key);
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env, nodeKey);
        BEAST_EXPECT(peer->cluster());
        auto const relay = [&](STObject const& tx) {
            Serializer s;
            tx.add(s);
            auto const message = std::make_shared<protocol::TMTransaction>();
            message->set_rawtransaction(s.data(), s.size());
            message->set_status(protocol::tsNEW);
            peer->onMessage(message);
            env.app().getJobQueue().rendezvous();
        };

        // A transaction signed by a UOV reference, with a forged signature: refused.
        auto const seq = env.seq(account);
        auto const signedByUov = env.jt(noop(account), UOVSig(key));
        STObject forged = *signedByUov.stx;
        auto sig = forged.getFieldVL(sfTxnSignature);
        sig[0] ^= 0xFF;
        forged.setFieldVL(sfTxnSignature, sig);
        relay(forged);
        env.close();
        BEAST_EXPECT(env.seq(account) == seq);
        BEAST_EXPECT(std::ranges::any_of(peer->charges(), [](auto const& c) {
            return c == resource::kFeeInvalidSignature;
        }));

        // A secp256k1 transaction from a cluster peer applies, as before.
        auto const aliceSeq = env.seq(alice);
        auto const charged = peer->charges().size();
        relay(*env.jt(noop(alice)).stx);
        env.close();
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);
        BEAST_EXPECT(peer->charges().size() == charged);
    }

    void
    testSecp256k1ToUov()
    {
        using namespace jtx;

        // A secp256k1 account publishes a UOV key, names it as its regular key
        // or its only signer, and then disables its secp256k1 master key. From
        // then on only the UOV key signs for it.
        for (bool const signerList : {false, true})
        {
            testcase << "secp256k1 to UOV by " << (signerList ? "SignerList" : "SetRegularKey");

            Env env{*this};
            Account const alice{"alice", KeyType::Secp256k1};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            auto const key = key1();
            Account const uov{"uovSigner", key.keyID};
            env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
            if (signerList)
            {
                env(signers(alice, 1, {{uov, 1}}));
            }
            else
            {
                env(regkey(alice, uov));
            }
            env.close();

            // A transaction signed by the UOV key, as the regular key or as the signer.
            auto const byUov = [&](json::Value const& jv, TER ter) {
                if (signerList)
                {
                    env(jv,
                        MixedMsig({{.account = uov, .key = key}}),
                        Fee(drops(baseFee(env) * 2)),
                        Ter(ter));
                }
                else
                {
                    env(jv, UOVSig(key), Ter(ter));
                }
                env.close();
            };

            env(fset(alice, asfDisableMaster), Sig(alice));
            env.close();
            BEAST_EXPECT(env.le(alice)->isFlag(lsfDisableMaster));

            env(pay(alice, bob, XRP(1)), Sig(alice), Ter(tefMASTER_DISABLED));
            env.close();
            byUov(pay(alice, bob, XRP(1)), tesSUCCESS);
            env.require(Balance(bob, XRP(10'001)));
        }
    }

    void
    testPreclaimVerifiesReferences()
    {
        testcase("Preclaim verifies only the reference signatures");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const secp{"secp", KeyType::Secp256k1};
        auto const key = unusedKey(0xD1);
        Account const uov{"uovSigner", key.keyID};
        env.fund(XRP(10'000), alice);
        env.close();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env(signers(alice, 2, {{secp, 1}, {uov, 1}}));
        env.close();

        // A multi-signed noop whose signature by `badSigner` is changed.
        auto const withBadSignature = [&](Account const& badSigner) {
            auto jt = env.jt(
                noop(alice),
                MixedMsig({{.account = secp, .key = secp}, {.account = uov, .key = key}}),
                Fee(drops(baseFee(env) * (1 + 2))));
            for (auto& signer : jt.jv[sfSigners.jsonName])
            {
                auto& jo = signer[sfSigner.jsonName];
                if (jo[jss::Account].asString() != badSigner.human())
                    continue;
                auto sig = *strUnHex(jo[sfTxnSignature.jsonName].asString());
                sig[sig.size() / 2] ^= 0x01;
                jo[sfTxnSignature.jsonName] = strHex(sig);
            }
            jt.stx = std::make_shared<STTx const>(parse(jt.jv));
            return jt;
        };

        // Without a verdict, preflight refuses a bad secp256k1 signature.
        BEAST_EXPECT(applyDirect(env, withBadSignature(secp)) == temINVALID);

        // With a good verdict, which preflight checked or a trusted peer gave,
        // preclaim does not verify the secp256k1 signature again; it verifies
        // the reference's.
        auto& router = env.app().getHashRouter();
        auto const badSecp = withBadSignature(secp);
        forceValidity(router, badSecp.stx->getTransactionID(), Validity::Valid);
        BEAST_EXPECT(applyDirect(env, badSecp) == tesSUCCESS);
        auto const badReference = withBadSignature(uov);
        forceValidity(router, badReference.stx->getTransactionID(), Validity::Valid);
        BEAST_EXPECT(applyDirect(env, badReference) == tefBAD_SIGNATURE);
    }

    void
    testKeyFormRefused()
    {
        testcase("The UOV key form is not a SigningPubKey");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const account = fundAndPublish(env, key);
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();
        Account const uov{"uovSigner", key.keyID};
        env(signers(alice, 1, {{uov, 1}}));
        env.close();

        // The results of a key of unknown type at each place.
        BEAST_EXPECT(
            preflightResult(env, env.jt(noop(account), UOVSig(key).withKeyForm())) ==
            temBAD_SIGNATURE);
        BEAST_EXPECT(
            preflightResult(
                env,
                env.jt(
                    noop(alice),
                    MixedMsig({{.account = uov, .key = key, .keyForm = true}}),
                    Fee(drops(baseFee(env) * 2)))) == temINVALID);
    }

    void
    testPlacesDisabled()
    {
        using namespace jtx;

        // Without QuantumUOV a reference is a key of unknown type at every
        // place.
        {
            testcase("References refused without QuantumUOV");

            Env env{*this, testableAmendments() - featureQuantumUOV};
            auto const key = key0();
            auto const account = fundKeyAccount(env, key);
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            BEAST_EXPECT(
                preflightResult(env, env.jt(noop(account), UOVSig(key))) == temBAD_SIGNATURE);
            BEAST_EXPECT(
                preflightResult(
                    env,
                    env.jt(
                        noop(alice),
                        MixedMsig({{.account = account, .key = key}}),
                        Fee(drops(baseFee(env) * 2)))) == temINVALID);
            BEAST_EXPECT(
                preflightResult(
                    env,
                    env.jt(
                        noop(alice),
                        sponsor::As(account, spfSponsorFee),
                        UOVSig(key, &sfSponsorSignature))) == temINVALID);

            auto loanSet = loan::set(alice, UInt256{1}, Number{100});
            loanSet[sfCounterparty.jsonName] = account.human();
            BEAST_EXPECT(
                preflightResult(
                    env,
                    env.jt(
                        loanSet,
                        UOVSig(key, &sfCounterpartySignature),
                        Fee(drops(baseFee(env) * 2)))) == temBAD_SIGNATURE);

            auto const seq = env.seq(alice);
            BEAST_EXPECT(
                preflightResult(
                    env,
                    env.jt(
                        batch::outer(alice, seq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
                        batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
                        batch::Inner(pay(account, bob, XRP(2)), env.seq(account)),
                        UOVBatchSig(account, key))) == temINVALID);
        }
    }

    void
    testMessageKeyRefused()
    {
        testcase("AccountSet.MessageKey refuses UOV forms");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = key0();
        for (auto const& form : {
                 pq::makeReference(key.keyID),
                 pq::makeValidatorReference(makeSlice(key.keyForm)),
                 key.keyForm,
             })
        {
            auto jv = noop(alice);
            jv[sfMessageKey.jsonName] = strHex(form);
            env(jv, Ter(telBAD_PUBLIC_KEY));
        }
        env.close();
        BEAST_EXPECT(!env.le(alice)->isFieldPresent(sfMessageKey));
    }

    void
    testRelayScreen()
    {
        testcase("Relay screen of a publishing PQKeySet");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const submit = [&env](JTx const& jt) {
            Serializer s;
            jt.stx->add(s);
            return env.rpc("submit", strHex(s.slice()))[jss::result];
        };
        auto const broadcast = [](json::Value const& result) {
            return result[jss::broadcast].asBool();
        };

        // One publishing PQKeySet per account per ledger is relayed.
        auto const first =
            submit(env.jt(publish(alice, key0().keyForm), PQKeySig(key0()), publishFee(env)));
        BEAST_EXPECTS(first[jss::engine_result] == "tesSUCCESS", first.toStyledString());
        BEAST_EXPECTS(broadcast(first), first.toStyledString());
        auto const second =
            submit(env.jt(publish(alice, key1().keyForm), PQKeySig(key1()), publishFee(env)));
        BEAST_EXPECTS(second[jss::engine_result] == "tesSUCCESS", second.toStyledString());
        BEAST_EXPECTS(!broadcast(second), second.toStyledString());
        env.close();
        auto const third =
            submit(env.jt(publish(alice, key2().keyForm), PQKeySig(key2()), publishFee(env)));
        BEAST_EXPECTS(broadcast(third), third.toStyledString());

        // A publishing PQKeySet inside a Batch counts against the same limit.
        auto const batchFee = batch::calcBatchFee(env, 0, 2) + drops(kKeyFormBytes);
        auto const inBatch = [&](Account const& account, UOVTestKey const& key) {
            auto const seq = env.seq(account);
            return submit(env.jt(
                batch::outer(account, seq, batchFee, tfAllOrNothing),
                innerPublish(account, key, seq + 1),
                batch::Inner(noop(account), seq + 2)));
        };
        auto const batched = inBatch(alice, unusedKey(0xC1));
        BEAST_EXPECTS(batched[jss::engine_result] == "tesSUCCESS", batched.toStyledString());
        BEAST_EXPECTS(!broadcast(batched), batched.toStyledString());
        Account const carol{"carol"};
        env.fund(XRP(10'000), carol);
        env.close();
        auto const carolBatch = inBatch(carol, unusedKey(0xC2));
        BEAST_EXPECTS(carolBatch[jss::engine_result] == "tesSUCCESS", carolBatch.toStyledString());
        BEAST_EXPECTS(broadcast(carolBatch), carolBatch.toStyledString());
        Account const dave{"dave"};
        env.fund(XRP(10'000), dave);
        env.close();
        auto const daveSeq = env.seq(dave);
        auto const twoInOne = submit(env.jt(
            batch::outer(dave, daveSeq, batchFee + drops(kKeyFormBytes), tfAllOrNothing),
            innerPublish(dave, unusedKey(0xC3), daveSeq + 1),
            innerPublish(dave, unusedKey(0xC4), daveSeq + 2)));
        BEAST_EXPECTS(twoInOne[jss::engine_result] == "tesSUCCESS", twoInOne.toStyledString());
        BEAST_EXPECTS(!broadcast(twoInOne), twoInOne.toStyledString());
        env.close();

        // Out of full mode a server relays its own failed submissions, but not
        // a publishing PQKeySet whose possession signature fails, nor a Batch
        // that carries a publishing PQKeySet and does not apply.
        Account const bob{"bob"};
        Account const erin{"erin"};
        env.fund(XRP(10'000), bob, erin);
        env.close();
        env.app().getOPs().setMode(OperatingMode::TRACKING);
        auto const badKey =
            submit(env.jt(publish(bob, key0().keyForm), PQKeySig(key1()), publishFee(env)));
        BEAST_EXPECTS(badKey[jss::engine_result] == "tefBAD_SIGNATURE", badKey.toStyledString());
        BEAST_EXPECTS(!broadcast(badKey), badKey.toStyledString());
        auto const erinSeq = env.seq(erin) + 5;
        auto const heldBatch = submit(env.jt(
            batch::outer(erin, erinSeq, batchFee, tfAllOrNothing),
            innerPublish(erin, unusedKey(0xC5), erinSeq + 1),
            batch::Inner(noop(erin), erinSeq + 2)));
        BEAST_EXPECTS(heldBatch[jss::engine_result] == "terPRE_SEQ", heldBatch.toStyledString());
        BEAST_EXPECTS(!broadcast(heldBatch), heldBatch.toStyledString());
        auto const preSeq = submit(env.jt(noop(bob), Seq(env.seq(bob) + 5)));
        BEAST_EXPECTS(preSeq[jss::engine_result] == "terPRE_SEQ", preSeq.toStyledString());
        BEAST_EXPECTS(broadcast(preSeq), preSeq.toStyledString());
        env.app().getOPs().setMode(OperatingMode::FULL);
    }

    void
    testRPCEndToEnd()
    {
        testcase("wallet_propose, then publish, sign and submit by RPC");
        using namespace jtx;

        Env env{*this};
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        json::Value propose;
        propose[jss::key_type] = "uov";
        auto const wallet = env.rpc("json", "wallet_propose", to_string(propose))[jss::result];
        auto const id = parseBase58<AccountID>(wallet[jss::account_id].asString());
        if (!BEAST_EXPECTS(id, to_string(wallet)))
            return;
        Account const account{"uov", *id};
        env(pay(env.master, account, XRP(10'000)));
        env.close();

        // submit signs the PQKeySet with the key's reference and publishes
        // the key form that wallet_propose gave.
        json::Value publishRequest;
        publishRequest[jss::seed] = wallet[jss::master_seed];
        publishRequest[jss::key_type] = "uov";
        publishRequest[jss::tx_json][jss::TransactionType] = jss::PQKeySet;
        publishRequest[jss::tx_json][jss::Account] = account.human();
        publishRequest[jss::tx_json][sfPQPublicKey.jsonName] = wallet[jss::key_form];
        auto const published = env.rpc("json", "submit", to_string(publishRequest))[jss::result];
        BEAST_EXPECTS(published[jss::engine_result] == "tesSUCCESS", to_string(published));
        BEAST_EXPECT(
            published[jss::tx_json][jss::SigningPubKey] == wallet[jss::public_key].asString());
        env.close();
        BEAST_EXPECT(env.le(keylet::pqPublicKey(*id)));

        // sign writes the reference; the signed blob is then submitted.
        json::Value signRequest;
        signRequest[jss::seed] = wallet[jss::master_seed];
        signRequest[jss::key_type] = "uov";
        signRequest[jss::tx_json] = pay(account, bob, XRP(100));
        auto const signedTx = env.rpc("json", "sign", to_string(signRequest))[jss::result];
        BEAST_EXPECTS(
            signedTx[jss::tx_json][jss::SigningPubKey] == wallet[jss::public_key_hex].asString(),
            to_string(signedTx));
        auto const submitted = env.rpc("submit", signedTx[jss::tx_blob].asString())[jss::result];
        BEAST_EXPECTS(submitted[jss::engine_result] == "tesSUCCESS", to_string(submitted));
        env.close();
        env.require(Balance(bob, XRP(10'100)));
    }

    void
    testRPCSignWritesReference()
    {
        testcase("sign writes the account reference of the seed's key");
        using namespace jtx;

        Env env{*this};
        auto const key = walletKey();
        auto const account = fundKeyAccount(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        // The key is not published: sign reads no key entry.
        json::Value request;
        request[jss::seed] = kWalletSeed;
        request[jss::key_type] = "uov";
        request[jss::tx_json] = pay(account, bob, XRP(100));
        auto const result = env.rpc("json", "sign", to_string(request))[jss::result];
        BEAST_EXPECTS(
            result[jss::tx_json][jss::SigningPubKey] ==
                "F1B828679F57F8DD6C7B3AC9672C7BACF3985CD473",
            to_string(result));
        auto const sig = strUnHex(result[jss::tx_json][jss::TxnSignature].asString());
        BEAST_EXPECT(sig && sig->size() == 135);
    }

    void
    testRPCSignFor()
    {
        testcase("sign_for writes the signer's account reference");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        auto const key = walletKey();
        Account const signer{"uovSigner", key.keyID};
        env.fund(XRP(10'000), alice);
        env.close();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env(signers(alice, 1, {{signer, 1}}));
        env.close();

        json::Value request;
        request[jss::account] = signer.human();
        request[jss::seed] = kWalletSeed;
        request[jss::key_type] = "uov";
        auto& tx = request[jss::tx_json];
        tx = noop(alice);
        tx[jss::Sequence] = env.seq(alice);
        tx[jss::Fee] = to_string(baseFee(env) * 2);
        tx[jss::SigningPubKey] = "";
        auto const result = env.rpc("json", "sign_for", to_string(request))[jss::result];
        auto const& entry = result[jss::tx_json][sfSigners.jsonName][0u][sfSigner.jsonName];
        BEAST_EXPECTS(
            entry[jss::SigningPubKey] == "F1B828679F57F8DD6C7B3AC9672C7BACF3985CD473",
            to_string(result));

        auto const seq = env.seq(alice);
        auto const submitted = env.rpc("submit", result[jss::tx_blob].asString())[jss::result];
        BEAST_EXPECTS(submitted[jss::engine_result] == "tesSUCCESS", to_string(submitted));
        env.close();
        BEAST_EXPECT(env.seq(alice) == seq + 1);
    }

    void
    testSimulateByReference()
    {
        testcase("simulate of a transaction signed by reference");
        using namespace jtx;

        Env env{*this};
        auto const key = key0();
        auto const account = fundAndPublish(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();
        // bob's regular key is a UOV key that nobody published.
        env(regkey(bob, Account{"regular", key2().keyID}));
        env.close();

        // A simulation carries the reference and no signature.
        auto const simulate = [&env](Account const& from, std::string const& reference) {
            json::Value params;
            params[jss::tx_json] = noop(from);
            params[jss::tx_json][jss::SigningPubKey] = reference;
            return env.rpc("json", "simulate", to_string(params))[jss::result];
        };

        auto const seq = env.seq(account);
        auto const published = simulate(account, "F16CC356BC0F87F99450C66C29043BC4EC314B4CDD");
        BEAST_EXPECTS(published[jss::engine_result] == "tesSUCCESS", to_string(published));
        BEAST_EXPECTS(published[jss::applied] == false, to_string(published));
        env.close();
        BEAST_EXPECTS(env.seq(account) == seq, std::to_string(env.seq(account)));

        auto const missing = simulate(bob, "F15A66A1F04CD0EAA38D098A5A5CE68AF152D2300C");
        BEAST_EXPECTS(missing[jss::engine_result] == "terNO_PQ_KEY", to_string(missing));
        BEAST_EXPECTS(missing[jss::applied] == false, to_string(missing));
    }

    void
    testReferencesAtApplyWithoutQuantumUOV()
    {
        testcase("simulate of a role or multi-signer reference without QuantumUOV");
        using namespace jtx;

        // A simulation runs no signature check before the signer check, so a reference in
        // SponsorSignature or in Signers reaches the signer check as a key of unknown type.
        Env env{*this, testableAmendments() - featureQuantumUOV};
        AccountID keyID;
        if (!BEAST_EXPECT(keyID.parseHex("6CC356BC0F87F99450C66C29043BC4EC314B4CDD")))
            return;
        Account const uov{"uovSigner", keyID};
        Account const alice{"alice"};
        Account const other{"other"};
        env.fund(XRP(10'000), alice, other);
        env.close();
        env(signers(alice, 1, {{uov, 1}}));
        env.close();

        std::string const reference = "F16CC356BC0F87F99450C66C29043BC4EC314B4CDD";
        auto const seq = env.seq(alice);
        auto const simulate = [&env](json::Value const& tx) {
            json::Value params;
            params[jss::tx_json] = tx;
            return env.rpc("json", "simulate", to_string(params))[jss::result];
        };

        // The sponsor signs by the reference; alice names her own key.
        auto sponsored = noop(alice);
        sponsored[jss::SigningPubKey] = strHex(alice.pk().slice());
        sponsored[sfSponsor.jsonName] = other.human();
        sponsored[sfSponsorFlags.jsonName] = spfSponsorFee;
        sponsored[sfSponsorSignature.jsonName][jss::SigningPubKey] = reference;
        sponsored[jss::Fee] = to_string(baseFee(env));
        auto const sponsoredResult = simulate(sponsored);
        BEAST_EXPECTS(
            sponsoredResult[jss::engine_result] == "tefBAD_AUTH", to_string(sponsoredResult));
        BEAST_EXPECTS(sponsoredResult[jss::applied] == false, to_string(sponsoredResult));

        // A signer of alice's signer list signs by the reference.
        auto multiSigned = noop(alice);
        auto& signer = multiSigned[sfSigners.jsonName][0u][sfSigner.jsonName];
        signer[jss::Account] = uov.human();
        signer[jss::SigningPubKey] = reference;
        multiSigned[jss::Fee] = to_string(baseFee(env) * 2);
        auto const multiSignedResult = simulate(multiSigned);
        BEAST_EXPECTS(
            multiSignedResult[jss::engine_result] == "tefBAD_SIGNATURE",
            to_string(multiSignedResult));
        BEAST_EXPECTS(multiSignedResult[jss::applied] == false, to_string(multiSignedResult));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testVerdictReadsTheLedger()
    {
        testcase("A signature verdict reads the lookup ledger it is given");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = key2();
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();
        auto const beforePublish = env.closed();
        env(publish(alice, key.keyForm), PQKeySig(key), publishFee(env));
        env.close();

        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const rules = env.current()->rules();
        auto const good = env.jt(noop(bob), UOVSig(key));
        // Signed with another seed under the key's reference.
        auto const bad = env.jt(noop(bob), UOVSig(key).signedWith(Blob(32, 0x5C)));

        // The ledger before the publication does not resolve the reference: the signature is
        // left to apply, and no verdict is kept.
        for (auto const* const jt : {&good, &bad})
        {
            auto const [validity, reason] =
                checkValidity(router, *jt->stx, rules, networkID, beforePublish);
            BEAST_EXPECTS(validity == Validity::Valid && reason.empty(), reason);
        }

        // The ledger that holds the entry verifies both.
        auto const [goodValidity, goodReason] =
            checkValidity(router, *good.stx, rules, networkID, env.closed());
        BEAST_EXPECTS(goodValidity == Validity::Valid && goodReason.empty(), goodReason);
        auto const [badValidity, badReason] =
            checkValidity(router, *bad.stx, rules, networkID, env.closed());
        BEAST_EXPECTS(
            badValidity == Validity::SigBad && badReason == "Invalid signature.", badReason);
    }

    void
    testSimulatePublish()
    {
        testcase("simulate of a publishing PQKeySet");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // A simulation does not verify PQKeySignature: 135 zero bytes pass.
        auto const key = key1();
        json::Value params;
        auto& tx = params[jss::tx_json];
        tx = publish(alice, key.keyForm);
        tx[sfPQKeySignature.jsonName] = std::string(2 * 135, '0');
        tx[jss::Fee] = to_string(baseFee(env) + XRPAmount{kKeyFormBytes});
        auto const result = env.rpc("json", "simulate", to_string(params))[jss::result];
        BEAST_EXPECTS(result[jss::engine_result] == "tesSUCCESS", to_string(result));
        BEAST_EXPECTS(result[jss::applied] == false, to_string(result));

        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
    }

    void
    testSetRegularKeyFee(FeatureBitset features)
    {
        using namespace jtx;

        bool const uovEnabled = features[featureQuantumUOV];
        testcase << "SetRegularKey fee of a master key reference "
                 << (uovEnabled ? "with" : "without") << " QuantumUOV";

        Env env{*this, features};
        auto const key = key0();
        auto const account = fundKeyAccount(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        // The base fee of a SetRegularKey that the reference of the master key signs.
        auto const referenceFee = [&]() -> std::optional<XRPAmount> {
            auto const jt = env.jt(regkey(account, bob), UOVSig(key));
            auto const fee = calculateBaseFee(*env.current(), *jt.stx);
            if (!BEAST_EXPECT(fee))
                return std::nullopt;
            return *fee;
        };

        if (!uovEnabled)
        {
            // The reference is a key of unknown type, so it is not the master key.
            auto const fee = referenceFee();
            BEAST_EXPECTS(fee == baseFee(env), fee ? to_string(*fee) : "no fee");
            return;
        }

        env(publish(account, key.keyForm), UOVSig(key), publishFee(env));
        env.close();

        // The first SetRegularKey that the master key signs is free.
        auto const firstFee = referenceFee();
        BEAST_EXPECTS(firstFee == XRPAmount{0}, firstFee ? to_string(*firstFee) : "no fee");
        auto const before = env.balance(account).value();
        env(regkey(account, bob), UOVSig(key), Fee(drops(0)));
        env.close();
        env.require(Balance(account, before));
        BEAST_EXPECT(env.le(account)->isFlag(lsfPasswordSpent));

        // The second one pays the base fee.
        auto const secondFee = referenceFee();
        BEAST_EXPECTS(secondFee == baseFee(env), secondFee ? to_string(*secondFee) : "no fee");
        env(regkey(account, bob), UOVSig(key), Fee(drops(0)), Ter(telINSUF_FEE_P));
        env(regkey(account, bob), UOVSig(key));
        env.close();
        env.require(Balance(account, before - drops(baseFee(env)).value()));
    }

    void
    testRecoveredRelayScreen()
    {
        testcase("Relay screen of the transactions a new open ledger recovers");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();
        auto const peer = makeCapturePeer(env);

        // Applied to the open ledger without a submission, so that nothing relayed them: two
        // publishing PQKeySets of alice, and a transaction that publishes no key.
        auto const firstKey = key0();
        auto const secondKey = key1();
        std::vector<UInt256> ids;
        auto const applyToOpenLedger = [&](JTx const& jt) {
            auto const ter = applyDirect(env, jt);
            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
            ids.push_back(jt.stx->getTransactionID());
        };
        applyToOpenLedger(
            env.jt(publish(alice, firstKey.keyForm), PQKeySig(firstKey), publishFee(env)));
        applyToOpenLedger(
            env.jt(publish(alice, secondKey.keyForm), PQKeySig(secondKey), publishFee(env)));
        applyToOpenLedger(env.jt(noop(bob)));

        // Rebuild the open ledger on the same parent, as after a consensus round that left the
        // three out.
        auto const sentBefore = peer->sent().size();
        OrderedTxs retries{UInt256{}};
        env.app().getOpenLedger().accept(
            env.app(),
            env.current()->rules(),
            env.app().getLedgerMaster().getClosedLedger(),
            OrderedTxs{UInt256{}},
            false,
            retries,
            TapNone,
            "test");
        BEAST_EXPECT(retries.empty());
        for (auto const& id : ids)
            BEAST_EXPECTS(env.current()->txExists(id), to_string(id));

        // One publishing PQKeySet of an account is relayed for each ledger.
        std::size_t publications = 0;
        std::size_t others = 0;
        for (auto i = sentBefore; i < peer->sent().size(); ++i)
        {
            auto const& buffer = peer->sent()[i]->getBuffer(compression::Compressed::Off);
            // The message header is 6 bytes: 4 of size and 2 of type.
            protocol::TMTransaction message;
            if (!BEAST_EXPECT(
                    buffer.size() > 6 &&
                    ((buffer[4] << 8) | buffer[5]) == protocol::mtTRANSACTION &&
                    message.ParseFromArray(buffer.data() + 6, buffer.size() - 6)))
                continue;
            SerialIter sit{makeSlice(message.rawtransaction())};
            STTx const tx{sit};
            if (tx.getTxnType() == ttPQ_KEY_SET && tx[sfAccount] == alice.id())
            {
                ++publications;
            }
            else if (tx.getTransactionID() == ids.back())
            {
                ++others;
            }
        }
        BEAST_EXPECTS(peer->sent().size() == sentBefore + 2, std::to_string(peer->sent().size()));
        BEAST_EXPECTS(publications == 1, std::to_string(publications));
        BEAST_EXPECTS(others == 1, std::to_string(others));
    }

    void
    testPreflightFeeAndAccount()
    {
        testcase("PQKeySet with a zero Account or a malformed Fee");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // A publishing PQKeySet with every field well formed.
        auto const key = key1();
        auto wellFormed = publish(alice, key.keyForm);
        wellFormed[sfPQKeySignature.jsonName] = std::string(2 * 135, 'A');
        wellFormed[jss::Sequence] = env.seq(alice);
        wellFormed[jss::Fee] = to_string(baseFee(env) + XRPAmount{kKeyFormBytes});
        wellFormed[jss::SigningPubKey] = strHex(alice.pk().slice());

        auto const preflightOf = [&env](json::Value const& jv) -> TER {
            STTx const tx{parse(jv)};
            return preflight(env.app(), env.current()->rules(), tx, TapNone, env.journal).ter;
        };

        auto zeroAccount = wellFormed;
        zeroAccount[jss::Account] = toBase58(AccountID{});
        auto const zeroAccountResult = preflightOf(zeroAccount);
        BEAST_EXPECTS(zeroAccountResult == temBAD_SRC_ACCOUNT, transToken(zeroAccountResult));

        auto issuedFee = wellFormed;
        issuedFee[jss::Fee] = alice["USD"](1).value().getJson(JsonOptions::Values::None);
        auto const issuedFeeResult = preflightOf(issuedFee);
        BEAST_EXPECTS(issuedFeeResult == temBAD_FEE, transToken(issuedFeeResult));

        auto negativeFee = wellFormed;
        negativeFee[jss::Fee] = "-1";
        auto const negativeFeeResult = preflightOf(negativeFee);
        BEAST_EXPECTS(negativeFeeResult == temBAD_FEE, transToken(negativeFeeResult));
    }

    void
    testInnerBatchFlagWithoutBatch(FeatureBitset features)
    {
        using namespace jtx;

        bool const batchEnabled = features[featureBatchV1_1];
        testcase << "tfInnerBatchTxn on a transaction of no Batch, "
                 << (batchEnabled ? "with" : "without") << " BatchV1_1";

        Env env{*this, features};
        auto const key = key0();
        auto const account = fundKeyAccount(env, key);

        TER const ter =
            preflightResult(env, env.jt(noop(account), UOVSig(key), Txflags(tfInnerBatchTxn)));
        TER const expected = batchEnabled ? TER{temINVALID_INNER_BATCH} : TER{temINVALID_FLAG};
        BEAST_EXPECTS(ter == expected, transToken(ter));
    }

    void
    testPseudoAccountSigner(FeatureBitset features)
    {
        testcase << "A reference does not sign for a pseudo-account, "
                 << (features[fixCleanup3_3_0] ? "with" : "without") << " fixCleanup3_3_0";
        using namespace jtx;

        Env env{*this, features};
        auto const key = key0();
        fundAndPublish(env, key);
        Account const alice{"alice"};
        Account const gw{"gw"};
        auto const usd = gw["USD"];
        env.fund(XRP(10'000), alice, gw);
        env.close();
        env.trust(usd(10'000), alice);
        env.close();
        env(pay(gw, alice, usd(1'000)));
        env.close();
        AMM const amm(env, alice, XRP(1'000), usd(1'000), Ter(tesSUCCESS));
        Account const pseudo{"amm", amm.ammAccount()};

        auto const seq = env.seq(pseudo);
        env(noop(pseudo), UOVSig(key), Ter(tefBAD_AUTH));
        env.close();
        BEAST_EXPECTS(env.seq(pseudo) == seq, std::to_string(env.seq(pseudo)));
    }

public:
    void
    run() override
    {
        auto const all = jtx::testableAmendments();

        testPublishSelfSigned();
        testPublishWithKeySignature();
        testCopiedKey();
        testMalformed();
        testLedgerResults();
        testLedgerEntry();
        testDeleteByOwner();
        testAccountDelete();
        testByteFee();
        testReserve();
        testDisabled();
        testSingleSign();
        testCacheTakesLedgerKeys();
        testMultiSignMixed();
        testBatchSigner();
        testSponsor();
        testCounterparty();
        testAccountDeleteByReference();
        testNoKeyThenPublish();
        testBadSignature();
        testScreening();
        testVerdictPerAmendment();
        testSecp256k1ToUov();
        testRefusedBeforeActivationIsNotBad();
        testClusterPeerUovSignature();
        testPreclaimVerifiesReferences();
        testKeyFormRefused();
        testPlacesDisabled();
        testMessageKeyRefused();
        testRelayScreen();
        testRPCEndToEnd();
        testRPCSignWritesReference();
        testRPCSignFor();
        testSimulateByReference();
        testReferencesAtApplyWithoutQuantumUOV();
        testVerdictReadsTheLedger();
        testSimulatePublish();
        testSetRegularKeyFee(all);
        testSetRegularKeyFee(all - featureQuantumUOV);
        testRecoveredRelayScreen();
        testPreflightFeeAndAccount();
        testInnerBatchFlagWithoutBatch(all);
        testInnerBatchFlagWithoutBatch(all - featureBatchV1_1);
        testPseudoAccountSigner(all);
        testPseudoAccountSigner(all - fixCleanup3_3_0);
    }
};

BEAST_DEFINE_TESTSUITE(UOVKey, app, xrpl);

}  // namespace xrpl::test
