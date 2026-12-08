#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/paychan.h>
#include <test/jtx/rpc.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PayChan.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/transactors/account/SetRegularKey.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

// Every ledger path that accepts a SHRINCS key accepts it only while featureQuantumShrincs is
// enabled.
class ShrincsAmendment_test : public beast::unit_test::Suite
{
    // The size of every signature xrpld makes with a SHRINCS key.
    static constexpr std::size_t kStatelessSignatureSize =
        PublicKey::kShrincsStatelessSignatureSize;

    // Exposes Transactor's protected signer checks.
    struct SignerChecks : Transactor
    {
        using Transactor::checkMultiSign;
        using Transactor::checkSign;
    };

    static FeatureBitset
    features(bool shrincs)
    {
        auto const all = jtx::testableAmendments();
        return shrincs ? all : all - featureQuantumShrincs;
    }

    void
    testPayment()
    {
        using namespace jtx;
        testcase("SHRINCS-signed Payment");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const alice{"alice", KeyType::Shrincs};
            Account const bob{"bob"};
            env.fund(XRP(1000), noripple(alice), bob);
            env.close();

            if (shrincs)
            {
                env(pay(alice, bob, XRP(10)));
            }
            else
            {
                env(pay(alice, bob, XRP(10)),
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.balance(bob) == (shrincs ? XRP(1010) : XRP(1000)));
        }
    }

    void
    testMultiSign()
    {
        using namespace jtx;
        testcase("SHRINCS multisign signer");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const alice{"alice"};
            Account const carol{"carol", KeyType::Shrincs};
            env.fund(XRP(1000), alice);
            env.close();
            env(signers(alice, 1, {{carol, 1}}));
            env.close();

            auto const seq = env.seq(alice);
            auto const fee = Fee(2 * env.current()->fees().base);
            if (shrincs)
            {
                env(noop(alice), Msig(carol), fee);
            }
            else
            {
                env(noop(alice),
                    Msig(carol),
                    fee,
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.seq(alice) == (shrincs ? seq + 1 : seq));
        }
    }

