#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/credentials.h>
#include <test/jtx/deposit.h>
#include <test/jtx/escrow.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace xrpl::test {

// Batch inner transactions that touch other amendments: Credentials with
// DepositPreauth, TokenEscrow, and Single Asset Vault. Batch_test covers the
// batch modes with mostly XRP and trust line transactions; these cases check
// atomicity, rollback, sequence consumption, fee handling, and amendment
// gating when the inner transactions come from those other amendments.
class BatchCrossAmendment_test : public beast::unit_test::Suite
{
    static constexpr std::string_view kCredType = "KYC";
    static constexpr std::string_view kOtherCredType = "AML";

    // Attach a single CredentialIDs entry to a transaction JSON.
    static json::Value
    withCredential(json::Value jv, Keylet const& cred)
    {
        auto& arr = (jv[sfCredentialIDs.jsonName] = json::ValueType::Array);
        arr.append(strHex(cred.key));
        return jv;
    }

    // Ledger time offset as a NetClock seconds count for Finish/CancelAfter.
    static std::uint32_t
    toNetClock(jtx::Env& env, std::chrono::seconds offset)
    {
        return static_cast<std::uint32_t>((env.now() + offset).time_since_epoch().count());
    }

    static bool
    isAccepted(jtx::Env& env, Keylet const& cred)
    {
        auto const sle = env.le(cred);
        return sle && ((sle->getFlags() & lsfAccepted) != 0u);
    }

    // Credential onboarding (create, accept) followed by a deposit-authorized
    // payment, all inside one tfAllOrNothing Batch. When the payment fails
    // because the destination preauthorized a different credential type, the
    // credential creation and acceptance must roll back too.
    void
    testCredentialOnboardingAllOrNothing(FeatureBitset features)
    {
        testcase("credential onboarding all or nothing");
        using namespace test::jtx;

        for (bool const preauthMatches : {true, false})
        {
            Env env{*this, features};
            Account const issuer{"issuer"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), issuer, alice, bob);
            env.close();

            env(fset(bob, asfDepositAuth));
            env.close();
            std::string const preauthType{preauthMatches ? kCredType : kOtherCredType};
            env(deposit::authCredentials(bob, {{.issuer = issuer, .credType = preauthType}}));
            env.close();

            auto const credKeylet = credentials::keylet(alice, issuer, kCredType);
            auto const preIssuer = env.balance(issuer);
            auto const preAlice = env.balance(alice);
            auto const preBob = env.balance(bob);
            auto const issuerSeq = env.seq(issuer);
            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 1, 3);

            env(batch::outer(issuer, issuerSeq, batchFee, tfAllOrNothing),
                batch::Inner(credentials::create(alice, issuer, kCredType), issuerSeq + 1),
                batch::Inner(credentials::accept(alice, issuer, kCredType), aliceSeq),
                batch::Inner(withCredential(pay(alice, bob, XRP(100)), credKeylet), aliceSeq + 1),
                batch::Sig(alice));
            env.close();

