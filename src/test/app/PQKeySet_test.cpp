#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/batch.h>
#include <test/jtx/delegate.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/paychan.h>
#include <test/jtx/pqkey.h>
#include <test/jtx/seq.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/utility.h>

#include <xrpld/app/ledger/OpenLedger.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>

#include <cstddef>
#include <string>

namespace xrpl::test {

// An ML-DSA-44 account publishes its key once with PQKeySet and then signs by its 21-byte
// account reference.
class PQKeySet_test : public beast::unit_test::Suite
{
    static XRPAmount
    baseFee(jtx::Env const& env)
    {
        return env.current()->fees().base;
    }

    // Fund a Dilithium account and publish its key, signed by its own reference.
    static void
    fundAndPublish(jtx::Env& env, jtx::Account const& key)
    {
        env.fund(jtx::XRP(10'000), jtx::noripple(key));
        env.close();
        env(jtx::pqkey::set(key, jtx::pqkey::keyForm(key)),
            jtx::pqkey::Sig(key),
            jtx::pqkey::setFee(env));
        env.close();
    }

    static TER
    preflightResult(jtx::Env& env, jtx::JTx const& jt)
    {
        return preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal).ter;
    }

    // Apply a transaction to the open ledger directly, without the signature screen of submit.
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
    testPublish(FeatureBitset features)
    {
        testcase("Publish signed by the key's own reference, then sign a Payment by reference");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        env.fund(XRP(10'000), noripple(alice), bob);
        env.close();

        auto const before = env.balance(alice);
        env(pqkey::set(alice, pqkey::keyForm(alice)), pqkey::Sig(alice), pqkey::setFee(env));
        env.close();

        // The entry holds the raw key under the key id, which is the account's own ID.
        auto const sle = env.le(keylet::pqPublicKey(alice.id()));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECTS(
            sle->at(sfPQPublicKeyType) == 0x02, std::to_string(sle->at(sfPQPublicKeyType)));
        BEAST_EXPECT(sle->at(sfPQPublicKeyData) == alice.pk().slice());
        BEAST_EXPECT(sle->at(sfOwner) == alice.id());
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));

        // One base fee and one drop for each byte of the 1,314-byte key form at the 10-drop base
        // fee.
        auto const paid = before - env.balance(alice);
        auto const expected = baseFee(env) + XRPAmount{baseFee(env).drops() * 1'314 / 10};
        BEAST_EXPECTS(paid == STAmount{expected}, paid.getText());

        env(pay(alice, bob, XRP(100)), pqkey::Sig(alice));
        env.close();
        env.require(Balance(bob, XRP(10'100)));

        // The reference names the master key: a flag that only the master key may set.
        env(fset(alice, asfNoFreeze), pqkey::Sig(alice));
        env.close();
        env.require(Flags(alice, asfNoFreeze));
    }

    void
    testPublishWithKeySignature(FeatureBitset features)
    {
        testcase("Publish another key with PQKeySignature");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const key{"key", KeyType::Dilithium};
        env.fund(XRP(10'000), alice);
        env.close();

        // Without PQKeySignature, a key that does not sign the transaction is refused.
        env(pqkey::set(alice, pqkey::keyForm(key)), pqkey::setFee(env), Ter(temMALFORMED));

        // A PQKeySignature of another key does not verify.
        Account const other{"other", KeyType::Dilithium};
        env(pqkey::set(alice, pqkey::keyForm(key)),
            pqkey::KeySig(other),
            pqkey::setFee(env),
            Ter(telENV_RPC_FAILED));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.id())));

        env(pqkey::set(alice, pqkey::keyForm(key)), pqkey::KeySig(key), pqkey::setFee(env));
        env.close();
        auto const sle = env.le(keylet::pqPublicKey(key.id()));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(sfOwner) == alice.id());
    }

    void
    testDuplicate(FeatureBitset features)
    {
        testcase("A second publish of a key is tecDUPLICATE");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        fundAndPublish(env, alice);
        env.fund(XRP(10'000), bob);
        env.close();

        env(pqkey::set(alice, pqkey::keyForm(alice)),
            pqkey::Sig(alice),
            pqkey::setFee(env),
            Ter(tecDUPLICATE));
        env(pqkey::set(bob, pqkey::keyForm(alice)),
            pqkey::KeySig(alice),
            pqkey::setFee(env),
            Ter(tecDUPLICATE));
        env.close();
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
        BEAST_EXPECTS(env.ownerCount(bob) == 0, std::to_string(env.ownerCount(bob)));
    }

    void
    testDelete(FeatureBitset features)
    {
        testcase("Delete by key id");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        fundAndPublish(env, alice);
        env.fund(XRP(10'000), bob);
        env.close();

        // No entry, and an entry with another Owner.
        Account const none{"none", KeyType::Dilithium};
        env(pqkey::del(alice, none.id()), pqkey::Sig(alice), Ter(tecNO_ENTRY));
        env(pqkey::del(bob, alice.id()), Ter(tecNO_PERMISSION));
        // Both or neither of PQPublicKey and PQKeyID.
        auto both = pqkey::del(bob, alice.id());
        both[sfPQPublicKey] = strHex(pqkey::keyForm(alice));
        env(both, pqkey::setFee(env), Ter(temMALFORMED));
        auto neither = pqkey::del(bob, alice.id());
        neither.removeMember(sfPQKeyID.jsonName);
        env(neither, Ter(temMALFORMED));
        env.close();

        env(pqkey::del(alice, alice.id()), pqkey::Sig(alice));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(alice.id())));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));

        // With the entry gone, the reference names no key.
        env(noop(alice), pqkey::Sig(alice), Ter(terNO_PQ_KEY));
    }

    void
    testFee(FeatureBitset features)
    {
        testcase("The byte fee of a publishing PQKeySet");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        env.fund(XRP(10'000), noripple(alice));
        env.close();

        auto const fee = baseFee(env) + XRPAmount{baseFee(env).drops() * 1'314 / 10};
        env(pqkey::set(alice, pqkey::keyForm(alice)),
            pqkey::Sig(alice),
            Fee(drops(fee - XRPAmount{1})),
            Ter(telINSUF_FEE_P));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(alice.id())));

        env(pqkey::set(alice, pqkey::keyForm(alice)), pqkey::Sig(alice), Fee(drops(fee)));
        env.close();
        BEAST_EXPECT(env.le(keylet::pqPublicKey(alice.id())));

        // A delete pays the base fee only.
        env(pqkey::del(alice, alice.id()), pqkey::Sig(alice), Fee(drops(baseFee(env))));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(alice.id())));
    }

    void
    testReserve(FeatureBitset features)
    {
        testcase("The entry holds one owner reserve");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        auto const reserve = env.current()->fees().reserve;
        auto const fee = baseFee(env) + XRPAmount{baseFee(env).drops() * 1'314 / 10};
        env.fund(drops(reserve + fee), noripple(alice));
        env.close();

        env(pqkey::set(alice, pqkey::keyForm(alice)),
            pqkey::Sig(alice),
            pqkey::setFee(env),
            Ter(tecINSUFFICIENT_RESERVE));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(alice.id())));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));

