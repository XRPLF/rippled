#include <test/app/vault/VaultTestBase.h>
#include <test/jtx/AMM.h>
#include <test/jtx/AMMTest.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/offer.h>
#include <test/jtx/paths.h>
#include <test/jtx/pay.h>
#include <test/jtx/rate.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <functional>
#include <string>
#include <tuple>
#include <utility>

namespace xrpl {

class VaultLifecycle_test : public VaultTestBase
{
private:
    struct FundedVault
    {
        Keylet keylet;
        test::jtx::Account account;
        test::jtx::PrettyAsset shares;
    };

    /**
     * Creates a vault owned by `owner` and deposits `amount` into it from `depositor`.
     */
    static FundedVault
    createFundedVault(
        test::jtx::Env& env,
        test::jtx::Vault& vault,
        test::jtx::Account const& owner,
        test::jtx::Account const& depositor,
        STAmount const& amount)
    {
        auto [tx, keylet] = vault.create({.owner = owner, .asset = amount.asset()});
        env(tx);
        env.close();
        env(vault.deposit({.depositor = depositor, .id = keylet.key, .amount = amount}));
        env.close();

        auto const sle = env.le(keylet);
        test::jtx::Account const account{"vault", sle->at(sfAccount)};
        env.memoize(account);
        return {
            .keylet = keylet,
            .account = account,
            .shares = test::jtx::PrettyAsset{MPTIssue{sle->at(sfShareMPTID)}},
        };
    }
    // Post-fixLendingProtocolV1_2 a withdrawal to a third party is refused
    // before any other check on the destination.
    static TER
    thirdPartyResult(test::jtx::Env& env, TER ter)
    {
        return env.current()->rules().enabled(fixLendingProtocolV1_2) ? TER{tecNO_PERMISSION} : ter;
    }

    // The fixLendingProtocolV1_2 leg a case runs on, for its testcase name.
    static std::string
    lendingFixSuffix(test::jtx::Env& env)
    {
        return env.current()->rules().enabled(fixLendingProtocolV1_2)
            ? ""
            : " without fixLendingProtocolV1_2";
    }

    void
    testSequences()
    {
        using namespace test::jtx;
        Account const issuer{"issuer"};
        Account const owner{"owner"};
        Account const depositor{"depositor"};
        Account const charlie{"charlie"};  // authorized 3rd party
        Account const dave{"dave"};

        auto const testSequence = [&, this](
                                      std::string const& prefix,
                                      Env& env,
                                      Vault& vault,
                                      PrettyAsset const& asset) {
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            tx[sfData] = "AFEED00E";
            tx[sfAssetsMaximum] = asset(100).number();
            env(tx);
            env.close();
            BEAST_EXPECT(env.le(keylet));
            std::uint64_t const scale = asset.raw().holds<MPTIssue>() ? 1 : 1e6;

            // Post-fixLendingProtocolV1_2 a withdrawal to a third party is
            // refused. Where it would have succeeded, the depositor withdraws
            // to itself and pays the destination instead, so the rest of the
            // sequence sees the same vault and balances either way.
            auto const withdrawToThirdParty = [&env](json::Value const& tx, TER expected) {
                if (!env.current()->rules().enabled(fixLendingProtocolV1_2))
                {
                    env(tx, Ter(expected));
                    return;
                }
                env(tx, Ter(tecNO_PERMISSION));
                if (!isTesSuccess(expected))
                    return;

                json::Value selfTx = tx;
                selfTx.removeMember(sfDestination.jsonName);
                selfTx.removeMember(sfDestinationTag.jsonName);
                env(selfTx);

                json::Value payment;
                payment[jss::TransactionType] = jss::Payment;
                payment[jss::Account] = tx[jss::Account];
                payment[jss::Destination] = tx[jss::Destination];
                payment[jss::Amount] = tx[jss::Amount];
                if (tx.isMember(sfDestinationTag.jsonName))
                    payment[sfDestinationTag.jsonName] = tx[sfDestinationTag.jsonName];
                env(payment);
            };

            auto const [share, vaultAccount] =
                [&env, keylet = keylet, asset, this] -> std::tuple<PrettyAsset, Account> {
                auto const vault = env.le(keylet);
                BEAST_EXPECT(vault != nullptr);
                if (!asset.integral())
                {
                    BEAST_EXPECT(vault->at(sfScale) == 6);
                }
                else
                {
                    BEAST_EXPECT(vault->at(sfScale) == 0);
                }
                auto const shares = env.le(keylet::mptokenIssuance(vault->at(sfShareMPTID)));
                BEAST_EXPECT(shares != nullptr);
                if (!asset.integral())
                {
                    BEAST_EXPECT(shares->at(sfAssetScale) == 6);
                }
                else
                {
                    BEAST_EXPECT(shares->at(sfAssetScale) == 0);
                }
                return {MPTIssue(vault->at(sfShareMPTID)), Account("vault", vault->at(sfAccount))};
            }();
            auto const shares = share.raw().get<MPTIssue>();
            env.memoize(vaultAccount);

            // Several 3rd party accounts which cannot receive funds
            Account const alice{"alice"};
            Account const erin{"erin"};  // not authorized by issuer
            env.fund(XRP(1000), alice, erin);
            env(fset(alice, asfDepositAuth));
            env.close();

            {
                testcase(prefix + " fail to deposit more than assets held");
                auto const tx = vault.deposit(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(10000)});
                env(tx, Ter(tecINSUFFICIENT_FUNDS));
                env.close();
            }

            {
                testcase(prefix + " deposit non-zero amount");
                auto const tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(50)});
                env(tx);
                env.close();
                BEAST_EXPECT(env.balance(depositor, shares) == share(50 * scale));
            }