    void
    testBatchSigner()
    {
        using namespace jtx;
        testcase("SHRINCS batch signer");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const alice{"alice"};
            Account const bob{"bob"};
            Account const carol{"carol", KeyType::Shrincs};
            env.fund(XRP(1000), alice, bob, noripple(carol));
            env.close();

            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            auto const seq = env.seq(alice);
            env(batch::outer(alice, seq, batchFee, tfAllOrNothing),
                batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
                batch::Inner(pay(carol, bob, XRP(1)), env.seq(carol)),
                batch::Sig(carol),
                Ter(std::ignore));
            env.close();
            BEAST_EXPECT(env.balance(bob) == (shrincs ? XRP(1002) : XRP(1000)));
        }
    }

    void
    testPayChanCreate()
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        testcase("PaymentChannelCreate with a SHRINCS PublicKey");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(1000), alice, bob);
            env.close();

            auto const keys = randomKeyPair(KeyType::Shrincs);
            auto const seq = env.seq(alice);
            env(paychan::create(alice, bob, XRP(100), 100s, keys.first),
                Ter(shrincs ? TER{tesSUCCESS} : TER{temMALFORMED}));
            env.close();
            auto const chan =
                env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(seq)));
            BEAST_EXPECT(static_cast<bool>(chan) == shrincs);
        }
    }

    void
    testPayChanClaim()
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        testcase("PaymentChannelClaim signed by a SHRINCS key");

        Env env{*this, features(true)};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(1000), alice, bob);
        env.close();

        auto const keys = randomKeyPair(KeyType::Shrincs);
        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        env(paychan::create(alice, bob, XRP(100), 100s, keys.first));
        env.close();

        auto const claim = [&](STAmount const& amount) {
            Serializer msg;
            serializePayChanAuthorization(msg, chan, amount.xrp());
            auto const sig = sign(keys.first, keys.second, msg.slice());
            return paychan::claim(bob, chan, amount, amount, Slice(sig), keys.first);
        };
        auto const channelBalance = [&] {
            auto const sle = env.le(Keylet{ltPAYCHAN, chan});
            return sle ? (*sle)[sfBalance] : STAmount{};
        };

        env.disableFeature(featureQuantumShrincs);
        env.close();
        env(claim(XRP(10)), Ter(temMALFORMED));
        env.close();
        BEAST_EXPECT(channelBalance() == XRP(0));

        env.enableFeature(featureQuantumShrincs);
        env.close();
        env(claim(XRP(20)));
        env.close();
        BEAST_EXPECT(channelBalance() == XRP(20));
    }

    void
    testMessageKey()
    {
        using namespace jtx;
        testcase("AccountSet with a SHRINCS MessageKey");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const alice{"alice"};
            env.fund(XRP(1000), alice);
            env.close();

            auto const key = randomKeyPair(KeyType::Shrincs).first;
            auto jv = noop(alice);
            jv[sfMessageKey.jsonName] = strHex(key.slice());
            env(jv, Ter(shrincs ? TER{tesSUCCESS} : TER{telBAD_PUBLIC_KEY}));
            env.close();
            auto const sle = env.le(alice);
            BEAST_EXPECT(sle && sle->isFieldPresent(sfMessageKey) == shrincs);
        }
    }

    void
    testSetRegularKeyFee()
    {
        using namespace jtx;
        testcase("SetRegularKey fee for a SHRINCS master key");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const alice{"alice", KeyType::Shrincs};
            env.fund(XRP(1000), noripple(alice));
            env.close();

            STTx const tx(ttREGULAR_KEY_SET, [&alice](auto& obj) {
                obj.setAccountID(sfAccount, alice.id());
                obj.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
                obj.setFieldU32(sfSequence, 1);
                obj.setFieldVL(sfSigningPubKey, alice.pk().slice());
            });
            auto const fee = SetRegularKey::calculateBaseFee(*env.current(), tx);
            if (shrincs)
            {
                BEAST_EXPECT(fee == XRPAmount{0});
            }
            else
            {
                BEAST_EXPECT(fee == Transactor::calculateBaseFee(*env.current(), tx));
            }
        }
    }

    void
    testSTTxCheckSign()
    {
        testcase("STTx::checkSign of a SHRINCS signature");
        auto const keys = randomKeyPair(KeyType::Shrincs);
        STTx tx(ttACCOUNT_SET, [&keys](auto& obj) {
            obj.setAccountID(sfAccount, calcAccountID(keys.first));
            obj.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
            obj.setFieldU32(sfSequence, 1);
            obj.setFieldVL(sfSigningPubKey, keys.first.slice());
        });
        tx.sign(keys.first, keys.second);

        std::unordered_set<uint256, beast::Uhash<>> const none;
        std::unordered_set<uint256, beast::Uhash<>> const shrincsRules{featureQuantumShrincs};
        BEAST_EXPECT(!tx.checkSign(Rules{none}));
        BEAST_EXPECT(tx.checkSign(Rules{shrincsRules}));
    }

    void
    testTransactorSignerChecks()
    {
        using namespace jtx;
        testcase("Transactor signer checks of a SHRINCS key");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const alice{"alice", KeyType::Shrincs};
            Account const bob{"bob"};
            Account const carol{"carol", KeyType::Shrincs};
            env.fund(XRP(1000), noripple(alice), bob, noripple(carol));
            env.close();
            env(signers(bob, 1, {{carol, 1}}));
            env.close();

            // alice signs with her SHRINCS master key
            STTx const single(ttACCOUNT_SET, [&alice](auto& obj) {
                obj.setAccountID(sfAccount, alice.id());
                obj.setFieldAmount(sfFee, STAmount{XRPAmount{10}});
                obj.setFieldU32(sfSequence, 1);
                obj.setFieldVL(sfSigningPubKey, alice.pk().slice());
            });
            auto const singleResult = SignerChecks::checkSign(
                *env.current(), TapNone, std::nullopt, alice.id(), single, env.journal);
            BEAST_EXPECT(shrincs ? singleResult == tesSUCCESS : singleResult == tefBAD_AUTH);

            // carol multisigns for bob with her SHRINCS master key
            STObject signer(sfSigner);
            signer.setAccountID(sfAccount, carol.id());
            signer.setFieldVL(sfSigningPubKey, carol.pk().slice());
            signer.setFieldVL(sfTxnSignature, Blob{0x01});
            STArray signerArray(sfSigners, 1);
            signerArray.push_back(std::move(signer));
            STTx const multi(ttACCOUNT_SET, [&bob, &signerArray](auto& obj) {
                obj.setAccountID(sfAccount, bob.id());
                obj.setFieldAmount(sfFee, STAmount{XRPAmount{20}});
                obj.setFieldU32(sfSequence, 1);
                obj.setFieldVL(sfSigningPubKey, Slice{});
                obj.setFieldArray(sfSigners, signerArray);
            });
            auto const multiResult =
                SignerChecks::checkMultiSign(*env.current(), TapNone, bob.id(), multi, env.journal);
            BEAST_EXPECT(shrincs ? multiResult == tesSUCCESS : multiResult == tefBAD_SIGNATURE);
        }
    }

    void
    testLoanSetCounterparty()
    {
        using namespace jtx;
        testcase("LoanSet counterparty with a SHRINCS key");
        for (bool const shrincs : {false, true})
        {
            Env env{*this, features(shrincs)};
            Account const lender{"lender"};
            Account const borrower{"borrower", KeyType::Shrincs};
            env.fund(XRP(1000), lender, noripple(borrower));
            env.close();

            // preflight runs the key check; the submit RPC's signature check would refuse first
            auto const jt = env.jt(
                loan::set(lender, UInt256{1}, Number{100}), Sig(sfCounterpartySignature, borrower));
            if (!BEAST_EXPECT(jt.stx))
                continue;
            auto const result =
                preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal);
            BEAST_EXPECTS((result.ter == temBAD_SIGNATURE) != shrincs, transToken(result.ter));
        }
    }

    // Submits `jt` with featureQuantumShrincs disabled, then enables the amendment and submits the
    // same signed blob again: the first submit is refused and the second applies.
    void
    submitAcrossActivation(jtx::Env& env, jtx::JTx const& jt)
    {
        if (!BEAST_EXPECT(jt.stx))
            return;
        Serializer s;
        jt.stx->add(s);
        auto const blob = strHex(s.slice());

        auto const refused = env.rpc("submit", blob)[jss::result];
        BEAST_EXPECTS(refused[jss::error] == "invalidTransaction", refused.toStyledString());
        BEAST_EXPECTS(
            refused[jss::error_exception].asString().starts_with(
                "fails local checks: Invalid signature"),
            refused.toStyledString());
        env.close();

        env.enableFeature(featureQuantumShrincs);
        env.close();
        auto const applied = env.rpc("submit", blob)[jss::result];
        BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        env.close();
    }

    void
    testSignatureVerdictAcrossActivation()
    {
        using namespace jtx;
        testcase("Signature verdict across activation");

        // A transaction refused because featureQuantumShrincs is disabled is judged again once the
        // amendment is enabled: the same signed blob, submitted twice, applies the second time.
        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::Shrincs};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();

        submitAcrossActivation(env, env.jt(pay(alice, bob, XRP(10))));
        BEAST_EXPECT(env.balance(bob) == XRP(1010));
    }

    void
    testSignBeforeActivation()
    {
        using namespace jtx;
        testcase("sign, sign_for and submit with a SHRINCS key before activation");

        // Signing is outside consensus: sign, sign_for and submit return a SHRINCS signature
        // whether or not featureQuantumShrincs is enabled, and the signed blobs apply once it is.
        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::Shrincs};
        Account const bob{"bob"};
        Account const carol{"carol", KeyType::Shrincs};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();
        env(signers(bob, 1, {{carol, 1}}));
        env.close();

        auto const call = [&env](std::string const& method, json::Value const& params) {
            return env.rpc("json", method, to_string(params))[jss::result];
        };

        json::Value single;
        single[jss::key_type] = "shrincs";
        single[jss::passphrase] = "alice";
        single[jss::tx_json] = pay(alice, bob, XRP(10));
        json::Value const signedTx = call("sign", single);
        BEAST_EXPECTS(!signedTx.isMember(jss::error), signedTx.toStyledString());
        BEAST_EXPECT(signedTx[jss::tx_json][jss::SigningPubKey] == strHex(alice.pk()));
        // xrpld signs only on the stateless path.
        BEAST_EXPECT(
            signedTx[jss::tx_json][jss::TxnSignature].asString().size() ==
            2 * kStatelessSignatureSize);

        // submit with a passphrase signs too; the server then refuses the signature.
        auto const submitted = call("submit", single);
        BEAST_EXPECTS(!submitted.isMember(jss::error), submitted.toStyledString());
        BEAST_EXPECTS(
            submitted[jss::engine_result] == "temBAD_SIGNATURE", submitted.toStyledString());
        BEAST_EXPECT(submitted[jss::tx_json][jss::SigningPubKey] == strHex(alice.pk()));

        json::Value multi;
        multi[jss::account] = carol.human();
        multi[jss::key_type] = "shrincs";
        multi[jss::passphrase] = "carol";
        multi[jss::tx_json] = noop(bob);
        multi[jss::tx_json][jss::Sequence] = env.seq(bob);
        multi[jss::tx_json][jss::Fee] = (2 * env.current()->fees().base).jsonClipped();
        multi[jss::tx_json][jss::SigningPubKey] = "";
        json::Value const signedFor = call("sign_for", multi);
        BEAST_EXPECTS(!signedFor.isMember(jss::error), signedFor.toStyledString());
        BEAST_EXPECT(
            signedFor[jss::tx_json][jss::Signers][0u][jss::Signer][jss::SigningPubKey] ==
            strHex(carol.pk()));

        env.enableFeature(featureQuantumShrincs);
        env.close();
        auto const bobSeq = env.seq(bob);
        STAmount const bobBalance = env.balance(bob).value();
        auto const multiFee = 2 * env.current()->fees().base;
        for (json::Value const* result : {&signedTx, &signedFor})
        {
            json::Value submit;
            submit[jss::tx_blob] = (*result)[jss::tx_blob];
            auto const applied = call("submit", submit);
            BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        }
        env.close();
        BEAST_EXPECT(env.balance(bob).value() == bobBalance + XRP(10) - drops(multiFee));
        BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
    }

    void
    testMultiSignVerdictAcrossActivation()
    {
        using namespace jtx;
        testcase("Multisigned verdict across activation");

        // The same for a transaction whose only SHRINCS key is a multisigner's.
        Env env{*this, features(false)};
        Account const alice{"alice"};
        Account const carol{"carol", KeyType::Shrincs};
        env.fund(XRP(1000), alice);
        env.close();
        env(signers(alice, 1, {{carol, 1}}));
        env.close();

        auto const seq = env.seq(alice);
        submitAcrossActivation(
            env, env.jt(noop(alice), Msig(carol), Fee(2 * env.current()->fees().base)));
        BEAST_EXPECT(env.seq(alice) == seq + 1);
    }

    void
    testShrincsGatesSignature()
    {
        using namespace jtx;
        testcase("shrincsGatesSignature reads every signature object");

        Env env{*this, features(false)};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const sponsorAccount{"sponsor"};
        Account const shr{"shr", KeyType::Shrincs};
        env.fund(XRP(1000), alice, bob, sponsorAccount, noripple(shr));
        env.close();

        std::unordered_set<UInt256, beast::Uhash<>> const none;
        std::unordered_set<UInt256, beast::Uhash<>> const shrincsSet{featureQuantumShrincs};
        Rules const off{none};
        Rules const on{shrincsSet};
        auto const gated = [&off](JTx const& jt) {
            return jt.stx && shrincsGatesSignature(*jt.stx, off);
        };

        // A SHRINCS key in each signature object, and in the Signers of each.
        BEAST_EXPECT(gated(env.jt(noop(shr))));
        BEAST_EXPECT(gated(env.jt(noop(alice), Msig(shr))));
        BEAST_EXPECT(gated(
            env.jt(loan::set(alice, UInt256{1}, Number{100}), Sig(sfCounterpartySignature, shr))));
        BEAST_EXPECT(gated(
            env.jt(loan::set(alice, UInt256{1}, Number{100}), Msig(sfCounterpartySignature, shr))));
        BEAST_EXPECT(gated(
            env.jt(noop(alice), sponsor::As(shr, spfSponsorFee), Sig(sfSponsorSignature, shr))));
        BEAST_EXPECT(gated(env.jt(
            noop(alice),
            sponsor::As(sponsorAccount, spfSponsorFee),
            Msig(sfSponsorSignature, shr))));

        auto const batchFee = batch::calcBatchFee(env, 1, 2);
        auto const seq = env.seq(alice);
        BEAST_EXPECT(gated(env.jt(
            batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(shr, bob, XRP(1)), env.seq(shr)),
            batch::Sig(shr))));
        BEAST_EXPECT(gated(env.jt(
            batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(bob, alice, XRP(1)), env.seq(bob)),
            batch::Msig(bob, {shr}))));

        // No SHRINCS key, or featureQuantumShrincs enabled.
        BEAST_EXPECT(!gated(env.jt(noop(alice))));
        auto const shrTx = env.jt(noop(shr));
        BEAST_EXPECT(shrTx.stx && !shrincsGatesSignature(*shrTx.stx, on));
    }

    using Presets = std::unordered_set<UInt256, beast::Uhash<>>;
    using KeyPair = std::pair<PublicKey, SecretKey>;

    // The serialized manifest of master key `master` over signing key `signing`.
    static std::string
    makeManifestString(KeyPair const& master, KeyPair const& signing, std::uint32_t seq)
    {
        auto const masterType = publicKeyType(master.first);
        auto const signingType = publicKeyType(signing.first);
        if (!masterType || !signingType)
            Throw<std::invalid_argument>("makeManifestString: unknown key type");

        STObject st(sfGeneric);
        st[sfSequence] = seq;
        st[sfPublicKey] = master.first;
        st[sfSigningPubKey] = signing.first;
        sign(st, HashPrefix::Manifest, *signingType, signing.second);
        sign(st, HashPrefix::Manifest, *masterType, master.second, sfMasterSignature);
        Serializer s;
        st.add(s);
        return std::string(static_cast<char const*>(s.data()), s.size());
    }

    // The key gates read Quantum, QuantumFalcon and QuantumShrincs: each of the eight states of the
    // three takes a SHRINCS key only with QuantumShrincs, a Falcon key only with QuantumFalcon, a
    // Dilithium key only with Quantum, and a secp256k1 key in every state.
    void
    testEightStates()
    {
        struct Key
        {
            char const* what;
            KeyType type;
            KeyPair keys;
            std::string manifest;
        };
        std::vector<Key> keys;
        for (auto const& [what, type] : {
                 std::pair{"secp256k1", KeyType::Secp256k1},
                 std::pair{"Dilithium", KeyType::Dilithium},
                 std::pair{"Falcon", KeyType::Falcon},
                 std::pair{"SHRINCS", KeyType::Shrincs},
             })
        {
            auto const master = randomKeyPair(type);
            keys.push_back(
                Key{.what = what,
                    .type = type,
                    .keys = master,
                    .manifest = makeManifestString(master, randomKeyPair(type), 1)});
        }

        // Outside consensus no rules are known, and a SHRINCS key is refused.
        BEAST_EXPECT(!enabledPublicKeyType(keys[3].keys.first.slice()));

        for (bool const quantum : {false, true})
        {
            for (bool const falcon : {false, true})
            {
                for (bool const shrincs : {false, true})
                {
                    testcase << "Key gates, Quantum " << quantum << ", QuantumFalcon " << falcon
                             << ", QuantumShrincs " << shrincs;
                    Presets presets;
                    if (quantum)
                        presets.insert(featureQuantum);
                    if (falcon)
                        presets.insert(featureQuantumFalcon);
                    if (shrincs)
                        presets.insert(featureQuantumShrincs);
                    Rules const rules{presets};

                    for (auto const& [what, type, keyPair, manifestString] : keys)
                    {
                        bool const expected = type == KeyType::Dilithium ? quantum
                            : type == KeyType::Falcon                    ? falcon
                            : type == KeyType::Shrincs                   ? shrincs
                                                                         : true;
                        auto const slice = keyPair.first.slice();
                        BEAST_EXPECTS(
                            enabledPublicKeyType(slice, rules).has_value() == expected, what);
                        BEAST_EXPECTS(validatorMasterKeyEnabled(slice, rules) == expected, what);
                        BEAST_EXPECTS(
                            validatorMasterKeyEnabled(
                                slice, quantum, false, falcon, shrincs, false) == expected,
                            what);
                        auto const m = deserializeManifest(manifestString);
                        if (!BEAST_EXPECTS(m && m->verify(), what))
                            continue;
                        BEAST_EXPECTS(
                            manifestKeysEnabled(*m, quantum, false, falcon, shrincs, false) ==
                                expected,
                            what);
                    }
                }
            }
        }
    }

    // A SHRINCS validator listed with its SHRINCS manifest, about 11.7 KB: the list keeps the key
    // and the manifest with QuantumShrincs and drops both without it, though Quantum and
    // QuantumFalcon are enabled. A later updateTrusted round with QuantumShrincs keeps the key in
    // the publisher's list when it parses the stored list again.
    void
    testListedValidator()
    {
        jtx::Env env{*this};
        auto const publisher = randomKeyPair(KeyType::Secp256k1);
        auto const publisherSigning = randomKeyPair(KeyType::Secp256k1);
        auto const validator = randomKeyPair(KeyType::Shrincs);
        auto const signing = randomKeyPair(KeyType::Shrincs);
        auto const validatorManifest = makeManifestString(validator, signing, 1);
        BEAST_EXPECTS(
            validatorManifest.size() > kMaxDilithiumManifestBytes,
            std::to_string(validatorManifest.size()));
        BEAST_EXPECTS(
            validatorManifest.size() <= kMaxShrincsManifestBytes,
            std::to_string(validatorManifest.size()));

        auto const now = env.timeKeeper().now();
        using namespace std::chrono_literals;
        std::string const data = R"({"sequence":1,"effective":)" +
            std::to_string(now.time_since_epoch().count()) +
            ",\"expiration\":" + std::to_string((now + 365 * 24h).time_since_epoch().count()) +
            R"(,"validators":[{"validation_public_key":")" + strHex(validator.first) +
            R"(","manifest":")" + base64Encode(validatorManifest) + "\"}]}";
        auto const listManifest = base64Encode(makeManifestString(publisher, publisherSigning, 1));
        auto const blob = base64Encode(data);
        auto const signature =
            strHex(sign(publisherSigning.first, publisherSigning.second, makeSlice(data)));

        for (bool const shrincs : {false, true})
        {
            testcase << "ValidatorList, a listed SHRINCS validator "
                     << (shrincs ? "with" : "without") << " QuantumShrincs";
            Presets presets{featureQuantum, featureQuantumFalcon};
            if (shrincs)
                presets.insert(featureQuantumShrincs);

            ManifestCache manifests;
            ValidatorList validators{
                manifests,
                manifests,
                env.timeKeeper(),
                env.app().config().legacy("database_path"),
                env.journal};
            BEAST_EXPECT(validators.load({}, {}, {strHex(publisher.first)}));
            auto const disposition =
                validators
                    .applyLists(
                        Rules{presets},
                        listManifest,
                        1,
                        {{.blob = blob, .signature = signature, .manifest = {}}},
                        "test://shrincs")
                    .bestDisposition();
            BEAST_EXPECTS(disposition == ListDisposition::Accepted, to_string(disposition));
            BEAST_EXPECT(validators.listed(validator.first) == shrincs);
            BEAST_EXPECT((manifests.getSigningKey(validator.first) == signing.first) == shrincs);
            if (!shrincs)
                continue;

            // The first round with Quantum, QuantumUOV and QuantumFalcon parses the stored list
            // again.
            std::ignore = validators.updateTrusted(
                {},
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter(),
                true,
                true,
                true,
                true);
            BEAST_EXPECT(validators.listed(validator.first));
            BEAST_EXPECT(validators.trusted(validator.first));
            auto const lists = validators.getJson()[jss::publisher_lists];
            BEAST_EXPECTS(
                lists.size() == 1 && lists[0u][jss::list].size() == 1 &&
                    lists[0u][jss::list][0u] == toNodePublicText(validator.first),
                lists.toStyledString());
        }
    }

    void
    testChannelAuthorize()
    {
        using namespace jtx;
        testcase("channel_authorize RPC with key_type shrincs");

        Env env{*this, features(true)};
        Account const alice{"alice", KeyType::Shrincs};
        Account const bob{"bob"};
        auto const chan = to_string(paychan::channel(alice, bob, 1));

        auto const rs = env.rpc("channel_authorize", "alice", "shrincs", chan, "1000");
        auto const sig = rs[jss::result][jss::signature].asString();
        BEAST_EXPECTS(sig.size() == 2 * kStatelessSignatureSize, rs.toStyledString());

        auto const pkHex = strHex(alice.pk());
        auto const rv = env.rpc("channel_verify", pkHex, chan, "1000", sig);
        BEAST_EXPECTS(rv[jss::result][jss::signature_verified].asBool(), rv.toStyledString());
        auto const rvOther = env.rpc("channel_verify", pkHex, chan, "1001", sig);
        BEAST_EXPECT(!rvOther[jss::result][jss::signature_verified].asBool());
    }

public:
    void
    run() override
    {
        testPayment();
        testMultiSign();
        testBatchSigner();
        testPayChanCreate();
        testPayChanClaim();
        testMessageKey();
        testSetRegularKeyFee();
        testSTTxCheckSign();
        testTransactorSignerChecks();
        testLoanSetCounterparty();
        testSignatureVerdictAcrossActivation();
        testMultiSignVerdictAcrossActivation();
        testSignBeforeActivation();
        testShrincsGatesSignature();
        testEightStates();
        testListedValidator();
        testChannelAuthorize();
    }
};

BEAST_DEFINE_TESTSUITE(ShrincsAmendment, app, xrpl);

}  // namespace xrpl::test
