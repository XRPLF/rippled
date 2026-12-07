#include <test/app/lending/LoanFixedPrecisionBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

namespace xrpl {

// Post-fixLendingProtocolV1_2, VaultWithdraw and LoanBrokerCoverWithdraw to another
// account check that the submitter is authorized to hold the asset, as a
// Payment checks its sender. A payout to the issuer is not
// checked. Without the fix each case below succeeds.
class VaultWithdrawSenderAuth_test : public LoanFixedPrecisionBase
{
    struct Accounts
    {
        test::jtx::Account issuer{"issuer"};
        test::jtx::Account owner{"owner"};
        test::jtx::Account depositor{"depositor"};
        test::jtx::Account thirdParty{"thirdParty"};
    };

    static Keylet
    createVaultWithDeposit(
        test::jtx::Env& env,
        Accounts const& a,
        test::jtx::PrettyAsset const& asset,
        Number const& deposit)
    {
        using namespace test::jtx;

        Vault const vault{env};
        auto const [create, vaultKeylet] = vault.create({.owner = a.owner, .asset = asset});
        env(create);
        env.close();
        env(vault.deposit(
            {.depositor = a.depositor, .id = vaultKeylet.key, .amount = asset(deposit)}));
        env.close();
        return vaultKeylet;
    }

    static json::Value
    withdrawTo(
        test::jtx::Account const& submitter,
        Keylet const& vaultKeylet,
        STAmount const& amount,
        test::jtx::Account const& destination)
    {
        json::Value tx = test::jtx::Vault::withdraw(
            {.depositor = submitter, .id = vaultKeylet.key, .amount = amount});
        tx[sfDestination] = destination.human();
        return tx;
    }

    static STAmount
    sharesOf(test::jtx::Env& env, Keylet const& vaultKeylet, Number const& n)
    {
        return STAmount{MPTIssue{env.le(vaultKeylet)->at(sfShareMPTID)}, n};
    }

    // The issuer unauthorized the depositor under RequireAuth.
    void
    testUnauthorizedHolder()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            testcase << "Unauthorized holder" << (fix ? "" : " without fixLendingProtocolV1_2");
            TER const expected = fix ? TER{tecNO_AUTH} : TER{tesSUCCESS};

            Env env{*this, fix ? features() : features() - fixLendingProtocolV1_2};
            Accounts const a;
            env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor, a.thirdParty);
            env.close();

