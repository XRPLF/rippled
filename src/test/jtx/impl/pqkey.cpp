#include <test/jtx/pqkey.h>

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/utility.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Batch.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyForm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test::jtx::pqkey {

namespace {

// The signature of `data` by the key of `key`, in hex.
std::string
signHex(Account const& key, Slice const& data)
{
    auto const sig = xrpl::sign(key.pk(), key.sk(), data);
    return strHex(Slice{sig.data(), sig.size()});
}

}  // namespace

Blob
keyForm(Account const& key)
{
    return makeKeyForm(*keyAlgorithm(KeyType::Dilithium), key.pk().slice());
}

Blob
reference(Account const& key)
{
    return makeAccountReference(key.id());
}

json::Value
set(Account const& account, Blob const& keyForm)
{
    json::Value jv;
    jv[sfTransactionType] = jss::PQKeySet;
    jv[sfAccount] = account.human();
    jv[sfPQPublicKey] = strHex(keyForm);
    return jv;
}

json::Value
del(Account const& account, AccountID const& keyID)
{
    json::Value jv;
    jv[sfTransactionType] = jss::PQKeySet;
    jv[sfAccount] = account.human();
    jv[sfPQKeyID] = strHex(keyID);
    return jv;
}

Fee
setFee(Env const& env)
{
    auto const base = env.current()->fees().base;
    return Fee{drops(base + XRPAmount{base.drops() * 1'314 / 10})};
}

Sig::Sig(Account key, SField const* subField)
    : key_(key), subField_(subField), signer_(std::move(key))
{
}

Sig
Sig::signedWith(Account signer) const
{
    Sig sig = *this;
    sig.signer_ = std::move(signer);
    return sig;
}

void
Sig::operator()(Env&, JTx& jt) const
{
    auto const callback = [subField = subField_, key = key_, signer = signer_](Env& env, JTx& jtx) {
        auto& sigObject = subField != nullptr ? jtx[*subField] : jtx.jv;
        sigObject[sfSigningPubKey] = strHex(reference(key));
        Serializer data;
        data.add32(signingPrefix(signatureRole(subField), false, env.current()->rules()));
        parse(jtx.jv).addWithoutSigningFields(data);
        sigObject[sfTxnSignature] = signHex(signer, data.slice());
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
            jo[sfSigningPubKey] =
                signer.byReference ? strHex(reference(signer.key)) : strHex(signer.key.pk());
            auto const data = buildMultiSigningData(st, signer.account.id(), prefix);
            jo[sfTxnSignature] = signHex(signer.signedWith.value_or(signer.key), data.slice());
        }
    });
}

BatchSig::BatchSig(Account account, Account key)
    : account_(std::move(account)), key_(key), signer_(std::move(key))
{
}

BatchSig
BatchSig::signedWith(Account signer) const
{
    BatchSig sig = *this;
    sig.signer_ = std::move(signer);
    return sig;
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
    jo[sfSigningPubKey] = strHex(reference(key_));
    jo[sfTxnSignature] = signHex(signer_, msg.slice());
}

KeySig::KeySig(Account key, std::optional<AccountID> signedFor)
    : key_(std::move(key)), signedFor_(signedFor)
{
}

void
KeySig::operator()(Env&, JTx& jt) const
{
    jt.postSigners.emplace_back([key = key_, signedFor = signedFor_](Env& env, JTx& jtx) {
        auto const tx = parse(jtx.jv);
        auto const data = buildMultiSigningData(
            tx,
            signedFor.value_or(tx[sfAccount]),
            signingPrefix(SignatureRole::Transaction, true, env.current()->rules()));
        jtx.jv[sfPQKeySignature] = signHex(key, data.slice());
    });
}

}  // namespace xrpl::test::jtx::pqkey