            {
                testcase(prefix + " deposit non-zero amount again");
                auto const tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(50)});
                env(tx);
                env.close();
                BEAST_EXPECT(env.balance(depositor, shares) == share(100 * scale));
            }

            {
                testcase(prefix + " fail to delete non-empty vault");
                auto const tx = vault.del({.owner = owner, .id = keylet.key});
                env(tx, Ter(tecHAS_OBLIGATIONS));
                env.close();
            }

            {
                testcase(prefix + " fail to update because wrong owner");
                auto tx = vault.set({.owner = issuer, .id = keylet.key});
                tx[sfAssetsMaximum] = asset(50).number();
                env(tx, Ter(tecNO_PERMISSION));
                env.close();
            }

            {
                testcase(prefix + " fail to set maximum lower than current amount");
                auto tx = vault.set({.owner = owner, .id = keylet.key});
                tx[sfAssetsMaximum] = asset(50).number();
                env(tx, Ter(tecLIMIT_EXCEEDED));
                env.close();
            }

            {
                testcase(prefix + " set maximum higher than current amount");
                auto tx = vault.set({.owner = owner, .id = keylet.key});
                tx[sfAssetsMaximum] = asset(150).number();
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " set maximum is idempotent, set it again");
                auto tx = vault.set({.owner = owner, .id = keylet.key});
                tx[sfAssetsMaximum] = asset(150).number();
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " set data");
                auto tx = vault.set({.owner = owner, .id = keylet.key});
                tx[sfData] = "0";
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " fail to set domain on public vault");
                auto tx = vault.set({.owner = owner, .id = keylet.key});
                tx[sfDomainID] = to_string(BaseUInt<256>(42ul));
                env(tx, Ter{tecNO_PERMISSION});
                env.close();
            }

            {
                testcase(prefix + " fail to deposit more than maximum");
                auto const tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                env(tx, Ter(tecLIMIT_EXCEEDED));
                env.close();
            }

            {
                testcase(prefix + " reset maximum to zero i.e. not enforced");
                auto tx = vault.set({.owner = owner, .id = keylet.key});
                tx[sfAssetsMaximum] = asset(0).number();
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " fail to withdraw more than assets held");
                auto const tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
                env(tx, Ter(tecINSUFFICIENT_FUNDS));
                env.close();
            }

            {
                testcase(prefix + " deposit some more");
                auto const tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                env(tx);
                env.close();
                BEAST_EXPECT(env.balance(depositor, shares) == share(200 * scale));
            }

            {
                testcase(prefix + " clawback some");
                auto const code = asset.raw().native() ? Ter(temMALFORMED) : Ter(tesSUCCESS);
                auto const tx = vault.clawback(
                    {.issuer = issuer, .id = keylet.key, .holder = depositor, .amount = asset(10)});
                env(tx, code);
                env.close();
                if (!asset.raw().native())
                {
                    BEAST_EXPECT(env.balance(depositor, shares) == share(190 * scale));
                }
            }

            {
                testcase(prefix + " clawback all");
                auto const code = asset.raw().native() ? Ter(tecNO_PERMISSION) : Ter(tesSUCCESS);
                auto const tx =
                    vault.clawback({.issuer = issuer, .id = keylet.key, .holder = depositor});
                env(tx, code);
                env.close();
                if (!asset.raw().native())
                {
                    BEAST_EXPECT(env.balance(depositor, shares) == share(0));

                    {
                        auto const tx = vault.clawback({
                            .issuer = issuer,
                            .id = keylet.key,
                            .holder = depositor,
                            .amount = asset(10),
                        });
                        env(tx, Ter{tecPRECISION_LOSS});
                        env.close();
                    }

                    {
                        auto const tx = vault.withdraw(
                            {.depositor = depositor, .id = keylet.key, .amount = asset(10)});
                        env(tx, Ter{tecPRECISION_LOSS});
                        env.close();
                    }
                }
            }

            if (!asset.raw().native())
            {
                testcase(prefix + " deposit again");
                auto const tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(200)});
                env(tx);
                env.close();
                BEAST_EXPECT(env.balance(depositor, shares) == share(200 * scale));
            }
            else
            {
                testcase(prefix + " deposit/withdrawal same or less than fee");
                auto const amount = env.current()->fees().base;

                auto tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = amount});
                env(tx);
                env.close();

                tx = vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = amount});
                env(tx);
                env.close();

                tx = vault.deposit({.depositor = depositor, .id = keylet.key, .amount = amount});
                env(tx);
                env.close();

                // Withdraw to 3rd party
                tx = vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = amount});
                tx[sfDestination] = charlie.human();
                withdrawToThirdParty(tx, tesSUCCESS);
                env.close();

                tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = amount - 1});
                env(tx);
                env.close();

                tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = amount - 1});
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " fail to withdraw to 3rd party lsfDepositAuth");
                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                tx[sfDestination] = alice.human();
                env(tx, Ter{tecNO_PERMISSION});
                env.close();
            }

            {
                testcase(prefix + " fail to withdraw to zero destination");
                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
                tx[sfDestination] = "0";
                env(tx, Ter(temMALFORMED));
                env.close();
            }

            if (!asset.raw().native())
            {
                testcase(prefix + " fail to withdraw to 3rd party no authorization");
                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                tx[sfDestination] = erin.human();
                withdrawToThirdParty(tx, asset.raw().holds<Issue>() ? tecNO_LINE : tecNO_AUTH);
                env.close();
            }

            {
                testcase(prefix + " fail to withdraw to 3rd party lsfRequireDestTag");
                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                tx[sfDestination] = dave.human();
                withdrawToThirdParty(tx, tecDST_TAG_NEEDED);
                env.close();
            }

            {
                testcase(prefix + " withdraw to 3rd party lsfRequireDestTag");
                auto tx =
                    vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(50)});
                tx[sfDestination] = dave.human();
                tx[sfDestinationTag] = "0";
                withdrawToThirdParty(tx, tesSUCCESS);
                env.close();
            }

            {
                testcase(prefix + " deposit again");
                auto const tx =
                    vault.deposit({.depositor = dave, .id = keylet.key, .amount = asset(50)});
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " fail to withdraw lsfRequireDestTag");
                auto const tx =
                    vault.withdraw({.depositor = dave, .id = keylet.key, .amount = asset(50)});
                env(tx, Ter{tecDST_TAG_NEEDED});
                env.close();
            }

            {
                testcase(prefix + " withdraw with tag");
                auto tx =
                    vault.withdraw({.depositor = dave, .id = keylet.key, .amount = asset(50)});
                tx[sfDestinationTag] = "0";
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " withdraw to authorized 3rd party");
                auto tx =
                    vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(50)});
                tx[sfDestination] = charlie.human();
                withdrawToThirdParty(tx, tesSUCCESS);
                env.close();
                BEAST_EXPECT(env.balance(depositor, shares) == share(100 * scale));
            }

            {
                testcase(prefix + " withdraw to issuer");
                auto tx =
                    vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(50)});
                tx[sfDestination] = issuer.human();
                // XRP has no issuer, so this account is a third party.
                if (asset.raw().native())
                {
                    withdrawToThirdParty(tx, tesSUCCESS);
                }
                else
                {
                    env(tx);
                }
                env.close();
                BEAST_EXPECT(env.balance(depositor, shares) == share(50 * scale));
            }

            if (!asset.raw().native())
            {
                testcase(prefix + " issuer deposits");
                auto tx =
                    vault.deposit({.depositor = issuer, .id = keylet.key, .amount = asset(10)});
                env(tx);
                env.close();
                BEAST_EXPECT(env.balance(issuer, shares) == share(10 * scale));

                testcase(prefix + " issuer withdraws");
                tx = vault.withdraw(
                    {.depositor = issuer, .id = keylet.key, .amount = share(10 * scale)});
                env(tx);
                env.close();
                BEAST_EXPECT(env.balance(issuer, shares) == share(0 * scale));
            }

            {
                testcase(prefix + " withdraw remaining assets");
                auto const tx =
                    vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(50)});
                env(tx);
                env.close();
                BEAST_EXPECT(env.balance(depositor, shares) == share(0));

                if (!asset.raw().native())
                {
                    auto const tx = vault.clawback({
                        .issuer = issuer,
                        .id = keylet.key,
                        .holder = depositor,
                        .amount = asset(0),
                    });
                    env(tx, Ter{tecPRECISION_LOSS});
                    env.close();
                }

                {
                    auto const tx = vault.withdraw(
                        {.depositor = depositor, .id = keylet.key, .amount = share(10)});
                    env(tx, Ter{tecINSUFFICIENT_FUNDS});
                    env.close();
                }
            }

            if (!asset.integral())
            {
                testcase(prefix + " temporary authorization for 3rd party");
                env(trust(erin, asset(1000)));
                env(trust(issuer, asset(0), erin, tfSetfAuth));
                env(pay(issuer, erin, asset(10)));

                // Erin deposits all in vault, then sends shares to depositor
                auto tx = vault.deposit({.depositor = erin, .id = keylet.key, .amount = asset(10)});
                env(tx);
                env.close();
                {
                    auto const tx = pay(erin, depositor, share(10 * scale));

                    // depositor no longer has MPToken for shares
                    env(tx, Ter{tecNO_AUTH});
                    env.close();

                    // depositor will gain MPToken for shares again
                    env(vault.deposit(
                        {.depositor = depositor, .id = keylet.key, .amount = asset(1)}));
                    env.close();

                    env(tx);
                    env.close();
                }

                testcase(prefix + " withdraw to authorized 3rd party");
                // Depositor withdraws assets, destined to Erin
                tx =
                    vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(10)});
                tx[sfDestination] = erin.human();
                withdrawToThirdParty(tx, tesSUCCESS);
                env.close();

                // Erin returns assets to issuer
                env(pay(erin, issuer, asset(10)));
                env.close();

                testcase(prefix + " fail to pay to unauthorized 3rd party");
                env(trust(erin, asset(0)));
                env.close();

                // Erin has MPToken but is no longer authorized to hold assets
                env(pay(depositor, erin, share(1)), Ter{tecNO_LINE});
                env.close();

                // Depositor withdraws remaining single asset
                tx = vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(1)});
                env(tx);
                env.close();
            }

            {
                testcase(prefix + " fail to delete because wrong owner");
                auto const tx = vault.del({.owner = issuer, .id = keylet.key});
                env(tx, Ter(tecNO_PERMISSION));
                env.close();
            }

            {
                testcase(prefix + " delete empty vault");
                auto const tx = vault.del({.owner = owner, .id = keylet.key});
                env(tx);
                env.close();
                BEAST_EXPECT(!env.le(keylet));
            }
        };

        auto const testCases = [&, this](
                                   std::string prefix,
                                   std::function<PrettyAsset(Env & env)> setup) {
            for (auto const& features :
                 {testableAmendments() - fixLendingProtocolV1_2, testableAmendments()})
            {
                Env env{*this, features};

                Vault vault{env};
                env.fund(XRP(1000), issuer, owner, depositor, charlie, dave);
                env.close();
                env(fset(issuer, asfAllowTrustLineClawback));
                env(fset(issuer, asfRequireAuth));
                env(fset(dave, asfRequireDest));
                env.close();
                env.require(Flags(issuer, asfAllowTrustLineClawback));
                env.require(Flags(issuer, asfRequireAuth));

                PrettyAsset const asset = setup(env);
                testSequence(
                    prefix +
                        (features[fixLendingProtocolV1_2] ? "" : " without fixLendingProtocolV1_2"),
                    env,
                    vault,
                    asset);
            }
        };

        testCases("XRP", [&](Env& env) -> PrettyAsset { return {xrpIssue(), 1'000'000}; });

        testCases("IOU", [&](Env& env) -> Asset {
            PrettyAsset const asset = issuer["IOU"];
            env(trust(owner, asset(1000)));
            env(trust(depositor, asset(1000)));
            env(trust(charlie, asset(1000)));
            env(trust(dave, asset(1000)));
            env(trust(issuer, asset(0), owner, tfSetfAuth));
            env(trust(issuer, asset(0), depositor, tfSetfAuth));
            env(trust(issuer, asset(0), charlie, tfSetfAuth));
            env(trust(issuer, asset(0), dave, tfSetfAuth));
            env(pay(issuer, depositor, asset(1000)));
            env.close();
            return asset;
        });

        testCases("MPT", [&](Env& env) -> Asset {
            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = depositor});
            mptt.authorize({.account = charlie});
            mptt.authorize({.account = dave});
            env(pay(issuer, depositor, asset(1000)));
            env.close();
            return asset;
        });
    }

    void
    testWithMPT()
    {
        using namespace test::jtx;

        struct CaseArgs
        {
            bool enableClawback = true;
            bool requireAuth = true;
            int initialXRP = 1000;
            std::uint16_t transferFee = 0;
            FeatureBitset features = testableAmendments();
        };

        auto const testCase = [this](
                                  std::function<void(
                                      Env & env,
                                      Account const& issuer,
                                      Account const& owner,
                                      Account const& depositor,
                                      Asset const& asset,
                                      Vault& vault,
                                      MPTTester& mptt)> test,
                                  CaseArgs args = {}) {
            Env env{*this, args.features};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const depositor{"depositor"};
            env.fund(XRP(args.initialXRP), issuer, owner, depositor);
            env.close();
            Vault vault{env};

            MPTTester mptt{env, issuer, kMptInitNoFund};
            auto const kNone = LedgerSpecificFlags(0);
            mptt.create({
                .transferFee = args.transferFee,
                .flags = tfMPTCanTransfer | tfMPTCanLock |
                    (args.enableClawback ? tfMPTCanClawback : kNone) |
                    (args.requireAuth ? tfMPTRequireAuth : kNone),
            });
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});
            mptt.authorize({.account = depositor});
            if (args.requireAuth)
            {
                mptt.authorize({.account = issuer, .holder = owner});
                mptt.authorize({.account = issuer, .holder = depositor});
            }

            env(pay(issuer, depositor, asset(1000)));
            env.close();

            test(env, issuer, owner, depositor, asset, vault, mptt);
        };

        // The MPT charges a 25% transfer fee, so 100 gross delivers 80 net. The
        // fee is charged only on a withdrawal to a third party, which
        // fixLendingProtocolV1_2 refuses, so these cases run without it.
        auto const feeArgs = CaseArgs{
            .transferFee = 25'000,
            .features = testableAmendments() - fixLendingProtocolV1_2,
        };

        auto const testTransferFeeGate = [&](FeatureBitset const& features) {
            testCase(
                [this, features](
                    Env& env,
                    Account const&,
                    Account const& owner,
                    Account const& depositor,
                    PrettyAsset const& asset,
                    Vault& vault,
                    MPTTester& mptt) {
                    bool const feeCharged = features[fixCleanup3_5_0];
                    bool const refused = features[fixLendingProtocolV1_2];
                    testcase(
                        refused ? std::string("MPT third-party withdrawal refused") +
                                (feeCharged ? "" : " without fixCleanup3_5_0")
                                : std::string(
                                      feeCharged ? "MPT transfer fee on third-party withdrawal"
                                                 : "MPT transfer fee waived pre-fixCleanup3_5_0") +
                                " without fixLendingProtocolV1_2");

                    auto const funded = createFundedVault(env, vault, owner, depositor, asset(100));

                    auto tx = vault.withdraw({
                        .depositor = depositor,
                        .id = funded.keylet.key,
                        .amount = funded.shares(100),
                    });
                    tx[sfDestination] = owner.human();
                    env(tx, Ter(thirdPartyResult(env, tesSUCCESS)));
                    env.close();

                    if (refused)
                    {
                        BEAST_EXPECT(mptt.checkMPTokenAmount(depositor, 900));
                        BEAST_EXPECT(mptt.checkMPTokenAmount(owner, 0));
                        BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(1000));
                        BEAST_EXPECT(
                            env.balance(funded.account, asset.raw().get<MPTIssue>()) == asset(100));
                        return;
                    }

                    auto const expected = feeCharged ? 80 : 100;
                    BEAST_EXPECT(mptt.checkMPTokenAmount(depositor, 900));
                    BEAST_EXPECT(mptt.checkMPTokenAmount(owner, expected));
                    BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(900 + expected));
                    BEAST_EXPECT(
                        env.balance(funded.account, asset.raw().get<MPTIssue>()) == asset(0));

                    env(vault.del({.owner = owner, .id = funded.keylet.key}));
                    env.close();
                },
                CaseArgs{.transferFee = 25'000, .features = features});
        };
        testTransferFeeGate(testableAmendments() - fixCleanup3_5_0 - fixLendingProtocolV1_2);
        testTransferFeeGate(testableAmendments() - fixLendingProtocolV1_2);
        testTransferFeeGate(testableAmendments() - fixCleanup3_5_0);
        testTransferFeeGate(testableAmendments());

        testCase(
            [this](
                Env& env,
                Account const&,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT transfer fee on fixed-asset third-party withdrawal");

                auto const funded = createFundedVault(env, vault, owner, depositor, asset(100));
                auto const mptIssue = asset.raw().get<MPTIssue>();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = funded.keylet.key, .amount = asset(40)});
                tx[sfDestination] = owner.human();
                env(tx);
                env.close();

                // The destination receives the requested 40; the gross 50 leaves the vault.
                BEAST_EXPECT(mptt.checkMPTokenAmount(owner, 40));
                BEAST_EXPECT(env.balance(funded.account, mptIssue) == asset(50));
                BEAST_EXPECT(env.balance(depositor, shareIssue) == funded.shares(50));
                BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(990));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const&,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT transfer fee on fixed-share third-party withdrawal");

                auto const funded = createFundedVault(env, vault, owner, depositor, asset(100));
                auto const mptIssue = asset.raw().get<MPTIssue>();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = funded.keylet.key, .amount = funded.shares(25)});
                tx[sfDestination] = owner.human();
                env(tx);
                env.close();

                // The 25 shares redeem 25 assets; the destination receives 20 net.
                BEAST_EXPECT(mptt.checkMPTokenAmount(owner, 20));
                BEAST_EXPECT(env.balance(funded.account, mptIssue) == asset(75));
                BEAST_EXPECT(env.balance(depositor, shareIssue) == funded.shares(75));
                BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(995));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const& issuer,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT no transfer fee on withdrawal to issuer");

                auto const funded = createFundedVault(env, vault, owner, depositor, asset(100));
                auto const mptIssue = asset.raw().get<MPTIssue>();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = funded.keylet.key, .amount = asset(10)});
                tx[sfDestination] = issuer.human();
                env(tx);
                env.close();

                BEAST_EXPECT(env.balance(funded.account, mptIssue) == asset(90));
                BEAST_EXPECT(env.balance(depositor, shareIssue) == funded.shares(90));
                BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(990));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const&,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT no transfer fee on self-withdrawal");

                auto const funded = createFundedVault(env, vault, owner, depositor, asset(100));
                auto const mptIssue = asset.raw().get<MPTIssue>();

                env(vault.withdraw(
                    {.depositor = depositor, .id = funded.keylet.key, .amount = asset(10)}));
                env.close();

                BEAST_EXPECT(mptt.checkMPTokenAmount(depositor, 910));
                BEAST_EXPECT(env.balance(funded.account, mptIssue) == asset(90));
                BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(1000));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const&,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT transfer fee must fit in the vault position");

                auto const funded = createFundedVault(env, vault, owner, depositor, asset(100));
                auto const mptIssue = asset.raw().get<MPTIssue>();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                // Delivering 81 costs 102 gross, more than the 100 shares held.
                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = funded.keylet.key, .amount = asset(81)});
                tx[sfDestination] = owner.human();
                env(tx, Ter{tecINSUFFICIENT_FUNDS});
                env.close();

                // Delivering 80 costs exactly the 100 shares held.
                tx = vault.withdraw(
                    {.depositor = depositor, .id = funded.keylet.key, .amount = asset(80)});
                tx[sfDestination] = owner.human();
                env(tx);
                env.close();

                BEAST_EXPECT(mptt.checkMPTokenAmount(owner, 80));
                BEAST_EXPECT(env.balance(funded.account, mptIssue) == asset(0));
                BEAST_EXPECT(env.balance(depositor, shareIssue) == funded.shares(0));
                BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(980));

                env(vault.del({.owner = owner, .id = funded.keylet.key}));
                env.close();
            },
            feeArgs);

        // The payout rounds down whether or not MPTokensV2 is enabled.
        auto const testTransferFeeRoundsDown = [&](FeatureBitset const& features) {
            testCase(
                [this, features](
                    Env& env,
                    Account const&,
                    Account const& owner,
                    Account const& depositor,
                    PrettyAsset const& asset,
                    Vault& vault,
                    MPTTester& mptt) {
                    testcase(
                        features[featureMPTokensV2]
                            ? "MPT transfer fee rounds the payout down to zero"
                            : "MPT transfer fee rounds the payout down to zero without "
                              "MPTokensV2");

                    auto const funded = createFundedVault(env, vault, owner, depositor, asset(1));
                    auto const mptIssue = asset.raw().get<MPTIssue>();

                    auto tx = vault.withdraw({
                        .depositor = depositor,
                        .id = funded.keylet.key,
                        .amount = funded.shares(1),
                    });
                    tx[sfDestination] = owner.human();
                    env(tx, Ter{tecPRECISION_LOSS});
                    env.close();

                    // A self-withdrawal pays no fee, so the same share still redeems.
                    env(vault.withdraw({
                        .depositor = depositor,
                        .id = funded.keylet.key,
                        .amount = funded.shares(1),
                    }));
                    env.close();

                    BEAST_EXPECT(mptt.checkMPTokenAmount(depositor, 1000));
                    BEAST_EXPECT(env.balance(funded.account, mptIssue) == asset(0));

                    env(vault.del({.owner = owner, .id = funded.keylet.key}));
                    env.close();
                },
                CaseArgs{.transferFee = 25'000, .features = features});
        };
        testTransferFeeRoundsDown(testableAmendments() - fixLendingProtocolV1_2);
        testTransferFeeRoundsDown(
            testableAmendments() - fixLendingProtocolV1_2 - featureMPTokensV2);

        testCase(
            [this](
                Env& env,
                Account const& issuer,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT transfer fee leaves other depositors whole");

                Account const charlie{"charlie"};
                env.fund(XRP(1000), charlie);
                env.close();
                mptt.authorize({.account = charlie});
                mptt.authorize({.account = issuer, .holder = charlie});
                env(pay(issuer, owner, asset(100)));
                env.close();

                auto const funded = createFundedVault(env, vault, owner, depositor, asset(100));
                env(vault.deposit(
                    {.depositor = owner, .id = funded.keylet.key, .amount = asset(100)}));
                env.close();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                auto const vaultBefore = env.le(funded.keylet);
                Number const assetsTotalBefore = vaultBefore->at(sfAssetsTotal);
                Number const assetsAvailableBefore = vaultBefore->at(sfAssetsAvailable);

                // Delivering 40 to charlie costs the depositor 50 gross.
                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = funded.keylet.key, .amount = asset(40)});
                tx[sfDestination] = charlie.human();
                env(tx);
                env.close();

                BEAST_EXPECT(mptt.checkMPTokenAmount(charlie, 40));
                auto const vaultAfter = env.le(funded.keylet);
                BEAST_EXPECT(vaultAfter->at(sfAssetsTotal) == assetsTotalBefore - 50);
                BEAST_EXPECT(vaultAfter->at(sfAssetsAvailable) == assetsAvailableBefore - 50);

                // The owner's 100 shares still redeem for the 100 it deposited.
                BEAST_EXPECT(env.balance(owner, shareIssue) == funded.shares(100));
                env(vault.withdraw(
                    {.depositor = owner, .id = funded.keylet.key, .amount = funded.shares(100)}));
                env.close();
                BEAST_EXPECT(mptt.checkMPTokenAmount(owner, 100));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const& issuer,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT no transfer fee on issuer withdrawal to a third party");

                auto const funded = createFundedVault(env, vault, owner, issuer, asset(100));
                auto const mptIssue = asset.raw().get<MPTIssue>();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                auto tx = vault.withdraw(
                    {.depositor = issuer, .id = funded.keylet.key, .amount = asset(40)});
                tx[sfDestination] = depositor.human();
                env(tx);
                env.close();

                BEAST_EXPECT(mptt.checkMPTokenAmount(depositor, 1040));
                BEAST_EXPECT(env.balance(funded.account, mptIssue) == asset(60));
                BEAST_EXPECT(env.balance(issuer, shareIssue) == funded.shares(60));
                BEAST_EXPECT(mptt.checkMPTokenOutstandingAmount(1100));
            },
            feeArgs);

        testCase([this](
                     Env& env,
                     Account const& issuer,
                     Account const& owner,
                     Account const& depositor,
                     PrettyAsset const& asset,
                     Vault& vault,
                     MPTTester& mptt) {
            testcase("MPT nothing to clawback from");
            auto const tx = vault.clawback({
                .issuer = issuer,
                .id = keylet::skip().key,
                .holder = depositor,
                .amount = asset(10),
            });
            env(tx, Ter(tecNO_ENTRY));
        });

        testCase([this](
                     Env& env,
                     Account const& issuer,
                     Account const& owner,
                     Account const& depositor,
                     Asset const& asset,
                     Vault& vault,
                     MPTTester& mptt) {
            testcase("MPT global lock blocks create");
            mptt.set({.account = issuer, .flags = tfMPTLock});
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx, Ter(tecLOCKED));
        });

        testCase([this](
                     Env& env,
                     Account const& issuer,
                     Account const& owner,
                     Account const& depositor,
                     PrettyAsset const& asset,
                     Vault& vault,
                     MPTTester& mptt) {
            testcase("MPT only issuer can clawback");

            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            tx = vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(100)});
            env(tx);
            env.close();

            {
                auto const tx = vault.clawback({
                    .issuer = depositor,
                    .id = keylet.key,
                    .holder = depositor,
                });
                env(tx, Ter(tecNO_PERMISSION));
            }

            {
                auto const tx = vault.clawback({
                    .issuer = owner,
                    .id = keylet.key,
                    .holder = depositor,
                });
                env(tx, Ter(tecNO_PERMISSION));
            }
        });

        for (auto const& features :
             {testableAmendments() - fixLendingProtocolV1_2, testableAmendments()})
        {
            testCase(
                [this](
                    Env& env,
                    Account const& issuer,
                    Account const& owner,
                    Account const& depositor,
                    PrettyAsset const& asset,
                    Vault& vault,
                    MPTTester& mptt) {
                    testcase(
                        "MPT depositor without MPToken, auth required" + lendingFixSuffix(env));

                    auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                    env(tx);
                    env.close();

                    tx = vault.deposit(
                        {.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
                    env(tx);
                    env.close();

                    {
                        // Remove depositor MPToken and it will not be re-created
                        mptt.authorize({.account = depositor, .flags = tfMPTUnauthorize});
                        env.close();

                        auto const mptoken = keylet::mptoken(mptt.issuanceID(), depositor);
                        auto const sleMPT1 = env.le(mptoken);
                        BEAST_EXPECT(sleMPT1 == nullptr);

                        tx = vault.withdraw(
                            {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                        env(tx, Ter{tecNO_AUTH});
                        env.close();

                        auto const sleMPT2 = env.le(mptoken);
                        BEAST_EXPECT(sleMPT2 == nullptr);
                    }

                    {
                        // Set destination to 3rd party without MPToken
                        Account const charlie{"charlie"};
                        env.fund(XRP(1000), charlie);
                        env.close();

                        tx = vault.withdraw(
                            {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                        tx[sfDestination] = charlie.human();
                        env(tx, Ter(thirdPartyResult(env, tecNO_AUTH)));
                    }
                },
                {.requireAuth = true, .features = features});
        }

        for (auto const& features :
             {testableAmendments() - fixLendingProtocolV1_2, testableAmendments()})
        {
            testCase(
                [this](
                    Env& env,
                    Account const& issuer,
                    Account const& owner,
                    Account const& depositor,
                    PrettyAsset const& asset,
                    Vault& vault,
                    MPTTester& mptt) {
                    testcase(
                        "MPT depositor without MPToken, no auth required" + lendingFixSuffix(env));

                    auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                    env(tx);
                    env.close();
                    auto const v = env.le(keylet);
                    BEAST_EXPECT(v);

                    tx = vault.deposit({
                        .depositor = depositor,
                        .id = keylet.key,
                        .amount = asset(1000),
                    });  // all assets held by depositor
                    env(tx);
                    env.close();

                    {
                        // Remove depositor's MPToken and it will be re-created
                        mptt.authorize({.account = depositor, .flags = tfMPTUnauthorize});
                        env.close();

                        auto const mptoken = keylet::mptoken(mptt.issuanceID(), depositor);
                        auto const sleMPT1 = env.le(mptoken);
                        BEAST_EXPECT(sleMPT1 == nullptr);

                        tx = vault.withdraw(
                            {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                        env(tx);
                        env.close();

                        auto const sleMPT2 = env.le(mptoken);
                        BEAST_EXPECT(sleMPT2 != nullptr);
                        BEAST_EXPECT(sleMPT2->at(sfMPTAmount) == 100);
                    }

                    {
                        // Remove 3rd party MPToken and it will not be re-created
                        mptt.authorize({.account = owner, .flags = tfMPTUnauthorize});
                        env.close();

                        auto const mptoken = keylet::mptoken(mptt.issuanceID(), owner);
                        auto const sleMPT1 = env.le(mptoken);
                        BEAST_EXPECT(sleMPT1 == nullptr);

                        tx = vault.withdraw(
                            {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                        tx[sfDestination] = owner.human();
                        env(tx, Ter(thirdPartyResult(env, tecNO_AUTH)));
                        env.close();

                        auto const sleMPT2 = env.le(mptoken);
                        BEAST_EXPECT(sleMPT2 == nullptr);
                    }
                },
                {.requireAuth = false, .features = features});
        }

        auto const redeemAllNoAssetMpt = [this](TER expected) {
            return [this, expected](
                       Env& env,
                       Account const&,
                       Account const& owner,
                       Account const& depositor,
                       Asset const& asset,
                       Vault& vault,
                       MPTTester& mptt) {
                testcase << "MPT non-owner redeems all shares with no asset MPToken"
                         << (isTesSuccess(expected) ? "" : " pre-fixCleanup3_4_0");

                auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                env(tx);
                env.close();

                tx = vault.deposit({
                    .depositor = depositor,
                    .id = keylet.key,
                    .amount = asset(1000),
                });  // all assets held by depositor
                env(tx);
                env.close();

                auto const vaultSle = env.le(keylet);
                if (!BEAST_EXPECT(vaultSle))
                    return;
                auto const shareMPTID = vaultSle->at(sfShareMPTID);

                // Depositor's asset MPToken balance is now zero; delete it.
                mptt.authorize({.account = depositor, .flags = tfMPTUnauthorize});
                env.close();

                auto const mptoken = keylet::mptoken(mptt.issuanceID(), depositor);

                auto const shareKeylet = keylet::mptoken(shareMPTID, depositor.id());
                auto const sleShareBefore = env.le(shareKeylet);
                if (!BEAST_EXPECT(sleShareBefore))
                    return;
                auto const shareAmountBefore = sleShareBefore->at(sfMPTAmount);
                auto const assetsTotalBefore = vaultSle->at(sfAssetsTotal);
                auto const assetsAvailableBefore = vaultSle->at(sfAssetsAvailable);

                // Redeeming ALL shares in one transaction both erases the
                // now-empty share MPToken and re-creates the asset MPToken.
                tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
                env(tx, Ter{expected});
                env.close();

                auto const sleAsset = env.le(mptoken);
                auto const sleShare = env.le(shareKeylet);
                auto const vaultAfter = env.le(keylet);
                if (!BEAST_EXPECT(vaultAfter))
                    return;
                if (isTesSuccess(expected))
                {
                    if (!BEAST_EXPECT(sleAsset))
                        return;
                    BEAST_EXPECT(sleAsset->at(sfMPTAmount) == 1000);
                    BEAST_EXPECT(!sleShare);
                    BEAST_EXPECT(vaultAfter->at(sfAssetsTotal) == beast::kZero);
                    BEAST_EXPECT(vaultAfter->at(sfAssetsAvailable) == beast::kZero);
                }
                else
                {
                    BEAST_EXPECT(!sleAsset);
                    if (!BEAST_EXPECT(sleShare))
                        return;
                    BEAST_EXPECT(sleShare->at(sfMPTAmount) == shareAmountBefore);
                    BEAST_EXPECT(vaultAfter->at(sfAssetsTotal) == assetsTotalBefore);
                    BEAST_EXPECT(vaultAfter->at(sfAssetsAvailable) == assetsAvailableBefore);
                }
            };
        };

        testCase(redeemAllNoAssetMpt(tesSUCCESS), {.requireAuth = false});
        testCase(
            redeemAllNoAssetMpt(tecINVARIANT_FAILED),
            {.requireAuth = false, .features = testableAmendments() - fixCleanup3_4_0});

        auto const [acctReserve, incReserve] = [this] -> std::pair<int, int> {
            Env const env{*this, testableAmendments()};
            return {
                env.current()->fees().accountReserve(0, 1).drops() / kDropsPerXrp.drops(),
                env.current()->fees().increment.drops() / kDropsPerXrp.drops()};
        }();

        testCase(
            [&, this](
                Env& env,
                Account const& issuer,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT fail reserve to re-create MPToken");

                auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                env(tx);
                env.close();
                auto const v = env.le(keylet);
                BEAST_EXPECT(v);

                env(pay(depositor, owner, asset(1000)));
                env.close();

                tx = vault.deposit({
                    .depositor = owner,
                    .id = keylet.key,
                    .amount = asset(1000),
                });  // all assets held by owner
                env(tx);
                env.close();

                {
                    // Remove owners's MPToken and it will not be re-created
                    mptt.authorize({.account = owner, .flags = tfMPTUnauthorize});
                    env.close();

                    auto const mptoken = keylet::mptoken(mptt.issuanceID(), owner);
                    auto const sleMPT = env.le(mptoken);
                    BEAST_EXPECT(sleMPT == nullptr);

                    // Use one reserve so the next transaction fails
                    env(ticket::create(owner, 1));
                    env.close();

                    // No reserve to create MPToken for asset in VaultWithdraw
                    tx = vault.withdraw(
                        {.depositor = owner, .id = keylet.key, .amount = asset(100)});
                    env(tx, Ter{tecINSUFFICIENT_RESERVE});
                    env.close();

                    env(pay(depositor, owner, XRP(incReserve)));
                    env.close();

                    // Withdraw can now create asset MPToken, tx will succeed
                    env(tx);
                    env.close();
                }
            },
            {.requireAuth = false, .initialXRP = acctReserve + (incReserve * 4) + 1});

        testCase([this](
                     Env& env,
                     Account const& issuer,
                     Account const& owner,
                     Account const& depositor,
                     PrettyAsset const& asset,
                     Vault& vault,
                     MPTTester& mptt) {
            testcase("MPT issuance deleted");

            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            tx = vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
            env(tx);
            env.close();

            {
                auto const tx = vault.clawback(
                    {.issuer = issuer, .id = keylet.key, .holder = depositor, .amount = asset(0)});
                env(tx);
            }

            mptt.destroy({.issuer = issuer, .id = mptt.issuanceID()});
            env.close();

            {
                auto [tx, keylet] = vault.create({.owner = depositor, .asset = asset});
                env(tx, Ter{tecOBJECT_NOT_FOUND});
            }

            {
                auto const tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(10)});
                env(tx, Ter{tecOBJECT_NOT_FOUND});
            }

            {
                auto const tx =
                    vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(10)});
                env(tx, Ter{tecOBJECT_NOT_FOUND});
            }

            {
                auto const tx = vault.clawback(
                    {.issuer = issuer, .id = keylet.key, .holder = depositor, .amount = asset(0)});
                env(tx, Ter{tecOBJECT_NOT_FOUND});
            }

            env(vault.del({.owner = owner, .id = keylet.key}));
        });

        testCase([this](
                     Env& env,
                     Account const& issuer,
                     Account const& owner,
                     Account const& depositor,
                     PrettyAsset const& asset,
                     Vault& vault,
                     MPTTester& mptt) {
            testcase("MPT vault owner can receive shares unless unauthorized");

            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            tx = vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
            env(tx);
            env.close();

            auto const issuanceId = [&env](xrpl::Keylet keylet) -> MPTID {
                auto const vault = env.le(keylet);
                return vault->at(sfShareMPTID);
            }(keylet);
            PrettyAsset const shares = MPTIssue(issuanceId);

            {
                // owner has MPToken for shares they did not explicitly create
                env(pay(depositor, owner, shares(1)));
                env.close();

                tx = vault.withdraw({.depositor = owner, .id = keylet.key, .amount = shares(1)});
                env(tx);
                env.close();

                // owner's MPToken for vault shares not destroyed by withdraw
                env(pay(depositor, owner, shares(1)));
                env.close();

                tx = vault.clawback(
                    {.issuer = issuer, .id = keylet.key, .holder = owner, .amount = asset(0)});
                env(tx);
                env.close();

                // owner's MPToken for vault shares not destroyed by clawback
                env(pay(depositor, owner, shares(1)));
                env.close();

                // pay back, so we can destroy owner's MPToken now
                env(pay(owner, depositor, shares(1)));
                env.close();

                {
                    // explicitly destroy vault owners MPToken with zero balance
                    json::Value jv;
                    jv[sfAccount] = owner.human();
                    jv[sfMPTokenIssuanceID] = to_string(issuanceId);
                    jv[sfFlags] = tfMPTUnauthorize;
                    jv[sfTransactionType] = jss::MPTokenAuthorize;
                    env(jv);
                    env.close();
                }

                // owner no longer has MPToken for vault shares
                tx = pay(depositor, owner, shares(1));
                env(tx, Ter{tecNO_AUTH});
                env.close();

                // destroy all remaining shares, so we can delete vault
                tx = vault.clawback(
                    {.issuer = issuer, .id = keylet.key, .holder = depositor, .amount = asset(0)});
                env(tx);
                env.close();

                // will soft fail destroying MPToken for vault owner
                env(vault.del({.owner = owner, .id = keylet.key}));
                env.close();
            }
        });

        testCase(
            [this](
                Env& env,
                Account const& issuer,
                Account const& owner,
                Account const& depositor,
                PrettyAsset const& asset,
                Vault& vault,
                MPTTester& mptt) {
                testcase("MPT clawback disabled");

                auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                env(tx);
                env.close();

                tx = vault.deposit(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
                env(tx);
                env.close();

                {
                    auto const tx = vault.clawback({
                        .issuer = issuer,
                        .id = keylet.key,
                        .holder = depositor,
                        .amount = asset(0),
                    });
                    env(tx, Ter{tecNO_PERMISSION});
                }
            },
            {.enableClawback = false});

        testCase([this](
                     Env& env,
                     Account const& issuer,
                     Account const& owner,
                     Account const& depositor,
                     Asset const& asset,
                     Vault& vault,
                     MPTTester& mptt) {
            testcase("MPT un-authorization");
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();
            tx = vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(1000)});
            env(tx);
            env.close();

            mptt.authorize({.account = issuer, .holder = depositor, .flags = tfMPTUnauthorize});
            env.close();

            {
                auto tx = vault.withdraw(
                    {.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                env(tx, Ter(tecNO_AUTH));

                // Withdrawal to the issuer works
                tx[sfDestination] = issuer.human();
                env(tx);
                env.close();

                // Post-fixLendingProtocolV1_2, a withdrawal to another account is
                // refused. Before it, the destination's authorization was checked.
                tx[sfDestination] = owner.human();
                env(tx, Ter(thirdPartyResult(env, tecNO_AUTH)));
                env.close();
            }

            {
                // Cannot deposit some more
                auto const tx =
                    vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(100)});
                env(tx, Ter(tecNO_AUTH));
            }

            {
                // Cannot clawback if issuer is the holder
                tx = vault.clawback(
                    {.issuer = issuer, .id = keylet.key, .holder = issuer, .amount = asset(800)});
                env(tx, Ter(tecNO_PERMISSION));
            }
            // Clawback works
            tx = vault.clawback(
                {.issuer = issuer, .id = keylet.key, .holder = depositor, .amount = asset(900)});
            env(tx);
            env.close();

            env(vault.del({.owner = owner, .id = keylet.key}));
        });

        {
            testcase("MPT shares to a vault");

            Env env{*this, testableAmendments()};
            Account const owner{"owner"};
            Account const issuer{"issuer"};
            env.fund(XRP(1000000), owner, issuer);
            env.close();
            Vault const vault{env};

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create(
                {.flags = tfMPTCanTransfer | tfMPTCanLock | lsfMPTCanClawback | tfMPTRequireAuth});
            mptt.authorize({.account = owner});
            mptt.authorize({.account = issuer, .holder = owner});
            PrettyAsset const asset = mptt.issuanceID();
            env(pay(issuer, owner, asset(100)));
            auto [tx1, k1] = vault.create({.owner = owner, .asset = asset});
            env(tx1);
            env.close();

            auto const shares = [&env, keylet = k1, this] -> Asset {
                auto const vault = env.le(keylet);
                BEAST_EXPECT(vault != nullptr);
                return MPTIssue(vault->at(sfShareMPTID));
            }();

            auto [tx2, k2] = vault.create({.owner = owner, .asset = shares});
            env(tx2, Ter{tecWRONG_ASSET});
            env.close();
        }

        {
            testcase("MPT locked: vault shares inherit underlying lock");

            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            Account const carol{"carol"};
            env.fund(XRP(10'000), issuer, owner, alice, bob, carol);
            env.close();
            Vault const vault{env};

            MPTTester asset{{
                .env = env,
                .issuer = issuer,
                .holders = {owner, alice, bob, carol},
                .flags = tfMPTCanTransfer | tfMPTCanTrade | tfMPTCanLock,
            }};
            env(pay(issuer, alice, asset(1'000)));
            env(pay(issuer, bob, asset(1'000)));
            env.close();

            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = alice, .id = keylet.key, .amount = asset(500)}));
            // Bob also deposits so he has a share MPToken to receive into.
            env(vault.deposit({.depositor = bob, .id = keylet.key, .amount = asset(500)}));
            env.close();

            auto const shares = [&] -> PrettyAsset {
                auto const sle = env.le(keylet);
                BEAST_EXPECT(sle != nullptr);
                return MPTIssue(sle->at(sfShareMPTID));
            }();
            auto const shareMptID = shares.raw().get<MPTIssue>().getMptID();
            auto const shareBalance = [&](Account const& account) {
                auto const sle = env.le(keylet::mptoken(shareMptID, account));
                return sle ? sle->at(sfMPTAmount) : 0;
            };

            // Sanity: before the underlying lock, peer-to-peer share
            // transfers are allowed.
            env(pay(alice, bob, shares(1)));
            env.close();

            // Create the offer while shares are spendable, then lock the
            // underlying to test whether a stale offer can still be crossed.
            env(offer(alice, XRP(1), shares(1)));
            env.close();

            // Lock the underlying after the vault and share balances exist.
            asset.set({.account = issuer, .flags = tfMPTLock});
            env.close();

            // Direct vault share payment inherits the underlying lock via
            // sfReferenceHolding. Caught in the strand check, like a global
            // or individual share lock.
            BEAST_EXPECT(shareBalance(alice) == 499);
            BEAST_EXPECT(shareBalance(bob) == 501);
            env(pay(alice, bob, shares(1)), Ter{tecPATH_DRY});
            env.close();
            BEAST_EXPECT(shareBalance(alice) == 499);
            BEAST_EXPECT(shareBalance(bob) == 501);

            // The same inherited lock must also block DEX payment paths that
            // would consume an offer selling vault shares. bob, the
            // destination, inherits the lock and is caught in the strand
            // check.
            env(pay(carol, bob, shares(1)),
                Sendmax(XRP(1)),
                Path(BookSpec{shares.raw()}),
                Ter{tecPATH_DRY});
            env.close();
            BEAST_EXPECT(shareBalance(alice) == 499);
            BEAST_EXPECT(shareBalance(bob) == 501);
            BEAST_EXPECT(expectOffers(env, alice, 1));
        }

        // A holder individually frozen on the underlying can neither sell
        // nor buy vault shares through an unfrozen holder's offer. The
        // inherited freeze is caught when the strand is built, before the
        // offer is consumed.
        auto const testShareDEXEndpointFrozen =
            [&](Env& env,
                PrettyAsset const& asset,
                Account const& owner,
                Account const& alice,
                Account const& bob,
                Account const& carol,
                std::function<void(bool)> const& setAliceFrozen) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                env(tx);
                env.close();

                env(vault.deposit({.depositor = alice, .id = keylet.key, .amount = asset(500)}));
                env(vault.deposit({.depositor = bob, .id = keylet.key, .amount = asset(500)}));
                env.close();

                PrettyAsset const shares = MPTIssue(env.le(keylet)->at(sfShareMPTID));
                auto const shareMptID = shares.raw().get<MPTIssue>().getMptID();
                auto const shareBalance = [&](Account const& account) {
                    auto const sle = env.le(keylet::mptoken(shareMptID, account));
                    return sle ? sle->at(sfMPTAmount) : 0;
                };

                // bob bids XRP for shares and asks more XRP for shares, so that
                // his offers don't cross
                env(offer(bob, shares(1), XRP(1)));
                env(offer(bob, XRP(2), shares(1)));
                env.close();

                setAliceFrozen(true);

                auto const aliceShares = shareBalance(alice);
                auto const bobShares = shareBalance(bob);
                auto const expectUnchanged = [&] {
                    BEAST_EXPECT(shareBalance(alice) == aliceShares);
                    BEAST_EXPECT(shareBalance(bob) == bobShares);
                    BEAST_EXPECT(expectOffers(env, bob, 2));
                };

                // alice sells shares: the first step's source is frozen
                env(pay(alice, carol, XRP(1)),
                    Sendmax(shares(1)),
                    Path(~XRP),
                    Txflags(tfNoRippleDirect),
                    Ter{tecPATH_DRY});
                env.close();
                expectUnchanged();

                // carol buys shares for alice: the last step's destination is
                // frozen
                env(pay(carol, alice, shares(1)),
                    Sendmax(XRP(2)),
                    Path(BookSpec{shares.raw()}),
                    Txflags(tfNoRippleDirect),
                    Ter{tecPATH_DRY});
                env.close();
                expectUnchanged();

                // Both succeed once alice is unfrozen
                setAliceFrozen(false);

                env(pay(alice, carol, XRP(1)),
                    Sendmax(shares(1)),
                    Path(~XRP),
                    Txflags(tfNoRippleDirect));
                env.close();
                BEAST_EXPECT(shareBalance(bob) == bobShares + 1);

                env(pay(carol, alice, shares(1)),
                    Sendmax(XRP(2)),
                    Path(BookSpec{shares.raw()}),
                    Txflags(tfNoRippleDirect));
                env.close();
                BEAST_EXPECT(shareBalance(alice) == aliceShares);
                BEAST_EXPECT(shareBalance(bob) == bobShares);
                BEAST_EXPECT(expectOffers(env, bob, 0));
            };

        // Vault shares as the intermediate asset between two books. Only the
        // offer owners hold the shares in transit. An owner individually
        // frozen on the underlying can neither give nor receive the shares.
        auto const testShareDEXMiddleFrozen = [&](Env& env,
                                                  PrettyAsset const& asset,
                                                  Account const& owner,
                                                  Account const& alice,
                                                  Account const& bob,
                                                  Account const& carol,
                                                  std::function<void(bool)> const& setAliceFrozen) {
            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = alice, .id = keylet.key, .amount = asset(500)}));
            env(vault.deposit({.depositor = bob, .id = keylet.key, .amount = asset(500)}));
            env.close();

            PrettyAsset const shares = MPTIssue(env.le(keylet)->at(sfShareMPTID));
            auto const shareMptID = shares.raw().get<MPTIssue>().getMptID();
            auto const shareBalance = [&](Account const& account) {
                auto const sle = env.le(keylet::mptoken(shareMptID, account));
                return sle ? sle->at(sfMPTAmount) : 0;
            };

            // alice gives the shares: XRP -> shares (alice) -> asset (bob)
            {
                env(offer(alice, XRP(1), shares(1)));
                env(offer(bob, shares(1), asset(1)));
                env.close();

                setAliceFrozen(true);

                auto const aliceShares = shareBalance(alice);
                auto const bobShares = shareBalance(bob);
                env(pay(carol, owner, asset(1)),
                    Sendmax(XRP(1)),
                    Path(BookSpec{shares.raw()}, BookSpec{asset.raw()}),
                    Txflags(tfNoRippleDirect),
                    Ter{tecPATH_PARTIAL});
                env.close();
                BEAST_EXPECT(shareBalance(alice) == aliceShares);
                BEAST_EXPECT(shareBalance(bob) == bobShares);

                setAliceFrozen(false);

                env(pay(carol, owner, asset(1)),
                    Sendmax(XRP(1)),
                    Path(BookSpec{shares.raw()}, BookSpec{asset.raw()}),
                    Txflags(tfNoRippleDirect));
                env.close();
                BEAST_EXPECT(shareBalance(alice) == aliceShares - 1);
                BEAST_EXPECT(shareBalance(bob) == bobShares + 1);
                BEAST_EXPECT(expectOffers(env, alice, 0));
                BEAST_EXPECT(expectOffers(env, bob, 0));
            }

            // alice receives the shares: asset -> shares (bob) -> XRP (alice)
            {
                env(offer(bob, asset(1), shares(1)));
                env(offer(alice, shares(1), XRP(1)));
                env.close();

                setAliceFrozen(true);

                auto const aliceShares = shareBalance(alice);
                auto const bobShares = shareBalance(bob);
                env(pay(owner, carol, XRP(1)),
                    Sendmax(asset(1)),
                    Path(BookSpec{shares.raw()}, ~XRP),
                    Txflags(tfNoRippleDirect),
                    Ter{tecPATH_PARTIAL});
                env.close();
                BEAST_EXPECT(shareBalance(alice) == aliceShares);
                BEAST_EXPECT(shareBalance(bob) == bobShares);

                setAliceFrozen(false);

                env(pay(owner, carol, XRP(1)),
                    Sendmax(asset(1)),
                    Path(BookSpec{shares.raw()}, ~XRP),
                    Txflags(tfNoRippleDirect));
                env.close();
                BEAST_EXPECT(shareBalance(alice) == aliceShares + 1);
                BEAST_EXPECT(shareBalance(bob) == bobShares - 1);
                BEAST_EXPECT(expectOffers(env, alice, 0));
                BEAST_EXPECT(expectOffers(env, bob, 0));
            }
        };

        {
            testcase("MPT individually locked: vault share DEX inherits underlying lock");

            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            Account const carol{"carol"};
            env.fund(XRP(10'000), issuer, owner, alice, bob, carol);
            env.close();

            MPTTester asset{{
                .env = env,
                .issuer = issuer,
                .holders = {owner, alice, bob},
                .flags = tfMPTCanTransfer | tfMPTCanTrade | tfMPTCanLock,
            }};
            env(pay(issuer, owner, asset(1'000)));
            env(pay(issuer, alice, asset(2'000)));
            env(pay(issuer, bob, asset(2'000)));
            env.close();

            auto const setAliceFrozen = [&](bool frozen) {
                asset.set({.holder = alice, .flags = frozen ? tfMPTLock : tfMPTUnlock});
                env.close();
            };
            testShareDEXEndpointFrozen(env, asset, owner, alice, bob, carol, setAliceFrozen);
            testShareDEXMiddleFrozen(env, asset, owner, alice, bob, carol, setAliceFrozen);
        }

        {
            testcase("IOU individually frozen: vault share DEX inherits underlying freeze");

            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            Account const carol{"carol"};
            env.fund(XRP(10'000), issuer, owner, alice, bob, carol);
            env.close();

            // Deliver the IOU from a book to a holder
            env(fset(issuer, asfDefaultRipple));
            PrettyAsset const asset = issuer["IOU"];
            env.trust(asset(10'000), owner, alice, bob);
            env(pay(issuer, owner, asset(1'000)));
            env(pay(issuer, alice, asset(2'000)));
            env(pay(issuer, bob, asset(2'000)));
            env.close();

            auto const setAliceFrozen = [&](bool frozen) {
                env(trust(issuer, asset(0), alice, frozen ? tfSetFreeze : tfClearFreeze));
                env.close();
            };
            testShareDEXEndpointFrozen(env, asset, owner, alice, bob, carol, setAliceFrozen);
            testShareDEXMiddleFrozen(env, asset, owner, alice, bob, carol, setAliceFrozen);
        }

        {
            testcase("MPT CanTrade governance: share inherits underlying on DEX and AMM");

            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(100'000), issuer, owner, alice, bob);
            env.close();
            Vault const vault{env};

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});
            mptt.authorize({.account = alice});
            mptt.authorize({.account = bob});
            env(pay(issuer, alice, asset(10'000)));
            env(pay(issuer, bob, asset(10'000)));
            env.close();

            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            // Seed shares so we can later place them on trading venues.
            env(vault.deposit({.depositor = alice, .id = keylet.key, .amount = asset(5'000)}));
            env(vault.deposit({.depositor = bob, .id = keylet.key, .amount = asset(5'000)}));
            env.close();

            auto const shares = [&] -> PrettyAsset {
                auto const sle = env.le(keylet);
                BEAST_EXPECT(sle != nullptr);
                return MPTIssue(sle->at(sfShareMPTID));
            }();

            // CanTrade is not set on the underlying, both the asset and
            // the vault share are blocked on the DEX.
            env(offer(alice, XRP(1), asset(10)), Ter{tecNO_PERMISSION});
            env(offer(alice, XRP(1), shares(1)), Ter{tecNO_PERMISSION});
            env.close();

            // Deposit still works before enabling CanTrade.
            env(vault.deposit({.depositor = alice, .id = keylet.key, .amount = asset(100)}));
            env.close();

            // Peer-to-peer share transfers still work (CanTransfer is set on
            // both layers).
            env(pay(alice, bob, shares(1)));
            env.close();

            // Withdraw still works before enabling CanTrade.
            env(vault.withdraw({.depositor = alice, .id = keylet.key, .amount = asset(100)}));
            env.close();

            // Enable CanTrade on the underlying.
            mptt.set({.flags = tfMPTSetCanTrade});
            env.close();

            env(offer(alice, XRP(1), asset(10)));
            env(offer(alice, XRP(1), shares(1)));
            env.close();

            AMM const ammUnderlying(env, alice, XRP(1'000), asset(1'000));
        }

        {
            testcase("MPT OutstandingAmount > MaximumAmount");

            Env env{*this, testableAmendments() | featureSingleAssetVault};
            Account const alice{"alice"};
            Account const issuer{"issuer"};
            env.fund(XRP(1'000), alice, issuer);
            env.close();
            Vault const vault{env};

            MPTTester const btc({.env = env, .issuer = issuer, .holders = {alice}, .maxAmt = 100});

            auto [tx, k] = vault.create({.owner = issuer, .asset = btc});
            env(tx);
            env.close();

            tx = vault.deposit({.depositor = issuer, .id = k.key, .amount = btc(110)});
            // accountHolds is the first check and the issuer has only BTC(100)
            // available
            env(tx, Ter{tecINSUFFICIENT_FUNDS});
            env.close();

            // OutstandingAmount == MaximumAmount
            env(pay(issuer, alice, btc(100)));
            env.close();

            tx = vault.deposit({.depositor = issuer, .id = k.key, .amount = btc(100)});
            // the issuer has BTC(0) available
            env(tx, Ter{tecINSUFFICIENT_FUNDS});
            env.close();

            tx = vault.deposit({.depositor = alice, .id = k.key, .amount = btc(100)});
            // alice transfers BTC(100), OutstandingAmount is 100
            env(tx);
            env.close();
        }
    }

    void
    testWithIOU()
    {
        using namespace test::jtx;

        struct CaseArgs
        {
            int initialXRP = 1000;
            Number initialIOU = 200;
            double transferRate = 1.0;
            bool charlieRipple = true;
            FeatureBitset features = testableAmendments();
        };

        auto const testCase = [&, this](
                                  std::function<void(
                                      Env & env,
                                      Account const& owner,
                                      Account const& issuer,
                                      Account const& charlie,
                                      std::function<Account(xrpl::Keylet)> vaultAccount,
                                      Vault& vault,
                                      PrettyAsset const& asset,
                                      std::function<MPTID(xrpl::Keylet)> issuanceId)> test,
                                  CaseArgs args = {}) {
            Env env{*this, args.features};
            Account const owner{"owner"};
            Account const issuer{"issuer"};
            Account const charlie{"charlie"};
            Vault vault{env};
            env.fund(XRP(args.initialXRP), issuer, owner, charlie);
            env(fset(issuer, asfAllowTrustLineClawback));
            env.close();

            PrettyAsset const asset = issuer["IOU"];
            env.trust(asset(1000), owner);
            env(pay(issuer, owner, asset(args.initialIOU)));
            env.close();
            if (!args.charlieRipple)
            {
                env(fset(issuer, 0, asfDefaultRipple));
                env.close();
                env.trust(asset(1000), charlie);
                env.close();
                env(pay(issuer, charlie, asset(args.initialIOU)));
                env.close();
                env(fset(issuer, asfDefaultRipple));
            }
            else
            {
                env.trust(asset(1000), charlie);
            }
            env.close();
            env(rate(issuer, args.transferRate));
            env.close();

            auto const vaultAccount = [&env](xrpl::Keylet keylet) -> Account {
                return Account("vault", env.le(keylet)->at(sfAccount));
            };
            auto const issuanceId = [&env](xrpl::Keylet keylet) -> MPTID {
                return env.le(keylet)->at(sfShareMPTID);
            };

            test(env, owner, issuer, charlie, vaultAccount, vault, asset, issuanceId);
        };

        testCase([&, this](
                     Env& env,
                     Account const& owner,
                     Account const& issuer,
                     Account const&,
                     auto vaultAccount,
                     Vault& vault,
                     PrettyAsset const& asset,
                     auto&&...) {
            testcase("IOU cannot use different asset");
            PrettyAsset const foo = issuer["FOO"];

            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            {
                // Cannot create new trustline to a vault
                auto const tx = [&, account = vaultAccount(keylet)] {
                    json::Value jv;
                    jv[jss::Account] = issuer.human();
                    {
                        auto& ja = jv[jss::LimitAmount] =
                            foo(0).value().getJson(JsonOptions::Values::None);
                        ja[jss::issuer] = toBase58(account);
                    }
                    jv[jss::TransactionType] = jss::TrustSet;
                    jv[jss::Flags] = tfSetFreeze;
                    return jv;
                }();
                env(tx, Ter{tecNO_PERMISSION});
                env.close();
            }

            {
                auto const tx =
                    vault.deposit({.depositor = issuer, .id = keylet.key, .amount = foo(20)});
                env(tx, Ter{tecWRONG_ASSET});
                env.close();
            }

            {
                auto const tx =
                    vault.withdraw({.depositor = issuer, .id = keylet.key, .amount = foo(20)});
                env(tx, Ter{tecWRONG_ASSET});
                env.close();
            }

            env(vault.del({.owner = owner, .id = keylet.key}));
            env.close();
        });

        // The issuer charges a 25% transfer fee, so 100 gross delivers 80 net.
        // The fee is charged only on a withdrawal to a third party, which
        // fixLendingProtocolV1_2 refuses, so these cases run without it.
        auto const feeArgs = CaseArgs{
            .transferRate = 1.25,
            .features = testableAmendments() - fixLendingProtocolV1_2,
        };

        auto const testTransferFeeGate = [&](FeatureBitset const& features) {
            testCase(
                [this, features](
                    Env& env,
                    Account const& owner,
                    Account const& issuer,
                    Account const& charlie,
                    auto,
                    Vault& vault,
                    PrettyAsset const& asset,
                    auto&&...) {
                    bool const feeCharged = features[fixCleanup3_5_0];
                    bool const refused = features[fixLendingProtocolV1_2];
                    testcase(
                        refused ? std::string("IOU third-party withdrawal refused") +
                                (feeCharged ? "" : " without fixCleanup3_5_0")
                                : std::string(
                                      feeCharged ? "IOU transfer fee on third-party withdrawal"
                                                 : "IOU transfer fee waived pre-fixCleanup3_5_0") +
                                " without fixLendingProtocolV1_2");

                    auto const funded = createFundedVault(env, vault, owner, owner, asset(100));
                    auto const issue = asset.raw().get<Issue>();

                    // Deposits are fee-free.
                    BEAST_EXPECT(env.balance(owner, issue) == asset(100));
                    BEAST_EXPECT(env.balance(funded.account, issue) == asset(100));

                    env(vault.clawback({
                        .issuer = issuer,
                        .id = funded.keylet.key,
                        .holder = owner,
                        .amount = asset(50),
                    }));
                    env.close();

                    // Clawbacks are fee-free.
                    BEAST_EXPECT(env.balance(owner, issue) == asset(100));
                    BEAST_EXPECT(env.balance(funded.account, issue) == asset(50));

                    env(vault.withdraw({
                        .depositor = owner,
                        .id = funded.keylet.key,
                        .amount = funded.shares(20'000'000),
                    }));
                    env.close();

                    // Self-withdrawals are fee-free.
                    BEAST_EXPECT(env.balance(owner, issue) == asset(120));
                    BEAST_EXPECT(env.balance(funded.account, issue) == asset(30));

                    auto tx = vault.withdraw({
                        .depositor = owner,
                        .id = funded.keylet.key,
                        .amount = funded.shares(30'000'000),
                    });
                    tx[sfDestination] = charlie.human();
                    env(tx, Ter(thirdPartyResult(env, tesSUCCESS)));
                    env.close();

                    if (refused)
                    {
                        BEAST_EXPECT(env.balance(owner, issue) == asset(120));
                        BEAST_EXPECT(env.balance(charlie, issue) == asset(0));
                        BEAST_EXPECT(env.balance(funded.account, issue) == asset(30));
                        return;
                    }

                    auto const expected = feeCharged ? asset(24) : asset(30);
                    BEAST_EXPECT(env.balance(owner, issue) == asset(120));
                    BEAST_EXPECT(env.balance(charlie, issue) == expected);
                    BEAST_EXPECT(env.balance(funded.account, issue) == asset(0));

                    env(vault.del({.owner = owner, .id = funded.keylet.key}));
                    env.close();
                },
                CaseArgs{.transferRate = 1.25, .features = features});
        };
        testTransferFeeGate(testableAmendments() - fixCleanup3_5_0 - fixLendingProtocolV1_2);
        testTransferFeeGate(testableAmendments() - fixLendingProtocolV1_2);
        testTransferFeeGate(testableAmendments() - fixCleanup3_5_0);
        testTransferFeeGate(testableAmendments());

        testCase(
            [this](
                Env& env,
                Account const& owner,
                Account const&,
                Account const& charlie,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU transfer fee on fixed-asset third-party withdrawal");

                auto const funded = createFundedVault(env, vault, owner, owner, asset(100));
                auto const issue = asset.raw().get<Issue>();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                auto tx = vault.withdraw(
                    {.depositor = owner, .id = funded.keylet.key, .amount = asset(40)});
                tx[sfDestination] = charlie.human();
                env(tx);
                env.close();

                // The destination receives the requested 40; the gross 50 leaves the vault.
                BEAST_EXPECT(env.balance(charlie, issue) == asset(40));
                BEAST_EXPECT(env.balance(funded.account, issue) == asset(50));
                BEAST_EXPECT(env.balance(owner, shareIssue) == funded.shares(50'000'000));
                BEAST_EXPECT(env.balance(owner, issue) == asset(100));
            },
            feeArgs);

        auto const testCoarserTrustLineWithdrawal = [&](FeatureBitset const& features) {
            testCase(
                [this, features](
                    Env& env,
                    Account const& owner,
                    Account const& issuer,
                    Account const& charlie,
                    auto,
                    Vault& vault,
                    PrettyAsset const& asset,
                    auto&&...) {
                    bool const feeCharged = features[fixCleanup3_5_0];
                    // fixLendingProtocolV1_2 refuses the withdrawal to a third party.
                    bool const refused = features[fixLendingProtocolV1_2];
                    // 3.5.0 rounds the vault outflow to the destination grid before taking off
                    // the fee, so ValidVault expects 48 where the destination moves by 55.
                    bool const invariantFails = feeCharged && !refused;
                    // invariantFails pins a 3.5.0 defect, so it gets the "bug: " prefix.
                    testcase(
                        refused ? std::string(
                                      "IOU third-party withdrawal to coarser trust line refused")
                                : std::string(invariantFails ? "bug: " : "") +
                                (feeCharged
                                     ? "IOU transfer fee on third-party withdrawal to coarser "
                                       "trust line"
                                     : "IOU transfer fee waived pre-fixCleanup3_5_0 on "
                                       "withdrawal to coarser trust line") +
                                " without fixLendingProtocolV1_2");

                    // Charlie's balance uses all 16 mantissa digits, so the inflow lands on a
                    // coarser grid than the vault's and the destination delta is quantized.
                    auto const issue = asset.raw().get<Issue>();
                    env.trust(asset(100'000'000'000'000'000), charlie);
                    env(pay(issuer, charlie, asset(9'999'999'999'999'995)));
                    env.close();
                    auto const funded = createFundedVault(env, vault, owner, owner, asset(100));

                    auto tx = vault.withdraw(
                        {.depositor = owner, .id = funded.keylet.key, .amount = asset(51)});
                    tx[sfDestination] = charlie.human();
                    TER const expected = [&] {
                        if (refused)
                            return TER{tecNO_PERMISSION};
                        return invariantFails ? TER{tecINVARIANT_FAILED} : TER{tesSUCCESS};
                    }();
                    env(tx, Ter(expected));
                    env.close();

                    if (!isTesSuccess(expected))
                    {
                        BEAST_EXPECT(env.balance(charlie, issue) == asset(9'999'999'999'999'995));
                        BEAST_EXPECT(env.balance(funded.account, issue) == asset(100));
                        return;
                    }

                    // The vault gives up 63.75 gross to deliver 51 net. Before the amendment
                    // the fee is waived, so it gives up only the 51.
                    auto const expectedVaultBalance =
                        feeCharged ? asset(Number{3625, -2}) : asset(49);
                    auto const expectedShares =
                        feeCharged ? funded.shares(36'250'000) : funded.shares(49'000'000);

                    // Charlie receives 51 either way. 9999999999999995 + 51 = 10000000000000046
                    // does not fit in 16 digits and is stored as 1000000000000005e1, so the
                    // trust line moves by 55 rather than 51.
                    BEAST_EXPECT(env.balance(charlie, issue) == asset(10'000'000'000'000'050));
                    BEAST_EXPECT(env.balance(funded.account, issue) == expectedVaultBalance);
                    BEAST_EXPECT(
                        env.balance(owner, funded.shares.raw().get<MPTIssue>()) == expectedShares);
                    BEAST_EXPECT(env.balance(owner, issue) == asset(100));
                },
                CaseArgs{.transferRate = 1.25, .features = features});
        };
        testCoarserTrustLineWithdrawal(
            testableAmendments() - fixCleanup3_5_0 - fixLendingProtocolV1_2);
        testCoarserTrustLineWithdrawal(testableAmendments() - fixLendingProtocolV1_2);
        testCoarserTrustLineWithdrawal(testableAmendments());

        testCase(
            [this](
                Env& env,
                Account const& owner,
                Account const&,
                Account const& charlie,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU transfer fee on fixed-share third-party withdrawal");

                auto const funded = createFundedVault(env, vault, owner, owner, asset(100));
                auto const issue = asset.raw().get<Issue>();
                auto const shareIssue = funded.shares.raw().get<MPTIssue>();

                auto tx = vault.withdraw({
                    .depositor = owner,
                    .id = funded.keylet.key,
                    .amount = funded.shares(25'000'000),
                });
                tx[sfDestination] = charlie.human();
                env(tx);
                env.close();

                // The shares redeem 25 assets; the destination receives 20 net.
                BEAST_EXPECT(env.balance(charlie, issue) == asset(20));
                BEAST_EXPECT(env.balance(funded.account, issue) == asset(75));
                BEAST_EXPECT(env.balance(owner, shareIssue) == funded.shares(75'000'000));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const& owner,
                Account const& issuer,
                Account const&,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU no transfer fee on withdrawal to issuer");

                auto const funded = createFundedVault(env, vault, owner, owner, asset(100));
                auto const issue = asset.raw().get<Issue>();

                auto tx = vault.withdraw(
                    {.depositor = owner, .id = funded.keylet.key, .amount = asset(10)});
                tx[sfDestination] = issuer.human();
                env(tx);
                env.close();

                BEAST_EXPECT(env.balance(funded.account, issue) == asset(90));
                BEAST_EXPECT(env.balance(owner, issue) == asset(100));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const& owner,
                Account const&,
                Account const&,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU no transfer fee on self-withdrawal");

                auto const funded = createFundedVault(env, vault, owner, owner, asset(100));
                auto const issue = asset.raw().get<Issue>();

                env(vault.withdraw(
                    {.depositor = owner, .id = funded.keylet.key, .amount = asset(10)}));
                env.close();

                BEAST_EXPECT(env.balance(owner, issue) == asset(110));
                BEAST_EXPECT(env.balance(funded.account, issue) == asset(90));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const& owner,
                Account const&,
                Account const& charlie,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU transfer fee must fit in the vault position");

                auto const funded = createFundedVault(env, vault, owner, owner, asset(100));
                auto const issue = asset.raw().get<Issue>();

                // Delivering 81 costs 101.25 gross, more than the vault position.
                auto tx = vault.withdraw(
                    {.depositor = owner, .id = funded.keylet.key, .amount = asset(81)});
                tx[sfDestination] = charlie.human();
                env(tx, Ter{tecINSUFFICIENT_FUNDS});
                env.close();

                // Delivering 80 costs exactly the 100 held.
                tx = vault.withdraw(
                    {.depositor = owner, .id = funded.keylet.key, .amount = asset(80)});
                tx[sfDestination] = charlie.human();
                env(tx);
                env.close();

                BEAST_EXPECT(env.balance(charlie, issue) == asset(80));
                BEAST_EXPECT(env.balance(funded.account, issue) == asset(0));

                env(vault.del({.owner = owner, .id = funded.keylet.key}));
                env.close();
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const& owner,
                Account const& issuer,
                Account const& charlie,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU no transfer fee on issuer withdrawal to a third party");

                auto const funded = createFundedVault(env, vault, owner, issuer, asset(100));
                auto const issue = asset.raw().get<Issue>();

                auto tx = vault.withdraw(
                    {.depositor = issuer, .id = funded.keylet.key, .amount = asset(40)});
                tx[sfDestination] = charlie.human();
                env(tx);
                env.close();

                BEAST_EXPECT(env.balance(charlie, issue) == asset(40));
                BEAST_EXPECT(env.balance(funded.account, issue) == asset(60));
            },
            feeArgs);

        testCase(
            [this](
                Env& env,
                Account const& owner,
                Account const&,
                Account const& charlie,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU receiver limit applies to the net amount");

                // The limit fits the 40 delivered but not the 50 gross.
                env(trust(charlie, asset(40)));
                env.close();

                auto const funded = createFundedVault(env, vault, owner, owner, asset(100));
                auto const issue = asset.raw().get<Issue>();

                auto tx = vault.withdraw(
                    {.depositor = owner, .id = funded.keylet.key, .amount = asset(40)});
                tx[sfDestination] = charlie.human();
                env(tx);
                env.close();

                BEAST_EXPECT(env.balance(charlie, issue) == asset(40));
                BEAST_EXPECT(env.balance(funded.account, issue) == asset(50));
            },
            feeArgs);

        for (auto const& features :
             {testableAmendments() - fixLendingProtocolV1_2, testableAmendments()})
        {
            testCase(
                [&, this](
                    Env& env,
                    Account const& owner,
                    Account const& issuer,
                    Account const& charlie,
                    auto,
                    Vault& vault,
                    PrettyAsset const& asset,
                    auto&&...) {
                    testcase("IOU no trust line to 3rd party" + lendingFixSuffix(env));

                    auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                    env(tx);
                    env.close();

                    env(vault.deposit(
                        {.depositor = owner, .id = keylet.key, .amount = asset(100)}));
                    env.close();

                    Account const erin{"erin"};
                    env.fund(XRP(1000), erin);
                    env.close();

                    // Withdraw to 3rd party without trust line
                    auto const tx1 = [&](xrpl::Keylet keylet) {
                        auto tx = vault.withdraw(
                            {.depositor = owner, .id = keylet.key, .amount = asset(10)});
                        tx[sfDestination] = erin.human();
                        return tx;
                    }(keylet);
                    env(tx1, Ter{thirdPartyResult(env, tecNO_LINE)});
                },
                {.features = features});
        }

        testCase([&, this](
                     Env& env,
                     Account const& owner,
                     Account const& issuer,
                     Account const& charlie,
                     auto,
                     Vault& vault,
                     PrettyAsset const& asset,
                     auto&&...) {
            testcase("IOU no trust line to depositor");

            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            // reset limit, so deposit of all funds will delete the trust line
            env.trust(asset(0), owner);
            env.close();

            env(vault.deposit({.depositor = owner, .id = keylet.key, .amount = asset(200)}));
            env.close();

            auto const trustline = env.le(keylet::trustLine(owner, asset.raw().get<Issue>()));
            BEAST_EXPECT(trustline == nullptr);

            // Withdraw without trust line, will succeed
            auto const tx1 = [&](xrpl::Keylet keylet) {
                return vault.withdraw({.depositor = owner, .id = keylet.key, .amount = asset(10)});
            }(keylet);
            env(tx1);
        });

        for (auto const& features :
             {testableAmendments() - fixLendingProtocolV1_2, testableAmendments()})
        {
            testCase(
                [&, this](
                    Env& env,
                    Account const& owner,
                    Account const& issuer,
                    Account const& charlie,
                    auto vaultAccount,
                    Vault& vault,
                    PrettyAsset const& asset,
                    std::function<MPTID(xrpl::Keylet)> issuanceId) {
                    testcase("IOU non-transferable" + lendingFixSuffix(env));

                    auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                    tx[sfScale] = 0;
                    env(tx);
                    env.close();

                    // Turn on noripple on the pseudo account's trust line.
                    // Charlie's is already set.
                    env(trust(issuer, vaultAccount(keylet)["IOU"], tfSetNoRipple));

                    {
                        // Charlie cannot deposit
                        auto const tx = vault.deposit(
                            {.depositor = charlie, .id = keylet.key, .amount = asset(100)});
                        env(tx, Ter{terNO_RIPPLE});
                        env.close();
                    }

                    {
                        PrettyAsset const shares = issuanceId(keylet);
                        auto const tx1 = vault.deposit(
                            {.depositor = owner, .id = keylet.key, .amount = asset(100)});
                        env(tx1);
                        env.close();

                        // Charlie cannot receive funds
                        auto tx2 = vault.withdraw(
                            {.depositor = owner, .id = keylet.key, .amount = shares(100)});
                        tx2[sfDestination] = charlie.human();
                        env(tx2, Ter{thirdPartyResult(env, terNO_RIPPLE)});
                        env.close();

                        {
                            // Create MPToken for shares held by Charlie
                            json::Value tx{json::ValueType::Object};
                            tx[sfAccount] = charlie.human();
                            tx[sfMPTokenIssuanceID] =
                                to_string(shares.raw().get<MPTIssue>().getMptID());
                            tx[sfTransactionType] = jss::MPTokenAuthorize;
                            env(tx);
                            env.close();
                        }
                        // Behavioral shift introduced by share inheritance:
                        // before fixCleanup3_2_0 this share Payment succeeded
                        // and the underlying IOU's NoRipple restriction surfaced
                        // only later on Charlie's withdrawal (terNO_RIPPLE).
                        // Post-amendment, canTransfer reads the share's
                        // sfReferenceHolding and dispatches to the underlying IOU;
                        // rippling is disabled between owner and charlie so the
                        // share payment itself is now blocked. tecPATH_DRY is
                        // the path-find layer's translation of the underlying
                        // terNO_RIPPLE under featureMPTokensV2.
                        env(pay(owner, charlie, shares(100)), Ter{tecPATH_DRY});
                        env.close();
                    }

                    tx = vault.withdraw(
                        {.depositor = owner, .id = keylet.key, .amount = asset(100)});
                    env(tx);
                    env.close();

                    // Delete vault with zero balance
                    env(vault.del({.owner = owner, .id = keylet.key}));
                },
                {.charlieRipple = false, .features = features});
        }

        testCase(
            [&, this](
                Env& env,
                Account const& owner,
                Account const& issuer,
                Account const& charlie,
                auto const& vaultAccount,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU calculation rounding");

                auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                tx[sfScale] = 1;
                env(tx);
                env.close();

                auto const startingOwnerBalance = env.balance(owner, asset);
                BEAST_EXPECT((startingOwnerBalance.value() == STAmount{asset, 11875, -2}));

                // This operation (first deposit 100, then 3.75 x 5) is known to
                // have triggered calculation rounding errors in Number
                // (addition and division), causing the last deposit to be
                // blocked by Vault invariants.
                env(vault.deposit({.depositor = owner, .id = keylet.key, .amount = asset(100)}));

                auto const tx1 = vault.deposit(
                    {.depositor = owner, .id = keylet.key, .amount = asset(Number(375, -2))});
                for (auto i = 0; i < 5; ++i)
                {
                    env(tx1);
                }
                env.close();

                {
                    STAmount const xfer{asset, 1185, -1};
                    BEAST_EXPECT(env.balance(owner, asset) == startingOwnerBalance.value() - xfer);
                    BEAST_EXPECT(env.balance(vaultAccount(keylet), asset) == xfer);

                    auto const vault = env.le(keylet);
                    BEAST_EXPECT(vault->at(sfAssetsAvailable) == xfer);
                    BEAST_EXPECT(vault->at(sfAssetsTotal) == xfer);
                }

                // Total vault balance should be 118.5 IOU. Withdraw and delete
                // the vault to verify this exact amount was deposited and the
                // owner has matching shares
                env(vault.withdraw({
                    .depositor = owner,
                    .id = keylet.key,
                    .amount = asset(Number(1000 + (37 * 5), -1)),
                }));

                {
                    BEAST_EXPECT(env.balance(owner, asset) == startingOwnerBalance.value());
                    BEAST_EXPECT(env.balance(vaultAccount(keylet), asset) == beast::kZero);
                    auto const vault = env.le(keylet);
                    BEAST_EXPECT(vault->at(sfAssetsAvailable) == beast::kZero);
                    BEAST_EXPECT(vault->at(sfAssetsTotal) == beast::kZero);
                }

                env(vault.del({.owner = owner, .id = keylet.key}));
                env.close();
            },
            {.initialIOU = Number(11875, -2)});

        auto const [acctReserve, incReserve] = [this] -> std::pair<int, int> {
            Env const env{*this, testableAmendments()};
            return {
                env.current()->fees().accountReserve(0, 1).drops() / kDropsPerXrp.drops(),
                env.current()->fees().increment.drops() / kDropsPerXrp.drops()};
        }();

        testCase(
            [&, this](
                Env& env,
                Account const& owner,
                Account const& issuer,
                Account const& charlie,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU no trust line to depositor no reserve");
                auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                env(tx);
                env.close();

                // reset limit, so deposit of all funds will delete the trust
                // line
                env.trust(asset(0), owner);
                env.close();

                env(vault.deposit({.depositor = owner, .id = keylet.key, .amount = asset(200)}));
                env.close();

                auto const trustline = env.le(keylet::trustLine(owner, asset.raw().get<Issue>()));
                BEAST_EXPECT(trustline == nullptr);

                env(ticket::create(owner, 1));
                env.close();

                // Fail because not enough reserve to create trust line
                tx = vault.withdraw({.depositor = owner, .id = keylet.key, .amount = asset(10)});
                env(tx, Ter{tecNO_LINE_INSUF_RESERVE});
                env.close();

                env(pay(charlie, owner, XRP(incReserve)));
                env.close();

                // Withdraw can now create trust line, will succeed
                env(tx);
                env.close();
            },
            CaseArgs{.initialXRP = acctReserve + (incReserve * 4) + 1});

        testCase(
            [&, this](
                Env& env,
                Account const& owner,
                Account const& issuer,
                Account const& charlie,
                auto,
                Vault& vault,
                PrettyAsset const& asset,
                auto&&...) {
                testcase("IOU no reserve for share MPToken");
                auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
                env(tx);
                env.close();

                env(pay(owner, charlie, asset(100)));
                env.close();

                env(ticket::create(charlie, 3));
                env.close();

                // Fail because not enough reserve to create MPToken for shares
                tx = vault.deposit({.depositor = charlie, .id = keylet.key, .amount = asset(100)});
                env(tx, Ter{tecINSUFFICIENT_RESERVE});
                env.close();

                env(pay(issuer, charlie, XRP(incReserve)));
                env.close();

                // Deposit can now create MPToken, will succeed
                env(tx);
                env.close();
            },
            CaseArgs{.initialXRP = acctReserve + (incReserve * 4) + 1});
    }

public:
    void
    run() override
    {
        testSequences();
        testWithMPT();
        testWithIOU();
    }
};

BEAST_DEFINE_TESTSUITE_PRIO(VaultLifecycle, app, xrpl, 1);

}  // namespace xrpl
