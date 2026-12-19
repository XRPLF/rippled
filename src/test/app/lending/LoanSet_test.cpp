#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/LedgerTiming.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/transactors/lending/LoanSet.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

class LoanSet_test : public LoanTestBase
{
private:
    void
    testLoanSet(FeatureBitset features)
    {
        using namespace jtx;

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        struct CaseArgs
        {
            bool requireAuth = false;
            bool authorizeBorrower = false;
            int initialXRP = 1'000'000;
        };

        auto const testCase = [&, this](
                                  std::function<void(Env&, BrokerInfo const&, MPTTester&)> mptTest,
                                  std::function<void(Env&, BrokerInfo const&)> iouTest,
                                  CaseArgs args = {}) {
            Env env(*this, features);
            env.fund(XRP(args.initialXRP), issuer, lender, borrower);
            env.close();
            if (args.requireAuth)
            {
                env(fset(issuer, asfRequireAuth));
                env.close();
            }

            // We need two different asset types, MPT and IOU. Prepare MPT
            // first
            MPTTester mptt{env, issuer, kMptInitNoFund};

            auto const kNone = LedgerSpecificFlags(0);
            mptt.create({
                .flags =
                    tfMPTCanTransfer | tfMPTCanLock | (args.requireAuth ? tfMPTRequireAuth : kNone),
            });
            env.close();
            PrettyAsset const mptAsset = mptt.issuanceID();
            mptt.authorize({.account = lender});
            mptt.authorize({.account = borrower});
            env.close();
            if (args.requireAuth)
            {
                mptt.authorize({.account = issuer, .holder = lender});
                if (args.authorizeBorrower)
                    mptt.authorize({.account = issuer, .holder = borrower});
                env.close();
            }

            env(pay(issuer, lender, mptAsset(10'000'000)));
            env.close();

            // Prepare IOU
            PrettyAsset const iouAsset = issuer[iouCurrency_];
            env(trust(lender, iouAsset(10'000'000)));
            env(trust(borrower, iouAsset(10'000'000)));
            env.close();
            if (args.requireAuth)
            {
                env(trust(issuer, iouAsset(0), lender, tfSetfAuth));
                env(pay(issuer, lender, iouAsset(10'000'000)));
                if (args.authorizeBorrower)
                {
                    env(trust(issuer, iouAsset(0), borrower, tfSetfAuth));
                    env(pay(issuer, borrower, iouAsset(10'000)));
                }
            }
            else
            {
                env(pay(issuer, lender, iouAsset(10'000'000)));
                env(pay(issuer, borrower, iouAsset(10'000)));
            }
            env.close();

            // Create vaults and loan brokers
            std::array const assets{mptAsset, iouAsset};
            std::vector<BrokerInfo> brokers;
            brokers.reserve(assets.size());
            for (auto const& asset : assets)
            {
                brokers.emplace_back(createVaultAndBroker(env, asset, lender));
            }

            if (mptTest)
                mptTest(env, brokers[0], mptt);
            if (iouTest)
                iouTest(env, brokers[1]);
        };

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("MPT issuer is borrower, issuer submits");
                env(set(issuer, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));

                testcase("MPT issuer is borrower, lender submits");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(issuer),
                    Sig(sfCounterpartySignature, issuer),
                    Fee(env.current()->fees().base * 5));
            },
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("IOU issuer is borrower, issuer submits");
                env(set(issuer, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));

                testcase("IOU issuer is borrower, lender submits");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(issuer),
                    Sig(sfCounterpartySignature, issuer),
                    Fee(env.current()->fees().base * 5));
            },
            CaseArgs{.requireAuth = true});

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("MPT unauthorized borrower, borrower submits");
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecNO_AUTH});

