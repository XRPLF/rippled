#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>
#include <test/jtx/credentials.h>
#include <test/jtx/deposit.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/permissioned_domains.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/tags.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>
#include <test/jtx/vault.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/transactors/lending/LoanBrokerCoverDeposit.h>

#include <array>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

class LoanBroker_test : public beast::unit_test::Suite
{
    // Ensure that all the features needed for Lending Protocol are included,
    // even if they are set to unsupported.
    //
    // V1.1 and V1.3 are excluded from the default set: V1.1 adds the
    // closed-ended Vault gate (and, with fixLendingProtocolV1_2, FixedPrecision
    // Vaults) and V1.3 adds LoanBroker domains, while this suite primarily
    // exercises legacy LoanBroker mechanics on open-ended Vaults. Tests for
    // the new behavior opt the amendments back in explicitly.
    FeatureBitset const all_{
        jtx::testableAmendments() - featureLendingProtocolV1_1 - featureLendingProtocolV1_3,
    };
    // For tests of the checks on a third-party cover destination, which
    // fixLendingProtocolV1_2 refuses before any of them.
    FeatureBitset const withoutLendingFix_{all_ - fixLendingProtocolV1_2};

    void
    testDisabled()
    {
        testcase("Disabled");
        // Lending Protocol depends on Single Asset Vault (SAV). Test
        // combinations of the two amendments.
        // Single Asset Vault depends on MPTokensV1, but don't test every combo
        // of that.
        using namespace jtx;
        auto const failAll = [this](FeatureBitset features, bool goodVault = false) {
            Env env(*this, features);

            Account const alice{"alice"};
            env.fund(XRP(10000), alice);

            // Try to create a vault
            PrettyAsset const asset{xrpIssue(), 1'000'000};
            Vault const vault{env};
            auto const [tx, keylet] = vault.create({.owner = alice, .asset = asset});
            env(tx, Ter(goodVault ? Ter(tesSUCCESS) : Ter(temDISABLED)));
            env.close();
            BEAST_EXPECT(static_cast<bool>(env.le(keylet)) == goodVault);

            using namespace loan_broker;
            // Can't create a loan broker regardless of whether the vault exists
            env(set(alice, keylet.key), Ter(temDISABLED));
            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            // Other LoanBroker transactions are disabled, too.
            // 1. LoanBrokerCoverDeposit
            env(coverDeposit(alice, brokerKeylet.key, asset(1000)), Ter(temDISABLED));
            // 2. LoanBrokerCoverWithdraw
            env(coverWithdraw(alice, brokerKeylet.key, asset(1000)), Ter(temDISABLED));
            // 3. LoanBrokerCoverClawback
            env(coverClawback(alice), Ter(temDISABLED));
            env(coverClawback(alice), kLoanBrokerId(brokerKeylet.key), Ter(temDISABLED));
            env(coverClawback(alice), kAmount(asset(0)), Ter(temDISABLED));
            env(coverClawback(alice),
                kLoanBrokerId(brokerKeylet.key),
                kAmount(asset(1000)),
                Ter(temDISABLED));
            // 4. LoanBrokerDelete
            env(del(alice, brokerKeylet.key), Ter(temDISABLED));
        };
        failAll(all_ - featureMPTokensV1);
        failAll(all_ - featureSingleAssetVault - featureLendingProtocol);
        failAll(all_ - featureSingleAssetVault);
        failAll(all_ - featureLendingProtocol, true);

        // Without featureLendingProtocolV1_3, private brokers and DomainID
        // are rejected in preflight.
        {
            Env env(*this, all_ - featureLendingProtocolV1_3);

            Account const alice{"alice"};
            env.fund(XRP(10000), alice);

            PrettyAsset const asset{xrpIssue(), 1'000'000};
            Vault const vault{env};
            auto const [tx, keylet] = vault.create({.owner = alice, .asset = asset});
            env(tx);
            env.close();

            using namespace loan_broker;
            env(set(alice, keylet.key, tfLoanBrokerPrivate), Ter(temINVALID_FLAG));
            env(set(alice, keylet.key), kDomainId(uint256(1)), Ter(temDISABLED));
        }
    }

    struct VaultInfo
    {
        jtx::PrettyAsset asset;
        UInt256 vaultID;
        jtx::Account pseudoAccount;
        VaultInfo(jtx::PrettyAsset const& asset, UInt256 const& vaultId, AccountID const& pseudo)
            : asset(asset), vaultID(vaultId), pseudoAccount("vault", pseudo)
        {
        }
    };