        env(pay(env.master, alice, drops(env.current()->fees().increment + fee)));
        env.close();
        env(pqkey::set(alice, pqkey::keyForm(alice)), pqkey::Sig(alice), pqkey::setFee(env));
        env.close();
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
    }

    void
    testDisabled(FeatureBitset features)
    {
        testcase("PQKeySet and references refused without Quantum");
        using namespace jtx;

        Env env{*this, features - featureQuantum};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        env.fund(XRP(10'000), noripple(alice), bob);
        env.close();

        auto const keyTx = env.jt(pqkey::set(bob, pqkey::keyForm(alice)), pqkey::KeySig(alice));
        auto const keyResult = preflightResult(env, keyTx);
        BEAST_EXPECTS(keyResult == temDISABLED, transToken(keyResult));

        auto const single = preflightResult(env, env.jt(noop(alice), pqkey::Sig(alice)));
        BEAST_EXPECTS(single == temBAD_SIGNATURE, transToken(single));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(alice.id())));
    }

    void
    testMalformedKey(FeatureBitset features)
    {
        testcase("A key form of a wrong type byte, prefix or size");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const key{"key", KeyType::Dilithium};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const form = pqkey::keyForm(key);
        auto wrongType = form;
        wrongType[1] = 0x01;
        auto wrongPrefix = form;
        wrongPrefix[0] = 0xF1;
        auto shortForm = form;
        shortForm.pop_back();
        for (auto const& bad : {wrongType, wrongPrefix, shortForm})
            env(pqkey::set(alice, bad), pqkey::KeySig(key), pqkey::setFee(env), Ter(temMALFORMED));

        // A PQKeySignature of the wrong length. Submit refuses it before preflight, as a
        // signature that does not verify.
        auto jv = pqkey::set(alice, form);
        jv[sfPQKeySignature] = "00";
        auto const shortSignature = preflightResult(env, env.jt(jv, pqkey::setFee(env)));
        BEAST_EXPECTS(shortSignature == temMALFORMED, transToken(shortSignature));
        env(jv, pqkey::setFee(env), Ter(telENV_RPC_FAILED));
        // PQKeySignature without PQPublicKey.
        auto del = pqkey::del(alice, key.id());
        del[sfPQKeySignature] = "00";
        env(del, Ter(temMALFORMED));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.id())));
    }

    void
    testWrongKeyID(FeatureBitset features)
    {
        testcase("A reference to a key the signer does not hold");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const carol{"carol", KeyType::Dilithium};
        fundAndPublish(env, alice);
        fundAndPublish(env, carol);

        // carol's reference with alice's signature: preclaim verifies it against the view.
        auto const seq = env.seq(carol);
        auto const forged =
            applyDirect(env, env.jt(noop(carol), pqkey::Sig(carol).signedWith(alice)));
        BEAST_EXPECTS(forged == tefBAD_SIGNATURE, transToken(forged));

        // Submitted, the screen refuses it.
        env(noop(carol), pqkey::Sig(carol).signedWith(alice), Ter(telENV_RPC_FAILED));
        env.close();
        BEAST_EXPECTS(env.seq(carol) == seq, std::to_string(env.seq(carol)));

        // alice's reference with alice's signature names alice's account, not carol's.
        env(noop(carol), pqkey::Sig(alice), Ter(tefBAD_AUTH));
    }

    void
    testMultiSign(FeatureBitset features)
    {
        testcase("A Signers entry by reference");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const carol{"carol", KeyType::Dilithium};
        Account const ed{"ed", KeyType::Ed25519};
        fundAndPublish(env, carol);
        env.fund(XRP(10'000), alice);
        env.close();
        env(signers(alice, 2, {{carol, 1}, {ed, 1}}));
        env.close();

        auto const seq = env.seq(alice);
        env(noop(alice),
            pqkey::Msig({
                {.account = carol, .key = carol},
                {.account = ed, .key = ed, .byReference = false},
            }),
            Fee(drops(baseFee(env) * 3)));
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));

        // A reference to an unpublished key in a Signers entry.
        Account const dave{"dave", KeyType::Dilithium};
        env(signers(alice, 1, {{dave, 1}}),
            Fee(drops(baseFee(env) * 3)),
            pqkey::Msig({
                {.account = carol, .key = carol},
                {.account = ed, .key = ed, .byReference = false},
            }));
        env.close();
        env(noop(alice),
            pqkey::Msig({{.account = dave, .key = dave}}),
            Fee(drops(baseFee(env) * 2)),
            Ter(terNO_PQ_KEY));
    }

    void
    testBatchSigner(FeatureBitset features)
    {
        testcase("A BatchSigners entry by reference");
        using namespace jtx;

        Env env{*this, features};
        Account const carol{"carol", KeyType::Dilithium};
        Account const alice{"alice"};
        Account const bob{"bob"};
        fundAndPublish(env, carol);
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const seq = env.seq(alice);
        env(batch::outer(alice, seq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(carol, bob, XRP(2)), env.seq(carol)),
            pqkey::BatchSig(carol, carol));
        env.close();
        env.require(Balance(bob, XRP(10'003)));
    }

    void
    testBatchInnerKeySignature(FeatureBitset features)
    {
        testcase("A Batch inner PQKeySet with a PQKeySignature of another key is refused");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const key{"key", KeyType::Dilithium};
        Account const other{"other", KeyType::Dilithium};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        // A Batch of alice: a Payment, then a PQKeySet that publishes `key` with a
        // PQKeySignature by `signer`.
        auto const seq = env.seq(alice);
        auto const batchOf = [&](Account const& signer) {
            batch::Inner keySet(pqkey::set(alice, pqkey::keyForm(key)), seq + 2);
            auto const data = buildMultiSigningData(
                STTx{parse(keySet.getTxn())},
                alice.id(),
                signingPrefix(SignatureRole::Transaction, true, env.current()->rules()));
            auto const signature = xrpl::sign(signer.pk(), signer.sk(), data.slice());
            keySet[sfPQKeySignature.jsonName] = strHex(Slice{signature.data(), signature.size()});
            // The outer fee also pays for the bytes of the published key.
            return env.jt(
                batch::outer(
                    alice,
                    seq,
                    batch::calcBatchFee(env, 0, 2) + baseFee(env) * 200,
                    tfAllOrNothing),
                batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
                keySet);
        };

        // preflight2 checks no signature of an inner transaction: PQKeySet refuses it.
        auto const innerResult = [&](JTx const& jt) {
            return preflight(
                       env.app(),
                       env.current()->rules(),
                       jt.stx->getTransactionID(),
                       *jt.stx->getBatchTransactions()[1],
                       TapBatch,
                       env.journal)
                .ter;
        };

        auto const forged = batchOf(other);
        auto const forgedInner = innerResult(forged);
        BEAST_EXPECTS(forgedInner == tefBAD_SIGNATURE, transToken(forgedInner));
        env(forged, Ter(temINVALID_INNER_BATCH));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.id())));
        env.require(Balance(bob, XRP(10'000)));

        auto const good = batchOf(key);
        auto const goodInner = innerResult(good);
        BEAST_EXPECTS(goodInner == tesSUCCESS, transToken(goodInner));
        env(good);
        env.close();
        BEAST_EXPECT(env.le(keylet::pqPublicKey(key.id())));
        env.require(Balance(bob, XRP(10'001)));
    }

    void
    testSponsor(FeatureBitset features)
    {
        testcase("A sponsor signature by reference");
        using namespace jtx;

        Env env{*this, features};
        Account const sponsorAccount{"sponsor", KeyType::Dilithium};
        Account const alice{"alice"};
        fundAndPublish(env, sponsorAccount);
        env.fund(XRP(10'000), alice);
        env.close();

        auto const aliceBefore = env.balance(alice);
        auto const sponsorBefore = env.balance(sponsorAccount);
        env(noop(alice),
            sponsor::As(sponsorAccount, spfSponsorFee),
            pqkey::Sig(sponsorAccount, &sfSponsorSignature),
            Fee(drops(baseFee(env))));
        env.close();

        // The sponsor paid the fee.
        BEAST_EXPECTS(env.balance(alice) == aliceBefore, env.balance(alice).value().getText());
        auto const paid = sponsorBefore - env.balance(sponsorAccount);
        BEAST_EXPECTS(paid == drops(baseFee(env)).value(), paid.getText());
    }

    void
    testCounterparty(FeatureBitset features)
    {
        testcase("A counterparty signature by reference");
        using namespace jtx;

        Env env{*this, features};
        Account const counterparty{"counterparty", KeyType::Dilithium};
        Account const lender{"lender"};
        env.fund(XRP(10'000), lender, noripple(counterparty));
        env.close();

        // No loan broker: once the signatures pass, LoanSet stops at its missing broker.
        auto loanSet = loan::set(lender, UInt256{1}, Number{100});
        loanSet[sfCounterparty] = counterparty.human();
        env(loanSet,
            pqkey::Sig(counterparty, &sfCounterpartySignature),
            Fee(drops(baseFee(env) * 2)),
            Ter(terNO_PQ_KEY));
        env.close();

        env(pqkey::set(counterparty, pqkey::keyForm(counterparty)),
            pqkey::Sig(counterparty),
            pqkey::setFee(env));
        env.close();
        env(loanSet,
            pqkey::Sig(counterparty, &sfCounterpartySignature),
            Fee(drops(baseFee(env) * 2)),
            Ter(tecNO_ENTRY));
        env.close();
    }

    void
    testDelegate(FeatureBitset features)
    {
        testcase("A Delegate signer by reference");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const agent{"delegate", KeyType::Dilithium};
        fundAndPublish(env, agent);
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(delegate::set(alice, agent, {"Payment"}));
        env.close();

        env(pay(alice, bob, XRP(50)), delegate::As(agent), pqkey::Sig(agent));
        env.close();
        env.require(Balance(bob, XRP(10'050)));
    }

    void
    testNoKey(FeatureBitset features)
    {
        testcase("terNO_PQ_KEY, then the same transaction applies after publication");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        env.fund(XRP(10'000), noripple(alice), bob);
        env.close();

        auto const seq = env.seq(alice);
        auto const jt = env.jt(pay(alice, bob, XRP(10)), pqkey::Sig(alice));
        env(jt, Ter(terNO_PQ_KEY));
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        // A held transaction is checked again before each replay; its reference names no key yet.
        BEAST_EXPECT(
            Transactor::checkSignerAuthorization(*env.current(), *jt.stx, env.journal) ==
            terNO_PQ_KEY);

        // Published by another account, so alice's sequence stays where the held payment needs it.
        env(pqkey::set(bob, pqkey::keyForm(alice)), pqkey::KeySig(alice), pqkey::setFee(env));
        env.close();
        BEAST_EXPECT(
            Transactor::checkSignerAuthorization(*env.current(), *jt.stx, env.journal) ==
            tesSUCCESS);
        // The server retries a held terNO_PQ_KEY transaction after each close; when it has
        // not, the same signed transaction is submitted again.
        if (env.seq(alice) == seq)
            env(jt);
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
        auto const publishFee = baseFee(env) + XRPAmount{baseFee(env).drops() * 1'314 / 10};
        env.require(Balance(bob, drops(XRP(10'010).value().xrp() - publishFee)));
    }

    void
    testAccountDelete(FeatureBitset features)
    {
        testcase("AccountDelete removes the entry");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        fundAndPublish(env, alice);
        env.fund(XRP(10'000), bob);
        env.close();

        incLgrSeqForAccDel(env, alice);
        env(acctdelete(alice, bob), pqkey::Sig(alice), Fee(drops(env.current()->fees().increment)));
        env.close();

        BEAST_EXPECT(!env.le(keylet::account(alice.id())));
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(alice.id())));
    }

    void
    testRefusalSites(FeatureBitset features)
    {
        testcase("A reference is refused as a MessageKey and as a channel PublicKey");
        using namespace jtx;
        using namespace std::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        fundAndPublish(env, alice);
        env.fund(XRP(10'000), bob);
        env.close();

        auto const reference = pqkey::reference(alice);
        PublicKey const referenceKey{makeSlice(reference)};

        auto jv = fset(bob, 0);
        jv[sfMessageKey] = strHex(reference);
        env(jv, Ter(telBAD_PUBLIC_KEY));
        env.close();
        BEAST_EXPECT(!env.le(bob)->isFieldPresent(sfMessageKey));

        env(paychan::create(bob, alice, XRP(100), 100s, referenceKey), Ter(temMALFORMED));
        env.close();

        auto const chan = paychan::channel(bob, alice, env.seq(bob));
        env(paychan::create(bob, alice, XRP(100), 100s, bob.pk()));
        env.close();
        env(paychan::claim(alice, chan, XRP(10), XRP(10), Slice(Blob(64).data(), 64), referenceKey),
            pqkey::Sig(alice),
            Ter(temMALFORMED));
    }

    void
    testSize(FeatureBitset features)
    {
        testcase("A Payment by reference is 1,292 bytes shorter than inline");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        fundAndPublish(env, alice);
        env.fund(XRP(10'000), bob);
        env.close();

        auto const size = [](JTx const& jt) {
            Serializer s;
            jt.stx->add(s);
            return s.size();
        };
        auto const seq = env.seq(alice);
        auto const inlineKey = env.jt(pay(alice, bob, XRP(1)), Seq(seq), Fee(drops(baseFee(env))));
        auto const byReference =
            env.jt(pay(alice, bob, XRP(1)), Seq(seq), Fee(drops(baseFee(env))), pqkey::Sig(alice));
        std::size_t const saved = size(inlineKey) - size(byReference);
        BEAST_EXPECTS(saved == 1'292, std::to_string(saved));

        env(byReference);
        env.close();
        env.require(Balance(bob, XRP(10'001)));
    }

    void
    testForgedSigners(FeatureBitset features)
    {
        testcase("A forged signature by reference in each signer field is refused");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol", KeyType::Dilithium};
        Account const forger{"forger", KeyType::Dilithium};
        fundAndPublish(env, carol);
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(signers(alice, 1, {{carol, 1}}));
        env.close();

        // carol's reference with forger's signature: preclaim verifies it against the view.
        auto const expectRefused = [&](JTx const& jt) {
            auto const ter = applyDirect(env, jt);
            BEAST_EXPECTS(ter == tefBAD_SIGNATURE, transToken(ter));
        };

        expectRefused(env.jt(
            noop(alice),
            pqkey::Msig({{.account = carol, .key = carol, .signedWith = forger}}),
            Fee(drops(baseFee(env) * 2))));

        auto const seq = env.seq(alice);
        expectRefused(env.jt(
            batch::outer(alice, seq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(carol, bob, XRP(2)), env.seq(carol)),
            pqkey::BatchSig(carol, carol).signedWith(forger)));

        expectRefused(env.jt(
            noop(alice),
            sponsor::As(carol, spfSponsorFee),
            pqkey::Sig(carol, &sfSponsorSignature).signedWith(forger),
            Fee(drops(baseFee(env)))));

        auto loanSet = loan::set(alice, UInt256{1}, Number{100});
        loanSet[sfCounterparty] = carol.human();
        expectRefused(env.jt(
            loanSet,
            pqkey::Sig(carol, &sfCounterpartySignature).signedWith(forger),
            Fee(drops(baseFee(env) * 2))));

        env.close();
        env.require(Balance(bob, XRP(10'000)));
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testSignChecksReference(FeatureBitset features)
    {
        testcase("sign verifies a signature by reference with the open ledger's key");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const sponsorAccount{"sponsor", KeyType::Dilithium};
        Account const forger{"forger", KeyType::Dilithium};
        fundAndPublish(env, sponsorAccount);
        env.fund(XRP(10'000), alice);
        env.close();

        // `sign` of a transaction of alice that already carries a sponsor signature by reference.
        auto const sign = [&](pqkey::Sig const& sponsorSig) {
            auto jt = env.jt(
                noop(alice),
                sponsor::As(sponsorAccount, spfSponsorFee),
                sponsorSig,
                Fee(drops(baseFee(env))));
            jt.jv.removeMember(sfTxnSignature.jsonName);
            json::Value params;
            params[jss::tx_json] = jt.jv;
            params[jss::secret] = alice.name();
            return env.rpc("json", "sign", to_string(params))[jss::result];
        };

        auto const good = sign(pqkey::Sig(sponsorAccount, &sfSponsorSignature));
        BEAST_EXPECTS(good[jss::status] == "success", to_string(good));

        auto const forged =
            sign(pqkey::Sig(sponsorAccount, &sfSponsorSignature).signedWith(forger));
        BEAST_EXPECTS(forged[jss::error_message] == "Invalid signature.", to_string(forged));
    }

public:
    void
    run() override
    {
        using namespace jtx;
        auto const all = testableAmendments();
        testPublish(all);
        testPublishWithKeySignature(all);
        testDuplicate(all);
        testDelete(all);
        testFee(all);
        testReserve(all);
        testDisabled(all);
        testMalformedKey(all);
        testWrongKeyID(all);
        testMultiSign(all);
        testBatchSigner(all);
        testBatchInnerKeySignature(all);
        testSponsor(all);
        testCounterparty(all);
        testDelegate(all);
        testNoKey(all);
        testAccountDelete(all);
        testRefusalSites(all);
        testSize(all);
        testForgedSigners(all);
        testSignChecksReference(all);
    }
};

BEAST_DEFINE_TESTSUITE(PQKeySet, app, xrpl);

}  // namespace xrpl::test
