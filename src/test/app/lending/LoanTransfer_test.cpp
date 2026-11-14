#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace xrpl::test {

namespace {

// The terms of the loan a LoanTransfer test originates.
struct LoanTerms
{
    STAmount principal = jtx::XRP(500).value();
    std::uint32_t interestRate = 5'000;
    std::uint32_t paymentTotal = 12;
    std::uint32_t paymentInterval = 30 * 24 * 60 * 60;
};

}  // namespace

class LoanTransfer_test : public LoanTestBase
{
    // Two XRP vaults, each with a LoanBroker, and one Loan on the first broker.
    struct Market
    {
        Keylet vaultA;
        Keylet vaultB;
        Keylet brokerA;
        Keylet brokerB;
        Keylet loan;
    };

    jtx::Account const ownerA_{"ownerA"};
    jtx::Account const ownerB_{"ownerB"};
    jtx::Account const depositor_{"depositor"};
    jtx::Account const borrower_{"borrower"};

    void
    fundAccounts(jtx::Env& env)
    {
        using namespace jtx;
        env.fund(XRP(1'000'000), ownerA_, ownerB_, depositor_, borrower_);
        env.close();
    }

    static Keylet
    makeVault(
        jtx::Env& env,
        jtx::Account const& owner,
        jtx::Account const& depositor,
        STAmount const& deposit)
    {
        using namespace jtx;
        Vault const vault{env};
        auto [tx, keylet] = vault.create({.owner = owner, .asset = deposit.asset()});
        env(tx);
        env.close();
        if (deposit != beast::kZero)
            env(vault.deposit({.depositor = depositor, .id = keylet.key, .amount = deposit}));
        env.close();
        return keylet;
    }

    template <class... Fn>
    static Keylet
    makeBroker(jtx::Env& env, jtx::Account const& owner, Keylet const& vault, Fn&&... fn)
    {
        using namespace jtx;
        auto const keylet = keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
        env(loan_broker::set(owner, vault.key), std::forward<Fn>(fn)...);
        env.close();
        return keylet;
    }

