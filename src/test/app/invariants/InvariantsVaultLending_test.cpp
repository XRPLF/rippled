#include <test/app/invariants/InvariantsBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::test {

// Invariant checks on vault and lending bookkeeping that no transaction is known to break: each
// test changes the ledger inside the invariant harness.
class InvariantsVaultLending_test : public InvariantsBase
{
    // What the invariants returned for a change, and what they logged.
    struct Outcome
    {
        TER result;
        std::string logs;
    };

    // Writes raw state into a view of the closed ledger before the transaction.
    using Seed = std::function<void(OpenView&)>;
    // What the transaction does.
    using Change = std::function<bool(ApplyContext&)>;

    // Seeds a view of env's closed ledger, lets change edit it as tx and runs every invariant.
    std::optional<Outcome>
    runSeeded(jtx::Env& env, STTx const& tx, Seed const& seed, Change const& change)
    {
        OpenView ov{*env.current()};
        seed(ov);

        test::StreamSink sink{beast::Severity::Warning};
        beast::Journal const jlog{sink};
        ApplyContext ac{env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
        CurrentTransactionRulesGuard const rulesGuard(ov.rules());

        auto transactor = makeTransactor(ac);
        if (!BEAST_EXPECT(transactor && change(ac)))
            return std::nullopt;
        TER const result =
            transactor->checkInvariants(tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
        return Outcome{.result = result, .logs = sink.messages().str()};
    }

    // The owner of an empty vault burns a holder's shares with VaultClawback. No assets move, so
    // none of the vault's amounts may change (FV_M2_29).
    void
    testForceBurnAssetFields()
    {
        testcase("empty vault share burn must not change vault amounts");
        using namespace jtx;

        Env env{*this, testableAmendments()};
        Account const owner{"owner"};
        Account const holder{"holder"};
        env.fund(XRP(1000), owner, holder);
        Vault const vault{env};
        auto [createTx, vaultKeylet] = vault.create({.owner = owner, .asset = xrpIssue()});
        env(createTx);
        env(vault.deposit({.depositor = owner, .id = vaultKeylet.key, .amount = XRP(10)}));
        env(vault.deposit({.depositor = holder, .id = vaultKeylet.key, .amount = XRP(10)}));
        env.close();
        if (auto const sleVault = env.le(vaultKeylet);
            !BEAST_EXPECT(sleVault && getVaultVersion(sleVault) == VaultVersion::FixedPrecision))
            return;

        STTx const clawback{ttVAULT_CLAWBACK, [&](STObject& tx) {
                                tx.setAccountID(sfAccount, owner.id());
                                tx.setAccountID(sfHolder, holder.id());
                            }};
        // The vault lost its assets, as after a default, while its shares are still out.
        Seed const emptyVault = [&](OpenView& ov) {
            auto const sleVault = std::make_shared<SLE>(*ov.read(vaultKeylet));
            sleVault->at(sfAssetsAvailable) = Number(0);
            sleVault->at(sfAssetsTotal) = Number(0);
            ov.rawReplace(sleVault);
        };
        // Burns the holder's shares and lets editVault change the vault.
        auto const burn = [&](std::function<void(SLE&)> const& editVault) -> Change {
            return [&, editVault](ApplyContext& ac) {
                auto const sleVault = ac.view().peek(vaultKeylet);
                if (!sleVault)
                    return false;
                auto const shareID = sleVault->at(sfShareMPTID);
                auto const sleIssuance = ac.view().peek(keylet::mptokenIssuance(shareID));
                auto const sleHolder = ac.view().peek(keylet::mptoken(shareID, holder.id()));
                if (!sleIssuance || !sleHolder)
                    return false;
                sleIssuance->at(sfOutstandingAmount) -= sleHolder->getFieldU64(sfMPTAmount);
                sleHolder->at(sfMPTAmount) = 0;
                ac.view().update(sleIssuance);
                ac.view().update(sleHolder);
                if (editVault)
                    editVault(*sleVault);
                ac.view().update(sleVault);
                return true;
            };
        };

        if (auto const outcome = runSeeded(env, clawback, emptyVault, burn({})))
            BEAST_EXPECTS(outcome->result == tesSUCCESS, outcome->logs);

        std::string const burnRule = "clawback from an empty vault must not change vault amounts";
        // Each case breaks the burn rule. The checks on every vault transaction also catch a
        // change to AssetsDeployed, LossUnrealized or YieldUnrealized, with their own message.
        struct Case
        {
            std::string name;
            std::function<void(SLE&)> editVault;
            std::string expected;
        };
        std::vector<Case> const cases{
            {
                .name = "phantom assets",
                .editVault =
                    [](SLE& sle) {
                        sle.at(sfAssetsAvailable) = Number(5);
                        sle.at(sfAssetsTotal) = Number(5);
                    },
                .expected = burnRule,
            },
            {
                .name = "AssetsDeployed",
                .editVault =
                    [](SLE& sle) {
                        sle.at(sfAssetsDeployed) = Number(5);
                        sle.at(sfAssetsTotal) = Number(5);
                    },
                .expected = "vault transaction must not change AssetsDeployed",
            },
            {
                .name = "LossUnrealized",
                .editVault = [](SLE& sle) { sle.at(sfLossUnrealized) = Number(1); },
                .expected = "vault transaction must not change loss unrealized",
            },
            {
                .name = "YieldUnrealized",
                .editVault = [](SLE& sle) { sle.at(sfYieldUnrealized) = Number(1); },
                .expected = "vault transaction must not change yield unrealized",
            },
        };
        for (auto const& c : cases)
        {
            auto const outcome = runSeeded(env, clawback, emptyVault, burn(c.editVault));
            if (!outcome)
                continue;
            BEAST_EXPECTS(outcome->result == tecINVARIANT_FAILED, c.name);
            BEAST_EXPECTS(outcome->logs.contains(burnRule), c.name + ": " + outcome->logs);
            BEAST_EXPECTS(outcome->logs.contains(c.expected), c.name + ": " + outcome->logs);
        }

        // Not checked without fixLendingProtocolV1_2.
        env.disableFeature(fixLendingProtocolV1_2);
        env.close();
        if (auto const outcome = runSeeded(env, clawback, emptyVault, burn(cases[0].editVault)))
            BEAST_EXPECTS(outcome->result == tesSUCCESS, outcome->logs);
    }

    // Opens an XRP vault owned by a1 that a1 and a2 deposit into, and records its keylet.
    static Preclose
    precloseXrpVault(std::optional<Keylet>& vaultKeylet)
    {
        return [&vaultKeylet](jtx::Account const& a1, jtx::Account const& a2, jtx::Env& env) {
            jtx::Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
            env(tx);
            env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = jtx::XRP(10)}));
            env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = jtx::XRP(10)}));
            vaultKeylet = keylet;
            return true;
        };
    }

    // A transaction that touches no Vault must not move a vault's value, and a vault share moved
    // between holders inherits the transferability of the vault asset (FV_M2_30).
    void
    testNonVaultTxAndInheritedTransfer()
    {
        testcase("non-vault transaction must not move vault value; inherited transferability");
        using namespace jtx;

        STTx const payment{
            ttPAYMENT, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(1)); }};
        std::optional<Keylet> vaultKeylet;
        auto const shareOf = [&](ApplyContext& ac) {
            return ac.view().read(*vaultKeylet)->at(sfShareMPTID);
        };
        // Moves count shares from one holder to another.
        auto const moveShares = [&](ApplyContext& ac,
                                    MPTID const& shareID,
                                    AccountID const& from,
                                    AccountID const& to,
                                    std::uint64_t count) {
            auto const sleFrom = ac.view().peek(keylet::mptoken(shareID, from));
            auto const sleTo = ac.view().peek(keylet::mptoken(shareID, to));
            if (!sleFrom || !sleTo)
                return false;
            sleFrom->at(sfMPTAmount) -= count;
            sleTo->at(sfMPTAmount) += count;
            ac.view().update(sleFrom);
            ac.view().update(sleTo);
            return true;
        };

        // Drains 1 drop from the vault pseudo-account.
        doInvariantCheck(
            {"non-vault transaction must not change a vault's balance"},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const pseudo =
                    ac.view().peek(keylet::account(ac.view().read(*vaultKeylet)->at(sfAccount)));
                auto const dst = ac.view().peek(keylet::account(a2.id()));
                if (!pseudo || !dst)
                    return false;
                pseudo->at(sfBalance) -= XRPAmount{1};
                dst->at(sfBalance) += XRPAmount{1};
                ac.view().update(pseudo);
                ac.view().update(dst);
                return true;
            },
            XRPAmount{},
            payment,
            // ValidVault checks only a successful transaction.
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrpVault(vaultKeylet));

        // Mints 1 vault share out of nothing.
        doInvariantCheck(
            {"non-vault transaction must not change a vault's shares"},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const shareID = shareOf(ac);
                auto const issuance = ac.view().peek(keylet::mptokenIssuance(shareID));
                auto const holder = ac.view().peek(keylet::mptoken(shareID, a2.id()));
                if (!issuance || !holder)
                    return false;
                issuance->at(sfOutstandingAmount) += 1;
                holder->at(sfMPTAmount) += 1;
                ac.view().update(issuance);
                ac.view().update(holder);
                return true;
            },
            XRPAmount{},
            payment,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrpVault(vaultKeylet));

        // A share moved between two holders leaves the vault as it is.
        doInvariantCheck(
            {},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                return moveShares(ac, shareOf(ac), a2.id(), a1.id(), 1);
            },
            XRPAmount{},
            payment,
            {tesSUCCESS, tesSUCCESS},
            precloseXrpVault(vaultKeylet));

        // Not checked without fixLendingProtocolV1_2.
        doInvariantCheck(
            makeEnv(testableAmendments() - fixLendingProtocolV1_2),
            {},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const pseudo =
                    ac.view().peek(keylet::account(ac.view().read(*vaultKeylet)->at(sfAccount)));
                auto const dst = ac.view().peek(keylet::account(a2.id()));
                if (!pseudo || !dst)
                    return false;
                pseudo->at(sfBalance) -= XRPAmount{1};
                dst->at(sfBalance) += XRPAmount{1};
                ac.view().update(pseudo);
                ac.view().update(dst);
                return true;
            },
            XRPAmount{},
            payment,
            {tesSUCCESS, tesSUCCESS},
            precloseXrpVault(vaultKeylet));

        // A share of an IOU vault moved between two holders whose trust lines the issuer set to
        // NoRipple, which the share inherits. noRipple false leaves the lines rippling.
        Account const a3{"A3"};
        std::optional<MPTID> shareID;
        auto const precloseIouVault = [&](bool noRipple) -> Preclose {
            return [&, noRipple](Account const& a1, Account const& a2, Env& env) {
                env.fund(XRP(1000), a3);
                env(fset(a1, asfDefaultRipple));
                // Closing replays a ledger's transactions in canonical order, not the order sent.
                // Close here so the issuer has DefaultRipple before the holders' trust lines exist.
                env.close();
                PrettyAsset const usd = a1["USD"];
                env(trust(a2, usd(1000)));
                env(trust(a3, usd(1000)));
                env(pay(a1, a2, usd(100)));
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a2, .asset = usd});
                env(tx);
                env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = usd(100)}));
                shareID = env.le(keylet)->at(sfShareMPTID);
                json::Value jv;
                jv[jss::TransactionType] = jss::MPTokenAuthorize;
                jv[jss::Account] = a3.human();
                jv[sfMPTokenIssuanceID.jsonName] = to_string(*shareID);
                env(jv);
                STAmount const oneShare{MPTIssue{*shareID}, 1};
                env(pay(a2, a3, oneShare));
                if (noRipple)
                {
                    env(trust(a1, a2["USD"](0), tfSetNoRipple));
                    env(trust(a1, a3["USD"](0), tfSetNoRipple));
                    // The transactor enforces the inherited rule.
                    env(pay(a2, a3, oneShare), Ter(tecPATH_DRY));
                }
                return true;
            };
        };
        doInvariantCheck(
            {"vault share transfer between holders the vault asset does not allow"},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                return moveShares(ac, *shareID, a2.id(), a3.id(), 1);
            },
            XRPAmount{},
            payment,
            // A share balance that changes on failure trips another check.
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseIouVault(true));
        doInvariantCheck(
            {},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                return moveShares(ac, *shareID, a2.id(), a3.id(), 1);
            },
            XRPAmount{},
            payment,
            {tesSUCCESS, tesSUCCESS},
            precloseIouVault(false));
    }

    // A LoanBroker's DebtTotal moves by its loans' principal and stays within a non-zero
    // DebtMaximum, and its OwnerCount counts its loans (FV_M3_12).
    void
    testLoanBrokerDebtMaximumOwnerCount()
    {
        testcase("LoanBroker DebtTotal, DebtMaximum and OwnerCount");
        using namespace jtx;

        std::string const debtRule =
            "Loan Broker debt total must change by the change in its loans' PrincipalOutstanding";
        std::string const maximumRule = "Loan Broker debt total must not exceed its debt maximum";
        std::string const ownerCountRule =
            "Loan Broker owner count must change by the loans created less the loans deleted";

        std::optional<Keylet> brokerKeylet;
        Preclose const precloseBroker = [&](Account const& a1, Account const&, Env& env) {
            brokerKeylet = createLoanBroker(a1, env, PrettyAsset{xrpIssue(), 1'000'000});
            return true;
        };
        // Lets editBroker change the broker.
        auto const changeBroker = [&](std::function<void(SLE&)> const& editBroker) -> Precheck {
            return [&, editBroker](Account const&, Account const&, ApplyContext& ac) {
                auto const sleBroker = ac.view().peek(*brokerKeylet);
                if (!sleBroker)
                    return false;
                editBroker(*sleBroker);
                ac.view().update(sleBroker);
                return true;
            };
        };
        // Creates a loan of 100 under the broker and lets editBroker change the broker.
        auto const createLoan = [&](std::function<void(SLE&)> const& editBroker) -> Precheck {
            return [&, editBroker](Account const&, Account const& a2, ApplyContext& ac) {
                auto const sleBroker = ac.view().peek(*brokerKeylet);
                if (!sleBroker)
                    return false;
                auto const sleLoan = makeLoanSle(brokerKeylet->key, 1, a2.id());
                sleLoan->at(sfPrincipalOutstanding) = Number(100);
                sleLoan->at(sfTotalValueOutstanding) = Number(100);
                sleLoan->setFieldU32(sfPaymentRemaining, 1);
                ac.view().insert(sleLoan);
                editBroker(*sleBroker);
                ac.view().update(sleBroker);
                return true;
            };
        };
        STTx const brokerSet{ttLOAN_BROKER_SET, [](STObject&) {}};
        STTx const loanSet{
            ttLOAN_SET, [](STObject& tx) { tx.at(sfPrincipalRequested) = Number(100); }};

        // A LoanBrokerSet that sets a DebtMaximum below DebtTotal, and moves DebtTotal with no
        // loan.
        doInvariantCheck(
            makeEnv(testableAmendments()),
            {maximumRule, debtRule},
            changeBroker([](SLE& broker) {
                broker.at(sfDebtMaximum) = Number(1);
                broker.at(sfDebtTotal) = Number(2);
            }),
            XRPAmount{},
            brokerSet,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseBroker,
            TxAccount::A1);

        // A LoanBrokerSet that counts an object that is not a loan.
        doInvariantCheck(
            makeEnv(testableAmendments()),
            {ownerCountRule},
            changeBroker([](SLE& broker) { broker.at(sfOwnerCount) += 1; }),
            XRPAmount{},
            brokerSet,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseBroker,
            TxAccount::A1);

        // A LoanSet that takes DebtTotal past DebtMaximum.
        doInvariantCheck(
            makeEnv(testableAmendments()),
            {maximumRule},
            createLoan([](SLE& broker) {
                broker.at(sfDebtMaximum) = Number(50);
                broker.at(sfDebtTotal) += Number(100);
                broker.at(sfOwnerCount) += 1;
            }),
            XRPAmount{},
            loanSet,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseBroker,
            TxAccount::A1);

        // A LoanSet that books one unit more debt than the loan's principal.
        doInvariantCheck(
            makeEnv(testableAmendments()),
            {debtRule},
            createLoan([](SLE& broker) {
                broker.at(sfDebtTotal) += Number(101);
                broker.at(sfOwnerCount) += 1;
            }),
            XRPAmount{},
            loanSet,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseBroker,
            TxAccount::A1);

        // A LoanSet that does not count the loan.
        doInvariantCheck(
            makeEnv(testableAmendments()),
            {ownerCountRule},
            createLoan([](SLE& broker) { broker.at(sfDebtTotal) += Number(100); }),
            XRPAmount{},
            loanSet,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseBroker,
            TxAccount::A1);

        // A LoanDelete of a paid-off loan, under a broker with another loan of 5 outstanding.
        {
            Env env{*this, testableAmendments()};
            Account const owner{"owner"};
            Account const borrower{"borrower"};
            env.fund(XRP(1000), owner, borrower);
            auto const keylet = createLoanBroker(owner, env, PrettyAsset{xrpIssue(), 1'000'000});
            env.close();
            auto const loanKeylet = keylet::loan(keylet.key, SeqProxy::rawSequence(1));
            Seed const seed = [&](OpenView& ov) {
                ov.rawInsert(makeLoanSle(keylet.key, 1, borrower.id()));
                auto const sleBroker = std::make_shared<SLE>(*ov.read(keylet));
                sleBroker->at(sfDebtTotal) = Number(5);
                sleBroker->at(sfOwnerCount) = 2u;
                ov.rawReplace(sleBroker);
            };
            STTx const loanDelete{
                ttLOAN_DELETE, [&](STObject& tx) { tx.at(sfLoanID) = loanKeylet.key; }};
            auto const deleteLoan = [&](std::function<void(SLE&)> const& editBroker) -> Change {
                return [&, editBroker](ApplyContext& ac) {
                    auto const sleLoan = ac.view().peek(loanKeylet);
                    auto const sleBroker = ac.view().peek(keylet);
                    if (!sleLoan || !sleBroker)
                        return false;
                    ac.view().erase(sleLoan);
                    editBroker(*sleBroker);
                    ac.view().update(sleBroker);
                    return true;
                };
            };
            struct Case
            {
                std::string name;
                std::function<void(SLE&)> editBroker;
                std::string expected;
            };
            std::vector<Case> const cases{
                {
                    .name = "LoanDelete that forgives debt",
                    .editBroker =
                        [](SLE& broker) {
                            broker.at(sfOwnerCount) -= 1;
                            broker.at(sfDebtTotal) -= Number(1);
                        },
                    .expected = debtRule,
                },
                {
                    .name = "LoanDelete that keeps counting the loan",
                    .editBroker = [](SLE& broker) { broker.at(sfDebtTotal) = Number(5); },
                    .expected = ownerCountRule,
                },
            };
            for (auto const& c : cases)
            {
                auto const outcome = runSeeded(env, loanDelete, seed, deleteLoan(c.editBroker));
                if (!outcome)
                    continue;
                BEAST_EXPECTS(outcome->result == tecINVARIANT_FAILED, c.name);
                BEAST_EXPECTS(outcome->logs.contains(c.expected), c.name + ": " + outcome->logs);
            }

            // None of these is checked without fixLendingProtocolV1_2.
            env.disableFeature(fixLendingProtocolV1_2);
            env.close();
            if (auto const outcome =
                    runSeeded(env, loanDelete, seed, deleteLoan(cases[1].editBroker)))
            {
                BEAST_EXPECTS(
                    !outcome->logs.contains(ownerCountRule) && !outcome->logs.contains(debtRule),
                    outcome->logs);
            }
        }
    }

    // A LoanPay credits AssetsAvailable with what never reached the vault (FV_M4_58).
    void
    testLoanPayVaultConservation()
    {
        testcase("LoanPay must change vault balance and AssetsAvailable together");
        using namespace jtx;

        std::optional<Keylet> vaultKeylet;
        STTx const loanPay{
            ttLOAN_PAY, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(1)); }};
        auto const creditWithoutBalance = [&](Account const&, Account const&, ApplyContext& ac) {
            auto const sleVault = ac.view().peek(*vaultKeylet);
            if (!sleVault)
                return false;
            sleVault->at(sfAssetsAvailable) += Number(1);
            sleVault->at(sfAssetsTotal) += Number(1);
            ac.view().update(sleVault);
            return true;
        };

        doInvariantCheck(
            makeEnv(testableAmendments()),
            {"loan transaction must change vault balance and assets available by equal amount"},
            creditWithoutBalance,
            XRPAmount{},
            loanPay,
            // ValidVault checks only a successful transaction.
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrpVault(vaultKeylet));

        // Not checked without fixLendingProtocolV1_2.
        doInvariantCheck(
            makeEnv(testableAmendments() - fixLendingProtocolV1_2),
            {},
            creditWithoutBalance,
            XRPAmount{},
            loanPay,
            {tesSUCCESS, tesSUCCESS},
            precloseXrpVault(vaultKeylet));
    }

public:
    void
    run() override
    {
        testForceBurnAssetFields();
        testNonVaultTxAndInheritedTransfer();
        testLoanBrokerDebtMaximumOwnerCount();
        testLoanPayVaultConservation();
    }
};

BEAST_DEFINE_TESTSUITE(InvariantsVaultLending, app, xrpl);

}  // namespace xrpl::test
