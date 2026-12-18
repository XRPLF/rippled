#include <test/app/lending/LoanFixedPrecisionBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/credentials.h>
#include <test/jtx/deposit.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/permissioned_domains.h>
#include <test/jtx/rate.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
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

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace xrpl {

// Post-fixLendingProtocolV1_2, VaultWithdraw and LoanBrokerCoverWithdraw pay
// out only to the submitter or to the asset's issuer. Any other Destination is
// refused with tecNO_PERMISSION before the destination, credential,
// authorization, freeze and domain checks, so the result does not depend on
// them. XRP has no issuer account, so an XRP payout goes only to the
// submitter. A payout to the issuer returns the asset, so it keeps working
// while the submitter is frozen, unauthorized, holds nothing of the asset, or
// has lost vault access, and it carries no transfer fee. Without the fix a
// third-party payout behaves as before.
class VaultWithdrawDestination_test : public LoanFixedPrecisionBase
{
    enum class Payout { Vault, Cover };

    struct Accounts
    {
        test::jtx::Account issuer{"issuer"};
        test::jtx::Account owner{"owner"};
        test::jtx::Account depositor{"depositor"};
        test::jtx::Account dest{"dest"};
        test::jtx::Account credIssuer{"credIssuer"};
    };

    struct AssetOptions
    {
        // 25% for an MPT, a transfer rate of 1.25 for an IOU.
        bool transferFee = false;
        // The issuer authorizes every holder.
        bool requireAuth = false;
    };

    // Who submits the payout and where it comes from: a vault, or a broker's
    // first-loss cover when brokerKeylet is set.
    struct Source
    {
        test::jtx::Account submitter;
        PrettyAsset asset;
        Keylet vaultKeylet;
        std::optional<Keylet> brokerKeylet;
    };

    static std::string
    payoutName(Payout payout)
    {
        return payout == Payout::Vault ? "VaultWithdraw" : "LoanBrokerCoverWithdraw";
    }

    static std::string
    fixSuffix(bool fix)
    {
        return fix ? "" : " without fixLendingProtocolV1_2";
    }

    static FeatureBitset
    featuresWith(bool fix)
    {
        return fix ? features() : features() - fixLendingProtocolV1_2;
    }

    // The result of a third-party payout: refused with the fix, as before
    // without it.
    static TER
    thirdPartyResult(bool fix, TER withoutFix)
    {
        return fix ? TER{tecNO_PERMISSION} : withoutFix;
    }

    // Funds the accounts and creates an asset of the given kind that the owner,
    // the depositor and dest can hold. The owner and the depositor get 10,000
    // of it.
    static PrettyAsset
    setupAsset(test::jtx::Env& env, AssetKind kind, Accounts const& a, AssetOptions options)
    {
        using namespace test::jtx;

        env.fund(XRP(1'000'000), a.issuer, a.owner, a.depositor, a.dest, a.credIssuer);
        env.close();

        switch (kind)
        {
            case AssetKind::Xrp:
                return PrettyAsset{xrpIssue(), 1'000'000};
            case AssetKind::Iou: {
                PrettyAsset const usd = a.issuer["USD"];
                // RequireAuth can be set only before the issuer has trust lines.
                if (options.requireAuth)
                    env(fset(a.issuer, asfRequireAuth));
                env(fset(a.issuer, asfDefaultRipple));
                if (options.transferFee)
                    env(rate(a.issuer, 1.25));
                env.close();
                for (auto const& account : {a.owner, a.depositor, a.dest})
                {
                    env(trust(account, usd(1'000'000)));
                    if (options.requireAuth)
                        env(trust(a.issuer, usd(0), account, tfSetfAuth));
                }
                env.close();
                env(pay(a.issuer, a.owner, usd(10'000)));
                env(pay(a.issuer, a.depositor, usd(10'000)));
                env.close();
                return usd;
            }
            case AssetKind::Mpt: {
                MPTTester mpt{env, a.issuer, kMptInitNoFund};
                mpt.create({
                    .transferFee =
                        options.transferFee ? std::optional<std::uint16_t>{25'000} : std::nullopt,
                    .flags = tfMPTCanTransfer | tfMPTCanLock | tfMPTCanClawback |
                        (options.requireAuth ? tfMPTRequireAuth : 0u),
                });
                PrettyAsset const asset{mpt.issuanceID()};
                for (auto const& account : {a.owner, a.depositor, a.dest})
                {
                    mpt.authorize({.account = account});
                    if (options.requireAuth)
                        mpt.authorize({.holder = account});
                }
                env(pay(a.issuer, a.owner, asset(10'000)));
                env(pay(a.issuer, a.depositor, asset(10'000)));
                env.close();
                return asset;
            }
        }
        return PrettyAsset{xrpIssue(), 1'000'000};  // LCOV_EXCL_LINE
    }

    // A vault funded with 1,000 by the submitter, or a lending vault whose
    // broker the submitter owns and funds with 1,000 of cover. The submitter is
    // the depositor or the owner unless given.
    static Source
    setupSource(
        test::jtx::Env& env,
        Payout payout,
        Accounts const& a,
        PrettyAsset const& asset,
        std::optional<test::jtx::Account> const& submitter = std::nullopt)
    {
        using namespace test::jtx;

        if (payout == Payout::Vault)
        {
            Account const depositor = submitter.value_or(a.depositor);
            Vault const vault{env};
            auto const [tx, vaultKeylet] = vault.create({.owner = a.owner, .asset = asset});
            env(tx);
            env.close();
            env(vault.deposit(
                {.depositor = depositor, .id = vaultKeylet.key, .amount = asset(1'000)}));
            env.close();
            return {
                .submitter = depositor,
                .asset = asset,
                .vaultKeylet = vaultKeylet,
                .brokerKeylet = std::nullopt,
            };
        }

        Account const owner = submitter.value_or(a.owner);
        auto const fixture = setupLendingVault(env, owner, a.depositor, asset, Number{1'000});
        env(loan_broker::coverDeposit(owner, fixture.brokerKeylet.key, asset(1'000).value()));
        env.close();
        return {
            .submitter = owner,
            .asset = asset,
            .vaultKeylet = fixture.vaultKeylet,
            .brokerKeylet = fixture.brokerKeylet,
        };
    }

    // The payout transaction, to the submitter unless a destination is given.
    static json::Value
    payoutTx(
        Source const& src,
        Number const& amount,
        std::optional<test::jtx::Account> const& destination = std::nullopt)
    {
        using namespace test::jtx;

        json::Value tx = src.brokerKeylet
            ? loan_broker::coverWithdraw(
                  src.submitter, src.brokerKeylet->key, src.asset(amount).value())
            : Vault::withdraw({
                  .depositor = src.submitter,
                  .id = src.vaultKeylet.key,
                  .amount = src.asset(amount),
              });
        if (destination)
            tx[sfDestination] = destination->human();
        return tx;
    }

    // A payout to the submitter, with Destination naming it when named is set.
    static json::Value
    selfPayoutTx(Source const& src, Number const& amount, bool named)
    {
        return named ? payoutTx(src, amount, src.submitter) : payoutTx(src, amount);
    }

    // What the payout is drawn from: the broker's CoverAvailable or the vault's
    // AssetsTotal.
    static Number
    sourceBalance(test::jtx::Env& env, Source const& src)
    {
        if (src.brokerKeylet)
        {
            auto const broker = env.le(*src.brokerKeylet);
            return broker ? Number(broker->at(sfCoverAvailable)) : Number{};
        }
        auto const vault = env.le(src.vaultKeylet);
        return vault ? Number(vault->at(sfAssetsTotal)) : Number{};
    }

    static Number
    balance(test::jtx::Env& env, test::jtx::Account const& account, PrettyAsset const& asset)
    {
        return env.balance(account, asset.raw()).number();
    }

    // Pays 10 to the issuer and checks that the source gives up exactly that:
    // no transfer fee.
    void
    expectIssuerReturn(test::jtx::Env& env, Source const& src, Accounts const& a)
    {
        Number const sourceBefore = sourceBalance(env, src);
        env(payoutTx(src, 10, a.issuer));
        env.close();
        BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - src.asset(10).number());
    }

    // A destination that holds the asset, does not need a tag, and has
    // preauthorized the submitter both by account and by credential. The
    // returned id is the submitter's accepted credential.
    static std::string
    welcomeSubmitter(test::jtx::Env& env, Accounts const& a, test::jtx::Account const& submitter)
    {
        using namespace test::jtx;

        std::string const credType = "welcome";
        env(credentials::create(submitter, a.credIssuer, credType));
        env(credentials::accept(submitter, a.credIssuer, credType));
        env(fset(a.dest, asfDepositAuth));
        env(fset(a.dest, asfRequireDest));
        env.close();
        env(deposit::auth(a.dest, submitter));
        env(deposit::authCredentials(a.dest, {{.issuer = a.credIssuer, .credType = credType}}));
        env.close();
        return to_string(credentials::keylet(submitter, a.credIssuer, credType).key);
    }

    // The destination has done everything a third party can to accept the
    // payout. FN-104 (a destination that owes the issuer) and FN-362 (the
    // destination's trust limit) are both about checks this refusal now
    // precedes.
    void
    testThirdPartyRefused()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const kind : kAssetKinds)
            {
                for (auto const payout : {Payout::Vault, Payout::Cover})
                {
                    testcase << payoutName(payout) << " " << getAssetKindName(kind)
                             << " third-party destination" << fixSuffix(fix);

                    Env env{*this, featuresWith(fix)};
                    Accounts const a;
                    PrettyAsset const asset = setupAsset(env, kind, a, {});
                    Source const src = setupSource(env, payout, a, asset);
                    std::string const credId = welcomeSubmitter(env, a, src.submitter);

                    // A plain payout, one with a destination tag, and one that
                    // also presents the submitter's credential. The destination
                    // requires a tag, so the plain payout fails on that without
                    // the fix.
                    struct Case
                    {
                        bool tag;
                        bool credential;
                        TER withoutFix;
                    };
                    for (auto const& c : {
                             Case{
                                 .tag = false,
                                 .credential = false,
                                 .withoutFix = tecDST_TAG_NEEDED,
                             },
                             Case{.tag = true, .credential = false, .withoutFix = tesSUCCESS},
                             Case{.tag = true, .credential = true, .withoutFix = tesSUCCESS},
                         })
                    {
                        Number const sourceBefore = sourceBalance(env, src);
                        Number const destBefore = balance(env, a.dest, asset);

                        auto tx = payoutTx(src, 10, a.dest);
                        if (c.tag)
                            tx[sfDestinationTag] = 7;
                        TER const expected = thirdPartyResult(fix, c.withoutFix);
                        if (c.credential)
                        {
                            env(tx, credentials::Ids({credId}), Ter(expected));
                        }
                        else
                        {
                            env(tx, Ter(expected));
                        }
                        env.close();

                        Number const paid = isTesSuccess(expected) ? asset(10).number() : Number{0};
                        BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - paid);
                        BEAST_EXPECT(balance(env, a.dest, asset) == destBefore + paid);
                    }
                }
            }
        }
    }

    // The refusal comes before the checks on the destination itself: an
    // account that does not exist, one that cannot hold the asset, and a
    // pseudo-account. LoanBrokerCoverWithdraw checks for a pseudo-account
    // first, so it still reports tecPSEUDO_ACCOUNT.
    void
    testRefusedBeforeDestinationChecks()
    {
        using namespace test::jtx;

        for (auto const kind : kAssetKinds)
        {
            for (auto const payout : {Payout::Vault, Payout::Cover})
            {
                testcase << payoutName(payout) << " " << getAssetKindName(kind)
                         << " refused before destination checks";

                Env env{*this, features()};
                Accounts const a;
                PrettyAsset const asset = setupAsset(env, kind, a, {});
                Source const src = setupSource(env, payout, a, asset);

                Account const missing{"missing"};
                Account const stranger{"stranger"};
                env.fund(XRP(1'000), stranger);
                env.close();
                Account const pseudo{"pseudo", env.le(src.vaultKeylet)->at(sfAccount)};

                Number const sourceBefore = sourceBalance(env, src);
                env(payoutTx(src, 10, missing), Ter(tecNO_PERMISSION));
                env(payoutTx(src, 10, stranger), Ter(tecNO_PERMISSION));
                env(payoutTx(src, 10, pseudo),
                    Ter(payout == Payout::Cover ? TER{tecPSEUDO_ACCOUNT} : TER{tecNO_PERMISSION}));
                env.close();
                BEAST_EXPECT(sourceBalance(env, src) == sourceBefore);
            }
        }
    }

    // The refusal also comes before the credential checks, so a refused payout
    // leaves the submitter's expired credential in place. Without the fix the
    // payout fails with tecEXPIRED and deletes the credential.
    void
    testExpiredCredentialKept()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const kind : kAssetKinds)
            {
                for (auto const payout : {Payout::Vault, Payout::Cover})
                {
                    testcase << payoutName(payout) << " " << getAssetKindName(kind)
                             << " third-party destination, expired credential" << fixSuffix(fix);

                    Env env{*this, featuresWith(fix)};
                    Accounts const a;
                    PrettyAsset const asset = setupAsset(env, kind, a, {});
                    Source const src = setupSource(env, payout, a, asset);

                    Keylet const credKeylet = expiredCredential(env, src.submitter, a.credIssuer);
                    BEAST_EXPECT(env.le(credKeylet));

                    Number const sourceBefore = sourceBalance(env, src);
                    env(payoutTx(src, 10, a.dest),
                        credentials::Ids({to_string(credKeylet.key)}),
                        Ter(thirdPartyResult(fix, tecEXPIRED)));
                    env.close();
                    BEAST_EXPECT(sourceBalance(env, src) == sourceBefore);
                    BEAST_EXPECT(static_cast<bool>(env.le(credKeylet)) == fix);
                }
            }
        }
    }

    // The issuer holds shares or cover in its own asset. With the fix it can
    // withdraw only to itself. Without it, it pays a third party without a
    // transfer fee.
    void
    testIssuerSubmitter()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const kind : {AssetKind::Iou, AssetKind::Mpt})
            {
                for (auto const payout : {Payout::Vault, Payout::Cover})
                {
                    testcase << payoutName(payout) << " " << getAssetKindName(kind)
                             << " issuer submitter, third-party destination" << fixSuffix(fix);

                    Env env{*this, featuresWith(fix)};
                    Accounts const a;
                    PrettyAsset const asset = setupAsset(env, kind, a, {.transferFee = true});
                    Source const src = setupSource(env, payout, a, asset, a.issuer);

                    Number const sourceBefore = sourceBalance(env, src);
                    Number const destBefore = balance(env, a.dest, asset);
                    TER const expected = thirdPartyResult(fix, tesSUCCESS);
                    env(payoutTx(src, 10, a.dest), Ter(expected));
                    env.close();
                    Number const paid = isTesSuccess(expected) ? asset(10).number() : Number{0};
                    BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - paid);
                    BEAST_EXPECT(balance(env, a.dest, asset) == destBefore + paid);

                    // To itself.
                    env(payoutTx(src, 10));
                    env.close();
                    BEAST_EXPECT(
                        sourceBalance(env, src) == sourceBefore - paid - asset(10).number());
                }
            }
        }
    }

    // The issuer gets the asset back: no transfer fee, and it works while the
    // submitter is frozen.
    void
    testIssuerDestination()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const kind : {AssetKind::Iou, AssetKind::Mpt})
            {
                for (auto const payout : {Payout::Vault, Payout::Cover})
                {
                    testcase << payoutName(payout) << " " << getAssetKindName(kind)
                             << " issuer destination" << fixSuffix(fix);

                    Env env{*this, featuresWith(fix)};
                    Accounts const a;
                    PrettyAsset const asset = setupAsset(env, kind, a, {.transferFee = true});
                    Source const src = setupSource(env, payout, a, asset);

                    expectIssuerReturn(env, src, a);

                    // The issuer freezes the submitter. Returning the asset
                    // still works.
                    if (kind == AssetKind::Iou)
                    {
                        env(trust(a.issuer, asset(0), src.submitter, tfSetFreeze));
                    }
                    else
                    {
                        MPTTester mpt{env, a.issuer, asset.raw().get<MPTIssue>().getMptID()};
                        mpt.set({.holder = src.submitter, .flags = tfMPTLock});
                    }
                    env.close();
                    expectIssuerReturn(env, src, a);

                    // The submitter cannot move the asset to anyone else.
                    TER const frozen = kind == AssetKind::Iou ? TER{tecFROZEN} : TER{tecLOCKED};
                    env(payoutTx(src, 10, a.dest), Ter(thirdPartyResult(fix, frozen)));
                    env.close();
                }
            }
        }
    }

    // A payout to the submitter carries no transfer fee, with or without
    // Destination naming the submitter.
    void
    testSelfDestination()
    {
        using namespace test::jtx;

        for (auto const kind : kAssetKinds)
        {
            for (auto const payout : {Payout::Vault, Payout::Cover})
            {
                testcase << payoutName(payout) << " " << getAssetKindName(kind)
                         << " self destination";

                Env env{*this, features()};
                Accounts const a;
                PrettyAsset const asset = setupAsset(env, kind, a, {.transferFee = true});
                Source const src = setupSource(env, payout, a, asset);

                for (bool const named : {false, true})
                {
                    Number const sourceBefore = sourceBalance(env, src);
                    Number const submitterBefore = balance(env, src.submitter, asset);

                    auto const tx = named ? payoutTx(src, 10, src.submitter) : payoutTx(src, 10);
                    env(tx);
                    env.close();

                    BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - asset(10).number());
                    // An XRP submitter also pays the transaction fee.
                    Number const fee = kind == AssetKind::Xrp
                        ? Number(env.current()->fees().base.drops())
                        : Number{0};
                    BEAST_EXPECT(
                        balance(env, src.submitter, asset) ==
                        submitterBefore + asset(10).number() - fee);
                }
            }
        }
    }

    // The submitter can no longer hold the asset: the issuer unauthorized it,
    // or it holds nothing else of the asset and deleted its MPToken or trust
    // line. It can still return the asset to the issuer. Without the fix it can
    // also pay a third party, which the submitter-side checks never stopped.
    void
    testSubmitterCannotHold()
    {
        using namespace test::jtx;

        enum class Loss { Unauthorized, NoHolding };
        struct Case
        {
            AssetKind kind;
            bool requireAuth;
            Loss loss;
            char const* name;
        };
        for (auto const& c : {
                 Case{
                     .kind = AssetKind::Mpt,
                     .requireAuth = true,
                     .loss = Loss::Unauthorized,
                     .name = "unauthorized",
                 },
                 Case{
                     .kind = AssetKind::Mpt,
                     .requireAuth = false,
                     .loss = Loss::NoHolding,
                     .name = "without MPToken",
                 },
                 Case{
                     .kind = AssetKind::Iou,
                     .requireAuth = false,
                     .loss = Loss::NoHolding,
                     .name = "without trust line",
                 },
                 Case{
                     .kind = AssetKind::Iou,
                     .requireAuth = true,
                     .loss = Loss::NoHolding,
                     .name = "without trust line, RequireAuth",
                 },
             })
        {
            for (bool const fix : {true, false})
            {
                for (auto const payout : {Payout::Vault, Payout::Cover})
                {
                    testcase << payoutName(payout) << " " << getAssetKindName(c.kind)
                             << " submitter " << c.name << fixSuffix(fix);

                    Env env{*this, featuresWith(fix)};
                    Accounts const a;
                    PrettyAsset const asset =
                        setupAsset(env, c.kind, a, {.requireAuth = c.requireAuth});
                    Source const src = setupSource(env, payout, a, asset);

                    if (c.loss == Loss::Unauthorized)
                    {
                        MPTTester mpt{env, a.issuer, asset.raw().get<MPTIssue>().getMptID()};
                        mpt.authorize({.holder = src.submitter, .flags = tfMPTUnauthorize});
                        env(payoutTx(src, 10), Ter(tecNO_AUTH));
                        env.close();
                    }
                    else
                    {
                        // Return the rest, then delete the empty holding.
                        env(pay(
                            src.submitter, a.issuer, asset(balance(env, src.submitter, asset))));
                        env.close();
                        if (c.kind == AssetKind::Mpt)
                        {
                            MPTIssue const issue = asset.raw().get<MPTIssue>();
                            MPTTester mpt{env, a.issuer, issue.getMptID()};
                            mpt.authorize({.account = src.submitter, .flags = tfMPTUnauthorize});
                            BEAST_EXPECT(!env.le(keylet::mptoken(issue.getMptID(), src.submitter)));
                            // The issuer now has nothing to lock.
                            mpt.set({
                                .account = a.issuer,
                                .holder = src.submitter,
                                .flags = tfMPTLock,
                                .err = tecOBJECT_NOT_FOUND,
                            });
                        }
                        else
                        {
                            env(trust(src.submitter, asset(0)));
                            env.close();
                            BEAST_EXPECT(!env.le(
                                keylet::trustLine(src.submitter, asset.raw().get<Issue>())));
                        }
                        env.close();
                    }

                    Number const destBefore = balance(env, a.dest, asset);
                    TER const expected = thirdPartyResult(fix, tesSUCCESS);
                    env(payoutTx(src, 10, a.dest), Ter(expected));
                    env.close();
                    Number const paid = isTesSuccess(expected) ? asset(10).number() : Number{0};
                    BEAST_EXPECT(balance(env, a.dest, asset) == destBefore + paid);

                    // A vault withdrawal requested in shares takes the same path.
                    if (payout == Payout::Vault)
                    {
                        auto tx = Vault::withdraw({
                            .depositor = src.submitter,
                            .id = src.vaultKeylet.key,
                            .amount =
                                STAmount{MPTIssue{env.le(src.vaultKeylet)->at(sfShareMPTID)}, 10},
                        });
                        tx[sfDestination] = a.dest.human();
                        env(tx, Ter(expected));
                        env.close();
                    }

                    expectIssuerReturn(env, src, a);
                }
            }
        }
    }

    // FN-122 and FN-128: a private-vault holder that lost domain access. The
    // domain check on the submitter applied only to a third-party payout, which
    // fixLendingProtocolV1_2 refuses. The holder keeps the payout to itself and
    // the return to the issuer, whether its credential was deleted, expired, or
    // the domain itself was deleted.
    void
    testPrivateVaultLostAccess()
    {
        using namespace test::jtx;
        using namespace std::chrono_literals;

        enum class Loss { Deleted, Expired, DomainDeleted };
        for (auto const loss : {Loss::Deleted, Loss::Expired, Loss::DomainDeleted})
        {
            auto const lossName = [loss] {
                switch (loss)
                {
                    case Loss::Deleted:
                        return "credential deleted";
                    case Loss::Expired:
                        return "credential expired";
                    case Loss::DomainDeleted:
                        return "domain deleted";
                }
                return "";
            }();
            testcase << "VaultWithdraw private vault, submitter " << lossName;

            Env env{*this, features()};
            Accounts const a;
            Account const pdOwner{"pdOwner"};
            PrettyAsset const asset = setupAsset(env, AssetKind::Iou, a, {});
            env.fund(XRP(100'000), pdOwner);
            env.close();

            std::string const credType = "member";
            auto const domainId = [&] {
                pdomain::Credentials const credentials{
                    {.issuer = a.credIssuer, .credType = credType},
                };
                env(pdomain::setTx(pdOwner, credentials));
                env.close();
                return pdomain::getNewDomain(env.meta());
            }();
            for (auto const& member : {a.depositor, a.dest})
            {
                auto jv = credentials::create(member, a.credIssuer, credType);
                if (member == a.depositor && loss == Loss::Expired)
                {
                    jv[sfExpiration.jsonName] =
                        env.current()->header().parentCloseTime.time_since_epoch().count() + 100;
                }
                env(jv);
                env(credentials::accept(member, a.credIssuer, credType));
            }
            env.close();

            Vault const vault{env};
            auto [createTx, vaultKeylet] =
                vault.create({.owner = a.owner, .asset = asset, .flags = tfVaultPrivate});
            env(createTx);
            env.close();
            auto setTx = vault.set({.owner = a.owner, .id = vaultKeylet.key});
            setTx[sfDomainID] = to_string(domainId);
            env(setTx);
            env.close();
            env(vault.deposit(
                {.depositor = a.depositor, .id = vaultKeylet.key, .amount = asset(1'000)}));
            env.close();

            switch (loss)
            {
                case Loss::Deleted:
                    env(credentials::deleteCred(a.credIssuer, a.depositor, a.credIssuer, credType));
                    break;
                case Loss::Expired:
                    env.close(150s);
                    break;
                case Loss::DomainDeleted:
                    env(pdomain::deleteTx(pdOwner, domainId));
                    break;
            }
            env.close();

            Source const src{
                .submitter = a.depositor,
                .asset = asset,
                .vaultKeylet = vaultKeylet,
                .brokerKeylet = std::nullopt,
            };

            // Even a destination that is still a domain member is refused.
            env(payoutTx(src, 10, a.dest), Ter(tecNO_PERMISSION));
            env.close();

            Number const sourceBefore = sourceBalance(env, src);
            env(payoutTx(src, 10));
            env.close();
            BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - asset(10).number());
            expectIssuerReturn(env, src, a);
        }
    }

    // The destination owes the issuer: its trust line has a limit of 100 and a
    // balance of -10. The trust-limit check skips a line with a negative
    // balance, so without the fix a payout far past the limit succeeds.
    void
    testDestinationOwesIssuer()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const payout : {Payout::Vault, Payout::Cover})
            {
                testcase << payoutName(payout) << " destination owes the issuer" << fixSuffix(fix);

                Env env{*this, featuresWith(fix)};
                Accounts const a;
                PrettyAsset const asset = setupAsset(env, AssetKind::Iou, a, {});
                Source const src = setupSource(env, payout, a, asset);

                Account const debtor{"debtor"};
                env.fund(XRP(1'000), debtor);
                env.close();
                env(trust(debtor, asset(100)));
                env(trust(a.issuer, debtor["USD"](1'000)));
                env.close();
                env(pay(debtor, a.issuer, debtor["USD"](10)));
                env.close();
                BEAST_EXPECT(balance(env, debtor, asset) == Number{-10});

                // The line can take at most 110.
                Number const sourceBefore = sourceBalance(env, src);
                TER const expected = thirdPartyResult(fix, tesSUCCESS);
                env(payoutTx(src, 500, debtor), Ter(expected));
                env.close();
                Number const paid = isTesSuccess(expected) ? asset(500).number() : Number{0};
                BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - paid);
                BEAST_EXPECT(balance(env, debtor, asset) == Number{-10} + paid);

                expectIssuerReturn(env, src, a);
            }
        }
    }

    // Shares round down, so a vault payout can be smaller than the request. The
    // destination's trust limit fits the payout but not the request. Without
    // the fix the limit is checked against the request, so the payout fails
    // with tecNO_LINE.
    void
    testPayoutBelowRequest()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            testcase << "VaultWithdraw payout below the request" << fixSuffix(fix);

            Env env{*this, featuresWith(fix)};
            Accounts const a;
            PrettyAsset const asset = setupAsset(env, AssetKind::Iou, a, {});
            Source const src = setupSource(env, Payout::Vault, a, asset);

            Account const capped{"capped"};
            env.fund(XRP(1'000), capped);
            env.close();
            env(trust(capped, asset(10)));
            env.close();

            // At the vault's Scale of 6, 10.0000005 is half a share above 10.
            Number const request{100'000'005, -7};
            env(payoutTx(src, request, capped), Ter(thirdPartyResult(fix, tecNO_LINE)));
            env.close();
            BEAST_EXPECT(balance(env, capped, asset) == Number{0});

            // The same request pays the submitter 10.
            Number const submitterBefore = balance(env, src.submitter, asset);
            env(payoutTx(src, request));
            env.close();
            BEAST_EXPECT(balance(env, src.submitter, asset) == submitterBefore + Number{10});

            expectIssuerReturn(env, src, a);
        }
    }

    // A payout to the submitter that presents an expired credential. With the
    // fix it fails with tecEXPIRED and deletes the credential, as a payout to
    // the issuer does. Without it the expired credential is ignored and stays.
    // The same payout to the issuer fails with tecEXPIRED and deletes the
    // credential either way. XRP has no issuer, so only the self case runs.
    void
    testSelfExpiredCredential()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const kind : kAssetKinds)
            {
                for (auto const payout : {Payout::Vault, Payout::Cover})
                {
                    for (bool const toIssuer : {false, true})
                    {
                        if (toIssuer && kind == AssetKind::Xrp)
                            continue;

                        testcase << payoutName(payout) << " " << getAssetKindName(kind)
                                 << (toIssuer ? " issuer" : " self")
                                 << " destination, expired credential" << fixSuffix(fix);

                        Env env{*this, featuresWith(fix)};
                        Accounts const a;
                        PrettyAsset const asset = setupAsset(env, kind, a, {});
                        Source const src = setupSource(env, payout, a, asset);

                        Keylet const credKeylet =
                            expiredCredential(env, src.submitter, a.credIssuer);
                        BEAST_EXPECT(env.le(credKeylet));

                        bool const expired = fix || toIssuer;
                        Number const sourceBefore = sourceBalance(env, src);
                        env(toIssuer ? payoutTx(src, 10, a.issuer) : payoutTx(src, 10),
                            credentials::Ids({to_string(credKeylet.key)}),
                            Ter(expired ? TER{tecEXPIRED} : TER{tesSUCCESS}));
                        env.close();
                        Number const paid = expired ? Number{0} : asset(10).number();
                        BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - paid);
                        BEAST_EXPECT(static_cast<bool>(env.le(credKeylet)) == !expired);
                    }
                }
            }
        }
    }

    // The submitter requires a destination tag. A VaultWithdraw to self needs
    // one. With the fix so does a LoanBrokerCoverWithdraw to self; without it,
    // that payout succeeds with no tag.
    void
    testSelfDestinationTag()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const payout : {Payout::Vault, Payout::Cover})
            {
                for (bool const named : {false, true})
                {
                    testcase << payoutName(payout) << " self destination" << (named ? " named" : "")
                             << ", tag required" << fixSuffix(fix);

                    Env env{*this, featuresWith(fix)};
                    Accounts const a;
                    PrettyAsset const asset = setupAsset(env, AssetKind::Iou, a, {});
                    Source const src = setupSource(env, payout, a, asset);
                    env(fset(src.submitter, asfRequireDest));
                    env.close();

                    Number const sourceBefore = sourceBalance(env, src);
                    bool const tagNeeded = fix || payout == Payout::Vault;
                    env(selfPayoutTx(src, 10, named),
                        Ter(tagNeeded ? TER{tecDST_TAG_NEEDED} : TER{tesSUCCESS}));
                    env.close();
                    Number const paid = tagNeeded ? Number{0} : asset(10).number();
                    BEAST_EXPECT(sourceBalance(env, src) == sourceBefore - paid);

                    env(selfPayoutTx(src, 10, named), DestTag(7));
                    env.close();
                    BEAST_EXPECT(
                        sourceBalance(env, src) == sourceBefore - paid - asset(10).number());
                }
            }
        }
    }

    // The issuer of an MPT holds vault shares or broker cover in it, and locks
    // the MPT. Funds can always go to the issuer, so it can still withdraw to
    // itself. Without the fix that payout fails with tefINTERNAL. A holder in
    // the same position is still stopped by the lock.
    void
    testIssuerSelfWithdrawLockedMpt()
    {
        using namespace test::jtx;

        for (bool const fix : {true, false})
        {
            for (auto const payout : {Payout::Vault, Payout::Cover})
            {
                testcase << payoutName(payout) << " MPT issuer to itself, MPT locked"
                         << fixSuffix(fix);

                Env env{*this, featuresWith(fix)};
                Accounts const a;
                PrettyAsset const asset = setupAsset(env, AssetKind::Mpt, a, {});
                Source const issuerSrc = setupSource(env, payout, a, asset, a.issuer);
                Source const holderSrc = setupSource(env, payout, a, asset);

                MPTTester mpt{env, a.issuer, asset.raw().get<MPTIssue>().getMptID()};
                mpt.set({.flags = tfMPTLock});
                env.close();

                Number const issuerBefore = sourceBalance(env, issuerSrc);
                Number const holderBefore = sourceBalance(env, holderSrc);
                env(payoutTx(issuerSrc, 10), Ter(fix ? TER{tesSUCCESS} : TER{tefINTERNAL}));
                env(payoutTx(holderSrc, 10), Ter(tecLOCKED));
                env.close();

                Number const issuerPaid = fix ? asset(10).number() : Number{0};
                BEAST_EXPECT(sourceBalance(env, issuerSrc) == issuerBefore - issuerPaid);
                BEAST_EXPECT(sourceBalance(env, holderSrc) == holderBefore);
            }
        }
    }

public:
    void
    run() override
    {
        testThirdPartyRefused();
        testRefusedBeforeDestinationChecks();
        testExpiredCredentialKept();
        testIssuerSubmitter();
        testIssuerDestination();
        testSelfDestination();
        testSubmitterCannotHold();
        testPrivateVaultLostAccess();
        testDestinationOwesIssuer();
        testPayoutBelowRequest();
        testSelfExpiredCredential();
        testSelfDestinationTag();
        testIssuerSelfWithdrawLockedMpt();
    }
};

BEAST_DEFINE_TESTSUITE(VaultWithdrawDestination, app, xrpl);

}  // namespace xrpl
