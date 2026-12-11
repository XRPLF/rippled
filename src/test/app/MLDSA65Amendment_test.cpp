#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/rpc.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/tx/apply.h>

#include <string>
#include <unordered_set>

namespace xrpl::test {

// An account signs with an ML-DSA-65 key only while featureQuantumMLDSA65 is enabled, and the
// key RPCs make the key whatever the amendment.
class MLDSA65Amendment_test : public beast::unit_test::Suite
{
    static FeatureBitset
    features(bool mldsa65)
    {
        auto const all = jtx::testableAmendments();
        return mldsa65 ? all : all - featureQuantumMLDSA65;
    }

    void
    testPayment()
    {
        using namespace jtx;
        testcase("ML-DSA-65-signed Payment");
        for (bool const mldsa65 : {false, true})
        {
            Env env{*this, features(mldsa65)};
            Account const alice{"alice", KeyType::MLDSA65};
            Account const bob{"bob"};
            env.fund(XRP(1000), noripple(alice), bob);
            env.close();

            if (mldsa65)
            {
                env(pay(alice, bob, XRP(10)));
            }
            else
            {
                env(pay(alice, bob, XRP(10)),
                    Rpc("invalidTransaction", "fails local checks: Invalid signature."));
            }
            env.close();
            BEAST_EXPECT(env.balance(bob) == (mldsa65 ? XRP(1010) : XRP(1000)));
        }
    }

    void
    testMultiSign()
    {
        using namespace jtx;
        testcase("ML-DSA-65 multisign signer");
        for (bool const mldsa65 : {false, true})
        {
            Env env{*this, features(mldsa65)};
            Account const alice{"alice"};
            Account const carol{"carol", KeyType::MLDSA65};
            env.fund(XRP(1000), alice);
            env.close();
            env(signers(alice, 1, {{carol, 1}}));
            env.close();

            auto const seq = env.seq(alice);
            auto const fee = Fee(2 * env.current()->fees().base);
            if (mldsa65)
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
            BEAST_EXPECT(env.seq(alice) == (mldsa65 ? seq + 1 : seq));
        }
    }

    // A transaction refused because featureQuantumMLDSA65 is disabled is judged again once the
    // amendment is enabled: the same signed blob, submitted twice, applies the second time.
    void
    testSignatureVerdictAcrossActivation()
    {
        using namespace jtx;
        testcase("Signature verdict across activation");

        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::MLDSA65};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();

        auto const jt = env.jt(pay(alice, bob, XRP(10)));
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
        BEAST_EXPECT(env.balance(bob) == XRP(1000));

        env.enableFeature(featureQuantumMLDSA65);
        env.close();
        auto const applied = env.rpc("submit", blob)[jss::result];
        BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        env.close();
        BEAST_EXPECT(env.balance(bob) == XRP(1010));
    }

    // mldsa65GatesSignature is true only without the amendment and with an ML-DSA-65 signing key,
    // the account's or a multisigner's.
    void
    testGatesSignature()
    {
        using namespace jtx;
        testcase("mldsa65GatesSignature");

        Env env{*this, features(false)};
        Account const alice{"alice"};
        Account const mldsa{"mldsa", KeyType::MLDSA65};
        env.fund(XRP(1000), alice, noripple(mldsa));
        env.close();

        std::unordered_set<UInt256, beast::Uhash<>> const none;
        std::unordered_set<UInt256, beast::Uhash<>> const mldsa65Set{featureQuantumMLDSA65};
        Rules const off{none};
        Rules const on{mldsa65Set};

        auto const own = env.jt(noop(mldsa));
        auto const multi = env.jt(noop(alice), Msig(mldsa));
        auto const other = env.jt(noop(alice));
        if (!BEAST_EXPECT(own.stx && multi.stx && other.stx))
            return;
        BEAST_EXPECT(mldsa65GatesSignature(*own.stx, off));
        BEAST_EXPECT(mldsa65GatesSignature(*multi.stx, off));
        BEAST_EXPECT(!mldsa65GatesSignature(*other.stx, off));
        BEAST_EXPECT(!mldsa65GatesSignature(*own.stx, on));
        BEAST_EXPECT(pq::hasPostQuantumSignature(*own.stx));
    }

