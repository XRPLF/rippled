#include <test/app/invariants/InvariantsBase.h>
#include <test/jtx/AMM.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AMMCore.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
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
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/applySteps.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

class InvariantsPseudoAccount_test : public InvariantsBase
{
    FeatureBitset const all_{test::jtx::testableAmendments()};

    void
    testValidPseudoAccounts()
    {
        testcase << "valid pseudo accounts";

        using namespace jtx;

        AccountID pseudoAccountID;
        Preclose const createPseudo = [&, this](Account const& a, Account const& b, Env& env) {
            PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};

            // Create vault
            Vault const vault{env};
            auto [tx, vKeylet] = vault.create({.owner = a, .asset = xrpAsset});
            env(tx);
            env.close();
            if (auto const vSle = env.le(vKeylet); BEAST_EXPECT(vSle))
            {
                pseudoAccountID = vSle->at(sfAccount);
            }

            return BEAST_EXPECT(env.le(keylet::account(pseudoAccountID)));
        };

        /* Cases to check
            "pseudo-account has 0 pseudo-account fields set"
            "pseudo-account has 2 pseudo-account fields set"
            "pseudo-account sequence changed"
            "pseudo-account flags are not set"
            "pseudo-account has a regular key"
            "pseudo-account has a sponsorship field"
        */
        struct Mod
        {
            std::string expectedFailure;
            std::function<void(SLE::pointer&)> func;
        };
        auto const mods = std::to_array<Mod>({
            {
                .expectedFailure = "pseudo-account has 0 pseudo-account fields set",
                .func =
                    [this](SLE::pointer& sle) {
                        BEAST_EXPECT(sle->at(~sfVaultID));
                        sle->at(~sfVaultID) = std::nullopt;
                    },
            },
            {
                .expectedFailure = "pseudo-account sequence changed",
                .func = [](SLE::pointer& sle) { sle->at(sfSequence) = 12345; },
            },
            {
                .expectedFailure = "pseudo-account flags are not set",
                .func = [](SLE::pointer& sle) { sle->at(sfFlags) = lsfNoFreeze; },
            },
            {
                .expectedFailure = "pseudo-account has a regular key",
                .func = [](SLE::pointer& sle) { sle->at(sfRegularKey) = Account("regular").id(); },
            },
            {
                .expectedFailure = "pseudo-account has a sponsorship field",
                .func = [](SLE::pointer& sle) { sle->at(sfSponsoredOwnerCount) = 1; },
            },
            {
                .expectedFailure = "pseudo-account has a sponsorship field",
                .func = [](SLE::pointer& sle) { sle->at(sfSponsoringOwnerCount) = 1; },
            },
            {
                .expectedFailure = "pseudo-account has a sponsorship field",
                .func = [](SLE::pointer& sle) { sle->at(sfSponsoringAccountCount) = 1; },
            },
            {
                .expectedFailure = "pseudo-account has a sponsorship field",
                .func = [](SLE::pointer& sle) { sle->at(sfSponsor) = Account("sponsor").id(); },
            },
        });

        for (auto const& mod : mods)
        {
            doInvariantCheck(
                {{mod.expectedFailure}},
                [&](Account const& a1, Account const&, ApplyContext& ac) {
                    auto sle = ac.view().peek(keylet::account(pseudoAccountID));
                    if (!sle)
                        return false;
                    mod.func(sle);
                    ac.view().update(sle);
                    return true;
                },
                XRPAmount{},
                STTx{ttACCOUNT_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createPseudo);
        }
        for (auto const pField : getPseudoAccountFields())
        {
            // createPseudo creates a vault, so sfVaultID will be set, and
            // setting it again will not cause an error
            if (pField == &sfVaultID)
                continue;
            doInvariantCheck(
                {{"pseudo-account has 2 pseudo-account fields set"}},
                [&](Account const& a1, Account const&, ApplyContext& ac) {
                    auto const sle = ac.view().peek(keylet::account(pseudoAccountID));
                    if (!sle)
                        return false;

                    auto const vaultID = ~sle->at(~sfVaultID);
                    BEAST_EXPECT(vaultID && !sle->isFieldPresent(*pField));
                    sle->setFieldH256(*pField, *vaultID);

                    ac.view().update(sle);
                    return true;
                },
                XRPAmount{},
                STTx{ttACCOUNT_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createPseudo);
        }

        // Take one of the regular accounts and set the sequence to 0, which
        // will make it look like a pseudo-account
        doInvariantCheck(
            {
                {"pseudo-account has 0 pseudo-account fields set"},
                {"pseudo-account sequence changed"},
                {"pseudo-account flags are not set"},
            },
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle = ac.view().peek(keylet::account(a1.id()));
                if (!sle)
                    return false;
                sle->at(sfSequence) = 0;
                ac.view().update(sle);
                return true;
            });
    }

