#include <test/jtx/publickeyset.h>

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/fee.h>
#include <test/jtx/utility.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Batch.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace xrpl::test::jtx::publicKeySet {

json::Value
set(Account const& account, Blob const& keyForm)
{
    json::Value jv;
    jv[sfTransactionType] = jss::PublicKeySet;
    jv[sfAccount] = account.human();
    jv[sfKeyForm] = strHex(keyForm);
    return jv;
}

json::Value
del(Account const& account, AccountID const& keyID)
{
    json::Value jv;
    jv[sfTransactionType] = jss::PublicKeySet;
    jv[sfAccount] = account.human();
    jv[sfKeyID] = strHex(keyID);
    return jv;
}

batch::Inner
innerSet(Account const& account, UOVValidatorKey const& key, std::uint32_t sequence)
{
    auto jv = set(account, key.keyForm);
    // The fields batch::Inner sets, so the signature covers the final form.
    jv[sfSigningPubKey] = "";
    jv[sfSequence] = sequence;
    jv[sfFee] = "0";
    jv[sfFlags] = tfInnerBatchTxn;
    auto const data = buildMultiSigningData(parse(jv), account.id(), HashPrefix::TxMultiSign);
    jv[sfKeySignature] = strHex(uovSign(key, data.slice()));
    return {jv, sequence};
}

Fee
setFee(Env const& env)
{
    auto const base = env.current()->fees().base;
    return Fee{drops(base + XRPAmount{base.drops() * 46'593 / 10})};
}

Sig::Sig(UOVValidatorKey key, SField const* subField)
    : key_(std::move(key))
    , subField_(subField)
    , signingPubKey_(uov::makeAccountReference(key_.keyID))
    , signer_(key_)
{
}

Sig
Sig::signedWith(UOVValidatorKey signer) const
{
    Sig sig = *this;
    sig.signer_ = std::move(signer);
    return sig;
}

Sig
Sig::withKeyForm() const
{
    Sig sig = *this;
    sig.signingPubKey_ = key_.keyForm;
    return sig;
}

void
Sig::operator()(Env&, JTx& jt) const
{
    auto const callback = [subField = subField_, signingPubKey = signingPubKey_, signer = signer_](
                              Env& env, JTx& jtx) {
        auto& sigObject = subField != nullptr ? jtx[*subField] : jtx.jv;
        sigObject[sfSigningPubKey] = strHex(signingPubKey);
        Serializer data;
        data.add32(signingPrefix(signatureRole(subField), false, env.current()->rules()));
        parse(jtx.jv).addWithoutSigningFields(data);
        sigObject[sfTxnSignature] = strHex(uovSign(signer, data.slice()));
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

Msig::Msig(std::vector<MultiSigner> signers) : signers_(std::move(signers))
{
    std::ranges::sort(signers_, {}, [](MultiSigner const& s) { return s.account.id(); });
}

void
Msig::operator()(Env&, JTx& jt) const
{
    jt.mainSigners.emplace_back([signers = signers_](Env& env, JTx& jtx) {
        jtx.jv[sfSigningPubKey] = "";
        auto const st = parse(jtx.jv);
        auto const prefix = signingPrefix(SignatureRole::Transaction, true, env.current()->rules());
        auto& js = jtx.jv[sfSigners];
        for (std::size_t i = 0; i < signers.size(); ++i)
        {
            auto const& signer = signers[i];
            auto& jo = js[static_cast<json::UInt>(i)][sfSigner];
            jo[sfAccount] = signer.account.human();
            auto const data = buildMultiSigningData(st, signer.account.id(), prefix);
            if (auto const* const account = std::get_if<Account>(&signer.key))
            {
                jo[sfSigningPubKey] = strHex(account->pk().slice());
                auto const sig = xrpl::sign(account->pk(), account->sk(), data.slice());
                jo[sfTxnSignature] = strHex(Slice{sig.data(), sig.size()});
                continue;
            }
            auto const& key = std::get<UOVValidatorKey>(signer.key);
            jo[sfSigningPubKey] =
                strHex(signer.keyForm ? key.keyForm : uov::makeAccountReference(key.keyID));
            jo[sfTxnSignature] = strHex(uovSign(key, data.slice()));
        }
    });
}

BatchSig::BatchSig(Account account, UOVValidatorKey key)
    : account_(std::move(account)), key_(std::move(key))
{
}

void
BatchSig::operator()(Env&, JTx& jt) const
{
    jt.jv[sfSigningPubKey] = "";
    STTx const stx{parse(jt.jv)};
    Serializer msg;
    serializeBatch(
        msg,
        stx.getAccountID(sfAccount),
        stx.getSeqProxy().value(),
        stx.getFlags(),
        stx.getBatchTransactionIDs());
    finishMultiSigningData(account_.id(), msg);

    auto& signers = jt.jv[sfBatchSigners];
    auto& jo = signers[signers.size()][sfBatchSigner];
    jo[sfAccount] = account_.human();
    jo[sfSigningPubKey] = strHex(uov::makeAccountReference(key_.keyID));
    jo[sfTxnSignature] = strHex(uovSign(key_, msg.slice()));
}

KeySig::KeySig(UOVValidatorKey key, std::optional<AccountID> signedFor)
    : key_(std::move(key)), signedFor_(signedFor)
{
}

void
KeySig::operator()(Env&, JTx& jt) const
{
    jt.postSigners.emplace_back([key = key_, signedFor = signedFor_](Env&, JTx& jtx) {
        auto const tx = parse(jtx.jv);
        auto const data =
            buildMultiSigningData(tx, signedFor.value_or(tx[sfAccount]), HashPrefix::TxMultiSign);
        jtx.jv[sfKeySignature] = strHex(uovSign(key, data.slice()));
    });
}

}  // namespace xrpl::test::jtx::publicKeySet