    // wallet_propose makes an ML-DSA-65 key from a seed, and sign signs with the same key: the
    // signed Payment has a 1952-byte SigningPubKey and a 3309-byte TxnSignature. Signing is
    // outside consensus, so both work without the amendment; the signed blob applies with it.
    void
    testWalletProposeAndSign()
    {
        using namespace jtx;
        testcase("wallet_propose and sign with key_type ml-dsa-65");

        Env env{*this, features(false)};
        auto const call = [&env](std::string const& method, json::Value const& params) {
            return env.rpc("json", method, to_string(params))[jss::result];
        };
        std::string const seed = "sp6JdwovBCsiwnMhXuvZGZtPUoGVj";

        json::Value propose;
        propose[jss::seed] = seed;
        propose[jss::key_type] = "ml-dsa-65";
        auto const wallet = call("wallet_propose", propose);
        BEAST_EXPECTS(!wallet.isMember(jss::error), wallet.toStyledString());
        BEAST_EXPECTS(wallet[jss::key_type] == "ml-dsa-65", wallet.toStyledString());
        BEAST_EXPECT(wallet[jss::master_seed] == seed);
        auto const publicKeyHex = wallet[jss::public_key_hex].asString();
        BEAST_EXPECTS(publicKeyHex.size() == 2 * 1952, std::to_string(publicKeyHex.size()));
        auto const publicKey =
            parseBase58<PublicKey>(TokenType::AccountPublic, wallet[jss::public_key].asString());
        if (!BEAST_EXPECT(publicKey))
            return;
        // clang-tidy does not see that BEAST_EXPECT checks `publicKey`
        // NOLINTBEGIN(bugprone-unchecked-optional-access)
        BEAST_EXPECT(publicKeyType(*publicKey) == KeyType::MLDSA65);
        BEAST_EXPECT(strHex(*publicKey) == publicKeyHex);
        auto const accountID = calcAccountID(*publicKey);
        // NOLINTEND(bugprone-unchecked-optional-access)
        BEAST_EXPECT(wallet[jss::account_id] == toBase58(accountID));

        Account const funded{"funded", accountID};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(funded), bob);
        env.close();

        json::Value signing;
        signing[jss::key_type] = "ml-dsa-65";
        signing[jss::seed] = seed;
        signing[jss::tx_json] = pay(funded, bob, XRP(10));
        auto const signedTx = call("sign", signing);
        BEAST_EXPECTS(!signedTx.isMember(jss::error), signedTx.toStyledString());
        BEAST_EXPECT(signedTx[jss::tx_json][jss::SigningPubKey] == publicKeyHex);
        auto const signature = signedTx[jss::tx_json][jss::TxnSignature].asString();
        BEAST_EXPECTS(signature.size() == 2 * 3309, std::to_string(signature.size()));

        json::Value submit;
        submit[jss::tx_blob] = signedTx[jss::tx_blob];
        auto const refused = call("submit", submit);
        BEAST_EXPECTS(refused[jss::error] == "invalidTransaction", refused.toStyledString());
        env.close();
        BEAST_EXPECT(env.balance(bob) == XRP(1000));

        env.enableFeature(featureQuantumMLDSA65);
        env.close();
        auto const applied = call("submit", submit);
        BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        env.close();
        BEAST_EXPECT(env.balance(bob) == XRP(1010));
    }

public:
    void
    run() override
    {
        testPayment();
        testMultiSign();
        testSignatureVerdictAcrossActivation();
        testGatesSignature();
        testWalletProposeAndSign();
    }
};

BEAST_DEFINE_TESTSUITE(MLDSA65Amendment, app, xrpl);

}  // namespace xrpl::test
