#include <test/app/invariants/InvariantsBase.h>
#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/pay.h>
#include <test/jtx/rate.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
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
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/invariants/VaultInvariant.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

class InvariantsVault_test : public InvariantsBase
{
    FeatureBitset const all_{test::jtx::testableAmendments() | featureLendingProtocolV1_3};

    void
    testVault()  // NOLINT(readability-function-size)
    {
        using namespace test::jtx;

        struct AccountAmount
        {
            AccountID account;
            int amount;
        };
        // Parameters for a synthetic loan object created alongside a vault
        // adjustment. The interest due booked to the vault is
        // totalValueOutstanding - principalOutstanding - managementFeeOutstanding.
        struct LoanParams
        {
            int principalOutstanding = 0;
            int totalValueOutstanding = 0;
            int managementFeeOutstanding = 0;
            AccountID borrower = beast::kZero;
            // Broker the created loan references. Left unset when the test does
            // not depend on the broker resolving to a real ledger entry.
            UInt256 brokerKey = beast::kZero;
        };
        struct Adjustments
        {
            // NOLINTBEGIN(readability-redundant-member-init)
            std::optional<int> assetsTotal = std::nullopt;
            std::optional<int> assetsAvailable = std::nullopt;
            std::optional<int> assetsDeployed = std::nullopt;
            std::optional<int> yieldUnrealized = std::nullopt;
            std::optional<int> lossUnrealized = std::nullopt;
            std::optional<int> assetsMaximum = std::nullopt;
            std::optional<int> sharesTotal = std::nullopt;
            std::optional<int> vaultAssets = std::nullopt;
            std::optional<AccountAmount> accountAssets = std::nullopt;
            std::optional<AccountAmount> accountShares = std::nullopt;
            std::optional<LoanParams> createLoan = std::nullopt;
            // Number of loan objects to create (only used when createLoan is
            // set); a valid loan set creates exactly one.
            int loanCount = 1;
            // NOLINTEND(readability-redundant-member-init)
        };
        constexpr auto kAdjust = [&](ApplyView& ac, xrpl::Keylet keylet, Adjustments args) {
            // Avoid uint64 + negative-int wrap (flagged by UBSan
            // unsigned-integer-overflow) when adjusting UINT64 fields.
            auto const addSigned = [](std::uint64_t current, int adj) -> std::uint64_t {
                return adj >= 0  //
                    ? current + static_cast<std::uint64_t>(adj)
                    : current - static_cast<std::uint64_t>(-adj);
            };
            auto const sleVault = ac.peek(keylet);
            if (!sleVault)
                return false;

            auto const mptIssuanceID = (*sleVault)[sfShareMPTID];
            auto const sleShares = ac.peek(keylet::mptokenIssuance(mptIssuanceID));
            if (!sleShares)
                return false;

            // These two fields are adjusted in absolute terms
            if (args.lossUnrealized)
                (*sleVault)[sfLossUnrealized] = *args.lossUnrealized;
            if (args.assetsMaximum)
                (*sleVault)[sfAssetsMaximum] = *args.assetsMaximum;

            // Remaining fields are adjusted in terms of difference
            if (args.assetsTotal)
                (*sleVault)[sfAssetsTotal] = *(*sleVault)[sfAssetsTotal] + *args.assetsTotal;
            if (args.assetsAvailable)
            {
                (*sleVault)[sfAssetsAvailable] =
                    *(*sleVault)[sfAssetsAvailable] + *args.assetsAvailable;
            }
            if (args.assetsDeployed)
                sleVault->at(sfAssetsDeployed) += Number(*args.assetsDeployed);
            if (args.yieldUnrealized)
                sleVault->at(sfYieldUnrealized) += Number(*args.yieldUnrealized);
            ac.update(sleVault);

            if (args.sharesTotal)
            {
                (*sleShares)[sfOutstandingAmount] =
                    addSigned(*(*sleShares)[sfOutstandingAmount], *args.sharesTotal);
                ac.update(sleShares);
            }

            auto const assets = *(*sleVault)[sfAsset];
            auto const pseudoId = *(*sleVault)[sfAccount];
            if (args.vaultAssets)
            {
                if (assets.native())
                {
                    auto const slePseudoAccount = ac.peek(keylet::account(pseudoId));
                    if (!slePseudoAccount)
                        return false;
                    (*slePseudoAccount)[sfBalance] =
                        *(*slePseudoAccount)[sfBalance] + *args.vaultAssets;
                    ac.update(slePseudoAccount);
                }
                else if (assets.holds<MPTIssue>())
                {
                    auto const mptId = assets.get<MPTIssue>().getMptID();
                    auto const sleMPToken = ac.peek(keylet::mptoken(mptId, pseudoId));
                    if (!sleMPToken)
                        return false;
                    (*sleMPToken)[sfMPTAmount] =
                        addSigned(*(*sleMPToken)[sfMPTAmount], *args.vaultAssets);
                    ac.update(sleMPToken);
                }
                else
                {
                    return false;  // Not supporting testing with IOU
                }
            }

            if (args.accountAssets)
            {
                auto const& pair = *args.accountAssets;
                if (assets.native())
                {
                    auto const sleAccount = ac.peek(keylet::account(pair.account));
                    if (!sleAccount)
                        return false;
                    (*sleAccount)[sfBalance] = *(*sleAccount)[sfBalance] + pair.amount;
                    ac.update(sleAccount);
                }
                else if (assets.holds<MPTIssue>())
                {
                    auto const mptID = assets.get<MPTIssue>().getMptID();
                    auto const sleMPToken = ac.peek(keylet::mptoken(mptID, pair.account));
                    if (!sleMPToken)
                        return false;
                    (*sleMPToken)[sfMPTAmount] =
                        addSigned(*(*sleMPToken)[sfMPTAmount], pair.amount);
                    ac.update(sleMPToken);
                }
                else
                {
                    return false;  // Not supporting testing with IOU
                }
            }

            if (args.accountShares)
            {
                auto const& pair = *args.accountShares;
                auto const sleMPToken = ac.peek(keylet::mptoken(mptIssuanceID, pair.account));
                if (!sleMPToken)
                    return false;
                (*sleMPToken)[sfMPTAmount] = addSigned(*(*sleMPToken)[sfMPTAmount], pair.amount);
                ac.update(sleMPToken);
            }

            if (args.createLoan)
            {
                auto const& lp = *args.createLoan;
                bool const anyOutstanding = lp.principalOutstanding != 0 ||
                    lp.totalValueOutstanding != 0 || lp.managementFeeOutstanding != 0;
                // The vault key stands in for an unset broker: it keeps the loan
                // keylet distinct per vault while resolving to no broker.
                UInt256 const brokerKey = lp.brokerKey != beast::kZero ? lp.brokerKey : keylet.key;
                for (std::uint32_t seq = 1; seq <= static_cast<std::uint32_t>(args.loanCount);
                     ++seq)
                {
                    auto const sleLoan = makeLoanSle(brokerKey, seq, lp.borrower);
                    sleLoan->at(sfPrincipalOutstanding) = Number(lp.principalOutstanding);
                    sleLoan->at(sfTotalValueOutstanding) = Number(lp.totalValueOutstanding);
                    sleLoan->at(sfManagementFeeOutstanding) = Number(lp.managementFeeOutstanding);
                    sleLoan->setFieldU32(sfPaymentRemaining, anyOutstanding ? 1 : 0);
                    ac.insert(sleLoan);
                }
            }
            return true;
        };

        static constexpr auto kArgs = [](AccountID id, int adjustment, auto fn) -> Adjustments {
            Adjustments sample = {
                .assetsTotal = adjustment,
                .assetsAvailable = adjustment,
                .lossUnrealized = 0,
                .sharesTotal = adjustment,
                .vaultAssets = adjustment,
                .accountAssets =  //
                AccountAmount{.account = id, .amount = -adjustment},
                .accountShares =  //
                AccountAmount{.account = id, .amount = adjustment},
            };
            fn(sample);
            return sample;
        };

        Account const a3{"A3"};
        Account const a4{"A4"};
        auto const precloseXrp = [&](Account const& a1,
                                     Account const& a2,
                                     Env& env,
                                     VaultVersion version = VaultVersion::CashBasis) -> bool {
            env.fund(XRP(1000), a3, a4);
            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
            env(tx);
            env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = XRP(10)}));
            env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = XRP(10)}));
            env(vault.deposit({.depositor = a3, .id = keylet.key, .amount = XRP(10)}));
            return true;
        };

        // Like precloseXrp, but enables fixLendingProtocolV1_2 once the Vault exists, so
        // the Vault stays CashBasis while the fix is on. The extra closes move the
        // ledger sequence, so the Vault's keylet is recorded here for the precheck.
        std::optional<Keylet> cashBasisVaultKeylet;
        auto const precloseXrpThenFix = [&](Account const& a1, Account const& a2, Env& env) {
            cashBasisVaultKeylet = keylet::vault(a1.id(), SeqProxy::rawSequence(env.seq(a1)));
            bool const ok = precloseXrp(a1, a2, env);
            env.close();
            env.enableFeature(fixLendingProtocolV1_2);
            env.close();
            return ok;
        };

        auto const createClosedXrpBroker =
            [&](Account const& owner, Env& env) -> std::optional<std::pair<Keylet, Keylet>> {
            PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
            auto const brokerKeylet = createLoanBroker(owner, env, xrpAsset);
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
                return std::nullopt;
            auto const vaultKeylet = keylet::vault(sleBroker->at(sfVaultID));
            env.close(std::chrono::seconds{61});
            return std::pair{vaultKeylet, brokerKeylet};
        };

        // What the invariants returned for a hand-made change to a loan, and what they logged.
        struct LoanChangeOutcome
        {
            TER result;
            std::string logs;
        };
        // Edits a loan. The number is the close time of the parent ledger.
        using EditLoan = std::function<void(SLE&, std::uint32_t)>;
        // Edits a vault.
        using EditVault = std::function<void(SLE&)>;

        // What a loan holds in its vault: its principal in AssetsDeployed and, while it is
        // impaired, in LossUnrealized too, and its interest in YieldUnrealized. AssetsTotal
        // follows AssetsDeployed.
        auto const bookLoan = [](SLE& vault, SLE const& loan, int sign) {
            Number const principal = loan.at(sfPrincipalOutstanding) * sign;
            vault.at(sfAssetsDeployed) += principal;
            vault.at(sfAssetsTotal) += principal;
            if (loan.isFlag(lsfLoanImpaired))
                vault.at(sfLossUnrealized) += principal;
            vault.at(sfYieldUnrealized) +=
                (loan.at(sfTotalValueOutstanding) - loan.at(sfPrincipalOutstanding) -
                 loan.at(sfManagementFeeOutstanding)) *
                sign;
        };

        // Puts a loan of 100 with one payment left under a new closed XRP broker, lets tx change
        // it and runs every invariant. seedLoan completes the loan before tx, and changeLoan is
        // what tx does to it. The vault is created with every amendment, so it is FixedPrecision.
        // The loan is booked in the vault, which has one share outstanding, and in the broker. A
        // loan transaction books the change in the vault and the broker and then lets changeVault
        // and changeBroker edit them.
        auto const runLoanChange =
            [&](STTx const& tx,
                EditLoan const& seedLoan,
                EditLoan const& changeLoan,
                std::optional<UInt256> const& disabledAfterSetup = std::nullopt,
                EditVault const& changeVault = {},
                EditVault const& changeBroker = {}) -> std::optional<LoanChangeOutcome> {
            Env env{*this, all_};
            Account const a1{"A1"};
            Account const a2{"A2"};
            env.fund(XRP(1000), a1, a2);
            auto const keys = createClosedXrpBroker(a1, env);
            if (!keys)
                return std::nullopt;
            auto const& brokerKeylet = keys->second;
            auto const sleVault = env.le(keys->first);
            if (!BEAST_EXPECT(
                    sleVault && getVaultVersion(sleVault) == VaultVersion::FixedPrecision))
                return std::nullopt;
            if (disabledAfterSetup)
            {
                env.disableFeature(*disabledAfterSetup);
                env.close();
            }

            OpenView ov{*env.current()};
            std::uint32_t const now = ov.parentCloseTime().time_since_epoch().count();
            auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
            {
                auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a1.id());
                sleLoan->at(sfPrincipalOutstanding) = Number(100);
                sleLoan->at(sfTotalValueOutstanding) = Number(150);
                sleLoan->setFieldU32(sfPaymentRemaining, 1);
                seedLoan(*sleLoan, now);
                ov.rawInsert(sleLoan);

                auto const sleSeededVault = std::make_shared<SLE>(*sleVault);
                bookLoan(*sleSeededVault, *sleLoan, 1);
                ov.rawReplace(sleSeededVault);
                auto const sleShares = std::make_shared<SLE>(
                    *env.le(keylet::mptokenIssuance(sleVault->at(sfShareMPTID))));
                sleShares->at(sfOutstandingAmount) = std::uint64_t{1};
                ov.rawReplace(sleShares);
                // The broker also has a loan of 10 that the transaction does not touch.
                auto const sleSeededBroker = std::make_shared<SLE>(*env.le(brokerKeylet));
                sleSeededBroker->at(sfDebtTotal) = sleLoan->at(sfPrincipalOutstanding) + Number(10);
                sleSeededBroker->at(sfOwnerCount) = 2u;
                ov.rawReplace(sleSeededBroker);
            }

            test::StreamSink sink{beast::Severity::Warning};
            beast::Journal const jlog{sink};
            ApplyContext ac{
                env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
            CurrentTransactionRulesGuard const rulesGuard(ov.rules());

            auto const sleLoan = ac.view().peek(loanKeylet);
            auto transactor = makeTransactor(ac);
            if (!BEAST_EXPECT(sleLoan && transactor))
                return std::nullopt;
            SLE const loanBefore{*sleLoan};
            changeLoan(*sleLoan, now);
            ac.view().update(sleLoan);

            if (tx.getTxnType() == ttLOAN_PAY || tx.getTxnType() == ttLOAN_MANAGE)
            {
                auto const sleWrittenVault = ac.view().peek(keys->first);
                if (!BEAST_EXPECT(sleWrittenVault))
                    return std::nullopt;
                bookLoan(*sleWrittenVault, loanBefore, -1);
                bookLoan(*sleWrittenVault, *sleLoan, 1);
                if (changeVault)
                    changeVault(*sleWrittenVault);
                ac.view().update(sleWrittenVault);

                auto const sleWrittenBroker = ac.view().peek(brokerKeylet);
                if (!BEAST_EXPECT(sleWrittenBroker))
                    return std::nullopt;
                sleWrittenBroker->at(sfDebtTotal) +=
                    sleLoan->at(sfPrincipalOutstanding) - loanBefore.at(sfPrincipalOutstanding);
                if (changeBroker)
                    changeBroker(*sleWrittenBroker);
                ac.view().update(sleWrittenBroker);
            }

            TER const result = transactor->checkInvariants(
                tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
            return LoanChangeOutcome{.result = result, .logs = sink.messages().str()};
        };

        testcase << "Vault general checks";
        doInvariantCheck(
            {"vault deletion succeeded without deleting a vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_DELETE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "vault updated by a wrong transaction type",
                "deleted Vault without deleting its pseudo-account",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                ac.view().erase(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttPAYMENT, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"vault updated by a wrong transaction type"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttPAYMENT, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"vault updated by a wrong transaction type"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sequence = ac.view().seq();
                auto const vaultKeylet = keylet::vault(a1.id(), SeqProxy::rawSequence(sequence));
                auto const sleVault = std::make_shared<SLE>(vaultKeylet);
                auto const vaultPage = ac.view().dirInsert(
                    keylet::ownerDir(a1.id()), sleVault->key(), describeOwnerDir(a1.id()));
                sleVault->setFieldU64(sfOwnerNode, *vaultPage);
                sleVault->setAccountID(sfAccount, a1.id());
                ac.view().insert(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttPAYMENT, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED});

        doInvariantCheck(
            {
                "vault deleted by a wrong transaction type",
                "deleted Vault without deleting its pseudo-account",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                ac.view().erase(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "vault operation updated more than single vault",
                "deleted Vault without deleting its pseudo-account",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                {
                    auto const keylet =
                        keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                    auto const sleVault = ac.view().peek(keylet);
                    if (!sleVault)
                        return false;
                    ac.view().erase(sleVault);
                }
                {
                    auto const keylet =
                        keylet::vault(a2.id(), SeqProxy::rawSequence(ac.view().seq()));
                    auto const sleVault = ac.view().peek(keylet);
                    if (!sleVault)
                        return false;
                    ac.view().erase(sleVault);
                }
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_DELETE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                {
                    auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                    env(tx);
                }
                {
                    auto [tx, _] = vault.create({.owner = a2, .asset = xrpIssue()});
                    env(tx);
                }
                return true;
            });

        doInvariantCheck(
            {"vault operation updated more than single vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sequence = ac.view().seq();
                auto const insertVault = [&](Account const a) {
                    auto const vaultKeylet = keylet::vault(a.id(), SeqProxy::rawSequence(sequence));
                    auto const sleVault = std::make_shared<SLE>(vaultKeylet);
                    auto const vaultPage = ac.view().dirInsert(
                        keylet::ownerDir(a.id()), sleVault->key(), describeOwnerDir(a.id()));
                    sleVault->setFieldU64(sfOwnerNode, *vaultPage);
                    sleVault->setAccountID(sfAccount, a.id());
                    ac.view().insert(sleVault);
                };
                insertVault(a1);
                insertVault(a2);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED});

        doInvariantCheck(
            {
                "deleted vault must also delete shares",
                "deleted Vault without deleting its pseudo-account",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                ac.view().erase(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_DELETE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "deleted vault must have no shares outstanding",
                "deleted vault must have no assets outstanding",
                "deleted vault must have no assets available",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                ac.view().erase(sleVault);
                ac.view().erase(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_DELETE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = XRP(10)}));
                return true;
            });

        doInvariantCheck(
            {"vault operation succeeded without modifying a vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                // Note, such an "orphaned" update of MPT issuance attached to a
                // vault is invalid; ttVAULT_SET must also update Vault object.
                sleShares->setFieldH256(sfDomainID, UInt256(13));
                ac.view().update(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"vault operation succeeded without modifying a vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) { return true; },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"vault operation succeeded without modifying a vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) { return true; },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"vault operation succeeded without modifying a vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) { return true; },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"vault operation succeeded without modifying a vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) { return true; },
            XRPAmount{},
            STTx{ttVAULT_CLAWBACK, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"vault operation succeeded without modifying a vault"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) { return true; },
            XRPAmount{},
            STTx{ttVAULT_DELETE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"updated vault must have shares"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfAssetsMaximum] = 200;
                ac.view().update(sleVault);

                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                ac.view().erase(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, _] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "vault operation succeeded without updating shares",
                "assets available must not be greater than assets outstanding",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfAssetsTotal] = 9;
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = XRP(10)}));
                return true;
            });

        doInvariantCheck(
            {
                "set must not change assets outstanding",
                "set must not change assets available",
                "set must not change shares outstanding",
                "set must not change vault balance",
                "assets available must not be negative",
                "assets available must not be greater than assets outstanding",
                "assets outstanding must not be negative",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                auto const slePseudoAccount =
                    ac.view().peek(keylet::account(*(*sleVault)[sfAccount]));
                if (!slePseudoAccount)
                    return false;
                (*slePseudoAccount)[sfBalance] = *(*slePseudoAccount)[sfBalance] - 10;
                ac.view().update(slePseudoAccount);

                // Move 10 drops to A4 to enforce total XRP balance
                auto const sleA4 = ac.view().peek(keylet::account(a4.id()));
                if (!sleA4)
                    return false;
                (*sleA4)[sfBalance] = *(*sleA4)[sfBalance] + 10;
                ac.view().update(sleA4);

                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {
                                   sample.assetsAvailable = (kDropsPerXrp * -100).value();
                                   sample.assetsTotal = (kDropsPerXrp * -200).value();
                                   sample.sharesTotal = -1;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // Under featureLendingProtocolV1_1 the immutability of sfAsset, sfAccount,
        // sfShareMPTID and sfLEVersion is enforced by NoModifiedUnmodifiableFields.
        doInvariantCheck(
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setFieldIssue(sfAsset, STIssue{sfAsset, MPTIssue(MPTID(42))});
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setAccountID(sfAccount, a2.id());
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfShareMPTID] = MPTID(42);
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfLEVersion] = std::to_underlying(VaultVersion::Legacy);
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&precloseXrp](Account const& a1, Account const& a2, Env& env) {
                return precloseXrp(a1, a2, env, VaultVersion::CashBasis);
            });

        // Pre-featureLendingProtocolV1_1 sfAsset, sfAccount and sfShareMPTID are
        // guarded by ValidVault instead, so both paths need coverage. ValidVault
        // returns early once the result is already tec, hence no escalation to
        // tef on the second pass.
        auto const preLendingV11Amendments = all_ - featureLendingProtocolV1_1;
        doInvariantCheck(
            makeEnv(preLendingV11Amendments),
            {"violation of vault immutable data"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setFieldIssue(sfAsset, STIssue{sfAsset, MPTIssue(MPTID(42))});
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            makeEnv(preLendingV11Amendments),
            {"violation of vault immutable data"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setAccountID(sfAccount, a2.id());
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            makeEnv(preLendingV11Amendments),
            {"violation of vault immutable data"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfShareMPTID] = MPTID(42);
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            {
                "vault transaction must not change loss unrealized",
                "set must not change assets outstanding",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {
                                   sample.lossUnrealized = 13;
                                   sample.assetsTotal = 20;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {
                "loss unrealized must not exceed the difference "
                "between assets outstanding and available",
                "vault transaction must not change loss unrealized",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 100, [&](Adjustments& sample) {
                                   sample.lossUnrealized = 13;
                               }));
            },
            XRPAmount{},
            STTx{
                ttVAULT_DEPOSIT, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(200)); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // A negative loss unrealized must trip the invariant. ttLOAN_MANAGE is
        // allowed to change loss unrealized, so it isolates this check from the
        // "must not change loss unrealized" invariant. Gated behind
        // fixCleanup3_4_0 (see below).
        doInvariantCheck(
            {"loss unrealized must not be negative"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {
                                   sample.lossUnrealized = -1;
                               }));
            },
            XRPAmount{},
            STTx{ttLOAN_MANAGE, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // Without fixCleanup3_4_0 the same state must NOT trip the invariant,
        // preserving pre-amendment behavior (no fork risk). Also remove
        // featureLendingProtocolV1_1 so finalizeLoanManage's stricter checks
        // (exactly one loan touched) do not fire from a bare vault mutation
        // that does not touch a loan.
        doInvariantCheck(
            makeEnv(all_ - fixCleanup3_4_0 - featureLendingProtocolV1_1),
            {},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {
                                   sample.lossUnrealized = -1;
                               }));
            },
            XRPAmount{},
            STTx{ttLOAN_MANAGE, [](STObject& tx) {}},
            {tesSUCCESS, tesSUCCESS},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"set assets outstanding must not exceed assets maximum"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {
                                   sample.assetsMaximum = 1;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // The cap check has two post-fixCleanup3_4_0 triggers: the transaction
        // supplied sfAssetsMaximum, or the cap changed. The case above covers
        // the cap-changed one (its ttVAULT_SET carries no fields). This covers
        // the other: the cap is left alone at 30 XRP and the transaction
        // carries sfAssetsMaximum, so only the isFieldPresent disjunct can
        // fire. AssetsTotal is pushed past the cap here rather than in
        // preclose because VaultSet::doApply refuses to set a cap below
        // AssetsTotal, so the over-cap state is only reachable by fabrication.
        // Raising AssetsTotal also trips the "must not change assets
        // outstanding" check, hence two expected messages.
        Number const vaultCap = XRP(30).number();
        doInvariantCheck(
            {
                "set must not change assets outstanding",
                "set assets outstanding must not exceed assets maximum",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {
                                   sample.assetsTotal = XRP(1).value().xrp().drops();
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [&](STObject& tx) { tx[sfAssetsMaximum] = vaultCap; }},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) -> bool {
                env.fund(XRP(1000), a3, a4);
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                tx[sfAssetsMaximum] = vaultCap;
                env(tx);
                env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = XRP(10)}));
                env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = XRP(10)}));
                env(vault.deposit({.depositor = a3, .id = keylet.key, .amount = XRP(10)}));
                return true;
            },
            TxAccount::A2);

        doInvariantCheck(
            {"assets maximum must not be negative"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {
                                   sample.assetsMaximum = -1;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {
                "set must not change shares outstanding",
                "updated zero sized vault must have no assets outstanding",
                "updated zero sized vault must have no assets available",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                ac.view().update(sleVault);
                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                (*sleShares)[sfOutstandingAmount] = 0;
                ac.view().update(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"updated shares must not exceed maximum"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                (*sleShares)[sfMaximumAmount] = 10;
                ac.view().update(sleShares);

                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [](Adjustments&) {}));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"updated shares must not exceed maximum"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [](Adjustments&) {}));

                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                (*sleShares)[sfOutstandingAmount] = kMaxMpTokenAmount + 1;
                ac.view().update(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // ttLOAN_SET pre-featureLendingProtocolV1_1: finalizeLoanSet short-
        // circuits and returns success without inspecting the loan or the
        // vault. The same state that trips the principal-outstanding check
        // under V1_1 must be silently accepted here. Without V1_1 the Vault is
        // Legacy, not FixedPrecision, whose AssetsTotal-sync invariant would fire. The loan has no
        // broker, which ValidLoanBroker checks from fixLendingProtocolV1_2, so that is off too.
        doInvariantCheck(
            makeEnv(
                all_ - featureLendingProtocolV1_1 - featureLendingProtocolV1_3 -
                fixLendingProtocolV1_2),
            {},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(
                    ac.view(),
                    keylet,
                    Adjustments{
                        .assetsAvailable = -200,
                        .vaultAssets = -200,
                        .accountAssets = AccountAmount{.account = a2.id(), .amount = 200},
                        .createLoan =
                            LoanParams{
                                .principalOutstanding = 300,
                                .totalValueOutstanding = 300,
                                .borrower = a1.id(),
                            },
                    });
            },
            XRPAmount{},
            STTx{ttLOAN_SET, [](STObject& tx) { tx.at(sfPrincipalRequested) = Number(200); }},
            {tesSUCCESS, tesSUCCESS},
            precloseXrp);

        // ttLOAN_MANAGE: a loan is created rather than modified. This object-
        // existence rule applies on both invariant passes.
        doInvariantCheck(
            {"Loan created by a transaction other than LoanSet"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(
                    ac.view(),
                    keylet,
                    Adjustments{
                        .createLoan =
                            LoanParams{
                                .principalOutstanding = 100,
                                .totalValueOutstanding = 100,
                                .borrower = a1.id(),
                            },
                    });
            },
            XRPAmount{},
            STTx{ttLOAN_MANAGE, [](STObject& tx) { tx.setFieldU32(sfFlags, tfLoanImpair); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        // ttLOAN_MANAGE: loss unrealized driven negative
        doInvariantCheck(
            {"loss unrealized must not be negative"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, Adjustments{.lossUnrealized = -1});
            },
            XRPAmount{},
            STTx{ttLOAN_MANAGE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        // Loan transactions on a FixedPrecision vault under fixLendingProtocolV1_2: the vault
        // balances move as the transaction says. precloseXrp builds a FixedPrecision XRP vault.
        // The checks run only on a successful result, so the second pass, fed tec, keeps tec.
        // No loan is touched here, so AssetsDeployed and LossUnrealized must not move.
        {
            auto const vaultOf = [](Account const& a1, ApplyContext& ac) {
                return keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
            };
            STTx const loanPay{
                ttLOAN_PAY, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(1)); }};
            STTx const loanImpair{
                ttLOAN_MANAGE, [](STObject& tx) { tx.setFieldU32(sfFlags, tfLoanImpair); }};
            STTx const loanDefault{
                ttLOAN_MANAGE, [](STObject& tx) { tx.setFieldU32(sfFlags, tfLoanDefault); }};
            auto const changeVault = [&](Adjustments const& adjustments) {
                return [&, adjustments](Account const& a1, Account const&, ApplyContext& ac) {
                    return kAdjust(ac.view(), vaultOf(a1, ac), adjustments);
                };
            };
            // Expects the vault to be of the given version, then credits AssetsAvailable with no
            // matching change in the vault's balance.
            auto const creditWithoutBalance =
                [&](VaultVersion version, std::optional<Keylet> const& keylet = std::nullopt) {
                    return
                        [&, version, keylet](Account const& a1, Account const&, ApplyContext& ac) {
                            Keylet const vaultKeylet = keylet ? *keylet : vaultOf(a1, ac);
                            auto const sleVault = ac.view().read(vaultKeylet);
                            if (!BEAST_EXPECT(sleVault && getVaultVersion(sleVault) == version))
                                return false;
                            return kAdjust(
                                ac.view(),
                                vaultKeylet,
                                Adjustments{.assetsTotal = 1, .assetsAvailable = 1});
                        };
                };

            doInvariantCheck(
                makeEnv(all_),
                {
                    "loan transaction must change vault balance and assets available by equal "
                    "amount",
                },
                creditWithoutBalance(VaultVersion::FixedPrecision),
                XRPAmount{},
                loanPay,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);
            // Not checked without fixLendingProtocolV1_2.
            doInvariantCheck(
                makeEnv(all_ - fixLendingProtocolV1_2),
                {},
                creditWithoutBalance(VaultVersion::FixedPrecision),
                XRPAmount{},
                loanPay,
                {tesSUCCESS, tesSUCCESS},
                precloseXrp);
            // Not checked on a CashBasis vault, with fixLendingProtocolV1_2 enabled after it was
            // created.
            doInvariantCheck(
                makeEnv(withoutFixedPrecision(all_)),
                {},
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    if (!BEAST_EXPECT(cashBasisVaultKeylet))
                        return false;
                    return creditWithoutBalance(VaultVersion::CashBasis, cashBasisVaultKeylet)(
                        a1, a2, ac);
                },
                XRPAmount{},
                loanPay,
                {tesSUCCESS, tesSUCCESS},
                precloseXrpThenFix);
            // Nor on a Legacy vault, with featureLendingProtocolV1_1 and fixLendingProtocolV1_2
            // enabled after it was created.
            doInvariantCheck(
                makeEnv(withoutFixedPrecision(all_) - featureLendingProtocolV1_1),
                {},
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    if (!BEAST_EXPECT(cashBasisVaultKeylet))
                        return false;
                    return creditWithoutBalance(VaultVersion::Legacy, cashBasisVaultKeylet)(
                        a1, a2, ac);
                },
                XRPAmount{},
                loanPay,
                {tesSUCCESS, tesSUCCESS},
                [&](Account const& a1, Account const& a2, Env& env) {
                    bool const ok = precloseXrpThenFix(a1, a2, env);
                    env.enableFeature(featureLendingProtocolV1_1);
                    env.close();
                    return ok;
                });

            // A loan payment that mints vault shares.
            doInvariantCheck(
                makeEnv(all_),
                {"loan transaction must not change vault shares"},
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    return kAdjust(
                        ac.view(),
                        vaultOf(a1, ac),
                        Adjustments{
                            .sharesTotal = 1,
                            .accountShares = AccountAmount{.account = a2.id(), .amount = 1},
                        });
                },
                XRPAmount{},
                loanPay,
                // Share minting also trips an invariant that runs on any result.
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                precloseXrp);

            // A loan payment that takes assets out of the vault.
            doInvariantCheck(
                makeEnv(all_),
                {"loan payment must not lower assets available"},
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    return kAdjust(
                        ac.view(),
                        vaultOf(a1, ac),
                        Adjustments{
                            .assetsTotal = -1,
                            .assetsAvailable = -1,
                            .vaultAssets = -1,
                            .accountAssets = AccountAmount{.account = a2.id(), .amount = 1},
                        });
                },
                XRPAmount{},
                loanPay,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // A loan payment that raises AssetsDeployed.
            doInvariantCheck(
                makeEnv(all_),
                {
                    "loan transaction must change AssetsDeployed by the change in its loans' "
                    "PrincipalOutstanding",
                },
                changeVault(Adjustments{.assetsTotal = 1, .assetsDeployed = 1}),
                XRPAmount{},
                loanPay,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // A loan payment that raises the paper loss.
            doInvariantCheck(
                makeEnv(all_),
                {
                    "loan transaction must change loss unrealized by the change in its impaired "
                    "loans' PrincipalOutstanding",
                },
                changeVault(Adjustments{.lossUnrealized = 1}),
                XRPAmount{},
                loanPay,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // A loan origination that lowers AssetsAvailable by less than the principal.
            doInvariantCheck(
                makeEnv(all_),
                {"loan origination must lower assets available by the principal"},
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    return kAdjust(
                        ac.view(),
                        vaultOf(a1, ac),
                        Adjustments{
                            .assetsTotal = -199,
                            .assetsAvailable = -199,
                            .vaultAssets = -199,
                            .accountAssets = AccountAmount{.account = a2.id(), .amount = 199},
                        });
                },
                XRPAmount{},
                STTx{ttLOAN_SET, [](STObject& tx) { tx.at(sfPrincipalRequested) = Number(200); }},
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // A loan origination that books one more unit of interest than the loan holds.
            doInvariantCheck(
                makeEnv(all_),
                {
                    "loan transaction must change yield unrealized by the change in its loans' "
                    "interest outstanding",
                },
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    return kAdjust(
                        ac.view(),
                        vaultOf(a1, ac),
                        Adjustments{
                            .assetsAvailable = -200,
                            .assetsDeployed = 200,
                            .yieldUnrealized = 51,
                            .vaultAssets = -200,
                            .accountAssets = AccountAmount{.account = a2.id(), .amount = 200},
                            .createLoan =
                                LoanParams{
                                    .principalOutstanding = 200,
                                    .totalValueOutstanding = 250,
                                    .borrower = a2.id(),
                                },
                        });
                },
                XRPAmount{},
                STTx{ttLOAN_SET, [](STObject& tx) { tx.at(sfPrincipalRequested) = Number(200); }},
                // The loan has no broker, which trips an invariant that runs on any result.
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                precloseXrp);

            // An impairment that moves assets.
            doInvariantCheck(
                makeEnv(all_),
                {"loan impairment must not change assets available or yield unrealized"},
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    return kAdjust(
                        ac.view(),
                        vaultOf(a1, ac),
                        Adjustments{
                            .assetsTotal = 1,
                            .assetsAvailable = 1,
                            .vaultAssets = 1,
                            .accountAssets = AccountAmount{.account = a2.id(), .amount = -1},
                        });
                },
                XRPAmount{},
                loanImpair,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // An impairment that moves AssetsDeployed.
            doInvariantCheck(
                makeEnv(all_),
                {
                    "loan transaction must change AssetsDeployed by the change in its loans' "
                    "PrincipalOutstanding",
                },
                changeVault(Adjustments{.assetsTotal = 1, .assetsDeployed = 1}),
                XRPAmount{},
                loanImpair,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // An impairment that moves YieldUnrealized.
            doInvariantCheck(
                makeEnv(all_),
                {"loan impairment must not change assets available or yield unrealized"},
                changeVault(Adjustments{.yieldUnrealized = 1}),
                XRPAmount{},
                loanImpair,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // A default that takes assets out of the vault.
            doInvariantCheck(
                makeEnv(all_),
                {
                    "loan default must not lower assets available or credit the vault more than "
                    "the loan broker pays",
                },
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    return kAdjust(
                        ac.view(),
                        vaultOf(a1, ac),
                        Adjustments{
                            .assetsTotal = -1,
                            .assetsAvailable = -1,
                            .vaultAssets = -1,
                            .accountAssets = AccountAmount{.account = a2.id(), .amount = 1},
                        });
                },
                XRPAmount{},
                loanDefault,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);

            // A default whose cover comes from an account other than the LoanBroker
            // pseudo-account.
            doInvariantCheck(
                makeEnv(all_),
                {
                    "loan default must not lower assets available or credit the vault more than "
                    "the loan broker pays",
                },
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    return kAdjust(
                        ac.view(),
                        vaultOf(a1, ac),
                        Adjustments{
                            .assetsTotal = 1,
                            .assetsAvailable = 1,
                            .vaultAssets = 1,
                            .accountAssets = AccountAmount{.account = a2.id(), .amount = -1},
                        });
                },
                XRPAmount{},
                loanDefault,
                {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                precloseXrp);
        }

        // Loan flags may only change under the transaction types that own
        // those transitions.
        {
            struct Case
            {
                std::uint32_t before;
                std::uint32_t after;
                std::string expected;
            };
            auto const cases = std::to_array<Case>({
                {
                    .before = 0,
                    .after = lsfLoanImpaired,
                    .expected = "lsfLoanImpaired changed outside LoanManage or LoanPay",
                },
                {
                    .before = lsfLoanImpaired,
                    .after = 0,
                    .expected = "lsfLoanImpaired changed outside LoanManage or LoanPay",
                },
                {
                    .before = 0,
                    .after = lsfLoanDefault,
                    .expected = "lsfLoanDefault changed outside LoanManage",
                },
            });

            for (auto const& c : cases)
            {
                auto const outcome = runLoanChange(
                    STTx{ttACCOUNT_SET, [](STObject&) {}},
                    [&c](SLE& sle, std::uint32_t) { sle.setFieldU32(sfFlags, c.before); },
                    [&c](SLE& sle, std::uint32_t) { sle.setFieldU32(sfFlags, c.after); });
                if (!outcome)
                    continue;
                BEAST_EXPECT(outcome->result == tecINVARIANT_FAILED);
                BEAST_EXPECT(outcome->logs.contains(c.expected));
            }
        }

        // On a FixedPrecision vault, neither a payment nor LoanManage may clear lsfLoanImpaired on
        // a loan that has payments remaining and is late. Every other way of clearing the flag must
        // be let through.
        {
            // The state of the loan once lsfLoanImpaired has been cleared.
            enum class AfterImage {
                // The next payment is overdue.
                Late,
                // The next payment is not due yet.
                UpToDate,
                // No payments are left. The balances and the due date are zero,
                // and a due date of zero reads as overdue.
                PaidOff,
            };
            struct Case
            {
                bool fixEnabled;
                TxType txType;
                AfterImage afterImage;
                bool expectFailure;
            };
            auto const cases = std::to_array<Case>({
                {
                    .fixEnabled = true,
                    .txType = ttLOAN_PAY,
                    .afterImage = AfterImage::Late,
                    .expectFailure = true,
                },
                {
                    .fixEnabled = true,
                    .txType = ttLOAN_PAY,
                    .afterImage = AfterImage::UpToDate,
                    .expectFailure = false,
                },
                {
                    .fixEnabled = true,
                    .txType = ttLOAN_PAY,
                    .afterImage = AfterImage::PaidOff,
                    .expectFailure = false,
                },
                // The same change as the failing case, without the amendment.
                {
                    .fixEnabled = false,
                    .txType = ttLOAN_PAY,
                    .afterImage = AfterImage::Late,
                    .expectFailure = false,
                },
                // The failing change made by the broker, with and without the amendment.
                {
                    .fixEnabled = true,
                    .txType = ttLOAN_MANAGE,
                    .afterImage = AfterImage::Late,
                    .expectFailure = true,
                },
                {
                    .fixEnabled = false,
                    .txType = ttLOAN_MANAGE,
                    .afterImage = AfterImage::Late,
                    .expectFailure = false,
                },
            });

            for (auto const& c : cases)
            {
                auto const fillTx = [&c](STObject& obj) {
                    if (c.txType == ttLOAN_MANAGE)
                    {
                        obj.setFieldU32(sfFlags, tfLoanUnimpair);
                    }
                    else
                    {
                        obj.setFieldAmount(sfAmount, XRPAmount(50));
                    }
                };
                // Writes what is left of the loan. Each payment is worth 30 of principal and 50 in
                // total.
                auto const setSchedule =
                    [](SLE& sle, std::uint32_t remaining, std::uint32_t dueDate) {
                        sle.setFieldU32(sfPaymentRemaining, remaining);
                        sle.at(sfPrincipalOutstanding) = Number(30 * remaining);
                        sle.at(sfTotalValueOutstanding) = Number(50 * remaining);
                        sle.setFieldU32(sfNextPaymentDueDate, dueDate);
                    };
                // Three payments are left and the next one is a period and a half overdue.
                auto const seedLateImpairedLoan = [&setSchedule](SLE& sle, std::uint32_t now) {
                    sle.at(sfPaymentInterval) = 10u;
                    setSchedule(sle, 3, now - 15);
                    sle.setFieldU32(sfFlags, lsfLoanImpaired);
                };
                auto const clearImpairment = [&c, &setSchedule](SLE& sle, std::uint32_t now) {
                    sle.setFieldU32(sfFlags, 0);
                    // The broker changes the flag only. A payment also pays the loan down and
                    // moves the due date by one period for each payment made.
                    if (c.txType != ttLOAN_PAY)
                        return;
                    switch (c.afterImage)
                    {
                        case AfterImage::Late:
                            setSchedule(sle, 2, now - 5);
                            break;
                        case AfterImage::UpToDate:
                            setSchedule(sle, 1, now + 5);
                            break;
                        case AfterImage::PaidOff:
                            setSchedule(sle, 0, 0);
                            break;
                    }
                };

                // The cases without fixLendingProtocolV1_2 switch it off once the vault exists, so
                // the vault is FixedPrecision in every case.
                auto const outcome = runLoanChange(
                    STTx{c.txType, fillTx},
                    seedLateImpairedLoan,
                    clearImpairment,
                    c.fixEnabled ? std::nullopt : std::optional{fixLendingProtocolV1_2});
                if (!outcome)
                    continue;

                // Every other invariant accepts these changes, so the result depends on this check
                // alone.
                TER const expectedResult =
                    c.expectFailure ? TER{tecINVARIANT_FAILED} : TER{tesSUCCESS};
                BEAST_EXPECT(outcome->result == expectedResult);
                BEAST_EXPECT(
                    outcome->logs.contains("lsfLoanImpaired cleared while the loan is late") ==
                    c.expectFailure);
            }
        }

        // On a FixedPrecision vault with fixLendingProtocolV1_2, a loan transaction moves
        // AssetsDeployed by the change in the loan's PrincipalOutstanding, and LossUnrealized by
        // the change in the PrincipalOutstanding it holds while impaired. runLoanChange books the
        // loan's change in the vault, so each change passes as it is and fails once the vault is
        // moved by one more.
        {
            STTx const loanPay{
                ttLOAN_PAY, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(50)); }};
            auto const loanManage = [](std::uint32_t flags) {
                return STTx{
                    ttLOAN_MANAGE, [flags](STObject& tx) { tx.setFieldU32(sfFlags, flags); }};
            };
            // Three payments of 30 principal and 50 in total are left, one every 10 seconds. A
            // late loan's next payment is 15 seconds overdue, otherwise it is due in 5 seconds.
            auto const seedLoan = [](bool impaired, bool late) -> EditLoan {
                return [impaired, late](SLE& sle, std::uint32_t now) {
                    sle.at(sfPaymentInterval) = 10u;
                    sle.setFieldU32(sfPaymentRemaining, 3);
                    sle.at(sfPrincipalOutstanding) = Number(90);
                    sle.at(sfTotalValueOutstanding) = Number(150);
                    sle.setFieldU32(sfNextPaymentDueDate, late ? now - 15 : now + 5);
                    sle.setFieldU32(sfFlags, impaired ? std::uint32_t{lsfLoanImpaired} : 0u);
                };
            };
            auto const moveVault = [](SF_NUMBER const& field, int amount) -> EditVault {
                return [&field, amount](SLE& vault) { vault.at(field) += Number(amount); };
            };
            auto const moveDeployed = [](int amount) -> EditVault {
                return [amount](SLE& vault) {
                    vault.at(sfAssetsDeployed) += Number(amount);
                    vault.at(sfAssetsTotal) += Number(amount);
                };
            };
            std::string const deployedRule =
                "loan transaction must change AssetsDeployed by the change in its loans' "
                "PrincipalOutstanding";
            std::string const lossRule =
                "loan transaction must change loss unrealized by the change in its impaired "
                "loans' PrincipalOutstanding";
            std::string const yieldRule =
                "loan transaction must change yield unrealized by the change in its loans' "
                "interest outstanding";

            struct Break
            {
                EditVault changeVault;
                std::string expected;
            };
            struct Case
            {
                std::string name;
                STTx tx;
                EditLoan seedLoan;
                EditLoan changeLoan;
                std::vector<Break> breaks;
            };
            std::vector<Case> const cases{
                {
                    .name = "impair",
                    .tx = loanManage(tfLoanImpair),
                    .seedLoan = seedLoan(false, true),
                    .changeLoan = [](SLE& sle, std::uint32_t) { sle.setFlag(lsfLoanImpaired); },
                    .breaks =
                        {
                            {.changeVault = moveVault(sfLossUnrealized, 1), .expected = lossRule},
                            {.changeVault = moveVault(sfYieldUnrealized, 1), .expected = yieldRule},
                        },
                },
                {
                    .name = "unimpair",
                    .tx = loanManage(tfLoanUnimpair),
                    .seedLoan = seedLoan(true, false),
                    .changeLoan = [](SLE& sle, std::uint32_t) { sle.clearFlag(lsfLoanImpaired); },
                    .breaks =
                        {
                            {.changeVault = moveVault(sfLossUnrealized, 1), .expected = lossRule},
                            {
                                .changeVault = moveVault(sfYieldUnrealized, -1),
                                .expected = yieldRule,
                            },
                        },
                },
                {
                    .name = "default of an impaired loan",
                    .tx = loanManage(tfLoanDefault),
                    .seedLoan = seedLoan(true, true),
                    .changeLoan =
                        [](SLE& sle, std::uint32_t) {
                            sle.setFlag(lsfLoanDefault);
                            sle.setFieldU32(sfPaymentRemaining, 0);
                            sle.at(sfPrincipalOutstanding) = Number(0);
                            sle.at(sfTotalValueOutstanding) = Number(0);
                            sle.setFieldU32(sfNextPaymentDueDate, 0);
                        },
                    .breaks =
                        {
                            {.changeVault = moveDeployed(1), .expected = deployedRule},
                            {.changeVault = moveVault(sfLossUnrealized, 1), .expected = lossRule},
                            {
                                // The default takes the loan's 60 of interest off, so 61 more
                                // leaves YieldUnrealized higher than before.
                                .changeVault = moveVault(sfYieldUnrealized, 61),
                                .expected = "loan default must not raise yield unrealized",
                            },
                            {
                                .changeVault = moveVault(sfYieldUnrealized, -1),
                                .expected = yieldRule,
                            },
                        },
                },
                {
                    .name = "payment on an impaired loan that stays late",
                    .tx = loanPay,
                    .seedLoan = seedLoan(true, true),
                    .changeLoan =
                        [](SLE& sle, std::uint32_t now) {
                            sle.setFieldU32(sfPaymentRemaining, 2);
                            sle.at(sfPrincipalOutstanding) = Number(60);
                            sle.at(sfTotalValueOutstanding) = Number(100);
                            sle.setFieldU32(sfNextPaymentDueDate, now - 5);
                        },
                    .breaks =
                        {
                            {.changeVault = moveDeployed(-1), .expected = deployedRule},
                            {.changeVault = moveVault(sfLossUnrealized, 1), .expected = lossRule},
                            {.changeVault = moveVault(sfLossUnrealized, -1), .expected = lossRule},
                            {.changeVault = moveVault(sfYieldUnrealized, 1), .expected = yieldRule},
                            {
                                .changeVault = moveVault(sfYieldUnrealized, -1),
                                .expected = yieldRule,
                            },
                        },
                },
            };

            // Every case also fails with the broker's DebtTotal one off the loan's principal.
            std::string const debtRule =
                "Loan Broker debt total must change by the change in its loans' "
                "PrincipalOutstanding";
            auto const moveDebt = [](int amount) -> EditVault {
                return [amount](SLE& broker) { broker.at(sfDebtTotal) += Number(amount); };
            };

            for (auto const& c : cases)
            {
                if (auto const outcome = runLoanChange(c.tx, c.seedLoan, c.changeLoan))
                    BEAST_EXPECTS(outcome->result == tesSUCCESS, c.name + ": " + outcome->logs);
                for (auto const& b : c.breaks)
                {
                    auto const outcome =
                        runLoanChange(c.tx, c.seedLoan, c.changeLoan, std::nullopt, b.changeVault);
                    if (!outcome)
                        continue;
                    BEAST_EXPECTS(outcome->result == tecINVARIANT_FAILED, c.name);
                    BEAST_EXPECTS(
                        outcome->logs.contains(b.expected), c.name + ": " + outcome->logs);
                }
                for (int const amount : {1, -1})
                {
                    auto const outcome = runLoanChange(
                        c.tx, c.seedLoan, c.changeLoan, std::nullopt, {}, moveDebt(amount));
                    if (!outcome)
                        continue;
                    BEAST_EXPECTS(outcome->result == tecINVARIANT_FAILED, c.name);
                    BEAST_EXPECTS(outcome->logs.contains(debtRule), c.name + ": " + outcome->logs);
                }
            }
        }

        // ttLOAN_MANAGE (default): a defaulted loan atomically enters a
        // terminal state, which drops sfNextPaymentDueDate from the ledger
        // entry. Seed a loan that already carries lsfLoanDefault so the
        // "must newly set" check passes, then leave sfNextPaymentDueDate
        // present and non-zero on the after-image; the residual due-date
        // check must then fire.
        {
            Env env{*this, all_};
            Account const a1{"A1"};
            Account const a2{"A2"};
            env.fund(XRP(1000), a1, a2);
            BEAST_EXPECT(precloseXrp(a1, a2, env));
            env.close();

            OpenView ov{*env.current()};

            auto const brokerKeylet = keylet::loanBroker(a1.id(), SeqProxy::rawSequence(1));
            auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
            // Pre-insert a loan that is not yet defaulted but has a
            // NextPaymentDueDate set; the apply-view mutation below flips
            // lsfLoanDefault (so the "must newly set" check passes) while
            // leaving the due date behind.
            {
                auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                sleLoan->setFieldU32(sfNextPaymentDueDate, 123);
                ov.rawInsert(sleLoan);
            }

            STTx const tx{
                ttLOAN_MANAGE, [](STObject& t) { t.setFieldU32(sfFlags, tfLoanDefault); }};
            test::StreamSink sink{beast::Severity::Warning};
            beast::Journal const jlog{sink};
            ApplyContext ac{
                env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
            CurrentTransactionRulesGuard const rulesGuard(ov.rules());

            auto const sleLoan = ac.view().peek(loanKeylet);
            if (!BEAST_EXPECT(sleLoan))
                return;
            sleLoan->setFieldU32(sfFlags, lsfLoanDefault);
            ac.view().update(sleLoan);

            auto transactor = makeTransactor(ac);
            if (!BEAST_EXPECT(transactor))
                return;
            TER const result = transactor->checkInvariants(
                tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
            BEAST_EXPECT(result == tecINVARIANT_FAILED);
            BEAST_EXPECT(sink.messages().str().contains(
                "Loan with zero payments must have zero next payment due date"));
        }

        // ttLOAN_PAY pre-featureLendingProtocolV1_1: finalizeLoanPay short-
        // circuits and returns success. The same "no vault balance change"
        // state that trips the check under V1_1 must be silently accepted
        // here.
        doInvariantCheck(
            makeEnv(all_ - featureLendingProtocolV1_1),
            {},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, Adjustments{});
            },
            XRPAmount{},
            STTx{ttLOAN_PAY, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(200)); }},
            {tesSUCCESS, tesSUCCESS},
            precloseXrp);

        // ttLOAN_PAY: cash is credited to the vault and a loan is created
        // rather than modified. This object-existence rule applies on both
        // invariant passes.
        doInvariantCheck(
            {"Loan created by a transaction other than LoanSet"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(
                    ac.view(),
                    keylet,
                    Adjustments{
                        .assetsTotal = 50,
                        .assetsAvailable = 50,
                        .vaultAssets = 50,
                        .accountAssets = AccountAmount{.account = a2.id(), .amount = -50},
                        .createLoan =
                            LoanParams{
                                .principalOutstanding = 100,
                                .totalValueOutstanding = 100,
                                .borrower = a1.id(),
                            },
                    });
            },
            XRPAmount{},
            STTx{ttLOAN_PAY, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(50)); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        // ttLOAN_PAY: loss unrealized driven negative. The cash inflow is
        // valid, but loss unrealized is set below zero.
        doInvariantCheck(
            {"loss unrealized must not be negative"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(
                    ac.view(),
                    keylet,
                    Adjustments{
                        .assetsTotal = 100,
                        .assetsAvailable = 100,
                        .lossUnrealized = -1,
                        .vaultAssets = 100,
                        .accountAssets = AccountAmount{.account = a2.id(), .amount = -100},
                    });
            },
            XRPAmount{},
            STTx{ttLOAN_PAY, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(200)); }},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        // ttLOAN_PAY success post-conditions. A loan left with payments still
        // remaining after a successful payment must show that payment in its
        // balance and schedule: neither PrincipalOutstanding nor
        // TotalValueOutstanding may increase, at least one of them must
        // strictly decrease, PaymentRemaining must strictly decrease, and
        // NextPaymentDueDate must advance by a positive multiple of
        // PaymentInterval. Each failing case seeds the same loan, then applies
        // an after-image that breaks exactly one of those conditions.
        {
            struct Case
            {
                Number principal;
                Number totalValue;
                std::uint32_t remaining;
                std::uint32_t dueDate;
                std::string expected;
            };
            auto const cases = std::to_array<Case>({
                {
                    .principal = Number(100),
                    .totalValue = Number(150),
                    .remaining = 1,
                    .dueDate = 110,
                    .expected = "loan pay must decrease PrincipalOutstanding or "
                                "TotalValueOutstanding",
                },
                {
                    .principal = Number(110),
                    .totalValue = Number(150),
                    .remaining = 1,
                    .dueDate = 110,
                    .expected = "loan pay must not increase PrincipalOutstanding",
                },
                {
                    .principal = Number(50),
                    .totalValue = Number(160),
                    .remaining = 1,
                    .dueDate = 110,
                    .expected = "loan pay must not increase TotalValueOutstanding",
                },
                {
                    .principal = Number(50),
                    .totalValue = Number(150),
                    .remaining = 2,
                    .dueDate = 110,
                    .expected = "loan pay must decrease PaymentRemaining",
                },
                {
                    .principal = Number(50),
                    .totalValue = Number(150),
                    .remaining = 1,
                    .dueDate = 100,
                    .expected = "loan pay must advance NextPaymentDueDate",
                },
                // Advanced, but not by a whole number of payment intervals.
                {
                    .principal = Number(50),
                    .totalValue = Number(150),
                    .remaining = 1,
                    .dueDate = 105,
                    .expected = "loan pay must advance NextPaymentDueDate",
                },
            });

            for (auto const& c : cases)
            {
                Env env{*this, all_};
                Account const a1{"A1"};
                Account const a2{"A2"};
                env.fund(XRP(1000), a1, a2);
                auto const keys = createClosedXrpBroker(a1, env);
                if (!keys)
                    continue;
                auto const& brokerKeylet = keys->second;

                OpenView ov{*env.current()};
                auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
                {
                    auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                    sleLoan->at(sfPrincipalOutstanding) = Number(100);
                    sleLoan->at(sfTotalValueOutstanding) = Number(150);
                    sleLoan->at(sfPaymentInterval) = 10u;
                    sleLoan->setFieldU32(sfPaymentRemaining, 2);
                    sleLoan->setFieldU32(sfNextPaymentDueDate, 100);
                    ov.rawInsert(sleLoan);
                }

                STTx const tx{
                    ttLOAN_PAY, [](STObject& t) { t.setFieldAmount(sfAmount, XRPAmount(50)); }};
                test::StreamSink sink{beast::Severity::Warning};
                beast::Journal const jlog{sink};
                ApplyContext ac{
                    env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
                CurrentTransactionRulesGuard const rulesGuard(ov.rules());

                auto const sleLoan = ac.view().peek(loanKeylet);
                if (!BEAST_EXPECT(sleLoan))
                    continue;
                sleLoan->at(sfPrincipalOutstanding) = c.principal;
                sleLoan->at(sfTotalValueOutstanding) = c.totalValue;
                sleLoan->setFieldU32(sfPaymentRemaining, c.remaining);
                sleLoan->setFieldU32(sfNextPaymentDueDate, c.dueDate);
                ac.view().update(sleLoan);

                auto transactor = makeTransactor(ac);
                if (!BEAST_EXPECT(transactor))
                    continue;
                TER const result = transactor->checkInvariants(
                    tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
                BEAST_EXPECT(result == tecINVARIANT_FAILED);
                BEAST_EXPECT(sink.messages().str().contains(c.expected));
            }

            // Principal may stick while TotalValueOutstanding falls. This
            // after-image is only a Loan mutation, so other (vault) invariants
            // still fail under Full scope; ValidLoan itself must not.
            {
                Env env{*this, all_};
                Account const a1{"A1"};
                Account const a2{"A2"};
                env.fund(XRP(1000), a1, a2);
                auto const keys = createClosedXrpBroker(a1, env);
                if (!keys)
                {
                    fail();
                }
                else
                {
                    auto const& brokerKeylet = keys->second;
                    OpenView ov{*env.current()};
                    auto const loanKeylet =
                        keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
                    {
                        auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                        sleLoan->at(sfPrincipalOutstanding) = Number(100);
                        sleLoan->at(sfTotalValueOutstanding) = Number(150);
                        sleLoan->at(sfPaymentInterval) = 10u;
                        sleLoan->setFieldU32(sfPaymentRemaining, 2);
                        sleLoan->setFieldU32(sfNextPaymentDueDate, 100);
                        ov.rawInsert(sleLoan);
                    }

                    STTx const tx{
                        ttLOAN_PAY, [](STObject& t) { t.setFieldAmount(sfAmount, XRPAmount(50)); }};
                    test::StreamSink sink{beast::Severity::Warning};
                    beast::Journal const jlog{sink};
                    ApplyContext ac{
                        env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
                    CurrentTransactionRulesGuard const rulesGuard(ov.rules());

                    auto const sleLoan = ac.view().peek(loanKeylet);
                    if (BEAST_EXPECT(sleLoan))
                    {
                        sleLoan->at(sfPrincipalOutstanding) = Number(100);
                        sleLoan->at(sfTotalValueOutstanding) = Number(140);
                        sleLoan->setFieldU32(sfPaymentRemaining, 1);
                        sleLoan->setFieldU32(sfNextPaymentDueDate, 110);
                        ac.view().update(sleLoan);

                        auto transactor = makeTransactor(ac);
                        if (BEAST_EXPECT(transactor))
                        {
                            std::ignore = transactor->checkInvariants(
                                tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
                            auto const logs = sink.messages().str();
                            BEAST_EXPECT(!logs.contains("Invariant failed: Loan"));
                            BEAST_EXPECT(!logs.contains("loan pay"));
                        }
                    }
                }
            }
        }

        // ttLOAN_MANAGE (default): the write-off is rounded downward at the
        // pre-default AssetsTotal scale. A near-total IOU default can leave
        // valid positive dust while moving the posterior AssetsTotal to a much
        // finer scale. The dust must be bounded by the former scale rather than
        // compared with one unit at the posterior scale.
        //
        // CashBasis, not FixedPrecision: AssetsTotal is set independently of
        // AssetsAvailable plus the vault's AssetsDeployed, which the FixedPrecision
        // sync invariant rejects.
        {
            // The Vault is created before fixLendingProtocolV1_2, so it stays CashBasis.
            Env env{*this, withoutFixedPrecision(all_ | featureLendingProtocolV1_1)};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const borrower{"borrower"};
            env.fund(XRP(1000), issuer, owner, borrower);
            env.close();

            PrettyAsset const iouAsset{issuer["IOU"]};
            auto const brokerKeylet = createLoanBroker(owner, env, iouAsset);
            auto const sleBrokerBase = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBrokerBase))
                return;
            auto const vaultKeylet = keylet::vault(sleBrokerBase->at(sfVaultID));
            env.close();
            if (auto const sleVault = env.le(vaultKeylet); BEAST_EXPECT(sleVault))
                BEAST_EXPECT(getVaultVersion(sleVault) == VaultVersion::CashBasis);
            env.enableFeature(fixLendingProtocolV1_2);
            env.close();

            Number const assetsTotalBefore{1, 1};
            Number const loanOwed{9'999'999'999'999'999LL, -15};
            Number const assetsTotalAfter{1, -14};
            auto const beforeScale = scale(assetsTotalBefore, iouAsset);
            auto const afterScale = scale(assetsTotalAfter, iouAsset);
            Number const residual = (assetsTotalAfter - assetsTotalBefore) - (-loanOwed);
            Number const beforeTolerance{1, beforeScale};
            Number const afterTolerance{1, afterScale};

            BEAST_EXPECT(afterScale < beforeScale);
            BEAST_EXPECT(residual > beast::kZero && residual < beforeTolerance);
            BEAST_EXPECT(residual > afterTolerance);

            OpenView ov{*env.current()};
            {
                auto const sleVaultRead = ov.read(vaultKeylet);
                if (!BEAST_EXPECT(sleVaultRead))
                    return;
                auto const sleVault = std::make_shared<SLE>(*sleVaultRead);
                sleVault->at(sfAssetsTotal) = assetsTotalBefore;
                sleVault->at(sfAssetsAvailable) = Number(0);
                ov.rawReplace(sleVault);

                auto const sharesKeylet = keylet::mptokenIssuance(sleVaultRead->at(sfShareMPTID));
                auto const sleSharesRead = ov.read(sharesKeylet);
                if (!BEAST_EXPECT(sleSharesRead))
                    return;
                auto const sleShares = std::make_shared<SLE>(*sleSharesRead);
                sleShares->at(sfOutstandingAmount) = std::uint64_t{1};
                ov.rawReplace(sleShares);
            }
            {
                auto const sleBrokerRead = ov.read(brokerKeylet);
                if (!BEAST_EXPECT(sleBrokerRead))
                    return;
                auto const sleBroker = std::make_shared<SLE>(*sleBrokerRead);
                sleBroker->at(sfDebtTotal) = loanOwed;
                ov.rawReplace(sleBroker);
            }
            auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
            {
                auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, borrower.id());
                sleLoan->at(sfPrincipalOutstanding) = loanOwed;
                sleLoan->at(sfTotalValueOutstanding) = loanOwed;
                sleLoan->setFieldU32(sfPaymentRemaining, 1);
                ov.rawInsert(sleLoan);
            }

            STTx const tx{
                ttLOAN_MANAGE, [](STObject& t) { t.setFieldU32(sfFlags, tfLoanDefault); }};
            test::StreamSink sink{beast::Severity::Warning};
            beast::Journal const jlog{sink};
            ApplyContext ac{
                env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
            CurrentTransactionRulesGuard const rulesGuard(ov.rules());

            {
                auto const sleVault = ac.view().peek(vaultKeylet);
                if (!BEAST_EXPECT(sleVault))
                    return;
                sleVault->at(sfAssetsTotal) = assetsTotalAfter;
                ac.view().update(sleVault);
            }
            {
                auto const sleBroker = ac.view().peek(brokerKeylet);
                if (!BEAST_EXPECT(sleBroker))
                    return;
                sleBroker->at(sfDebtTotal) = Number(0);
                ac.view().update(sleBroker);
            }
            {
                auto const sleLoan = ac.view().peek(loanKeylet);
                if (!BEAST_EXPECT(sleLoan))
                    return;
                sleLoan->at(sfPrincipalOutstanding) = Number(0);
                sleLoan->at(sfTotalValueOutstanding) = Number(0);
                sleLoan->setFieldU32(sfPaymentRemaining, 0);
                sleLoan->setFieldU32(sfFlags, lsfLoanDefault);
                ac.view().update(sleLoan);
            }

            auto transactor = makeTransactor(ac);
            if (!BEAST_EXPECT(transactor))
                return;
            TER const result = transactor->checkInvariants(
                tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
            BEAST_EXPECT(result == tesSUCCESS);
        }

        // A loan may only be deleted by a LoanDelete transaction, and only once
        // it is fully paid off. Both branches are exercised by creating a real
        // loan in the Preclose (so it exists in the base ledger with outstanding
        // principal) and then erasing it in the Precheck.
        {
            Keylet loanKeylet = keylet::amendments();
            auto const precloseLoan = [&loanKeylet, this](
                                          Account const& a1, Account const& a2, Env& env) -> bool {
                PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
                auto const brokerKeylet = createLoanBroker(a1, env, xrpAsset);
                auto const brokerSle = env.le(brokerKeylet);
                if (!BEAST_EXPECT(brokerSle))
                    return false;
                auto const vaultKeylet = keylet::vault(brokerSle->at(sfVaultID));
                Vault const vault{env};
                env(vault.deposit(
                    {.depositor = a1, .id = vaultKeylet.key, .amount = xrpAsset(100)}));
                env.close(std::chrono::seconds{61});

                loanKeylet = keylet::loan(
                    brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
                env(loan::set(a2, brokerKeylet.key, xrpAsset(50).value()),
                    loan::kCounterparty(a1),
                    Sig(sfCounterpartySignature, a1),
                    loan::kPaymentInterval(60),
                    loan::kPaymentTotal(1),
                    Fee(env.current()->fees().base * 2));
                env.close();
                return BEAST_EXPECT(env.le(loanKeylet));
            };

            auto const eraseLoan = [&loanKeylet](Account const&, Account const&, ApplyContext& ac) {
                auto const sle = ac.view().peek(loanKeylet);
                if (!sle)
                    return false;
                ac.view().erase(sle);
                return true;
            };

            // Deleting the loan under any transaction type other than LoanDelete
            // (here the neutral ttACCOUNT_SET) is a violation, even while the
            // loan still has outstanding obligations: the transaction-type check
            // fires before the not-fully-paid-off check.
            doInvariantCheck(
                {"Loan deleted by a transaction other than LoanDelete"},
                eraseLoan,
                XRPAmount{},
                STTx{ttACCOUNT_SET, [](STObject&) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                precloseLoan);
        }

        STTx const loanSetTx{
            ttLOAN_SET, [](STObject& tx) { tx.at(sfPrincipalRequested) = Number(0); }};

        // Loan interest due (total value less principal and management fee) must
        // never be negative. The loan below carries a total value short of its
        // principal, while every individual field stays non-negative. A real
        // broker over an XRP vault is created in the preclose, both so the
        // earlier broker-existence checks pass and so the deficit is measured
        // in an integral asset domain, where no rounding tolerance applies.
        {
            Keylet brokerKeylet = keylet::amendments();
            auto const precloseBroker = [&brokerKeylet, this](
                                            Account const& a1, Account const&, Env& env) -> bool {
                PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
                brokerKeylet = this->createLoanBroker(a1, env, xrpAsset);
                env.close();
                return BEAST_EXPECT(env.le(brokerKeylet));
            };

            doInvariantCheck(
                {"Loan interest due is negative"},
                [&](Account const&, Account const& a2, ApplyContext& ac) {
                    auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                    sleLoan->at(sfPrincipalOutstanding) = Number(100);
                    sleLoan->at(sfTotalValueOutstanding) = Number(90);
                    sleLoan->setFieldU32(sfPaymentRemaining, 1);
                    ac.view().insert(sleLoan);
                    return true;
                },
                XRPAmount{},
                loanSetTx,
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                precloseBroker);
        }

        // Each of these loan STNumber fields must never be negative. The loan
        // is created directly with a single field set negative while the
        // paid-off bookkeeping is kept consistent, so that only the "<field>
        // is negative" check trips.
        for (auto const field : {
                 &sfLoanServiceFee,
                 &sfLatePaymentFee,
                 &sfClosePaymentFee,
                 &sfPrincipalOutstanding,
                 &sfTotalValueOutstanding,
                 &sfManagementFeeOutstanding,
             })
        {
            // The outstanding-balance fields also feed the paid-off checks, so
            // a loan carrying one must still have payments remaining; a loan
            // with only a negative fee stays fully paid off (zero remaining).
            bool const isOutstanding = *field == sfPrincipalOutstanding ||
                *field == sfTotalValueOutstanding || *field == sfManagementFeeOutstanding;
            doInvariantCheck(
                {field->getName() + " is negative"},
                [&, field](Account const& a1, Account const& a2, ApplyContext& ac) {
                    auto const brokerKeylet = keylet::loanBroker(a1.id(), SeqProxy::rawSequence(1));
                    auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                    sleLoan->at(*field) = Number(-10);
                    sleLoan->setFieldU32(sfPaymentRemaining, isOutstanding ? 1 : 0);
                    ac.view().insert(sleLoan);
                    return true;
                },
                XRPAmount{},
                loanSetTx);
        }

        // Mirror of the loop above for the strictly-positive constraint: a
        // loan's sfPeriodicPayment must always be > 0. Cover both boundary
        // failure modes (zero and negative).
        for (Number const& badValue : {Number(0), Number(-1)})
        {
            doInvariantCheck(
                {std::string{sfPeriodicPayment.getName()} + " is zero or negative"},
                [&, badValue](Account const& a1, Account const& a2, ApplyContext& ac) {
                    auto const brokerKeylet = keylet::loanBroker(a1.id(), SeqProxy::rawSequence(1));
                    auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                    sleLoan->at(sfPeriodicPayment) = badValue;
                    ac.view().insert(sleLoan);
                    return true;
                },
                XRPAmount{},
                loanSetTx);
        }

        // A loan with sfPaymentRemaining == 0 must be fully paid off in every
        // outstanding-balance dimension. Insert a bare loan that reports zero
        // payments remaining but still carries a non-zero principal owed; the
        // paid-off invariant must reject it before the later broker-existence
        // check has a chance to run.
        doInvariantCheck(
            {"Loan with zero payments remaining has not been paid off"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const brokerKeylet = keylet::loanBroker(a1.id(), SeqProxy::rawSequence(1));
                auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                sleLoan->at(sfPrincipalOutstanding) = Number(100);
                sleLoan->at(sfTotalValueOutstanding) = Number(100);
                sleLoan->at(sfPeriodicPayment) = Number(1);
                sleLoan->setFieldU32(sfPaymentRemaining, 0);
                ac.view().insert(sleLoan);
                return true;
            },
            XRPAmount{},
            loanSetTx);

        // Converse: a loan whose outstanding balances are all zero has been
        // fully paid off and must carry zero payments remaining. Insert a
        // fully-zeroed loan with sfPaymentRemaining = 1 to trip the check.
        doInvariantCheck(
            {"Fully paid off Loan still has payments remaining"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const brokerKeylet = keylet::loanBroker(a1.id(), SeqProxy::rawSequence(1));
                auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a2.id());
                sleLoan->setFieldU32(sfPaymentRemaining, 1);
                ac.view().insert(sleLoan);
                return true;
            },
            XRPAmount{},
            loanSetTx);

        // A loan must reference a live loan broker. A bare loan SLE is
        // inserted with every other loan-level field kept consistent so the
        // earlier ValidLoan checks pass; sfLoanBrokerID defaults to zero,
        // which resolves to no broker, and the broker-existence check trips.
        doInvariantCheck(
            {"Loan broker does not exist"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sleLoan = makeLoanSle(UInt256{}, 1, a2.id());
                ac.view().insert(sleLoan);
                return true;
            },
            XRPAmount{},
            loanSetTx);

        // A loan's broker must in turn reference a live vault. A real broker
        // is created in the preclose so its sfVaultID points at an existing
        // vault; the precheck then erases that vault and inserts a loan
        // referencing the broker, so the broker-existence check passes and
        // the broker-vault-existence check trips.
        {
            Keylet brokerKeylet = keylet::amendments();
            auto const precloseBroker = [&brokerKeylet, this](
                                            Account const& a1, Account const&, Env& env) -> bool {
                PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
                brokerKeylet = this->createLoanBroker(a1, env, xrpAsset);
                env.close();
                return BEAST_EXPECT(env.le(brokerKeylet));
            };

            doInvariantCheck(
                {"Loan broker vault does not exist"},
                [&brokerKeylet](Account const&, Account const&, ApplyContext& ac) {
                    auto const sleBroker = ac.view().peek(brokerKeylet);
                    if (!sleBroker)
                        return false;
                    auto const sleVault = ac.view().peek(keylet::vault(sleBroker->at(sfVaultID)));
                    if (!sleVault)
                        return false;
                    ac.view().erase(sleVault);

                    auto const loanKeylet =
                        keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
                    auto const sleLoan = std::make_shared<SLE>(loanKeylet);
                    sleLoan->at(sfLoanBrokerID) = brokerKeylet.key;
                    sleLoan->at(sfPrincipalOutstanding) = Number(0);
                    sleLoan->at(sfTotalValueOutstanding) = Number(0);
                    sleLoan->at(sfManagementFeeOutstanding) = Number(0);
                    sleLoan->at(sfPeriodicPayment) = Number(1);
                    sleLoan->setFieldU32(sfPaymentRemaining, 0);
                    ac.view().insert(sleLoan);
                    return true;
                },
                XRPAmount{},
                loanSetTx,
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                precloseBroker);
        }

        // ttVAULT_SET: owner is immutable (enforced by
        // NoModifiedUnmodifiableFields under featureLendingProtocolV1_1.
        doInvariantCheck(
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setAccountID(sfOwner, a2.id());
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        // ttVAULT_SET: withdrawal policy is immutable
        doInvariantCheck(
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setFieldU8(
                    sfWithdrawalPolicy,
                    static_cast<std::uint8_t>(sleVault->getFieldU8(sfWithdrawalPolicy) + 1));
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        // ttVAULT_SET: scale is immutable
        doInvariantCheck(
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setFieldU8(
                    sfScale, static_cast<std::uint8_t>(sleVault->getFieldU8(sfScale) + 1));
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        // featureLendingProtocolV1_1 moves the vault immutability checks from VaultInvariant to
        // InvariantCheck.
        doInvariantCheck(
            makeEnv(all_),
            {"changed an unchangeable field"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                sleVault->setFieldU8(
                    sfWithdrawalPolicy,
                    static_cast<std::uint8_t>(sleVault->getFieldU8(sfWithdrawalPolicy) + 1));
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject& tx) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        testcase << "Vault create";
        doInvariantCheck(
            {
                "created vault must be empty",
                "updated zero sized vault must have no assets outstanding",
                "create operation must not have updated a vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfAssetsTotal] = 9;
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "created vault must be empty",
                "updated zero sized vault must have no assets available",
                "assets available must not be greater than assets outstanding",
                "create operation must not have updated a vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfAssetsAvailable] = 9;
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "created vault must be empty",
                "loss unrealized must not exceed the difference between assets "
                "outstanding and available",
                "vault transaction must not change loss unrealized",
                "create operation must not have updated a vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfLossUnrealized] = 1;
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        // FixedPrecision-only: a new vault must have AssetsDeployed == 0.
        doInvariantCheck(
            {
                "created vault must be empty",
                "updated zero sized vault must have no AssetsDeployed",
                "create operation must not have updated a vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfAssetsDeployed] = Number{1};
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        // FixedPrecision-only: a new vault must have YieldUnrealized == 0.
        doInvariantCheck(
            {
                "created vault must be empty",
                "create operation must not have updated a vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfYieldUnrealized] = Number{1};
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "created vault must be empty",
                "create operation must not have updated a vault",
                "invalid OutstandingAmount balance 0 9 0",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                ac.view().update(sleVault);
                (*sleShares)[sfOutstandingAmount] = 9;
                ac.view().update(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "assets maximum must not be negative",
                "create operation must not have updated a vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                (*sleVault)[sfAssetsMaximum] = Number(-1);
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {
                "create operation must not have updated a vault",
                "shares issuer and vault pseudo-account must be the same",
                "shares issuer must be a pseudo-account",
                "shares issuer pseudo-account must point back to the vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                auto const sleVault = ac.view().peek(keylet);
                if (!sleVault)
                    return false;
                auto const sleShares =
                    ac.view().peek(keylet::mptokenIssuance((*sleVault)[sfShareMPTID]));
                if (!sleShares)
                    return false;
                ac.view().update(sleVault);
                (*sleShares)[sfIssuer] = a1.id();
                ac.view().update(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            [&](Account const& a1, Account const& a2, Env& env) {
                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                return true;
            });

        doInvariantCheck(
            {"vault created by a wrong transaction type", "account root created illegally"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                // The code below will create a valid vault with (almost) all
                // the invariants holding. Except one: it is created by the
                // wrong transaction type.
                auto const sequence = ac.view().seq();
                auto const vaultKeylet = keylet::vault(a1.id(), SeqProxy::rawSequence(sequence));
                auto const sleVault = std::make_shared<SLE>(vaultKeylet);
                auto const vaultPage = ac.view().dirInsert(
                    keylet::ownerDir(a1.id()), sleVault->key(), describeOwnerDir(a1.id()));
                sleVault->setFieldU64(sfOwnerNode, *vaultPage);

                auto const pseudoId = pseudoAccountAddress(ac.view(), vaultKeylet.key);
                // Create pseudo-account.
                auto const sleAccount = std::make_shared<SLE>(keylet::account(pseudoId));
                sleAccount->setAccountID(sfAccount, pseudoId);
                sleAccount->setFieldAmount(sfBalance, STAmount{});
                std::uint32_t const seqno =                             //
                    ac.view().rules().enabled(featureSingleAssetVault)  //
                    ? 0                                                 //
                    : sequence;
                sleAccount->setFieldU32(sfSequence, seqno);
                sleAccount->setFieldU32(
                    sfFlags, lsfDisableMaster | lsfDefaultRipple | lsfDepositAuth);
                sleAccount->setFieldH256(sfVaultID, vaultKeylet.key);
                ac.view().insert(sleAccount);

                auto const sharesMptId = makeMptID(sequence, pseudoId);
                auto const sharesKeylet = keylet::mptokenIssuance(sharesMptId);
                auto const sleShares = std::make_shared<SLE>(sharesKeylet);
                auto const sharesPage = ac.view().dirInsert(
                    keylet::ownerDir(pseudoId), sharesKeylet, describeOwnerDir(pseudoId));
                sleShares->setFieldU64(sfOwnerNode, *sharesPage);

                sleShares->at(sfFlags) = 0;
                sleShares->at(sfIssuer) = pseudoId;
                sleShares->at(sfOutstandingAmount) = 0;
                sleShares->at(sfSequence) = sequence;

                sleVault->at(sfAccount) = pseudoId;
                sleVault->at(sfFlags) = 0;
                sleVault->at(sfSequence) = sequence;
                sleVault->at(sfOwner) = a1.id();
                sleVault->at(sfAssetsTotal) = Number(0);
                sleVault->at(sfAssetsAvailable) = Number(0);
                sleVault->at(sfLossUnrealized) = Number(0);
                sleVault->at(sfShareMPTID) = sharesMptId;
                sleVault->at(sfWithdrawalPolicy) = kVaultStrategyFirstComeFirstServe;

                ac.view().insert(sleVault);
                ac.view().insert(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_SET, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED});

        doInvariantCheck(
            {
                "shares issuer and vault pseudo-account must be the same",
                "shares issuer pseudo-account must point back to the vault",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sequence = ac.view().seq();
                auto const vaultKeylet = keylet::vault(a1.id(), SeqProxy::rawSequence(sequence));
                auto const sleVault = std::make_shared<SLE>(vaultKeylet);
                auto const vaultPage = ac.view().dirInsert(
                    keylet::ownerDir(a1.id()), sleVault->key(), describeOwnerDir(a1.id()));
                sleVault->setFieldU64(sfOwnerNode, *vaultPage);

                auto const pseudoId = pseudoAccountAddress(ac.view(), vaultKeylet.key);
                // Create pseudo-account.
                auto const sleAccount = std::make_shared<SLE>(keylet::account(pseudoId));
                sleAccount->setAccountID(sfAccount, pseudoId);
                sleAccount->setFieldAmount(sfBalance, STAmount{});
                std::uint32_t const seqno =                             //
                    ac.view().rules().enabled(featureSingleAssetVault)  //
                    ? 0                                                 //
                    : sequence;
                sleAccount->setFieldU32(sfSequence, seqno);
                sleAccount->setFieldU32(
                    sfFlags, lsfDisableMaster | lsfDefaultRipple | lsfDepositAuth);
                // sleAccount->setFieldH256(sfVaultID, vaultKeylet.key);
                // Setting wrong vault key
                sleAccount->setFieldH256(sfVaultID, UInt256(42));
                ac.view().insert(sleAccount);

                auto const sharesMptId = makeMptID(sequence, pseudoId);
                auto const sharesKeylet = keylet::mptokenIssuance(sharesMptId);
                auto const sleShares = std::make_shared<SLE>(sharesKeylet);
                auto const sharesPage = ac.view().dirInsert(
                    keylet::ownerDir(pseudoId), sharesKeylet, describeOwnerDir(pseudoId));
                sleShares->setFieldU64(sfOwnerNode, *sharesPage);

                sleShares->at(sfFlags) = 0;
                sleShares->at(sfIssuer) = pseudoId;
                sleShares->at(sfOutstandingAmount) = 0;
                sleShares->at(sfSequence) = sequence;

                // sleVault->at(sfAccount) = pseudoId;
                // Setting wrong pseudo account ID
                sleVault->at(sfAccount) = a2.id();
                sleVault->at(sfFlags) = 0;
                sleVault->at(sfSequence) = sequence;
                sleVault->at(sfOwner) = a1.id();
                sleVault->at(sfAssetsTotal) = Number(0);
                sleVault->at(sfAssetsAvailable) = Number(0);
                sleVault->at(sfLossUnrealized) = Number(0);
                sleVault->at(sfShareMPTID) = sharesMptId;
                sleVault->at(sfWithdrawalPolicy) = kVaultStrategyFirstComeFirstServe;

                ac.view().insert(sleVault);
                ac.view().insert(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED});

        doInvariantCheck(
            {"shares issuer and vault pseudo-account must be the same", "shares issuer must exist"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sequence = ac.view().seq();
                auto const vaultKeylet = keylet::vault(a1.id(), SeqProxy::rawSequence(sequence));
                auto const sleVault = std::make_shared<SLE>(vaultKeylet);
                auto const vaultPage = ac.view().dirInsert(
                    keylet::ownerDir(a1.id()), sleVault->key(), describeOwnerDir(a1.id()));
                sleVault->setFieldU64(sfOwnerNode, *vaultPage);

                auto const sharesMptId = makeMptID(sequence, a2.id());
                auto const sharesKeylet = keylet::mptokenIssuance(sharesMptId);
                auto const sleShares = std::make_shared<SLE>(sharesKeylet);
                auto const sharesPage = ac.view().dirInsert(
                    keylet::ownerDir(a2.id()), sharesKeylet, describeOwnerDir(a2.id()));
                sleShares->setFieldU64(sfOwnerNode, *sharesPage);

                sleShares->at(sfFlags) = 0;
                // Setting wrong pseudo account ID
                sleShares->at(sfIssuer) = AccountID(42);
                sleShares->at(sfOutstandingAmount) = 0;
                sleShares->at(sfSequence) = sequence;

                sleVault->at(sfAccount) = a2.id();
                sleVault->at(sfFlags) = 0;
                sleVault->at(sfSequence) = sequence;
                sleVault->at(sfOwner) = a1.id();
                sleVault->at(sfAssetsTotal) = Number(0);
                sleVault->at(sfAssetsAvailable) = Number(0);
                sleVault->at(sfLossUnrealized) = Number(0);
                sleVault->at(sfShareMPTID) = sharesMptId;
                sleVault->at(sfWithdrawalPolicy) = kVaultStrategyFirstComeFirstServe;

                ac.view().insert(sleVault);
                ac.view().insert(sleShares);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED});

        testcase << "Vault deposit";
        doInvariantCheck(
            {"deposit must change vault balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [](Adjustments& sample) {
                                   sample.vaultAssets.reset();
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            {"deposit assets outstanding must not exceed assets maximum"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 200, [&](Adjustments& sample) {
                                   sample.assetsMaximum = 1;
                               }));
            },
            XRPAmount{},
            STTx{
                ttVAULT_DEPOSIT, [](STObject& tx) { tx.setFieldAmount(sfAmount, XRPAmount(200)); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // This really convoluted unit tests makes the zero balance on the
        // depositor, by sending them the same amount as the transaction fee.
        // The operation makes no sense, but the defensive check in
        // ValidVault::finalize is otherwise impossible to trigger.
        doInvariantCheck(
            {"deposit must increase vault balance", "deposit must change depositor balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));

                // Move 10 drops to A4 to enforce total XRP balance
                auto const sleA4 = ac.view().peek(keylet::account(a4.id()));
                if (!sleA4)
                    return false;
                (*sleA4)[sfBalance] = *(*sleA4)[sfBalance] + 10;
                ac.view().update(sleA4);

                return kAdjust(ac.view(), keylet, kArgs(a3.id(), -10, [&](Adjustments& sample) {
                                   sample.accountAssets->amount = -100;
                               }));
            },
            XRPAmount{100},
            STTx{
                ttVAULT_DEPOSIT,
                [&](STObject& tx) {
                    tx[sfFee] = XRPAmount(100);
                    tx[sfAccount] = a3.id();
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            {
                "deposit must increase vault balance",
                "deposit must decrease depositor balance",
                "deposit must change vault and depositor balance by equal amount",
                // FixedPrecision: only AssetsAvailable's delta is compared; the
                // stored AssetsTotal is a derived cache.
                "deposit and assets available must add up",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));

                // Move 10 drops from A2 to A3 to enforce total XRP balance
                auto const sleA3 = ac.view().peek(keylet::account(a3.id()));
                if (!sleA3)
                    return false;
                (*sleA3)[sfBalance] = *(*sleA3)[sfBalance] + 10;
                ac.view().update(sleA3);

                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [&](Adjustments& sample) {
                                   sample.vaultAssets = -20;
                                   sample.accountAssets->amount = 10;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject& tx) { tx[sfAmount] = XRPAmount(10); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"deposit must change depositor balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));

                // Move 10 drops from A3 to vault to enforce total XRP balance
                auto const sleA3 = ac.view().peek(keylet::account(a3.id()));
                if (!sleA3)
                    return false;
                (*sleA3)[sfBalance] = *(*sleA3)[sfBalance] - 10;
                ac.view().update(sleA3);

                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [&](Adjustments& sample) {
                                   sample.accountAssets->amount = 0;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject& tx) { tx[sfAmount] = XRPAmount(10); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"deposit must change depositor shares"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [&](Adjustments& sample) {
                                   sample.accountShares.reset();
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject& tx) { tx[sfAmount] = XRPAmount(10); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"deposit must change vault shares"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));

                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [](Adjustments& sample) {
                                   sample.sharesTotal = 0;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject& tx) { tx[sfAmount] = XRPAmount(10); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {
                "deposit must increase depositor shares",
                "deposit must change depositor and vault shares by equal amount",
                "deposit must not change vault balance by more than deposited "
                "amount",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [&](Adjustments& sample) {
                                   sample.accountShares->amount = -5;
                                   sample.sharesTotal = -10;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject& tx) { tx[sfAmount] = XRPAmount(5); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // AssetsTotal alone is wrong. FixedPrecision does not compare it per
        // transaction, so this exercises the Legacy/CashBasis path.
        doInvariantCheck(
            makeEnv(withoutFixedPrecision(all_)),
            {"deposit and assets outstanding must add up"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sleA3 = ac.view().peek(keylet::account(a3.id()));
                (*sleA3)[sfBalance] = *(*sleA3)[sfBalance] - 2000;
                ac.view().update(sleA3);

                if (!BEAST_EXPECT(cashBasisVaultKeylet))
                    return false;
                auto const keylet = *cashBasisVaultKeylet;
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [&](Adjustments& sample) {
                                   sample.assetsTotal = 11;
                               }));
            },
            XRPAmount{2000},
            STTx{
                ttVAULT_DEPOSIT,
                [&](STObject& tx) {
                    tx[sfAmount] = XRPAmount(10);
                    tx[sfDelegate] = a3.id();
                    tx[sfFee] = XRPAmount(2000);
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrpThenFix,
            TxAccount::A2);

        doInvariantCheck(
            // FixedPrecision does not compare AssetsTotal's delta.
            {
                "deposit and assets available must add up",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 10, [&](Adjustments& sample) {
                                   sample.assetsTotal = 7;
                                   sample.assetsAvailable = 7;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject& tx) { tx[sfAmount] = XRPAmount(10); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        testcase << "Vault withdrawal";
        doInvariantCheck(
            {"withdrawal must change vault balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [](Adjustments& sample) {
                                   sample.vaultAssets.reset();
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        // Almost identical to the really convoluted test for deposit, where the
        // depositor spends only the transaction fee. In case of withdrawal,
        // this test is almost the same as normal withdrawal where the
        // sfDestination would have been A4, but has been omitted.
        doInvariantCheck(
            {"withdrawal must change one destination balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));

                // Move 10 drops to A4 to enforce total XRP balance
                auto const sleA4 = ac.view().peek(keylet::account(a4.id()));
                if (!sleA4)
                    return false;
                (*sleA4)[sfBalance] = *(*sleA4)[sfBalance] + 10;
                ac.view().update(sleA4);

                return kAdjust(ac.view(), keylet, kArgs(a3.id(), -10, [&](Adjustments& sample) {
                                   sample.accountAssets->amount = -100;
                               }));
            },
            XRPAmount{100},
            STTx{
                ttVAULT_WITHDRAW,
                [&](STObject& tx) {
                    tx[sfFee] = XRPAmount(100);
                    tx[sfAccount] = a3.id();
                    // This commented out line causes the invariant violation.
                    // tx[sfDestination] = A4.id();
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp);

        doInvariantCheck(
            {
                "withdrawal must change vault and destination balance by equal amount",
                "withdrawal must decrease vault balance",
                "withdrawal must increase destination balance",
                // FixedPrecision does not compare AssetsTotal's delta.
                "withdrawal and assets available must add up",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));

                // Move 10 drops from A2 to A3 to enforce total XRP balance
                auto const sleA3 = ac.view().peek(keylet::account(a3.id()));
                if (!sleA3)
                    return false;
                (*sleA3)[sfBalance] = *(*sleA3)[sfBalance] + 10;
                ac.view().update(sleA3);

                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [&](Adjustments& sample) {
                                   sample.vaultAssets = 10;
                                   sample.accountAssets->amount = -20;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"withdrawal must change one destination balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                if (!kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [&](Adjustments& sample) {
                                 *sample.vaultAssets -= 5;
                             })))
                    return false;
                auto const sleA3 = ac.view().peek(keylet::account(a3.id()));
                if (!sleA3)
                    return false;
                (*sleA3)[sfBalance] = *(*sleA3)[sfBalance] + 5;
                ac.view().update(sleA3);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [&](STObject& tx) { tx.setAccountID(sfDestination, a3.id()); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"withdrawal must change depositor shares"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [&](Adjustments& sample) {
                                   sample.accountShares.reset();
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {"withdrawal must change vault shares"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [](Adjustments& sample) {
                                   sample.sharesTotal = 0;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            {
                "withdrawal must decrease depositor shares",
                "withdrawal must change depositor and vault shares by equal "
                "amount",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [&](Adjustments& sample) {
                                   sample.accountShares->amount = 5;
                                   sample.sharesTotal = 10;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        doInvariantCheck(
            // FixedPrecision does not compare AssetsTotal's delta.
            {
                "withdrawal and assets available must add up",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [&](Adjustments& sample) {
                                   sample.assetsTotal = -15;
                                   sample.assetsAvailable = -15;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrp,
            TxAccount::A2);

        // AssetsTotal alone is wrong. FixedPrecision does not compare it per
        // transaction, so this exercises the Legacy/CashBasis path.
        doInvariantCheck(
            makeEnv(withoutFixedPrecision(all_)),
            {"withdrawal and assets outstanding must add up"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sleA3 = ac.view().peek(keylet::account(a3.id()));
                (*sleA3)[sfBalance] = *(*sleA3)[sfBalance] - 2000;
                ac.view().update(sleA3);

                if (!BEAST_EXPECT(cashBasisVaultKeylet))
                    return false;
                auto const keylet = *cashBasisVaultKeylet;
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [&](Adjustments& sample) {
                                   sample.assetsTotal = -7;
                               }));
            },
            XRPAmount{2000},
            STTx{
                ttVAULT_WITHDRAW,
                [&](STObject& tx) {
                    tx[sfAmount] = XRPAmount(10);
                    tx[sfDelegate] = a3.id();
                    tx[sfFee] = XRPAmount(2000);
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseXrpThenFix,
            TxAccount::A2);

        auto const precloseMpt = [&](Account const& a1, Account const& a2, Env& env) -> bool {
            env.fund(XRP(1000), a3, a4);

            // Create MPT asset
            {
                json::Value jv;
                jv[sfAccount] = a3.human();
                jv[sfTransactionType] = jss::MPTokenIssuanceCreate;
                jv[sfFlags] = tfMPTCanTransfer;
                env(jv);
                env.close();
            }

            auto const mptID = makeMptID(env.seq(a3) - 1, a3);
            Asset const asset = MPTIssue(mptID);
            // Authorize A1 A2 A4
            {
                json::Value jv;
                jv[sfAccount] = a1.human();
                jv[sfTransactionType] = jss::MPTokenAuthorize;
                jv[sfMPTokenIssuanceID] = to_string(mptID);
                env(jv);
                jv[sfAccount] = a2.human();
                env(jv);
                jv[sfAccount] = a4.human();
                env(jv);

                env.close();
            }
            // Send tokens to A1 A2 A4
            {
                env(pay(a3, a1, asset(1000)));
                env(pay(a3, a2, asset(1000)));
                env(pay(a3, a4, asset(1000)));
                env.close();
            }

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = a1, .asset = asset});
            env(tx);
            env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = asset(10)}));
            env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = asset(10)}));
            env(vault.deposit({.depositor = a4, .id = keylet.key, .amount = asset(10)}));
            return true;
        };

        doInvariantCheck(
            {
                "withdrawal must decrease depositor shares",
                "withdrawal must change depositor and vault shares by equal "
                "amount",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [&](Adjustments& sample) {
                                   sample.accountShares->amount = 5;
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [&](STObject& tx) { tx[sfAccount] = a3.id(); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseMpt,
            TxAccount::A2);

        // fixLendingProtocolV1_2 dust exit: a holder may burn its whole share balance with no
        // change to the vault only when that balance is worth less than one unit. A2's 10 shares of
        // 30 are worth 10 units, so the burn must still fail.
        testcase << "Vault dust exit";
        doInvariantCheck(
            {"withdrawal must change vault balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [](Adjustments& sample) {
                                   sample.assetsTotal.reset();
                                   sample.assetsAvailable.reset();
                                   sample.vaultAssets.reset();
                                   sample.accountAssets.reset();
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseMpt,
            TxAccount::A2);

        doInvariantCheck(
            {"clawback must change vault balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -10, [](Adjustments& sample) {
                                   sample.assetsTotal.reset();
                                   sample.assetsAvailable.reset();
                                   sample.vaultAssets.reset();
                                   sample.accountAssets.reset();
                               }));
            },
            XRPAmount{},
            STTx{
                ttVAULT_CLAWBACK,
                [&](STObject& tx) {
                    tx[sfAccount] = a3.id();
                    tx[sfHolder] = Account{"A2"}.id();
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseMpt);

        testcase << "Vault clawback";
        doInvariantCheck(
            {"clawback must change vault balance"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), -1, [&](Adjustments& sample) {
                                   sample.vaultAssets.reset();
                               }));
            },
            XRPAmount{},
            STTx{ttVAULT_CLAWBACK, [&](STObject& tx) { tx[sfAccount] = a3.id(); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseMpt);

        // Not the same as below check: attempt to clawback XRP
        doInvariantCheck(
            {"clawback may only be performed by the asset issuer"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet = keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq()));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {}));
            },
            XRPAmount{},
            STTx{ttVAULT_CLAWBACK, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseXrp);

        // Not the same as above check: attempt to clawback MPT by bad account
        doInvariantCheck(
            {"clawback may only be performed by the asset issuer"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a2.id(), 0, [&](Adjustments& sample) {}));
            },
            XRPAmount{},
            STTx{ttVAULT_CLAWBACK, [&](STObject& tx) { tx[sfAccount] = a4.id(); }},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseMpt);

        doInvariantCheck(
            {
                "clawback must decrease vault balance",
                "clawback must decrease holder shares",
                "clawback must change vault shares",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a4.id(), 10, [&](Adjustments& sample) {
                                   sample.sharesTotal = 0;
                               }));
            },
            XRPAmount{},
            STTx{
                ttVAULT_CLAWBACK,
                [&](STObject& tx) {
                    tx[sfAccount] = a3.id();
                    tx[sfHolder] = a4.id();
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseMpt);

        doInvariantCheck(
            {"clawback must change holder shares"},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a4.id(), -10, [&](Adjustments& sample) {
                                   sample.accountShares.reset();
                               }));
            },
            XRPAmount{},
            STTx{
                ttVAULT_CLAWBACK,
                [&](STObject& tx) {
                    tx[sfAccount] = a3.id();
                    tx[sfHolder] = a4.id();
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseMpt);

        doInvariantCheck(
            {
                "clawback must change holder and vault shares by equal amount",
                // FixedPrecision does not compare AssetsTotal's delta.
                "clawback and assets available must add up",
            },
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const keylet =
                    keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq() - 2));
                return kAdjust(ac.view(), keylet, kArgs(a4.id(), -10, [&](Adjustments& sample) {
                                   sample.accountShares->amount = -8;
                                   sample.assetsTotal = -7;
                                   sample.assetsAvailable = -7;
                               }));
            },
            XRPAmount{},
            STTx{
                ttVAULT_CLAWBACK,
                [&](STObject& tx) {
                    tx[sfAccount] = a3.id();
                    tx[sfHolder] = a4.id();
                }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseMpt);

        // ─────────────────────────────────────────────────────────────
        // Closed-ended vault invariants added in ValidVault::finalize (create must supply both
        // dates and satisfy the redemption-buffer gap), deposit only in Subscription / NoPhase,
        // withdraw not in Investment, loan origination only in Investment.

        using D = NetClock::duration;
        using Tp = NetClock::time_point;

        auto const closedEnded = std::to_underlying(VaultKind::ClosedEnded);

        // Vault keylet captured by precloseClosedEnded so precheck does not have to rederive it
        // from ac.view().seq(), which depends on how many env.close() calls preclose issued.
        Keylet closedEndedKeylet = keylet::amendments();

        // Preclose that creates a closed-ended vault (in Subscription), optionally seeds it with
        // three deposits (so a1/a2/a3 hold a share MPToken that kAdjust can then adjust), and
        // optionally advances parent close time past SubscriptionDate. A negative @p advanceBySub
        // leaves the vault in Subscription.
        auto const precloseClosedEnded = [&](std::int32_t advanceBySub, bool doDeposit) {
            return [&, advanceBySub, doDeposit](
                       Account const& a1, Account const& a2, Env& env) -> bool {
                env.fund(XRP(1000), a3, a4);
                auto const sub = env.now().time_since_epoch().count() + 60;
                auto const red = sub + kMinInvestmentPeriod + 1'000'000;
                Vault const vault{env};
                auto [tx, keylet] = vault.create({
                    .owner = a1,
                    .asset = xrpIssue(),
                    .vaultKind = closedEnded,
                    .subscriptionDate = sub,
                    .redemptionDate = red,
                });
                env(tx);
                closedEndedKeylet = keylet;
                if (doDeposit)
                {
                    env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = XRP(10)}));
                    env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = XRP(10)}));
                    env(vault.deposit({.depositor = a3, .id = keylet.key, .amount = XRP(10)}));
                }
                if (advanceBySub >= 0)
                    env.close(Tp{D{sub + advanceBySub}});
                return true;
            };
        };

        // Manually insert a bare closed-ended vault (+ pseudo-account + share MPTokenIssuance)
        // directly into the view, bypassing the transactor path. Used to synthesize ttVAULT_CREATE
        // states no legitimate transactor would produce.
        auto const insertBareClosedEndedVault =
            [closedEnded](
                ApplyContext& ac,
                Account const& owner,
                std::optional<std::uint32_t> subscriptionDate,
                std::optional<std::uint32_t> redemptionDate) -> bool {
            auto const sequence = ac.view().seq();
            auto const vaultKeylet = keylet::vault(owner.id(), SeqProxy::rawSequence(sequence));
            auto const sleVault = std::make_shared<SLE>(vaultKeylet);
            auto const vaultPage = ac.view().dirInsert(
                keylet::ownerDir(owner.id()), sleVault->key(), describeOwnerDir(owner.id()));
            if (!vaultPage)
                return false;
            sleVault->setFieldU64(sfOwnerNode, *vaultPage);

            auto const pseudoId = pseudoAccountAddress(ac.view(), vaultKeylet.key);
            auto const sleAccount = std::make_shared<SLE>(keylet::account(pseudoId));
            sleAccount->setAccountID(sfAccount, pseudoId);
            sleAccount->setFieldAmount(sfBalance, STAmount{});
            sleAccount->setFieldU32(sfSequence, 0);
            sleAccount->setFieldU32(sfFlags, lsfDisableMaster | lsfDefaultRipple | lsfDepositAuth);
            sleAccount->setFieldH256(sfVaultID, vaultKeylet.key);
            ac.view().insert(sleAccount);

            auto const sharesMptId = makeMptID(sequence, pseudoId);
            auto const sharesKeylet = keylet::mptokenIssuance(sharesMptId);
            auto const sleShares = std::make_shared<SLE>(sharesKeylet);
            auto const sharesPage = ac.view().dirInsert(
                keylet::ownerDir(pseudoId), sharesKeylet, describeOwnerDir(pseudoId));
            if (!sharesPage)
                return false;
            sleShares->setFieldU64(sfOwnerNode, *sharesPage);
            sleShares->at(sfFlags) = 0;
            sleShares->at(sfIssuer) = pseudoId;
            sleShares->at(sfOutstandingAmount) = 0;
            sleShares->at(sfSequence) = sequence;

            sleVault->at(sfAccount) = pseudoId;
            sleVault->at(sfFlags) = 0;
            sleVault->at(sfSequence) = sequence;
            sleVault->at(sfOwner) = owner.id();
            sleVault->setFieldIssue(sfAsset, STIssue{sfAsset, Asset{xrpIssue()}});
            sleVault->at(sfAssetsTotal) = Number(0);
            sleVault->at(sfAssetsAvailable) = Number(0);
            sleVault->at(sfLossUnrealized) = Number(0);
            sleVault->at(sfShareMPTID) = sharesMptId;
            sleVault->at(sfWithdrawalPolicy) = kVaultStrategyFirstComeFirstServe;
            sleVault->at(sfVaultKind) = closedEnded;
            if (subscriptionDate)
                sleVault->at(sfSubscriptionDate) = *subscriptionDate;
            if (redemptionDate)
                sleVault->at(sfRedemptionDate) = *redemptionDate;

            ac.view().insert(sleVault);
            ac.view().insert(sleShares);
            return true;
        };

        testcase << "Vault create closed-ended";

        // A fresh closed-ended vault must carry both SubscriptionDate and RedemptionDate.
        doInvariantCheck(
            {"closed-ended vault must have SubscriptionDate and RedemptionDate"},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                return insertBareClosedEndedVault(ac, a1, std::nullopt, std::nullopt);
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED});

        // Gap smaller than MIN_INVESTMENT_PERIOD but with RedemptionDate > SubscriptionDate;
        // exercises the sub-minimum branch of the gap check.
        doInvariantCheck(
            {
                "closed-ended vault RedemptionDate - SubscriptionDate must be "
                "within [MIN_INVESTMENT_PERIOD, MAX_INVESTMENT_PERIOD)",
            },
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                std::uint32_t const sub = 1'000'000'000;
                std::uint32_t const red = sub + kMinInvestmentPeriod - 1;
                return insertBareClosedEndedVault(ac, a1, sub, red);
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED});

        // RedemptionDate strictly before SubscriptionDate; the signed int64 gap is negative and
        // is caught by the sub-minimum branch of the gap check.
        doInvariantCheck(
            {
                "closed-ended vault RedemptionDate - SubscriptionDate must be "
                "within [MIN_INVESTMENT_PERIOD, MAX_INVESTMENT_PERIOD)",
            },
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                std::uint32_t const sub = 1'000'000'000;
                std::uint32_t const red = sub - 1;
                return insertBareClosedEndedVault(ac, a1, sub, red);
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED});

        // Gap exactly MAX_INVESTMENT_PERIOD is out of range (bound is half-open on the right).
        doInvariantCheck(
            {
                "closed-ended vault RedemptionDate - SubscriptionDate must be "
                "within [MIN_INVESTMENT_PERIOD, MAX_INVESTMENT_PERIOD)",
            },
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                std::uint32_t const sub = 1'000'000'000;
                std::uint32_t const red = sub + kMaxInvestmentPeriod;
                return insertBareClosedEndedVault(ac, a1, sub, red);
            },
            XRPAmount{},
            STTx{ttVAULT_CREATE, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED});

        testcase << "Vault deposit closed-ended";

        // A deposit into a closed-ended vault that has advanced past SubscriptionDate. kArgs
        // simulates an otherwise valid deposit shape so only the phase invariant fires.
        doInvariantCheck(
            {"deposit only allowed in Subscription or NoPhase"},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                return kAdjust(
                    ac.view(), closedEndedKeylet, kArgs(a2.id(), 10, [](Adjustments&) {}));
            },
            XRPAmount{},
            STTx{ttVAULT_DEPOSIT, [](STObject& tx) { tx[sfAmount] = XRPAmount(10); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseClosedEnded(/*advanceBySub=*/1, /*doDeposit=*/true),
            TxAccount::A2);

        testcase << "Vault withdrawal closed-ended";

        // A withdrawal from a closed-ended vault in the Investment phase.
        doInvariantCheck(
            {"withdrawal not allowed during Investment phase"},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                return kAdjust(
                    ac.view(), closedEndedKeylet, kArgs(a2.id(), -10, [](Adjustments&) {}));
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            precloseClosedEnded(/*advanceBySub=*/1, /*doDeposit=*/true),
            TxAccount::A2);

        testcase << "Vault loan set";

        // ttLOAN_SET against a closed-ended vault that is not in Investment. finalizeLoanSet fires
        // on any vault mutation; touching the vault SLE with no field change is sufficient.
        doInvariantCheck(
            {"loan origination only allowed in Investment phase"},
            [&](Account const&, Account const&, ApplyContext& ac) {
                auto const sleVault = ac.view().peek(closedEndedKeylet);
                if (!sleVault)
                    return false;
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttLOAN_SET, [](STObject&) {}},
            {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
            precloseClosedEnded(/*advanceBySub=*/-1, /*doDeposit=*/false));

        testcase << "Vault loan set - closed-ended schedule bound with and without "
                    "fixLendingProtocolV1_2";

        // Each case puts a new loan one second inside the bound that applies to it, or exactly
        // on it. The grace period is longer than both buffers, and the loan has several payments
        // and an interval that differs from the grace period, so a check that drops or mixes up
        // a term flips at least one case. The last case sets every schedule field to its
        // maximum, where a check that sums the terms wraps past 64 bits.
        {
            constexpr std::uint32_t kInterval = 60;
            constexpr std::uint32_t kPayments = 3;
            constexpr std::uint32_t kGrace = 600;
            constexpr std::uint32_t kMaxField = std::numeric_limits<std::uint32_t>::max();
            std::string const scheduleLog =
                "closed-ended loan schedule ends too close to RedemptionDate";

            struct Schedule
            {
                std::uint32_t startDate;
                std::uint32_t interval;
                std::uint32_t payments;
                std::uint32_t grace;
            };
            // Builds a schedule whose final due date is dueToRedemption seconds before the
            // vault's RedemptionDate.
            auto const makeScheduleDueBefore = [](std::uint32_t dueToRedemption) {
                return [dueToRedemption](std::uint32_t redemptionDate) {
                    return Schedule{
                        .startDate = redemptionDate - dueToRedemption - (kInterval * kPayments),
                        .interval = kInterval,
                        .payments = kPayments,
                        .grace = kGrace,
                    };
                };
            };

            struct Case
            {
                std::string name;
                FeatureBitset features;
                // Builds the loan's schedule from the vault's RedemptionDate.
                std::function<Schedule(std::uint32_t)> makeSchedule;
                bool expectFailure;
            };
            auto const cases = std::to_array<Case>({
                {
                    .name = "grace period ends inside the buffer",
                    .features = all_,
                    .makeSchedule = makeScheduleDueBefore(kGrace + kLoanRedemptionBuffer - 1),
                    .expectFailure = true,
                },
                {
                    .name = "grace period ends exactly at the buffer",
                    .features = all_,
                    .makeSchedule = makeScheduleDueBefore(kGrace + kLoanRedemptionBuffer),
                    .expectFailure = false,
                },
                {
                    .name = "legacy: final due date inside the buffer",
                    .features = all_ - fixLendingProtocolV1_2,
                    .makeSchedule = makeScheduleDueBefore(kLegacyLoanRedemptionBuffer - 1),
                    .expectFailure = true,
                },
                {
                    .name = "legacy: grace period is ignored",
                    .features = all_ - fixLendingProtocolV1_2,
                    .makeSchedule = makeScheduleDueBefore(kLegacyLoanRedemptionBuffer),
                    .expectFailure = false,
                },
                {
                    .name = "schedule too long for 64 bits",
                    .features = all_,
                    .makeSchedule =
                        [](std::uint32_t) {
                            return Schedule{
                                .startDate = kMaxField,
                                .interval = kMaxField,
                                .payments = kMaxField,
                                .grace = kMaxField,
                            };
                        },
                    .expectFailure = true,
                },
            });

            for (auto const& c : cases)
            {
                Env env{*this, c.features};
                Account const a1{"A1"};
                env.fund(XRP(1000), a1);
                auto const keys = createClosedXrpBroker(a1, env);
                if (!BEAST_EXPECT(keys))
                    continue;
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                auto const& [vaultKeylet, brokerKeylet] = *keys;

                OpenView ov{*env.current()};
                STTx const tx{ttLOAN_SET, [](STObject&) {}};
                test::StreamSink sink{beast::Severity::Warning};
                beast::Journal const jlog{sink};
                ApplyContext ac{
                    env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
                CurrentTransactionRulesGuard const rulesGuard(ov.rules());

                // ValidVault::finalizeLoanSet needs the vault among the modified entries. The
                // loan's interest of 100 is booked in YieldUnrealized.
                auto const sleVault = ac.view().peek(vaultKeylet);
                if (!BEAST_EXPECT(sleVault))
                    continue;
                sleVault->at(sfYieldUnrealized) += Number(100);
                ac.view().update(sleVault);
                auto const schedule = c.makeSchedule(sleVault->at(sfRedemptionDate));

                auto const sleLoan = makeLoanSle(brokerKeylet.key, 1, a1.id());
                sleLoan->at(sfStartDate) = schedule.startDate;
                sleLoan->at(sfPaymentInterval) = schedule.interval;
                sleLoan->at(sfPaymentRemaining) = schedule.payments;
                sleLoan->at(sfGracePeriod) = schedule.grace;
                sleLoan->at(sfTotalValueOutstanding) = Number(100);
                ac.view().insert(sleLoan);
                // The broker counts the loan.
                auto const sleBroker = ac.view().peek(brokerKeylet);
                if (!BEAST_EXPECT(sleBroker))
                    continue;
                sleBroker->at(sfOwnerCount) += 1;
                ac.view().update(sleBroker);

                auto transactor = makeTransactor(ac);
                if (!BEAST_EXPECT(transactor))
                    continue;

                TER const result = transactor->checkInvariants(
                    tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);

                TER const expected = c.expectFailure ? TER{tecINVARIANT_FAILED} : TER{tesSUCCESS};
                BEAST_EXPECTS(result == expected, c.name);
                BEAST_EXPECTS(
                    sink.messages().str().contains(scheduleLog) == c.expectFailure, c.name);
            }
        }
    }

    // Minimal impaired-loan setup for testVaultLossExceedsGap.  Kept
    // inline here so this file has no dependency on LoanTestBase.
    Keylet
    makeImpairedVault(
        test::jtx::Account const& owner,
        test::jtx::Account const& borrower,
        test::jtx::Account const& issuer,
        test::jtx::Env& env)
    {
        using namespace test::jtx;

        env.fund(XRP(1'000'000), issuer, borrower);
        env.close();

        PrettyAsset const usd = issuer["USD"];
        STAmount const trustLimit{usd.raw(), Number{9'999'999'999'999'999LL}};
        env(trust(owner, trustLimit));
        env(trust(borrower, trustLimit));
        env.close();

        env(pay(issuer, owner, usd(100'000)));
        env(pay(issuer, borrower, usd(1'000)));
        env.close();

        // Under featureLendingProtocolV1_1 LoanBrokerSet::preclaim only
        // accepts closed-ended vaults. The 10-year investment window
        // covers this helper's 120 monthly payments so LoanSet's
        // RedemptionDate bound is satisfied.
        Vault const vault{env};
        auto [vaultTx, vaultKeylet, subscriptionDate] = vault.createClosedEnded({
            .owner = owner,
            .asset = usd,
            .subscriptionOffset = std::chrono::seconds{60},
            .investmentWindow = std::chrono::seconds{10ull * 365ull * 24ull * 60ull * 60ull},
        });
        env(vaultTx);
        env.close();

        env(vault.deposit(
            {.depositor = owner, .id = vaultKeylet.key, .amount = usd(1'000).value()}));
        env.close();

        auto const brokerKeylet =
            keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));

        {
            using namespace loan_broker;
            env(set(owner, vaultKeylet.key),
                kCoverRateMinimum(percentageToTenthBips(1)),
                kCoverRateLiquidation(xrpl::lending::kMaxCoverRate),
                Fee(env.current()->fees().base * 2));
            env.close();

            env(coverDeposit(owner, brokerKeylet.key, usd(10'000).value()),
                Fee(env.current()->fees().base * 2));
            env.close();
        }

        // LoanSet is gated on Investment; advance out of Subscription.
        vault.closePastSubscription(subscriptionDate);

        auto const brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return vaultKeylet;

        auto const loanKeylet =
            keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        {
            using namespace loan;
            env(set(borrower, brokerKeylet.key, usd(100).value()),
                kCounterparty(owner),
                kInterestRate(TenthBips32{1000}),
                kPaymentTotal(120),
                kPaymentInterval(86400u * 30u),
                kGracePeriod(86400u * 30u),
                Sig(sfCounterpartySignature, owner),
                Fee(env.current()->fees().base * 200));
            env.close();

            // Under fixCleanup3_4_0 impair requires the payment to already
            // be late, so advance past the loan's due date first.
            if (env.current()->rules().enabled(fixCleanup3_4_0))
            {
                auto const loanSle = env.le(loanKeylet);
                if (!BEAST_EXPECT(loanSle))
                    return vaultKeylet;
                std::uint32_t const dueDate = loanSle->at(sfNextPaymentDueDate);
                env.close(
                    NetClock::time_point{NetClock::duration{dueDate}} + std::chrono::seconds{1});
            }

            env(manage(owner, loanKeylet.key, tfLoanImpair));
            env.close();
        }

        return vaultKeylet;
    }

    // Regression test for the loss-vs-gap invariant relaxation introduced
    // by fixCleanup3_4_0.  Even with the one-unit tolerance, a loss value
    // exceeding (T - A) by more than one ULP must still fire.  Two
    // mutations exercise this:
    //   1. L = (T - A) * 2  — fires under both amendment settings.
    //   2. L = (T - A) + 2 * oneUnit  — fires post-amendment, catching
    //      any accidental widening of the tolerance beyond one unit.
    void
    testVaultLossExceedsGap()
    {
        testcase("vault loss exceeds gap (fixCleanup3_4_0 tolerance)");
        using namespace test::jtx;

        auto const kExpectedLog = std::vector<std::string>{
            "loss unrealized must not exceed the difference between assets "
            "outstanding and available",
        };

        for (auto const withFix : {false, true})
        {
            FeatureBitset amendments = all_;
            if (!withFix)
                amendments = amendments - fixCleanup3_4_0;

            // Variant 1: L = (T - A) * 2. Fires under both settings.
            {
                Keylet vaultKeylet = keylet::vault(UInt256{});
                Account const issuer{"issuer_loss_gap"};
                Account const borrower{"borrower_loss_gap"};

                auto const preclose = [&, this](
                                          Account const& owner, Account const&, Env& env) -> bool {
                    vaultKeylet = this->makeImpairedVault(owner, borrower, issuer, env);
                    return BEAST_EXPECT(env.le(vaultKeylet));
                };

                doInvariantCheck(
                    makeEnv(amendments),
                    kExpectedLog,
                    [&vaultKeylet](Account const&, Account const&, ApplyContext& ac) -> bool {
                        auto const sle = ac.view().peek(vaultKeylet);
                        if (!sle)
                            return false;
                        Number const total = sle->at(sfAssetsTotal);
                        Number const available = sle->at(sfAssetsAvailable);
                        (*sle)[sfLossUnrealized] = (total - available) * 2;
                        ac.view().update(sle);
                        return true;
                    },
                    XRPAmount{},
                    STTx{
                        ttVAULT_DEPOSIT,
                        [&vaultKeylet](STObject& tx) {
                            tx.setFieldH256(sfVaultID, vaultKeylet.key);
                        }},
                    {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                    preclose,
                    TxAccount::A1);
            }

            // Variant 2: L = (T - A) + 2 * oneUnit at scale(T).  Must fire
            // post-fix because the tolerance is exactly one unit.  A
            // regression that widened it to two units would silently accept
            // this state.
            {
                Keylet vaultKeylet = keylet::vault(UInt256{});
                Account const issuer{"issuer_loss_gap2"};
                Account const borrower{"borrower_loss_gap2"};

                auto const preclose = [&, this](
                                          Account const& owner, Account const&, Env& env) -> bool {
                    vaultKeylet = this->makeImpairedVault(owner, borrower, issuer, env);
                    return BEAST_EXPECT(env.le(vaultKeylet));
                };

                doInvariantCheck(
                    makeEnv(amendments),
                    kExpectedLog,
                    [&vaultKeylet](Account const&, Account const&, ApplyContext& ac) -> bool {
                        auto const sle = ac.view().peek(vaultKeylet);
                        if (!sle)
                            return false;
                        Number const total = sle->at(sfAssetsTotal);
                        Number const available = sle->at(sfAssetsAvailable);
                        Asset const asset = sle->at(sfAsset);
                        Number const oneUnit{1, scale(total, asset)};
                        (*sle)[sfLossUnrealized] = (total - available) + oneUnit * 2;
                        ac.view().update(sle);
                        return true;
                    },
                    XRPAmount{},
                    STTx{
                        ttVAULT_DEPOSIT,
                        [&vaultKeylet](STObject& tx) {
                            tx.setFieldH256(sfVaultID, vaultKeylet.key);
                        }},
                    {tecINVARIANT_FAILED, tecINVARIANT_FAILED},
                    preclose,
                    TxAccount::A1);
            }
        }
    }

    // A withdrawal that burns shares without moving assets, from a fully impaired vault
    // (AssetsTotal == LossUnrealized). fixCleanup3_4_0 accepts it, as nothing is left to back the
    // shares. Under fixLendingProtocolV1_2 only an empty vault (AssetsTotal zero) qualifies: the
    // impaired loan still backs the shares.
    void
    testVaultFullyImpairedZeroDeltaWithdrawal()
    {
        using namespace test::jtx;

        // LendingProtocolV1_1 allows a broker only on a closed-ended vault, which refuses a
        // withdrawal during the Investment phase. Leave it off to use an open-ended vault.
        FeatureBitset const features = testableAmendments() - featureLendingProtocolV1_1;
        for (bool const withFix : {false, true})
        {
            testcase << "Vault fully impaired zero-delta withdrawal"
                     << (withFix ? ", with" : ", without") << " fixLendingProtocolV1_2";

            Keylet vaultKeylet = keylet::vault(UInt256{});
            Account const borrower{"borrower"};

            // A2 deposits 100 XRP, all of it lent to the borrower in one zero-interest loan,
            // which is then impaired.
            auto const preclose = [&](Account const& a1, Account const& a2, Env& env) -> bool {
                env.fund(XRP(1'000), borrower);
                env.close();

                Vault const vault{env};
                auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
                env(tx);
                vaultKeylet = keylet;
                env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = XRP(100)}));
                env.close();

                auto const brokerKeylet =
                    keylet::loanBroker(a1.id(), SeqProxy::rawSequence(env.seq(a1)));
                env(loan_broker::set(a1, keylet.key));
                env.close();
                auto const brokerSle = env.le(brokerKeylet);
                if (!BEAST_EXPECT(brokerSle))
                    return false;
                auto const loanKeylet = keylet::loan(
                    brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
                env(loan::set(borrower, brokerKeylet.key, XRP(100).value()),
                    loan::kInterestRate(TenthBips32{0}),
                    loan::kGracePeriod(60),
                    loan::kPaymentInterval(120),
                    loan::kPaymentTotal(1),
                    Sig(sfCounterpartySignature, a1),
                    Fee(env.current()->fees().base * 2));
                env.close();

                // Impair requires the payment to be late.
                auto const loanSle = env.le(loanKeylet);
                if (!BEAST_EXPECT(loanSle))
                    return false;
                std::uint32_t const dueDate = loanSle->at(sfNextPaymentDueDate);
                env.close(
                    NetClock::time_point{NetClock::duration{dueDate}} + std::chrono::seconds{1});
                env(loan::manage(a1, loanKeylet.key, tfLoanImpair));

                if (withFix)
                    env.enableFeature(fixLendingProtocolV1_2);

                auto const sleVault = env.le(vaultKeylet);
                if (!BEAST_EXPECT(sleVault))
                    return false;
                Number const assetsTotal = sleVault->at(sfAssetsTotal);
                return BEAST_EXPECT(assetsTotal != beast::kZero) &&
                    BEAST_EXPECT(assetsTotal == Number(sleVault->at(sfLossUnrealized)));
            };

            // Burn 100 of A2's shares and move no assets. The vault is touched, unchanged, as
            // VaultWithdraw does.
            auto const burnShares = [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const sleVault = ac.view().peek(vaultKeylet);
                if (!sleVault)
                    return false;
                ac.view().update(sleVault);
                auto const shareID = sleVault->at(sfShareMPTID);
                auto const sleIssuance = ac.view().peek(keylet::mptokenIssuance(shareID));
                auto const sleShares = ac.view().peek(keylet::mptoken(shareID, a2.id()));
                if (!sleIssuance || !sleShares)
                    return false;
                (*sleIssuance)[sfOutstandingAmount] = (*sleIssuance)[sfOutstandingAmount] - 100;
                (*sleShares)[sfMPTAmount] = (*sleShares)[sfMPTAmount] - 100;
                ac.view().update(sleIssuance);
                ac.view().update(sleShares);
                return true;
            };

            STTx const tx{ttVAULT_WITHDRAW, [](STObject&) {}};
            if (withFix)
            {
                doInvariantCheck(
                    makeEnv(features - fixLendingProtocolV1_2),
                    {"withdrawal must change vault balance"},
                    burnShares,
                    XRPAmount{},
                    tx,
                    {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                    preclose,
                    TxAccount::A2);
            }
            else
            {
                doInvariantCheck(
                    makeEnv(features - fixLendingProtocolV1_2),
                    {},
                    burnShares,
                    XRPAmount{},
                    tx,
                    {tesSUCCESS, tesSUCCESS},
                    preclose,
                    TxAccount::A2);
            }
        }
    }

    void
    testVaultComputeCoarsestScale()
    {
        using namespace jtx;

        Account const issuer{"issuer"};
        PrettyAsset const vaultAsset = issuer["IOU"];

        struct TestCase
        {
            std::string name;
            std::int32_t expectedMinScale;
            std::vector<ValidVault::DeltaInfo> values;
        };

        for (auto const mantissaScale : MantissaRange::getAllScales())
        {
            if (mantissaScale == MantissaRange::MantissaScale::Small)
                continue;
            NumberMantissaScaleGuard const g{mantissaScale};

            auto const makeDelta = [&vaultAsset](Number const& n) -> ValidVault::DeltaInfo {
                return {.delta = n, .scale = scale(n, vaultAsset.raw())};
            };

            auto const testCases = std::vector<TestCase>{
                {
                    .name = "No values",
                    .expectedMinScale = 0,
                    .values = {},
                },
                {
                    .name = "Mixed integer and Number values",
                    .expectedMinScale = -15,
                    .values = {makeDelta(1), makeDelta(-1), makeDelta(Number{10, -1})},
                },
                {
                    .name = "Mixed scales",
                    .expectedMinScale = -17,
                    .values =
                        {
                            makeDelta(Number{1, -2}),
                            makeDelta(Number{5, -3}),
                            makeDelta(Number{3, -2}),
                        },
                },
                {
                    .name = "Equal scales",
                    .expectedMinScale = -16,
                    .values =
                        {
                            makeDelta(Number{1, -1}),
                            makeDelta(Number{5, -1}),
                            makeDelta(Number{1, -1}),
                        },
                },
                {
                    .name = "Mixed mantissa sizes",
                    .expectedMinScale = -12,
                    .values =
                        {
                            makeDelta(Number{1}),
                            makeDelta(Number{1234, -3}),
                            makeDelta(Number{12345, -6}),
                            makeDelta(Number{123, 1}),
                        },
                },
            };

            for (auto const& tc : testCases)
            {
                testcase("vault computeCoarsestScale: " + tc.name);

                auto const actualScale = ValidVault::computeCoarsestScale(tc.values);

                BEAST_EXPECTS(
                    actualScale == tc.expectedMinScale,
                    "expected: " + std::to_string(tc.expectedMinScale) +
                        ", actual: " + std::to_string(actualScale));
                for (auto const& num : tc.values)
                {
                    // None of these scales are far enough apart that rounding the
                    // values would lose information, so check that the rounded
                    // value matches the original.
                    auto const actualRounded = roundToAsset(vaultAsset, num.delta, actualScale);
                    BEAST_EXPECTS(
                        actualRounded == num.delta,
                        "number " + to_string(num.delta) + " rounded to scale " +
                            std::to_string(actualScale) + " is " + to_string(actualRounded));
                }
            }

            auto const testCases2 = std::vector<TestCase>{
                {
                    .name = "False equivalence",
                    .expectedMinScale = -15,
                    .values =
                        {
                            makeDelta(Number{1234567890123456789, -18}),
                            makeDelta(Number{12345, -4}),
                            makeDelta(Number{1}),
                        },
                },
            };

            // Unlike the first set of test cases, the values in these test could
            // look equivalent if using the wrong scale.
            for (auto const& tc : testCases2)
            {
                testcase("vault computeCoarsestScale: " + tc.name);

                auto const actualScale = ValidVault::computeCoarsestScale(tc.values);

                BEAST_EXPECTS(
                    actualScale == tc.expectedMinScale,
                    "expected: " + std::to_string(tc.expectedMinScale) +
                        ", actual: " + std::to_string(actualScale));
                std::optional<Number> first;
                Number firstRounded;
                for (auto const& num : tc.values)
                {
                    if (!first)
                    {
                        first = num.delta;
                        firstRounded = roundToAsset(vaultAsset, num.delta, actualScale);
                        continue;
                    }
                    auto const numRounded = roundToAsset(vaultAsset, num.delta, actualScale);
                    BEAST_EXPECTS(
                        numRounded != firstRounded,
                        "at a scale of " + std::to_string(actualScale) + " " +
                            to_string(num.delta) + " == " + to_string(*first));
                }
            }
        }
    }

    // Closed-ended FixedPrecision vault with one open loan. Closed-ended
    // because LoanBrokerSet::preclaim only accepts those under
    // featureLendingProtocolV1_1.
    static Keylet
    makeFixedPrecisionVaultWithLoan(
        test::jtx::Account const& owner,
        test::jtx::Account const& borrower,
        test::jtx::Account const& issuer,
        test::jtx::Env& env)
    {
        using namespace test::jtx;

        env.fund(XRP(1'000'000), issuer, borrower);
        env.close();

        PrettyAsset const usd = issuer["USD"];
        env(trust(owner, usd(1'000'000)));
        env(trust(borrower, usd(1'000'000)));
        env.close();

        env(pay(issuer, owner, usd(100'000)));
        env(pay(issuer, borrower, usd(1'000)));
        env.close();

        Vault const vault{env};
        auto [vaultTx, vaultKeylet, subscriptionDate] = vault.createClosedEnded({
            .owner = owner,
            .asset = usd,
            .subscriptionOffset = std::chrono::seconds{60},
            .investmentWindow = std::chrono::seconds{10ull * 365ull * 24ull * 60ull * 60ull},
        });
        env(vaultTx);
        env.close();

        env(vault.deposit(
            {.depositor = owner, .id = vaultKeylet.key, .amount = usd(1'000).value()}));
        env.close();

        auto const brokerKeylet =
            keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
        {
            using namespace loan_broker;
            env(set(owner, vaultKeylet.key), Fee(env.current()->fees().base * 2));
            env.close();
        }

        // LoanSet is gated on Investment; advance out of Subscription.
        vault.closePastSubscription(subscriptionDate);

        {
            using namespace loan;
            env(set(borrower, brokerKeylet.key, usd(100).value()),
                kCounterparty(owner),
                kInterestRate(TenthBips32{0}),
                kPaymentTotal(3),
                kPaymentInterval(86400u),
                kGracePeriod(3600u),
                Sig(sfCounterpartySignature, owner),
                Fee(env.current()->fees().base * 2));
            env.close();
        }

        return vaultKeylet;
    }

    static void
    addToVaultField(std::shared_ptr<SLE> const& sle, SF_NUMBER const& field, Number const& delta)
    {
        (*sle)[field] = Number(sle->at(field)) + delta;
    }

    // Corrupts a vault SLE. The runner updates the SLE afterwards.
    using VaultMutation = std::function<bool(ApplyContext&, std::shared_ptr<SLE> const&)>;

    struct AssetsDeployedRow
    {
        char const* name = nullptr;
        std::vector<std::string> logs;
        VaultMutation mutate;
        TxType txType = ttVAULT_SET;
        // Set sfVaultID on the mock tx.
        bool withVaultId = false;
        TER secondTer = tecINVARIANT_FAILED;
    };

    void
    checkLoanVaultRow(AssetsDeployedRow const& row)
    {
        using namespace test::jtx;

        testcase(row.name);

        // Create the vault before building the transaction, so the transaction
        // carries the real VaultID.
        auto env = makeEnv(all_);
        Account const owner{"A1"};
        Account const other{"A2"};
        Account const issuer{"issuer"};
        Account const borrower{"borrower"};
        env.fund(XRP(1000), owner, other);
        auto const vaultKeylet = makeFixedPrecisionVaultWithLoan(owner, borrower, issuer, env);
        if (!BEAST_EXPECT(env.le(vaultKeylet)))
            return;
        env.close();

        STTx tx{row.txType, [&](STObject& obj) {
                    if (row.withVaultId)
                    {
                        obj.setFieldH256(sfVaultID, vaultKeylet.key);
                    }
                }};
        tx.setAccountID(sfAccount, owner.id());

        doInvariantCheck(
            std::move(env),
            owner,
            other,
            row.logs,
            [&](Account const&, Account const&, ApplyContext& ac) -> bool {
                auto const sle = ac.view().peek(vaultKeylet);
                if (!sle || !row.mutate(ac, sle))
                {
                    return false;
                }
                ac.view().update(sle);
                return true;
            },
            XRPAmount{},
            tx,
            {tecINVARIANT_FAILED, row.secondTer});
    }

    void
    checkXrpVaultRow(AssetsDeployedRow const& row)
    {
        using namespace test::jtx;

        testcase(row.name);

        Account const a3{"A3"};
        auto const preclose = [&](Account const& a1, Account const& a2, Env& env) -> bool {
            env.fund(XRP(1000), a3);
            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
            env(tx);
            for (auto const* depositor : {&a1, &a2, &a3})
            {
                env(vault.deposit({.depositor = *depositor, .id = keylet.key, .amount = XRP(10)}));
            }
            return true;
        };

        doInvariantCheck(
            makeEnv(all_),
            row.logs,
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle =
                    ac.view().peek(keylet::vault(a1.id(), SeqProxy::rawSequence(ac.view().seq())));
                if (!sle || !row.mutate(ac, sle))
                {
                    return false;
                }
                ac.view().update(sle);
                return true;
            },
            XRPAmount{},
            STTx{row.txType, [](STObject&) {}},
            {tecINVARIANT_FAILED, row.secondTer},
            preclose,
            TxAccount::A2);
    }

    void
    testVaultAssetsDeployedInvariants()
    {
        // ttLOAN_PAY and ttLOAN_MANAGE may change AssetsDeployed and LossUnrealized
        // respectively, which isolates each check from the "vault transaction
        // must not change ..." checks.
        AssetsDeployedRow const loanRows[] = {
            {
                .name = "FixedPrecision vault: AssetsDeployed drift from AssetsTotal",
                .logs =
                    {
                        "stored AssetsTotal must equal AssetsAvailable plus AssetsDeployed, "
                        "rounded "
                        "Downward",
                    },
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        addToVaultField(sle, sfAssetsDeployed, Number{1});
                        return true;
                    },
                .txType = ttLOAN_PAY,
            },
            {
                .name = "FixedPrecision vault: stored AssetsTotal != Downward16(AA + AD)",
                .logs =
                    {
                        "stored AssetsTotal must equal AssetsAvailable plus AssetsDeployed, "
                        "rounded "
                        "Downward",
                    },
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        addToVaultField(sle, sfAssetsTotal, Number{1});
                        return true;
                    },
                .txType = ttLOAN_PAY,
            },
            // FixedPrecision compares LU with AssetsDeployed directly; the message
            // is shared with the Legacy/CashBasis "LU <= AT - AA" check.
            {
                .name = "FixedPrecision vault: LossUnrealized exceeds AssetsDeployed",
                .logs =
                    {
                        "loss unrealized must not exceed the difference between assets "
                        "outstanding and available",
                    },
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        Number const assetsDeployed = sle->at(sfAssetsDeployed);
                        (*sle)[sfLossUnrealized] = assetsDeployed + Number{1};
                        return true;
                    },
                .txType = ttLOAN_MANAGE,
            },
            // AssetsTotal moves too so the sync check stays quiet.
            {
                .name = "FixedPrecision vault: AssetsDeployed changed by a non-lending transaction",
                .logs = {"vault transaction must not change AssetsDeployed"},
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        addToVaultField(sle, sfAssetsDeployed, Number{1});
                        addToVaultField(sle, sfAssetsTotal, Number{1});
                        return true;
                    },
                .withVaultId = true,
            },
            // On-ledger mirror of VaultWithdraw's tecHAS_OBLIGATIONS guard.
            {
                .name = "FixedPrecision vault: non-zero AssetsDeployed after shares return to zero",
                .logs = {"updated zero sized vault must have no AssetsDeployed"},
                .mutate =
                    [](ApplyContext& ac, std::shared_ptr<SLE> const& sle) {
                        auto const issuance =
                            ac.view().peek(keylet::mptokenIssuance(sle->at(sfShareMPTID)));
                        if (!issuance)
                        {
                            return false;
                        }
                        issuance->setFieldU64(sfOutstandingAmount, 0);
                        ac.view().update(issuance);
                        return true;
                    },
                .withVaultId = true,
                .secondTer = tefINVARIANT_FAILED,
            },
        };
        for (auto const& row : loanRows)
        {
            checkLoanVaultRow(row);
        }

        AssetsDeployedRow const xrpRows[] = {
            {
                .name = "FixedPrecision vault: negative AssetsDeployed",
                .logs =
                    {
                        "AssetsDeployed must not be negative",
                        "vault transaction must not change AssetsDeployed",
                    },
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        (*sle)[sfAssetsDeployed] = Number{-1};
                        return true;
                    },
            },
            // 1.5 drops is never representable on an XRP vault.
            {
                .name = "FixedPrecision vault: AssetsDeployed not exactly representable at asset "
                        "precision",
                .logs =
                    {
                        "AssetsDeployed must be exactly representable at the vault asset's "
                        "precision",
                        "vault transaction must not change AssetsDeployed",
                    },
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        (*sle)[sfAssetsDeployed] = Number{15, -1};
                        return true;
                    },
            },
        };
        for (auto const& row : xrpRows)
        {
            checkXrpVaultRow(row);
        }
    }

    // FixedPrecision only: YieldUnrealized must not be negative, and may
    // change only for ttLOAN_SET, ttLOAN_PAY and ttLOAN_MANAGE. Both rows use
    // a plain (no loan) FixedPrecision vault, mirroring the AssetsDeployed
    // vault-only rows above.
    void
    testVaultYieldUnrealizedInvariants()
    {
        AssetsDeployedRow const xrpRows[] = {
            {
                .name = "FixedPrecision vault: negative YieldUnrealized",
                .logs =
                    {
                        "YieldUnrealized must not be negative",
                        "vault transaction must not change yield unrealized",
                    },
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        (*sle)[sfYieldUnrealized] = Number{-1};
                        return true;
                    },
            },
            {
                .name =
                    "FixedPrecision vault: YieldUnrealized changed by a non-lending transaction",
                .logs = {"vault transaction must not change yield unrealized"},
                .mutate =
                    [](ApplyContext&, std::shared_ptr<SLE> const& sle) {
                        addToVaultField(sle, sfYieldUnrealized, Number{1});
                        return true;
                    },
            },
        };
        for (auto const& row : xrpRows)
        {
            checkXrpVaultRow(row);
        }
    }

    // A FixedPrecision vault's AssetsAvailable is the exact balance; its delta
    // must equal the real pseudo-account transfer with no rounding tolerance.
    // The stored AssetsTotal is a derived cache and is not compared per
    // transaction. Move AssetsAvailable by one drop more than the real
    // transfer and expect a rejection.
    void
    testVaultAvailableOffByOneSubUnit()
    {
        testcase(
            "FixedPrecision vault: AssetsAvailable off by one sub-unit from the pseudo balance "
            "is rejected");
        using namespace test::jtx;

        Keylet vaultKeylet = keylet::vault(uint256{});

        auto const preclose = [&](Account const& a1, Account const&, Env& env) -> bool {
            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = a1, .asset = xrpIssue()});
            env(tx);
            env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = XRP(10)}));
            vaultKeylet = keylet;
            auto const sle = env.le(vaultKeylet);
            return BEAST_EXPECT(sle) && BEAST_EXPECT(sle->isFieldPresent(sfLEVersion));
        };

        doInvariantCheck(
            makeEnv(all_),
            {"withdrawal and assets available must add up"},
            [&vaultKeylet](Account const& a1, Account const&, ApplyContext& ac) -> bool {
                auto const sleVault = ac.view().peek(vaultKeylet);
                if (!sleVault)
                {
                    return false;
                }

                // Real transfer: pseudo account loses 10 drops, depositor gains 10.
                auto const slePseudo = ac.view().peek(keylet::account(sleVault->at(sfAccount)));
                auto const sleA1 = ac.view().peek(keylet::account(a1.id()));
                if (!slePseudo || !sleA1)
                {
                    return false;
                }
                (*slePseudo)[sfBalance] = *(*slePseudo)[sfBalance] - XRPAmount{10};
                (*sleA1)[sfBalance] = *(*sleA1)[sfBalance] + XRPAmount{10};
                ac.view().update(slePseudo);
                ac.view().update(sleA1);

                // Burn 10 shares (1:1 initial price) from depositor and pool.
                auto const mptIssuanceID = sleVault->at(sfShareMPTID);
                auto const sleShares = ac.view().peek(keylet::mptokenIssuance(mptIssuanceID));
                auto const sleA1Token = ac.view().peek(keylet::mptoken(mptIssuanceID, a1.id()));
                if (!sleShares || !sleA1Token)
                {
                    return false;
                }
                sleShares->setFieldU64(
                    sfOutstandingAmount, sleShares->getFieldU64(sfOutstandingAmount) - 10);
                sleA1Token->setFieldU64(sfMPTAmount, sleA1Token->getFieldU64(sfMPTAmount) - 10);
                ac.view().update(sleShares);
                ac.view().update(sleA1Token);

                // 11 drops: one more than the real transfer. AssetsTotal
                // follows to keep the sync invariant quiet.
                addToVaultField(sleVault, sfAssetsAvailable, Number{-11});
                addToVaultField(sleVault, sfAssetsTotal, Number{-11});
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            preclose,
            TxAccount::A1);
    }

    // Without fixLendingProtocolV1_2, a third-party withdrawal of an IOU with a
    // transfer fee must deliver the net amount. The sub-ULP exemption is
    // switched off on that path, so the comparison of the expected and the
    // actual destination delta is the only check that catches a wrong payout.
    // Hand the destination the gross amount on a trust line coarser than the
    // vault's and expect a rejection. With fixLendingProtocolV1_2 no withdrawal
    // pays the fee, so the destination must get the whole outflow: hand it the
    // net amount and expect a rejection.
    void
    testVaultWithdrawRejectsGrossWithTransferFee(bool fixLending12Enabled)
    {
        testcase(
            fixLending12Enabled
                ? "vault withdrawal to a third party: net payout is rejected"
                : "vault withdrawal with transfer fee: gross payout to a coarser trust line is "
                  "rejected without fixLendingProtocolV1_2");
        using namespace test::jtx;

        Account const issuer{"issuer"};
        Account const charlie{"charlie"};
        PrettyAsset const asset = issuer["IOU"];
        Keylet vaultKeylet = keylet::vault(uint256{});

        auto const preclose = [&](Account const& owner, Account const&, Env& env) -> bool {
            env.fund(XRP(1000), issuer, charlie);
            env.close();

            // Charlie's balance uses all 16 mantissa digits, so any inflow moves the
            // trust line to a grid of 10 while the vault stays on a much finer one.
            env.trust(asset(1'000), owner);
            env.trust(asset(100'000'000'000'000'000), charlie);
            env(pay(issuer, owner, asset(1'000)));
            env(pay(issuer, charlie, asset(9'999'999'999'999'995)));
            env.close();

            // The issuer charges a 25% transfer fee, so 500 gross delivers 400 net.
            env(rate(issuer, 1.25));
            env.close();

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env(vault.deposit({.depositor = owner, .id = keylet.key, .amount = asset(1'000)}));
            vaultKeylet = keylet;
            return true;
        };

        doInvariantCheck(
            makeEnv(fixLending12Enabled ? all_ : all_ - fixLendingProtocolV1_2),
            {"withdrawal must change vault and destination balance by equal amount"},
            [&](Account const& owner, Account const&, ApplyContext& ac) -> bool {
                auto const sleVault = ac.view().peek(vaultKeylet);
                if (!sleVault)
                {
                    return false;
                }
                AccountID const pseudoId = sleVault->at(sfAccount);

                // The vault gives up 500 and the owner burns the matching shares
                // (1:1 initial price at the default IOU share scale of 6).
                STAmount const gross = asset(500);
                STAmount const shares{MPTIssue{sleVault->at(sfShareMPTID)}, Number{500'000'000}};
                if (!isTesSuccess(adjustVaultCash(sleVault, -gross, ac.journal)))
                {
                    return false;
                }
                ac.view().update(sleVault);
                if (!isTesSuccess(accountSend(
                        ac.view(),
                        owner.id(),
                        pseudoId,
                        shares,
                        ac.journal,
                        {},
                        WaiveTransferFee::Yes)))
                {
                    return false;
                }

                // Both wrong payouts are 10 units of charlie's grid away from the
                // expected value, well outside the one-unit tolerance.
                if (!fixLending12Enabled)
                {
                    // Waiving the fee hands charlie the whole 500 instead of the 400 net.
                    return isTesSuccess(accountSend(
                        ac.view(),
                        pseudoId,
                        charlie.id(),
                        gross,
                        ac.journal,
                        {},
                        WaiveTransferFee::Yes));
                }

                // Charlie gets the 400 net and the fee goes back to the issuer.
                STAmount const net = asset(400);
                return isTesSuccess(accountSend(
                           ac.view(),
                           pseudoId,
                           charlie.id(),
                           net,
                           ac.journal,
                           {},
                           WaiveTransferFee::Yes)) &&
                    isTesSuccess(accountSend(
                        ac.view(),
                        pseudoId,
                        issuer.id(),
                        gross - net,
                        ac.journal,
                        {},
                        WaiveTransferFee::Yes));
            },
            XRPAmount{},
            STTx{
                ttVAULT_WITHDRAW,
                [&](STObject& tx) { tx.setAccountID(sfDestination, charlie.id()); }},
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            preclose,
            TxAccount::A1);
    }

    // Moves an IOU trust line by `delta` as seen by `holder`. ltRIPPLE_STATE keeps the
    // balance from the low account's side, so the sign flips when the holder is the high one.
    static bool
    adjustTrustLineBalance(
        ApplyView& view,
        AccountID const& holder,
        Issue const& issue,
        Number const& delta)
    {
        auto const sle = view.peek(keylet::trustLine(holder, issue));
        if (!sle)
            return false;
        STAmount const balance = sle->at(sfBalance);
        Number const lowSideDelta = holder < issue.account ? delta : -delta;
        sle->at(sfBalance) = STAmount{balance.asset(), Number{balance} + lowSideDelta};
        view.update(sle);
        return true;
    }

    // Moves `delta` vault shares on `holder`'s MPToken and on the issuance's outstanding
    // amount together, the way a real deposit or withdrawal would.
    static bool
    adjustShares(ApplyView& view, SLE const& vault, AccountID const& holder, std::int64_t delta)
    {
        auto const mptIssuanceID = vault.at(sfShareMPTID);
        auto const sleShares = view.peek(keylet::mptokenIssuance(mptIssuanceID));
        auto const sleToken = view.peek(keylet::mptoken(mptIssuanceID, holder));
        if (!sleShares || !sleToken)
            return false;
        auto const addSigned = [delta](std::uint64_t current) -> std::uint64_t {
            return delta >= 0  //
                ? current + static_cast<std::uint64_t>(delta)
                : current - static_cast<std::uint64_t>(-delta);
        };
        sleShares->setFieldU64(
            sfOutstandingAmount, addSigned(sleShares->getFieldU64(sfOutstandingAmount)));
        sleToken->setFieldU64(sfMPTAmount, addSigned(sleToken->getFieldU64(sfMPTAmount)));
        view.update(sleShares);
        view.update(sleToken);
        return true;
    }

    // An IOU vault next to a trust line whose balance uses all 16 mantissa digits, so the
    // line's grid (1000 USD) is far coarser than the vault's. A1 holds the coarse line and
    // shares worth 1000 USD, A2 owns the vault and holds as many.
    struct CoarseLineVault
    {
        test::jtx::Account issuer{"issuer"};
        test::jtx::IOU usd = issuer["USD"];
        // 1e18 + 1000 USD: a full mantissa at exponent 3, one unit above the power of ten so
        // that the grid stays at 1000 on both sides of a small credit or debit and a half-unit
        // tie does not land on an even mantissa.
        STAmount coarseBalance{usd.issue(), std::uint64_t{1'000'000'000'000'001}, 3};
        Keylet vaultKeylet = keylet::vault(uint256{});
        // Shares of an IOU vault at the default scale are 1e6 per unit of the asset.
        static constexpr std::int64_t kSharesPerUsd = 1'000'000;
        // The issuer's transfer rate, set once the vault is funded so that only the booked
        // transaction pays it.
        double transferRate = 1.0;
    };

    static bool
    setUpCoarseLineVault(
        CoarseLineVault& f,
        test::jtx::Account const& a1,
        test::jtx::Account const& a2,
        test::jtx::Env& env)
    {
        using namespace test::jtx;
        env.fund(XRP(1000), f.issuer);
        env.close();
        // A limit of 1e19 leaves room for the coarse balance.
        env.trust(STAmount{f.usd.issue(), std::uint64_t{1'000'000'000'000'000}, 4}, a1, a2);
        env(pay(f.issuer, a1, f.usd(1100)));
        env(pay(f.issuer, a2, f.usd(2000)));
        env.close();
        Vault const vault{env};
        auto [tx, keylet] = vault.create({.owner = a2, .asset = f.usd});
        env(tx);
        env(vault.deposit({.depositor = a2, .id = keylet.key, .amount = f.usd(1000)}));
        env(vault.deposit({.depositor = a1, .id = keylet.key, .amount = f.usd(1000)}));
        env.close();
        // 1e18 + 1000 on top of A1's remaining 100 rounds back to exactly 1e18 + 1000.
        env(pay(f.issuer, a1, f.coarseBalance));
        env.close();
        if (f.transferRate != 1.0)
        {
            env(rate(f.issuer, f.transferRate));
            env.close();
        }
        f.vaultKeylet = keylet;
        return env.le(keylet) != nullptr && env.balance(a1, f.usd).value() == f.coarseBalance;
    }

    // Books a withdrawal by A1 to itself by hand: the vault's trust line and both asset totals
    // go down by `vaultOutflow` USD, the matching shares are burnt, and A1's coarse trust line
    // goes up by `destinationInflow` USD, which need not agree with the outflow. A
    // `transferRate` above parity is set on the issuer before the withdrawal.
    void
    checkWithdrawalToCoarseLine(
        FeatureBitset features,
        Number const& vaultOutflow,
        Number const& destinationInflow,
        std::vector<std::string> const& expectLogs,
        std::initializer_list<TER> ters,
        double transferRate = 1.0)
    {
        using namespace test::jtx;
        CoarseLineVault f;
        f.transferRate = transferRate;
        doInvariantCheck(
            makeEnv(features),
            expectLogs,
            [&](Account const& a1, Account const&, ApplyContext& ac) -> bool {
                auto const sleVault = ac.view().peek(f.vaultKeylet);
                if (!sleVault)
                    return false;
                if (!adjustTrustLineBalance(
                        ac.view(), sleVault->at(sfAccount), f.usd.issue(), -vaultOutflow))
                    return false;
                if (!adjustTrustLineBalance(ac.view(), a1.id(), f.usd.issue(), destinationInflow))
                    return false;
                auto const sharesBurnt =
                    static_cast<std::int64_t>(vaultOutflow * Number{f.kSharesPerUsd});
                if (!adjustShares(ac.view(), *sleVault, a1.id(), -sharesBurnt))
                    return false;
                addToVaultField(sleVault, sfAssetsAvailable, -vaultOutflow);
                addToVaultField(sleVault, sfAssetsTotal, -vaultOutflow);
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{ttVAULT_WITHDRAW, [](STObject&) {}},
            ters,
            [&](Account const& a1, Account const& a2, Env& env) -> bool {
                return setUpCoarseLineVault(f, a1, a2, env);
            },
            TxAccount::A1);
    }

    // Books a deposit by A1 by hand: A1's coarse trust line goes down by `depositorOutflow`
    // USD, the vault's trust line and both asset totals go up by `vaultInflow` USD, which need
    // not agree with the outflow, and the matching shares are minted.
    void
    checkDepositFromCoarseLine(
        FeatureBitset features,
        Number const& depositorOutflow,
        Number const& vaultInflow,
        std::vector<std::string> const& expectLogs,
        std::initializer_list<TER> ters)
    {
        using namespace test::jtx;
        CoarseLineVault f;
        doInvariantCheck(
            makeEnv(features),
            expectLogs,
            [&](Account const& a1, Account const&, ApplyContext& ac) -> bool {
                auto const sleVault = ac.view().peek(f.vaultKeylet);
                if (!sleVault)
                    return false;
                if (!adjustTrustLineBalance(ac.view(), a1.id(), f.usd.issue(), -depositorOutflow))
                    return false;
                if (!adjustTrustLineBalance(
                        ac.view(), sleVault->at(sfAccount), f.usd.issue(), vaultInflow))
                    return false;
                auto const sharesMinted =
                    static_cast<std::int64_t>(vaultInflow * Number{f.kSharesPerUsd});
                if (!adjustShares(ac.view(), *sleVault, a1.id(), sharesMinted))
                    return false;
                addToVaultField(sleVault, sfAssetsAvailable, vaultInflow);
                addToVaultField(sleVault, sfAssetsTotal, vaultInflow);
                ac.view().update(sleVault);
                return true;
            },
            XRPAmount{},
            STTx{
                ttVAULT_DEPOSIT,
                [&](STObject& tx) {
                    tx.setFieldAmount(sfAmount, STAmount{f.usd.issue(), vaultInflow});
                }},
            ters,
            [&](Account const& a1, Account const& a2, Env& env) -> bool {
                return setUpCoarseLineVault(f, a1, a2, env);
            },
            TxAccount::A1);
    }

    static std::string
    amendmentSuffix(FeatureBitset features)
    {
        return features[fixLendingProtocolV1_2] ? "fixLendingProtocolV1_2 on"
                                                : "fixLendingProtocolV1_2 off";
    }

    void
    testVaultWithdrawCoarseDestinationGain(FeatureBitset features)
    {
        testcase(
            "vault withdrawal: destination on a coarse grid gains a whole unit for a small "
            "vault outflow, " +
            amendmentSuffix(features));
        // The vault pays 10 USD, which rounds to nothing on A1's grid, yet A1's line moves by
        // its whole unit. Within one unit of that grid, so the older check lets it through.
        if (features[fixLendingProtocolV1_2])
        {
            checkWithdrawalToCoarseLine(
                features,
                10,
                1000,
                {
                    "withdrawal must not increase destination balance by more than vault balance "
                    "decreased",
                },
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED});
        }
        else
        {
            checkWithdrawalToCoarseLine(features, 10, 1000, {}, {tesSUCCESS, tesSUCCESS});
        }
    }

    void
    testVaultWithdrawCoarseDestinationRounding(FeatureBitset features)
    {
        testcase(
            "vault withdrawal: destination on a coarse grid rounds the vault outflow up to its "
            "unit, " +
            amendmentSuffix(features));
        // The vault pays 600 USD; A1's line cannot hold that and rounds to the nearest 1000.
        // That is what the IOU rail does, so both sides of the gate accept it.
        checkWithdrawalToCoarseLine(features, 600, 1000, {}, {tesSUCCESS, tesSUCCESS});
    }

    void
    testVaultWithdrawCoarseDestinationRoundedTwice(FeatureBitset features)
    {
        testcase(
            "vault withdrawal: destination on a coarse grid gains a unit for just under half a "
            "unit rounded twice, " +
            amendmentSuffix(features));
        // The vault pays 495 USD. A balance above the int64 mantissa range is held at 18
        // digits before it goes onto the grid, which can carry 1495 to 1500 and then up to a
        // whole unit. That is the most the two roundings allow, and both sides of the gate
        // accept it.
        checkWithdrawalToCoarseLine(features, 495, 1000, {}, {tesSUCCESS, tesSUCCESS});
    }

    void
    testVaultWithdrawCoarseDestinationBelowHalfUnit(FeatureBitset features)
    {
        testcase(
            "vault withdrawal: destination on a coarse grid gains a unit for less than half a "
            "unit, " +
            amendmentSuffix(features));
        // The vault pays 490 USD, which no rounding of A1's line can turn into a whole unit.
        if (features[fixLendingProtocolV1_2])
        {
            checkWithdrawalToCoarseLine(
                features,
                490,
                1000,
                {
                    "withdrawal must not increase destination balance by more than vault balance "
                    "decreased",
                },
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED});
        }
        else
        {
            checkWithdrawalToCoarseLine(features, 490, 1000, {}, {tesSUCCESS, tesSUCCESS});
        }
    }

    void
    testVaultWithdrawCoarseDestinationTransferFeeWaived(FeatureBitset features)
    {
        testcase(
            "vault withdrawal with a transfer fee: destination on a coarse grid rounds the whole "
            "outflow up to its unit, " +
            amendmentSuffix(features));
        // At a 1.25 transfer rate the vault pays 600 USD to A1, which A1's line rounds to the
        // nearest 1000. A withdrawal to the holder itself pays no transfer fee, so the bound
        // takes the whole 600; net of the fee, 480 would be too little for a unit.
        checkWithdrawalToCoarseLine(features, 600, 1000, {}, {tesSUCCESS, tesSUCCESS}, 1.25);
    }

    // A withdrawal from a vault whose only loan defaulted moves no assets: nothing backs the
    // shares, so the vault's trust line does not change and has no grid. A1 burns some of its
    // shares and its coarse trust line still gains a whole unit. The older check accepts that,
    // as one unit of A1's grid is within its tolerance.
    void
    testVaultWithdrawCoarseDestinationGainWithoutVaultDelta(FeatureBitset features)
    {
        using namespace test::jtx;
        testcase(
            "vault withdrawal: destination on a coarse grid gains a unit while the vault does not "
            "move, " +
            amendmentSuffix(features));

        CoarseLineVault f;
        auto const preclose = [&](Account const& a1, Account const& a2, Env& env) -> bool {
            if (!setUpCoarseLineVault(f, a1, a2, env))
                return false;
            Account const borrower{"borrower"};
            env.fund(XRP(1000), borrower);
            env.close();
            env.trust(f.usd(10'000), borrower);
            env.close();

            // A2 lends all 2000 USD of the vault in one zero-interest loan, which defaults.
            auto const brokerKeylet =
                keylet::loanBroker(a2.id(), SeqProxy::rawSequence(env.seq(a2)));
            env(loan_broker::set(a2, f.vaultKeylet.key));
            env.close();
            auto const brokerSle = env.le(brokerKeylet);
            if (!BEAST_EXPECT(brokerSle))
                return false;
            auto const loanKeylet = keylet::loan(
                brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
            env(loan::set(borrower, brokerKeylet.key, f.usd(2000).value()),
                loan::kInterestRate(TenthBips32{0}),
                loan::kGracePeriod(60),
                loan::kPaymentInterval(120),
                loan::kPaymentTotal(1),
                Sig(sfCounterpartySignature, a2),
                Fee(env.current()->fees().base * 2));
            env.close();
            env.close(std::chrono::seconds{120 + 60});
            env(loan::manage(a2, loanKeylet.key, tfLoanDefault));
            env.close();

            auto const sleVault = env.le(f.vaultKeylet);
            return BEAST_EXPECT(sleVault) &&
                BEAST_EXPECT(Number(sleVault->at(sfAssetsTotal)) == beast::kZero);
        };

        // Burn 1 USD worth of A1's shares and move no assets. The vault is touched, unchanged,
        // as VaultWithdraw does.
        auto const precheck = [&](Account const& a1, Account const&, ApplyContext& ac) -> bool {
            auto const sleVault = ac.view().peek(f.vaultKeylet);
            if (!sleVault)
                return false;
            ac.view().update(sleVault);
            if (!adjustShares(ac.view(), *sleVault, a1.id(), -f.kSharesPerUsd))
                return false;
            return adjustTrustLineBalance(ac.view(), a1.id(), f.usd.issue(), Number{1000});
        };

        // LendingProtocolV1_1 allows a broker only on a closed-ended vault, which refuses a
        // withdrawal during the Investment phase. Leave it off to use an open-ended vault.
        FeatureBitset const openEnded = features - featureLendingProtocolV1_1;
        STTx const tx{ttVAULT_WITHDRAW, [](STObject&) {}};
        if (features[fixLendingProtocolV1_2])
        {
            doInvariantCheck(
                makeEnv(openEnded),
                {
                    "withdrawal must not increase destination balance by more than vault balance "
                    "decreased",
                },
                precheck,
                XRPAmount{},
                tx,
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                preclose,
                TxAccount::A1);
        }
        else
        {
            doInvariantCheck(
                makeEnv(openEnded),
                {},
                precheck,
                XRPAmount{},
                tx,
                {tesSUCCESS, tesSUCCESS},
                preclose,
                TxAccount::A1);
        }
    }

    void
    testVaultDepositCoarseVaultGain(FeatureBitset features)
    {
        testcase(
            "vault deposit: vault gains a whole unit of the depositor's coarse grid on top of "
            "the deposit, " +
            amendmentSuffix(features));
        // A1's line moves by its unit, 1000 USD, but the vault books 2000. Within one unit of
        // A1's grid, so the older check lets it through.
        if (features[fixLendingProtocolV1_2])
        {
            checkDepositFromCoarseLine(
                features,
                1000,
                2000,
                {
                    "deposit must not increase vault balance by more than depositor balance "
                    "decreased",
                },
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED});
        }
        else
        {
            checkDepositFromCoarseLine(features, 1000, 2000, {}, {tesSUCCESS, tesSUCCESS});
        }
    }

    void
    testVaultDepositCoarseDepositorRounding(FeatureBitset features)
    {
        testcase(
            "vault deposit: depositor on a coarse grid gives up a whole unit for a smaller "
            "deposit, " +
            amendmentSuffix(features));
        // A1 deposits 600 USD; its line cannot hold the remainder and rounds down a full 1000.
        // The vault gains less than the depositor lost, which both sides of the gate accept.
        checkDepositFromCoarseLine(features, 1000, 600, {}, {tesSUCCESS, tesSUCCESS});
    }

    void
    testVaultDepositCoarseDepositorRoundedTwice(FeatureBitset features)
    {
        testcase(
            "vault deposit: depositor on a coarse grid gives up a unit for a deposit of a unit "
            "and a half rounded twice, " +
            amendmentSuffix(features));
        // A1's line goes down by its unit, 1000 USD, while the vault books 1505: the most the
        // two roundings of A1's line can leave unpaid. Both sides of the gate accept it.
        checkDepositFromCoarseLine(features, 1000, 1505, {}, {tesSUCCESS, tesSUCCESS});
    }

    void
    testVaultDepositCoarseDepositorBelowHalfUnit(FeatureBitset features)
    {
        testcase(
            "vault deposit: vault gains more than half a unit over the depositor's coarse "
            "debit, " +
            amendmentSuffix(features));
        // A1's line goes down by 1000 USD and the vault books 1510, more than any rounding of
        // A1's line can account for.
        if (features[fixLendingProtocolV1_2])
        {
            checkDepositFromCoarseLine(
                features,
                1000,
                1510,
                {
                    "deposit must not increase vault balance by more than depositor balance "
                    "decreased",
                },
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED});
        }
        else
        {
            checkDepositFromCoarseLine(features, 1000, 1510, {}, {tesSUCCESS, tesSUCCESS});
        }
    }

    // An IOU vault funded by its owner, and a holder whose trust line carries
    // `holderBalance`, a balance above the int64 mantissa range so its new value is held at 18
    // digits before it goes onto its 1000 USD grid.
    struct LargeLineVault
    {
        test::jtx::Account issuer{"issuer"};
        test::jtx::Account owner{"owner"};
        test::jtx::Account holder{"holder"};
        test::jtx::IOU usd = issuer["USD"];
        Keylet vaultKeylet = keylet::vault(uint256{});
    };

    static bool
    setUpLargeLineVault(LargeLineVault& f, test::jtx::Env& env, STAmount const& holderBalance)
    {
        using namespace test::jtx;
        env.fund(XRP(1000), f.issuer, f.owner, f.holder);
        env.close();
        // A limit of 1e19 leaves room for the holder's balance.
        env.trust(
            STAmount{f.usd.issue(), std::uint64_t{1'000'000'000'000'000}, 4}, f.owner, f.holder);
        env(pay(f.issuer, f.owner, f.usd(2000)));
        env(pay(f.issuer, f.holder, holderBalance));
        env.close();
        Vault const vault{env};
        auto [tx, keylet] = vault.create({.owner = f.owner, .asset = f.usd});
        env(tx);
        env(vault.deposit({.depositor = f.owner, .id = keylet.key, .amount = f.usd(1000)}));
        env.close();
        f.vaultKeylet = keylet;
        return env.le(keylet) != nullptr && env.balance(f.holder, f.usd).value() == holderBalance;
    }

    void
    testVaultWithdrawToLargeLine(FeatureBitset features)
    {
        testcase(
            "vault withdrawal: a real withdrawal onto a large coarse line, " +
            amendmentSuffix(features));
        using namespace test::jtx;
        Env env{*this, features};
        LargeLineVault f;
        STAmount const holderBalance{f.usd.issue(), std::uint64_t{9'900'000'000'000'002}, 3};
        if (!BEAST_EXPECT(setUpLargeLineVault(f, env, holderBalance)))
            return;

        // The holder deposits 1000 to get shares, which leaves exactly 9900000000000001000.
        Vault const vault{env};
        env(vault.deposit({.depositor = f.holder, .id = f.vaultKeylet.key, .amount = f.usd(1000)}),
            Ter(tesSUCCESS));
        env.close();
        if (!BEAST_EXPECT(
                env.balance(f.holder, f.usd).value() ==
                STAmount(f.usd.issue(), std::uint64_t{9'900'000'000'000'001}, 3)))
            return;

        // 9900000000000001000 + 496 is held as 9900000000000001500 and then lands on
        // 9900000000000002000: the holder gains 1000 for 496 the vault gave up.
        env(vault.withdraw({.depositor = f.holder, .id = f.vaultKeylet.key, .amount = f.usd(496)}),
            Ter(tesSUCCESS));
        env.close();
        BEAST_EXPECT(
            env.balance(f.holder, f.usd).value() ==
            STAmount(f.usd.issue(), std::uint64_t{9'900'000'000'000'002}, 3));
    }

    void
    testVaultDepositFromLargeLine(FeatureBitset features)
    {
        testcase(
            "vault deposit: a real deposit from a large coarse line, " + amendmentSuffix(features));
        using namespace test::jtx;
        Env env{*this, features};
        LargeLineVault f;
        STAmount const holderBalance{f.usd.issue(), std::uint64_t{9'900'000'000'000'003}, 3};
        if (!BEAST_EXPECT(setUpLargeLineVault(f, env, holderBalance)))
            return;

        // 9900000000000003000 - 1504 is held as 9900000000000001500 and then lands on
        // 9900000000000002000: the holder gives up 1000 for the 1504 the vault books.
        Vault const vault{env};
        env(vault.deposit({.depositor = f.holder, .id = f.vaultKeylet.key, .amount = f.usd(1504)}),
            Ter(tesSUCCESS));
        env.close();
        BEAST_EXPECT(
            env.balance(f.holder, f.usd).value() ==
            STAmount(f.usd.issue(), std::uint64_t{9'900'000'000'000'002}, 3));
    }

    void
    run() override
    {
        testVault();
        testVaultLossExceedsGap();
        testVaultFullyImpairedZeroDeltaWithdrawal();
        testVaultComputeCoarsestScale();
        testVaultAssetsDeployedInvariants();
        testVaultYieldUnrealizedInvariants();
        testVaultAvailableOffByOneSubUnit();
        testVaultWithdrawRejectsGrossWithTransferFee(false);
        testVaultWithdrawRejectsGrossWithTransferFee(true);
        testVaultWithdrawCoarseDestinationGain(all_);
        testVaultWithdrawCoarseDestinationGain(all_ - fixLendingProtocolV1_2);
        testVaultWithdrawCoarseDestinationRounding(all_);
        testVaultWithdrawCoarseDestinationRounding(all_ - fixLendingProtocolV1_2);
        testVaultWithdrawCoarseDestinationRoundedTwice(all_);
        testVaultWithdrawCoarseDestinationRoundedTwice(all_ - fixLendingProtocolV1_2);
        testVaultWithdrawCoarseDestinationBelowHalfUnit(all_);
        testVaultWithdrawCoarseDestinationBelowHalfUnit(all_ - fixLendingProtocolV1_2);
        testVaultWithdrawCoarseDestinationTransferFeeWaived(all_);
        testVaultWithdrawCoarseDestinationTransferFeeWaived(all_ - fixLendingProtocolV1_2);
        testVaultWithdrawCoarseDestinationGainWithoutVaultDelta(all_);
        testVaultWithdrawCoarseDestinationGainWithoutVaultDelta(all_ - fixLendingProtocolV1_2);
        testVaultDepositCoarseVaultGain(all_);
        testVaultDepositCoarseVaultGain(all_ - fixLendingProtocolV1_2);
        testVaultDepositCoarseDepositorRounding(all_);
        testVaultDepositCoarseDepositorRounding(all_ - fixLendingProtocolV1_2);
        testVaultDepositCoarseDepositorRoundedTwice(all_);
        testVaultDepositCoarseDepositorRoundedTwice(all_ - fixLendingProtocolV1_2);
        testVaultDepositCoarseDepositorBelowHalfUnit(all_);
        testVaultDepositCoarseDepositorBelowHalfUnit(all_ - fixLendingProtocolV1_2);
        testVaultWithdrawToLargeLine(all_);
        testVaultWithdrawToLargeLine(all_ - fixLendingProtocolV1_2);
        testVaultDepositFromLargeLine(all_);
        testVaultDepositFromLargeLine(all_ - fixLendingProtocolV1_2);
    }
};

BEAST_DEFINE_TESTSUITE(InvariantsVault, app, xrpl);

}  // namespace xrpl::test