            // The outer fee is always charged to the outer account.
            if (preauthMatches)
            {
                BEAST_EXPECT(isAccepted(env, credKeylet));
                BEAST_EXPECT(env.balance(issuer) == preIssuer - batchFee);
                BEAST_EXPECT(env.balance(alice) == preAlice - XRP(100));
                BEAST_EXPECT(env.balance(bob) == preBob + XRP(100));
                BEAST_EXPECT(env.seq(issuer) == issuerSeq + 2);
                BEAST_EXPECT(env.seq(alice) == aliceSeq + 2);
                BEAST_EXPECT(ownerCount(env, alice) == 1);
            }
            else
            {
                BEAST_EXPECT(!env.le(credKeylet));
                BEAST_EXPECT(env.balance(issuer) == preIssuer - batchFee);
                BEAST_EXPECT(env.balance(alice) == preAlice);
                BEAST_EXPECT(env.balance(bob) == preBob);
                BEAST_EXPECT(env.seq(issuer) == issuerSeq + 1);
                BEAST_EXPECT(env.seq(alice) == aliceSeq);
                BEAST_EXPECT(ownerCount(env, alice) == 0);
                BEAST_EXPECT(ownerCount(env, issuer) == 0);
            }
        }
    }

    // An inner payment that presents an expired credential returns tecEXPIRED.
    // A standalone transaction with that result still deletes the expired
    // credential. Inside a Batch, the deletion must persist under
    // tfIndependent (the tec inner is applied) and must be discarded under
    // tfAllOrNothing (the whole batch is rolled back).
    void
    testExpiredCredentialCleanup(FeatureBitset features)
    {
        using namespace test::jtx;

        for (std::uint32_t const mode : {tfIndependent, tfAllOrNothing})
        {
            bool const independent = mode == tfIndependent;
            testcase << "expired credential cleanup: "
                     << (independent ? "independent" : "all or nothing");

            Env env{*this, features};
            Account const issuer{"issuer"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            Account const carol{"carol"};
            env.fund(XRP(10'000), issuer, alice, bob, carol);
            env.close();

            auto jv = credentials::create(alice, issuer, kCredType);
            std::uint32_t const expiry =
                env.current()->header().parentCloseTime.time_since_epoch().count() + 50;
            jv[sfExpiration.jsonName] = expiry;
            env(jv);
            env.close();
            env(credentials::accept(alice, issuer, kCredType));
            env.close();

            env(fset(bob, asfDepositAuth));
            env.close();
            env(deposit::authCredentials(
                bob, {{.issuer = issuer, .credType = std::string{kCredType}}}));
            env.close();

            // Let the credential expire. It stays in the ledger until touched.
            for (int i = 0; i < 8; ++i)
                env.close();
            auto const credKeylet = credentials::keylet(alice, issuer, kCredType);
            BEAST_EXPECT(isAccepted(env, credKeylet));
            BEAST_EXPECT(
                env.current()->header().parentCloseTime.time_since_epoch().count() > expiry);

            auto const preAlice = env.balance(alice);
            auto const preBob = env.balance(bob);
            auto const preCarol = env.balance(carol);
            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);

            env(batch::outer(alice, aliceSeq, batchFee, mode),
                batch::Inner(withCredential(pay(alice, bob, XRP(100)), credKeylet), aliceSeq + 1),
                batch::Inner(pay(alice, carol, XRP(1)), aliceSeq + 2));
            env.close();

            BEAST_EXPECT(env.balance(bob) == preBob);
            if (independent)
            {
                BEAST_EXPECT(!env.le(credKeylet));
                BEAST_EXPECT(ownerCount(env, alice) == 0);
                BEAST_EXPECT(env.balance(carol) == preCarol + XRP(1));
                BEAST_EXPECT(env.balance(alice) == preAlice - batchFee - XRP(1));
                BEAST_EXPECT(env.seq(alice) == aliceSeq + 3);
            }
            else
            {
                BEAST_EXPECT(isAccepted(env, credKeylet));
                BEAST_EXPECT(ownerCount(env, alice) == 1);
                BEAST_EXPECT(env.balance(carol) == preCarol);
                BEAST_EXPECT(env.balance(alice) == preAlice - batchFee);
                BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);
            }
        }
    }

    // TokenEscrow creation inside a tfUntilFailure Batch. The first IOU escrow
    // succeeds, the second exceeds the holder balance and fails, and the third
    // inner transaction must never be applied.
    void
    testTokenEscrowUntilFailure(FeatureBitset features)
    {
        testcase("token escrow until failure");
        using namespace test::jtx;
        using namespace std::chrono_literals;

        Env env{*this, features};
        Account const gw{"gateway"};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const usd = gw["USD"];
        env.fund(XRP(10'000), gw, alice, bob);
        env.close();
        env(fset(gw, asfAllowTrustLineLocking));
        env.close();
        env.trust(usd(100'000), alice, bob);
        env.close();
        env(pay(gw, alice, usd(5'000)));
        env.close();

        auto const tokenEscrow = [&](STAmount const& amount) {
            auto jv = escrow::create(alice, bob, amount);
            jv[sfFinishAfter.jsonName] = toNetClock(env, 10s);
            jv[sfCancelAfter.jsonName] = toNetClock(env, 1000s);
            return jv;
        };

        auto const preBobUsd = env.balance(bob, usd);
        auto const aliceSeq = env.seq(alice);
        auto const batchFee = batch::calcBatchFee(env, 0, 3);

        env(batch::outer(alice, aliceSeq, batchFee, tfUntilFailure),
            batch::Inner(tokenEscrow(usd(1'000)), aliceSeq + 1),
            batch::Inner(tokenEscrow(usd(50'000)), aliceSeq + 2),
            batch::Inner(pay(alice, bob, usd(1)), aliceSeq + 3));
        env.close();

        BEAST_EXPECT(env.le(keylet::escrow(alice.id(), SeqProxy::rawSequence(aliceSeq + 1))));
        BEAST_EXPECT(!env.le(keylet::escrow(alice.id(), SeqProxy::rawSequence(aliceSeq + 2))));
        BEAST_EXPECT(env.balance(bob, usd) == preBobUsd);
        // Outer plus the two attempted inners consume sequences; the third
        // inner is never attempted.
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 3);
        BEAST_EXPECT(ownerCount(env, alice) == 2);
    }

    // CredentialAccept and a credential-authorized TokenEscrow finish to a
    // DepositAuth destination inside one tfAllOrNothing Batch. A finish that
    // is attempted too early must roll back the acceptance; once the finish
    // time passes the same pair must succeed atomically.
    void
    testTokenEscrowFinishWithCredential(FeatureBitset features)
    {
        testcase("token escrow finish with credential");
        using namespace test::jtx;
        using namespace std::chrono_literals;

        Env env{*this, features};
        Account const gw{"gateway"};
        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const usd = gw["USD"];
        env.fund(XRP(10'000), gw, issuer, alice, bob);
        env.close();
        env(fset(gw, asfAllowTrustLineLocking));
        env.close();
        env.trust(usd(100'000), alice, bob);
        env.close();
        env(pay(gw, alice, usd(5'000)));
        env.close();

        env(fset(bob, asfDepositAuth));
        env.close();
        env(deposit::authCredentials(
            bob, {{.issuer = issuer, .credType = std::string{kCredType}}}));
        env.close();

        auto const escrowSeq = env.seq(alice);
        {
            auto jv = escrow::create(alice, bob, usd(1'000));
            jv[sfFinishAfter.jsonName] = toNetClock(env, 50s);
            env(jv);
            env.close();
        }
        auto const escrowKeylet = keylet::escrow(alice.id(), SeqProxy::rawSequence(escrowSeq));
        BEAST_EXPECT(env.le(escrowKeylet));

        env(credentials::create(alice, issuer, kCredType));
        env.close();
        auto const credKeylet = credentials::keylet(alice, issuer, kCredType);
        BEAST_EXPECT(env.le(credKeylet) && !isAccepted(env, credKeylet));

        auto const preBobUsd = env.balance(bob, usd);

        auto const submit = [&]() {
            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(credentials::accept(alice, issuer, kCredType), aliceSeq + 1),
                batch::Inner(
                    withCredential(escrow::finish(alice, alice, escrowSeq), credKeylet),
                    aliceSeq + 2));
            env.close();
            return aliceSeq;
        };

        // Too early: the finish fails, so the acceptance is rolled back.
        {
            auto const aliceSeq = submit();
            BEAST_EXPECT(env.le(credKeylet) && !isAccepted(env, credKeylet));
            BEAST_EXPECT(env.le(escrowKeylet));
            BEAST_EXPECT(env.balance(bob, usd) == preBobUsd);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);
        }

        for (int i = 0; i < 6; ++i)
            env.close();

        // After FinishAfter: both inners apply.
        {
            auto const aliceSeq = submit();
            BEAST_EXPECT(isAccepted(env, credKeylet));
            BEAST_EXPECT(!env.le(escrowKeylet));
            BEAST_EXPECT(env.balance(bob, usd) == preBobUsd + usd(1'000));
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 3);
        }
    }

    // Inner preflight runs during Batch preflight, so an inner transaction
    // gated by a disabled amendment rejects the whole batch with
    // temINVALID_INNER_BATCH and consumes nothing.
    void
    testInnerAmendmentGating(FeatureBitset features)
    {
        testcase("inner amendment gating");
        using namespace test::jtx;
        using namespace std::chrono_literals;

        for (bool const withCredentials : {true, false})
        {
            Env env{*this, withCredentials ? features : features - featureCredentials};
            Account const issuer{"issuer"};
            Account const alice{"alice"};
            env.fund(XRP(10'000), issuer, alice);
            env.close();

            auto const preIssuer = env.balance(issuer);
            auto const issuerSeq = env.seq(issuer);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            env(batch::outer(issuer, issuerSeq, batchFee, tfAllOrNothing),
                batch::Inner(credentials::create(alice, issuer, kCredType), issuerSeq + 1),
                batch::Inner(pay(issuer, alice, XRP(1)), issuerSeq + 2),
                Ter(withCredentials ? TER{tesSUCCESS} : TER{temINVALID_INNER_BATCH}));
            env.close();

            auto const credKeylet = credentials::keylet(alice, issuer, kCredType);
            if (withCredentials)
            {
                BEAST_EXPECT(env.le(credKeylet));
                BEAST_EXPECT(env.seq(issuer) == issuerSeq + 3);
                BEAST_EXPECT(env.balance(issuer) == preIssuer - batchFee - XRP(1));
            }
            else
            {
                BEAST_EXPECT(!env.le(credKeylet));
                BEAST_EXPECT(env.seq(issuer) == issuerSeq);
                BEAST_EXPECT(env.balance(issuer) == preIssuer);
            }
        }

        for (bool const withTokenEscrow : {true, false})
        {
            Env env{*this, withTokenEscrow ? features : features - featureTokenEscrow};
            Account const gw{"gateway"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            auto const usd = gw["USD"];
            env.fund(XRP(10'000), gw, alice, bob);
            env.close();
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();

            auto jv = escrow::create(alice, bob, usd(1'000));
            jv[sfFinishAfter.jsonName] = toNetClock(env, 10s);
            jv[sfCancelAfter.jsonName] = toNetClock(env, 1000s);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(jv, aliceSeq + 1),
                batch::Inner(pay(alice, bob, XRP(1)), aliceSeq + 2),
                Ter(withTokenEscrow ? TER{tesSUCCESS} : TER{temINVALID_INNER_BATCH}));
            env.close();

            BEAST_EXPECT(
                static_cast<bool>(
                    env.le(keylet::escrow(alice.id(), SeqProxy::rawSequence(aliceSeq + 1)))) ==
                withTokenEscrow);
            BEAST_EXPECT(env.seq(alice) == (withTokenEscrow ? aliceSeq + 3 : aliceSeq));
        }

        // A Vault inner transaction needs LendingProtocolV1_2 as well.
        for (bool const withLending : {true, false})
        {
            auto const lendingFeatures = features | featureLendingProtocolV1_2;
            Env env{
                *this,
                withLending ? lendingFeatures : lendingFeatures - featureLendingProtocolV1_2};
            Account const owner{"owner"};
            Account const depositor{"depositor"};
            env.fund(XRP(100'000), owner, depositor);
            env.close();

            Vault const vault{env};
            auto [create, vaultKeylet] = vault.create({.owner = owner, .asset = xrpIssue()});
            env(create);
            env.close();
            BEAST_EXPECT(env.le(vaultKeylet));

            auto const preDepositor = env.balance(depositor);
            auto const depositorSeq = env.seq(depositor);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            env(batch::outer(depositor, depositorSeq, batchFee, tfAllOrNothing),
                batch::Inner(
                    Vault::deposit(
                        {.depositor = depositor, .id = vaultKeylet.key, .amount = XRP(1'000)}),
                    depositorSeq + 1),
                batch::Inner(pay(depositor, owner, XRP(1)), depositorSeq + 2),
                Ter(withLending ? TER{tesSUCCESS} : TER{temINVALID_INNER_BATCH}));
            env.close();

            if (withLending)
            {
                BEAST_EXPECT(env.seq(depositor) == depositorSeq + 3);
                BEAST_EXPECT(env.balance(depositor) == preDepositor - batchFee - XRP(1'001));
            }
            else
            {
                BEAST_EXPECT(env.seq(depositor) == depositorSeq);
                BEAST_EXPECT(env.balance(depositor) == preDepositor);
            }
        }
    }

    // Vault deposit followed by a withdraw inside one tfAllOrNothing Batch.
    // Vault inner transactions are only allowed in a Batch once
    // LendingProtocolV1_2 is enabled, so the amendment is enabled explicitly
    // instead of relying on the caller's feature set.
    void
    testVaultDepositWithdrawAtomicity(FeatureBitset features)
    {
        testcase("vault deposit withdraw atomicity");
        using namespace test::jtx;

        auto const vaultFeatures = features | featureLendingProtocolV1_2;

        for (bool const overWithdraw : {true, false})
        {
            Env env{*this, vaultFeatures};
            BEAST_EXPECT(env.current()->rules().enabled(featureLendingProtocolV1_2));
            Account const owner{"owner"};
            Account const depositor{"depositor"};
            env.fund(XRP(100'000), owner, depositor);
            env.close();

            Vault const vault{env};
            auto [create, vaultKeylet] = vault.create({.owner = owner, .asset = xrpIssue()});
            env(create);
            env.close();
            BEAST_EXPECT(env.le(vaultKeylet));

            auto const preDepositor = env.balance(depositor);
            auto const seq = env.seq(depositor);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            auto const withdrawAmount = overWithdraw ? XRP(2'000) : XRP(400);

            env(batch::outer(depositor, seq, batchFee, tfAllOrNothing),
                batch::Inner(
                    Vault::deposit(
                        {.depositor = depositor, .id = vaultKeylet.key, .amount = XRP(1'000)}),
                    seq + 1),
                batch::Inner(
                    Vault::withdraw(
                        {.depositor = depositor, .id = vaultKeylet.key, .amount = withdrawAmount}),
                    seq + 2));
            env.close();

            if (overWithdraw)
            {
                BEAST_EXPECT(env.balance(depositor) == preDepositor - batchFee);
                BEAST_EXPECT(env.seq(depositor) == seq + 1);
            }
            else
            {
                BEAST_EXPECT(env.balance(depositor) == preDepositor - batchFee - XRP(600));
                BEAST_EXPECT(env.seq(depositor) == seq + 3);
            }
        }
    }

    void
    testWithFeats(FeatureBitset features)
    {
        testCredentialOnboardingAllOrNothing(features);
        testExpiredCredentialCleanup(features);
        testTokenEscrowUntilFailure(features);
        testTokenEscrowFinishWithCredential(features);
        testInnerAmendmentGating(features);
        testVaultDepositWithdrawAtomicity(features);
    }

public:
    void
    run() override
    {
        using namespace test::jtx;
        testWithFeats(testableAmendments());
    }
};

BEAST_DEFINE_TESTSUITE(BatchCrossAmendment, app, xrpl);

}  // namespace xrpl::test
