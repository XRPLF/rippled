#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/app/vault/VaultTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/escrow.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/tags.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/Sandbox.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace xrpl {

class VaultShares_test : public VaultTestBase
{
private:
    struct ShareVault
    {
        test::jtx::Account issuer;
        test::jtx::Account depositor;
        test::jtx::Account bob;
        Keylet vaultKeylet;
        MPTID shareID;
    };

    void
    testNonTransferableShares()
    {
        using namespace test::jtx;

        Env env{*this, testableAmendments()};
        Account const issuer{"issuer"};
        Account const owner{"owner"};
        Account const depositor{"depositor"};
        env.fund(XRP(1000), issuer, owner, depositor);
        env.close();

        Vault const vault{env};
        PrettyAsset const asset = issuer["IOU"];
        env.trust(asset(1000), owner);
        env(pay(issuer, owner, asset(100)));
        env.trust(asset(1000), depositor);
        env(pay(issuer, depositor, asset(100)));
        env.close();

        auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
        tx[sfFlags] = tfVaultShareNonTransferable;
        env(tx);
        env.close();

        {
            testcase("nontransferable deposits");
            auto const tx1 =
                vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(40)});
            env(tx1);

            auto const tx2 =
                vault.deposit({.depositor = owner, .id = keylet.key, .amount = asset(60)});
            env(tx2);
            env.close();
        }

        auto const vaultAccount =  //
            [&env, key = keylet.key, this] -> AccountID {
            auto jvVault = env.rpc("vault_info", strHex(key));

            BEAST_EXPECT(jvVault[jss::result][jss::vault][sfAssetsTotal] == "100");
            BEAST_EXPECT(
                jvVault[jss::result][jss::vault][jss::shares][sfOutstandingAmount] == "100000000");

            // Vault pseudo-account
            return parseBase58<AccountID>(jvVault[jss::result][jss::vault][jss::Account].asString())
                .value();
        }();

        auto const mptId = makeMptID(1, vaultAccount);
        Asset const shares = mptId;

        {
            testcase("nontransferable shares cannot be moved");
            env(pay(owner, depositor, shares(10)), Ter{tecNO_AUTH});
            env(pay(depositor, owner, shares(10)), Ter{tecNO_AUTH});
        }

        {
            testcase("nontransferable shares can be used to withdraw");
            auto const tx1 =
                vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(20)});
            env(tx1);

            auto const tx2 =
                vault.withdraw({.depositor = owner, .id = keylet.key, .amount = asset(30)});
            env(tx2);
            env.close();
        }

        {
            testcase("nontransferable shares balance check");
            auto jvVault = env.rpc("vault_info", strHex(keylet.key));
            BEAST_EXPECT(jvVault[jss::result][jss::vault][sfAssetsTotal] == "50");
            BEAST_EXPECT(
                jvVault[jss::result][jss::vault][jss::shares][sfOutstandingAmount] == "50000000");
        }

        {
            testcase("nontransferable shares withdraw rest");
            auto const tx1 =
                vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(20)});
            env(tx1);

            auto const tx2 =
                vault.withdraw({.depositor = owner, .id = keylet.key, .amount = asset(30)});
            env(tx2);
            env.close();
        }

        {
            testcase("nontransferable shares delete empty vault");
            auto const tx = vault.del({.owner = owner, .id = keylet.key});
            env(tx);
            BEAST_EXPECT(!env.le(keylet));
        }
    }

    void
    testFailedPseudoAccount()
    {
        using namespace test::jtx;

        testcase("fail pseudo-account allocation");
        Env env{*this, testableAmendments()};
        Account const owner{"owner"};
        Vault const vault{env};
        env.fund(XRP(1000), owner);

        auto const keylet = keylet::vault(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
        for (int i = 0; i < 256; ++i)
        {
            AccountID const accountId = xrpl::pseudoAccountAddress(*env.current(), keylet.key);

            env(pay(env.master.id(), accountId, XRP(1000)),
                Seq(kAutofill),
                Fee(kAutofill),
                Sig(kAutofill));
        }

        auto [tx, keylet1] = vault.create({.owner = owner, .asset = xrpIssue()});
        BEAST_EXPECT(keylet.key == keylet1.key);
        env(tx, Ter{terADDRESS_COLLISION});
    }

    // Reads a field of an MPToken or MPTokenIssuance, as zero when the object or field is absent.
    static std::uint64_t
    mptField(test::jtx::Env& env, Keylet const& keylet, SF_UINT64 const& field)
    {
        auto const sle = env.le(keylet);
        return sle ? (*sle)[~field].value_or(0) : 0;
    }

    // Creates a vault for an escrowable, clawable MPT, has the depositor deposit 1000 into it and
    // authorizes bob to hold its shares.
    std::optional<ShareVault>
    createShareVault(test::jtx::Env& env)
    {
        using namespace test::jtx;

        Account const issuer{"issuer"};
        Account const owner{"owner"};
        Account const depositor{"depositor"};
        Account const bob{"bob"};

        env.fund(XRP(100000), issuer, owner, depositor, bob);
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock | tfMPTCanEscrow | tfMPTCanClawback});
        PrettyAsset const asset = mptt.issuanceID();
        mptt.authorize({.account = owner});
        mptt.authorize({.account = depositor});
        env(pay(issuer, depositor, asset(1000)));
        env.close();

        Vault const vault{env};
        auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
        env(tx);
        env.close();
        env(vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(1000)}));
        env.close();

        auto const vaultSle = env.le(keylet);
        if (!BEAST_EXPECT(vaultSle))
            return std::nullopt;
        MPTID const shareID = vaultSle->at(sfShareMPTID);

        env(MPTTester::authorizeJV({.account = bob, .id = shareID}));
        env.close();
        return ShareVault{
            .issuer = issuer,
            .depositor = depositor,
            .bob = bob,
            .vaultKeylet = keylet,
            .shareID = shareID,
        };
    }

    void
    testSharesNotEscrowable()
    {
        using namespace test::jtx;
        using namespace std::literals;

        testcase("vault shares escrow: vault created with fixLendingProtocolV1_2");
        Env env{*this, testableAmendments()};
        auto const baseFee = env.current()->fees().base;

        auto const sv = createShareVault(env);
        if (!sv)
            return;
        auto const& depositor = sv->depositor;
        auto const& bob = sv->bob;
        auto const issuanceKeylet = keylet::mptokenIssuance(sv->shareID);
        auto const holdingKeylet = keylet::mptoken(sv->shareID, depositor);

        auto const sleIssuance = env.le(issuanceKeylet);
        if (!BEAST_EXPECT(sleIssuance))
            return;
        BEAST_EXPECT(!sleIssuance->isFlag(lsfMPTCanEscrow));
        BEAST_EXPECT(sleIssuance->isFlag(lsfMPTCanTrade));
        BEAST_EXPECT(sleIssuance->isFlag(lsfMPTCanTransfer));

        auto const held = mptField(env, holdingKeylet, sfMPTAmount);
        BEAST_EXPECT(held > 0);
        env(escrow::create(depositor, bob, STAmount{MPTIssue{sv->shareID}, held / 2}),
            escrow::kCondition(escrow::kCb1),
            escrow::kFinishTime(env.now() + 1s),
            Fee(baseFee * 150),
            Ter(tecNO_PERMISSION));
        env.close();

        BEAST_EXPECT(mptField(env, holdingKeylet, sfMPTAmount) == held);
        BEAST_EXPECT(mptField(env, holdingKeylet, sfLockedAmount) == 0);
    }

    // A vault created before fixLendingProtocolV1_2 keeps lsfMPTCanEscrow on its shares. Its shares
    // can be escrowed only before the fix; escrows made then can still be finished or cancelled
    // after it, and VaultClawback then reaches all the shares again.
    void
    testSharesEscrowedBeforeFix()
    {
        using namespace test::jtx;
        using namespace std::literals;

        testcase("vault shares escrow: vault created before fixLendingProtocolV1_2");
        Env env{*this, testableAmendments() - fixLendingProtocolV1_2};
        auto const baseFee = env.current()->fees().base;

        auto const sv = createShareVault(env);
        if (!sv)
            return;
        auto const& [issuer, depositor, bob, vaultKeylet, shareID] = *sv;
        MPTIssue const shareIssue{shareID};
        auto const issuanceKeylet = keylet::mptokenIssuance(shareID);
        auto const holdingKeylet = keylet::mptoken(shareID, depositor);
        auto const bobKeylet = keylet::mptoken(shareID, bob);

        if (auto const sleIssuance = env.le(issuanceKeylet); BEAST_EXPECT(sleIssuance))
            BEAST_EXPECT(sleIssuance->isFlag(lsfMPTCanEscrow));

        auto const held = mptField(env, holdingKeylet, sfMPTAmount);
        auto const outstanding = mptField(env, issuanceKeylet, sfOutstandingAmount);
        std::uint64_t const finished = 300;
        std::uint64_t const cancelled = 200;

        auto const finishSeq = env.seq(depositor);
        env(escrow::create(depositor, bob, STAmount{shareIssue, finished}),
            escrow::kCondition(escrow::kCb1),
            escrow::kFinishTime(env.now() + 1s),
            Fee(baseFee * 150));
        auto const cancelSeq = env.seq(depositor);
        env(escrow::create(depositor, bob, STAmount{shareIssue, cancelled}),
            escrow::kCondition(escrow::kCb1),
            escrow::kCancelTime(env.now() + 1s),
            Fee(baseFee * 150));
        env.close();

        auto const locked = finished + cancelled;
        BEAST_EXPECT(mptField(env, holdingKeylet, sfMPTAmount) == held - locked);
        BEAST_EXPECT(mptField(env, holdingKeylet, sfLockedAmount) == locked);
        BEAST_EXPECT(mptField(env, issuanceKeylet, sfLockedAmount) == locked);

        env.enableFeature(fixLendingProtocolV1_2);
        env.close();

        // The issuance keeps lsfMPTCanEscrow, but its issuer is a vault pseudo-account.
        if (auto const sleIssuance = env.le(issuanceKeylet); BEAST_EXPECT(sleIssuance))
            BEAST_EXPECT(sleIssuance->isFlag(lsfMPTCanEscrow));
        env(escrow::create(depositor, bob, STAmount{shareIssue, 100}),
            escrow::kCondition(escrow::kCb1),
            escrow::kFinishTime(env.now() + 1s),
            Fee(baseFee * 150),
            Ter(tecNO_PERMISSION));
        env.close();
        BEAST_EXPECT(mptField(env, holdingKeylet, sfLockedAmount) == locked);

        env(escrow::finish(bob, depositor, finishSeq),
            escrow::kCondition(escrow::kCb1),
            escrow::kFulfillment(escrow::kFb1),
            Fee(baseFee * 150));
        env(escrow::cancel(bob, depositor, cancelSeq));
        env.close();

        BEAST_EXPECT(!env.le(keylet::escrow(depositor.id(), SeqProxy::rawSequence(finishSeq))));
        BEAST_EXPECT(!env.le(keylet::escrow(depositor.id(), SeqProxy::rawSequence(cancelSeq))));
        BEAST_EXPECT(mptField(env, holdingKeylet, sfMPTAmount) == held - finished);
        BEAST_EXPECT(mptField(env, holdingKeylet, sfLockedAmount) == 0);
        BEAST_EXPECT(mptField(env, bobKeylet, sfMPTAmount) == finished);
        BEAST_EXPECT(mptField(env, issuanceKeylet, sfLockedAmount) == 0);
        BEAST_EXPECT(mptField(env, issuanceKeylet, sfOutstandingAmount) == outstanding);

        // Nothing is locked any more, so the asset issuer can claw back every share.
        Vault const vault{env};
        for (auto const& holder : {depositor, bob})
            env(vault.clawback({.issuer = issuer, .id = vaultKeylet.key, .holder = holder}));
        env.close();

        BEAST_EXPECT(mptField(env, holdingKeylet, sfMPTAmount) == 0);
        BEAST_EXPECT(mptField(env, bobKeylet, sfMPTAmount) == 0);
        BEAST_EXPECT(mptField(env, issuanceKeylet, sfOutstandingAmount) == 0);
        if (auto const sleVault = env.le(vaultKeylet); BEAST_EXPECT(sleVault))
            BEAST_EXPECT(sleVault->at(sfAssetsTotal) == 0);
    }

    void
    testRemoveEmptyHoldingLockedAmount()
    {
        testcase("removeEmptyHolding deletes MPToken with sfLockedAmount");
        using namespace test::jtx;
        using namespace std::literals;

        // Shares can be escrowed only on a vault created before fixLendingProtocolV1_2. When f has
        // the fix, it is enabled after the escrow.
        auto const amendments = testableAmendments();
        auto const runTest = [&](FeatureBitset f) {
            Env env{*this, withoutFixedPrecision(f)};
            auto const baseFee = env.current()->fees().base;

            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const depositor{"depositor"};
            Account const bob{"bob"};

            env.fund(XRP(100000), issuer, owner, depositor, bob);
            env.close();

            Vault const vault{env};

            // Create an MPT asset for the vault
            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});
            mptt.authorize({.account = depositor});
            env(pay(issuer, depositor, asset(1000)));
            env.close();

            // Create vault
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            auto const vaultSle = env.le(keylet);
            BEAST_EXPECT(vaultSle != nullptr);
            auto const shareMptID = vaultSle->at(sfShareMPTID);
            MPTIssue const shareIssue{shareMptID};

            // Depositor deposits 1000 asset units into vault, receiving shares
            env(vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(1000)}));
            env.close();

            // Check depositor has shares
            {
                auto const sleMpt = env.le(keylet::mptoken(shareMptID, depositor));
                BEAST_EXPECT(sleMpt != nullptr);
                BEAST_EXPECT(sleMpt->at(sfMPTAmount) == 1000);
            }

            // Escrow 500 of those shares
            env(escrow::create(depositor, bob, STAmount{shareIssue, 500}),
                escrow::kCondition(escrow::kCb1),
                escrow::kFinishTime(env.now() + 1s),
                Fee(baseFee * 150),
                Ter(tesSUCCESS));
            env.close();

            // Verify: sfMPTAmount=500, sfLockedAmount=500
            {
                auto const sleMpt = env.le(keylet::mptoken(shareMptID, depositor));
                BEAST_EXPECT(sleMpt != nullptr);
                BEAST_EXPECT(sleMpt->at(sfLockedAmount) == 500);
                BEAST_EXPECT(sleMpt->at(sfMPTAmount) == 500);
            }

            enableFixAfterCreate(env, f, keylet);

            // Withdraw remaining spendable shares — triggers removeEmptyHolding
            env(vault.withdraw({.depositor = depositor, .id = keylet.key, .amount = asset(500)}),
                Ter(tesSUCCESS));
            env.close();

            auto const sleMptAfter = env.le(keylet::mptoken(shareMptID, depositor));
            if (!f[fixCleanup3_1_3])
            {
                // Without the fix, removeEmptyHolding deletes the MPToken
                // even though sfLockedAmount > 0, leaving the escrow's locked
                // amount untracked.
                BEAST_EXPECT(sleMptAfter == nullptr);
            }
            else
            {
                // With the fix, MPToken must still exist with sfLockedAmount > 0
                // and sfMPTAmount == 0 (all spendable shares withdrawn).
                BEAST_EXPECT(sleMptAfter != nullptr);
                if (sleMptAfter)
                {
                    BEAST_EXPECT(sleMptAfter->at(sfLockedAmount) == 500);
                    BEAST_EXPECT(sleMptAfter->at(sfMPTAmount) == 0);
                }
            }
        };

        runTest(amendments - fixCleanup3_1_3 - fixLendingProtocolV1_2);
        runTest(amendments - fixLendingProtocolV1_2);
        runTest(amendments);
    }

    void
    testRemoveEmptyHoldingConfidentialBalances()
    {
        testcase("removeEmptyHolding keeps MPToken with confidential balances");
        using namespace test::jtx;

        Env env{*this, testableAmendments()};

        Account const issuer{"issuer"};
        Account const holder{"holder"};
        MPTTester mpt{env, issuer, {.holders = {holder}}};
        mpt.create({.authorize = MPTCreate::allHolders});

        auto const tokenKeylet = keylet::mptoken(mpt.issuanceID(), holder.id());
        auto const encryptedBalanceFields = {
            &sfConfidentialBalanceInbox,
            &sfConfidentialBalanceSpending,
            &sfIssuerEncryptedBalance,
            &sfAuditorEncryptedBalance,
        };

        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
            for (auto const field : encryptedBalanceFields)
            {
                Sandbox sb(&view, TapNone);
                auto const token = sb.peek(tokenKeylet);
                if (!BEAST_EXPECT(token))
                    return false;

                token->setFieldVL(*field, gMakeZeroBuffer(kEcGamalEncryptedTotalLength));
                sb.update(token);

                auto const dummyTx = *env.jt(noop(holder)).stx;
                BEAST_EXPECT(
                    removeEmptyHolding({sb, dummyTx}, holder.id(), MPTIssue(mpt.issuanceID()), j) ==
                    tecHAS_OBLIGATIONS);
                BEAST_EXPECT(sb.peek(tokenKeylet) != nullptr);
            }
            return true;
        });
    }

    void
    testReferenceHolding()
    {
        using namespace test::jtx;

        auto const readReferenceHolding = [&](Env const& env,
                                              Keylet const& vaultKeylet) -> std::optional<UInt256> {
            auto const sleVault = env.le(vaultKeylet);
            if (!sleVault)
                return std::nullopt;
            auto const sleIssuance = env.le(keylet::mptokenIssuance(sleVault->at(sfShareMPTID)));
            if (!sleIssuance || !sleIssuance->isFieldPresent(sfReferenceHolding))
                return std::nullopt;
            return sleIssuance->getFieldH256(sfReferenceHolding);
        };

        // Post-fixCleanup3_2_0: vault share carries sfReferenceHolding
        // pointing to the vault pseudo's MPToken (for MPT-backed vaults)
        // or RippleState (for IOU-backed vaults).
        {
            testcase("sfReferenceHolding: MPT-backed vault, post-amendment");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            env.fund(XRP(10'000), issuer, owner);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            auto const sleVault = env.le(keylet);
            BEAST_EXPECT(sleVault != nullptr);
            auto const pseudoId = sleVault->at(sfAccount);
            auto const expected = keylet::mptoken(mptt.issuanceID(), pseudoId).key;

            auto const stored = readReferenceHolding(env, keylet);
            BEAST_EXPECT(stored.has_value());
            BEAST_EXPECT(stored && *stored == expected);
            // The pointed-to MPToken must actually exist.
            BEAST_EXPECT(env.le(keylet::mptoken(mptt.issuanceID(), pseudoId)) != nullptr);
        }

        {
            testcase("sfReferenceHolding: IOU-backed vault, post-amendment");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            env.fund(XRP(10'000), issuer, owner);
            env(fset(issuer, asfDefaultRipple));
            env.close();

            PrettyAsset const asset = issuer["IOU"];
            env.trust(asset(1'000'000), owner);
            env.close();

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            auto const sleVault = env.le(keylet);
            BEAST_EXPECT(sleVault != nullptr);
            auto const pseudoId = sleVault->at(sfAccount);
            auto const expected = keylet::trustLine(pseudoId, asset.raw().get<Issue>()).key;

            auto const stored = readReferenceHolding(env, keylet);
            BEAST_EXPECT(stored.has_value());
            BEAST_EXPECT(stored && *stored == expected);
            // The pointed-to RippleState must actually exist.
            BEAST_EXPECT(env.le(keylet::trustLine(pseudoId, asset.raw().get<Issue>())) != nullptr);
        }

        // XRP-backed vaults leave the field absent: XRP has no separate
        // holding ledger entry and no transferability concept to inherit.
        {
            testcase("sfReferenceHolding: XRP-backed vault, field absent");
            Env env{*this, testableAmendments()};
            Account const owner{"owner"};
            env.fund(XRP(10'000), owner);
            env.close();

            PrettyAsset const asset{xrpIssue(), 1'000'000};
            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            BEAST_EXPECT(!readReferenceHolding(env, keylet).has_value());
        }

        // Pre-fixCleanup3_2_0: vault share has the field absent regardless
        // of underlying type.
        {
            testcase("sfReferenceHolding: vault share, pre-amendment");
            Env env{*this, testableAmendments() - fixCleanup3_2_0};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            env.fund(XRP(10'000), issuer, owner);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            BEAST_EXPECT(!readReferenceHolding(env, keylet).has_value());
        }

        // Plain MPTokenIssuanceCreate (not a vault share) must never
        // populate the field. Only the post-amendment case is
        // interesting; pre-amendment nothing writes the field at all.
        {
            testcase("sfReferenceHolding: plain MPT issuance never set");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            env.fund(XRP(10'000), issuer);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
            env.close();

            auto const sleIssuance = env.le(keylet::mptokenIssuance(mptt.issuanceID()));
            if (BEAST_EXPECT(sleIssuance))
                BEAST_EXPECT(!sleIssuance->isFieldPresent(sfReferenceHolding));
        }
    }

    // Probe every transactor surface that might delete the vault pseudo-
    // account's underlying holding (the MPToken or RippleState pointed to
    // by sfReferenceHolding). Each scenario asserts either that the
    // existing pseudo-account guards stop the deletion at preclaim, or
    // that the ledger leaves the holding intact afterwards. This is a
    // regression guard: if any of these guards regresses, the share's
    // sfReferenceHolding pointer would dangle and the new ValidMPTIssuance
    // invariant would catch it - but we want to fail much earlier, at
    // the transactor's preclaim / doApply, not at invariant time.
    void
    testHoldingDeletionBlocked()
    {
        using namespace test::jtx;

        // Helper: read the share's referenced holding and confirm the
        // pointed-to SLE still exists after the probe.
        auto const referencedHoldingExists = [&](Env const& env,
                                                 Keylet const& vaultKeylet) -> bool {
            auto const sleVault = env.le(vaultKeylet);
            if (!sleVault)
                return false;
            auto const sleIssuance = env.le(keylet::mptokenIssuance(sleVault->at(sfShareMPTID)));
            if (!sleIssuance || !sleIssuance->isFieldPresent(sfReferenceHolding))
                return false;
            auto const holdingKey = sleIssuance->getFieldH256(sfReferenceHolding);
            return env.le(keylet::unchecked(holdingKey)) != nullptr;
        };

        // ---- MPT-backed vault ----------------------------------------
        {
            testcase("vault pseudo MPToken: Clawback blocked by tecPSEUDO_ACCOUNT");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const depositor{"depositor"};
            env.fund(XRP(10'000), issuer, owner, depositor);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock | tfMPTCanClawback});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});
            mptt.authorize({.account = depositor});
            env(pay(issuer, depositor, asset(1'000)));
            env.close();

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(500)}));
            env.close();

            BEAST_EXPECT(referencedHoldingExists(env, keylet));

            Account const pseudoAccount{"vault-pseudo", env.le(keylet)->at(sfAccount)};
            // Issuer attempts to claw back the FULL underlying balance
            // (500) directly from the vault pseudo-account. With the
            // full amount, the doApply path would drain the pseudo's
            // MPToken to zero and removeEmptyHolding would erase it -
            // if doApply ever ran. SAV's pseudo-account guard at
            // Clawback.cpp:201 refuses at preclaim with
            // tecPSEUDO_ACCOUNT before any state change.
            env(claw(issuer, asset(500), pseudoAccount), Ter{tecPSEUDO_ACCOUNT});
            env.close();
            BEAST_EXPECT(referencedHoldingExists(env, keylet));
            // Sanity: pseudo's full balance is intact.
            BEAST_EXPECT(env.balance(pseudoAccount, asset).number() == 500);
        }

        {
            testcase("vault pseudo MPToken: Issuer cannot Unauthorize pseudo");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            env.fund(XRP(10'000), issuer, owner);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock | tfMPTRequireAuth});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});
            mptt.authorize({.account = issuer, .holder = owner});
            env.close();

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            BEAST_EXPECT(referencedHoldingExists(env, keylet));

            auto const pseudoId = env.le(keylet)->at(sfAccount);
            // Issuer attempts MPTokenAuthorize against the pseudo with
            // tfMPTUnauthorize. MPTokenAuthorize.cpp blocks pseudo
            // accounts via isPseudoAccount; the pseudo's MPToken is
            // preserved. Construct the tx manually since the pseudo
            // lacks a signing key, and the issuer-driven flavour is
            // expressed via sfHolder.
            json::Value jv;
            jv[sfAccount] = issuer.human();
            jv[sfHolder] = toBase58(pseudoId);
            jv[sfMPTokenIssuanceID] = to_string(mptt.issuanceID());
            jv[sfFlags] = tfMPTUnauthorize;
            jv[sfTransactionType] = jss::MPTokenAuthorize;
            env(jv, Ter{tecNO_PERMISSION});
            env.close();
            BEAST_EXPECT(referencedHoldingExists(env, keylet));
        }

        {
            testcase("vault pseudo MPToken: MPTokenIssuanceDestroy blocked while vault holds");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            Account const depositor{"depositor"};
            env.fund(XRP(10'000), issuer, owner, depositor);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});
            mptt.authorize({.account = depositor});
            env(pay(issuer, depositor, asset(1'000)));
            env.close();

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = depositor, .id = keylet.key, .amount = asset(500)}));
            env.close();

            BEAST_EXPECT(referencedHoldingExists(env, keylet));

            // While the vault holds outstanding underlying, the issuer
            // cannot destroy the issuance. tecHAS_OBLIGATIONS confirms
            // the protection - and as a side effect, the share's
            // sfReferenceHolding pointer cannot be left pointing at a
            // ghost issuance.
            mptt.destroy({.id = mptt.issuanceID(), .err = tecHAS_OBLIGATIONS});
            env.close();
            BEAST_EXPECT(referencedHoldingExists(env, keylet));
        }

        // ---- IOU-backed vault ----------------------------------------
        {
            testcase("vault pseudo trust line: Clawback blocked by tecPSEUDO_ACCOUNT");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            env.fund(XRP(10'000), issuer, owner);
            env(fset(issuer, asfAllowTrustLineClawback));
            env.close();

            PrettyAsset const asset = issuer["IOU"];
            env.trust(asset(1'000'000), owner);
            env(pay(issuer, owner, asset(1'000)));
            env.close();

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = owner, .id = keylet.key, .amount = asset(500)}));
            env.close();

            BEAST_EXPECT(referencedHoldingExists(env, keylet));

            Account const pseudoAccount{"vault-pseudo", env.le(keylet)->at(sfAccount)};
            // Issuer attempts to claw back the FULL IOU balance (500)
            // directly from the vault pseudo. With the full amount, the
            // doApply path would drain the trust line to zero and (if
            // both reserve flags clear) trustDelete would erase it - if
            // doApply ever ran. The same SAV pseudo-account guard
            // refuses at preclaim with tecPSEUDO_ACCOUNT. The amount's
            // STAmount issuer field is the holder, per IOU clawback
            // convention.
            env(claw(issuer, pseudoAccount["IOU"](500)), Ter{tecPSEUDO_ACCOUNT});
            env.close();
            BEAST_EXPECT(referencedHoldingExists(env, keylet));
            // Sanity: pseudo's full balance is intact.
            BEAST_EXPECT(env.balance(pseudoAccount, asset).number() == 500);
        }

        {
            testcase("vault pseudo trust line: TrustSet limit=0 from issuer preserves line");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            env.fund(XRP(10'000), issuer, owner);
            env(fset(issuer, asfDefaultRipple));
            env.close();

            PrettyAsset const asset = issuer["IOU"];
            env.trust(asset(1'000'000), owner);
            env(pay(issuer, owner, asset(1'000)));
            env.close();

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = owner, .id = keylet.key, .amount = asset(500)}));
            env.close();

            BEAST_EXPECT(referencedHoldingExists(env, keylet));

            // Issuer submits TrustSet with limit=0 against the vault
            // pseudo. The pseudo's side of the line still has the
            // original (non-zero) limit and a non-zero balance, so the
            // line is preserved - even though the issuer cleared its
            // own side. trustDelete only fires when both limits clear
            // and the balance is zero.
            Account const pseudoAccount{"vault-pseudo", env.le(keylet)->at(sfAccount)};
            env(trust(issuer, pseudoAccount["IOU"](0)));
            env.close();
            BEAST_EXPECT(referencedHoldingExists(env, keylet));
        }

        // ---- Positive control: VaultDelete is the only legitimate path
        {
            testcase("vault pseudo holding: VaultDelete is the legitimate cleanup path");
            Env env{*this, testableAmendments()};
            Account const issuer{"issuer"};
            Account const owner{"owner"};
            env.fund(XRP(10'000), issuer, owner);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const asset = mptt.issuanceID();
            mptt.authorize({.account = owner});

            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            env(tx);
            env.close();

            BEAST_EXPECT(referencedHoldingExists(env, keylet));
            auto const pseudoId = env.le(keylet)->at(sfAccount);
            auto const sharedMptId = env.le(keylet)->at(sfShareMPTID);
            auto const holdingKeylet = keylet::mptoken(mptt.issuanceID(), pseudoId);

            // VaultDelete tears down the vault pseudo's holding, the
            // share issuance, and the pseudo-account itself. Invariant
            // permits this because the tx is ttVAULT_DELETE.
            env(vault.del({.owner = owner, .id = keylet.key}));
            env.close();

            BEAST_EXPECT(env.le(keylet) == nullptr);
            BEAST_EXPECT(env.le(holdingKeylet) == nullptr);
            BEAST_EXPECT(env.le(keylet::mptokenIssuance(sharedMptId)) == nullptr);
        }
    }

    enum class NoRippleOn {
        // The issuer sets NoRipple on its lines with the sender and the recipient.
        BothLines,
        // The issuer sets NoRipple on the sender's line only.
        SenderLine,
        // The issuer sets NoRipple on the recipient's line only.
        RecipientLine,
        // The issuer sets NoRipple on the sender's line and clears DefaultRipple; the recipient
        // has no trust line.
        SenderLineNoDefaultRipple,
    };

    void
    sharePaymentNoRipple(
        FeatureBitset features,
        std::string const& name,
        NoRippleOn block,
        TER expected)
    {
        testcase("share Payment with NoRipple on the vault's IOU: " + name);
        using namespace test::jtx;

        Env env{*this, features};
        Account const issuer{"issuer"};
        Account const owner{"owner"};
        Account const sender{"sender"};
        Account const recipient{"recipient"};
        env.fund(XRP(1'000'000), issuer, owner, sender, recipient);
        env(fset(issuer, asfDefaultRipple));
        env.close();

        PrettyAsset const usd = issuer["USD"];
        bool const recipientLine = block != NoRippleOn::SenderLineNoDefaultRipple;
        env(trust(sender, usd(1'000)));
        env(trust(owner, usd(1'000)));
        if (recipientLine)
            env(trust(recipient, usd(1'000)));
        env.close();
        env(pay(issuer, sender, usd(100)));
        env.close();

        // The sender deposits all of its IOU and the recipient opens its share MPToken.
        Vault const vault{env};
        auto const [create, vaultKeylet] = vault.create({.owner = owner, .asset = usd});
        env(create);
        env.close();
        env(vault.deposit({.depositor = sender, .id = vaultKeylet.key, .amount = usd(100)}));
        env.close();
        auto const sleVault = env.le(vaultKeylet);
        if (!BEAST_EXPECT(sleVault))
            return;
        MPTIssue const share{sleVault->at(sfShareMPTID)};
        env(MPTTester::authorizeJV({.account = recipient, .id = share.getMptID()}));
        env.close();

        // The issuer can set NoRipple only while the line's balance is zero, so the sender gets
        // the IOU for the control payment afterwards.
        if (block != NoRippleOn::RecipientLine)
            env(trust(issuer, sender["USD"](0), tfSetNoRipple));
        if (block == NoRippleOn::BothLines || block == NoRippleOn::RecipientLine)
            env(trust(issuer, recipient["USD"](0), tfSetNoRipple));
        if (block == NoRippleOn::SenderLineNoDefaultRipple)
            env(fclear(issuer, asfDefaultRipple));
        env.close();
        env(pay(issuer, sender, usd(100)));
        env.close();

        // A tec or tes result uses a sequence number and pays the fee; a ter result does
        // neither. The repeated Payment gets the same result.
        STAmount const shares{share, Number{10}};
        bool const claimed = isTesSuccess(expected) || isTecClaim(expected);
        auto const seqBefore = env.seq(sender);
        auto const xrpBefore = env.balance(sender, XRP);
        auto const baseFee = env.current()->fees().base;
        env(pay(sender, recipient, shares), Ter(expected));
        env.close();
        env(pay(sender, recipient, shares), Ter(expected));
        env.close();
        BEAST_EXPECT(env.seq(sender) == seqBefore + (claimed ? 2u : 0u));
        BEAST_EXPECT(
            env.balance(sender, XRP) == xrpBefore - (claimed ? drops(2 * baseFee) : drops(0)));

        // Control: the vault's IOU itself moves, or is refused with tecPATH_DRY, under every
        // set of rules.
        if (recipientLine)
        {
            env(pay(sender, recipient, usd(1)),
                Ter(block == NoRippleOn::BothLines ? TER{tecPATH_DRY} : TER{tesSUCCESS}));
            env.close();
        }
    }

    // A vault share inherits the transferability of the vault's asset. When rippling of an IOU
    // asset is disabled for both parties, the share Payment is refused with a tec code, as the
    // Payment of the IOU itself is.
    void
    testSharePaymentNoRipple()
    {
        using namespace test::jtx;

        // Without MPTokensV2 a direct MPT Payment does not go through the payment engine.
        FeatureBitset const fixed = testableAmendments() - featureMPTokensV2;
        FeatureBitset const notFixed = fixed - fixLendingProtocolV1_2;
        FeatureBitset const v2 = testableAmendments() | featureMPTokensV2;
        FeatureBitset const v2NotFixed = v2 - fixLendingProtocolV1_2;

        sharePaymentNoRipple(fixed, "both lines", NoRippleOn::BothLines, tecPATH_DRY);
        sharePaymentNoRipple(
            fixed,
            "sender line, no DefaultRipple, recipient has no line",
            NoRippleOn::SenderLineNoDefaultRipple,
            tecPATH_DRY);
        sharePaymentNoRipple(fixed, "sender line only", NoRippleOn::SenderLine, tesSUCCESS);
        sharePaymentNoRipple(fixed, "recipient line only", NoRippleOn::RecipientLine, tesSUCCESS);

        // Without the amendment the code stays as it is.
        sharePaymentNoRipple(
            notFixed, "both lines, no fixLendingProtocolV1_2", NoRippleOn::BothLines, terNO_RIPPLE);
        sharePaymentNoRipple(
            notFixed,
            "sender line, no DefaultRipple, recipient has no line, no fixLendingProtocolV1_2",
            NoRippleOn::SenderLineNoDefaultRipple,
            terNO_RIPPLE);

        // With MPTokensV2 the payment engine already returns tecPATH_DRY.
        sharePaymentNoRipple(v2, "both lines, MPTokensV2", NoRippleOn::BothLines, tecPATH_DRY);
        sharePaymentNoRipple(
            v2,
            "sender line, no DefaultRipple, recipient has no line, MPTokensV2",
            NoRippleOn::SenderLineNoDefaultRipple,
            tecPATH_DRY);
        sharePaymentNoRipple(
            v2NotFixed,
            "sender line, no DefaultRipple, recipient has no line, MPTokensV2, no "
            "fixLendingProtocolV1_2",
            NoRippleOn::SenderLineNoDefaultRipple,
            tecPATH_DRY);
        sharePaymentNoRipple(
            v2, "sender line only, MPTokensV2", NoRippleOn::SenderLine, tesSUCCESS);
        sharePaymentNoRipple(
            v2NotFixed,
            "both lines, MPTokensV2, no fixLendingProtocolV1_2",
            NoRippleOn::BothLines,
            tecPATH_DRY);
    }

public:
    void
    run() override
    {
        testNonTransferableShares();
        testFailedPseudoAccount();
        testSharesNotEscrowable();
        testSharesEscrowedBeforeFix();
        testRemoveEmptyHoldingLockedAmount();
        testRemoveEmptyHoldingConfidentialBalances();
        testReferenceHolding();
        testHoldingDeletionBlocked();
        testSharePaymentNoRipple();
    }
};

BEAST_DEFINE_TESTSUITE(VaultShares, app, xrpl);

}  // namespace xrpl