    void
    lifecycle(
        char const* label,
        jtx::Env& env,
        jtx::Account const& issuer,
        jtx::Account const& alice,
        jtx::Account const& evan,
        jtx::Account const& bystander,
        VaultInfo const& vault,
        VaultInfo const& badVault,
        std::function<jtx::JTx(jtx::JTx const&)> modifyJTx,
        std::function<void(SLE::ConstRef)> checkBroker,
        std::function<void(SLE::ConstRef)> changeBroker,
        std::function<void(SLE::ConstRef)> checkChangedBroker)
    {
        {
            auto const& asset = vault.asset.raw();
            std::string_view assetLabel;
            if (asset.native())
            {
                assetLabel = "XRP ";
            }
            else if (asset.holds<Issue>())
            {
                assetLabel = "IOU ";
            }
            else if (asset.holds<MPTIssue>())
            {
                assetLabel = "MPT ";
            }
            else
            {
                assetLabel = "Unknown ";
            }
            testcase << "Lifecycle: " << assetLabel << label;
        }

        using namespace jtx;
        using namespace loan_broker;

        // Bogus assets to use in test cases
        static PrettyAsset const kBadMptAsset = [&] {
            MPTTester badMptt{env, evan, kMptInitNoFund};
            badMptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
            env.close();
            return badMptt["BAD"];
        }();
        static PrettyAsset const kBadIouAsset = evan["BAD"];
        static Account const kNonExistent{"NonExistent"};
        static PrettyAsset const kGhostIouAsset = kNonExistent["GST"];
        PrettyAsset const vaultPseudoIouAsset = vault.pseudoAccount["PSD"];

        auto const badKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, badVault.vaultID));
        env.close();
        auto const badBrokerPseudo = [&] {
            if (auto const le = env.le(badKeylet); BEAST_EXPECT(le))
            {
                return Account{"Bad Broker pseudo-account", le->at(sfAccount)};
            }
            // Just to make the build work
            return vault.pseudoAccount;
        }();
        PrettyAsset const badBrokerPseudoIouAsset = badBrokerPseudo["WAT"];

        auto const keylet = keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        {
            // Start with default values
            auto jtx = env.jt(set(alice, vault.vaultID));
            // Modify as desired
            if (modifyJTx)
                jtx = modifyJTx(jtx);
            // Successfully create a Loan Broker
            env(jtx);
        }

        env.close();
        if (auto broker = env.le(keylet); BEAST_EXPECT(broker))
        {
            // log << "Broker after create: " << to_string(broker->getJson())
            //     << std::endl;
            BEAST_EXPECT(broker->at(sfVaultID) == vault.vaultID);
            BEAST_EXPECT(broker->at(sfAccount) != alice.id());
            BEAST_EXPECT(broker->at(sfOwner) == alice.id());
            BEAST_EXPECT(broker->at(sfFlags) == 0);
            BEAST_EXPECT(broker->at(sfSequence) == env.seq(alice) - 1);
            BEAST_EXPECT(broker->at(sfOwnerCount) == 0);
            BEAST_EXPECT(broker->at(sfLoanSequence) == 1);
            BEAST_EXPECT(broker->at(sfDebtTotal) == 0);
            BEAST_EXPECT(broker->at(sfCoverAvailable) == 0);
            if (checkBroker)
                checkBroker(broker);

            // if (auto const vaultSLE = env.le(keylet::vault(vault.vaultID)))
            //{
            //     log << "Vault: " << to_string(vaultSLE->getJson()) <<
            //     std::endl;
            // }
            //  Load the pseudo-account
            Account const pseudoAccount{"Broker pseudo-account", broker->at(sfAccount)};

            auto const pseudoKeylet = keylet::account(pseudoAccount);
            if (auto const pseudo = env.le(pseudoKeylet); BEAST_EXPECT(pseudo))
            {
                // log << "Pseudo-account after create: "
                //     << to_string(pseudo->getJson()) << std::endl
                //     << std::endl;
                BEAST_EXPECT(
                    pseudo->at(sfFlags) == (lsfDisableMaster | lsfDefaultRipple | lsfDepositAuth));
                BEAST_EXPECT(pseudo->at(sfSequence) == 0);
                BEAST_EXPECT(pseudo->at(sfBalance) == beast::kZero);
                BEAST_EXPECT(pseudo->at(sfOwnerCount) == (vault.asset.raw().native() ? 0 : 1));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfAccountTxnID));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfRegularKey));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfEmailHash));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfWalletLocator));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfWalletSize));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfMessageKey));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfTransferRate));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfDomain));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfTickSize));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfTicketCount));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfNFTokenMinter));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfMintedNFTokens));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfBurnedNFTokens));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfFirstNFTokenSequence));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfAMMID));
                BEAST_EXPECT(!pseudo->isFieldPresent(sfVaultID));
                BEAST_EXPECT(pseudo->at(sfLoanBrokerID) == keylet.key);
            }

            {
                // Get the AccountInfo RPC result for the broker pseudo-account
                std::string const pseudoStr = to_string(pseudoAccount.id());
                auto const accountInfo = env.rpc("account_info", pseudoStr);
                if (BEAST_EXPECT(accountInfo.isObject()))
                {
                    auto const& accountData = accountInfo[jss::result][jss::account_data];
                    if (BEAST_EXPECT(accountData.isObject()))
                    {
                        BEAST_EXPECT(accountData[jss::Account] == pseudoStr);
                        BEAST_EXPECT(accountData[sfLoanBrokerID] == to_string(keylet.key));
                    }
                    auto const& pseudoInfo = accountInfo[jss::result][jss::pseudo_account];
                    if (BEAST_EXPECT(pseudoInfo.isObject()))
                    {
                        BEAST_EXPECT(pseudoInfo[jss::type] == "LoanBroker");
                    }
                }
            }

            auto const verifyCoverAmount =
                [&env, &vault, &pseudoAccount, &broker, &keylet, this](auto n) {
                    using namespace jtx;

                    broker = env.le(keylet);
                    if (BEAST_EXPECT(broker))
                    {
                        auto const amount = vault.asset(n);
                        BEAST_EXPECT(broker->at(sfCoverAvailable) == amount.number());
                        env.require(jtx::Balance(pseudoAccount, amount));
                    }
                };

            // Test Cover funding before allowing alterations
            env(coverDeposit(alice, UInt256(0), vault.asset(10)), Ter(temINVALID));
            env(coverDeposit(evan, keylet.key, vault.asset(10)), Ter(tecNO_PERMISSION));
            env(coverDeposit(evan, keylet.key, vault.asset(0)), Ter(temBAD_AMOUNT));
            env(coverDeposit(evan, keylet.key, vault.asset(-10)), Ter(temBAD_AMOUNT));
            env(coverDeposit(alice, vault.vaultID, vault.asset(10)), Ter(tecNO_ENTRY));

            verifyCoverAmount(0);

            // Test cover clawback failure cases BEFORE depositing any cover
            // Need one of brokerID or amount
            env(coverClawback(alice), Ter(temINVALID));
            env(coverClawback(alice), kLoanBrokerId(UInt256(0)), Ter(temINVALID));
            env(coverClawback(alice), kAmount(XRP(1000)), Ter(temBAD_AMOUNT));
            env(coverClawback(alice), kAmount(vault.asset(-10)), Ter(temBAD_AMOUNT));
            // Clawbacks with an MPT need to specify the broker ID
            env(coverClawback(alice), kAmount(kBadMptAsset(1)), Ter(temINVALID));
            env(coverClawback(evan), kLoanBrokerId(vault.vaultID), Ter(tecNO_ENTRY));
            // Only the issuer can clawback
            env(coverClawback(alice), kLoanBrokerId(keylet.key), Ter(tecNO_PERMISSION));
            if (vault.asset.raw().native())
            {
                // Can not clawback XRP under any circumstances
                env(coverClawback(issuer), kLoanBrokerId(keylet.key), Ter(tecNO_PERMISSION));
            }
            else
            {
                if (vault.asset.raw().holds<Issue>())
                {
                    // Clawbacks without a kLoanBrokerId need to specify an IOU
                    // with the broker's pseudo-account as the issuer
                    env(coverClawback(alice), kAmount(kGhostIouAsset(1)), Ter(tecNO_ENTRY));
                    env(coverClawback(alice), kAmount(kBadIouAsset(1)), Ter(tecOBJECT_NOT_FOUND));
                    // Pseudo-account is not for a broker
                    env(coverClawback(alice),
                        kAmount(vaultPseudoIouAsset(1)),
                        Ter(tecOBJECT_NOT_FOUND));
                    // If we specify a pseudo-account as the IOU amount, it
                    // needs to match the loan broker
                    env(coverClawback(issuer),
                        kLoanBrokerId(keylet.key),
                        kAmount(badBrokerPseudoIouAsset(10)),
                        Ter(tecWRONG_ASSET));
                    PrettyAsset const brokerWrongCurrencyAsset = pseudoAccount["WAT"];
                    env(coverClawback(issuer),
                        kLoanBrokerId(keylet.key),
                        kAmount(brokerWrongCurrencyAsset(10)),
                        Ter(tecWRONG_ASSET));
                }
                else
                {
                    // Clawbacks with an MPT need to specify the broker ID, even
                    // if the asset is valid
                    BEAST_EXPECT(vault.asset.raw().holds<MPTIssue>());
                    env(coverClawback(alice), kAmount(vault.asset(10)), Ter(temINVALID));
                }
                // Since no cover has been deposited, there's nothing to claw
                // back
                env(coverClawback(issuer),
                    kLoanBrokerId(keylet.key),
                    kAmount(vault.asset(10)),
                    Ter(tecINSUFFICIENT_FUNDS));
            }
            env.close();

            // Fund the cover deposit
            env(coverDeposit(alice, keylet.key, vault.asset(10)));
            env.close();
            verifyCoverAmount(10);

            // Test withdrawal failure cases
            env(coverWithdraw(alice, UInt256(0), vault.asset(10)), Ter(temINVALID));
            env(coverWithdraw(evan, keylet.key, vault.asset(10)), Ter(tecNO_PERMISSION));
            env(coverWithdraw(evan, keylet.key, vault.asset(0)), Ter(temBAD_AMOUNT));
            env(coverWithdraw(evan, keylet.key, vault.asset(-10)), Ter(temBAD_AMOUNT));
            env(coverWithdraw(alice, vault.vaultID, vault.asset(10)), Ter(tecNO_ENTRY));
            env(coverWithdraw(alice, keylet.key, vault.asset(900)), Ter(tecINSUFFICIENT_FUNDS));

            // A third-party destination is refused (fixLendingProtocolV1_2)
            env(coverWithdraw(alice, keylet.key, vault.asset(1)),
                kDestination(bystander),
                Ter(tecNO_PERMISSION));

            // Can not withdraw to the zero address
            env(coverWithdraw(alice, keylet.key, vault.asset(1)),
                kDestination(AccountID{}),
                Ter(temMALFORMED));

            // Withdraw some of the cover amount
            env(coverWithdraw(alice, keylet.key, vault.asset(7)));
            env.close();
            verifyCoverAmount(3);

            // Add some more cover
            env(coverDeposit(alice, keylet.key, vault.asset(5)));
            env.close();
            verifyCoverAmount(8);

            // Withdraw some more
            env(coverWithdraw(alice, keylet.key, vault.asset(2)));
            env.close();
            verifyCoverAmount(6);

            if (!vault.asset.raw().native())
            {
                // Issuer claws back some of the cover
                env(coverClawback(issuer), kLoanBrokerId(keylet.key), kAmount(vault.asset(2)));
                env.close();
                verifyCoverAmount(4);

                // Deposit some back
                env(coverDeposit(alice, keylet.key, vault.asset(5)));
                env.close();
                verifyCoverAmount(9);

                // Issuer claws it all back in various different ways
                for (auto const& tx : {
                         // defer autofills until submission time
                         env.json(
                             coverClawback(issuer),
                             kLoanBrokerId(keylet.key),
                             Fee(kNone),
                             Seq(kNone),
                             Sig(kNone)),
                         env.json(
                             coverClawback(issuer),
                             kLoanBrokerId(keylet.key),
                             kAmount(vault.asset(0)),
                             Fee(kNone),
                             Seq(kNone),
                             Sig(kNone)),
                         env.json(
                             coverClawback(issuer),
                             kLoanBrokerId(keylet.key),
                             kAmount(vault.asset(6)),
                             Fee(kNone),
                             Seq(kNone),
                             Sig(kNone)),
                         // amount will be truncated to what's available
                         env.json(
                             coverClawback(issuer),
                             kLoanBrokerId(keylet.key),
                             kAmount(vault.asset(100)),
                             Fee(kNone),
                             Seq(kNone),
                             Sig(kNone)),
                     })
                {
                    // Issuer claws it all back
                    env(tx);
                    env.close();
                    verifyCoverAmount(0);

                    // Deposit some back
                    env(coverDeposit(alice, keylet.key, vault.asset(6)));
                    env.close();
                    verifyCoverAmount(6);
                }
            }

            // no-op
            env(set(alice, vault.vaultID), kLoanBrokerId(keylet.key));
            env.close();

            // Make modifications to the broker
            if (changeBroker)
                changeBroker(broker);

            env.close();

            // Check the results of modifications
            broker = env.le(keylet);
            if (BEAST_EXPECT(broker) && checkChangedBroker)
                checkChangedBroker(broker);

            // Verify that fields get removed when set to default values
            // Debt maximum: explicit 0
            // Data: explicit empty
            env(set(alice, vault.vaultID),
                kLoanBrokerId(broker->key()),
                kDebtMaximum(Number(0)),
                kData(""));
            env.close();

            // Check the updated fields
            broker = env.le(keylet);
            if (BEAST_EXPECT(broker))
            {
                BEAST_EXPECT(!broker->isFieldPresent(sfDebtMaximum));
                BEAST_EXPECT(!broker->isFieldPresent(sfData));
            }

            /////////////////////////////////////
            // try to delete the wrong broker object
            env(del(alice, vault.vaultID), Ter(tecNO_ENTRY));
            // evan tries to delete the broker
            env(del(evan, keylet.key), Ter(tecNO_PERMISSION));

            // Get the "bad" broker out of the way
            env(del(alice, badKeylet.key));
            env.close();

            // Note alice's balance of the asset and the broker account's cover
            // funds
            auto const aliceBalance = env.balance(alice, vault.asset);
            auto const coverFunds = env.balance(pseudoAccount, vault.asset);
            BEAST_EXPECT(coverFunds.number() == broker->at(sfCoverAvailable));
            BEAST_EXPECT(coverFunds != beast::kZero);
            verifyCoverAmount(6);

            // delete the broker
            // log << "Broker before delete: " << to_string(broker->getJson())
            //    << std::endl;
            // if (auto const pseudo = env.le(pseudoKeylet);
            // BEAST_EXPECT(pseudo))
            //{
            //    log << "Pseudo-account before delete: "
            //        << to_string(pseudo->getJson()) << std::endl
            //        << std::endl;
            //}

            env(del(alice, keylet.key));
            env.close();
            {
                broker = env.le(keylet);
                BEAST_EXPECT(!broker);
                auto const pseudo = env.le(pseudoKeylet);
                BEAST_EXPECT(!pseudo);
            }
            auto const expectedBalance = aliceBalance + coverFunds -
                (aliceBalance.value().native() ? STAmount(env.current()->fees().base.value())
                                               : vault.asset(0));
            env.require(jtx::Balance(alice, expectedBalance));
            env.require(jtx::Balance(pseudoAccount, vault.asset(kNone)));
        }
    }

    void
    testLifecycle()
    {
        testcase("Lifecycle");
        using namespace jtx;

        // Create 3 loan brokers: one for XRP, one for an IOU, and one for an
        // MPT. That'll require three corresponding SAVs.
        Env env(*this, all_);

        Account const issuer{"issuer"};
        // For simplicity, alice will be the sole actor for the vault & brokers.
        Account const alice{"alice"};
        // Evan will attempt to be naughty
        Account const evan{"evan"};
        // Bystander doesn't have anything to do with the SAV or Broker, or any
        // of the relevant tokens
        Account const bystander{"bystander"};
        Vault vault{env};

        // Fund the accounts and trust lines with the same amount so that tests
        // can use the same values regardless of the asset.
        env.fund(XRP(100'000), issuer, noripple(alice, evan, bystander));
        env.close();

        env(fset(issuer, asfAllowTrustLineClawback));
        env.close();

        // Create assets
        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        PrettyAsset const iouAsset = issuer["IOU"];
        env(trust(alice, iouAsset(1'000'000)));
        env(trust(evan, iouAsset(1'000'000)));
        env.close();
        env(pay(issuer, evan, iouAsset(100'000)));
        env(pay(issuer, alice, iouAsset(100'000)));
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
        env.close();
        PrettyAsset const mptAsset = mptt["MPT"];
        mptt.authorize({.account = alice});
        mptt.authorize({.account = evan});
        env.close();
        env(pay(issuer, alice, mptAsset(100'000)));
        env(pay(issuer, evan, mptAsset(100'000)));
        env.close();

        std::array const assets{xrpAsset, iouAsset, mptAsset};

        // Create vaults
        std::vector<VaultInfo> vaults;
        for (auto const& asset : assets)
        {
            auto [tx, keylet] = vault.create({.owner = alice, .asset = asset});
            env(tx);
            env.close();
            if (auto const le = env.le(keylet); BEAST_EXPECT(env.le(keylet)))
            {
                vaults.emplace_back(asset, keylet.key, le->at(sfAccount));
            }

            env(vault.deposit({.depositor = alice, .id = keylet.key, .amount = asset(50)}));
            env.close();
        }
        VaultInfo const badVault = [&] -> VaultInfo {
            auto [tx, keylet] = vault.create({.owner = alice, .asset = iouAsset});
            env(tx);
            env.close();
            if (auto const le = env.le(keylet); BEAST_EXPECT(env.le(keylet)))
            {
                return {iouAsset, keylet.key, le->at(sfAccount)};
            }
            // This should never happen
            return {iouAsset, keylet.key, evan.id()};
        }();

        auto const aliceOriginalCount = env.ownerCount(alice);

        // Create and update Loan Brokers
        for (auto const& vault : vaults)
        {
            {
                // Get the AccountInfo RPC result for the vault pseudo-account
                std::string const pseudoStr = to_string(vault.pseudoAccount.id());
                auto const accountInfo = env.rpc("account_info", pseudoStr);
                if (BEAST_EXPECT(accountInfo.isObject()))
                {
                    auto const& accountData = accountInfo[jss::result][jss::account_data];
                    if (BEAST_EXPECT(accountData.isObject()))
                    {
                        BEAST_EXPECT(accountData[jss::Account] == pseudoStr);
                        BEAST_EXPECT(accountData[sfVaultID] == to_string(vault.vaultID));
                    }
                    auto const& pseudoInfo = accountInfo[jss::result][jss::pseudo_account];
                    if (BEAST_EXPECT(pseudoInfo.isObject()))
                    {
                        BEAST_EXPECT(pseudoInfo[jss::type] == "Vault");
                    }
                }
            }

            using namespace loan_broker;
            using namespace xrpl::lending;

            TenthBips32 const tenthBipsZero{0};

            auto const badKeylet = keylet::vault(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            // Try some failure cases
            // not the vault owner
            env(set(evan, vault.vaultID), Ter(tecNO_PERMISSION));
            // not a vault
            env(set(alice, badKeylet.key), Ter(tecNO_ENTRY));
            // flags are checked first
            env(set(evan, vault.vaultID, ~tfUniversal), Ter(temINVALID_FLAG));
            // field length validation
            // sfData: good length, bad account
            env(set(evan, vault.vaultID),
                kData(std::string(kMaxDataPayloadLength, 'X')),
                Ter(tecNO_PERMISSION));
            // sfData: too long
            env(set(evan, vault.vaultID),
                kData(std::string(kMaxDataPayloadLength + 1, 'Y')),
                Ter(temINVALID));
            // sfManagementFeeRate: good value, bad account
            env(set(evan, vault.vaultID),
                kManagementFeeRate(kMaxManagementFeeRate),
                Ter(tecNO_PERMISSION));
            // sfManagementFeeRate: too big
            env(set(evan, vault.vaultID),
                kManagementFeeRate(kMaxManagementFeeRate + TenthBips16(10)),
                Ter(temINVALID));
            // sfCoverRateMinimum and sfCoverRateLiquidation are linked
            // Cover: good value, bad account
            env(set(evan, vault.vaultID),
                kCoverRateMinimum(kMaxCoverRate),
                kCoverRateLiquidation(kMaxCoverRate),
                Ter(tecNO_PERMISSION));
            // CoverMinimum: too big
            env(set(evan, vault.vaultID),
                kCoverRateMinimum(kMaxCoverRate + 1),
                kCoverRateLiquidation(kMaxCoverRate + 1),
                Ter(temINVALID));
            // CoverLiquidation: too big
            env(set(evan, vault.vaultID),
                kCoverRateMinimum(kMaxCoverRate / 2),
                kCoverRateLiquidation(kMaxCoverRate + 1),
                Ter(temINVALID));
            // Cover: zero min, non-zero liquidation - implicit and
            // explicit zero values.
            env(set(evan, vault.vaultID), kCoverRateLiquidation(kMaxCoverRate), Ter(temINVALID));
            env(set(evan, vault.vaultID),
                kCoverRateMinimum(tenthBipsZero),
                kCoverRateLiquidation(kMaxCoverRate),
                Ter(temINVALID));
            // Cover: non-zero min, zero liquidation - implicit and
            // explicit zero values.
            env(set(evan, vault.vaultID), kCoverRateMinimum(kMaxCoverRate), Ter(temINVALID));
            env(set(evan, vault.vaultID),
                kCoverRateMinimum(kMaxCoverRate),
                kCoverRateLiquidation(tenthBipsZero),
                Ter(temINVALID));
            // sfDebtMaximum: good value, bad account
            env(set(evan, vault.vaultID), kDebtMaximum(Number(0)), Ter(tecNO_PERMISSION));
            // sfDebtMaximum: overflow
            env(set(evan, vault.vaultID), kDebtMaximum(Number(1, 100)), Ter(temINVALID));
            // sfDebtMaximum: negative
            env(set(evan, vault.vaultID), kDebtMaximum(Number(-1)), Ter(temINVALID));

            std::string testData;
            lifecycle(
                "default fields",
                env,
                issuer,
                alice,
                evan,
                bystander,
                vault,
                badVault,
                // No modifications
                {},
                [&](SLE::ConstRef broker) {
                    // Extra checks
                    BEAST_EXPECT(!broker->isFieldPresent(sfManagementFeeRate));
                    BEAST_EXPECT(!broker->isFieldPresent(sfCoverRateMinimum));
                    BEAST_EXPECT(!broker->isFieldPresent(sfCoverRateLiquidation));
                    BEAST_EXPECT(!broker->isFieldPresent(sfData));
                    BEAST_EXPECT(!broker->isFieldPresent(sfDebtMaximum));
                    BEAST_EXPECT(broker->at(sfDebtMaximum) == 0);
                    BEAST_EXPECT(broker->at(sfCoverRateMinimum) == 0);
                    BEAST_EXPECT(broker->at(sfCoverRateLiquidation) == 0);

                    BEAST_EXPECT(env.ownerCount(alice) == aliceOriginalCount + 4);
                },
                [&](SLE::ConstRef broker) {
                    // Modifications

                    // Update the fields
                    auto const nextKeylet =
                        keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));

                    // fields that can't be changed
                    // LoanBrokerID
                    env(set(alice, vault.vaultID), kLoanBrokerId(nextKeylet.key), Ter(tecNO_ENTRY));
                    // VaultID
                    env(set(alice, nextKeylet.key), kLoanBrokerId(broker->key()), Ter(tecNO_ENTRY));
                    // Owner
                    env(set(evan, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        Ter(tecNO_PERMISSION));
                    // ManagementFeeRate
                    env(set(alice, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        kManagementFeeRate(kMaxManagementFeeRate),
                        Ter(temINVALID));
                    // CoverRateMinimum
                    env(set(alice, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        kCoverRateMinimum(kMaxManagementFeeRate),
                        Ter(temINVALID));
                    // CoverRateLiquidation
                    env(set(alice, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        kCoverRateLiquidation(kMaxManagementFeeRate),
                        Ter(temINVALID));

                    // fields that can be changed
                    testData = "Test Data 1234";
                    // Bad data: too long
                    env(set(alice, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        kData(std::string(kMaxDataPayloadLength + 1, 'W')),
                        Ter(temINVALID));

                    // Bad debt maximum
                    env(set(alice, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        kDebtMaximum(Number(-175, -1)),
                        Ter(temINVALID));
                    Number debtMax{175, -1};
                    if (vault.asset.integral())
                    {
                        env(set(alice, vault.vaultID),
                            kLoanBrokerId(broker->key()),
                            kData(testData),
                            kDebtMaximum(debtMax),
                            Ter(tecPRECISION_LOSS));
                        roundToAsset(vault.asset, debtMax);
                    }
                    // Data & Debt maximum
                    env(set(alice, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        kData(testData),
                        kDebtMaximum(debtMax));
                },
                [&](SLE::ConstRef broker) {
                    // Check the updated fields
                    BEAST_EXPECT(checkVL(broker->at(sfData), testData));
                    Number const expected = STAmount{vault.asset, Number(175, -1)};
                    auto const actual = broker->at(sfDebtMaximum);
                    BEAST_EXPECTS(
                        actual == expected,
                        "Expected: " + to_string(expected) + ", Actual: " + to_string(actual));
                });

            lifecycle(
                "non-default fields",
                env,
                issuer,
                alice,
                evan,
                bystander,
                vault,
                badVault,
                [&](jtx::JTx const& jv) {
                    testData = "spam spam spam spam";
                    // Finally, create another Loan Broker with kNone of the
                    // values at default
                    return env.jt(
                        jv,
                        kData(testData),
                        kManagementFeeRate(TenthBips16(123)),
                        kDebtMaximum(Number(9)),
                        kCoverRateMinimum(TenthBips32(100)),
                        kCoverRateLiquidation(TenthBips32(200)));
                },
                [&](SLE::ConstRef broker) {
                    // Extra checks
                    BEAST_EXPECT(broker->at(sfManagementFeeRate) == 123);
                    BEAST_EXPECT(broker->at(sfCoverRateMinimum) == 100);
                    BEAST_EXPECT(broker->at(sfCoverRateLiquidation) == 200);
                    BEAST_EXPECT(broker->at(sfDebtMaximum) == Number(9));
                    BEAST_EXPECT(checkVL(broker->at(sfData), testData));
                },
                [&](SLE::ConstRef broker) {
                    // Reset Data & Debt maximum to default values
                    env(set(alice, vault.vaultID),
                        kLoanBrokerId(broker->key()),
                        kData(""),
                        kDebtMaximum(Number(0)));
                },
                [&](SLE::ConstRef broker) {
                    // Check the updated fields
                    BEAST_EXPECT(!broker->isFieldPresent(sfData));
                    BEAST_EXPECT(!broker->isFieldPresent(sfDebtMaximum));
                });
        }

        BEAST_EXPECT(env.ownerCount(alice) == aliceOriginalCount);
    }

    enum class LoanBrokerTest { CoverClawback, CoverDeposit, CoverWithdraw, Delete, Set };

    void
    testLoanBroker(
        std::function<jtx::PrettyAsset(jtx::Env&, jtx::Account const&, jtx::Account const&)>
            getAsset,
        LoanBrokerTest brokerTest)
    {
        using namespace jtx;
        using namespace loan_broker;
        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Env env(*this, all_);
        Vault const vault{env};

        env.fund(XRP(100'000), issuer, alice);
        env.close();

        PrettyAsset const asset = [&] {
            if (getAsset)
                return getAsset(env, issuer, alice);
            env(trust(alice, issuer["IOU"](1'000'000)));
            env.close();
            return PrettyAsset(issuer["IOU"]);
        }();

        env(pay(issuer, alice, asset(100'000)));
        env.close();

        auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(tx);
        env.close();
        auto const le = env.le(vaultKeylet);
        VaultInfo vaultInfo = [&] {
            if (BEAST_EXPECT(le))
                return VaultInfo{asset, vaultKeylet.key, le->at(sfAccount)};
            return VaultInfo{asset, {}, {}};
        }();
        if (vaultInfo.vaultID == UInt256{})
            return;

        env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = asset(50)}));
        env.close();

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultInfo.vaultID));
        env.close();

        auto const broker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return;

        auto const testZeroBrokerID = [&](auto&& getTxJv) {
            auto jv = getTxJv();
            // empty broker ID
            jv[sfLoanBrokerID] = "";
            env(jv, Ter(temINVALID));
            // zero broker ID
            jv[sfLoanBrokerID] = to_string(UInt256{});
            // needs a flag to distinguish the parsed STTx from the prior
            // test
            env(jv, Txflags(tfFullyCanonicalSig), Ter(temINVALID));
        };
        auto const testZeroVaultID = [&](auto&& getTxJv) {
            auto jv = getTxJv();
            // empty broker ID
            jv[sfVaultID] = "";
            env(jv, Ter(temINVALID));
            // zero broker ID
            jv[sfVaultID] = to_string(UInt256{});
            // needs a flag to distinguish the parsed STTx from the prior
            // test
            env(jv, Txflags(tfFullyCanonicalSig), Ter(temINVALID));
        };

        if (brokerTest == LoanBrokerTest::CoverDeposit)
        {
            // preflight: temINVALID (empty/zero broker id)
            testZeroBrokerID([&] { return coverDeposit(alice, brokerKeylet.key, asset(10)); });

            // preclaim: tecWRONG_ASSET
            env(coverDeposit(alice, brokerKeylet.key, issuer["BAD"](10)), Ter(tecWRONG_ASSET));

            // preclaim: tecINSUFFICIENT_FUNDS
            env(pay(alice, issuer, asset(100'000 - 50)));
            env.close();
            env(coverDeposit(alice, brokerKeylet.key, vaultInfo.asset(10)),
                Ter(tecINSUFFICIENT_FUNDS));
            // Freeze/lock tests are in testCoverDepositFreezes/testCoverWithdrawFreezes
        }
        else
        {
            // Fund the cover deposit
            env(coverDeposit(alice, brokerKeylet.key, vaultInfo.asset(10)));
        }
        env.close();

        if (brokerTest == LoanBrokerTest::CoverWithdraw)
        {
            // preflight: temINVALID (empty/zero broker id)
            testZeroBrokerID([&] { return coverWithdraw(alice, brokerKeylet.key, asset(10)); });

            // preclaim: tecWRONG_ASSET
            env(coverWithdraw(alice, brokerKeylet.key, issuer["BAD"](10)), Ter(tecWRONG_ASSET));

            // preclaim: tecNO_PERMISSION, a third-party destination
            // (fixLendingProtocolV1_2), checked before the destination exists
            Account const bogus{"bogus"};
            env(coverWithdraw(alice, brokerKeylet.key, asset(10)),
                kDestination(bogus),
                Ter(tecNO_PERMISSION));

            // Freeze/lock tests are in testCoverDepositFreezes/testCoverWithdrawFreezes

            // preclaim: tecPSEUDO_ACCOUNT
            env(coverWithdraw(alice, brokerKeylet.key, asset(10)),
                kDestination(vaultInfo.pseudoAccount),
                Ter(tecPSEUDO_ACCOUNT));
        }

        if (brokerTest == LoanBrokerTest::CoverClawback)
        {
            // preflight: temINVALID (empty/zero broker id)
            testZeroBrokerID([&] {
                return env.json(
                    coverClawback(alice),
                    kLoanBrokerId(brokerKeylet.key),
                    kAmount(vaultInfo.asset(2)));
            });

            if (asset.holds<Issue>())
            {
                // preclaim: AllowTrustLineClawback is not set
                env(coverClawback(issuer),
                    kLoanBrokerId(brokerKeylet.key),
                    kAmount(vaultInfo.asset(2)),
                    Ter(tecNO_PERMISSION));

                // preclaim: NoFreeze is set
                env(fset(issuer, asfAllowTrustLineClawback | asfNoFreeze));
                env.close();
                env(coverClawback(issuer),
                    kLoanBrokerId(brokerKeylet.key),
                    kAmount(vaultInfo.asset(2)),
                    Ter(tecNO_PERMISSION));
            }
            else
            {
                // preclaim: MPTCanClawback is not set or MPTCanLock is not set
                env(coverClawback(issuer),
                    kLoanBrokerId(brokerKeylet.key),
                    kAmount(vaultInfo.asset(2)),
                    Ter(tecNO_PERMISSION));
            }
            env.close();
        }

        if (brokerTest == LoanBrokerTest::Delete)
        {
            Account const borrower{"borrower"};
            env.fund(XRP(1'000), borrower);
            env(loan::set(borrower, brokerKeylet.key, asset(50).value()),
                Sig(sfCounterpartySignature, alice),
                Fee(env.current()->fees().base * 2));

            // preflight: temINVALID (empty/zero broker id)
            testZeroBrokerID([&] { return del(alice, brokerKeylet.key); });

            // preclaim: tecHAS_OBLIGATIONS
            env(del(alice, brokerKeylet.key), Ter(tecHAS_OBLIGATIONS));

            // Repay and delete the loan
            auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));
            env(loan::pay(borrower, loanKeylet.key, asset(50).value()));
            env(loan::del(alice, loanKeylet.key));

            env(trust(issuer, asset(0), alice, tfSetFreeze | tfSetDeepFreeze));
            // preclaim: tecFROZEN (deep frozen)
            env(del(alice, brokerKeylet.key), Ter(tecFROZEN));
            env(trust(issuer, asset(0), alice, tfClearFreeze | tfClearDeepFreeze));

            // successful delete the loan broker object
            env(del(alice, brokerKeylet.key), Ter(tesSUCCESS));
        }
        else
        {
            env(del(alice, brokerKeylet.key));
        }

        if (brokerTest == LoanBrokerTest::Set)
        {
            // preflight: temINVALID (empty/zero broker id)
            testZeroBrokerID([&] {
                return env.json(set(alice, vaultInfo.vaultID), kLoanBrokerId(brokerKeylet.key));
            });
            // preflight: temINVALID (empty/zero vault id)
            testZeroVaultID([&] {
                return env.json(set(alice, vaultInfo.vaultID), kLoanBrokerId(brokerKeylet.key));
            });

            if (asset.holds<Issue>())
            {
                env(fclear(issuer, asfDefaultRipple));
                env.close();
                // preclaim: DefaultRipple is not set
                env(set(alice, vaultInfo.vaultID), Ter(terNO_RIPPLE));

                env(fset(issuer, asfDefaultRipple));
                env.close();
            }

            auto const amt =
                env.balance(alice) - accountReserve(*env.current(), alice.id(), env.journal);
            env(pay(alice, issuer, amt));

            // preclaim:: tecINSUFFICIENT_RESERVE
            env(set(alice, vaultInfo.vaultID), Ter(tecINSUFFICIENT_RESERVE));
        }
    }

    void
    testInvalidLoanBrokerCoverClawback()
    {
        testcase("Invalid LoanBrokerCoverClawback");
        using namespace jtx;
        using namespace loan_broker;

        // preflight
        {
            Account const alice{"alice"};
            Account const issuer{"issuer"};
            auto const usd = alice["USD"];
            Env env(*this, all_);
            env.fund(XRP(100'000), alice);
            env.close();

            auto jtx = env.jt(coverClawback(alice), kAmount(usd(100)));

            // holder == account
            env(jtx, Ter(temINVALID));

            // holder == beast::kZero
            STAmount const bad(Issue{usd.currency, beast::kZero}, 100);
            jtx.jv[sfAmount] = bad.getJson();
            jtx.stx = env.ust(jtx);
            Serializer s;
            jtx.stx->add(s);
            auto const jrr = env.rpc("submit", strHex(s.slice()))[jss::result];
            // fails in doSubmit() on STTx construction
            BEAST_EXPECT(jrr[jss::error] == "invalidTransaction");
            BEAST_EXPECT(!jrr.isMember(jss::error_code));
            BEAST_EXPECT(jrr[jss::error_message].isNull());
            BEAST_EXPECT(jrr[jss::error_exception] == "invalid native account");
        }

        // preclaim

        // Issue:
        // AllowTrustLineClawback is not set or NoFreeze is set
        testLoanBroker({}, LoanBrokerTest::CoverClawback);

        // MPTIssue:
        // MPTCanClawback is not set
        testLoanBroker(
            [&](Env& env, Account const& issuer, Account const& alice) -> MPT {
                MPTTester const mpt({.env = env, .issuer = issuer, .holders = {alice}});
                return mpt;
            },
            LoanBrokerTest::CoverClawback);
    }

    void
    testInvalidLoanBrokerCoverDeposit()
    {
        testcase("Invalid LoanBrokerCoverDeposit");
        using namespace jtx;

        // preclaim:
        // tecWRONG_ASSET, tecINSUFFICIENT_FUNDS, frozen asset
        testLoanBroker({}, LoanBrokerTest::CoverDeposit);
    }

    void
    testInvalidLoanBrokerCoverWithdraw()
    {
        testcase("Invalid LoanBrokerCoverWithdraw");
        using namespace jtx;

        /*
        preflight: illegal net
        isLegalNet() check is probably redundant. STAmount parsing
        should throw an exception on deserialize

        preclaim: tecWRONG_ASSET, tecNO_DST, tecDST_TAG_NEEDED,
            tecNO_PERMISSION, checkFrozen failure, checkDeepFrozenFailure,
            second+third tecINSUFFICIENT_FUNDS (can this happen)?
        doApply: tecPATH_DRY (can it happen, funds already checked?)
         */
        testLoanBroker({}, LoanBrokerTest::CoverWithdraw);
    }

    void
    testInvalidLoanBrokerDelete()
    {
        using namespace jtx;
        testcase("Invalid LoanBrokerDelete");
        /*
        preclaim: tecHAS_OBLIGATIONS
            doApply:
            accountSend failure, removeEmptyHolding failure,
            all tecHAS_OBLIGATIONS (can any of these happen?)
        */
        testLoanBroker({}, LoanBrokerTest::Delete);
    }

    void
    testInvalidLoanBrokerSet()
    {
        using namespace jtx;
        testcase("Invalid LoanBrokerSet");

        /*preclaim: canAddHolding failure (can it happen with MPT?
              can't create Vault if CanTransfer is not enabled.)
            doApply:
            first+second dirLink failure, createPseudoAccount failure,
            addEmptyHolding failure
            can any of these happen?
        */
        testLoanBroker({}, LoanBrokerTest::Set);
    }

    void
    testLoanBrokerCoverDepositNullVault()
    {
        // This test is lifted directly from
        // https://bugs.immunefi.com/dashboard/submission/57808
        using namespace jtx;
        Env env(*this, all_);

        Account const alice{"alice"};
        env.fund(XRP(10000), alice);
        env.close();

        // Create a Vault owned by alice with an XRP asset
        PrettyAsset const asset{xrpIssue(), 1};
        Vault const vault{env};
        auto const [createTx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(createTx);
        env.close();

        // Predict LoanBroker key using alice's current sequence BEFORE submit
        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));

        // Create LoanBroker pointing to the vault
        env(loan_broker::set(alice, vaultKeylet.key));
        env.close();

        // Build the CoverDeposit STTx directly
        STTx tx{ttLOAN_BROKER_COVER_DEPOSIT, [](STObject&) {}};
        tx.setAccountID(sfAccount, alice.id());
        tx.setFieldH256(sfLoanBrokerID, brokerKeylet.key);
        tx.setFieldAmount(sfAmount, asset(1));

        // Create a writable view cloned from the current ledger and remove the
        // vault SLE
        OpenView ov{*env.current()};
        test::StreamSink sink{beast::Severity::Warning};
        beast::Journal const jlog{sink};
        ApplyContext ac{env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};

        if (auto const sleBroker = ac.view().peek(keylet::loanBroker(brokerKeylet.key)))
        {
            auto const vaultID = (*sleBroker)[sfVaultID];
            if (auto const sleVault = ac.view().peek(keylet::vault(vaultID)))
            {
                ac.view().erase(sleVault);
            }
        }

        // Invoke preclaim against the mutated (ApplyView) view; triggers
        // nullptr deref
        PreclaimContext const pctx{env.app(), ac.view(), tesSUCCESS, tx, TapNone, jlog};
        (void)LoanBrokerCoverDeposit::preclaim(pctx);
    }

    void
    testRequireAuth()
    {
        testcase("Require Auth - Implicit Pseudo-account authorization");
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Env env(*this, all_);
        Vault vault{env};

        env.fund(XRP(100'000), issuer, alice);
        env.close();

        auto asset = MPTTester({
            .env = env,
            .issuer = issuer,
            .holders = {alice},
            .flags = kMptDexFlags | tfMPTRequireAuth | tfMPTCanClawback | tfMPTCanLock,
            .authHolder = true,
        });

        env(pay(issuer, alice, asset(100'000)));
        env.close();

        // Alice is not authorized, can still create the vault
        asset.authorize({.account = issuer, .holder = alice, .flags = tfMPTUnauthorize});
        auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(tx);
        env.close();

        auto const le = env.le(vaultKeylet);
        VaultInfo vaultInfo = [&] {
            if (BEAST_EXPECT(le))
                return VaultInfo{asset, vaultKeylet.key, le->at(sfAccount)};
            return VaultInfo{asset, {}, {}};
        }();
        if (vaultInfo.vaultID == UInt256{})
            return;

        // Can't unauthorize Vault pseudo-account
        asset.authorize({
            .account = issuer,
            .holder = vaultInfo.pseudoAccount,
            .flags = tfMPTUnauthorize,
            .err = tecNO_PERMISSION,
        });

        auto const forUnauthAuth = [&](auto&& doTx) {
            for (auto const flag : {tfMPTUnauthorize, 0u})
            {
                asset.authorize({.account = issuer, .holder = alice, .flags = flag});
                env.close();
                doTx(flag == 0);
                env.close();
            }
        };

        // Can't deposit into Vault if the vault owner is not authorized
        forUnauthAuth([&](bool authorized) {
            auto const err = !authorized ? Ter(tecNO_AUTH) : Ter(tesSUCCESS);
            env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = asset(51)}),
                err);
        });

        // Can't withdraw from Vault if the vault owner is not authorized
        forUnauthAuth([&](bool authorized) {
            auto const err = !authorized ? Ter(tecNO_AUTH) : Ter(tesSUCCESS);
            env(vault.withdraw({.depositor = alice, .id = vaultKeylet.key, .amount = asset(1)}),
                err);
        });

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        // Can create LoanBroker if the vault owner is not authorized
        forUnauthAuth([&](auto) { env(set(alice, vaultInfo.vaultID)); });

        auto const broker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return;
        Account const brokerPseudo("pseudo", broker->at(sfAccount));

        // Can't unauthorize LoanBroker pseudo-account
        asset.authorize({
            .account = issuer,
            .holder = brokerPseudo,
            .flags = tfMPTUnauthorize,
            .err = tecNO_PERMISSION,
        });

        // Can't cover deposit into Vault if the vault owner is not authorized
        forUnauthAuth([&](bool authorized) {
            auto const err = !authorized ? Ter(tecNO_AUTH) : Ter(tesSUCCESS);
            env(coverDeposit(alice, brokerKeylet.key, vaultInfo.asset(10)), err);
        });

        // Can't cover withdraw from Vault if the vault owner is not authorized
        forUnauthAuth([&](bool authorized) {
            auto const err = !authorized ? Ter(tecNO_AUTH) : Ter(tesSUCCESS);
            env(coverWithdraw(alice, brokerKeylet.key, vaultInfo.asset(5)), err);
        });

        // Issuer can always cover clawback. The holder authorization is n/a.
        forUnauthAuth([&](bool) {
            env(coverClawback(issuer),
                kLoanBrokerId(brokerKeylet.key),
                kAmount(vaultInfo.asset(1)));
        });
    }

    void
    testLoanBrokerSetDebtMaximum()
    {
        testcase("testLoanBrokerSetDebtMaximum");
        using namespace jtx;
        using namespace loan_broker;
        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Env env(*this, all_);
        Vault const vault{env};

        env.fund(XRP(100'000), issuer, alice);
        env.close();

        PrettyAsset const asset = [&] {
            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
            env.close();
            PrettyAsset const mptAsset = mptt["MPT"];
            mptt.authorize({.account = alice});
            env.close();
            return mptAsset;
        }();

        env(pay(issuer, alice, asset(100'000)));
        env.close();

        auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(tx);
        env.close();
        auto const le = env.le(vaultKeylet);
        VaultInfo const vaultInfo = [&] {
            if (BEAST_EXPECT(le))
                return VaultInfo{asset, vaultKeylet.key, le->at(sfAccount)};
            return VaultInfo{asset, {}, {}};
        }();
        if (vaultInfo.vaultID == UInt256{})
            return;

        env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = asset(50)}));
        env.close();

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultInfo.vaultID));
        env.close();

        Account const borrower{"borrower"};
        env.fund(XRP(1'000), borrower);
        env(loan::set(borrower, brokerKeylet.key, asset(50).value()),
            Sig(sfCounterpartySignature, alice),
            Fee(env.current()->fees().base * 2));
        auto const broker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return;

        BEAST_EXPECT(broker->at(sfDebtTotal) == 50);
        auto const debtTotal = broker->at(sfDebtTotal);

        auto tx2 = set(alice, vaultInfo.vaultID);
        tx2[sfLoanBrokerID] = to_string(brokerKeylet.key);
        tx2[sfDebtMaximum] = debtTotal - 1;
        env(tx2, Ter(tecLIMIT_EXCEEDED));

        tx2[sfDebtMaximum] = debtTotal + 1;
        env(tx2, Ter(tesSUCCESS));

        tx2[sfDebtMaximum] = 0;
        env(tx2, Ter(tesSUCCESS));

        tx2[sfDebtMaximum] = json::Value::kMaxInt;
        env(tx2, Ter(tesSUCCESS));

        {
            auto const dm = power(2, 64) - 1;
            BEAST_EXPECT(dm > kMaxMpTokenAmount);
            tx2[sfDebtMaximum] = dm;
            env(tx2, Ter(temINVALID));
        }

        env.setParseFailureExpected(true);
        try
        {
            tx2[sfDebtMaximum] = "9223372036854775808";
            env(tx2, Ter(temINVALID));
            // should throw in parser
            fail();
        }
        catch (std::exception const& e)
        {
            BEAST_EXPECT(
                std::string(e.what()) ==
                "invalidParamsField 'tx_json.DebtMaximum' has invalid data.");
        }
        env.setParseFailureExpected(false);

        if (Number::getMantissaScale() >= MantissaRange::MantissaScale::Large330)
        {
            // For the Large330 scale, 2^63 rounds _down_ to Number::kMaxRep
            {
                auto const dm = power(2, 63);
                BEAST_EXPECTS(dm == kMaxMpTokenAmount, to_string(dm));
                tx2[sfDebtMaximum] = dm;
                env(tx2, Ter(tesSUCCESS));
            }

            {
                auto const dm = power(2, 63) + Number{1, -1};
                BEAST_EXPECTS(dm == kMaxMpTokenAmount, to_string(dm));
                tx2[sfDebtMaximum] = dm;
                env(tx2, Ter(tesSUCCESS));
            }

            {
                auto const dm = power(2, 63) - 1;
                BEAST_EXPECTS(dm < kMaxMpTokenAmount, to_string(dm));
                tx2[sfDebtMaximum] = dm;
                env(tx2, Ter(tesSUCCESS));
            }

            {
                auto const dm = power(2, 63) - 3;
                BEAST_EXPECTS(dm < kMaxMpTokenAmount, to_string(dm));
                tx2[sfDebtMaximum] = dm;
                env(tx2, Ter(tesSUCCESS));
            }

            {
                auto const dm = power(2, 63) + 3;
                BEAST_EXPECTS(dm > kMaxMpTokenAmount, to_string(dm));
                tx2[sfDebtMaximum] = dm;
                env(tx2, Ter(temINVALID));
            }
        }
        else
        {
            // For other scales, 2^63 rounds _up_ to Number::kMaxRepUp. Subtracting 1 rounds up
            // again.
            {
                auto const dm = power(2, 63) - 1;
                BEAST_EXPECTS(dm > kMaxMpTokenAmount, to_string(dm));
                tx2[sfDebtMaximum] = dm;
                env(tx2, Ter(temINVALID));
            }

            {
                auto const dm = power(2, 63) - 3;
                BEAST_EXPECTS(dm == kMaxMpTokenAmount, to_string(dm));
                tx2[sfDebtMaximum] = dm;
                env(tx2, Ter(tesSUCCESS));
            }
        }

        {
            auto const dm = 2 * (power(2, 62) - 1) + 1;
            BEAST_EXPECTS(dm == kMaxMpTokenAmount, to_string(dm));
            tx2[sfDebtMaximum] = dm;
            env(tx2, Ter(tesSUCCESS));
        }

        tx2[sfDebtMaximum] = Number{9223372036854775807, 0};
        env(tx2, Ter(tesSUCCESS));
    }

    void
    testRIPD4323()
    {
        testcase << "RIPD-4323";
        using namespace jtx;
        Account const issuer("issuer");
        Account const holder("holder");
        Account const& broker = issuer;

        auto const test = [&](auto&& getToken) {
            Env env(*this, all_);

            env.fund(XRP(1'000), issuer, holder);
            env.close();

            auto const [token, deposit, err] = getToken(env);

            Vault const vault(env);
            auto const [tx, keylet] = vault.create({.owner = broker, .asset = token.asset()});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = broker, .id = keylet.key, .amount = deposit}),
                Ter(err));
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(broker, SeqProxy::rawSequence(env.seq(broker)));

            env(loan_broker::set(broker, keylet.key));
            env.close();

            env(loan_broker::coverDeposit(broker, brokerKeylet.key, deposit), Ter(err));
            env.close();
        };

        test([&](Env&) {
            // issuer can issue any amount
            auto const token = issuer["IOU"];
            return std::make_tuple(token, token(1'000), tesSUCCESS);
        });
        std::vector<std::tuple<
            std::uint64_t,                 // pay to holder
            std::optional<std::uint64_t>,  // max amount
            std::uint64_t,                 // deposit amount
            TER>>                          // expected error
            const mptTests = {
                // issuer can issue up to 2'000 tokens
                {2'000, 4'000, 1'000, tesSUCCESS},
                // issuer can issue 500 tokens (250 VaultDeposit +
                // 250 LoanBrokerCoverDeposit)
                {2'000, 2'500, 250, tesSUCCESS},
                // issuer can issue 500 tokens (250 VaultDeposit +
                // 250 LoanBrokerCoverDeposit). MaximumAmount is default.
                {kMaxMpTokenAmount - 500, std::nullopt, 250, tesSUCCESS},
                // issuer can issue 500, and fails on depositing 1'000
                {2'000, 2'500, 1'000, tecINSUFFICIENT_FUNDS},
                // issuer has already issued MaximumAmount
                {2'000, 2'000, 1'000, tecINSUFFICIENT_FUNDS},
                // issuer has already issued MaximumAmount. MaximumAmount is
                // default.
                {kMaxMpTokenAmount, std::nullopt, 250, tecINSUFFICIENT_FUNDS},
        };
        for (auto const& [pay, max, deposit, err] : mptTests)
        {
            test([&](Env& env) -> std::tuple<MPT, PrettyAmount, TER> {
                MPT const token = MPTTester({
                    .env = env,
                    .issuer = issuer,
                    .holders = {holder},
                    .pay = pay,
                    .flags = kMptDexFlags,
                    .maxAmt = max,
                });
                return std::make_tuple(token, token(deposit), err);
            });
        }
    }

    void
    testAmB06VaultFreezeCheckMissing()
    {
        testcase << "RIPD-4466 - LoanBrokerSet disallows frozen vaults";
        using namespace jtx;
        Env env(*this, all_);

        Account const issuer{"issuer"}, lender{"lender"}, borrower{"borrower"};
        env.fund(XRP(20'000), issuer, lender, borrower);
        auto const iou = issuer["IOU"];

        Vault const vault{env};
        auto [tx, vaultKeylet] = vault.create({.owner = lender, .asset = iou.asset()});
        env(tx);
        env.close();

        // Get vault pseudo-account and FREEZE it
        auto const vaultSle = env.le(vaultKeylet);
        auto const vaultPseudo = vaultSle->at(sfAccount);
        auto const vaultPseudoAcct = Account("VaultPseudo", vaultPseudo);
        env(trust(issuer, vaultPseudoAcct["IOU"](0), tfSetFreeze));

        env(loan_broker::set(lender, vaultKeylet.key), Ter(tecFROZEN));
    }

    void
    testLoanBrokerDeleteLockedMPT(FeatureBitset features)
    {
        testcase << "LoanBrokerDelete - locked broker pseudo-account MPT";
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer("issuer");
        Account const alice("alice");

        auto const withFix = features[fixCleanup3_2_0];
        Env env(*this, features);
        env.fund(XRP(100'000), issuer, alice);
        env.close();

        // Create MPT with locking enabled
        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});

        PrettyAsset const mpt{mptt.issuanceID()};

        // Fund alice
        mptt.authorize({.account = alice});
        env.close();
        env(pay(issuer, alice, mpt(100'000)));
        env.close();

        // Create vault
        Vault const vault{env};
        auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = mpt});
        env(tx);
        env.close();

        // Deposit into vault
        env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = mpt(10'000)}));
        env.close();

        // Create loan broker
        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultKeylet.key));
        env.close();

        // Deposit cover
        env(coverDeposit(alice, brokerKeylet.key, mpt(5'000).value()));
        env.close();

        // Verify cover is deposited
        auto const broker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return;
        BEAST_EXPECT(broker->at(sfCoverAvailable) > 0);

        // Get the broker pseudo-account ID
        auto const brokerPseudoID = broker->at(sfAccount);

        // Verify the broker pseudo-account has an MPToken
        auto const pseudoMptKey = keylet::mptoken(mptt.issuanceID(), brokerPseudoID);
        auto const pseudoMpt = env.le(pseudoMptKey);
        if (!BEAST_EXPECT(pseudoMpt))
            return;

        // Issuer locks the broker pseudo-account's individual MPToken
        {
            json::Value jv;
            jv[jss::Account] = issuer.human();
            jv[sfMPTokenIssuanceID] = to_string(mptt.issuanceID());
            jv[jss::Holder] = toBase58(brokerPseudoID);
            jv[jss::TransactionType] = jss::MPTokenIssuanceSet;
            jv[jss::Flags] = tfMPTLock;
            env(jv);
            env.close();
        }

        // Verify the pseudo-account's MPToken is now locked
        {
            auto const sle = env.le(pseudoMptKey);
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECT(sle->isFlag(lsfMPTLocked));
        }

        // Record alice's balance before deletion
        auto const aliceBalanceBefore = env.balance(alice, mpt);

        // With fixCleanup3_2_0, preclaim() checks the broker pseudo-account's
        // freeze/lock state via checkFrozen(), so deletion is blocked.
        // Without the fix, the check is missing and the locked cover is
        // returned to the owner.
        if (withFix)
        {
            env(del(alice, brokerKeylet.key), Ter(tecLOCKED));
            env.close();

            // Verify the broker is not deleted
            BEAST_EXPECT(env.le(brokerKeylet) != nullptr);

            // Verify alice did not receive the cover despite the lock
            auto const aliceBalanceAfter = env.balance(alice, mpt);
            BEAST_EXPECT(aliceBalanceAfter == aliceBalanceBefore);

            // Verify the locked MPToken was not deleted
            BEAST_EXPECT(env.le(pseudoMptKey) != nullptr);
        }
        else
        {
            env(del(alice, brokerKeylet.key), Ter(tesSUCCESS));
            env.close();

            // Verify the broker is deleted
            BEAST_EXPECT(env.le(brokerKeylet) == nullptr);

            // Verify alice received the cover despite the lock
            auto const aliceBalanceAfter = env.balance(alice, mpt);
            BEAST_EXPECT(aliceBalanceAfter > aliceBalanceBefore);

            // Verify the locked MPToken was deleted
            BEAST_EXPECT(env.le(pseudoMptKey) == nullptr);
        }
    }

    // LoanBrokerDelete should succeed even when an unrelated third party
    // holds a confidential balance. The broker pseudo-account carries no
    // confidential fields of its own, but pre-fixCleanup3_5_0 the erase
    // was rejected.
    void
    testLoanBrokerDeleteConfidentialCOA(FeatureBitset features)
    {
        testcase << "LoanBrokerDelete - unrelated confidential holder";
        using namespace jtx;
        using namespace loan_broker;

        auto const withFix = features[fixCleanup3_5_0];

        Account const issuer("issuer");
        Account const alice("alice");
        // carol holds the same MPT but has no relationship to the vault, the
        // broker, or alice.
        Account const carol("carol");

        for (bool const carolConverts : {false, true})
        {
            Env env(*this, features);
            env.fund(XRP(100'000), issuer, alice, carol);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanTransfer | tfMPTCanHoldConfidentialBalance});

            PrettyAsset const mpt{mptt.issuanceID()};

            mptt.authorize({.account = alice});
            mptt.authorize({.account = carol});
            env(pay(issuer, alice, mpt(100'000)));
            env(pay(issuer, carol, mpt(100)));
            env.close();

            // The issuer must publish an encryption key before any holder can
            // convert into confidential form.
            mptt.generateKeyPair(issuer);
            mptt.set({.account = issuer, .issuerPubKey = mptt.getPubKey(issuer)});

            Vault const vault{env};
            auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = mpt});
            env(tx);
            env.close();

            env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = mpt(10'000)}));
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            env(coverDeposit(alice, brokerKeylet.key, mpt(5'000).value()));
            env.close();

            auto const broker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(broker))
                return;
            BEAST_EXPECT(broker->at(sfCoverAvailable) > 0);

            auto const brokerPseudoID = broker->at(sfAccount);
            auto const pseudoMptKey = keylet::mptoken(mptt.issuanceID(), brokerPseudoID);
            if (!BEAST_EXPECT(env.le(pseudoMptKey)))
                return;

            // The broker pseudo-account has no signing key, so it can never
            // submit a confidential transaction and its MPToken holds none of
            // the four ciphertext fields.
            Account const brokerHolder("broker", brokerPseudoID);
            BEAST_EXPECT(!mptt.getEncryptedBalance(brokerHolder, MPTTester::holderEncryptedInbox));
            BEAST_EXPECT(
                !mptt.getEncryptedBalance(brokerHolder, MPTTester::holderEncryptedSpending));
            BEAST_EXPECT(
                !mptt.getEncryptedBalance(brokerHolder, MPTTester::issuerEncryptedBalance));
            BEAST_EXPECT(
                !mptt.getEncryptedBalance(brokerHolder, MPTTester::auditorEncryptedBalance));

            if (carolConverts)
            {
                mptt.generateKeyPair(carol);
                mptt.convert({.account = carol, .amt = 1, .holderPubKey = mptt.getPubKey(carol)});
            }

            BEAST_EXPECT(mptt.getIssuanceConfidentialBalance() == (carolConverts ? 1 : 0));

            if (carolConverts && !withFix)
            {
                // The cover is non-zero at the start of the transaction, so
                // the erase is flagged and carol's COA rejects it.
                env(del(alice, brokerKeylet.key), Ter(tecINVARIANT_FAILED));
                env.close();
                BEAST_EXPECT(env.le(brokerKeylet) != nullptr);
                BEAST_EXPECT(env.le(pseudoMptKey) != nullptr);

                // Draining the cover in an earlier transaction leaves the
                // MPToken's pre-transaction balance at zero, which sidesteps
                // the flag entirely.
                env(coverWithdraw(alice, brokerKeylet.key, mpt(5'000).value()));
                env.close();
            }

            // With the fix the balance is read at erase time, so returning
            // the cover and deleting the broker in one transaction succeeds
            // regardless of carol's confidential balance.
            env(del(alice, brokerKeylet.key));
            env.close();
            BEAST_EXPECT(env.le(brokerKeylet) == nullptr);
            BEAST_EXPECT(env.le(pseudoMptKey) == nullptr);
        }
    }

    // Alice creates a vault over `asset`, deposits 10'000 into it and creates a broker for it.
    // A nonzero `cover` also goes into the broker as first-loss cover.
    static Keylet
    createBroker(
        jtx::Env& env,
        jtx::Account const& alice,
        jtx::PrettyAsset const& asset,
        std::int64_t cover)
    {
        using namespace jtx;
        using namespace loan_broker;

        Vault const vault{env};
        auto const [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(tx);
        env.close();
        env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = asset(10'000)}));
        env.close();

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultKeylet.key));
        env.close();

        if (cover != 0)
        {
            env(coverDeposit(alice, brokerKeylet.key, asset(cover).value()));
            env.close();
        }
        return brokerKeylet;
    }

    // Leaves alice `incrementsShort` owner reserve increments below her current reserve.
    // Fees can be paid out of the reserve, which is how she gets below it.
    static void
    leaveBelowReserve(
        jtx::Env& env,
        jtx::Account const& alice,
        jtx::Account const& sink,
        int incrementsShort)
    {
        using namespace jtx;

        auto const fee = env.current()->fees().base;
        env(pay(
            alice,
            sink,
            env.balance(alice) - accountReserve(*env.current(), alice.id(), env.journal) - fee));
        if (incrementsShort > 0)
            env(noop(alice), Fee(env.current()->fees().increment * incrementsShort));
        env.close();
    }

    // Expected LoanBrokerDelete results by which of fixCleanup3_5_0 and fixCleanup3_4_0 are on.
    struct ExpectedByCleanup
    {
        TER both;
        TER only34;
        TER only35;
        TER neither;
    };

    // The four combinations of fixCleanup3_5_0 and fixCleanup3_4_0 on top of `features`, each with
    // its name and expected result.
    static std::vector<std::tuple<std::string, FeatureBitset, TER>>
    cleanupRuns(FeatureBitset features, ExpectedByCleanup const& expected)
    {
        return {
            {"Cleanup3.5 and Cleanup3.4", features, expected.both},
            {"Cleanup3.4 only", features - fixCleanup3_5_0, expected.only34},
            {"Cleanup3.5 only", features - fixCleanup3_4_0, expected.only35},
            {
                "neither Cleanup3.5 nor Cleanup3.4",
                features - fixCleanup3_5_0 - fixCleanup3_4_0,
                expected.neither,
            },
        };
    }

    // Alice deletes her broker. On success she gets the remaining cover, in a holding that is
    // created only if she has none and the cover is not empty. On failure her broker, balance,
    // holding and owner count stay as they were.
    void
    deleteBrokerAndCheck(
        jtx::Env& env,
        jtx::Account const& alice,
        jtx::PrettyAsset const& asset,
        Keylet const& brokerKeylet,
        TER expected)
    {
        using namespace jtx;

        auto const broker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return;
        STAmount const cover{asset.raw(), broker->at(sfCoverAvailable)};
        STAmount const balanceBefore = env.balance(alice, asset);
        auto const ownerCountBefore = env.ownerCount(alice);
        bool const hadHolding = holdingExists(*env.current(), alice.id(), asset);

        env(loan_broker::del(alice, brokerKeylet.key), Ter(expected));
        env.close();

        if (isTesSuccess(expected))
        {
            BEAST_EXPECT(!env.le(brokerKeylet));
            BEAST_EXPECT(env.balance(alice, asset) == balanceBefore + cover);
            bool const createsHolding = !hadHolding && cover != beast::kZero;
            BEAST_EXPECT(
                holdingExists(*env.current(), alice.id(), asset) == (hadHolding || createsHolding));
            // The broker and its pseudo-account are released, a new holding is counted.
            BEAST_EXPECT(env.ownerCount(alice) == ownerCountBefore - 2 + (createsHolding ? 1 : 0));
        }
        else
        {
            BEAST_EXPECT(env.le(brokerKeylet));
            BEAST_EXPECT(env.balance(alice, asset) == balanceBefore);
            BEAST_EXPECT(holdingExists(*env.current(), alice.id(), asset) == hadHolding);
            BEAST_EXPECT(env.ownerCount(alice) == ownerCountBefore);
        }
    }

    void
    testLoanBrokerDeleteFrozenIOU(FeatureBitset features)
    {
        testcase << "LoanBrokerDelete - frozen broker pseudo-account IOU";
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer("issuer");
        Account const alice("alice");

        auto const withFix = features[fixCleanup3_2_0];
        std::string logs;
        Env env(*this, features, std::make_unique<CaptureLogs>(&logs));
        env.fund(XRP(100'000), issuer, alice);
        env.close();

        auto const iou = issuer["IOU"];

        // Set up trust lines and fund alice
        env(trust(alice, iou(1'000'000)));
        env.close();
        env(pay(issuer, alice, iou(100'000)));
        env.close();

        auto const brokerKeylet = createBroker(env, alice, iou, 5'000);

        // Verify cover is deposited
        auto const broker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return;
        BEAST_EXPECT(broker->at(sfCoverAvailable) > 0);

        // Get the broker pseudo-account
        auto const brokerPseudoID = broker->at(sfAccount);
        auto const brokerPseudo = Account("BrokerPseudo", brokerPseudoID);

        // Issuer freezes the broker pseudo-account's trust line
        env(trust(issuer, brokerPseudo["IOU"](0), tfSetFreeze));
        env.close();

        // Record alice's balance before deletion attempt
        auto const aliceBalanceBefore = env.balance(alice, iou);

        // With fixCleanup3_2_0, preclaim() checks the broker
        // pseudo-account's freeze state via checkFrozen(), so
        // deletion is blocked early with tecFROZEN.
        // Without the fix, preclaim() does not check the pseudo-account,
        // but the TransfersNotFrozen invariant catches the frozen transfer
        // in doApply() and fails with tecINVARIANT_FAILED.
        // Either way, the broker survives and alice's balance is unchanged.
        if (withFix)
        {
            env(del(alice, brokerKeylet.key), Ter(tecFROZEN));
        }
        else
        {
            env(del(alice, brokerKeylet.key), Ter(tecINVARIANT_FAILED));
        }
        env.close();

        // Broker still exists
        BEAST_EXPECT(env.le(brokerKeylet) != nullptr);

        // Alice's balance unchanged
        auto const aliceBalanceAfter = env.balance(alice, iou);
        BEAST_EXPECT(aliceBalanceAfter == aliceBalanceBefore);
    }

    // Alice puts all her IOU into a vault and the cover of her broker, changes something about the
    // line the cover would be paid to, and deletes the broker.
    void
    testLoanBrokerDeleteCoverPayoutIOU()
    {
        using namespace jtx;

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        auto const iou = issuer["IOU"];

        using IssuerStep = std::function<void(Env&)>;
        using Step = std::function<void(Env&, Keylet const& broker)>;
        struct Case
        {
            std::string name;
            // Runs before alice trusts the issuer.
            IssuerStep setupIssuer = {};  // NOLINT(readability-redundant-member-init)
            Step beforeCover = {};        // NOLINT(readability-redundant-member-init)
            Step beforeDelete = {};       // NOLINT(readability-redundant-member-init)
            ExpectedByCleanup expected;
            Step afterDelete = {};  // NOLINT(readability-redundant-member-init)
        };

        auto const defaultRipple = [&](Env& env) {
            env(fset(issuer, asfDefaultRipple));
            env.close();
        };
        // With DefaultRipple set, canTransfer passes and only authorization decides.
        auto const requireAuth = [&](Env& env) {
            env(fset(issuer, asfRequireAuth));
            defaultRipple(env);
            env(trust(issuer, iou(0), alice, tfSetfAuth));
            env.close();
        };

        // Alice spent her whole balance, so zeroing the limit deletes her line.
        // The cover payout would have to recreate it.
        auto const deleteOwnerLine = [&](Env& env, Keylet const&) {
            env(trust(alice, iou(0)));
            env.close();
            BEAST_EXPECT(!env.le(keylet::trustLine(alice.id(), iou.issue())));
        };

        std::vector<Case> const cases{
            {
                .name = "non-rippling owner line",
                // Rippling can be blocked on the pseudo-account line only while it is empty.
                .beforeCover =
                    [&](Env& env, Keylet const& broker) {
                        Account const brokerPseudo{"BrokerPseudo", env.le(broker)->at(sfAccount)};
                        env(trust(issuer, brokerPseudo["IOU"](0), tfSetNoRipple));
                        env.close();
                    },
                .beforeDelete =
                    [&](Env& env, Keylet const&) {
                        env(trust(issuer, alice["IOU"](0), tfSetNoRipple));
                        env.close();
                    },
                .expected =
                    {
                        .both = terNO_RIPPLE,
                        .only34 = tesSUCCESS,
                        .only35 = terNO_RIPPLE,
                        .neither = tesSUCCESS,
                    },
            },
            {
                .name = "owner line deleted",
                .setupIssuer = defaultRipple,
                .beforeDelete =
                    [&](Env& env, Keylet const& broker) {
                        deleteOwnerLine(env, broker);
                        env(fset(alice, asfDefaultRipple));
                        env.close();
                    },
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tesSUCCESS,
                        .only35 = tesSUCCESS,
                        .neither = tesSUCCESS,
                    },
                // Pre-Cleanup3.5 the recreated line takes NoRipple from alice's DefaultRipple.
                // Post-Cleanup3.5 it always has NoRipple, as on a withdrawal to self.
                .afterDelete =
                    [&](Env& env, Keylet const&) {
                        auto const line = env.le(keylet::trustLine(alice.id(), iou.issue()));
                        if (!BEAST_EXPECT(line))
                            return;
                        auto const noRipple =
                            alice.id() > issuer.id() ? lsfHighNoRipple : lsfLowNoRipple;
                        BEAST_EXPECT(
                            line->isFlag(noRipple) ==
                            env.current()->rules().enabled(fixCleanup3_5_0));
                    },
            },
            {
                .name = "owner line deleted, issuer clears DefaultRipple",
                .setupIssuer = defaultRipple,
                .beforeDelete =
                    [&](Env& env, Keylet const& broker) {
                        deleteOwnerLine(env, broker);
                        env(fclear(issuer, asfDefaultRipple));
                        env.close();
                    },
                .expected =
                    {
                        .both = terNO_RIPPLE,
                        .only34 = tesSUCCESS,
                        .only35 = terNO_RIPPLE,
                        .neither = tesSUCCESS,
                    },
            },
            // Lines that exist keep rippling, so the cover can still be paid out.
            {
                .name = "issuer clears DefaultRipple",
                .setupIssuer = defaultRipple,
                .beforeDelete =
                    [&](Env& env, Keylet const&) {
                        env(fclear(issuer, asfDefaultRipple));
                        env.close();
                    },
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tesSUCCESS,
                        .only35 = tesSUCCESS,
                        .neither = tesSUCCESS,
                    },
            },
            {
                .name = "owner line deleted, owner below reserve",
                .setupIssuer = defaultRipple,
                .beforeDelete =
                    [&](Env& env, Keylet const& broker) {
                        deleteOwnerLine(env, broker);
                        // Still short after the broker's reserve is released.
                        leaveBelowReserve(env, alice, issuer, 2);
                    },
                .expected =
                    {
                        .both = tecNO_LINE_INSUF_RESERVE,
                        .only34 = tesSUCCESS,
                        .only35 = tecNO_LINE_INSUF_RESERVE,
                        .neither = tesSUCCESS,
                    },
            },
            {
                .name = "owner line deleted, issuer requires auth",
                .setupIssuer = requireAuth,
                .beforeDelete = deleteOwnerLine,
                .expected =
                    {
                        .both = tecNO_LINE,
                        .only34 = tesSUCCESS,
                        .only35 = tecNO_LINE,
                        .neither = tesSUCCESS,
                    },
            },
            // The issuer cannot revoke IOU authorization, but a recreated line starts unauthorized.
            {
                .name = "owner line recreated unauthorized",
                .setupIssuer = requireAuth,
                .beforeDelete =
                    [&](Env& env, Keylet const& broker) {
                        deleteOwnerLine(env, broker);
                        env(trust(alice, iou(10'000)));
                        env.close();
                        auto const line = env.le(keylet::trustLine(alice.id(), iou.issue()));
                        if (BEAST_EXPECT(line))
                        {
                            BEAST_EXPECT(
                                !line->isFlag(alice.id() > issuer.id() ? lsfLowAuth : lsfHighAuth));
                        }
                    },
                .expected =
                    {
                        .both = tecNO_AUTH,
                        .only34 = tesSUCCESS,
                        .only35 = tecNO_AUTH,
                        .neither = tesSUCCESS,
                    },
            },
            // Nothing is paid out, so no line is needed.
            {
                .name = "zero cover, owner line deleted",
                .setupIssuer = defaultRipple,
                .beforeDelete =
                    [&](Env& env, Keylet const& broker) {
                        env(loan_broker::coverWithdraw(alice, broker.key, iou(5'000)));
                        env(pay(alice, issuer, iou(5'000)));
                        env.close();
                        deleteOwnerLine(env, broker);
                    },
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tesSUCCESS,
                        .only35 = tesSUCCESS,
                        .neither = tesSUCCESS,
                    },
            },
        };

        for (auto const& c : cases)
        {
            for (auto const& [amendments, features, expected] : cleanupRuns(all_, c.expected))
            {
                testcase << "LoanBrokerDelete - IOU " << c.name << ", " << amendments;

                Env env(*this, features);
                env.fund(XRP(100'000), issuer, alice);
                env.close();

                if (c.setupIssuer)
                    c.setupIssuer(env);
                env(trust(alice, iou(15'000)));
                env.close();
                env(pay(issuer, alice, iou(15'000)));
                env.close();

                auto const broker = createBroker(env, alice, iou, 0);
                if (c.beforeCover)
                    c.beforeCover(env, broker);
                env(loan_broker::coverDeposit(alice, broker.key, iou(5'000)));
                env.close();
                BEAST_EXPECT(env.balance(alice, iou) == beast::kZero);

                if (c.beforeDelete)
                    c.beforeDelete(env, broker);
                deleteBrokerAndCheck(env, alice, iou, broker, expected);
                if (c.afterDelete)
                    c.afterDelete(env, broker);
            }
        }
    }

    void
    testLoanBrokerDeleteRequireAuthMPT(FeatureBitset features)
    {
        testcase << "LoanBrokerDelete - auth-required broker pseudo-account MPT "
                 << (features[fixCleanup3_4_0] ? "post-fix" : "pre-fix");
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer("issuer");
        Account const alice("alice");

        Env env(*this, features);
        env.fund(XRP(100'000), issuer, alice);
        env.close();

        // Create an auth-required MPT and authorize alice as a holder. The
        // broker pseudo-account's cover MPToken is auto-created later
        // (addEmptyHolding -> authorizeMPToken) with lsfMPTAuthorized clear;
        // the pseudo-account is implicitly authorized to hold any MPT
        // regardless of that flag.
        auto const tester = MPTTester({
            .env = env,
            .issuer = issuer,
            .holders = {alice},
            .pay = 20'000,
            .flags = tfMPTRequireAuth | tfMPTCanTransfer,
            .authHolder = true,
        });

        PrettyAsset const mpt{tester.issuanceID()};

        auto const brokerKeylet = createBroker(env, alice, mpt, 5'000);

        // Verify cover is deposited
        auto const broker = env.le(brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return;
        BEAST_EXPECT(broker->at(sfCoverAvailable) > 0);

        // Get the broker pseudo-account
        auto const brokerPseudoID = broker->at(sfAccount);

        // Verify the broker pseudo-account has an MPToken, and that it was
        // never explicitly authorized (issuer cannot authorize a
        // pseudo-account holder; see MPTokenAuthorize::preclaim).
        auto const pseudoMptKey = keylet::mptoken(tester.issuanceID(), brokerPseudoID);
        auto const pseudoMpt = env.le(pseudoMptKey);
        if (!BEAST_EXPECT(pseudoMpt))
            return;
        BEAST_EXPECT(!pseudoMpt->isFlag(lsfMPTAuthorized));

        // Record alice's balance before deletion
        auto const aliceBalanceBefore = env.balance(alice, mpt);

        // LoanBrokerDelete sends the remaining cover out of the broker pseudo-account, deletes its
        // now-empty MPToken, and erases the pseudo AccountRoot. Before the fix,
        // ValidMPTTransfer::isAuthorized evaluates isPseudoAccount() on the post-transaction view
        // (where the pseudo-account is already gone) and falls back to the MPToken's
        // lsfMPTAuthorized flag, which was never set, so the invariant treats the broker as an
        // unauthorized sender and the whole transaction fails once fixCleanup3_4_0 makes the check
        // enforcing.
        env(del(alice, brokerKeylet.key), Ter(tesSUCCESS));
        env.close();

        // Broker and its pseudo-account MPToken are gone
        BEAST_EXPECT(env.le(brokerKeylet) == nullptr);
        BEAST_EXPECT(env.le(pseudoMptKey) == nullptr);

        // Alice received the cover
        auto const aliceBalanceAfter = env.balance(alice, mpt);
        BEAST_EXPECT(aliceBalanceAfter > aliceBalanceBefore);
    }

    // Alice puts all her MPT into a vault and 5'000 of cover for her broker, changes something
    // about her MPToken or her reserve, and deletes the broker.
    void
    testLoanBrokerDeleteCoverPayoutMPT()
    {
        using namespace jtx;

        Account const issuer("issuer");
        Account const alice("alice");

        using Step = std::function<void(Env&, MPTTester&, Keylet const& broker)>;
        struct Case
        {
            std::string name;
            std::uint32_t flags = tfMPTCanTransfer;
            Step beforeDelete;
            ExpectedByCleanup expected;
        };

        auto const unauthorizeOwner = [&](Env&, MPTTester& mpt, Keylet const&) {
            mpt.authorize({.account = issuer, .holder = alice, .flags = tfMPTUnauthorize});
        };
        // Alice spent her whole balance, so she can delete her MPToken.
        auto const deleteOwnerMPToken = [&](Env& env, MPTTester& mpt, Keylet const&) {
            mpt.authorize({.account = alice, .flags = tfMPTUnauthorize});
            BEAST_EXPECT(!env.le(keylet::mptoken(mpt.issuanceID(), alice.id())));
        };
        // Alice takes her cover back and returns it to the issuer, which empties her MPToken.
        auto const withdrawCoverAndDeleteMPToken =
            [&](Env& env, MPTTester& mpt, Keylet const& broker) {
                PrettyAsset const asset{mpt.issuanceID()};
                env(loan_broker::coverWithdraw(alice, broker.key, asset(5'000).value()));
                env(pay(alice, issuer, asset(5'000)));
                env.close();
                deleteOwnerMPToken(env, mpt, broker);
            };

        std::vector<Case> const cases{
            // Cleanup3.5 rejects the payout in preclaim. Before it, the enforcing
            // ValidMPTTransfer invariant of Cleanup3.4 is the only thing that catches it.
            {
                .name = "owner unauthorized",
                .flags = tfMPTRequireAuth | tfMPTCanTransfer,
                .beforeDelete = unauthorizeOwner,
                .expected =
                    {
                        .both = tecNO_AUTH,
                        .only34 = tecINVARIANT_FAILED,
                        .only35 = tecNO_AUTH,
                        .neither = tesSUCCESS,
                    },
            },
            // Nothing is paid out, so the owner's authorization does not matter.
            {
                .name = "owner unauthorized, zero cover",
                .flags = tfMPTRequireAuth | tfMPTCanTransfer | tfMPTCanClawback,
                .beforeDelete =
                    [&](Env& env, MPTTester& mpt, Keylet const& broker) {
                        unauthorizeOwner(env, mpt, broker);
                        env(loan_broker::coverClawback(issuer),
                            loan_broker::kLoanBrokerId(broker.key),
                            kAmount(PrettyAsset{mpt.issuanceID()}(5'000)));
                        env.close();
                        BEAST_EXPECT(env.le(broker)->at(sfCoverAvailable) == beast::kZero);
                    },
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tesSUCCESS,
                        .only35 = tesSUCCESS,
                        .neither = tesSUCCESS,
                    },
            },
            // Pre-Cleanup3.5 the payout fails, and alice has to authorize the MPT again first.
            // Post-Cleanup3.5 the payout creates her MPToken.
            {
                .name = "owner MPToken deleted",
                .beforeDelete = deleteOwnerMPToken,
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tecNO_AUTH,
                        .only35 = tesSUCCESS,
                        .neither = tecNO_AUTH,
                    },
            },
            // The new MPToken fits only because the broker's reserve is released before it is
            // created.
            {
                .name = "owner MPToken deleted, owner at reserve",
                .beforeDelete =
                    [&](Env& env, MPTTester& mpt, Keylet const& broker) {
                        deleteOwnerMPToken(env, mpt, broker);
                        leaveBelowReserve(env, alice, issuer, 0);
                    },
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tecNO_AUTH,
                        .only35 = tesSUCCESS,
                        .neither = tecNO_AUTH,
                    },
            },
            {
                .name = "owner MPToken deleted, owner below reserve",
                .beforeDelete =
                    [&](Env& env, MPTTester& mpt, Keylet const& broker) {
                        deleteOwnerMPToken(env, mpt, broker);
                        // Still short after the broker's reserve is released.
                        leaveBelowReserve(env, alice, issuer, 2);
                    },
                .expected =
                    {
                        .both = tecINSUFFICIENT_RESERVE,
                        .only34 = tecNO_AUTH,
                        .only35 = tecINSUFFICIENT_RESERVE,
                        .neither = tecNO_AUTH,
                    },
            },
            // Nothing is paid out, so no MPToken is needed.
            {
                .name = "zero cover, owner MPToken deleted",
                .beforeDelete = withdrawCoverAndDeleteMPToken,
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tesSUCCESS,
                        .only35 = tesSUCCESS,
                        .neither = tesSUCCESS,
                    },
            },
            // Nothing is paid out, so the reserve does not matter.
            {
                .name = "zero cover, owner MPToken deleted, owner below reserve",
                .beforeDelete =
                    [&](Env& env, MPTTester& mpt, Keylet const& broker) {
                        withdrawCoverAndDeleteMPToken(env, mpt, broker);
                        leaveBelowReserve(env, alice, issuer, 2);
                    },
                .expected =
                    {
                        .both = tesSUCCESS,
                        .only34 = tesSUCCESS,
                        .only35 = tesSUCCESS,
                        .neither = tesSUCCESS,
                    },
            },
        };

        // featureMPTokensV2 independently makes ValidMPTTransfer enforcing,
        // but it is not enabled on real networks. Exclude it so Cleanup3.4
        // alone determines whether the invariant rejects the transfer.
        auto const features = all_ - featureMPTokensV2;

        for (auto const& c : cases)
        {
            for (auto const& [amendments, runFeatures, expected] :
                 cleanupRuns(features, c.expected))
            {
                testcase << "LoanBrokerDelete - MPT " << c.name << ", " << amendments;

                // Hides the expected invariant failure from the log.
                std::string logs;
                Env env(*this, runFeatures, std::make_unique<CaptureLogs>(&logs));
                env.fund(XRP(100'000), issuer, alice);
                env.close();

                MPTTester mpt({
                    .env = env,
                    .issuer = issuer,
                    .holders = {alice},
                    .pay = 15'000,
                    .flags = c.flags,
                    .authHolder = (c.flags & tfMPTRequireAuth) != 0,
                });
                PrettyAsset const asset{mpt.issuanceID()};

                auto const broker = createBroker(env, alice, asset, 5'000);
                c.beforeDelete(env, mpt, broker);
                deleteBrokerAndCheck(env, alice, asset, broker, expected);
            }
        }
    }

    void
    testCoverDepositFreezes()
    {
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer{"issuer"};
        Account const alice{"alice"};

        // === IOU ===
        {
            testcase("LoanBrokerCoverDeposit IOU freeze checks");
            Env env(*this, all_);
            Vault const vault{env};

            env.fund(XRP(100'000), issuer, alice);
            env(trust(alice, issuer["IOU"](1'000'000)));
            env.close();
            PrettyAsset const asset(issuer["IOU"]);
            env(pay(issuer, alice, asset(100'000)));
            env.close();

            auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
            env(tx);
            env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = asset(50)}));
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            auto const broker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(broker))
                return;
            Account const brokerPseudo("pseudo", broker->at(sfAccount));

            env(coverDeposit(alice, brokerKeylet.key, asset(10)));
            env.close();

            auto const runTests = [&] {
                auto const fix330Enabled = env.current()->rules().enabled(fixCleanup3_3_0);

                // Global freeze
                env(fset(issuer, asfGlobalFreeze));
                env(coverDeposit(alice, brokerKeylet.key, asset(1)), Ter(tecFROZEN));
                env(fclear(issuer, asfGlobalFreeze));

                // Source regular freeze
                env(trust(issuer, asset(0), alice, tfSetFreeze));
                env(coverDeposit(alice, brokerKeylet.key, asset(1)), Ter(tecFROZEN));
                env(trust(issuer, asset(0), alice, tfClearFreeze));

                // Source deep freeze
                env(trust(issuer, asset(0), alice, tfSetFreeze | tfSetDeepFreeze));
                env(coverDeposit(alice, brokerKeylet.key, asset(1)), Ter(tecFROZEN));
                env(trust(issuer, asset(0), alice, tfClearFreeze | tfClearDeepFreeze));

                // Pseudo regular freeze — post-fix blocks, pre-fix allows (BUG)
                TER const pseudoTer = fix330Enabled ? TER(tecFROZEN) : TER(tesSUCCESS);
                env(trust(issuer, asset(0), brokerPseudo, tfSetFreeze));
                env(coverDeposit(alice, brokerKeylet.key, asset(1)), Ter(pseudoTer));
                env(trust(issuer, asset(0), brokerPseudo, tfClearFreeze));

                // Pseudo deep freeze
                env(trust(issuer, asset(0), brokerPseudo, tfSetFreeze | tfSetDeepFreeze));
                env(coverDeposit(alice, brokerKeylet.key, asset(1)), Ter(tecFROZEN));
                env(trust(issuer, asset(0), brokerPseudo, tfClearFreeze | tfClearDeepFreeze));
            };

            runTests();
            env.disableFeature(fixCleanup3_3_0);
            runTests();
            env.enableFeature(fixCleanup3_3_0);
        }

        // === MPT ===
        {
            testcase("LoanBrokerCoverDeposit MPT lock checks");
            Env env(*this, all_);
            Vault const vault{env};

            env.fund(XRP(100'000), issuer, alice);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const mpt{mptt.issuanceID()};

            mptt.authorize({.account = alice});
            env(pay(issuer, alice, mpt(100'000)));
            env.close();

            auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = mpt});
            env(tx);
            env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = mpt(50)}));
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            auto const broker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(broker))
                return;
            Account const brokerPseudo("pseudo", broker->at(sfAccount));

            env(coverDeposit(alice, brokerKeylet.key, mpt(10)));
            env.close();

            // For MPT isDeepFrozen == isFrozen, so all locks block in
            // both pre- and post-fix. No behavioral difference.
            auto const runTests = [&] {
                // Global lock
                mptt.set({.flags = tfMPTLock});
                env.close();
                env(coverDeposit(alice, brokerKeylet.key, mpt(1)), Ter(tecLOCKED));
                mptt.set({.flags = tfMPTUnlock});
                env.close();

                // Source (alice) individual lock
                mptt.set({.holder = alice, .flags = tfMPTLock});
                env.close();
                env(coverDeposit(alice, brokerKeylet.key, mpt(1)), Ter(tecLOCKED));
                mptt.set({.holder = alice, .flags = tfMPTUnlock});
                env.close();

                // Pseudo individual lock
                mptt.set({.holder = brokerPseudo, .flags = tfMPTLock});
                env.close();
                env(coverDeposit(alice, brokerKeylet.key, mpt(1)), Ter(tecLOCKED));
                mptt.set({.holder = brokerPseudo, .flags = tfMPTUnlock});
                env.close();
            };

            runTests();
            env.disableFeature(fixCleanup3_3_0);
            runTests();
            env.enableFeature(fixCleanup3_3_0);
        }
    }

    // Focused demonstration: a cover-withdraw submitter under a regular
    // individual IOU freeze can still withdraw to themselves (self-withdrawal).
    //
    // Pre-fixCleanup3_3_0: the old code only checked the pseudo-account source
    // and the destination for deep-freeze; it did not check the submitter's
    // individual freeze at all. Self-withdrawal therefore always succeeded.
    // Post-fixCleanup3_3_0: checkWithdrawFreeze explicitly skips the submitter
    // freeze check when submitter == destination, preserving the same result.
    void
    testCoverWithdrawSelfWhileFrozen()
    {
        testcase("LoanBrokerCoverWithdraw IOU self-withdrawal while individually frozen");

        using namespace jtx;
        using namespace loan_broker;

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Account const dest{"dest"};
        Env env{*this, withoutLendingFix_};
        Vault const vault{env};

        env.fund(XRP(100'000), issuer, alice, dest);
        env(trust(alice, issuer["IOU"](1'000'000)));
        env(trust(dest, issuer["IOU"](1'000'000)));
        env.close();

        PrettyAsset const asset(issuer["IOU"]);
        env(pay(issuer, alice, asset(100'000)));
        env.close();

        auto [vaultTx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(vaultTx);
        env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = asset(50)}));
        env.close();

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultKeylet.key));
        env.close();

        env(coverDeposit(alice, brokerKeylet.key, asset(10)));
        env.close();

        auto const runTests = [&] {
            auto const fix330Enabled = env.current()->rules().enabled(fixCleanup3_3_0);

            // Set a regular individual freeze on alice's IOU trustline.
            env(trust(issuer, asset(0), alice, tfSetFreeze));
            env.close();

            // Self-withdrawal: submitter == destination (no sfDestination in tx).
            // Both pre- and post-fixCleanup3_3_0 this succeeds:
            //   pre-fix:  old code never checked the submitter's freeze.
            //   post-fix: checkWithdrawFreeze skips submitter when submitter==dst.
            env(coverWithdraw(alice, brokerKeylet.key, asset(1)), Ter(tesSUCCESS));

            // Withdrawal to a third party is blocked by the submitter freeze
            // under fixCleanup3_3_0; pre-fix it was not checked.
            env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                kDestination(dest),
                Ter(fix330Enabled ? TER(tecFROZEN) : TER(tesSUCCESS)));

            env(trust(issuer, asset(0), alice, tfClearFreeze));
            env.close();
        };

        runTests();
        env.disableFeature(fixCleanup3_3_0);
        runTests();
        env.enableFeature(fixCleanup3_3_0);
    }

    void
    testCoverWithdrawFreezes()
    {
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer{"issuer"};
        Account const alice{"alice"};

        // === IOU ===
        {
            testcase("LoanBrokerCoverWithdraw IOU freeze checks");
            Env env(*this, withoutLendingFix_);
            Vault const vault{env};

            env.fund(XRP(100'000), issuer, alice);
            env(trust(alice, issuer["IOU"](1'000'000)));
            env.close();
            PrettyAsset const asset(issuer["IOU"]);
            env(pay(issuer, alice, asset(100'000)));
            env.close();

            auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
            env(tx);
            env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = asset(50)}));
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            auto const broker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(broker))
                return;
            Account const brokerPseudo("pseudo", broker->at(sfAccount));

            env(coverDeposit(alice, brokerKeylet.key, asset(10)));
            env.close();

            Account const dest{"dest"};
            env.fund(XRP(1'000), dest);
            env(trust(dest, asset(1'000)));

            auto const runTests = [&] {
                auto const fix330Enabled = env.current()->rules().enabled(fixCleanup3_3_0);
                TER const expectedTec = fix330Enabled ? TER(tecFROZEN) : TER(tesSUCCESS);

                // Global freeze
                env(fset(issuer, asfGlobalFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(dest),
                    Ter(tecFROZEN));
                env(fclear(issuer, asfGlobalFreeze));

                // Source (pseudo) regular freeze
                env(trust(issuer, asset(0), brokerPseudo, tfSetFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(dest),
                    Ter(tecFROZEN));
                env(trust(issuer, asset(0), brokerPseudo, tfClearFreeze));

                // Source (pseudo) deep freeze
                env(trust(issuer, asset(0), brokerPseudo, tfSetFreeze | tfSetDeepFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(dest),
                    Ter(tecFROZEN));
                env(trust(issuer, asset(0), brokerPseudo, tfClearFreeze | tfClearDeepFreeze));

                // Submitter regular freeze → dest
                env(trust(issuer, asset(0), alice, tfSetFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(dest),
                    Ter(expectedTec));
                // Submitter regular freeze → self: always allowed
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)), Ter(tesSUCCESS));
                env(trust(issuer, asset(0), alice, tfClearFreeze));
                env(coverDeposit(
                    alice, brokerKeylet.key, asset(isTesSuccess(expectedTec) ? 2 : 1)));

                // Submitter deep freeze → dest
                env(trust(issuer, asset(0), alice, tfSetFreeze | tfSetDeepFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(dest),
                    Ter(expectedTec));
                // Submitter deep freeze → self: blocked (checkDeepFrozen)
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)), Ter(tecFROZEN));
                env(trust(issuer, asset(0), alice, tfClearFreeze | tfClearDeepFreeze));
                if (isTesSuccess(expectedTec))
                    env(coverDeposit(alice, brokerKeylet.key, asset(1)));

                // Destination regular freeze: only deep freeze blocks
                env(trust(issuer, asset(0), dest, tfSetFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(dest),
                    Ter(tesSUCCESS));
                env(trust(issuer, asset(0), dest, tfClearFreeze));
                env(coverDeposit(alice, brokerKeylet.key, asset(1)));

                // Destination deep freeze
                env(trust(issuer, asset(0), dest, tfSetFreeze | tfSetDeepFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(dest),
                    Ter(tecFROZEN));
                env(trust(issuer, asset(0), dest, tfClearFreeze | tfClearDeepFreeze));

                // Submitter frozen → issuer: bypasses all freeze checks
                env(trust(issuer, asset(0), alice, tfSetFreeze));
                env(coverWithdraw(alice, brokerKeylet.key, asset(1)),
                    kDestination(issuer),
                    Ter(tesSUCCESS));
                env(trust(issuer, asset(0), alice, tfClearFreeze));
                env(coverDeposit(alice, brokerKeylet.key, asset(1)));
            };

            runTests();
            env.disableFeature(fixCleanup3_3_0);
            runTests();
            env.enableFeature(fixCleanup3_3_0);
        }

        // === MPT ===
        {
            testcase("LoanBrokerCoverWithdraw MPT lock checks");
            Env env(*this, withoutLendingFix_);
            Vault const vault{env};

            env.fund(XRP(100'000), issuer, alice);
            env.close();

            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const mpt{mptt.issuanceID()};

            mptt.authorize({.account = alice});
            env(pay(issuer, alice, mpt(100'000)));
            env.close();

            auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = mpt});
            env(tx);
            env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = mpt(50)}));
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            auto const broker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(broker))
                return;
            Account const brokerPseudo("pseudo", broker->at(sfAccount));

            env(coverDeposit(alice, brokerKeylet.key, mpt(10)));
            env.close();

            Account const dest{"dest"};
            env.fund(XRP(1'000), dest);
            mptt.authorize({.account = dest});
            env.close();

            auto const runTests = [&] {
                auto const withFix = env.current()->rules().enabled(fixCleanup3_3_0);
                // Only submitter-to-dest differs: post-fix blocks, pre-fix
                // doesn't (BUG). All other locks block in both because for
                // MPT isDeepFrozen == isFrozen.
                TER const submitterToDest = withFix ? TER(tecLOCKED) : TER(tesSUCCESS);

                // Global lock
                mptt.set({.flags = tfMPTLock});
                env.close();
                env(coverWithdraw(alice, brokerKeylet.key, mpt(1)),
                    kDestination(dest),
                    Ter(tecLOCKED));
                mptt.set({.flags = tfMPTUnlock});
                env.close();

                // Source (pseudo) individual lock
                mptt.set({.holder = brokerPseudo, .flags = tfMPTLock});
                env.close();
                env(coverWithdraw(alice, brokerKeylet.key, mpt(1)),
                    kDestination(dest),
                    Ter(tecLOCKED));
                mptt.set({.holder = brokerPseudo, .flags = tfMPTUnlock});
                env.close();

                // Submitter individual lock → dest
                mptt.set({.holder = alice, .flags = tfMPTLock});
                env.close();
                env(coverWithdraw(alice, brokerKeylet.key, mpt(1)),
                    kDestination(dest),
                    Ter(submitterToDest));
                // Submitter individual lock → self: blocked
                env(coverWithdraw(alice, brokerKeylet.key, mpt(1)), Ter(tecLOCKED));
                mptt.set({.holder = alice, .flags = tfMPTUnlock});
                env.close();
                if (isTesSuccess(submitterToDest))
                    env(coverDeposit(alice, brokerKeylet.key, mpt(1)));
                env.close();

                // Dest individual lock: blocked
                mptt.set({.holder = dest, .flags = tfMPTLock});
                env.close();
                env(coverWithdraw(alice, brokerKeylet.key, mpt(1)),
                    kDestination(dest),
                    Ter(tecLOCKED));
                mptt.set({.holder = dest, .flags = tfMPTUnlock});
                env.close();

                // Submitter locked → issuer: bypasses all freeze checks
                mptt.set({.holder = alice, .flags = tfMPTLock});
                env.close();
                env(coverWithdraw(alice, brokerKeylet.key, mpt(1)),
                    kDestination(issuer),
                    Ter(tesSUCCESS));
                mptt.set({.holder = alice, .flags = tfMPTUnlock});
                env(coverDeposit(alice, brokerKeylet.key, mpt(1)));
                env.close();
            };

            runTests();
            env.disableFeature(fixCleanup3_3_0);
            runTests();
            env.enableFeature(fixCleanup3_3_0);
        }
    }

    void
    testRIPD4274IOU()
    {
        using namespace jtx;
        Account const issuer("broker");
        Account const broker("issuer");
        Account const dest("destination");
        auto const token = issuer["IOU"];

        enum class TrustState {
            RequireAuth,
            ZeroLimit,
            ReachedLimit,
            NearLimit,
            NoTrustLine,
        };

        auto const test = [&](TrustState trustState) {
            Env env(*this, withoutLendingFix_);

            testcase << "RIPD-4274 IOU with state: " << static_cast<int>(trustState);

            auto const setTrustLine = [&](Account const& acct, TrustState state) {
                switch (state)
                {
                    case TrustState::RequireAuth:
                        env(trust(issuer, token(0), acct, tfSetfAuth));
                        break;
                    case TrustState::ZeroLimit: {
                        auto jv = trust(acct, token(0));
                        // set QualityIn so that the trustline is not
                        // auto-deleted
                        jv[sfQualityIn] = 10'000'000;
                        env(jv);
                    }
                    break;
                    case TrustState::ReachedLimit: {
                        env(trust(acct, token(1'000)));
                        env(pay(issuer, acct, token(1'000)));
                        env.close();
                    }
                    break;
                    case TrustState::NearLimit: {
                        env(trust(acct, token(1'000)));
                        env(pay(issuer, acct, token(950)));
                        env.close();
                    }
                    break;
                    case TrustState::NoTrustLine:
                        // don't create a trustline
                        break;
                    default:
                        BEAST_EXPECT(false);
                }
                env.close();
            };

            env.fund(XRP(1'000), issuer, broker, dest);
            env.close();

            if (trustState == TrustState::RequireAuth)
            {
                env(fset(issuer, asfRequireAuth));
                env.close();

                setTrustLine(broker, TrustState::RequireAuth);
            }

            setTrustLine(dest, trustState);

            env(trust(broker, token(2'000), 0));
            env(pay(issuer, broker, token(2'000)));
            env.close();

            Vault const vault(env);
            auto const [tx, keylet] = vault.create({.owner = broker, .asset = token.asset()});
            env(tx);
            env.close();

            // Test Vault withdraw
            env(vault.deposit({.depositor = broker, .id = keylet.key, .amount = token(1'000)}));
            env.close();

            env(vault.withdraw({.depositor = broker, .id = keylet.key, .amount = token(1'000)}),
                loan_broker::kDestination(dest),
                Ter(std::ignore));
            BEAST_EXPECT(env.ter() == tecNO_LINE);
            env.close();

            env(vault.withdraw({.depositor = broker, .id = keylet.key, .amount = token(1'000)}));

            // Test LoanBroker withdraw
            auto const brokerKeylet =
                keylet::loanBroker(broker, SeqProxy::rawSequence(env.seq(broker)));

            env(loan_broker::set(broker, keylet.key));
            env.close();

            env(loan_broker::coverDeposit(broker, brokerKeylet.key, token(1'000)));
            env.close();

            env(loan_broker::coverWithdraw(broker, brokerKeylet.key, token(100)),
                loan_broker::kDestination(dest),
                Ter(std::ignore));
            BEAST_EXPECT(env.ter() == tecNO_LINE);
            env.close();

            // Clearing RequireAuth shouldn't change the result
            if (trustState == TrustState::RequireAuth)
            {
                env(fclear(issuer, asfRequireAuth));
                env.close();

                env(loan_broker::coverWithdraw(broker, brokerKeylet.key, token(100)),
                    loan_broker::kDestination(dest),
                    Ter(std::ignore));
                BEAST_EXPECT(env.ter() == tecNO_LINE);
                env.close();
            }
        };

        test(TrustState::RequireAuth);
        test(TrustState::ZeroLimit);
        test(TrustState::ReachedLimit);
        test(TrustState::NearLimit);
        test(TrustState::NoTrustLine);
    }

    void
    testRIPD4274MPT()
    {
        using namespace jtx;
        Account const issuer("broker");
        Account const broker("issuer");
        Account const dest("destination");

        enum class MPTState {
            RequireAuth,
            ReachedMAX,
            NoMPT,
        };

        auto const test = [&](MPTState mptState) {
            Env env(*this, withoutLendingFix_);

            testcase << "RIPD-4274 MPT with state: " << static_cast<int>(mptState);

            env.fund(XRP(1'000), issuer, broker, dest);
            env.close();

            auto const maybeToken = [&] -> std::optional<MPT> {
                switch (mptState)
                {
                    case MPTState::RequireAuth: {
                        auto tester = MPTTester({
                            .env = env,
                            .issuer = issuer,
                            .holders = {broker, dest},
                            .pay = 2'000,
                            .flags = kMptDexFlags | tfMPTRequireAuth,
                            .authHolder = true,
                            .maxAmt = 5'000,
                        });
                        // unauthorize dest
                        tester.authorize(
                            {.account = issuer, .holder = dest, .flags = tfMPTUnauthorize});
                        return tester;
                    }
                    case MPTState::ReachedMAX: {
                        auto tester = MPTTester({
                            .env = env,
                            .issuer = issuer,
                            .holders = {broker, dest},
                            .pay = 2'000,
                            .flags = kMptDexFlags,
                            .maxAmt = 4'000,
                        });
                        BEAST_EXPECT(env.balance(issuer, tester) == tester(-4'000));
                        return tester;
                    }
                    case MPTState::NoMPT: {
                        return MPTTester({
                            .env = env,
                            .issuer = issuer,
                            .holders = {broker},
                            .pay = 2'000,
                            .flags = kMptDexFlags,
                            .maxAmt = 4'000,
                        });
                    }
                    default:
                        return std::nullopt;
                }
            }();
            if (!BEAST_EXPECT(maybeToken))
                return;

            auto const& token = *maybeToken;

            Vault const vault(env);
            auto const [tx, keylet] = vault.create({.owner = broker, .asset = token.asset()});
            env(tx);
            env.close();

            // Test Vault withdraw
            env(vault.deposit({.depositor = broker, .id = keylet.key, .amount = token(1'000)}));
            env.close();

            env(vault.withdraw({.depositor = broker, .id = keylet.key, .amount = token(1'000)}),
                loan_broker::kDestination(dest),
                Ter(std::ignore));

            // Shouldn't fail if at MaximumAmount since no new tokens are issued
            TER const err = mptState == MPTState::ReachedMAX ? TER(tesSUCCESS) : tecNO_AUTH;
            BEAST_EXPECT(env.ter() == err);
            env.close();

            if (!isTesSuccess(err))
            {
                env(vault.withdraw(
                    {.depositor = broker, .id = keylet.key, .amount = token(1'000)}));
            }

            // Test LoanBroker withdraw
            auto const brokerKeylet =
                keylet::loanBroker(broker, SeqProxy::rawSequence(env.seq(broker)));

            env(loan_broker::set(broker, keylet.key));
            env.close();

            env(loan_broker::coverDeposit(broker, brokerKeylet.key, token(1'000)));
            env.close();

            env(loan_broker::coverWithdraw(broker, brokerKeylet.key, token(100)),
                loan_broker::kDestination(dest),
                Ter(std::ignore));
            BEAST_EXPECT(env.ter() == err);
            env.close();
        };

        test(MPTState::RequireAuth);
        test(MPTState::ReachedMAX);
        test(MPTState::NoMPT);
    }

    void
    testRIPD4274()
    {
        testRIPD4274IOU();
        testRIPD4274MPT();
    }

    void
    testCoverWithdrawCredentialDepositPreauth(FeatureBitset features)
    {
        testcase(
            std::string{"CoverWithdraw with credential-based deposit preauth "} +
            (features[fixCleanup3_4_0] ? "post-fix" : "pre-fix"));
        using namespace jtx;
        using namespace std::chrono_literals;

        bool const fix340Enabled = features[fixCleanup3_4_0];

        Env env(*this, features);

        Account const broker{"broker"};
        Account const dest{"dest"};
        Account const credIssuer{"credIssuer"};
        char const credType[] = "abcde";

        env.fund(XRP(10'000), broker, dest, credIssuer);
        env(fset(dest, asfDepositAuth));
        env.close();

        PrettyAsset const asset{xrpIssue(), 1'000'000};

        Vault const vault(env);
        auto const [vaultTx, vaultKeylet] = vault.create({.owner = broker, .asset = asset});
        env(vaultTx);
        env.close();

        env(vault.deposit({.depositor = broker, .id = vaultKeylet.key, .amount = asset(1'000)}));
        env.close();

        auto const brokerKeylet =
            keylet::loanBroker(broker.id(), SeqProxy::rawSequence(env.seq(broker)));
        env(loan_broker::set(broker, vaultKeylet.key));
        env.close();

        env(loan_broker::coverDeposit(broker, brokerKeylet.key, asset(500)));
        env.close();

        auto const coverWithdrawToDest = [&] {
            return loan_broker::coverWithdraw(broker, brokerKeylet.key, asset(10));
        };

        // Without any preauth, coverWithdraw to dest fails
        env(coverWithdrawToDest(), loan_broker::kDestination(dest), Ter{tecNO_PERMISSION});
        env.close();

        // Issue and accept a credential for the broker (with expiration)
        auto jv = credentials::create(broker, credIssuer, credType);
        std::uint32_t const expiration =
            env.current()->header().parentCloseTime.time_since_epoch().count() + 100;
        jv[sfExpiration.jsonName] = expiration;
        env(jv);
        env(credentials::accept(broker, credIssuer, credType));
        env.close();

        auto const credKeylet = credentials::keylet(broker, credIssuer, credType);
        auto const credIdx =
            credentials::ledgerEntry(env, broker, credIssuer, credType)[jss::result][jss::index]
                .asString();

        // dest authorizes deposits from holders of credentials issued by credIssuer
        env(deposit::authCredentials(dest, {{.issuer = credIssuer, .credType = credType}}));
        env.close();

        // Without supplying credentials, still fails
        env(coverWithdrawToDest(), loan_broker::kDestination(dest), Ter{tecNO_PERMISSION});
        env.close();

        if (!fix340Enabled)
        {
            // Pre-fix: sfCredentialIDs in LoanBrokerCoverWithdraw is disabled
            env(coverWithdrawToDest(),
                loan_broker::kDestination(dest),
                credentials::Ids({credIdx}),
                Ter{temDISABLED});
            env.close();
            return;
        }

        // With credentials, succeeds
        env(coverWithdrawToDest(), loan_broker::kDestination(dest), credentials::Ids({credIdx}));
        env.close();

        // Bad credential id is rejected
        std::string const invalidIdx =
            "0E0B04ED60588A758B67E21FBBE95AC5A63598BA951761DC0EC9C08D7E01E034";
        env(coverWithdrawToDest(),
            loan_broker::kDestination(dest),
            credentials::Ids({invalidIdx}),
            Ter{tecBAD_CREDENTIALS});
        env.close();

        // Malformed credential array (duplicates) is rejected by checkFields
        env(coverWithdrawToDest(),
            loan_broker::kDestination(dest),
            credentials::Ids({credIdx, credIdx}),
            Ter{temMALFORMED});
        env.close();

        // Valid credential not authorized by dest hits authorizedDepositPreauth error path
        char const credType2[] = "fghij";
        env(credentials::create(broker, credIssuer, credType2));
        env(credentials::accept(broker, credIssuer, credType2));
        env.close();
        auto const credIdx2 =
            credentials::ledgerEntry(env, broker, credIssuer, credType2)[jss::result][jss::index]
                .asString();
        env(coverWithdrawToDest(),
            loan_broker::kDestination(dest),
            credentials::Ids({credIdx2}),
            Ter{tecNO_PERMISSION});
        env.close();

        // Advance time past expiration: credentials yield tecEXPIRED and are deleted
        env.close(150s);
        BEAST_EXPECT(env.le(credKeylet));
        env(coverWithdrawToDest(),
            loan_broker::kDestination(dest),
            credentials::Ids({credIdx}),
            Ter{tecEXPIRED});
        env.close();
        BEAST_EXPECT(!env.le(credKeylet));
    }

    void
    testFixedPrecisionCover()
    {
        using namespace jtx;
        using namespace loan_broker;

        testcase("FixedPrecision LoanBroker cover and DebtMaximum grid");

        FeatureBitset const fixedPrecision{all_ | featureLendingProtocolV1_1};
        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Env env{*this, fixedPrecision};
        env.fund(XRP(100'000), issuer, alice);
        env.close();
        env(fset(issuer, asfAllowTrustLineClawback));
        env.close();

        PrettyAsset const iou = issuer["IOU"];
        env(trust(alice, iou(Number{10, 10})));
        env(pay(issuer, alice, iou(Number{10, 9})));

        Vault const vault{env};
        [[maybe_unused]] auto [createTx, vaultKeylet, subscriptionDate] =
            vault.createClosedEnded({.owner = alice, .asset = iou});
        createTx[sfScale] = 6;
        env(createTx);
        env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = iou(100)}));
        vault.closePastSubscription(subscriptionDate);

        env(set(alice, vaultKeylet.key), kDebtMaximum(Number{15, -7}), Ter(tecPRECISION_LOSS));

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultKeylet.key), kDebtMaximum(Number{1, -6}));

        // The grid check runs on update too, not just create.
        env(set(alice, vaultKeylet.key),
            kLoanBrokerId(brokerKeylet.key),
            kDebtMaximum(Number{15, -7}),
            Ter(tecPRECISION_LOSS));
        env(set(alice, vaultKeylet.key),
            kLoanBrokerId(brokerKeylet.key),
            kDebtMaximum(Number{2, -6}));
        env(set(alice, vaultKeylet.key),
            kLoanBrokerId(brokerKeylet.key),
            kDebtMaximum(Number{1, -6}));

        auto const coverAvailable = [&] {
            auto const broker = env.le(brokerKeylet);
            BEAST_EXPECT(broker);
            return broker ? broker->at(sfCoverAvailable) : Number{0};
        };
        auto const pseudoBalance = [&] {
            auto const broker = env.le(brokerKeylet);
            BEAST_EXPECT(broker);
            return broker
                ? Number(env.balance(Account{"pseudo", broker->at(sfAccount)}, iou).value())
                : Number{0};
        };
        auto const aliceBalance = [&] { return Number(env.balance(alice, iou).value()); };

        env(coverDeposit(alice, brokerKeylet.key, iou(Number{1, -7})), Ter(tecPRECISION_LOSS));

        Number const openLimit{9, 9};
        {
            Number const coverBefore = coverAvailable();
            Number const aliceBefore = aliceBalance();
            Number const pseudoBefore = pseudoBalance();
            env(coverDeposit(alice, brokerKeylet.key, iou(Number{18, -7})));
            Number const credited = coverAvailable() - coverBefore;
            BEAST_EXPECT(credited == (Number{1, -6}));
            BEAST_EXPECT(aliceBefore - aliceBalance() == credited);
            BEAST_EXPECT(pseudoBalance() - pseudoBefore == credited);
        }
        env(coverDeposit(alice, brokerKeylet.key, iou(openLimit - Number{1, -6})));
        env(coverDeposit(alice, brokerKeylet.key, iou(Number{1, -6})), Ter(tecLIMIT_EXCEEDED));

        BEAST_EXPECT(coverAvailable() == openLimit);

        {
            Number const coverBefore = coverAvailable();
            Number const aliceBefore = aliceBalance();
            Number const pseudoBefore = pseudoBalance();
            env(coverWithdraw(alice, brokerKeylet.key, iou(Number{18, -7})));
            Number const debited = coverBefore - coverAvailable();
            BEAST_EXPECT((coverAvailable() == openLimit - Number{1, -6}));
            BEAST_EXPECT(aliceBalance() - aliceBefore == debited);
            BEAST_EXPECT(pseudoBefore - pseudoBalance() == debited);
        }

        {
            Number const coverBefore = coverAvailable();
            Number const pseudoBefore = pseudoBalance();
            env(coverClawback(issuer),
                kLoanBrokerId(brokerKeylet.key),
                kAmount(iou(Number{18, -7})));
            Number const debited = coverBefore - coverAvailable();
            BEAST_EXPECT((coverAvailable() == openLimit - Number{2, -6}));
            BEAST_EXPECT(pseudoBefore - pseudoBalance() == debited);
        }

        env(coverWithdraw(alice, brokerKeylet.key, iou(Number{1, -7})), Ter(tecPRECISION_LOSS));
        env(coverClawback(issuer),
            kLoanBrokerId(brokerKeylet.key),
            kAmount(iou(Number{1, -7})),
            Ter(tecPRECISION_LOSS));

        env(coverClawback(issuer), kLoanBrokerId(brokerKeylet.key));
        BEAST_EXPECT((coverAvailable() == Number{0}));
        BEAST_EXPECT(pseudoBalance() == Number{0});

        {
            testcase("FixedPrecision LoanBroker cover: XRP");
            [[maybe_unused]] auto [xrpTx, xrpVault, xrpSub] =
                vault.createClosedEnded({.owner = alice, .asset = xrpIssue()});
            env(xrpTx);
            auto const xrpBroker =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, xrpVault.key));
            // Integral asset: a fractional-drop DebtMaximum is off the base
            // grid (scale 0) on the update path too.
            env(set(alice, xrpVault.key),
                kLoanBrokerId(xrpBroker.key),
                kDebtMaximum(Number{5, -1}),
                Ter(tecPRECISION_LOSS));
            env(coverDeposit(alice, xrpBroker.key, XRP(10)));
            env(coverWithdraw(alice, xrpBroker.key, XRP(1)));
        }

        {
            testcase("FixedPrecision LoanBroker cover: MPT");
            MPTTester mptt{env, issuer, kMptInitNoFund};
            mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
            PrettyAsset const mpt = mptt["MPT"];
            mptt.authorize({.account = alice});
            env(pay(issuer, alice, mpt(100)));
            [[maybe_unused]] auto [mptTx, mptVault, mptSub] =
                vault.createClosedEnded({.owner = alice, .asset = mpt});
            env(mptTx);
            auto const mptBroker =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, mptVault.key));
            env(coverDeposit(alice, mptBroker.key, mpt(10).value()));
            env(coverWithdraw(alice, mptBroker.key, mpt(1).value()));
            env(coverClawback(issuer), kLoanBrokerId(mptBroker.key), kAmount(mpt(1)));
        }
    }

    // Without fixLendingProtocolV1_2, a FixedPrecision cover withdrawal to a
    // third party is checked against the rounded amount actually sent: 1.8e-6
    // rounds to 1e-6, which fits bob's 1.5e-6 limit even though the requested
    // amount does not.
    void
    testFixedPrecisionCoverThirdPartyRounded()
    {
        using namespace jtx;
        using namespace loan_broker;

        testcase("FixedPrecision LoanBroker cover third-party withdrawal rounding");

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Account const bob{"bob"};
        // As in 3.5.0, LendingProtocolV1_3 makes the vault FixedPrecision.
        Env env{
            *this,
            (all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_3) -
                fixLendingProtocolV1_2};
        env.fund(XRP(100'000), issuer, alice, bob);
        env.close();

        PrettyAsset const iou = issuer["IOU"];
        env(trust(alice, iou(Number{10, 10})));
        env(trust(bob, iou(Number{15, -7})));
        env(pay(issuer, alice, iou(Number{10, 9})));

        Vault const vault{env};
        [[maybe_unused]] auto [createTx, vaultKeylet, subscriptionDate] =
            vault.createClosedEnded({.owner = alice, .asset = iou});
        createTx[sfScale] = 6;
        env(createTx);
        env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = iou(100)}));
        vault.closePastSubscription(subscriptionDate);
        auto const vaultSle = env.le(vaultKeylet);
        BEAST_EXPECT(vaultSle && getVaultVersion(vaultSle) == VaultVersion::FixedPrecision);

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultKeylet.key));
        env(coverDeposit(alice, brokerKeylet.key, iou(10)));
        env.close();

        auto const brokerBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerBefore))
            return;
        Number const coverBefore = brokerBefore->at(sfCoverAvailable);

        env(coverWithdraw(alice, brokerKeylet.key, iou(Number{18, -7})), kDestination(bob));
        env.close();

        auto const brokerAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerAfter))
            return;
        BEAST_EXPECT(coverBefore - brokerAfter->at(sfCoverAvailable) == (Number{1, -6}));
        BEAST_EXPECT(Number(env.balance(bob, iou).value()) == (Number{1, -6}));
    }

    // Cover credit and debit stay exact at the 16-digit grid boundary and at
    // the Open-limit cusp. None of these cases coarsens the live grid: the
    // first two land one base unit (10^-Scale) below a power of ten, the
    // third lands one base unit below the Open limit (9 * 10^(15 - Scale),
    // not a power of ten). Since liveScale floors at the base exponent for
    // any representable value, the posterior grid never actually gets finer
    // for these cases; this test only pins exactness of the round trip.
    void
    testFixedPrecisionCoverExactAtGridBoundaries()
    {
        using namespace jtx;
        using namespace loan_broker;

        testcase("FixedPrecision LoanBroker cover: exact round trip at grid boundaries");

        FeatureBitset const fixedPrecision{all_ | featureLendingProtocolV1_1};

        struct Case
        {
            std::uint8_t scale = 0;
            Number before;
        };
        std::array<Case, 3> const cases{
            {
                {.scale = 3, .before = Number{9'999, -3}},
                {.scale = 6, .before = Number{999'999'999'999, -6}},
                {.scale = 6, .before = Number{8'999'999'999'999'999, -6}},
            },
        };

        for (auto const& c : cases)
        {
            Account const issuer{"issuer"};
            Account const alice{"alice"};
            Env env{*this, fixedPrecision};
            env.fund(XRP(100'000), issuer, alice);
            env.close();

            // Below 10^10, so alice's balance moves in steps of at most 10^-6 and every deposit
            // here is debited from it in full.
            PrettyAsset const iou = issuer["IOU"];
            env(trust(alice, iou(Number{1, 10})));
            env(pay(issuer, alice, iou(Number{95, 8})));
            env.close();

            Vault const vault{env};
            [[maybe_unused]] auto [createTx, vaultKeylet, subscriptionDate] =
                vault.createClosedEnded({.owner = alice, .asset = iou});
            createTx[sfScale] = c.scale;
            env(createTx);
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            Number const unit{1, -static_cast<int>(c.scale)};

            auto const coverAvailable = [&] {
                auto const broker = env.le(brokerKeylet);
                BEAST_EXPECT(broker);
                return broker ? Number(broker->at(sfCoverAvailable)) : Number{0};
            };
            auto const pseudoBalance = [&] {
                auto const broker = env.le(brokerKeylet);
                BEAST_EXPECT(broker);
                return broker
                    ? Number(env.balance(Account{"pseudo", broker->at(sfAccount)}, iou).value())
                    : Number{0};
            };

            env(coverDeposit(alice, brokerKeylet.key, iou(c.before)));
            env.close();
            BEAST_EXPECT(coverAvailable() == c.before);
            BEAST_EXPECT(pseudoBalance() == c.before);

            // Crosses the power of ten.
            env(coverDeposit(alice, brokerKeylet.key, iou(unit)));
            env.close();
            BEAST_EXPECT(coverAvailable() == c.before + unit);
            BEAST_EXPECT(pseudoBalance() == c.before + unit);

            // The same unit comes back out, and both balances return exactly.
            env(coverWithdraw(alice, brokerKeylet.key, iou(unit)));
            env.close();
            BEAST_EXPECT(coverAvailable() == c.before);
            BEAST_EXPECT(pseudoBalance() == c.before);
        }
    }

    // Creates a closed-ended FixedPrecision vault for the asset with 1,000
    // units from owner, and a broker with the given cover. Returns the
    // broker's keylet.
    static Keylet
    createFixedPrecisionBrokerWithCover(
        jtx::Env& env,
        jtx::Account const& owner,
        jtx::PrettyAsset const& asset,
        STAmount const& cover)
    {
        using namespace jtx;
        using namespace loan_broker;

        Vault const vault{env};
        [[maybe_unused]] auto [createTx, vaultKeylet, subscriptionDate] =
            vault.createClosedEnded({.owner = owner, .asset = asset});
        env(createTx);
        env(vault.deposit({.depositor = owner, .id = vaultKeylet.key, .amount = asset(1'000)}));
        env.close();
        vault.closePastSubscription(subscriptionDate);

        Keylet const brokerKeylet =
            keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
        env(set(owner, vaultKeylet.key));
        env(coverDeposit(owner, brokerKeylet.key, cover));
        env.close();
        return brokerKeylet;
    }

    // LoanBrokerCoverDeposit checks the deposit against the Open limit before
    // it checks the depositor's balance, so CoverAvailable plus the deposit
    // can pass the largest XRP amount, 10^17 drops. The check cannot build
    // such a sum as an XRP amount.
    //
    // Pre-fixLendingProtocolV1_2: the exception escapes the transactor and the
    // transaction fails with tefEXCEPTION.
    // Post-fixLendingProtocolV1_2: the transaction fails with tecLIMIT_EXCEEDED, the
    // same result as a deposit that is only above the Open limit.
    void
    testFixedPrecisionCoverDepositAboveXrpRange()
    {
        using namespace jtx;
        using namespace loan_broker;

        auto const runScenario = [this](FeatureBitset const& features, TER expected) {
            // Arrange: an XRP vault and a broker with a cover of 1 drop.
            Env env{*this, features};
            Account const alice{"alice"};
            env.fund(XRP(10'000'000), alice);
            env.close();
            PrettyAsset const xrp{xrpIssue()};
            Keylet const brokerKeylet =
                createFixedPrecisionBrokerWithCover(env, alice, xrp, drops(1));

            // Act and Assert: a deposit that takes the cover to 10^17 drops
            // is above the Open limit, with and without the amendment.
            env(coverDeposit(alice, brokerKeylet.key, drops(99'999'999'999'999'999)),
                Ter(tecLIMIT_EXCEEDED));
            // One drop more takes the cover to 10^17 + 1 drops.
            env(coverDeposit(alice, brokerKeylet.key, drops(100'000'000'000'000'000)),
                Ter(expected));
            BEAST_EXPECT(env.le(brokerKeylet)->at(sfCoverAvailable) == Number{1});
        };

        FeatureBitset const fixedPrecision =
            all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_3;
        testcase(
            "LoanBrokerCoverDeposit cover above the largest XRP amount "
            "(pre-fixLendingProtocolV1_2)");
        runScenario(fixedPrecision - fixLendingProtocolV1_2, tefEXCEPTION);
        testcase(
            "LoanBrokerCoverDeposit cover above the largest XRP amount "
            "(post-fixLendingProtocolV1_2)");
        runScenario(fixedPrecision, tecLIMIT_EXCEEDED);
    }

    // The MPT counterpart of testFixedPrecisionCoverDepositAboveXrpRange. The
    // largest MPT amount is 2^63 - 1, and a cover above it overflows the
    // conversion to an MPT amount.
    //
    // Pre-fixLendingProtocolV1_2: the transaction fails with tefEXCEPTION.
    // Post-fixLendingProtocolV1_2: the transaction fails with tecLIMIT_EXCEEDED.
    void
    testFixedPrecisionCoverDepositAboveMptRange()
    {
        using namespace jtx;
        using namespace loan_broker;

        auto const runScenario = [this](FeatureBitset const& features, TER expected) {
            // Arrange: an MPT vault and a broker with a cover of 2 units.
            Env env{*this, features};
            Account const issuer{"issuer"};
            Account const alice{"alice"};
            env.fund(XRP(100'000), issuer, alice);
            env.close();
            MPT const mpt = MPTTester({
                .env = env,
                .issuer = issuer,
                .holders = {alice},
                .pay = 20'000,
                .flags = tfMPTCanTransfer,
            });
            PrettyAsset const asset{mpt};
            Keylet const brokerKeylet =
                createFixedPrecisionBrokerWithCover(env, alice, asset, asset(2));

            // Act and Assert: a deposit that takes the cover to 2^63 - 1
            // units is above the Open limit, with and without the amendment.
            STAmount const toLargest{asset.raw(), std::uint64_t{9'223'372'036'854'775'805ULL}};
            env(coverDeposit(alice, brokerKeylet.key, toLargest), Ter(tecLIMIT_EXCEEDED));
            // Two units more take the cover to 2^63 + 1 units.
            STAmount const pastLargest{asset.raw(), std::uint64_t{9'223'372'036'854'775'807ULL}};
            env(coverDeposit(alice, brokerKeylet.key, pastLargest), Ter(expected));
            BEAST_EXPECT(env.le(brokerKeylet)->at(sfCoverAvailable) == Number{2});
        };

        FeatureBitset const fixedPrecision =
            all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_3;
        testcase(
            "LoanBrokerCoverDeposit cover above the largest MPT amount "
            "(pre-fixLendingProtocolV1_2)");
        runScenario(fixedPrecision - fixLendingProtocolV1_2, tefEXCEPTION);
        testcase(
            "LoanBrokerCoverDeposit cover above the largest MPT amount "
            "(post-fixLendingProtocolV1_2)");
        runScenario(fixedPrecision, tecLIMIT_EXCEEDED);
    }

    // A cover deposit the depositor's trust line cannot represent: the owner holds about 10^15 IOU,
    // so its balance moves in steps of 0.1, while 0.001 is on the cover's grid. With
    // fixLendingProtocolV1_2 the deposit fails with tecPRECISION_LOSS on every vault version.
    // Before it, the cover is credited while the owner's balance stays where it was. A
    // normal-size deposit is the control.
    void
    testCoverDepositBelowDepositorScale()
    {
        using namespace jtx;
        using namespace loan_broker;

        auto const run = [&](VaultVersion version, bool fixEnabled) {
            std::string const versionName = [&] {
                switch (version)
                {
                    case VaultVersion::Legacy:
                        return "Legacy";
                    case VaultVersion::CashBasis:
                        return "CashBasis";
                    case VaultVersion::FixedPrecision:
                        return "FixedPrecision";
                }
                return "unknown";  // LCOV_EXCL_LINE
            }();
            testcase(
                "Cover deposit below the depositor's scale (" + versionName +
                (fixEnabled ? ", post-fixLendingProtocolV1_2)" : ", pre-fixLendingProtocolV1_2)"));

            // Legacy: no LendingProtocolV1_1, open-ended vault. CashBasis: LendingProtocolV1_1,
            // with fixLendingProtocolV1_2 enabled only after the vault exists. FixedPrecision:
            // LendingProtocolV1_1 with fixLendingProtocolV1_2, or as 3.5.0 made it without.
            FeatureBitset const lending{all_ | featureLendingProtocolV1_1};
            FeatureBitset const features = [&] {
                switch (version)
                {
                    case VaultVersion::Legacy:
                        return fixEnabled ? all_ : all_ - fixLendingProtocolV1_2;
                    case VaultVersion::CashBasis:
                        return fixEnabled ? lending : lending - fixLendingProtocolV1_2;
                    case VaultVersion::FixedPrecision:
                        return fixEnabled ? lending : fixedPrecisionAsIn350(lending);
                }
                return all_;  // LCOV_EXCL_LINE
            }();

            Account const issuer{"issuer"};
            Account const alice{"alice"};
            Env env{
                *this,
                version == VaultVersion::CashBasis ? withoutFixedPrecision(features) : features};
            env.fund(XRP(100'000), issuer, alice);
            env.close();

            PrettyAsset const iou = issuer["IOU"];
            env(trust(alice, iou(Number{1, 16})));
            env(pay(issuer, alice, iou(Number{1, 15})));
            env.close();

            Vault const vault{env};
            Keylet vaultKeylet = keylet::vault(uint256{});
            if (version == VaultVersion::Legacy)
            {
                auto [createTx, keylet] = vault.create({.owner = alice, .asset = iou});
                env(createTx);
                vaultKeylet = keylet;
                env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = iou(100)}));
                env.close();
            }
            else
            {
                auto [createTx, keylet, subscriptionDate] =
                    vault.createClosedEnded({.owner = alice, .asset = iou});
                createTx[sfScale] = 6;
                env(createTx);
                vaultKeylet = keylet;
                env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = iou(100)}));
                // Close first: the close in enableFixAfterCreate would otherwise replay the
                // VaultCreate under the fix and make the vault FixedPrecision.
                env.close();
                if (version == VaultVersion::CashBasis)
                    enableFixAfterCreate(*this, env, features, vaultKeylet);
                vault.closePastSubscription(subscriptionDate);
            }
            if (auto const vaultSle = env.le(vaultKeylet); BEAST_EXPECT(vaultSle))
                BEAST_EXPECT(getVaultVersion(vaultSle) == version);
            BEAST_EXPECT(env.current()->rules().enabled(fixLendingProtocolV1_2) == fixEnabled);

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            auto const coverAvailable = [&] {
                auto const broker = env.le(brokerKeylet);
                BEAST_EXPECT(broker);
                return broker ? broker->at(sfCoverAvailable) : Number{0};
            };
            auto const aliceBalance = [&] { return Number(env.balance(alice, iou).value()); };

            // Control: a deposit the owner's balance can represent moves both sides.
            {
                Number const coverBefore = coverAvailable();
                Number const aliceBefore = aliceBalance();
                env(coverDeposit(alice, brokerKeylet.key, iou(10)));
                env.close();
                BEAST_EXPECT(aliceBefore - aliceBalance() == Number{10});
                BEAST_EXPECT(coverAvailable() - coverBefore == Number{10});
            }

            // 10^-3 is on the cover's grid but below the owner's 0.1 step.
            Number const dust{1, -3};
            {
                Number const coverBefore = coverAvailable();
                Number const aliceBefore = aliceBalance();
                env(coverDeposit(alice, brokerKeylet.key, iou(dust)),
                    Ter(fixEnabled ? TER{tecPRECISION_LOSS} : TER{tesSUCCESS}));
                env.close();
                BEAST_EXPECT(aliceBalance() == aliceBefore);
                BEAST_EXPECT(coverAvailable() - coverBefore == (fixEnabled ? Number{0} : dust));
            }
        };

        for (auto const version :
             {VaultVersion::Legacy, VaultVersion::CashBasis, VaultVersion::FixedPrecision})
        {
            run(version, false);
            run(version, true);
        }
    }

    // Exercises canApplyToBrokerCover (fixCleanup3_2_0): a deposit, withdraw,
    // or clawback whose amount rounds to zero at sfCoverAvailable's precision
    // scale must be rejected with tecPRECISION_LOSS once the amendment is on,
    // and must silently succeed without changing sfCoverAvailable when off.
    void
    testCoverPrecisionGuard()
    {
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer{"issuer"};
        Account const alice{"alice"};

        // sfCoverAvailable = 10 IOU → STAmount exponent = -14.
        // Anything < 5e-15 rounds to zero at that scale.
        // 1e-16 is the representative sub-ULP probe amount.

        // Shared setup: funds accounts, creates a vault + broker with 10 IOU
        // cover, and returns {brokerKeylet, iou}.
        auto const setup = [&](Env& env) -> std::pair<Keylet, PrettyAsset> {
            Vault const vault{env};

            env.fund(XRP(100'000), issuer, alice);
            env.close();
            env(fset(issuer, asfAllowTrustLineClawback));
            env.close();

            // alice keeps 5 IOU after the 10 IOU cover deposit, so her balance (exponent -15) is
            // on a finer grid than the cover's and every deposit below is debited from it.
            PrettyAsset const iou = issuer["IOU"];
            env(trust(alice, iou(1'000'000)));
            env.close();
            env(pay(issuer, alice, iou(15)));
            env.close();

            auto [createTx, vaultKeylet] = vault.create({.owner = alice, .asset = iou});
            env(createTx);
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
            env(set(alice, vaultKeylet.key));
            env.close();

            env(coverDeposit(alice, brokerKeylet.key, iou(10)));
            env.close();

            return {brokerKeylet, iou};
        };

        auto const runTestCases = [&](FeatureBitset features) {
            TER const expected =
                features[fixCleanup3_2_0] ? TER{tecPRECISION_LOSS} : TER{tesSUCCESS};

            {
                testcase("Cover precision guard: Deposit zero-at-scale");
                Env env{*this, features};
                auto const [brokerKeylet, iou] = setup(env);
                PrettyAmount const subUlpAmt = iou(Number{1, -16});
                auto const coverBefore = env.le(brokerKeylet)->at(sfCoverAvailable);
                // 1e-16 is also below alice's 1e-15 step, so fixLendingProtocolV1_2 rejects it
                // on the depositor's side even without fixCleanup3_2_0.
                TER const depositExpected =
                    features[fixLendingProtocolV1_2] ? TER{tecPRECISION_LOSS} : expected;
                env(coverDeposit(alice, brokerKeylet.key, subUlpAmt), Ter(depositExpected));
                env.close();
                if (depositExpected == tesSUCCESS)
                {
                    if (auto const broker = env.le(brokerKeylet); BEAST_EXPECT(broker))
                        BEAST_EXPECT(broker->at(sfCoverAvailable) == coverBefore);
                }
            }

            {
                testcase("Cover precision guard: Deposit rounds down");
                // Both cases succeed; post-fix the amount is rounded DOWN to
                // cover scale first, so the delta differs from pre-fix
                // Input: 1.8e-14 IOU (sub-scale at cover scale -14)
                //   Pre-fix:  10 + 1.8e-14 → round-to-nearest →
                //             10.00000000000002 → delta 2e-14
                //   Post-fix: roundToScale(1.8e-14, -14, Downward) = 1e-14;
                //             10 + 1e-14 = 10.00000000000001 → delta 1e-14
                Env env{*this, features};
                auto const [brokerKeylet, iou] = setup(env);
                PrettyAmount const subUlpAmt = iou(Number{18, -15});
                auto const coverBefore = env.le(brokerKeylet)->at(sfCoverAvailable);
                env(coverDeposit(alice, brokerKeylet.key, subUlpAmt), Ter(tesSUCCESS));
                env.close();
                auto const brokerAfter = env.le(brokerKeylet);
                if (!BEAST_EXPECT(brokerAfter))
                    return;

                Number const delta = features[fixCleanup3_2_0] ? Number{1, -14} : Number{2, -14};
                BEAST_EXPECT(brokerAfter->at(sfCoverAvailable) - coverBefore == delta);
            }

            // Property: post-fix, when the user deposits `x` and cover
            // gains `x'`, we always have 0 <= x - x' < 1 ULP at cover
            // scale (cover holds 10 IOU → ULP = 1e-14). Pre-fix uses
            // STAmount's default round-to-nearest during `+=`, which can
            // over-deposit (x' > x), so the property only holds with
            // fixCleanup3_2_0 enabled.
            if (features[fixCleanup3_2_0])
            {
                testcase("Cover precision guard: Deposit rounding bound");
                Env env{*this, features};
                auto const [brokerKeylet, iou] = setup(env);
                Number const oneUlp{1, -14};
                // Each requested amount lies strictly between 1·ULP and
                // 2·ULP at cover scale; post-fix `roundDown` credits
                // exactly `oneUlp` and leaves a strictly-positive,
                // strictly-sub-ULP residual.
                for (Number const requested : {Number{11, -15}, Number{15, -15}, Number{19, -15}})
                {
                    auto const broker = env.le(brokerKeylet);
                    if (!BEAST_EXPECT(broker))
                        return;
                    Number const coverBefore = broker->at(sfCoverAvailable);
                    env(coverDeposit(alice, brokerKeylet.key, iou(requested)), Ter(tesSUCCESS));
                    env.close();
                    auto const brokerAfter = env.le(brokerKeylet);
                    if (!BEAST_EXPECT(brokerAfter))
                        return;
                    Number const coverAfter = brokerAfter->at(sfCoverAvailable);
                    Number const actual = coverAfter - coverBefore;
                    Number const lost = requested - actual;
                    BEAST_EXPECT(lost >= Number{0});
                    BEAST_EXPECT(lost < oneUlp);
                }
            }

            {
                testcase("Cover precision guard: Withdraw");
                Env env{*this, features};
                auto const [brokerKeylet, iou] = setup(env);
                PrettyAmount const subUlpAmt = iou(Number{1, -16});
                auto const coverBefore = env.le(brokerKeylet)->at(sfCoverAvailable);
                auto const aliceBalanceBefore = env.balance(alice, iou);
                env(coverWithdraw(alice, brokerKeylet.key, subUlpAmt), Ter(expected));
                env.close();
                if (expected == tesSUCCESS)
                {
                    if (auto const broker = env.le(brokerKeylet); BEAST_EXPECT(broker))
                        BEAST_EXPECT(broker->at(sfCoverAvailable) == coverBefore);
                    BEAST_EXPECT(env.balance(alice, iou) == aliceBalanceBefore);
                }
            }

            {
                testcase("Cover precision guard: Clawback");
                Env env{*this, features};
                auto const [brokerKeylet, iou] = setup(env);
                PrettyAmount const subUlpAmt = iou(Number{1, -16});
                auto const coverBefore = env.le(brokerKeylet)->at(sfCoverAvailable);
                env(coverClawback(issuer),
                    kLoanBrokerId(brokerKeylet.key),
                    kAmount(subUlpAmt),
                    Ter(expected));
                env.close();
                if (expected == tesSUCCESS)
                {
                    if (auto const broker = env.le(brokerKeylet); BEAST_EXPECT(broker))
                        BEAST_EXPECT(broker->at(sfCoverAvailable) == coverBefore);
                }
            }

            // MPT amounts are integers; scale is 0; the guard never rejects a
            // positive integer amount. Verify all three callsites pass with amendment on.
            {
                testcase("Cover precision guard: MPT min amount passes");
                Env env{*this, all_};

                env.fund(XRP(100'000), issuer, alice);
                env.close();

                MPTTester mptt{env, issuer, kMptInitNoFund};
                mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
                env.close();

                PrettyAsset const mptAsset = mptt["MPT"];
                mptt.authorize({.account = alice});
                env.close();

                env(pay(issuer, alice, mptAsset(100)));
                env.close();

                Vault const vault{env};
                auto [createTx, vaultKeylet] = vault.create({.owner = alice, .asset = mptAsset});
                env(createTx);
                env.close();

                auto const brokerKeylet =
                    keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
                env(set(alice, vaultKeylet.key));
                env.close();

                env(coverDeposit(alice, brokerKeylet.key, mptAsset(10)));
                env.close();

                env(coverDeposit(alice, brokerKeylet.key, mptAsset(1)), Ter(tesSUCCESS));
                env.close();

                env(coverWithdraw(alice, brokerKeylet.key, mptAsset(1)), Ter(tesSUCCESS));
                env.close();

                env(coverClawback(issuer),
                    kLoanBrokerId(brokerKeylet.key),
                    kAmount(mptAsset(1)),
                    Ter(tesSUCCESS));
                env.close();
            }
        };

        runTestCases(all_);
        runTestCases(all_ - fixCleanup3_2_0);
    }

    void
    testPrivateLoanBroker()
    {
        testcase("Private Loan Broker with Permissioned Domain");
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Account const credIssuer{"credIssuer"};
        std::string const credType = "LoanCredential";

        // DomainID and private Loan Brokers require featureLendingProtocolV1_3.
        Env env{*this, all_ | featureLendingProtocolV1_3};
        Vault const vault{env};

        env.fund(XRP(100'000), issuer, alice, credIssuer);
        env.close();

        // Create an IOU asset and vault
        env(trust(alice, issuer["IOU"](1'000'000)));
        env.close();
        PrettyAsset const asset{issuer["IOU"]};
        env(pay(issuer, alice, asset(100'000)));
        env.close();

        auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(tx);
        env.close();

        // Create a permissioned domain
        pdomain::Credentials const credentials{{.issuer = credIssuer, .credType = credType}};
        env(pdomain::setTx(credIssuer, credentials));
        env.close();
        auto const domainId = pdomain::getNewDomain(env.meta());
        BEAST_EXPECT(domainId != beast::kZero);

        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        {
            testcase("Create a private loan broker with DomainID");
            env(set(alice, vaultKeylet.key, tfLoanBrokerPrivate), kDomainId(domainId));
            env.close();
        }

        {
            testcase("Verify the broker was created with the correct flags and DomainID");
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }
            BEAST_EXPECT(sleBroker->isFlag(lsfLoanBrokerPrivate));
            BEAST_EXPECT(sleBroker->at(~sfDomainID) == domainId);
        }

        {
            testcase("Cannot create public broker with DomainID");
            // Public broker (no tfLoanBrokerPrivate) with DomainID should fail
            env(set(alice, vaultKeylet.key), kDomainId(domainId), Ter(temINVALID));
        }

        {
            testcase("Cannot create broker with zero DomainID");
            env(set(alice, vaultKeylet.key, tfLoanBrokerPrivate),
                kDomainId(beast::kZero),
                Ter(temMALFORMED));
        }

        {
            testcase("Cannot create broker with non-existent DomainID");
            uint256 fakeDomainId;
            BEAST_EXPECT(fakeDomainId.parseHex(
                "1234567890ABCDEF1234567890ABCDEF1234567890ABCDEF1234567890ABCDEF"));
            env(set(alice, vaultKeylet.key, tfLoanBrokerPrivate),
                kDomainId(fakeDomainId),
                Ter(tecOBJECT_NOT_FOUND));
        }
    }

    void
    testPrivateLoanBrokerModify()
    {
        testcase("Modify Private Loan Broker DomainID");
        using namespace jtx;
        using namespace loan_broker;

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Account const credIssuer{"credIssuer"};
        std::string const credType = "LoanCredential";

        // DomainID and private Loan Brokers require featureLendingProtocolV1_3.
        Env env{*this, all_ | featureLendingProtocolV1_3};
        Vault const vault{env};

        env.fund(XRP(100'000), issuer, alice, credIssuer);
        env.close();

        // Create an IOU asset and vault
        env(trust(alice, issuer["IOU"](1'000'000)));
        env.close();
        PrettyAsset const asset{issuer["IOU"]};
        env(pay(issuer, alice, asset(100'000)));
        env.close();

        auto [tx, vaultKeylet] = vault.create({.owner = alice, .asset = asset});
        env(tx);
        env.close();

        // Create two permissioned domains
        pdomain::Credentials const credentials{{.issuer = credIssuer, .credType = credType}};
        env(pdomain::setTx(credIssuer, credentials));
        env.close();
        auto const domainId1 = pdomain::getNewDomain(env.meta());

        env(pdomain::setTx(credIssuer, credentials));
        env.close();
        auto const domainId2 = pdomain::getNewDomain(env.meta());

        // Create a private loan broker with DomainID
        auto const brokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        env(set(alice, vaultKeylet.key, tfLoanBrokerPrivate), kDomainId(domainId1));
        env.close();

        {
            testcase("Modify DomainID to a different domain");
            env(set(alice, vaultKeylet.key), kLoanBrokerId(brokerKeylet.key), kDomainId(domainId2));
            env.close();
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }
            BEAST_EXPECT(sleBroker->at(~sfDomainID) == domainId2);
        }

        {
            testcase("Clear DomainID by setting to zero");
            env(set(alice, vaultKeylet.key),
                kLoanBrokerId(brokerKeylet.key),
                kDomainId(beast::kZero));
            env.close();
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }
            BEAST_EXPECT(!sleBroker->at(~sfDomainID));
        }

        {
            testcase("Set DomainID back");
            env(set(alice, vaultKeylet.key), kLoanBrokerId(brokerKeylet.key), kDomainId(domainId1));
            env.close();
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }
            BEAST_EXPECT(sleBroker->at(~sfDomainID) == domainId1);
        }

        uint256 fakeDomainId;
        BEAST_EXPECT(fakeDomainId.parseHex(
            "1234567890ABCDEF1234567890ABCDEF1234567890ABCDEF1234567890ABCDEF"));

        {
            testcase("Cannot modify DomainID to a non-existent domain");
            env(set(alice, vaultKeylet.key),
                kLoanBrokerId(brokerKeylet.key),
                kDomainId(fakeDomainId),
                Ter(tecOBJECT_NOT_FOUND));
            env.close();
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }

            // DomainID must be unchanged
            BEAST_EXPECT(sleBroker->at(~sfDomainID) == domainId1);
        }

        {
            testcase("Updating other fields without specifying DomainID does not affect DomainID");
            env(set(alice, vaultKeylet.key),
                kLoanBrokerId(brokerKeylet.key),
                kData("test_data"),
                kDebtMaximum(Number(1000)));
            env.close();
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }
            // DomainID should be preserved
            BEAST_EXPECT(sleBroker->at(~sfDomainID) == domainId1);
            // Other fields should be updated
            BEAST_EXPECT(sleBroker->isFieldPresent(sfData));
            BEAST_EXPECT(sleBroker->at(~sfDebtMaximum) == Number(1000));
        }

        {
            testcase("Updating only DomainID does not affect other fields");
            env(set(alice, vaultKeylet.key), kLoanBrokerId(brokerKeylet.key), kDomainId(domainId2));
            env.close();
            auto const sleBroker = env.le(brokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }
            // DomainID should be updated
            BEAST_EXPECT(sleBroker->at(~sfDomainID) == domainId2);
            // Other fields should be preserved
            BEAST_EXPECT(sleBroker->isFieldPresent(sfData));
            BEAST_EXPECT(sleBroker->at(~sfDebtMaximum) == Number(1000));
        }

        {
            testcase("Cannot set tfLoanBrokerPrivate when modifying (flag is immutable)");
            env(set(alice, vaultKeylet.key, tfLoanBrokerPrivate),
                kLoanBrokerId(brokerKeylet.key),
                Ter(temINVALID));
        }

        auto const publicBrokerKeylet =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        {
            testcase("Create a public broker and try to set DomainID on it");
            env(set(alice, vaultKeylet.key));  // No tfLoanBrokerPrivate = public
            env.close();
            auto const sleBroker = env.le(publicBrokerKeylet);
            if (!BEAST_EXPECT(sleBroker))
            {
                return;
            }
            BEAST_EXPECT(!sleBroker->isFlag(lsfLoanBrokerPrivate));
        }

        // Cannot set DomainID on public broker
        env(set(alice, vaultKeylet.key),
            kLoanBrokerId(publicBrokerKeylet.key),
            kDomainId(domainId1),
            Ter(tecNO_PERMISSION));

        // Cannot set DomainID to even zero on public broker
        env(set(alice, vaultKeylet.key),
            kLoanBrokerId(publicBrokerKeylet.key),
            kDomainId(beast::kZero),
            Ter(tecNO_PERMISSION));
        env.close();

        // A non-existent domain on a public broker is rejected for being set on
        // a public broker first: the broker checks precede the domain check.
        env(set(alice, vaultKeylet.key),
            kLoanBrokerId(publicBrokerKeylet.key),
            kDomainId(fakeDomainId),
            Ter(tecNO_PERMISSION));
        env.close();
    }

public:
    void
    testDebtMaximumOutOfRange(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan_broker;

        bool const withFix = features[fixCleanup3_5_0];
        testcase(
            std::string("DebtMaximum out of range for the asset (") + (withFix ? "post" : "pre") +
            "-fixCleanup3_5_0)");

        Env env(*this, features);
        Account const alice{"alice"};
        env.fund(XRP(100'000), alice);
        env.close();

        Vault const vault{env};
        auto const [tx, keylet] = vault.create({.owner = alice, .asset = xrpIssue()});
        env(tx);
        env.close();

        // Without the fix, the representability check in preclaim throws for
        // XRP above STAmount::kMaxNativeN.
        auto const ownerCount = env.ownerCount(alice);
        Number const maxXrp{static_cast<std::int64_t>(STAmount::kMaxNativeN)};
        env(set(alice, keylet.key),
            kDebtMaximum(maxXrp + 1),
            Ter(withFix ? TER{tecPRECISION_LOSS} : TER{tefEXCEPTION}));
        env.close();
        BEAST_EXPECT(env.ownerCount(alice) == ownerCount);

        env(set(alice, keylet.key), kDebtMaximum(maxXrp));
        env.close();
        BEAST_EXPECT(env.ownerCount(alice) > ownerCount);
    }

    void
    run() override
    {
        testInvalidLoanBrokerCoverClawback();
        testInvalidLoanBrokerCoverDeposit();
        testInvalidLoanBrokerCoverWithdraw();
        testCoverDepositFreezes();
        testCoverWithdrawFreezes();
        testCoverWithdrawSelfWhileFrozen();

        testFixedPrecisionCover();
        testFixedPrecisionCoverThirdPartyRounded();
        testFixedPrecisionCoverExactAtGridBoundaries();
        testFixedPrecisionCoverDepositAboveXrpRange();
        testFixedPrecisionCoverDepositAboveMptRange();
        testCoverPrecisionGuard();
        testCoverDepositBelowDepositorScale();

        testLoanBrokerSetDebtMaximum();
        testLoanBrokerCoverDepositNullVault();

        testDisabled();
        testLifecycle();
        testInvalidLoanBrokerDelete();
        testInvalidLoanBrokerSet();
        testRequireAuth();

        testRIPD4323();
        testAmB06VaultFreezeCheckMissing();

        testRIPD4274();

        testCoverWithdrawCredentialDepositPreauth(withoutLendingFix_ - fixCleanup3_4_0);
        testCoverWithdrawCredentialDepositPreauth(withoutLendingFix_);

        testLoanBrokerDeleteLockedMPT(all_);
        testLoanBrokerDeleteLockedMPT(all_ - fixCleanup3_2_0);

        testLoanBrokerDeleteFrozenIOU(all_);
        testLoanBrokerDeleteFrozenIOU(all_ - fixCleanup3_2_0);

        testPrivateLoanBroker();
        testPrivateLoanBrokerModify();

        testLoanBrokerDeleteCoverPayoutIOU();

        testLoanBrokerDeleteConfidentialCOA(all_);
        testLoanBrokerDeleteConfidentialCOA(all_ - fixCleanup3_5_0);

        testDebtMaximumOutOfRange(all_);
        testDebtMaximumOutOfRange(all_ - fixCleanup3_5_0);

        // featureMPTokensV2 independently makes ValidMPTTransfer enforcing,
        // but it is not enabled on real networks. Exclude it so Cleanup3.4
        // alone determines whether the invariant rejects the transfer.
        testLoanBrokerDeleteRequireAuthMPT(all_ - featureMPTokensV2);
        testLoanBrokerDeleteRequireAuthMPT(all_ - featureMPTokensV2 - fixCleanup3_4_0);

        testLoanBrokerDeleteCoverPayoutMPT();

        // TODO: Write clawback failure tests with an issuer / MPT that doesn't
        // have the right flags set.
    }
};

BEAST_DEFINE_TESTSUITE(LoanBroker, tx, xrpl);

}  // namespace xrpl::test
