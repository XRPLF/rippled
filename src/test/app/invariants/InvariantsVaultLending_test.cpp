#include <test/app/invariants/InvariantsBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/vault.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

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
                .expected = "clawback from an empty vault must not change vault amounts",
            },
            // The checks on every vault transaction already cover the other amounts.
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
            BEAST_EXPECTS(outcome->logs.contains(c.expected), c.name + ": " + outcome->logs);
        }

        // Not checked without fixLendingProtocolV1_2.
        env.disableFeature(fixLendingProtocolV1_2);
        env.close();
        if (auto const outcome = runSeeded(env, clawback, emptyVault, burn(cases[0].editVault)))
            BEAST_EXPECTS(outcome->result == tesSUCCESS, outcome->logs);
    }

public:
    void
    run() override
    {
        testForceBurnAssetFields();
    }
};

BEAST_DEFINE_TESTSUITE(InvariantsVaultLending, app, xrpl);

}  // namespace xrpl::test