            MPTTester mpt{env, a.issuer, kMptInitNoFund};
            mpt.create({
                .authorize = Holders{a.depositor, a.thirdParty},
                .pay = {{Holders{a.depositor}, 1'000}},
                .flags = tfMPTCanTransfer | tfMPTRequireAuth,
                .authHolder = true,
            });
            PrettyAsset const asset{mpt.issuanceID()};
            Keylet const vaultKeylet = createVaultWithDeposit(env, a, asset, Number{1'000});

            // While authorized, the depositor can withdraw to a third party.
            env(withdrawTo(a.depositor, vaultKeylet, asset(100), a.thirdParty), Ter(tesSUCCESS));
            env.close();

            mpt.authorize({.holder = a.depositor, .flags = tfMPTUnauthorize});

            // A withdrawal to itself was already refused.
            env(Vault::withdraw(
                    {.depositor = a.depositor, .id = vaultKeylet.key, .amount = asset(100)}),
                Ter(tecNO_AUTH));
            env.close();

            // To a third party, requested in assets or in shares.
            env(withdrawTo(a.depositor, vaultKeylet, asset(100), a.thirdParty), Ter(expected));
            env.close();
            env(withdrawTo(a.depositor, vaultKeylet, sharesOf(env, vaultKeylet, 100), a.thirdParty),
                Ter(expected));
            env.close();

            // To the issuer the asset is only returned, so it is allowed.
            env(withdrawTo(a.depositor, vaultKeylet, asset(100), a.issuer), Ter(tesSUCCESS));
            env.close();
        }
    }

    // A holder that deleted its MPToken after depositing everything
    // cannot be locked by the issuer. (Shares cannot be paid to an account
    // without an MPToken of the asset, so this is the only way to get there.)
    void
    testHolderWithoutMPToken()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            testcase << "Holder without MPToken" << (fix ? "" : " without fixLendingProtocolV1_2");
            TER const expected = fix ? TER{tecNO_AUTH} : TER{tesSUCCESS};

            Env env{*this, fix ? features() : features() - fixLendingProtocolV1_2};
            Accounts const a;
            env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor, a.thirdParty);
            env.close();

            MPTTester mpt{env, a.issuer, kMptInitNoFund};
            mpt.create({.flags = tfMPTCanLock | tfMPTCanTransfer});
            PrettyAsset const asset{mpt.issuanceID()};
            mpt.authorize({.account = a.depositor});
            mpt.authorize({.account = a.thirdParty});
            env(pay(a.issuer, a.depositor, asset(1'000)));
            env.close();
            Keylet const vaultKeylet = createVaultWithDeposit(env, a, asset, Number{1'000});

            // The depositor deletes its empty MPToken, so the issuer cannot lock it.
            mpt.authorize({.account = a.depositor, .flags = tfMPTUnauthorize});
            mpt.set({
                .account = a.issuer,
                .holder = a.depositor,
                .flags = tfMPTLock,
                .err = tecOBJECT_NOT_FOUND,
            });
            env.close();

            env(withdrawTo(a.depositor, vaultKeylet, asset(100), a.thirdParty), Ter(expected));
            env.close();
            env(withdrawTo(a.depositor, vaultKeylet, sharesOf(env, vaultKeylet, 100), a.thirdParty),
                Ter(expected));
            env.close();

            // To the issuer the asset is only returned, so it is allowed.
            env(withdrawTo(a.depositor, vaultKeylet, asset(50), a.issuer), Ter(tesSUCCESS));
            env.close();
        }
    }

    // For cover: the issuer unauthorized the broker owner.
    void
    testCoverWithdrawByUnauthorizedOwner()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            testcase << "Cover withdraw by unauthorized owner"
                     << (fix ? "" : " without fixLendingProtocolV1_2");
            TER const expected = fix ? TER{tecNO_AUTH} : TER{tesSUCCESS};

            Env env{*this, fix ? features() : features() - fixLendingProtocolV1_2};
            Accounts const a;
            env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor, a.thirdParty);
            env.close();

            MPTTester mpt{env, a.issuer, kMptInitNoFund};
            mpt.create({
                .authorize = Holders{a.owner, a.depositor, a.thirdParty},
                .pay = {{Holders{a.owner, a.depositor}, 1'000}},
                .flags = tfMPTCanTransfer | tfMPTRequireAuth,
                .authHolder = true,
            });
            PrettyAsset const asset{mpt.issuanceID()};

            auto const fixture = setupLendingVault(env, a.owner, a.depositor, asset, Number{1'000});
            Keylet const& broker = fixture.brokerKeylet;
            env(loan_broker::coverDeposit(a.owner, broker.key, asset(1'000).value()));
            env.close();

            mpt.authorize({.holder = a.owner, .flags = tfMPTUnauthorize});

            // A withdrawal to itself was already refused.
            env(loan_broker::coverWithdraw(a.owner, broker.key, asset(100).value()),
                Ter(tecNO_AUTH));
            env.close();

            env(loan_broker::coverWithdraw(a.owner, broker.key, asset(100).value()),
                loan_broker::kDestination(a.thirdParty),
                Ter(expected));
            env.close();

            // To the issuer the asset is only returned, so it is allowed.
            env(loan_broker::coverWithdraw(a.owner, broker.key, asset(100).value()),
                loan_broker::kDestination(a.issuer),
                Ter(tesSUCCESS));
            env.close();
        }
    }

    // For cover: the broker owner deposited all its asset as cover and
    // deleted its MPToken.
    void
    testCoverWithdrawByOwnerWithoutMPToken()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            testcase << "Cover withdraw by owner without MPToken"
                     << (fix ? "" : " without fixLendingProtocolV1_2");
            TER const expected = fix ? TER{tecNO_AUTH} : TER{tesSUCCESS};

            Env env{*this, fix ? features() : features() - fixLendingProtocolV1_2};
            Accounts const a;
            env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor, a.thirdParty);
            env.close();

            MPTTester mpt{env, a.issuer, kMptInitNoFund};
            mpt.create({.flags = tfMPTCanLock | tfMPTCanTransfer});
            PrettyAsset const asset{mpt.issuanceID()};
            for (auto const& account : {a.owner, a.depositor, a.thirdParty})
                mpt.authorize({.account = account});
            env(pay(a.issuer, a.owner, asset(1'000)));
            env(pay(a.issuer, a.depositor, asset(1'000)));
            env.close();

            auto const fixture = setupLendingVault(env, a.owner, a.depositor, asset, Number{1'000});
            Keylet const& broker = fixture.brokerKeylet;
            env(loan_broker::coverDeposit(a.owner, broker.key, asset(1'000).value()));
            env.close();

            mpt.authorize({.account = a.owner, .flags = tfMPTUnauthorize});
            env.close();

            env(loan_broker::coverWithdraw(a.owner, broker.key, asset(100).value()),
                loan_broker::kDestination(a.thirdParty),
                Ter(expected));
            env.close();

            // To the issuer the asset is only returned, so it is allowed.
            env(loan_broker::coverWithdraw(a.owner, broker.key, asset(100).value()),
                loan_broker::kDestination(a.issuer),
                Ter(tesSUCCESS));
            env.close();
        }
    }

    // XRP needs no authorization, so a third-party payout is unchanged.
    void
    testXrpVaultUnchanged()
    {
        using namespace test::jtx;

        testcase("XRP vault third-party withdrawal");
        Env env{*this, features()};
        Accounts const a;
        env.fund(XRP(1'000'000), a.owner, a.depositor, a.thirdParty);
        env.close();

        PrettyAsset const xrp{xrpIssue(), 1};
        Keylet const vaultKeylet = createVaultWithDeposit(env, a, xrp, Number{1'000});
        env(withdrawTo(a.depositor, vaultKeylet, xrp(100), a.thirdParty), Ter(tesSUCCESS));
        env.close();
    }

    // IOU: Legacy checks the submitter only under the issuer's RequireAuth.
    // The depositor deposits everything and removes its trust line.
    void
    testIouHolderWithoutTrustLine()
    {
        using namespace test::jtx;

        for (bool const requireAuth : {false, true})
        {
            for (bool const fix : {true, false})
            {
                testcase << "IOU holder without trust line" << (requireAuth ? ", RequireAuth" : "")
                         << (fix ? "" : " without fixLendingProtocolV1_2");

                Env env{*this, fix ? features() : features() - fixLendingProtocolV1_2};
                Accounts const a;
                env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor, a.thirdParty);
                env.close();
                PrettyAsset const usd = a.issuer["USD"];
                if (requireAuth)
                    env(fset(a.issuer, asfRequireAuth));
                env.close();
                for (auto const& account : {a.owner, a.depositor, a.thirdParty})
                {
                    env(trust(account, usd(1'000'000)));
                    if (requireAuth)
                        env(trust(a.issuer, usd(0), account, tfSetfAuth));
                }
                env.close();
                env(pay(a.issuer, a.depositor, usd(1'000)));
                env.close();
                Keylet const vaultKeylet = createVaultWithDeposit(env, a, usd, Number{1'000});

                env(trust(a.depositor, usd(0)));
                env.close();
                bool const lineGone =
                    !env.le(keylet::trustLine(a.depositor, usd.raw().get<Issue>()));
                BEAST_EXPECT(lineGone);

                TER const expected = requireAuth && fix ? TER{tecNO_LINE} : TER{tesSUCCESS};
                env(withdrawTo(a.depositor, vaultKeylet, usd(100), a.thirdParty), Ter(expected));
                env.close();

                // To the issuer the asset is only returned, so it is allowed.
                env(withdrawTo(a.depositor, vaultKeylet, usd(100), a.issuer), Ter(tesSUCCESS));
                env.close();
            }
        }
    }

    // IOU cover: the broker owner deposits all its USD as cover and removes its
    // trust line.
    void
    testIouCoverOwnerWithoutTrustLine()
    {
        using namespace test::jtx;

        for (bool const requireAuth : {false, true})
        {
            for (bool const fix : {true, false})
            {
                testcase << "IOU cover owner without trust line"
                         << (requireAuth ? ", RequireAuth" : "")
                         << (fix ? "" : " without fixLendingProtocolV1_2");

                Env env{*this, fix ? features() : features() - fixLendingProtocolV1_2};
                Accounts const a;
                env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor, a.thirdParty);
                env.close();
                PrettyAsset const usd = a.issuer["USD"];
                if (requireAuth)
                    env(fset(a.issuer, asfRequireAuth));
                env.close();
                for (auto const& account : {a.owner, a.depositor, a.thirdParty})
                {
                    env(trust(account, usd(1'000'000)));
                    if (requireAuth)
                        env(trust(a.issuer, usd(0), account, tfSetfAuth));
                }
                env.close();
                env(pay(a.issuer, a.owner, usd(1'000)));
                env(pay(a.issuer, a.depositor, usd(1'000)));
                env.close();

                auto const fixture =
                    setupLendingVault(env, a.owner, a.depositor, usd, Number{1'000});
                Keylet const& broker = fixture.brokerKeylet;
                env(loan_broker::coverDeposit(a.owner, broker.key, usd(1'000).value()));
                env.close();

                env(trust(a.owner, usd(0)));
                env.close();
                BEAST_EXPECT(!env.le(keylet::trustLine(a.owner, usd.raw().get<Issue>())));

                TER const expected = requireAuth && fix ? TER{tecNO_LINE} : TER{tesSUCCESS};
                env(loan_broker::coverWithdraw(a.owner, broker.key, usd(100).value()),
                    loan_broker::kDestination(a.thirdParty),
                    Ter(expected));
                env.close();

                // To the issuer the asset is only returned, so it is allowed.
                env(loan_broker::coverWithdraw(a.owner, broker.key, usd(100).value()),
                    loan_broker::kDestination(a.issuer),
                    Ter(tesSUCCESS));
                env.close();
            }
        }
    }

public:
    void
    run() override
    {
        testUnauthorizedHolder();
        testHolderWithoutMPToken();
        testCoverWithdrawByUnauthorizedOwner();
        testCoverWithdrawByOwnerWithoutMPToken();
        testXrpVaultUnchanged();
        testIouHolderWithoutTrustLine();
        testIouCoverOwnerWithoutTrustLine();
    }
};

BEAST_DEFINE_TESTSUITE(VaultWithdrawSenderAuth, app, xrpl);

}  // namespace xrpl