                testcase("MPT unauthorized borrower, lender submits");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(borrower),
                    Sig(sfCounterpartySignature, borrower),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecNO_AUTH});
            },
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("IOU unauthorized borrower, borrower submits");
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecNO_AUTH});

                testcase("IOU unauthorized borrower, lender submits");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(borrower),
                    Sig(sfCounterpartySignature, borrower),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecNO_AUTH});
            },
            CaseArgs{.requireAuth = true});

        auto const [acctReserve, incReserve] = [this] -> std::pair<int, int> {
            Env const env{*this, testableAmendments()};
            return {
                env.current()->fees().accountReserve(0, 1).drops() / kDropsPerXrp.drops(),
                env.current()->fees().increment.drops() / kDropsPerXrp.drops()};
        }();

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, MPTTester& mptt) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "MPT authorized borrower, borrower submits, borrower has "
                    "no reserve");
                mptt.authorize({.account = borrower, .flags = tfMPTUnauthorize});
                env.close();

                auto const mptoken = keylet::mptoken(mptt.issuanceID(), borrower);
                auto const sleMPT1 = env.le(mptoken);
                BEAST_EXPECT(sleMPT1 == nullptr);

                // Burn some XRP
                env(noop(borrower), Fee(XRP((acctReserve * 2) + (incReserve * 2))));
                env.close();

                // Cannot create loan, not enough reserve to create MPToken
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecINSUFFICIENT_RESERVE});
                env.close();

                // Can create loan now, will implicitly create MPToken
                env(pay(issuer, borrower, XRP(incReserve)));
                env.close();
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));
                env.close();

                auto const sleMPT2 = env.le(mptoken);
                BEAST_EXPECT(sleMPT2 != nullptr);
            },
            {},
            CaseArgs{.initialXRP = (acctReserve * 2) + (incReserve * 8) + 1});

        testCase(
            {},
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "IOU authorized borrower, borrower submits, borrower has "
                    "no reserve");
                // Remove trust line from borrower to issuer
                env.trust(broker.asset(0), borrower);
                env.close();

                env(pay(borrower, issuer, broker.asset(10'000)));
                env.close();
                auto const trustline = keylet::trustLine(borrower, broker.asset.raw().get<Issue>());
                auto const sleLine1 = env.le(trustline);
                BEAST_EXPECT(sleLine1 == nullptr);

                // Burn some XRP
                env(noop(borrower), Fee(XRP((acctReserve * 2) + (incReserve * 2))));
                env.close();

                // Cannot create loan, not enough reserve to create trust line
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecNO_LINE_INSUF_RESERVE});
                env.close();

                // Can create loan now, will implicitly create trust line
                env(pay(issuer, borrower, XRP(incReserve)));
                env.close();
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));
                env.close();

                auto const sleLine2 = env.le(trustline);
                BEAST_EXPECT(sleLine2 != nullptr);
            },
            CaseArgs{.initialXRP = (acctReserve * 2) + (incReserve * 8) + 1});

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, MPTTester& mptt) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "MPT authorized borrower, borrower submits, lender has "
                    "no reserve");
                auto const mptoken = keylet::mptoken(mptt.issuanceID(), lender);
                auto const sleMPT1 = env.le(mptoken);
                BEAST_EXPECT(sleMPT1 != nullptr);

                env(pay(lender, issuer, broker.asset(sleMPT1->at(sfMPTAmount))));
                env.close();

                mptt.authorize({.account = lender, .flags = tfMPTUnauthorize});
                env.close();

                auto const sleMPT2 = env.le(mptoken);
                BEAST_EXPECT(sleMPT2 == nullptr);

                // Burn some XRP
                env(noop(lender), Fee(XRP(incReserve)));
                env.close();

                // Cannot create loan, not enough reserve to create MPToken
                env(set(borrower, broker.brokerID, principalRequest),
                    kLoanOriginationFee(broker.asset(1).value()),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecINSUFFICIENT_RESERVE});
                env.close();

                // Can create loan now, will implicitly create MPToken
                env(pay(issuer, lender, XRP(incReserve)));
                env.close();
                env(set(borrower, broker.brokerID, principalRequest),
                    kLoanOriginationFee(broker.asset(1).value()),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));
                env.close();

                auto const sleMPT3 = env.le(mptoken);
                BEAST_EXPECT(sleMPT3 != nullptr);
            },
            {},
            CaseArgs{.initialXRP = (acctReserve * 2) + (incReserve * 8) + 1});

        testCase(
            {},
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "IOU authorized borrower, borrower submits, lender has no "
                    "reserve");
                // Remove trust line from lender to issuer
                env.trust(broker.asset(0), lender);
                env.close();

                auto const trustline = keylet::trustLine(lender, broker.asset.raw().get<Issue>());
                auto const sleLine1 = env.le(trustline);
                BEAST_EXPECT(sleLine1 != nullptr);

                env(pay(lender, issuer, broker.asset(abs(sleLine1->at(sfBalance).value()))));
                env.close();
                auto const sleLine2 = env.le(trustline);
                BEAST_EXPECT(sleLine2 == nullptr);

                // Burn some XRP
                env(noop(lender), Fee(XRP(incReserve)));
                env.close();

                // Cannot create loan, not enough reserve to create trust line
                env(set(borrower, broker.brokerID, principalRequest),
                    kLoanOriginationFee(broker.asset(1).value()),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecNO_LINE_INSUF_RESERVE});
                env.close();

                // Can create loan now, will implicitly create trust line
                env(pay(issuer, lender, XRP(incReserve)));
                env.close();
                env(set(borrower, broker.brokerID, principalRequest),
                    kLoanOriginationFee(broker.asset(1).value()),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));
                env.close();

                auto const sleLine3 = env.le(trustline);
                BEAST_EXPECT(sleLine3 != nullptr);
            },
            CaseArgs{.initialXRP = (acctReserve * 2) + (incReserve * 8) + 1});

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, MPTTester& mptt) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("MPT authorized borrower, unauthorized lender");
                auto const mptoken = keylet::mptoken(mptt.issuanceID(), lender);
                auto const sleMPT1 = env.le(mptoken);
                BEAST_EXPECT(sleMPT1 != nullptr);

                env(pay(lender, issuer, broker.asset(sleMPT1->at(sfMPTAmount))));
                env.close();

                mptt.authorize({.account = lender, .flags = tfMPTUnauthorize});
                env.close();

                auto const sleMPT2 = env.le(mptoken);
                BEAST_EXPECT(sleMPT2 == nullptr);

                // Cannot create loan, lender not authorized to receive fee
                env(set(borrower, broker.brokerID, principalRequest),
                    kLoanOriginationFee(broker.asset(1).value()),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{tecNO_AUTH});
                env.close();

                // A loan without an origination fee pays the lender nothing, so
                // the lender does not have to be authorized.
                // Pre-fixLendingProtocolV1_2: the loan failed with tecNO_AUTH.
                bool const fixLending12Enabled = features[fixLendingProtocolV1_2];
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter{fixLending12Enabled ? TER{tesSUCCESS} : TER{tecNO_AUTH}});
                env.close();

                // No MPToken for lender - no authorization and no payment
                auto const sleMPT3 = env.le(mptoken);
                BEAST_EXPECT(sleMPT3 == nullptr);
            },
            {},
            CaseArgs{.requireAuth = true, .authorizeBorrower = true});

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("MPT authorized borrower, borrower submits");
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));
            },
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("IOU authorized borrower, borrower submits");
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5));
            },
            CaseArgs{.requireAuth = true, .authorizeBorrower = true});

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("MPT authorized borrower, lender submits");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(borrower),
                    Sig(sfCounterpartySignature, borrower),
                    Fee(env.current()->fees().base * 5));
            },
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();

                testcase("IOU authorized borrower, lender submits");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(borrower),
                    Sig(sfCounterpartySignature, borrower),
                    Fee(env.current()->fees().base * 5));
            },
            CaseArgs{.requireAuth = true, .authorizeBorrower = true});

        jtx::Account const alice{"alice"};
        jtx::Account const bella{"bella"};
        auto const msigSetup = [&](Env& env, Account const& account) {
            json::Value const tx1 = signers(account, 2, {{alice, 1}, {bella, 1}});
            env(tx1);
            env.close();
        };

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                msigSetup(env, lender);
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "MPT authorized borrower, borrower submits, lender "
                    "multisign");
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Msig(sfCounterpartySignature, alice, bella),
                    Fee(env.current()->fees().base * 5));
            },
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                msigSetup(env, lender);
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "IOU authorized borrower, borrower submits, lender "
                    "multisign");
                env(set(borrower, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    Msig(sfCounterpartySignature, alice, bella),
                    Fee(env.current()->fees().base * 5));
            },
            CaseArgs{.requireAuth = true, .authorizeBorrower = true});

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                msigSetup(env, borrower);
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "MPT authorized borrower, lender submits, borrower "
                    "multisign");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(borrower),
                    Msig(sfCounterpartySignature, alice, bella),
                    Fee(env.current()->fees().base * 5));
            },
            [&, this](Env& env, BrokerInfo const& broker) {
                using namespace loan;
                msigSetup(env, borrower);
                Number const principalRequest = broker.asset(1'000).value();

                testcase(
                    "IOU authorized borrower, lender submits, borrower "
                    "multisign");
                env(set(lender, broker.brokerID, principalRequest),
                    kCounterparty(borrower),
                    Msig(sfCounterpartySignature, alice, bella),
                    Fee(env.current()->fees().base * 5));
            },
            CaseArgs{.requireAuth = true, .authorizeBorrower = true});

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();
                Vault const vault{env};
                auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                tx[sfAssetsMaximum] = BrokerParameters::defaults().vaultDeposit;
                env(tx);
                env.close();

                testcase("Vault at maximum value");
                env(set(issuer, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    kInterestRate(TenthBips32(10'000)),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    Ter(tecLIMIT_EXCEEDED));
            },
            nullptr);

        testCase(
            [&, this](Env& env, BrokerInfo const& broker, auto&) {
                using namespace loan;
                Number const principalRequest = broker.asset(1'000).value();
                Vault const vault{env};
                auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                tx[sfAssetsMaximum] =
                    BrokerParameters::defaults().vaultDeposit + broker.asset(1).number();
                env(tx);
                env.close();

                testcase("Vault maximum value exceeded");
                env(set(issuer, broker.brokerID, principalRequest),
                    kCounterparty(lender),
                    kInterestRate(TenthBips32(100'000)),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 5),
                    kPaymentTotal(2),
                    kPaymentInterval(3600 * 24),
                    Ter(tecLIMIT_EXCEEDED));
            },
            nullptr);
    }

    void
    testLoanSetOriginationFeeTwoMptCreates(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;

        bool const fix340Enabled = features[fixCleanup3_4_0];
        testcase << "LoanSet: borrower and broker owner missing MPToken"
                 << (fix340Enabled ? "" : " pre-fixCleanup3_4_0");

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        Env env(*this, features);
        env.fund(XRP(1'000'000), issuer, lender, borrower);
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
        env.close();
        PrettyAsset const asset = mptt.issuanceID();
        mptt.authorize({.account = lender});
        mptt.authorize({.account = borrower});
        env.close();

        env(pay(issuer, lender, asset(10'000'000)));
        env.close();

        auto const broker = createVaultAndBroker(env, asset, lender);

        // Delete borrower's asset MPToken.
        mptt.authorize({.account = borrower, .flags = tfMPTUnauthorize});
        env.close();

        // Pay out and delete the broker owner's asset MPToken.
        auto const lenderMPToken = keylet::mptoken(mptt.issuanceID(), lender);
        auto const sleLenderMPT = env.le(lenderMPToken);
        if (!BEAST_EXPECT(sleLenderMPT))
            return;
        env(pay(lender, issuer, asset(sleLenderMPT->at(sfMPTAmount))));
        env.close();
        mptt.authorize({.account = lender, .flags = tfMPTUnauthorize});
        env.close();

        auto const borrowerMPToken = keylet::mptoken(mptt.issuanceID(), borrower);
        auto const brokerKeylet = keylet::loanBroker(broker.brokerID);
        auto const sleBrokerBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(sleBrokerBefore))
            return;
        auto const loanSequence = sleBrokerBefore->at(sfLoanSequence);
        auto const debtTotalBefore = sleBrokerBefore->at(sfDebtTotal);
        auto const loanKeylet = keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

        auto const sleVaultBefore = env.le(keylet::vault(broker.vaultID));
        if (!BEAST_EXPECT(sleVaultBefore))
            return;
        auto const assetsAvailableBefore = sleVaultBefore->at(sfAssetsAvailable);

        env(set(borrower, broker.brokerID, asset(1'000).value()),
            kLoanOriginationFee(asset(1).value()),
            kCounterparty(lender),
            Sig(sfCounterpartySignature, lender),
            Fee(env.current()->fees().base * 5),
            Ter{fix340Enabled ? TER{tesSUCCESS} : TER{tecINVARIANT_FAILED}});
        env.close();

        auto const sleBorrowerAfter = env.le(borrowerMPToken);
        auto const sleLenderAfter = env.le(lenderMPToken);
        auto const sleLoanAfter = env.le(loanKeylet);
        auto const sleBrokerAfter = env.le(brokerKeylet);
        auto const sleVaultAfter = env.le(keylet::vault(broker.vaultID));
        if (!BEAST_EXPECT(sleVaultAfter))
            return;
        if (fix340Enabled)
        {
            if (!BEAST_EXPECT(sleBorrowerAfter && sleLenderAfter && sleLoanAfter && sleBrokerAfter))
                return;
            BEAST_EXPECT(sleBorrowerAfter->at(sfMPTAmount) == 999);
            BEAST_EXPECT(sleLenderAfter->at(sfMPTAmount) == 1);
            BEAST_EXPECT(sleLoanAfter->at(sfPrincipalOutstanding) == Number{1'000});
            BEAST_EXPECT(sleBrokerAfter->at(sfLoanSequence) == loanSequence + 1);
            BEAST_EXPECT(
                sleVaultAfter->at(sfAssetsAvailable) == assetsAvailableBefore - Number{1'000});
        }
        else
        {
            // The whole transaction must roll back.
            BEAST_EXPECT(!sleBorrowerAfter);
            BEAST_EXPECT(!sleLenderAfter);
            BEAST_EXPECT(!sleLoanAfter);
            if (!BEAST_EXPECT(sleBrokerAfter))
                return;
            BEAST_EXPECT(sleBrokerAfter->at(sfLoanSequence) == loanSequence);
            BEAST_EXPECT(sleBrokerAfter->at(sfDebtTotal) == debtTotalBefore);
            BEAST_EXPECT(sleVaultAfter->at(sfAssetsAvailable) == assetsAvailableBefore);
        }
    }

    // Regression test: a Legacy Vault's broker DebtTotal must be rounded at
    // the Vault scale captured *before* this origination's AssetsTotal
    // update, not after. Origination credits AssetsTotal with the loan's
    // InterestDue; when AssetsTotal is already at its 16-digit precision
    // limit, adding InterestDue can carry into a new integer digit, which
    // forces the stored value to drop a decimal digit to stay within 16
    // significant digits (e.g. 999999.9999999999 at 10 decimal places plus
    // a positive InterestDue becomes a value with only 9 decimal places).
    // If DebtTotal were rounded at that *new*, coarser scale instead of the
    // scale the Vault had before this transaction, it would disagree with
    // develop by a unit of the old grid. This test deliberately engineers
    // that crossing and checks DebtTotal against the pre-update scale.
    void
    testLegacyDebtTotalRoundsAtPreUpdateVaultScale()
    {
        using namespace jtx;
        using namespace loan;

        testcase("LoanSet: Legacy broker DebtTotal rounds at pre-update Vault scale");

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        // 999999.9999 is just below 1,000,000; an IOU STAmount this close to
        // a power of ten always canonicalizes to a 16-digit mantissa at
        // exponent -10, so adding any positive InterestDue forces
        // AssetsTotal's integer part to grow past 1,000,000 and its stored
        // scale to drop.
        BrokerParameters const brokerParams{
            .vaultDeposit = Number{9'999'999'999LL, -4},
            .debtMax = 0,
            .coverRateMin = TenthBips32{0},
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };
        LoanParameters const loanParams{
            .account = borrower,
            .counter = lender,
            .principalRequest = Number{1'000},
            .interest = TenthBips32{percentageToTenthBips(10)},
            .payTotal = std::uint32_t{1},
            .payInterval = std::uint32_t{30 * 24 * 60 * 60},
        };

        Env env{*this, all_};

        auto const assetsTotalBefore = brokerParams.vaultDeposit;
        auto const scaleBefore = scale(assetsTotalBefore, Asset{issuer["IOU"]});
        // scale() returns the STAmount exponent, which is negative for a
        // fractional value; -10 means 10 digits after the decimal point.
        BEAST_EXPECT(scaleBefore == -10);

        auto loanResult =
            createLoan(env, AssetType::IOU, brokerParams, loanParams, issuer, lender, borrower);
        if (!BEAST_EXPECT(loanResult.has_value()) || !loanResult)
            return;
        auto const& [broker, loanKeylet, pseudoAcct] = *loanResult;

        auto const vaultSle = env.le(broker.vaultKeylet());
        auto const brokerSle = env.le(broker.brokerKeylet());
        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(vaultSle && brokerSle && loanSle))
            return;

        Number const assetsTotalAfter = vaultSle->at(sfAssetsTotal);
        auto const scaleAfter = scale(assetsTotalAfter, broker.asset.raw());
        // The crossing actually happened: AssetsTotal's stored scale got
        // coarser (its exponent moved toward zero, e.g. -10 -> -9), which is
        // the precondition for this regression to be meaningful.
        BEAST_EXPECT(assetsTotalAfter > Number{1'000'000});
        BEAST_EXPECT(scaleAfter > scaleBefore);

        // sfTotalValueOutstanding is stored at full precision (it is not
        // rounded to the vault's asset scale), so it carries the exact
        // interestDue the production code added to AssetsTotal -- unlike
        // reading AssetsTotal back and subtracting, which would already have
        // lost precision to the very rounding this test is checking.
        Number const totalValueOutstanding = loanSle->at(sfTotalValueOutstanding);
        Number const debtTotalDelta = totalValueOutstanding;
        BEAST_EXPECT(debtTotalDelta > loanParams.principalRequest);

        Number const expectedAtPreUpdateScale =
            roundToAsset(broker.asset.raw(), debtTotalDelta, scaleBefore);
        Number const wouldBeAtPostUpdateScale =
            roundToAsset(broker.asset.raw(), debtTotalDelta, scaleAfter);

        // The two roundings must actually disagree, or this test would pass
        // even with the bug (reading the scale after the AssetsTotal update)
        // reinstated.
        BEAST_EXPECT(expectedAtPreUpdateScale != wouldBeAtPostUpdateScale);
        BEAST_EXPECT(brokerSle->at(sfDebtTotal) == expectedAtPreUpdateScale);
    }

    // The broker owner is paid only when the loan carries an origination fee, so
    // only then does it have to be able to hold the vault asset. An owner whose
    // authorization was revoked is still rejected.
    void
    testLoanSetZeroFeeUnauthorizedOwner(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;

        bool const fixLending12Enabled = features[fixLendingProtocolV1_2];
        testcase << "LoanSet: broker owner cannot hold the vault asset"
                 << (fixLending12Enabled ? "" : " pre-fixLendingProtocolV1_2");

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        // MPT. The broker owner deletes its MPToken after the vault is funded.
        // An origination fee still has to reach the owner, so only the
        // zero-fee loan changes.
        {
            Env env(*this, features);
            env.fund(XRP(1'000'000), issuer, lender, borrower);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock | tfMPTRequireAuth});
            env.close();
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = lender});
            mptt.authorize({.account = borrower});
            env.close();
            mptt.authorize({.account = issuer, .holder = lender});
            mptt.authorize({.account = issuer, .holder = borrower});
            env.close();

            env(pay(issuer, lender, asset(10'000'000)));
            env.close();

            auto const broker = createVaultAndBroker(env, asset, lender);

            // Pay out and delete the broker owner's MPToken.
            auto const lenderMPToken = keylet::mptoken(mptt.issuanceID(), lender);
            auto const sleLender = env.le(lenderMPToken);
            if (!BEAST_EXPECT(sleLender))
                return;
            env(pay(lender, issuer, asset(sleLender->at(sfMPTAmount))));
            env.close();
            mptt.authorize({.account = lender, .flags = tfMPTUnauthorize});
            env.close();
            BEAST_EXPECT(!env.le(lenderMPToken));

            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kLoanOriginationFee(asset(1).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{tecNO_AUTH});
            env.close();

            auto const sleBrokerBefore = env.le(keylet::loanBroker(broker.brokerID));
            if (!BEAST_EXPECT(sleBrokerBefore))
                return;
            auto const loanKeylet = keylet::loan(
                broker.brokerID, SeqProxy::rawSequence(sleBrokerBefore->at(sfLoanSequence)));

            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{fixLending12Enabled ? TER{tesSUCCESS} : TER{tecNO_AUTH}});
            env.close();

            BEAST_EXPECT(static_cast<bool>(env.le(loanKeylet)) == fixLending12Enabled);
            // The broker owner was paid nothing, so it gained no holding.
            BEAST_EXPECT(!env.le(lenderMPToken));
        }

        // MPT. The issuer revokes the broker owner's authorization and the
        // MPToken stays. addEmptyHolding finds the MPToken, so requireAuth
        // alone rejects the loan, with or without an origination fee.
        {
            Env env(*this, features);
            env.fund(XRP(1'000'000), issuer, lender, borrower);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock | tfMPTRequireAuth});
            env.close();
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = lender});
            mptt.authorize({.account = borrower});
            env.close();
            mptt.authorize({.account = issuer, .holder = lender});
            mptt.authorize({.account = issuer, .holder = borrower});
            env.close();

            env(pay(issuer, lender, asset(10'000'000)));
            env.close();

            auto const broker = createVaultAndBroker(env, asset, lender);

            mptt.authorize({.account = issuer, .holder = lender, .flags = tfMPTUnauthorize});
            env.close();
            auto const lenderMPToken = keylet::mptoken(mptt.issuanceID(), lender);
            auto const sleLender = env.le(lenderMPToken);
            if (!BEAST_EXPECT(sleLender))
                return;
            BEAST_EXPECT(!sleLender->isFlag(lsfMPTAuthorized));

            auto const sleBrokerBefore = env.le(keylet::loanBroker(broker.brokerID));
            if (!BEAST_EXPECT(sleBrokerBefore))
                return;
            auto const loanKeylet = keylet::loan(
                broker.brokerID, SeqProxy::rawSequence(sleBrokerBefore->at(sfLoanSequence)));

            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kLoanOriginationFee(asset(1).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{tecNO_AUTH});
            env.close();

            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{tecNO_AUTH});
            env.close();

            BEAST_EXPECT(!env.le(loanKeylet));
            BEAST_EXPECT(env.le(lenderMPToken));
        }

        // IOU. The broker owner closes its trust line. A loan with a fee
        // re-creates the line through addEmptyHolding, so the zero-fee loan is
        // the only one the authorization check can block.
        {
            Env env(*this, features);
            env.fund(XRP(1'000'000), issuer, lender, borrower);
            env(fset(issuer, asfDefaultRipple));
            env.close();

            PrettyAsset const asset = issuer[iouCurrency_];
            env(trust(lender, asset(10'000'000)));
            env(trust(borrower, asset(10'000'000)));
            env.close();
            env(pay(issuer, lender, asset(10'000'000)));
            env.close();

            auto const broker = createVaultAndBroker(env, asset, lender);

            // Pay out and close the broker owner's trust line.
            auto const lenderLine = keylet::trustLine(lender, asset.raw().get<Issue>());
            if (!BEAST_EXPECT(env.le(lenderLine)))
                return;
            env(pay(lender, issuer, asset(env.balance(lender, asset.raw()).number())));
            env.close();
            env(trust(lender, asset(0)));
            env.close();
            BEAST_EXPECT(!env.le(lenderLine));

            auto const sleBrokerBefore = env.le(keylet::loanBroker(broker.brokerID));
            if (!BEAST_EXPECT(sleBrokerBefore))
                return;
            auto const loanKeylet = keylet::loan(
                broker.brokerID, SeqProxy::rawSequence(sleBrokerBefore->at(sfLoanSequence)));

            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{fixLending12Enabled ? TER{tesSUCCESS} : TER{tecNO_LINE}});
            env.close();

            BEAST_EXPECT(static_cast<bool>(env.le(loanKeylet)) == fixLending12Enabled);
            BEAST_EXPECT(!env.le(lenderLine));
        }

        // IOU, the issuer requires authorization. Without a trust line the
        // broker owner is not checked on a zero-fee loan. A trust line the
        // issuer has not authorized rejects every loan.
        {
            Env env(*this, features);
            env.fund(XRP(1'000'000), issuer, lender, borrower);
            env(fset(issuer, asfDefaultRipple));
            env(fset(issuer, asfRequireAuth));
            env.close();

            PrettyAsset const asset = issuer[iouCurrency_];
            env(trust(lender, asset(10'000'000)));
            env(trust(borrower, asset(10'000'000)));
            env.close();
            env(trust(issuer, asset(0), lender, tfSetfAuth));
            env(trust(issuer, asset(0), borrower, tfSetfAuth));
            env.close();
            env(pay(issuer, lender, asset(10'000'000)));
            env.close();

            auto const broker = createVaultAndBroker(env, asset, lender);

            // Pay out and close the broker owner's authorized trust line.
            auto const lenderLine = keylet::trustLine(lender, asset.raw().get<Issue>());
            if (!BEAST_EXPECT(env.le(lenderLine)))
                return;
            env(pay(lender, issuer, asset(env.balance(lender, asset.raw()).number())));
            env.close();
            env(trust(lender, asset(0)));
            env.close();
            BEAST_EXPECT(!env.le(lenderLine));

            // No trust line. A loan with a fee creates an unauthorized line
            // for the owner, which requireAuth rejects.
            auto loanKeylet = nextLoanKeylet(env, broker);
            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kLoanOriginationFee(asset(1).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{tecNO_AUTH});
            env.close();
            BEAST_EXPECT(!env.le(loanKeylet));
            BEAST_EXPECT(!env.le(lenderLine));

            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{fixLending12Enabled ? TER{tesSUCCESS} : TER{tecNO_LINE}});
            env.close();
            BEAST_EXPECT(static_cast<bool>(env.le(loanKeylet)) == fixLending12Enabled);
            BEAST_EXPECT(!env.le(lenderLine));

            // The broker owner opens a trust line the issuer has not
            // authorized. Every loan fails.
            env(trust(lender, asset(10'000'000)));
            env.close();
            auto const sleLine = env.le(lenderLine);
            if (!BEAST_EXPECT(sleLine))
                return;
            BEAST_EXPECT(!sleLine->isFlag(lender.id() > issuer.id() ? lsfLowAuth : lsfHighAuth));

            loanKeylet = nextLoanKeylet(env, broker);
            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kLoanOriginationFee(asset(1).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{tecNO_AUTH});
            env.close();

            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5),
                Ter{tecNO_AUTH});
            env.close();
            BEAST_EXPECT(!env.le(loanKeylet));

            // Once the issuer authorizes the line, a loan with a fee succeeds.
            env(trust(issuer, asset(0), lender, tfSetfAuth));
            env.close();
            env(set(borrower, broker.brokerID, asset(1'000).value()),
                kLoanOriginationFee(asset(1).value()),
                kCounterparty(lender),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 5));
            env.close();
            BEAST_EXPECT(env.le(loanKeylet));
        }
    }

    // LoanSet in a closed-ended vault — phase gating and maturity bound.
    void
    testLoanSetClosedEnded()
    {
        testcase("LoanSet closed-ended: phase and maturity bound");
        using namespace jtx;
        using namespace loan;
        using D = NetClock::duration;
        using Tp = NetClock::time_point;

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        // Common loan schedule used by the phase-rejection cases below.
        constexpr std::uint32_t kInterval = 3600u * 24u;  // 1 day
        constexpr std::uint32_t kTotal = 2u;

        // featureLendingProtocolV1_1 is excluded from `all_` by convention (see the comment on
        // `all_`), so callers must opt in. Closed-ended vaults are gated on this amendment; without
        // it VaultCreate returns temDISABLED and every follow-on txn sees tecNO_ENTRY.
        FeatureBitset const postFix{testableAmendments() | featureLendingProtocolV1_1};

        auto const withEnv = [&, this](FeatureBitset const& features, auto&& body) {
            Env env(*this, features);
            env.fund(XRP(1'000'000'000), issuer, lender, borrower);
            env.close();
            PrettyAsset const asset{xrpIssue(), 1'000'000};
            body(env, asset);
        };

        auto const setLoan = [&](Env& env, BrokerInfo const& broker, TER expected) {
            env(set(lender, broker.brokerID, broker.asset(100).value()),
                kCounterparty(borrower),
                Sig(sfCounterpartySignature, borrower),
                Fee(env.current()->fees().base * 5),
                kPaymentTotal(kTotal),
                kPaymentInterval(kInterval),
                Ter(expected));
            env.close();
        };

        // 1. Rejected during Subscription: the broker is created in Subscription (skipPhaseAdvance
        // = true), then LoanSet is attempted before advancing past SubscriptionDate.
        withEnv(postFix, [&](Env& env, PrettyAsset const& asset) {
            auto const broker = createVaultAndBroker(
                env,
                asset,
                lender,
                BrokerParameters{.vaultKind = VaultKind::ClosedEnded, .skipPhaseAdvance = true});
            setLoan(env, broker, tecTOO_SOON);
        });

        // 2. Rejected during Redemption: broker is set up normally (which lands the vault in
        // Investment), then advance the clock past RedemptionDate before attempting LoanSet.
        withEnv(postFix, [&](Env& env, PrettyAsset const& asset) {
            auto const broker = createVaultAndBroker(
                env, asset, lender, BrokerParameters{.vaultKind = VaultKind::ClosedEnded});
            BEAST_EXPECT(broker.redemptionDate.has_value());
            using D = NetClock::duration;
            using Tp = NetClock::time_point;
            env.close(Tp{D{*broker.redemptionDate + 1}});
            setLoan(env, broker, tecEXPIRED);
        });

        // 3. Accepted during Investment when the schedule comfortably fits before RedemptionDate.
        withEnv(postFix, [&](Env& env, PrettyAsset const& asset) {
            auto const broker = createVaultAndBroker(
                env, asset, lender, BrokerParameters{.vaultKind = VaultKind::ClosedEnded});
            setLoan(env, broker, tesSUCCESS);
        });

        // 4. Rejected during Investment when the schedule ends well past RedemptionDate. Use a
        // tight redemptionOffset and a schedule whose final payment is far beyond it.
        withEnv(postFix, [&](Env& env, PrettyAsset const& asset) {
            constexpr std::uint32_t kRedemptionOffset = 3u * 24u * 3600u;
            auto const broker = createVaultAndBroker(
                env,
                asset,
                lender,
                BrokerParameters{
                    .vaultKind = VaultKind::ClosedEnded,
                    .redemptionOffset = kRedemptionOffset,
                });
            env(set(lender, broker.brokerID, broker.asset(100).value()),
                kCounterparty(borrower),
                Sig(sfCounterpartySignature, borrower),
                Fee(env.current()->fees().base * 5),
                kPaymentTotal(10u),
                kPaymentInterval(kInterval),
                Ter(tecNO_PERMISSION));
            env.close();
        });

        // 5. A vault whose Investment window is exactly the minimum can originate a minimum
        // loan at the start of Investment, and rejects the same schedule once StartDate no
        // longer leaves the required gap. Env::close rounds to the close time resolution, so
        // the test reads env.now() and never pins an unrounded instant. With fixLendingProtocolV1_2
        // the gap also covers the grace period, and the minimum window grows to match.
        struct MinPeriodCase
        {
            FeatureBitset features;
            std::uint32_t minInvestmentPeriod{};
            // Seconds a minimum loan needs between StartDate and RedemptionDate.
            std::uint32_t minScheduleLength{};
        };
        for (auto const& testCase : {
                 MinPeriodCase{
                     .features = postFix - fixLendingProtocolV1_2,
                     .minInvestmentPeriod = kLegacyMinInvestmentPeriod,
                     .minScheduleLength =
                         lending::kMinLoanPaymentInterval + kLegacyLoanRedemptionBuffer,
                 },
                 MinPeriodCase{
                     .features = postFix,
                     .minInvestmentPeriod = kMinInvestmentPeriod,
                     .minScheduleLength = lending::kMinLoanPaymentInterval +
                         lending::kMinLoanGracePeriod + kLoanRedemptionBuffer,
                 },
             })
        {
            withEnv(testCase.features, [&](Env& env, PrettyAsset const& asset) {
                auto const broker = createVaultAndBroker(
                    env,
                    asset,
                    lender,
                    BrokerParameters{
                        .vaultKind = VaultKind::ClosedEnded,
                        .subscriptionOffset = 300u,
                        .redemptionOffset = testCase.minInvestmentPeriod,
                        .skipPhaseAdvance = true,
                    });
                BEAST_EXPECT(broker.subscriptionDate.has_value());
                BEAST_EXPECT(broker.redemptionDate.has_value());

                auto const red = *broker.redemptionDate;
                auto const startDate = [&] { return env.now().time_since_epoch().count(); };
                auto const minLoan = [&](TER expected) {
                    env(set(lender, broker.brokerID, broker.asset(100).value()),
                        kCounterparty(borrower),
                        Sig(sfCounterpartySignature, borrower),
                        Fee(env.current()->fees().base * 5),
                        kPaymentTotal(1u),
                        kPaymentInterval(lending::kMinLoanPaymentInterval),
                        kGracePeriod(lending::kMinLoanGracePeriod),
                        Ter(expected));
                    env.close();
                };

                // First Investment ledger: the minimum schedule still clears the gap.
                env.close(Tp{D{*broker.subscriptionDate + 1}});
                BEAST_EXPECT(startDate() > *broker.subscriptionDate);
                BEAST_EXPECT(startDate() + testCase.minScheduleLength <= red);
                minLoan(tesSUCCESS);

                // Still Investment, but the minimum schedule no longer clears the gap.
                while (startDate() + testCase.minScheduleLength <= red)
                    env.close();
                BEAST_EXPECT(startDate() < red);
                minLoan(tecNO_PERMISSION);
            });
        }
    }

    // The maturity bound of a closed-ended LoanSet, at its exact boundary, with and without
    // fixLendingProtocolV1_2. isValidClosedEndedLoanSchedule describes both bounds.
    void
    testLoanSetClosedEndedMaturityBound()
    {
        testcase("LoanSet closed-ended: maturity bound");
        using namespace jtx;
        using namespace loan;

        Account const lender{"lender"};
        Account const borrower{"borrower"};
        FeatureBitset const postFix{testableAmendments() | featureLendingProtocolV1_1};
        FeatureBitset const preFix{postFix - fixLendingProtocolV1_2};
        constexpr std::uint32_t kGrace = 3600u;
        // More than one payment, and a grace period that differs from the interval, so a bound
        // that drops or mixes up a term gives a different result.
        constexpr std::uint32_t kPayments = 2u;
        // The Investment period before `gap` is added. Close times are even numbers of seconds,
        // so an even period splits into kPayments equal intervals.
        constexpr std::uint32_t kInvestmentPeriod = 365u * 24u * 3600u;

        // Submits a loan whose final payment is due `gap` seconds before RedemptionDate and
        // returns the result from the closed ledger. The result on submit is ignored because
        // it uses an earlier StartDate and can differ at the boundary. Without `grace` the
        // transaction leaves GracePeriod out.
        auto const submitLoan = [&, this](
                                    FeatureBitset const& features,
                                    std::uint32_t gap,
                                    std::optional<std::uint32_t> grace) -> std::optional<TER> {
            Env env(*this, features);
            env.fund(XRP(1'000'000'000), lender, borrower);
            env.close();
            PrettyAsset const asset{xrpIssue(), 1'000'000};
            auto const broker = createVaultAndBroker(
                env,
                asset,
                lender,
                BrokerParameters{
                    .vaultKind = VaultKind::ClosedEnded,
                    .redemptionOffset = kInvestmentPeriod + gap,
                });
            auto const finalDueDate = *broker.redemptionDate - gap;
            // LoanSet takes StartDate from the clock of the closing ledger.
            auto const startDate = getClosingLedgerTime(env).time_since_epoch().count();
            auto const interval = (finalDueDate - startDate) / kPayments;
            auto loanSet = set(lender, broker.brokerID, broker.asset(100).value());
            if (grace)
                loanSet[sfGracePeriod] = *grace;

            env(loanSet,
                kCounterparty(borrower),
                Sig(sfCounterpartySignature, borrower),
                Fee(env.current()->fees().base * 5),
                kPaymentTotal(kPayments),
                kPaymentInterval(interval),
                Ter(std::ignore));
            return TER::fromInt(env.meta()->getFieldU8(sfTransactionResult));
        };
        // The gap a loan without GracePeriod needs, which counts the default grace period.
        constexpr std::uint32_t kDefaultGraceGap =
            LoanSet::kDefaultGracePeriod + kLoanRedemptionBuffer;

        auto const preFixAtBound = submitLoan(preFix, kLegacyLoanRedemptionBuffer, kGrace);
        auto const preFixInsideBound = submitLoan(preFix, kLegacyLoanRedemptionBuffer - 1, kGrace);
        auto const postFixAtBound = submitLoan(postFix, kGrace + kLoanRedemptionBuffer, kGrace);
        auto const postFixInsideBound =
            submitLoan(postFix, kGrace + kLoanRedemptionBuffer - 1, kGrace);
        // The tightest schedule the legacy bound accepts.
        auto const postFixAtLegacyBound = submitLoan(postFix, kLegacyLoanRedemptionBuffer, kGrace);
        auto const defaultGraceAtBound = submitLoan(postFix, kDefaultGraceGap, std::nullopt);
        auto const defaultGraceInsideBound =
            submitLoan(postFix, kDefaultGraceGap - 1, std::nullopt);

        BEAST_EXPECT(preFixAtBound == tesSUCCESS);
        BEAST_EXPECT(preFixInsideBound == tecNO_PERMISSION);
        BEAST_EXPECT(postFixAtBound == tesSUCCESS);
        BEAST_EXPECT(postFixInsideBound == tecNO_PERMISSION);
        BEAST_EXPECT(postFixAtLegacyBound == tecNO_PERMISSION);
        BEAST_EXPECT(defaultGraceAtBound == tesSUCCESS);
        BEAST_EXPECT(defaultGraceInsideBound == tecNO_PERMISSION);
    }

    // A vault with the shortest Investment period has to fit the shortest loan even when the
    // loan starts two coarsest resolutions after SubscriptionDate, the latest possible start.
    //
    // Env always closes ledgers at the finest resolution, so the test closes ledgers until
    // StartDate reaches that instant. The schedule check only looks at StartDate.
    void
    testLoanSetClosedEndedMinInvestmentPeriod()
    {
        testcase("LoanSet closed-ended: minimum Investment period at the coarsest resolution");
        using namespace jtx;
        using namespace loan;

        Account const lender{"lender"};
        Account const borrower{"borrower"};
        FeatureBitset const features{testableAmendments() | featureLendingProtocolV1_1};
        // Seconds from SubscriptionDate to the latest StartDate of a loan originated in the
        // first Investment ledger, as derived at kMinInvestmentPeriod.
        constexpr std::uint32_t kLatestStartOffset =
            (2 * std::ranges::max(kLedgerPossibleTimeResolutions)).count();

        // Creates a vault with the shortest Investment period and submits a single-payment
        // loan with the shortest grace period whose StartDate is kLatestStartOffset after
        // SubscriptionDate. Returns the result from the closed ledger.
        auto const submitLoanAtLatestStart = [&,
                                              this](std::uint32_t interval) -> std::optional<TER> {
            Env env(*this, features);
            env.fund(XRP(1'000'000'000), lender, borrower);
            env.close();
            PrettyAsset const asset{xrpIssue(), 1'000'000};
            auto const broker = createVaultAndBroker(
                env,
                asset,
                lender,
                BrokerParameters{
                    .vaultKind = VaultKind::ClosedEnded,
                    .subscriptionOffset = 300u,
                    .redemptionOffset = kMinInvestmentPeriod,
                    .skipPhaseAdvance = true,
                });
            // LoanSet takes StartDate from the clock of the closing ledger.
            NetClock::time_point const latestStart{
                NetClock::duration{*broker.subscriptionDate + kLatestStartOffset}};
            while (getClosingLedgerTime(env) < latestStart)
                env.close();

            env(set(lender, broker.brokerID, broker.asset(100).value()),
                kCounterparty(borrower),
                Sig(sfCounterpartySignature, borrower),
                Fee(env.current()->fees().base * 5),
                kPaymentTotal(1u),
                kPaymentInterval(interval),
                kGracePeriod(lending::kMinLoanGracePeriod),
                Ter(std::ignore));

            return TER::fromInt(env.meta()->getFieldU8(sfTransactionResult));
        };

        auto const shortestLoan = submitLoanAtLatestStart(lending::kMinLoanPaymentInterval);
        // A loan one second longer does not fit, so the period has no slack.
        auto const longerLoan = submitLoanAtLatestStart(lending::kMinLoanPaymentInterval + 1);

        BEAST_EXPECT(shortestLoan == tesSUCCESS);
        BEAST_EXPECT(longerLoan == tecNO_PERMISSION);
    }

    // LoanSet used to call canAddHolding unconditionally, so an existing
    // borrower line still failed with terNO_RIPPLE after the issuer cleared
    // DefaultRipple. After fixCleanup3_4_0, skip that gate when the holding
    // already exists.
    void
    testLoanSetExistingLineAfterIssuerClearsDefaultRipple()
    {
        using namespace jtx;
        using namespace loan;

        auto const run = [this](FeatureBitset features, TER expected) {
            testcase(
                std::string(
                    "LoanSet existing borrower line after issuer "
                    "clears asfDefaultRipple (") +
                (features[fixCleanup3_4_0] ? "post" : "pre") + "-fixCleanup3_4_0)");

            Env env(*this, features);
            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            env.fund(XRP(10'000), issuer, lender, borrower);
            env.close();
            env(fset(issuer, asfDefaultRipple));
            env.close();

            PrettyAsset const usd{issuer["USD"]};
            env(trust(lender, usd(10'000'000)));
            env(trust(borrower, usd(10'000'000)));
            env.close();
            env(pay(issuer, lender, usd(2'000'000)));
            env(pay(issuer, borrower, usd(1'000)));
            env.close();
            BEAST_EXPECT(env.le(keylet::trustLine(borrower.id(), usd.raw().get<Issue>())));

            auto const broker = createVaultAndBroker(env, usd, lender);

            env(fclear(issuer, asfDefaultRipple));
            env.close();

            Number const destBefore = env.balance(borrower, usd.raw()).number();
            env(set(borrower, broker.brokerID, usd(100).value()),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 2),
                Ter(expected));
            env.close();

            Number const destAfter = env.balance(borrower, usd.raw()).number();
            if (isTesSuccess(expected))
            {
                BEAST_EXPECT(destAfter == destBefore + Number{100});
            }
            else
            {
                BEAST_EXPECT(destAfter == destBefore);
            }
        };

        run(all_ - fixCleanup3_4_0, terNO_RIPPLE);
        run(all_, tesSUCCESS);
    }

    void
    testFixedPrecisionLoanSet()
    {
        using namespace jtx;
        using namespace loan;

        testcase("FixedPrecision LoanSet");

        FeatureBitset const features{all_ | featureLendingProtocolV1_1};
        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};
        Env env{*this, features};
        env.fund(XRP(100'000), issuer, lender, borrower);
        env.close();

        PrettyAsset const iou = issuer["IOU"];
        Number const trustLimit{10, 10};
        env(trust(lender, iou(trustLimit)));
        env(trust(borrower, iou(trustLimit)));

        Number const openLimit{9, 9};
        env(pay(issuer, lender, iou(openLimit)));

        Vault const vault{env};
        auto [createTx, vaultKeylet, subscriptionDate] =
            vault.createClosedEnded({.owner = lender, .asset = iou});
        std::uint8_t const vaultScale{6};
        createTx[sfScale] = vaultScale;
        env(createTx);

        Number const principal{100};
        TenthBips32 const interestRate{100'000};
        constexpr std::uint32_t paymentTotal = 2;
        constexpr std::uint32_t paymentInterval = 24 * 60 * 60;
        // The loan's scale mirrors the vault's: 6 fractional digits, expressed
        // as a negative exponent.
        std::int32_t const loanScale{-6};
        auto const properties = computeLoanProperties(
            env.current()->rules(),
            iou.raw(),
            principal,
            interestRate,
            paymentInterval,
            paymentTotal,
            TenthBips16{0},
            loanScale);
        Number const interestDue = properties.loanState.interestDue;
        BEAST_EXPECT(interestDue > beast::kZero);
        BEAST_EXPECT(properties.loanScale == loanScale);

        Number const deposit = openLimit - interestDue;
        env(vault.deposit({.depositor = lender, .id = vaultKeylet.key, .amount = iou(deposit)}));
        vault.closePastSubscription(subscriptionDate);

        auto const brokerKeylet =
            keylet::loanBroker(lender.id(), SeqProxy::rawSequence(env.seq(lender)));
        env(loan_broker::set(lender, vaultKeylet.key));
        env.close();

        auto const fee = Fee(env.current()->fees().base * 2);
        Number const offGrid{1, -7};
        auto const rejectedOffGrid = [&](auto const& field) {
            env(set(borrower, brokerKeylet.key, principal),
                field(offGrid),
                Sig(sfCounterpartySignature, lender),
                fee,
                Ter(tecPRECISION_LOSS));
        };

        env(set(borrower, brokerKeylet.key, offGrid),
            Sig(sfCounterpartySignature, lender),
            fee,
            Ter(tecPRECISION_LOSS));
        rejectedOffGrid(kLoanOriginationFee);
        rejectedOffGrid(kLoanServiceFee);
        rejectedOffGrid(kLatePaymentFee);
        rejectedOffGrid(kClosePaymentFee);

        auto const makeLoan = [&](TER expected) {
            env(set(borrower, brokerKeylet.key, principal),
                kInterestRate(interestRate),
                kPaymentTotal(paymentTotal),
                kPaymentInterval(paymentInterval),
                Sig(sfCounterpartySignature, lender),
                fee,
                Ter(expected));
            env.close();
        };

        makeLoan(tesSUCCESS);
        auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
        {
            auto const loan = env.le(loanKeylet);
            BEAST_EXPECT(loan);
            if (loan)
            {
                BEAST_EXPECT(loan->at(sfLoanScale) == loanScale);
                BEAST_EXPECT(loan->at(sfPeriodicPayment) == properties.periodicPayment);
            }
        }
        {
            auto const vaultSle = env.le(vaultKeylet);
            BEAST_EXPECT(vaultSle);
            if (vaultSle)
            {
                BEAST_EXPECT(vaultSle->at(sfAssetsTotal) == deposit);
                BEAST_EXPECT(vaultSle->at(sfYieldUnrealized) == interestDue);
            }
        }
        checkFixedPrecisionVaultAssetsDeployed(
            *this, env, vaultKeylet, {brokerKeylet}, {loanKeylet}, "after LoanSet origination");

        // The first LoanSet puts AssetsTotal + YieldUnrealized exactly at the
        // Open-zone ceiling. A second loan's InterestDue is therefore rejected.
        makeLoan(tecLIMIT_EXCEEDED);
    }

    void
    testPrincipalRequestedOutOfRange(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;

        bool const withFix = features[fixCleanup3_5_0];
        testcase(
            std::string("LoanSet PrincipalRequested out of range for the asset (") +
            (withFix ? "post" : "pre") + "-fixCleanup3_5_0)");

        Env env(*this, features);
        Account const lender{"lender"};
        Account const borrower{"borrower"};
        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const xrp{xrpIssue(), 1'000'000};
        auto const broker = createVaultAndBroker(env, xrp, lender);

        // Without the fix, the representability check in preclaim throws for
        // XRP above STAmount::kMaxNativeN.
        auto const ownerCount = env.ownerCount(borrower);
        Number const maxXrp{static_cast<std::int64_t>(STAmount::kMaxNativeN)};
        env(set(borrower, broker.brokerID, maxXrp + 1),
            Sig(sfCounterpartySignature, lender),
            Fee(env.current()->fees().base * 2),
            Ter(withFix ? TER{tecPRECISION_LOSS} : TER{tefEXCEPTION}));
        env.close();
        BEAST_EXPECT(env.ownerCount(borrower) == ownerCount);
    }

    // A LoanSet at a tiny InterestRate with a short PaymentInterval, where
    // r * n is just above the threshold at which computePowerMinusOneHybrid
    // leaves the series expansion for the closed form power(1 + r, n) - 1.
    // Rounding 1 + r to a Number keeps only about eight digits of r, so the
    // pre-fixLendingProtocolV1_2 payment factor is far off: the interest is about
    // twelve times too high at InterestRate 2 and negative at InterestRate 3, where
    // the LoanSet fails with tecPRECISION_LOSS. With the amendment the factor
    // is exact and the interest is the true value rounded up to the loan
    // scale.
    void
    testLoanSetTinyInterestRateShortInterval(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;

        bool const withFix = features[fixLendingProtocolV1_2];
        testcase(
            std::string("LoanSet tiny interest rate with a short interval (") +
            (withFix ? "post" : "pre") + "-fixLendingProtocolV1_2)");

        Number const principal{1'000};
        std::uint32_t const paymentTotal = 50;
        std::uint32_t const paymentInterval = 60;

        struct Case
        {
            TenthBips32 interestRate;
            TER expectedTer;
            // TotalValueOutstanding - PrincipalOutstanding, if the loan is
            // created.
            Number expectedInterest;
        };
        // The 100,000 vault deposit sets this loan scale, which every expected
        // interest below is expressed in.
        std::int32_t const loanScale = -10;
        // True interest: 0.00000097031963500... at InterestRate 2 and
        // 0.00000145547945273... at InterestRate 3. The fixed values are
        // those rounded up to the loan scale.
        std::array<Case, 2> const cases = withFix
            ? std::array{
                  Case{
                      .interestRate = TenthBips32{2},
                      .expectedTer = tesSUCCESS,
                      .expectedInterest = Number{9'704, loanScale},
                  },
                  Case{
                      .interestRate = TenthBips32{3},
                      .expectedTer = tesSUCCESS,
                      .expectedInterest = Number{14'555, loanScale},
                  },
              }
            : std::array{
                  Case{
                      .interestRate = TenthBips32{2},
                      .expectedTer = tesSUCCESS,
                      .expectedInterest = Number{113'770, loanScale},
                  },
                  Case{
                      .interestRate = TenthBips32{3},
                      .expectedTer = tecPRECISION_LOSS,
                      .expectedInterest = Number{},
                  },
              };

        for (auto const& c : cases)
        {
            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};
            PrettyAsset const iou = createFundedRippleIouAsset(env, issuer, lender, borrower);
            auto const broker = createVaultAndBroker(
                env,
                iou,
                lender,
                {.vaultDeposit = 100'000, .debtMax = 0, .managementFeeRate = TenthBips16{0}});

            auto const brokerSle = env.le(broker.brokerKeylet());
            if (!BEAST_EXPECT(brokerSle))
                return;
            auto const loanKeylet =
                keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

            env(set(borrower, broker.brokerID, principal),
                Sig(sfCounterpartySignature, lender),
                kInterestRate(c.interestRate),
                kPaymentTotal(paymentTotal),
                kPaymentInterval(paymentInterval),
                Fee(env.current()->fees().base * 2),
                Ter(c.expectedTer));
            env.close();

            auto const loanSle = env.le(loanKeylet);
            if (!isTesSuccess(c.expectedTer))
            {
                BEAST_EXPECT(!loanSle);
                continue;
            }
            if (!BEAST_EXPECT(loanSle))
                continue;

            BEAST_EXPECT(loanSle->at(sfLoanScale) == loanScale);
            Number const totalValue = loanSle->at(sfTotalValueOutstanding);
            Number const interest = totalValue - Number{loanSle->at(sfPrincipalOutstanding)};
            BEAST_EXPECTS(
                interest == c.expectedInterest,
                "InterestRate " + std::to_string(c.interestRate.value()) + ": interest is " +
                    to_string(interest));
            // The scheduled payments always cover the principal.
            BEAST_EXPECT(Number{loanSle->at(sfPeriodicPayment)} * paymentTotal > principal);
        }
    }

public:
    void
    run() override
    {
        for (auto const& features : jtx::amendmentCombinations(
                 {fixCleanup3_1_3, fixCleanup3_2_0, featureMPTokensV2}, all_))
            testLoanSet(features);

        testLoanSetClosedEnded();
        testLoanSetClosedEndedMaturityBound();
        testLoanSetClosedEndedMinInvestmentPeriod();
        testFixedPrecisionLoanSet();
        testLoanSetExistingLineAfterIssuerClearsDefaultRipple();
        testLoanSetOriginationFeeTwoMptCreates(all_);
        testLoanSetOriginationFeeTwoMptCreates(all_ - fixCleanup3_4_0);
        testLegacyDebtTotalRoundsAtPreUpdateVaultScale();

        testPrincipalRequestedOutOfRange(all_);
        testPrincipalRequestedOutOfRange(all_ - fixCleanup3_5_0);

        testLoanSetTinyInterestRateShortInterval(all_);
        testLoanSetTinyInterestRateShortInterval(all_ - fixLendingProtocolV1_2);

        testLoanSetZeroFeeUnauthorizedOwner(all_);
        testLoanSetZeroFeeUnauthorizedOwner(all_ - fixLendingProtocolV1_2);
    }
};

BEAST_DEFINE_TESTSUITE(LoanSet, tx, xrpl);

}  // namespace xrpl::test