    static Keylet
    makeLoan(
        jtx::Env& env,
        jtx::Account const& owner,
        jtx::Account const& borrower,
        Keylet const& broker,
        LoanTerms const& terms)
    {
        using namespace jtx;
        std::uint32_t const sequence = env.le(broker)->at(sfLoanSequence);
        env(loan::set(borrower, broker.key, terms.principal),
            loan::kInterestRate(TenthBips32(terms.interestRate)),
            loan::kGracePeriod(60),
            loan::kPaymentInterval(terms.paymentInterval),
            loan::kPaymentTotal(terms.paymentTotal),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        return keylet::loan(broker.key, SeqProxy::rawSequence(sequence));
    }

    Market
    makeMarket(jtx::Env& env, jtx::Account const& ownerB, LoanTerms const& terms = {})
    {
        using namespace jtx;
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, ownerB, depositor_, XRP(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(env, ownerB, vaultB);
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, terms);
        return {vaultA, vaultB, brokerA, brokerB, loan};
    }

    static Number
    exposureOf(jtx::Env& env, Market const& m)
    {
        return loanVaultExposure(env.le(m.vaultA), env.le(m.loan));
    }

    static bool
    inDirectory(jtx::Env& env, AccountID const& owner, SLE const& entry, SF_UINT64 const& node)
    {
        auto const page = env.le(keylet::page(keylet::ownerDir(owner), entry.at(node)));
        if (!page)
            return false;
        for (auto const& index : page->getFieldV256(sfIndexes))
        {
            if (index == entry.key())
                return true;
        }
        return false;
    }

    // A transfer from broker A to broker B submitted by ownerA.
    [[nodiscard]] json::Value
    transferTx(Market const& m) const
    {
        return jtx::loan::transfer(ownerA_, m.loan.key, m.brokerB.key);
    }

    void
    testDisabled()
    {
        testcase("disabled");
        using namespace jtx;

        Env env(*this, all_ - featureStructuredCredit);
        fundAccounts(env);

        env(loan::transfer(ownerA_, uint256{1}, uint256{2}), Ter(temDISABLED));
    }

    void
    testTransferSameOwner()
    {
        testcase("transfer between brokers of one owner");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);

        auto const exposure = exposureOf(env, m);
        auto const vaultA = env.le(m.vaultA);
        auto const vaultB = env.le(m.vaultB);
        auto const brokerA = env.le(m.brokerA);
        auto const brokerB = env.le(m.brokerB);
        auto const loanBefore = env.le(m.loan);
        auto const borrowerNode = loanBefore->at(sfOwnerNode);

        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key));
        env.close();

        auto const loan = env.le(m.loan);
        if (!BEAST_EXPECT(loan))
            return;
        BEAST_EXPECT(loan->at(sfLoanBrokerID) == m.brokerB.key);
        BEAST_EXPECT(loan->at(sfOwnerNode) == borrowerNode);
        BEAST_EXPECT(inDirectory(env, env.le(m.brokerB)->at(sfAccount), *loan, sfLoanBrokerNode));
        BEAST_EXPECT(!inDirectory(env, brokerA->at(sfAccount), *loanBefore, sfLoanBrokerNode));
        BEAST_EXPECT(inDirectory(env, borrower_.id(), *loan, sfOwnerNode));

        BEAST_EXPECT(env.le(m.vaultA)->at(sfAssetsTotal) == vaultA->at(sfAssetsTotal));
        BEAST_EXPECT(env.le(m.vaultB)->at(sfAssetsTotal) == vaultB->at(sfAssetsTotal));
        BEAST_EXPECT(
            env.le(m.vaultA)->at(sfAssetsAvailable) == vaultA->at(sfAssetsAvailable) + exposure);
        BEAST_EXPECT(
            env.le(m.vaultB)->at(sfAssetsAvailable) == vaultB->at(sfAssetsAvailable) - exposure);
        BEAST_EXPECT(env.le(m.brokerA)->at(sfDebtTotal) == brokerA->at(sfDebtTotal) - exposure);
        BEAST_EXPECT(env.le(m.brokerB)->at(sfDebtTotal) == brokerB->at(sfDebtTotal) + exposure);
        BEAST_EXPECT(env.le(m.brokerA)->at(sfOwnerCount) == brokerA->at(sfOwnerCount) - 1);
        BEAST_EXPECT(env.le(m.brokerB)->at(sfOwnerCount) == brokerB->at(sfOwnerCount) + 1);
    }

    // Two closed-ended vaults of `deposit`'s asset past their Subscription phase, each with a
    // LoanBroker of ownerA, and one Loan on the first broker.
    Market
    makeClosedEndedMarket(
        jtx::Env& env,
        STAmount const& deposit,
        std::optional<std::uint8_t> scaleB = std::nullopt)
    {
        using namespace jtx;
        Vault const vault{env};
        auto [txA, vaultA, subA] =
            vault.createClosedEnded({.owner = ownerA_, .asset = deposit.asset()});
        env(txA);
        auto [txB, vaultB, subB] =
            vault.createClosedEnded({.owner = ownerA_, .asset = deposit.asset()});
        if (scaleB)
            txB[sfScale] = *scaleB;
        env(txB);
        env.close();
        env(vault.deposit({.depositor = depositor_, .id = vaultA.key, .amount = deposit}));
        env(vault.deposit({.depositor = depositor_, .id = vaultB.key, .amount = deposit}));
        env.close();
        vault.closePastSubscription(std::max(subA, subB));

        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(env, ownerA_, vaultB);
        // A closed-ended vault's loans must end inside its investment window.
        auto const loan = makeLoan(
            env,
            ownerA_,
            borrower_,
            brokerA,
            {.principal = STAmount{deposit.asset(), 500}, .paymentInterval = 3'600});
        return {vaultA, vaultB, brokerA, brokerB, loan};
    }

    // Funds the accounts with an IOU of a new issuer and returns 10'000 of it.
    STAmount
    fundIou(jtx::Env& env)
    {
        using namespace jtx;
        Account const issuer{"issuer"};
        fundAccounts(env);
        env.fund(XRP(1'000), issuer);
        env.close();
        PrettyAsset const iou = issuer[iouCurrency_];
        env(trust(ownerA_, iou(1'000'000)));
        env(trust(depositor_, iou(1'000'000)));
        env(trust(borrower_, iou(1'000'000)));
        env.close();
        env(pay(issuer, depositor_, iou(100'000)));
        env.close();
        return iou(10'000);
    }

    // Replaces a ledger entry in the open ledger with a copy changed by `change`.
    template <class Fn>
    void
    changeEntry(jtx::Env& env, Keylet const& keylet, Fn&& change)
    {
        BEAST_EXPECT(env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal) {
            auto const sle = view.read(keylet);
            if (!sle)
                return false;
            auto const replacement = std::make_shared<SLE>(*sle);
            change(*replacement);
            view.rawReplace(replacement);
            return true;
        }));
    }

    void
    testTransferCashBasis()
    {
        testcase("transfer between cash-basis vaults");
        using namespace jtx;

        Env env(*this, (all_ | featureLendingProtocolV1_1) - featureLendingProtocolV1_2);
        fundAccounts(env);
        auto const m = makeClosedEndedMarket(env, XRP(10'000));
        BEAST_EXPECT(getVaultVersion(env.le(m.vaultA)) == VaultVersion::CashBasis);

        auto const principal = env.le(m.loan)->at(sfPrincipalOutstanding);
        BEAST_EXPECT(exposureOf(env, m) == principal);
        auto const availableB = env.le(m.vaultB)->at(sfAssetsAvailable);

        env(transferTx(m));
        env.close();
        BEAST_EXPECT(env.le(m.loan)->at(sfLoanBrokerID) == m.brokerB.key);
        BEAST_EXPECT(env.le(m.vaultB)->at(sfAssetsAvailable) == availableB - principal);
    }

    void
    testTransferFixedPrecision()
    {
        testcase("transfer between FixedPrecision vaults");
        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        fundAccounts(env);
        auto const m = makeClosedEndedMarket(env, XRP(10'000));
        auto const vaultA = env.le(m.vaultA);
        auto const vaultB = env.le(m.vaultB);
        auto const brokerA = env.le(m.brokerA);
        auto const brokerB = env.le(m.brokerB);
        auto const loan = env.le(m.loan);
        BEAST_EXPECT(getVaultVersion(vaultA) == VaultVersion::FixedPrecision);
        BEAST_EXPECT(getVaultVersion(vaultB) == VaultVersion::FixedPrecision);

        Number const principal = loan->at(sfPrincipalOutstanding);
        Number const interest =
            loan->at(sfTotalValueOutstanding) - principal - loan->at(sfManagementFeeOutstanding);
        BEAST_EXPECT(interest > beast::kZero);
        BEAST_EXPECTS(
            vaultA->at(sfYieldUnrealized) == interest, to_string(vaultA->at(sfYieldUnrealized)));

        env(transferTx(m));
        env.close();

        auto const afterA = env.le(m.vaultA);
        auto const afterB = env.le(m.vaultB);
        BEAST_EXPECT(env.le(m.loan)->at(sfLoanBrokerID) == m.brokerB.key);
        BEAST_EXPECT(afterA->at(sfAssetsTotal) == vaultA->at(sfAssetsTotal));
        BEAST_EXPECT(afterB->at(sfAssetsTotal) == vaultB->at(sfAssetsTotal));
        BEAST_EXPECT(afterA->at(sfAssetsAvailable) == vaultA->at(sfAssetsAvailable) + principal);
        BEAST_EXPECT(afterB->at(sfAssetsAvailable) == vaultB->at(sfAssetsAvailable) - principal);
        BEAST_EXPECT(afterA->at(sfAssetsDeployed) == vaultA->at(sfAssetsDeployed) - principal);
        BEAST_EXPECT(afterB->at(sfAssetsDeployed) == vaultB->at(sfAssetsDeployed) + principal);
        BEAST_EXPECT(afterA->at(sfYieldUnrealized) == vaultA->at(sfYieldUnrealized) - interest);
        BEAST_EXPECT(afterB->at(sfYieldUnrealized) == vaultB->at(sfYieldUnrealized) + interest);
        BEAST_EXPECT(env.le(m.brokerA)->at(sfDebtTotal) == brokerA->at(sfDebtTotal) - principal);
        BEAST_EXPECT(env.le(m.brokerB)->at(sfDebtTotal) == brokerB->at(sfDebtTotal) + principal);
    }

    void
    testTransferBaseScaleMismatch()
    {
        testcase("transfer between FixedPrecision vaults of different Scale");
        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        auto const deposit = fundIou(env);
        auto const m = makeClosedEndedMarket(env, deposit, 4);
        BEAST_EXPECT(getVaultBaseScale(env.le(m.vaultA)) != getVaultBaseScale(env.le(m.vaultB)));

        env(transferTx(m), Ter(tecNO_PERMISSION));
    }

    void
    testTransferCoarsenedVault()
    {
        testcase("transfer while a FixedPrecision vault is coarsened");
        using namespace jtx;

        for (bool const sellerCoarsened : {true, false})
        {
            Env env(*this, all_ | featureLendingProtocolV1_1);
            auto const deposit = fundIou(env);
            auto const m = makeClosedEndedMarket(env, deposit);
            auto const& coarsened = sellerCoarsened ? m.vaultA : m.vaultB;

            // 17 digits at the vault's Scale, so its live exponent leaves the base exponent.
            changeEntry(env, coarsened, [&](SLE& vault) {
                vault.at(sfAssetsAvailable) = STAmount{deposit.asset(), Number{1, 11}};
            });
            auto const sle = env.current()->read(coarsened);
            if (!BEAST_EXPECT(sle))
                continue;
            BEAST_EXPECT(getVaultScale(sle) != getVaultBaseScale(sle));

            env(transferTx(m), Ter(tecLIMIT_EXCEEDED));
        }
    }

    void
    testTransferBeyondOpenZone()
    {
        testcase("transfer beyond the buying FixedPrecision vault's Open zone");
        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        fundAccounts(env);
        auto const m = makeClosedEndedMarket(env, XRP(10'000));

        Number const limit = getVaultOpenLimit(env.le(m.vaultB));
        changeEntry(env, m.vaultB, [&](SLE& vault) { vault.at(sfYieldUnrealized) = limit; });

        env(transferTx(m), Ter(tecLIMIT_EXCEEDED));
    }

    void
    testTransferCounterparty()
    {
        testcase("transfer co-signed by the other owner");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerB_);

        env(loan::transfer(ownerB_, m.loan.key, m.brokerB.key),
            Sig(sfCounterpartySignature, ownerA_),
            Fee(env.current()->fees().base * 2));
        env.close();
        BEAST_EXPECT(env.le(m.loan)->at(sfLoanBrokerID) == m.brokerB.key);
    }

    void
    testTransferMissingCounterparty()
    {
        testcase("transfer without the other owner's signature");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerB_);

        env(transferTx(m), Ter(tecNO_PERMISSION));
    }

    void
    testTransferWrongCounterparty()
    {
        testcase("transfer co-signed by an account that owns neither broker");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerB_);

        auto tx = transferTx(m);
        tx[sfCounterparty] = depositor_.human();
        env(tx,
            Sig(sfCounterpartySignature, depositor_),
            Fee(env.current()->fees().base * 2),
            Ter(tecNO_PERMISSION));
    }

    void
    testTransferNotOwner()
    {
        testcase("transfer submitted by an account that owns neither broker");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);

        env(loan::transfer(depositor_, m.loan.key, m.brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferSameBroker()
    {
        testcase("transfer to the loan's own broker");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);

        env(loan::transfer(ownerA_, m.loan.key, m.brokerA.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferSameVault()
    {
        testcase("transfer to a broker of the same vault");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);
        auto const sibling = makeBroker(env, ownerA_, m.vaultA);

        env(loan::transfer(ownerA_, m.loan.key, sibling.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferAssetMismatch()
    {
        testcase("transfer to a vault of another asset");
        using namespace jtx;

        Env env(*this, all_);
        Account const issuer{"issuer"};
        fundAccounts(env);
        env.fund(XRP(1'000), issuer);
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanTransfer});
        PrettyAsset const mpt = mptt.issuanceID();
        mptt.authorize({.account = depositor_});
        env(pay(issuer, depositor_, mpt(10'000)));
        env.close();

        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, ownerA_, depositor_, mpt(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(env, ownerA_, vaultB);
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {});

        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecWRONG_ASSET));
    }

    void
    testTransferAccountingMismatch()
    {
        testcase("transfer to a vault with other accounting");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {});

        env.enableFeature(featureLendingProtocolV1_1);
        env.close();
        Vault const vault{env};
        auto [txB, vaultB, subB] = vault.createClosedEnded({.owner = ownerA_, .asset = xrpIssue()});
        env(txB);
        env.close();
        env(vault.deposit({.depositor = depositor_, .id = vaultB.key, .amount = XRP(10'000)}));
        env.close();
        vault.closePastSubscription(subB);
        auto const brokerB = makeBroker(env, ownerA_, vaultB);

        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferFeeRateMismatch()
    {
        testcase("transfer to a broker with another management fee rate");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB =
            makeBroker(env, ownerA_, vaultB, loan_broker::kManagementFeeRate(TenthBips16(100)));
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {});

        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferDefaulted()
    {
        testcase("transfer of a defaulted loan");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_, {.paymentInterval = 60});
        env.close(std::chrono::seconds{60 + 60 + 1});
        env(loan::manage(ownerA_, m.loan.key, tfLoanDefault));
        env.close();

        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferImpaired()
    {
        testcase("transfer of an impaired loan");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_, {.paymentInterval = 60});
        env.close(std::chrono::seconds{61});
        env(loan::manage(ownerA_, m.loan.key, tfLoanImpair));
        env.close();

        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferLate()
    {
        testcase("transfer of a late loan");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_, {.paymentInterval = 60});
        env.close(std::chrono::seconds{61});

        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferPaidOff()
    {
        testcase("transfer of a paid-off loan");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_, {.interestRate = 0, .paymentTotal = 1});
        env(loan::pay(borrower_, m.loan.key, XRP(500)));
        env.close();
        BEAST_EXPECT(env.le(m.loan)->at(sfPaymentRemaining) == 0);

        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferBorrowerIsBuyer()
    {
        testcase("transfer to a broker owned by the borrower");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, borrower_, depositor_, XRP(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(env, borrower_, vaultB);
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {});

        env(loan::transfer(ownerA_, loan.key, brokerB.key),
            Sig(sfCounterpartySignature, borrower_),
            Fee(env.current()->fees().base * 2),
            Ter(tecNO_PERMISSION));
    }

    void
    testTransferBuyerNotInvesting()
    {
        testcase("transfer to a closed-ended vault outside its Investment phase");
        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        fundAccounts(env);

        Vault const vault{env};
        auto [txA, vaultA, subA] = vault.createClosedEnded({.owner = ownerA_, .asset = xrpIssue()});
        env(txA);
        env.close();
        env(vault.deposit({.depositor = depositor_, .id = vaultA.key, .amount = XRP(10'000)}));
        env.close();
        vault.closePastSubscription(subA);
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {.paymentInterval = 3'600});

        auto [txB, vaultB, subB] = vault.createClosedEnded(
            {.owner = ownerA_, .asset = xrpIssue(), .subscriptionOffset = std::chrono::hours{1}});
        env(txB);
        env.close();
        env(vault.deposit({.depositor = depositor_, .id = vaultB.key, .amount = XRP(10'000)}));
        env.close();
        auto const brokerB = makeBroker(env, ownerA_, vaultB);

        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecNO_PERMISSION));
    }

    void
    testTransferFrozen()
    {
        testcase("transfer while the asset is frozen");
        using namespace jtx;

        Env env(*this, all_);
        Account const issuer{"issuer"};
        fundAccounts(env);
        env.fund(XRP(1'000), issuer);
        env.close();
        env(fset(issuer, asfDefaultRipple));
        env.close();
        auto const usd = issuer["USD"];
        for (auto const& account : {ownerA_, depositor_, borrower_})
            env(trust(account, usd(1'000'000)));
        env.close();
        env(pay(issuer, depositor_, usd(100'000)));
        env.close();

        auto const vaultA = makeVault(env, ownerA_, depositor_, usd(10'000));
        auto const vaultB = makeVault(env, ownerA_, depositor_, usd(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(env, ownerA_, vaultB);
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {.principal = usd(500)});

        env(fset(issuer, asfGlobalFreeze));
        env.close();
        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecFROZEN));
    }

    void
    testTransferInsufficientFunds()
    {
        testcase("transfer to a vault without the cash");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, ownerA_, depositor_, XRP(100));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(env, ownerA_, vaultB);
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {});

        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecINSUFFICIENT_FUNDS));
    }

    void
    testTransferDebtMaximum()
    {
        testcase("transfer beyond the buying broker's debt maximum");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB =
            makeBroker(env, ownerA_, vaultB, loan_broker::kDebtMaximum(Number(XRP(100).value())));
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {});

        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecLIMIT_EXCEEDED));
    }

    void
    testTransferInsufficientCover()
    {
        testcase("transfer beyond the buying broker's cover");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(
            env,
            ownerA_,
            vaultB,
            loan_broker::kCoverRateMinimum(TenthBips32(10'000)),
            loan_broker::kCoverRateLiquidation(TenthBips32(10'000)));
        auto const loan = makeLoan(env, ownerA_, borrower_, brokerA, {});

        env(loan::transfer(ownerA_, loan.key, brokerB.key), Ter(tecINSUFFICIENT_FUNDS));
    }

    void
    testTransferMalformed()
    {
        testcase("transfer malformed");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);

        env(loan::transfer(ownerA_, uint256{}, m.brokerB.key), Ter(temINVALID));
        env(loan::transfer(ownerA_, m.loan.key, uint256{}), Ter(temINVALID));
        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key, tfLoanDefault),
            Ter(temINVALID_FLAG));
    }

    void
    testTransferNoLoan()
    {
        testcase("transfer of a missing loan");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);

        env(loan::transfer(ownerA_, uint256{7}, m.brokerB.key), Ter(tecNO_ENTRY));
    }

    void
    testTransferNoBroker()
    {
        testcase("transfer to a missing broker");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);

        env(loan::transfer(ownerA_, m.loan.key, uint256{7}), Ter(tecNO_ENTRY));
    }

    void
    testBorrowerPaysAfterTransfer()
    {
        testcase("the borrower pays the buying vault after a transfer");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_, {.interestRate = 0, .paymentTotal = 1});
        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key));
        env.close();

        auto const availableA = env.le(m.vaultA)->at(sfAssetsAvailable);
        auto const availableB = env.le(m.vaultB)->at(sfAssetsAvailable);
        env(loan::pay(borrower_, m.loan.key, XRP(500)));
        env.close();
        BEAST_EXPECT(env.le(m.vaultA)->at(sfAssetsAvailable) == availableA);
        BEAST_EXPECT(env.le(m.vaultB)->at(sfAssetsAvailable) == availableB + XRP(500).value());
        BEAST_EXPECT(env.le(m.loan)->at(sfPaymentRemaining) == 0);
    }

    void
    testDefaultAfterTransfer()
    {
        testcase("a default after a transfer draws the buying broker's cover");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const vaultA = makeVault(env, ownerA_, depositor_, XRP(10'000));
        auto const vaultB = makeVault(env, ownerB_, depositor_, XRP(10'000));
        auto const brokerA = makeBroker(env, ownerA_, vaultA);
        auto const brokerB = makeBroker(
            env,
            ownerB_,
            vaultB,
            loan_broker::kCoverRateMinimum(TenthBips32(10'000)),
            loan_broker::kCoverRateLiquidation(TenthBips32(10'000)));
        env(loan_broker::coverDeposit(ownerB_, brokerB.key, XRP(1'000)));
        env.close();
        auto const loan = makeLoan(
            env,
            ownerA_,
            borrower_,
            brokerA,
            {.interestRate = 0, .paymentTotal = 1, .paymentInterval = 60});

        env(loan::transfer(ownerB_, loan.key, brokerB.key),
            Sig(sfCounterpartySignature, ownerA_),
            Fee(env.current()->fees().base * 2));
        env.close();
        auto const cover = env.le(brokerB)->at(sfCoverAvailable);
        env.close(std::chrono::seconds{60 + 60 + 1});
        env(loan::manage(ownerB_, loan.key, tfLoanDefault));
        env.close();
        BEAST_EXPECT(env.le(brokerB)->at(sfCoverAvailable) < cover);
    }

    void
    testSellerDeletesBrokerAfterTransfer()
    {
        testcase("the selling broker can be deleted after its last loan moves");
        using namespace jtx;

        Env env(*this, all_);
        fundAccounts(env);
        auto const m = makeMarket(env, ownerA_);
        env(loan::transfer(ownerA_, m.loan.key, m.brokerB.key));
        env.close();

        env(loan_broker::del(ownerA_, m.brokerA.key));
        env.close();
        BEAST_EXPECT(!env.le(m.brokerA));
    }

    // Adds one sfTranches entry per coupon rate to a VaultCreate.
    static void
    addTranches(json::Value& tx, std::initializer_list<std::uint32_t> rates)
    {
        tx[sfTranches.jsonName] = json::ValueType::Array;
        for (auto const rate : rates)
        {
            json::Value entry;
            entry[sfTranche.jsonName][sfInterestRate.jsonName] = rate;
            tx[sfTranches.jsonName].append(entry);
        }
    }

    static json::Value
    classDeposit(
        jtx::Account const& depositor,
        Keylet const& vault,
        STAmount const& amount,
        std::optional<MPTID> const& share = std::nullopt)
    {
        auto tx = jtx::Vault::deposit({.depositor = depositor, .id = vault.key, .amount = amount});
        if (share)
            tx[sfShareMPTID.jsonName] = to_string(*share);
        return tx;
    }

    // Redeems every share `holder` has of `share`.
    static void
    redeemAll(jtx::Env& env, jtx::Account const& holder, Keylet const& vault, MPTID const& share)
    {
        auto const mptoken = env.le(keylet::mptoken(share, holder.id()));
        if (!mptoken)
            return;
        env(jtx::Vault::withdraw(
            {.depositor = holder,
             .id = vault.key,
             .amount = STAmount{MPTIssue{share}, mptoken->at(sfMPTAmount)}}));
        env.close();
    }

    void
    testWarehouseToClo()
    {
        testcase("warehouse to CLO");
        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        Account const originator{"originator"};
        Account const warehouseLender{"warehouseLender"};
        Account const seniorInvestor{"seniorInvestor"};
        Account const mezzanineInvestor{"mezzanineInvestor"};
        Account const borrower1{"borrower1"};
        Account const borrower2{"borrower2"};
        env.fund(
            XRP(1'000'000),
            originator,
            warehouseLender,
            seniorInvestor,
            mezzanineInvestor,
            borrower1,
            borrower2);
        env.close();

        // The warehouse: a senior class for the lender, equity for the originator.
        Vault const vault{env};
        auto [warehouseTx, warehouse, warehouseSub] =
            vault.createClosedEnded({.owner = originator, .asset = xrpIssue()});
        addTranches(warehouseTx, {2'000});
        env(warehouseTx);
        // The CLO: senior, mezzanine and equity.
        auto [cloTx, clo, cloSub] =
            vault.createClosedEnded({.owner = originator, .asset = xrpIssue()});
        addTranches(cloTx, {3'000, 6'000});
        env(cloTx);
        env.close();

        auto const classes = [&](Keylet const& v) {
            auto const sle = env.le(v);
            std::vector<MPTID> ids;
            for (auto const& tranche : sle->getFieldArray(sfTranches))
                ids.push_back(tranche[sfShareMPTID]);
            ids.push_back(sle->at(sfShareMPTID));
            return ids;
        };
        auto const warehouseClasses = classes(warehouse);
        auto const cloClasses = classes(clo);

        env(classDeposit(originator, warehouse, XRP(200)));
        env(classDeposit(warehouseLender, warehouse, XRP(800), warehouseClasses[0]));
        env(classDeposit(originator, clo, XRP(200)));
        env(classDeposit(mezzanineInvestor, clo, XRP(200), cloClasses[1]));
        env(classDeposit(seniorInvestor, clo, XRP(600), cloClasses[0]));
        env.close();
        vault.closePastSubscription(std::max(warehouseSub, cloSub));

        auto const warehouseBroker = makeBroker(env, originator, warehouse);
        auto const cloBroker = makeBroker(env, originator, clo);
        LoanTerms const terms{
            .principal = XRP(400).value(),
            .interestRate = 10'000,
            .paymentTotal = 2,
            .paymentInterval = 3'600};
        auto const loan1 = makeLoan(env, originator, borrower1, warehouseBroker, terms);
        auto const loan2 = makeLoan(env, originator, borrower2, warehouseBroker, terms);

        // Term-out: both loans move into the CLO at carrying value.
        env(loan::transfer(originator, loan1.key, cloBroker.key));
        env(loan::transfer(originator, loan2.key, cloBroker.key));
        env.close();
        BEAST_EXPECT(env.le(loan1)->at(sfLoanBrokerID) == cloBroker.key);
        BEAST_EXPECT(env.le(loan2)->at(sfLoanBrokerID) == cloBroker.key);
        BEAST_EXPECT(
            env.le(warehouse)->at(sfAssetsAvailable) == env.le(warehouse)->at(sfAssetsTotal));

        for (auto const& [loanKeylet, borrower] :
             {std::pair{loan1, borrower1}, std::pair{loan2, borrower2}})
        {
            while (env.le(loanKeylet)->at(sfPaymentRemaining) > 0)
            {
                STAmount const payment{xrpIssue(), env.le(loanKeylet)->at(sfPeriodicPayment)};
                env(loan::pay(borrower, loanKeylet.key, payment));
                env.close();
            }
        }
        BEAST_EXPECT(env.le(clo)->at(sfAssetsAvailable) == env.le(clo)->at(sfAssetsTotal));

        auto const redemption = [&](Keylet const& v) {
            return NetClock::time_point{NetClock::duration{*env.le(v)->at(~sfRedemptionDate)}};
        };
        env.close(std::max(redemption(warehouse), redemption(clo)) + std::chrono::seconds{10});

        // Every class redeems at its waterfall value, the most senior first.
        redeemAll(env, seniorInvestor, clo, cloClasses[0]);
        redeemAll(env, mezzanineInvestor, clo, cloClasses[1]);
        redeemAll(env, originator, clo, cloClasses[2]);
        redeemAll(env, warehouseLender, warehouse, warehouseClasses[0]);
        redeemAll(env, originator, warehouse, warehouseClasses[1]);

        BEAST_EXPECT(env.le(clo)->at(sfAssetsTotal) == beast::kZero);
        BEAST_EXPECT(env.le(warehouse)->at(sfAssetsTotal) == beast::kZero);
        for (auto const& share : cloClasses)
            BEAST_EXPECT(env.le(keylet::mptokenIssuance(share))->at(sfOutstandingAmount) == 0);
        for (auto const& share : warehouseClasses)
            BEAST_EXPECT(env.le(keylet::mptokenIssuance(share))->at(sfOutstandingAmount) == 0);
    }

public:
    void
    run() override
    {
        testDisabled();
        testTransferSameOwner();
        testTransferCashBasis();
        testTransferFixedPrecision();
        testTransferBaseScaleMismatch();
        testTransferCoarsenedVault();
        testTransferBeyondOpenZone();
        testTransferCounterparty();
        testTransferMissingCounterparty();
        testTransferWrongCounterparty();
        testTransferNotOwner();
        testTransferSameBroker();
        testTransferSameVault();
        testTransferAssetMismatch();
        testTransferAccountingMismatch();
        testTransferFeeRateMismatch();
        testTransferDefaulted();
        testTransferImpaired();
        testTransferLate();
        testTransferPaidOff();
        testTransferBorrowerIsBuyer();
        testTransferBuyerNotInvesting();
        testTransferFrozen();
        testTransferInsufficientFunds();
        testTransferDebtMaximum();
        testTransferInsufficientCover();
        testTransferMalformed();
        testTransferNoLoan();
        testTransferNoBroker();
        testBorrowerPaysAfterTransfer();
        testDefaultAfterTransfer();
        testSellerDeletesBrokerAfterTransfer();
        testWarehouseToClo();
    }
};

BEAST_DEFINE_TESTSUITE(LoanTransfer, tx, xrpl);

}  // namespace xrpl::test