    void
    testValidLoanBroker()
    {
        testcase << "valid loan broker";

        using namespace jtx;

        enum class Asset { XRP, IOU, MPT };
        auto const assetTypes = std::to_array({Asset::XRP, Asset::IOU, Asset::MPT});

        for (auto const assetType : assetTypes)
        {
            // Initialize with a placeholder value because there's no default
            // ctor
            auto const setupAsset =
                [&](Account const& alice, Account const& issuer, Env& env) -> PrettyAsset {
                switch (assetType)
                {
                    case Asset::IOU: {
                        PrettyAsset const iouAsset = issuer["IOU"];
                        env(trust(alice, iouAsset(1000)));
                        env(pay(issuer, alice, iouAsset(1000)));
                        env.close();
                        return iouAsset;
                    }
                    case Asset::MPT: {
                        MPTTester mptt{env, issuer, kMptInitNoFund};
                        mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
                        PrettyAsset const mptAsset = mptt.issuanceID();
                        mptt.authorize({.account = alice});
                        env(pay(issuer, alice, mptAsset(1000)));
                        env.close();
                        return mptAsset;
                    }
                    case Asset::XRP:
                    default:
                        return PrettyAsset{xrpIssue(), 1'000'000};
                }
            };

            Keylet loanBrokerKeylet = keylet::amendments();
            Preclose const createLoanBroker =
                [&, this](Account const& alice, Account const& issuer, Env& env) {
                    auto const asset = setupAsset(alice, issuer, env);
                    loanBrokerKeylet = this->createLoanBroker(alice, env, asset);
                    return BEAST_EXPECT(env.le(loanBrokerKeylet));
                };

            // Ensure the test scenarios are set up completely. The test cases
            // will need to recompute any of these values it needs for itself
            // rather than trying to return a bunch of items
            auto setupTest = [&, this](Account const& a1, Account const&, ApplyContext& ac)
                -> std::optional<std::pair<SLE::pointer, SLE::pointer>> {
                if (loanBrokerKeylet.type != ltLOAN_BROKER)
                    return {};
                auto const sleBroker = ac.view().peek(loanBrokerKeylet);
                if (!sleBroker)
                    return {};
                if (!BEAST_EXPECT(sleBroker->at(sfOwnerCount) == 0))
                    return {};
                // Need to touch sleBroker so that it is included in the
                // modified entries for the invariant to find
                ac.view().update(sleBroker);

                // The pseudo-account holds the directory, so get it
                auto const pseudoAccountID = sleBroker->at(sfAccount);
                auto const pseudoAccountKeylet = keylet::account(pseudoAccountID);
                // Strictly speaking, we don't need to load the
                // ACCOUNT_ROOT, but check anyway
                auto const slePseudo = ac.view().peek(pseudoAccountKeylet);
                if (!BEAST_EXPECT(slePseudo))
                    return {};
                // Make sure the directory doesn't already exist
                auto const dirKeylet = keylet::ownerDir(pseudoAccountID);
                auto sleDir = ac.view().peek(dirKeylet);
                auto const describe = describeOwnerDir(pseudoAccountID);
                if (!sleDir)
                {
                    // Create the directory
                    BEAST_EXPECT(
                        ::xrpl::directory::createRoot(
                            ac.view(), dirKeylet, loanBrokerKeylet.key, describe) == 0);

                    sleDir = ac.view().peek(dirKeylet);
                }

                return std::make_pair(slePseudo, sleDir);
            };

            doInvariantCheck(
                {
                    {
                        "Loan Broker with zero OwnerCount has multiple directory "
                        "pages",
                    },
                },
                [&setupTest, this](Account const& a1, Account const& a2, ApplyContext& ac) {
                    auto test = setupTest(a1, a2, ac);
                    if (!test || !test->first || !test->second)
                        return false;

                    auto const slePseudo = test->first;
                    auto const sleDir = test->second;
                    auto const describe = describeOwnerDir(slePseudo->at(sfAccount));

                    BEAST_EXPECT(
                        ::xrpl::directory::insertPage(
                            ac.view(),
                            0,
                            sleDir,
                            0,
                            sleDir,
                            slePseudo->key(),
                            keylet::page(sleDir->key(), 0),
                            describe) == 1);

                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            doInvariantCheck(
                {
                    {
                        "Loan Broker with zero OwnerCount has multiple indexes in "
                        "the Directory root",
                    },
                },
                [&setupTest](Account const& a1, Account const& a2, ApplyContext& ac) {
                    auto test = setupTest(a1, a2, ac);
                    if (!test || !test->first || !test->second)
                        return false;

                    auto const slePseudo = test->first;
                    auto const sleDir = test->second;
                    auto indexes = sleDir->getFieldV256(sfIndexes);

                    // Put some extra garbage into the directory
                    for (auto const& key : {slePseudo->key(), sleDir->key()})
                    {
                        ::xrpl::directory::insertKey(ac.view(), sleDir, 0, false, indexes, key);
                    }

                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            doInvariantCheck(
                {{"Loan Broker directory corrupt"}},
                [&setupTest](Account const& a1, Account const& a2, ApplyContext& ac) {
                    auto test = setupTest(a1, a2, ac);
                    if (!test || !test->first || !test->second)
                        return false;

                    auto const slePseudo = test->first;
                    auto const sleDir = test->second;
                    auto const describe = describeOwnerDir(slePseudo->at(sfAccount));
                    // Empty vector will overwrite the existing entry for the
                    // holding, if any, avoiding the "has multiple indexes"
                    // failure.
                    STVector256 indexes;

                    // Put one meaningless key into the directory
                    auto const key = keylet::account(Account("random").id()).key;
                    ::xrpl::directory::insertKey(ac.view(), sleDir, 0, false, indexes, key);

                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            doInvariantCheck(
                {
                    {
                        "Loan Broker with zero OwnerCount has an unexpected entry in "
                        "the directory",
                    },
                },
                [&setupTest](Account const& a1, Account const& a2, ApplyContext& ac) {
                    auto test = setupTest(a1, a2, ac);
                    if (!test || !test->first || !test->second)
                        return false;

                    auto const slePseudo = test->first;
                    auto const sleDir = test->second;
                    // Empty vector will overwrite the existing entry for the
                    // holding, if any, avoiding the "has multiple indexes"
                    // failure.
                    STVector256 indexes;

                    ::xrpl::directory::insertKey(
                        ac.view(), sleDir, 0, false, indexes, slePseudo->key());

                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            doInvariantCheck(
                {{"Loan Broker sequence number decreased"}},
                [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                    if (loanBrokerKeylet.type != ltLOAN_BROKER)
                        return false;
                    auto const sleBroker = ac.view().peek(loanBrokerKeylet);
                    if (!sleBroker)
                        return false;
                    if (!BEAST_EXPECT(sleBroker->at(sfLoanSequence) > 0))
                        return false;
                    // Need to touch sleBroker so that it is included in the
                    // modified entries for the invariant to find
                    ac.view().update(sleBroker);

                    sleBroker->at(sfLoanSequence) -= 1;

                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            // Test: cover available less than pseudo-account asset balance
            {
                Keylet brokerKeylet = keylet::amendments();
                Preclose const createBrokerWithCover =
                    [&, this](Account const& alice, Account const& issuer, Env& env) {
                        auto const asset = setupAsset(alice, issuer, env);
                        brokerKeylet = this->createLoanBroker(alice, env, asset);
                        if (!BEAST_EXPECT(env.le(brokerKeylet)))
                            return false;
                        env(loan_broker::coverDeposit(alice, brokerKeylet.key, asset(10)));
                        env.close();
                        return BEAST_EXPECT(env.le(brokerKeylet));
                    };

                doInvariantCheck(
                    {{"Loan Broker cover available is less than pseudo-account asset balance"}},
                    [&](Account const&, Account const&, ApplyContext& ac) {
                        auto const sle = ac.view().peek(brokerKeylet);
                        if (!BEAST_EXPECT(sle))
                            return false;
                        // Pseudo-account holds 10 units, set cover to 5
                        sle->at(sfCoverAvailable) = Number(5);
                        ac.view().update(sle);
                        return true;
                    },
                    XRPAmount{},
                    STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                    {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                    createBrokerWithCover);
            }

            // Test: cover available greater than pseudo-account asset balance
            // (requires fixCleanup3_1_3)
            doInvariantCheck(
                {{"Loan Broker cover available is greater than pseudo-account asset balance"}},
                [&](Account const&, Account const&, ApplyContext& ac) {
                    auto const sle = ac.view().peek(loanBrokerKeylet);
                    if (!BEAST_EXPECT(sle))
                        return false;
                    // Pseudo-account has no cover deposited; set cover
                    // higher than any incidental balance
                    sle->at(sfCoverAvailable) = Number(1'000'000);
                    ac.view().update(sle);
                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            doInvariantCheck(
                {{"DomainID is set on public Loan Broker"}},
                [&](Account const&, Account const&, ApplyContext& ac) {
                    if (loanBrokerKeylet.type != ltLOAN_BROKER)
                        return false;
                    auto const sleBroker = ac.view().peek(loanBrokerKeylet);
                    if (!sleBroker)
                        return false;
                    // Set DomainID without lsfLoanBrokerPrivate flag
                    sleBroker->clearFlag(lsfLoanBrokerPrivate);
                    sleBroker->at(sfDomainID) = uint256(42);
                    ac.view().update(sleBroker);
                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            doInvariantCheck(
                {{"Loan Broker DomainID is zero"}},
                [&](Account const&, Account const&, ApplyContext& ac) {
                    if (loanBrokerKeylet.type != ltLOAN_BROKER)
                        return false;
                    auto const sleBroker = ac.view().peek(loanBrokerKeylet);
                    if (!sleBroker)
                        return false;
                    // Private broker with a zero DomainID
                    sleBroker->setFlag(lsfLoanBrokerPrivate);
                    sleBroker->at(sfDomainID) = uint256{};
                    ac.view().update(sleBroker);
                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            // Use the highest bit, which is the least likely to be given to a
            // LoanBroker flag in future
            std::uint32_t constexpr unknownFlag = 0x80000000;

            doInvariantCheck(
                {{"Loan Broker contains an unknown flag"}},
                [&](Account const&, Account const&, ApplyContext& ac) {
                    if (loanBrokerKeylet.type != ltLOAN_BROKER)
                        return false;
                    auto const sleBroker = ac.view().peek(loanBrokerKeylet);
                    if (!sleBroker)
                        return false;
                    // Public broker with an unknown flag
                    sleBroker->setFlag(unknownFlag);
                    ac.view().update(sleBroker);
                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            doInvariantCheck(
                {{"Loan Broker contains an unknown flag"}},
                [&](Account const&, Account const&, ApplyContext& ac) {
                    if (loanBrokerKeylet.type != ltLOAN_BROKER)
                        return false;
                    auto const sleBroker = ac.view().peek(loanBrokerKeylet);
                    if (!sleBroker)
                        return false;
                    // Private broker with a valid DomainID and an unknown flag
                    sleBroker->setFlag(lsfLoanBrokerPrivate | unknownFlag);
                    sleBroker->at(sfDomainID) = uint256(42);
                    ac.view().update(sleBroker);
                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_SET, [](STObject& tx) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);

            // Deleting the IOU holding while leaving the broker unchanged must
            // still expose CoverAvailable exceeding the now-zero balance: the
            // broker is discovered through the deleted trust line. XRP has no
            // holding SLE, while deleting an MPToken triggers other invariants,
            // so IOU isolates this check. Verify that fixCleanup3_1_3 gates it
            // by expecting failure only when the amendment is enabled.
            if (assetType == Asset::IOU)
            {
                Keylet brokerKeylet = keylet::amendments();
                Preclose const createBrokerWithCover =
                    [&, this](Account const& alice, Account const& issuer, Env& env) {
                        auto const asset = setupAsset(alice, issuer, env);
                        brokerKeylet = this->createLoanBroker(alice, env, asset);
                        if (!BEAST_EXPECT(env.le(brokerKeylet)))
                            return false;
                        env(loan_broker::coverDeposit(alice, brokerKeylet.key, asset(10)));
                        env.close();
                        return BEAST_EXPECT(env.le(brokerKeylet));
                    };

                Precheck const deleteHolding =
                    [&](Account const&, Account const&, ApplyContext& ac) {
                        if (brokerKeylet.type != ltLOAN_BROKER)
                            return false;
                        // Read (don't touch) the broker so it is only found via
                        // the deleted holding, not as a modified entry.
                        auto const sleBroker = ac.view().read(brokerKeylet);
                        if (!BEAST_EXPECT(sleBroker))
                            return false;
                        auto const pseudoAccountID = sleBroker->at(sfAccount);

                        // Erase every holding in the pseudo-account directory
                        // and the directory root itself, mirroring a bug that
                        // removed the cover holding without zeroing
                        // CoverAvailable. Removing the root also keeps the
                        // zero-OwnerCount directory check from firing first.
                        auto const sleDir = ac.view().peek(keylet::ownerDir(pseudoAccountID));
                        if (!BEAST_EXPECT(sleDir))
                            return false;
                        for (auto const& index : sleDir->getFieldV256(sfIndexes))
                        {
                            if (auto const holding = ac.view().peek(keylet::unchecked(index)))
                            {
                                ac.view().erase(holding);
                            }
                        }
                        ac.view().erase(sleDir);
                        return true;
                    };

                // With fixCleanup3_1_3: the invariant fires.
                doInvariantCheck(
                    makeEnv(all_),
                    {{"Loan Broker cover available is greater than pseudo-account asset balance"}},
                    deleteHolding,
                    XRPAmount{},
                    STTx{ttACCOUNT_SET, [](STObject&) {}},
                    {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                    createBrokerWithCover);

                // Without fixCleanup3_1_3: the same state is silently accepted.
                doInvariantCheck(
                    makeEnv(all_ - fixCleanup3_1_3),
                    {},
                    deleteHolding,
                    XRPAmount{},
                    STTx{ttACCOUNT_SET, [](STObject&) {}},
                    {tesSUCCESS, tesSUCCESS},
                    createBrokerWithCover);
            }

            // A LoanBroker may only be removed by ttLOAN_BROKER_DELETE. Erase
            // the broker in the apply view under a non-delete tx type and
            // expect the deletion-tx invariant to fire.
            doInvariantCheck(
                {{"Loan Broker deleted by a transaction other than LoanBrokerDelete"}},
                [&](Account const&, Account const&, ApplyContext& ac) {
                    if (loanBrokerKeylet.type != ltLOAN_BROKER)
                        return false;
                    auto const sleBroker = ac.view().peek(loanBrokerKeylet);
                    if (!BEAST_EXPECT(sleBroker))
                        return false;
                    ac.view().erase(sleBroker);
                    return true;
                },
                XRPAmount{},
                STTx{ttACCOUNT_SET, [](STObject&) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createLoanBroker);
        }

        // A LoanBrokerDelete must not remove a broker whose pre-transaction
        // DebtTotal is non-zero. visitEntry captures `before` from the parent
        // view, so the DebtTotal must be seeded in the OpenView before the
        // ApplyContext is constructed; a Precheck modification would only
        // land in the applyView (visible as `after`) and would leave `before`
        // at the createLoanBroker-produced zero.
        {
            Env env{*this};
            Account const a1{"A1"};
            Account const a2{"A2"};
            env.fund(XRP(1000), a1, a2);
            env.close();

            PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
            auto const brokerKeylet = createLoanBroker(a1, env, xrpAsset);
            if (!BEAST_EXPECT(env.le(brokerKeylet)))
                return;
            env.close();

            OpenView ov{*env.current()};

            // Seed a non-zero DebtTotal in the base view so `before` at
            // visitEntry time reports it.
            {
                auto const sleBrokerRead = ov.read(brokerKeylet);
                if (!BEAST_EXPECT(sleBrokerRead))
                    return;
                auto const sleBroker = std::make_shared<SLE>(*sleBrokerRead);
                sleBroker->at(sfDebtTotal) = Number(1);
                ov.rawReplace(sleBroker);
            }

            STTx const tx{ttLOAN_BROKER_DELETE, [](STObject&) {}};
            test::StreamSink sink{beast::Severity::Warning};
            beast::Journal const jlog{sink};
            ApplyContext ac{
                env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
            CurrentTransactionRulesGuard const rulesGuard(ov.rules());

            auto const sleBroker = ac.view().peek(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
                return;
            ac.view().erase(sleBroker);

            auto transactor = makeTransactor(ac);
            if (!BEAST_EXPECT(transactor))
                return;
            TER const result = transactor->checkInvariants(
                tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
            BEAST_EXPECT(result == tecINVARIANT_FAILED);
            BEAST_EXPECT(
                sink.messages().str().contains("Loan Broker deleted with non-zero debt total"));
        }

        // Residual DebtTotal dust that rounds to zero at the vault asset's
        // scale must not trip the invariant: LoanBrokerDelete::preclaim
        // deliberately permits it, so the invariant must not be stricter.
        // Other invariants may still object to a hand-erased broker, so only
        // the absence of the DebtTotal complaint is asserted.
        {
            Env env{*this};
            Account const a1{"A1"};
            Account const a2{"A2"};
            env.fund(XRP(1000), a1, a2);
            env.close();

            PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
            auto const brokerKeylet = createLoanBroker(a1, env, xrpAsset);
            if (!BEAST_EXPECT(env.le(brokerKeylet)))
                return;
            env.close();

            OpenView ov{*env.current()};

            // A thousandth of a drop: non-zero, but zero once quantized to XRP.
            {
                auto const sleBrokerRead = ov.read(brokerKeylet);
                if (!BEAST_EXPECT(sleBrokerRead))
                    return;
                auto const sleBroker = std::make_shared<SLE>(*sleBrokerRead);
                sleBroker->at(sfDebtTotal) = Number(1, -3);
                ov.rawReplace(sleBroker);
            }

            STTx const tx{ttLOAN_BROKER_DELETE, [](STObject&) {}};
            test::StreamSink sink{beast::Severity::Warning};
            beast::Journal const jlog{sink};
            ApplyContext ac{
                env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
            CurrentTransactionRulesGuard const rulesGuard(ov.rules());

            auto const sleBroker = ac.view().peek(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
                return;
            ac.view().erase(sleBroker);

            auto transactor = makeTransactor(ac);
            if (!BEAST_EXPECT(transactor))
                return;
            [[maybe_unused]] TER const result = transactor->checkInvariants(
                tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
            BEAST_EXPECT(
                !sink.messages().str().contains("Loan Broker deleted with non-zero debt total"));
        }

        // A LoanBrokerDelete must not remove a broker whose pre-transaction
        // OwnerCount is non-zero. DebtTotal is left at zero so the earlier
        // check passes and the OwnerCount check is what fires.
        {
            Env env{*this};
            Account const a1{"A1"};
            Account const a2{"A2"};
            env.fund(XRP(1000), a1, a2);
            env.close();

            PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
            auto const brokerKeylet = createLoanBroker(a1, env, xrpAsset);
            if (!BEAST_EXPECT(env.le(brokerKeylet)))
                return;
            env.close();

            OpenView ov{*env.current()};

            {
                auto const sleBrokerRead = ov.read(brokerKeylet);
                if (!BEAST_EXPECT(sleBrokerRead))
                    return;
                auto const sleBroker = std::make_shared<SLE>(*sleBrokerRead);
                sleBroker->at(sfOwnerCount) = 1;
                ov.rawReplace(sleBroker);
            }

            STTx const tx{ttLOAN_BROKER_DELETE, [](STObject&) {}};
            test::StreamSink sink{beast::Severity::Warning};
            beast::Journal const jlog{sink};
            ApplyContext ac{
                env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
            CurrentTransactionRulesGuard const rulesGuard(ov.rules());

            auto const sleBroker = ac.view().peek(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
                return;
            ac.view().erase(sleBroker);

            auto transactor = makeTransactor(ac);
            if (!BEAST_EXPECT(transactor))
                return;
            TER const result = transactor->checkInvariants(
                tesSUCCESS, XRPAmount{}, Transactor::InvariantScope::Full);
            BEAST_EXPECT(result == tecINVARIANT_FAILED);
            BEAST_EXPECT(
                sink.messages().str().contains("Loan Broker deleted with non-zero owner count"));
        }

        // Only one LoanBroker may be deleted per transaction. Create two
        // brokers under different owners, then erase both in the apply view
        // and expect the multi-deletion invariant to fire.
        {
            Keylet loanBrokerKeylet1 = keylet::amendments();
            Keylet loanBrokerKeylet2 = keylet::amendments();
            Preclose const createTwoBrokers = [&, this](
                                                  Account const& a1, Account const& a2, Env& env) {
                PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
                loanBrokerKeylet1 = this->createLoanBroker(a1, env, xrpAsset);
                loanBrokerKeylet2 = this->createLoanBroker(a2, env, xrpAsset);
                return BEAST_EXPECT(env.le(loanBrokerKeylet1) && env.le(loanBrokerKeylet2));
            };

            doInvariantCheck(
                {{"more than one Loan Broker deleted in a single transaction"}},
                [&](Account const&, Account const&, ApplyContext& ac) {
                    auto const sle1 = ac.view().peek(loanBrokerKeylet1);
                    auto const sle2 = ac.view().peek(loanBrokerKeylet2);
                    if (!BEAST_EXPECT(sle1 && sle2))
                        return false;
                    ac.view().erase(sle1);
                    ac.view().erase(sle2);
                    return true;
                },
                XRPAmount{},
                STTx{ttLOAN_BROKER_DELETE, [](STObject&) {}},
                {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
                createTwoBrokers);
        }
    }

    // Fabricate a credential with the given subject and link it into the
    // subject's owner directory, as a transactor bug bypassing the
    // CredentialCreate guard would.
    static bool
    pinCredential(AccountID const& subject, AccountID const& issuer, ApplyContext& ac)
    {
        Slice const credType{"pinned", 6};
        auto const cred = std::make_shared<SLE>(keylet::credential(subject, issuer, credType));
        cred->setAccountID(sfSubject, subject);
        cred->setAccountID(sfIssuer, issuer);
        cred->setFieldVL(sfCredentialType, credType);
        auto const page =
            ac.view().dirInsert(keylet::ownerDir(subject), cred->key(), describeOwnerDir(subject));
        if (!page)
            return false;
        cred->setFieldU64(sfSubjectNode, *page);
        ac.view().insert(cred);
        return true;
    }

    // Link an existing entry into the owner directory of `owner`, as a
    // transactor bug that attaches someone else's entry would.
    static bool
    linkEntry(AccountID const& owner, uint256 const& key, ApplyContext& ac)
    {
        return ac.view()
            .dirInsert(keylet::ownerDir(owner), key, describeOwnerDir(owner))
            .has_value();
    }

    // Pin an object to a pseudo-account. The invariant rejects it with
    // `message` only once fixCleanup3_5_0 is enabled.
    void
    checkPinned(
        FeatureBitset features,
        std::string const& message,
        Precheck const& pin,
        Preclose const& setup)
    {
        bool const enabled = features[fixCleanup3_5_0];
        TER const failed = enabled ? TER{tecINVARIANT_FAILED} : TER{tesSUCCESS};
        TER const retried = enabled ? TER{tefINVARIANT_FAILED} : TER{tesSUCCESS};
        doInvariantCheck(
            makeEnv(features),
            enabled ? std::vector<std::string>{message} : std::vector<std::string>{},
            pin,
            XRPAmount{},
            STTx{ttACCOUNT_SET, [](STObject&) {}},
            {failed, retried},
            setup);
    }

    // The pseudo-account of the vault the broker operates on.
    static std::optional<AccountID>
    brokerVaultPseudo(Keylet const& brokerKeylet, ApplyContext& ac)
    {
        auto const sleBroker = ac.view().read(brokerKeylet);
        if (!sleBroker)
            return std::nullopt;
        auto const sleVault = ac.view().read(keylet::vault(sleBroker->at(sfVaultID)));
        if (!sleVault)
            return std::nullopt;
        return sleVault->at(sfAccount);
    }

    static char const*
    cleanupLabel(FeatureBitset features)
    {
        return features[fixCleanup3_5_0] ? "post-Cleanup3.5" : "pre-Cleanup3.5";
    }

    void
    testVaultOwnership(FeatureBitset features)
    {
        using namespace jtx;

        std::optional<Keylet> vaultKeylet;
        Preclose const createVault = [&](Account const& a1, Account const&, Env& env) -> bool {
            Vault const vault{env};
            auto [tx, k] = vault.create({.owner = a1, .asset = xrpIssue()});
            env(tx);
            env.close();
            vaultKeylet = k;
            return true;
        };

        auto const vaultPseudo = [&](ApplyContext& ac) -> std::optional<AccountID> {
            if (!vaultKeylet)
                return std::nullopt;
            auto const sleVault = ac.view().read(*vaultKeylet);
            if (!sleVault)
                return std::nullopt;
            return sleVault->at(sfAccount);
        };

        testcase << "vault pseudo-account pinned by a credential, " << cleanupLabel(features);
        checkPinned(
            features,
            "may not own Credential",
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const pseudo = vaultPseudo(ac);
                return pseudo && pinCredential(*pseudo, a2.id(), ac);
            },
            createVault);

        testcase << "vault pseudo-account pinned by a check, " << cleanupLabel(features);
        vaultKeylet.reset();
        checkPinned(
            features,
            "may not own Check",
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const pseudo = vaultPseudo(ac);
                if (!pseudo)
                    return false;

                auto const sleAcct = ac.view().peek(keylet::account(a2.id()));
                if (!sleAcct)
                    return false;

                auto const check = std::make_shared<SLE>(
                    keylet::check(a2.id(), SeqProxy::rawSequence((*sleAcct)[sfSequence])));
                check->setAccountID(sfAccount, a2.id());
                check->setAccountID(sfDestination, *pseudo);
                auto const page = ac.view().dirInsert(
                    keylet::ownerDir(*pseudo), check->key(), describeOwnerDir(*pseudo));
                if (!page)
                    return false;
                check->setFieldU64(sfDestinationNode, *page);
                ac.view().insert(check);
                return true;
            },
            createVault);

        testcase << "vault pseudo-account links a missing object, " << cleanupLabel(features);
        vaultKeylet.reset();
        checkPinned(
            features,
            "owner directory links a missing object",
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const pseudo = vaultPseudo(ac);
                if (!pseudo)
                    return false;

                // Link a key with no ledger entry behind it.
                auto const missing = keylet::check(a2.id(), SeqProxy::rawSequence(0));
                return linkEntry(*pseudo, missing.key, ac);
            },
            createVault);

        testcase << "vault pseudo-account linked to an unrelated trust line, "
                 << cleanupLabel(features);
        vaultKeylet.reset();
        checkPinned(
            features,
            "may not own RippleState",
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const pseudo = vaultPseudo(ac);
                return pseudo && linkEntry(*pseudo, keylet::trustLine(a1, a2["EUR"]).key, ac);
            },
            [&](Account const& a1, Account const& a2, Env& env) -> bool {
                env(trust(a1, a2["EUR"](100)));
                return createVault(a1, a2, env);
            });

        testcase << "vault pseudo-account linked to another vault's loan broker, "
                 << cleanupLabel(features);
        std::optional<Keylet> broker;
        std::optional<Keylet> otherBroker;
        checkPinned(
            features,
            "may not own LoanBroker",
            [&](Account const&, Account const&, ApplyContext& ac) {
                if (!broker || !otherBroker)
                    return false;
                auto const pseudo = brokerVaultPseudo(*broker, ac);
                return pseudo && linkEntry(*pseudo, otherBroker->key, ac);
            },
            [&, this](Account const& a1, Account const&, Env& env) -> bool {
                PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
                broker = createLoanBroker(a1, env, xrpAsset);
                otherBroker = createLoanBroker(a1, env, xrpAsset);
                return BEAST_EXPECT(env.le(*broker) && env.le(*otherBroker));
            });
    }

    void
    testLoanBrokerOwnership(FeatureBitset features)
    {
        using namespace jtx;

        testcase << "loan broker pseudo-account pinned by a credential, " << cleanupLabel(features);
        std::optional<Keylet> brokerKeylet;
        checkPinned(
            features,
            "may not own Credential",
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                if (!brokerKeylet)
                    return false;
                auto const sleBroker = ac.view().read(*brokerKeylet);
                if (!sleBroker)
                    return false;
                AccountID const pseudo = sleBroker->at(sfAccount);
                return pinCredential(pseudo, a2.id(), ac);
            },
            [&, this](Account const& a1, Account const&, Env& env) -> bool {
                PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
                brokerKeylet = createLoanBroker(a1, env, xrpAsset);
                return brokerKeylet.has_value();
            });

        testcase << "loan broker pseudo-account linked to another broker's loan, "
                 << cleanupLabel(features);
        std::optional<Keylet> otherLoan;
        checkPinned(
            features,
            "may not own Loan",
            [&](Account const&, Account const&, ApplyContext& ac) {
                if (!brokerKeylet || !otherLoan)
                    return false;
                auto const sleBroker = ac.view().read(*brokerKeylet);
                return sleBroker && linkEntry(sleBroker->at(sfAccount), otherLoan->key, ac);
            },
            [&, this](Account const& a1, Account const& a2, Env& env) -> bool {
                PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
                brokerKeylet = createLoanBroker(a1, env, xrpAsset);
                otherLoan = createLoan(a1, a2, env, createLoanBroker(a1, env, xrpAsset));
                return otherLoan.has_value();
            });
    }

    // Fund the broker's vault and have `borrower` take a loan from it.
    std::optional<Keylet>
    createLoan(
        jtx::Account const& lender,
        jtx::Account const& borrower,
        jtx::Env& env,
        Keylet const& brokerKeylet)
    {
        using namespace jtx;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        auto const sleBroker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(sleBroker))
            return std::nullopt;
        Vault const vault{env};
        env(vault.deposit(
            {.depositor = lender, .id = sleBroker->at(sfVaultID), .amount = xrpAsset(100)}));
        env.close(std::chrono::seconds{61});

        auto const loanKeylet =
            keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(sleBroker->at(sfLoanSequence)));
        env(loan::set(borrower, brokerKeylet.key, xrpAsset(50).value()),
            loan::kCounterparty(lender),
            Sig(sfCounterpartySignature, lender),
            loan::kPaymentInterval(60),
            loan::kPaymentTotal(1),
            Fee(env.current()->fees().base * 2));
        env.close();
        if (!BEAST_EXPECT(env.le(loanKeylet)))
            return std::nullopt;
        return loanKeylet;
    }

    void
    testAMMOwnership(FeatureBitset features)
    {
        using namespace jtx;

        testcase << "AMM pseudo-account pinned by a credential, " << cleanupLabel(features);
        std::optional<AccountID> ammAccount;
        checkPinned(
            features,
            "may not own Credential",
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                return ammAccount && pinCredential(*ammAccount, a2.id(), ac);
            },
            [&](Account const& a1, Account const&, Env& env) -> bool {
                AMM const amm(env, a1, XRP(100), a1["USD"](100));
                ammAccount = amm.ammAccount();
                return true;
            });

        testcase << "AMM pseudo-account linked to an unrelated trust line, "
                 << cleanupLabel(features);
        ammAccount.reset();
        checkPinned(
            features,
            "may not own RippleState",
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                return ammAccount &&
                    linkEntry(*ammAccount, keylet::trustLine(a2, a1["EUR"]).key, ac);
            },
            [&](Account const& a1, Account const& a2, Env& env) -> bool {
                env(trust(a2, a1["EUR"](100)));
                AMM const amm(env, a1, XRP(100), a1["USD"](100));
                ammAccount = amm.ammAccount();
                return true;
            });

        testcase << "AMM pseudo-account linked to its own trust line in another currency, "
                 << cleanupLabel(features);
        ammAccount.reset();
        checkPinned(
            features,
            "may not own RippleState",
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                if (!ammAccount)
                    return false;
                // A EUR trust line between the AMM's pseudo-account and the issuer is neither an
                // AMM asset nor its LP token.
                Currency const eur = a1["EUR"].currency;
                AccountID const low = std::min(*ammAccount, a1.id());
                AccountID const high = std::max(*ammAccount, a1.id());
                auto const line = std::make_shared<SLE>(keylet::trustLine(low, high, eur));
                line->setFieldAmount(sfBalance, STAmount{Issue{eur, noAccount()}});
                line->setFieldAmount(sfLowLimit, STAmount{Issue{eur, low}});
                line->setFieldAmount(sfHighLimit, STAmount{Issue{eur, high}});
                ac.view().insert(line);
                return linkEntry(*ammAccount, line->key(), ac);
            },
            [&](Account const& a1, Account const&, Env& env) -> bool {
                AMM const amm(env, a1, XRP(100), a1["USD"](100));
                ammAccount = amm.ammAccount();
                return true;
            });

        // Each check below creates an AMM pool; the checked transaction writes
        // the entries `make` returns and links the last of them into the pool's
        // pseudo-account directory.
        std::optional<UInt256> ammID;
        auto const pinToAMM =
            [&](std::string const& message,
                std::function<std::vector<SLE::pointer>(UInt256 const&, AccountID const&)> const&
                    make) {
                ammAccount.reset();
                ammID.reset();
                checkPinned(
                    features,
                    message,
                    [&](Account const&, Account const&, ApplyContext& ac) {
                        if (!ammAccount || !ammID)
                            return false;
                        auto const sles = make(*ammID, *ammAccount);
                        for (auto const& sle : sles)
                            ac.view().insert(sle);
                        return linkEntry(*ammAccount, sles.back()->key(), ac);
                    },
                    [&](Account const& a1, Account const&, Env& env) -> bool {
                        AMM const amm(env, a1, XRP(100), a1["USD"](100));
                        ammAccount = amm.ammAccount();
                        ammID = amm.ammID();
                        return true;
                    });
            };

        // A bin of the pool `ammID`.
        auto const makeBin = [](UInt256 const& pool, std::optional<MPTID> const& issuance) {
            auto const bin = std::make_shared<SLE>(keylet::ammBin(pool, 0));
            bin->setFieldH256(sfAMMID, pool);
            if (issuance)
                bin->setFieldH192(sfMPTokenIssuanceID, *issuance);
            return bin;
        };

        // An MPT issuance by `issuer` at `sequence`.
        auto const makeIssuance = [](std::uint32_t sequence, AccountID const& issuer) {
            auto const issuance =
                std::make_shared<SLE>(keylet::mptokenIssuance(makeMptID(sequence, issuer)));
            issuance->setAccountID(sfIssuer, issuer);
            issuance->setFieldU32(sfSequence, sequence);
            return issuance;
        };

        // The issuance sequence the bin at ID 0 is given.
        auto const binZeroSequence = static_cast<std::uint32_t>(-minBinID) + 1;

        testcase << "AMM pseudo-account linked to another pool's bin, " << cleanupLabel(features);
        pinToAMM("may not own AMMBin", [&](UInt256 const&, AccountID const&) {
            UInt256 otherAMM;
            otherAMM.data()[0] = 7;
            return std::vector<SLE::pointer>{makeBin(otherAMM, std::nullopt)};
        });

        // An AccountSet that creates an MPT issuance also fails the MPT
        // issuance invariant, so these run only where the ownership check does.
        if (!features[fixCleanup3_5_0])
            return;

        testcase << "AMM pseudo-account issuance outside the bin range, " << cleanupLabel(features);
        pinToAMM("may not own MPTokenIssuance", [&](UInt256 const&, AccountID const& account) {
            return std::vector<SLE::pointer>{makeIssuance(0, account)};
        });

        testcase << "AMM pseudo-account issuance with no bin, " << cleanupLabel(features);
        pinToAMM("may not own MPTokenIssuance", [&](UInt256 const&, AccountID const& account) {
            return std::vector<SLE::pointer>{makeIssuance(binZeroSequence, account)};
        });

        testcase << "AMM pseudo-account issuance its bin does not name, " << cleanupLabel(features);
        pinToAMM("may not own MPTokenIssuance", [&](UInt256 const& pool, AccountID const& account) {
            return std::vector<SLE::pointer>{
                makeBin(pool, makeMptID(1, account)),
                makeIssuance(binZeroSequence, account),
            };
        });

        testcase << "AMM pseudo-account issuance its bin names without an ID, "
                 << cleanupLabel(features);
        pinToAMM("may not own MPTokenIssuance", [&](UInt256 const& pool, AccountID const& account) {
            return std::vector<SLE::pointer>{
                makeBin(pool, std::nullopt),
                makeIssuance(binZeroSequence, account),
            };
        });
    }

    // Real transactions link only entries that belong to the pseudo-account,
    // so the ownership check lets every one of them through.
    void
    testOwnEntriesAllowed()
    {
        using namespace jtx;

        testcase << "pseudo-accounts own their own entries, post-Cleanup3.5";
        Env env{*this, all_};
        Account const owner{"owner"};
        Account const borrower{"borrower"};
        Account const issuer{"issuer"};
        env.fund(XRP(100'000), owner, borrower, issuer);
        env.close();

        // Vault and broker holdings of an IOU and of an MPT, the broker in
        // its vault's directory, and the cover the broker holds.
        PrettyAsset const iou = issuer["IOU"];
        env(trust(owner, iou(1'000)));
        env(pay(issuer, owner, iou(1'000)));
        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
        PrettyAsset const mpt = mptt.issuanceID();
        mptt.authorize({.account = owner});
        env(pay(issuer, owner, mpt(1'000)));
        env.close();
        for (auto const& asset : {iou, mpt})
        {
            auto const broker = createLoanBroker(owner, env, asset);
            env(loan_broker::coverDeposit(owner, broker.key, asset(10)));
            env.close();
        }

        // A loan in its broker's directory.
        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BEAST_EXPECT(createLoan(owner, borrower, env, createLoanBroker(owner, env, xrpAsset)));

        // The AMM entry, the pool holdings and the LP token trust lines.
        AMM amm(env, issuer, XRP(100), iou(100));
        amm.deposit(owner, iou(10));
    }

    void
    run() override
    {
        testValidPseudoAccounts();
        testValidLoanBroker();
        testVaultOwnership(all_);
        testVaultOwnership(all_ - fixCleanup3_5_0);
        testLoanBrokerOwnership(all_);
        testLoanBrokerOwnership(all_ - fixCleanup3_5_0);
        testAMMOwnership(all_);
        testAMMOwnership(all_ - fixCleanup3_5_0);
        testOwnEntriesAllowed();
    }
};

BEAST_DEFINE_TESTSUITE(InvariantsPseudoAccount, app, xrpl);

}  // namespace xrpl::test
