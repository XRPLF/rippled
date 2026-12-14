#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/app/vault/VaultFixedPrecisionBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/credentials.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace xrpl {

// fixLendingProtocolV1_2 rounds share conversions down to the vault's conversion grid: one drop of
// XRP, one MPT, or one unit of a FixedPrecision IOU vault's base Scale. After a near-total loss
// every holder's shares can convert to zero, and a VaultWithdraw or VaultClawback that burns shares
// for nothing is refused unless it burns every outstanding share. With two or more such holders the
// vault could never be emptied. A dust exit lets a holder burn its whole balance for nothing.
class VaultDustExit_test : public VaultFixedPrecisionBase
{
    enum class AssetType { XRP, MPT, IOU };

    static std::string
    name(AssetType assetType)
    {
        switch (assetType)
        {
            case AssetType::XRP:
                return "XRP";
            case AssetType::MPT:
                return "MPT";
            case AssetType::IOU:
                return "IOU";
        }
        return "?";
    }

    // Each holder deposits, one loan lends every deposit, and the loan defaults. The First-Loss
    // Capital then returns principal * CoverRateMinimum * CoverRateLiquidation to the vault: with
    // the defaults, 500 * 1% * 20% = 1 unit for 500 shares.
    struct Scenario
    {
        VaultVersion version = VaultVersion::FixedPrecision;
        AssetType assetType = AssetType::MPT;
        std::vector<std::int64_t> deposits{250, 250};
        // Defaults to the sum of the deposits.
        std::optional<Number> principal = std::nullopt;
        TenthBips32 coverRateMinimum{1'000};
        TenthBips32 coverRateLiquidation{20'000};
        Number cover{1'000};
        // IOU only.
        std::optional<std::uint8_t> scale = std::nullopt;
        std::optional<std::uint32_t> vaultFlags = std::nullopt;
        // tfLoanDefault, then the loan is deleted and the vault reaches its Redemption phase;
        // tfLoanImpair leaves the loan open.
        std::uint32_t loanManageFlag = tfLoanDefault;
        // A CashBasis or Legacy vault is created without fixLendingProtocolV1_2, which is then
        // enabled when fix is set. A FixedPrecision vault is created under fixLendingProtocolV1_2,
        // or under LendingProtocolV1_3 when fix is not set (featuresFor).
        bool fix = true;
        // The vault owner is the first holder.
        bool ownerHolds = false;
    };

    // An IOU vault at Scale 6: two depositors of 500, one loan of 1000 and cover rates of 0.001%
    // and 0.01%. The cover owed is 1000 * 0.001% * 0.01% = 0.000001, one unit: half a unit for
    // each holder.
    static Scenario
    iouScenario(VaultVersion version)
    {
        return {
            .version = version,
            .assetType = AssetType::IOU,
            .deposits = {500, 500},
            .coverRateMinimum = TenthBips32{1},
            .coverRateLiquidation = TenthBips32{10},
            .cover = Number{10},
            .scale = 6,
        };
    }

    // Integral assets: two holders of 250 shares, one unit left.
    static Scenario
    integralScenario(VaultVersion version, AssetType assetType)
    {
        return {.version = version, .assetType = assetType};
    }

    struct World
    {
        test::jtx::Env& env;
        Scenario scenario;
        test::jtx::Account issuer{"issuer"};
        test::jtx::Account owner{"owner"};
        test::jtx::Account borrower{"borrower"};
        std::vector<test::jtx::Account> holders;
        Asset asset{xrpIssue()};
        Keylet vaultKeylet{keylet::vault(uint256{})};
        Keylet brokerKeylet{keylet::loanBroker(uint256{})};
        Keylet loanKeylet{keylet::loan(uint256{})};
        std::optional<NetClock::time_point> redemptionDate;

        [[nodiscard]] STAmount
        amount(Number const& n) const
        {
            return STAmount{asset, n};
        }

        [[nodiscard]] MPTIssue
        share() const
        {
            return MPTIssue{env.le(vaultKeylet)->at(sfShareMPTID)};
        }

        [[nodiscard]] Number
        shares(test::jtx::Account const& holder) const
        {
            auto const token = env.le(keylet::mptoken(share().getMptID(), holder.id()));
            return token ? Number{static_cast<std::int64_t>(token->getFieldU64(sfMPTAmount))}
                         : Number{0};
        }

        [[nodiscard]] bool
        hasShareToken(test::jtx::Account const& holder) const
        {
            return env.le(keylet::mptoken(share().getMptID(), holder.id())) != nullptr;
        }
    };

    // The amendments under which VaultCreate makes a vault of this version. Without fix, a
    // FixedPrecision vault comes from LendingProtocolV1_3, as in 3.5.0.
    static FeatureBitset
    featuresFor(VaultVersion version, bool fix = true)
    {
        switch (version)
        {
            case VaultVersion::FixedPrecision:
                return fix ? features() : fixedPrecisionAsIn350(features());
            case VaultVersion::CashBasis:
                return withoutFixedPrecision(features());
            case VaultVersion::Legacy:
                return features() - featureLendingProtocolV1_1 - featureLendingProtocolV1_3 -
                    fixLendingProtocolV1_2;
        }
        return features();
    }

    static TER
    submit(test::jtx::Env& env, json::Value const& tx)
    {
        env(tx, test::jtx::Ter(std::ignore));
        TER const ter = env.ter();
        env.close();
        return ter;
    }

    void
    expectTer(TER got, TER expected)
    {
        BEAST_EXPECTS(got == expected, transToken(got));
    }

    static TER
    withdrawShares(
        World const& w,
        test::jtx::Account const& holder,
        Number const& count,
        std::optional<test::jtx::Account> const& destination = std::nullopt)
    {
        auto tx = test::jtx::Vault::withdraw(
            {.depositor = holder, .id = w.vaultKeylet.key, .amount = STAmount{w.share(), count}});
        if (destination)
            tx[sfDestination] = destination->human();
        return submit(w.env, tx);
    }

    static TER
    withdrawAll(World const& w, test::jtx::Account const& holder)
    {
        return withdrawShares(w, holder, w.shares(holder));
    }

    static TER
    issuerClawback(
        World const& w,
        test::jtx::Account const& holder,
        std::optional<STAmount> const& amount = std::nullopt)
    {
        return submit(
            w.env,
            test::jtx::Vault::clawback(
                {.issuer = w.issuer, .id = w.vaultKeylet.key, .holder = holder, .amount = amount}));
    }

    // Builds the scenario up to the defaulted (or impaired) loan.
    World
    setup(test::jtx::Env& env, Scenario const& s)
    {
        using namespace test::jtx;

        World w{
            .env = env,
            .scenario = s,
            .holders = {},
            .redemptionDate = std::nullopt,
        };
        for (std::size_t i = 0; i < s.deposits.size(); ++i)
        {
            if (s.ownerHolds && i == 0)
            {
                w.holders.push_back(w.owner);
            }
            else
            {
                w.holders.emplace_back("holder" + std::to_string(i));
            }
        }
        // The holders other than the owner, which is set up with the issuer and borrower.
        std::vector<test::jtx::Account> others;
        for (auto const& holder : w.holders)
        {
            if (holder.id() != w.owner.id())
                others.push_back(holder);
        }

        env.fund(XRP(1'000'000), w.issuer, w.owner, w.borrower);
        for (auto const& holder : others)
            env.fund(XRP(1'000'000), holder);
        env.close();

        // Every holder gets exactly its deposit, the owner the cover.
        Number const plenty{1'000'000};
        switch (s.assetType)
        {
            case AssetType::XRP:
                w.asset = xrpIssue();
                break;
            case AssetType::IOU: {
                env(fset(w.issuer, asfAllowTrustLineClawback));
                env.close();
                w.asset = w.issuer["USD"].issue();
                for (auto const& account : {w.owner, w.borrower})
                    env(trust(account, w.amount(plenty)));
                for (auto const& holder : others)
                    env(trust(holder, w.amount(plenty)));
                env.close();
                break;
            }
            case AssetType::MPT: {
                MPTTester mpt{env, w.issuer, kMptInitNoFund};
                mpt.create({.flags = tfMPTCanTransfer | tfMPTCanClawback});
                w.asset = mpt.issuanceID();
                mpt.authorize({.account = w.owner});
                mpt.authorize({.account = w.borrower});
                for (auto const& holder : others)
                    mpt.authorize({.account = holder});
                env.close();
                break;
            }
        }
        if (s.assetType != AssetType::XRP)
        {
            if (s.cover != beast::kZero)
                env(pay(w.issuer, w.owner, w.amount(s.cover)));
            for (std::size_t i = 0; i < w.holders.size(); ++i)
                env(pay(w.issuer, w.holders[i], w.amount(Number{s.deposits[i]})));
            env.close();
        }

        Vault const vault{env};
        std::optional<NetClock::time_point> subscriptionDate;
        auto createTx = [&] {
            if (s.version == VaultVersion::Legacy)
            {
                auto [tx, keylet] =
                    vault.create({.owner = w.owner, .asset = w.asset, .flags = s.vaultFlags});
                w.vaultKeylet = keylet;
                return tx;
            }
            std::chrono::seconds const investmentWindow{1'000'000};
            auto [tx, keylet, subscription] = vault.createClosedEnded({
                .owner = w.owner,
                .asset = w.asset,
                .flags = s.vaultFlags,
                .subscriptionOffset = std::chrono::seconds{60},
                .investmentWindow = investmentWindow,
            });
            w.vaultKeylet = keylet;
            subscriptionDate = subscription;
            w.redemptionDate = subscription + investmentWindow;
            return tx;
        }();
        if (s.scale)
            createTx[sfScale] = *s.scale;
        env(createTx);
        env.close();
        if (auto const sle = env.le(w.vaultKeylet); BEAST_EXPECT(sle))
        {
            BEAST_EXPECT(getVaultVersion(sle) == s.version);
        }
        if (s.fix && !env.current()->rules().enabled(fixLendingProtocolV1_2))
        {
            env.enableFeature(fixLendingProtocolV1_2);
            env.close();
        }
        BEAST_EXPECT(env.current()->rules().enabled(fixLendingProtocolV1_2) == s.fix);

        Number principal{0};
        for (std::size_t i = 0; i < w.holders.size(); ++i)
        {
            env(vault.deposit({
                .depositor = w.holders[i],
                .id = w.vaultKeylet.key,
                .amount = w.amount(Number{s.deposits[i]}),
            }));
            principal += Number{s.deposits[i]};
        }
        env.close();
        if (subscriptionDate)
            vault.closePastSubscription(*subscriptionDate);

        w.brokerKeylet = keylet::loanBroker(w.owner.id(), SeqProxy::rawSequence(env.seq(w.owner)));
        env(loan_broker::set(w.owner, w.vaultKeylet.key),
            loan_broker::kCoverRateMinimum(s.coverRateMinimum),
            loan_broker::kCoverRateLiquidation(s.coverRateLiquidation));
        env.close();
        if (s.cover != beast::kZero)
        {
            env(loan_broker::coverDeposit(w.owner, w.brokerKeylet.key, w.amount(s.cover)));
            env.close();
        }

        auto const broker = env.le(w.brokerKeylet);
        if (!BEAST_EXPECT(broker))
            return w;
        w.loanKeylet =
            keylet::loan(w.brokerKeylet.key, SeqProxy::rawSequence(broker->at(sfLoanSequence)));
        std::uint32_t const interval = 120;
        std::uint32_t const grace = 60;
        env(loan::set(w.borrower, w.brokerKeylet.key, s.principal.value_or(principal)),
            loan::kInterestRate(TenthBips32{0}),
            loan::kGracePeriod(grace),
            loan::kPaymentInterval(interval),
            loan::kPaymentTotal(1),
            Sig(sfCounterpartySignature, w.owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        if (!BEAST_EXPECT(env.le(w.loanKeylet)))
            return w;

        // A loan can be impaired once it is late, and defaulted after its grace period.
        env.close(
            std::chrono::seconds{
                s.loanManageFlag == tfLoanDefault ? interval + grace : interval + 10});
        env(loan::manage(w.owner, w.loanKeylet.key, s.loanManageFlag));
        env.close();
        if (s.loanManageFlag != tfLoanDefault)
            return w;

        env(loan::del(w.owner, w.loanKeylet.key));
        env.close();
        if (w.redemptionDate)
            env.close(*w.redemptionDate + std::chrono::seconds{10});
        return w;
    }

    // Deletes the LoanBroker and then the vault, which must be empty.
    void
    deleteVault(World const& w)
    {
        using namespace test::jtx;
        BEAST_EXPECT(isTesSuccess(submit(w.env, loan_broker::del(w.owner, w.brokerKeylet.key))));
        BEAST_EXPECT(isTesSuccess(submit(w.env, Vault::del({w.owner, w.vaultKeylet.key}))));
        BEAST_EXPECT(!w.env.le(w.vaultKeylet));
    }

    [[nodiscard]] static Number
    assetsTotal(World const& w)
    {
        return getAssetsTotal(w.env.le(w.vaultKeylet));
    }

    [[nodiscard]] static Number
    assetsAvailable(World const& w)
    {
        return w.env.le(w.vaultKeylet)->at(sfAssetsAvailable);
    }

    // The holder's balance of the vault asset, with the fees it paid in XRP added back.
    [[nodiscard]] static Number
    assetBalance(World const& w, test::jtx::Account const& holder, int feesPaid)
    {
        Number balance = w.env.balance(holder, w.asset).value();
        if (w.asset.native())
            balance += Number{feesPaid} * Number{w.env.current()->fees().base.drops()};
        return balance;
    }

    // debit burns the holder's whole balance for nothing: the vault and the holder's assets do
    // not change, and its share MPToken is removed, or kept empty for the vault owner. An XRP
    // holder pays one fee.
    template <typename Debit>
    void
    expectDustExit(World const& w, test::jtx::Account const& holder, Debit const& debit)
    {
        Number const total = assetsTotal(w);
        Number const available = assetsAvailable(w);
        Number const balance = assetBalance(w, holder, 0);
        TER const ter = debit();
        BEAST_EXPECTS(isTesSuccess(ter), transToken(ter));
        BEAST_EXPECT(assetsTotal(w) == total);
        BEAST_EXPECT(assetsAvailable(w) == available);
        BEAST_EXPECT(assetBalance(w, holder, 1) == balance);
        if (holder.id() == w.owner.id())
        {
            BEAST_EXPECT(w.hasShareToken(holder));
            BEAST_EXPECT(w.shares(holder) == beast::kZero);
        }
        else
        {
            BEAST_EXPECT(!w.hasShareToken(holder));
        }
    }

    // Two holders whose shares are each worth half a unit leave: the first by a dust exit, the
    // second, now the last holder, by a final withdrawal of the unit left. The vault is deleted.
    void
    testTwoDustHoldersExit(Scenario const& s)
    {
        testcase(
            "Two dust holders leave a " + versionName(s.version) + " " + name(s.assetType) +
            " vault, which is deleted");
        test::jtx::Env env{*this, featuresFor(s.version)};
        World const w = setup(env, s);
        auto const& first = w.holders[0];
        auto const& last = w.holders[1];

        // An IOU vault that is not FixedPrecision has no unit grid: the shares are worth half
        // of what is left, and are paid out.
        bool const dust =
            s.version == VaultVersion::FixedPrecision || s.assetType != AssetType::IOU;
        Number const left = assetsTotal(w);
        if (dust)
        {
            Number const unit =
                s.assetType == AssetType::IOU ? Number{1, -s.scale.value_or(0)} : Number{1};
            BEAST_EXPECT(left == unit);
            BEAST_EXPECT(assetsAvailable(w) == unit);
        }
        else
        {
            BEAST_EXPECT(left > beast::kZero);
        }

        if (dust)
        {
            expectDustExit(w, first, [&] { return withdrawAll(w, first); });
        }
        else
        {
            Number const firstBalance = assetBalance(w, first, 0);
            TER const ter = withdrawAll(w, first);
            BEAST_EXPECTS(isTesSuccess(ter), transToken(ter));
            BEAST_EXPECT(assetBalance(w, first, 1) > firstBalance);
        }

        Number const lastBalance = assetBalance(w, last, 0);
        Number const remaining = assetsAvailable(w);
        TER const lastTer = withdrawAll(w, last);
        BEAST_EXPECTS(isTesSuccess(lastTer), transToken(lastTer));
        BEAST_EXPECT(assetBalance(w, last, 1) == lastBalance + remaining);
        BEAST_EXPECT(assetsTotal(w) == beast::kZero);
        deleteVault(w);
    }

    // Two units for 334/333/333 shares (1000 * 1% * 20%): each holder's balance is worth about
    // 0.67 units. The first holder's dust exit leaves its value to the others; the second's 333 of
    // 666 shares are then worth one unit, which it is paid, and the last holder takes the unit
    // left.
    void
    testThreeWaySplit(AssetType assetType)
    {
        testcase("Three-way split of two units in a FixedPrecision " + name(assetType) + " vault");
        test::jtx::Env env{*this, featuresFor(VaultVersion::FixedPrecision)};
        Scenario s = integralScenario(VaultVersion::FixedPrecision, assetType);
        s.deposits = {334, 333, 333};
        World const w = setup(env, s);
        BEAST_EXPECT(assetsTotal(w) == Number{2});

        expectDustExit(w, w.holders[0], [&] { return withdrawAll(w, w.holders[0]); });

        Number const secondBalance = assetBalance(w, w.holders[1], 0);
        TER const second = withdrawAll(w, w.holders[1]);
        BEAST_EXPECTS(isTesSuccess(second), transToken(second));
        BEAST_EXPECT(assetBalance(w, w.holders[1], 1) == secondBalance + Number{1});
        BEAST_EXPECT(assetsTotal(w) == Number{1});

        Number const lastBalance = assetBalance(w, w.holders[2], 0);
        TER const last = withdrawAll(w, w.holders[2]);
        BEAST_EXPECTS(isTesSuccess(last), transToken(last));
        BEAST_EXPECT(assetBalance(w, w.holders[2], 1) == lastBalance + Number{1});
        deleteVault(w);
    }

    // Shares that cannot be transferred leave the holders no way to pool them: the dust exit is
    // the only way out.
    void
    testNonTransferableShares()
    {
        testcase("Dust exit from a vault with non-transferable shares");
        test::jtx::Env env{*this, featuresFor(VaultVersion::FixedPrecision)};
        Scenario s = integralScenario(VaultVersion::FixedPrecision, AssetType::MPT);
        s.vaultFlags = tfVaultShareNonTransferable;
        World const w = setup(env, s);

        // The holders cannot pool their shares.
        BEAST_EXPECT(!isTesSuccess(submit(
            env,
            test::jtx::pay(
                w.holders[0], w.holders[1], STAmount{w.share(), w.shares(w.holders[0])}))));

        expectDustExit(w, w.holders[0], [&] { return withdrawAll(w, w.holders[0]); });
        BEAST_EXPECT(isTesSuccess(withdrawAll(w, w.holders[1])));
        deleteVault(w);
    }

    // Only the whole balance, redeemed in shares, to the holder itself, is a dust exit.
    void
    testGuards()
    {
        using namespace test::jtx;

        {
            testcase("Dust exit guards, FixedPrecision MPT vault");
            Env env{*this, featuresFor(VaultVersion::FixedPrecision)};
            World const w =
                setup(env, integralScenario(VaultVersion::FixedPrecision, AssetType::MPT));
            auto const& holder = w.holders[0];
            Number const held = w.shares(holder);

            // A partial redemption that rounds to zero.
            expectTer(withdrawShares(w, holder, Number{100}), tecPRECISION_LOSS);
            // The whole balance, returned to the issuer.
            expectTer(withdrawShares(w, holder, held, w.issuer), tecPRECISION_LOSS);
            // In assets: one unit takes all 500 shares.
            expectTer(
                submit(
                    env,
                    Vault::withdraw({
                        .depositor = holder,
                        .id = w.vaultKeylet.key,
                        .amount = w.amount(Number{1}),
                    })),
                tecINSUFFICIENT_FUNDS);
            // Issuer clawback with an Amount: one unit takes all 500 shares, more than the
            // holder has.
            expectTer(issuerClawback(w, holder, w.amount(Number{1})), tecINSUFFICIENT_FUNDS);
            // The vault owner can burn shares only in an empty vault.
            expectTer(
                submit(
                    env,
                    Vault::clawback(
                        {.issuer = w.owner, .id = w.vaultKeylet.key, .holder = holder})),
                tecNO_PERMISSION);
            BEAST_EXPECT(w.shares(holder) == held);
        }

        {
            testcase("Dust exit guards, FixedPrecision IOU vault");
            Env env{*this, featuresFor(VaultVersion::FixedPrecision)};
            World const w = setup(env, iouScenario(VaultVersion::FixedPrecision));
            auto const& holder = w.holders[0];
            Number const held = w.shares(holder);
            STAmount const halfUnit = w.amount(Number{5, -7});

            expectTer(withdrawShares(w, holder, held / 2), tecPRECISION_LOSS);
            expectTer(withdrawShares(w, holder, held, w.issuer), tecPRECISION_LOSS);
            // Half a unit in assets is exactly the holder's balance, worth nothing.
            expectTer(
                submit(
                    env,
                    Vault::withdraw(
                        {.depositor = holder, .id = w.vaultKeylet.key, .amount = halfUnit})),
                tecPRECISION_LOSS);
            expectTer(issuerClawback(w, holder, halfUnit), tecPRECISION_LOSS);
            BEAST_EXPECT(w.shares(holder) == held);
        }
    }

    // The issuer's clawback of a whole balance (no Amount) is a dust exit when the balance is
    // worthless even if the vault's impaired loans recover.
    void
    testIssuerClawback()
    {
        using namespace test::jtx;

        for (auto const& s : {
                 integralScenario(VaultVersion::FixedPrecision, AssetType::MPT),
                 iouScenario(VaultVersion::FixedPrecision),
             })
        {
            testcase("Issuer clawback dust exit, FixedPrecision " + name(s.assetType) + " vault");
            Env env{*this, featuresFor(s.version)};
            World const w = setup(env, s);
            auto const& holder = w.holders[0];
            Number const issuerBalance = env.balance(w.issuer, w.asset).value();

            expectDustExit(w, holder, [&] { return issuerClawback(w, holder); });
            BEAST_EXPECT(env.balance(w.issuer, w.asset).value() == issuerBalance);
            BEAST_EXPECT(isTesSuccess(withdrawAll(w, w.holders[1])));
            deleteVault(w);
        }

        {
            // 1000 deposited, 999 lent and impaired: AssetsTotal 1000, LossUnrealized 999. The
            // 400 shares are worth 0.4 net of the loss but 400 if the loan recovers.
            testcase("Issuer clawback is not a dust exit when only the loss makes it dust");
            Env env{*this, featuresFor(VaultVersion::FixedPrecision)};
            Scenario s = integralScenario(VaultVersion::FixedPrecision, AssetType::MPT);
            s.deposits = {600, 400};
            s.principal = Number{999};
            s.coverRateMinimum = TenthBips32{0};
            s.coverRateLiquidation = TenthBips32{0};
            s.cover = Number{0};
            s.loanManageFlag = tfLoanImpair;
            World const w = setup(env, s);
            auto const vault = env.le(w.vaultKeylet);
            if (!BEAST_EXPECT(vault))
                return;
            BEAST_EXPECT(getAssetsTotal(vault) == Number{1'000});
            BEAST_EXPECT(vault->at(sfLossUnrealized) == Number{999});

            auto const& holder = w.holders[1];
            expectTer(issuerClawback(w, holder), tecPRECISION_LOSS);
            BEAST_EXPECT(w.shares(holder) == Number{400});
        }
    }

    // 1000 deposited, 999 lent and impaired: AssetsTotal 1000, LossUnrealized 999. The 400 shares
    // are worth 0.4 net of the loss but 400 if the loan recovers, so withdrawing them all is not a
    // dust exit: the holder waits for the loan to recover or default instead of leaving that value
    // to the other holders. Once the loan defaults, the loss is realized and the same withdrawal
    // is a dust exit. A closed-ended vault is taken to its Redemption phase first.
    void
    testWithdrawalNotDustWhenOnlyTheLossMakesItDust(VaultVersion version)
    {
        testcase(
            "Withdrawal is not a dust exit when only the loss makes it dust, " +
            versionName(version) + " MPT vault");
        using namespace test::jtx;
        Env env{*this, featuresFor(version)};
        Scenario s = integralScenario(version, AssetType::MPT);
        s.deposits = {600, 400};
        s.principal = Number{999};
        s.coverRateMinimum = TenthBips32{0};
        s.coverRateLiquidation = TenthBips32{0};
        s.cover = Number{0};
        s.loanManageFlag = tfLoanImpair;
        World const w = setup(env, s);
        if (w.redemptionDate)
            env.close(*w.redemptionDate + std::chrono::seconds{10});
        auto const vault = env.le(w.vaultKeylet);
        if (!BEAST_EXPECT(vault))
            return;
        BEAST_EXPECT(getAssetsTotal(vault) == Number{1'000});
        BEAST_EXPECT(vault->at(sfLossUnrealized) == Number{999});

        auto const& holder = w.holders[1];
        expectTer(withdrawAll(w, holder), tecPRECISION_LOSS);
        BEAST_EXPECT(w.shares(holder) == Number{400});

        // Past the grace period, the loan defaults with no cover: AssetsTotal 1.
        env.close(std::chrono::seconds{60});
        expectTer(submit(env, loan::manage(w.owner, w.loanKeylet.key, tfLoanDefault)), tesSUCCESS);
        BEAST_EXPECT(assetsTotal(w) == Number{1});
        expectDustExit(w, holder, [&] { return withdrawAll(w, holder); });
    }

    // A share worth just under one unit: 2,998 shares for 2,997 units. A one-unit withdrawal
    // burns one share for nothing and stays refused, in shares as in assets.
    void
    testSubUnitShareKeepsGuard()
    {
        testcase("A share worth just under one unit keeps the zero-payout guard");
        using namespace test::jtx;
        Env env{*this, featuresFor(VaultVersion::FixedPrecision)};
        Scenario s = integralScenario(VaultVersion::FixedPrecision, AssetType::MPT);
        s.deposits = {1'000, 1'001, 997};
        s.principal = Number{1};
        s.coverRateMinimum = TenthBips32{0};
        s.coverRateLiquidation = TenthBips32{0};
        s.cover = Number{0};
        World const w = setup(env, s);
        BEAST_EXPECT(assetsTotal(w) == Number{2'997});

        auto const& holder = w.holders[0];
        expectTer(
            submit(
                env,
                Vault::withdraw(
                    {.depositor = holder, .id = w.vaultKeylet.key, .amount = w.amount(Number{1})})),
            tecPRECISION_LOSS);
        expectTer(withdrawShares(w, holder, Number{1}), tecPRECISION_LOSS);
        BEAST_EXPECT(w.shares(holder) == Number{1'000});
    }

    // The vault owner is a holder too. Its dust exit burns its whole balance for nothing but keeps
    // its empty share MPToken, as any withdrawal or clawback by or from the owner does. ValidVault
    // accepts the burn because the holder's token is gone or empty.
    void
    testOwnerDustExit()
    {
        using namespace test::jtx;

        Scenario s = integralScenario(VaultVersion::FixedPrecision, AssetType::MPT);
        s.ownerHolds = true;

        {
            testcase("Owner withdrawal dust exit keeps its empty share MPToken");
            Env env{*this, featuresFor(s.version)};
            World const w = setup(env, s);
            expectDustExit(w, w.owner, [&] { return withdrawAll(w, w.owner); });
            BEAST_EXPECT(isTesSuccess(withdrawAll(w, w.holders[1])));
            deleteVault(w);
        }

        {
            testcase("Issuer clawback dust exit from the owner keeps its empty share MPToken");
            Env env{*this, featuresFor(s.version)};
            World const w = setup(env, s);
            expectDustExit(w, w.owner, [&] { return issuerClawback(w, w.owner); });
            BEAST_EXPECT(isTesSuccess(withdrawAll(w, w.holders[1])));
            deleteVault(w);
        }
    }

    // Without fixLendingProtocolV1_2 there is no dust exit. The share conversions round to nearest,
    // and half a unit rounds to zero: fixCleanup3_4_0 refuses the zero-payout withdrawal, and the
    // zero-recovery clawback still fails ValidVault, as before.
    void
    testWithoutFix(VaultVersion version)
    {
        testcase(
            "No dust exit without fixLendingProtocolV1_2, " + versionName(version) + " MPT vault");
        test::jtx::Env env{*this, featuresFor(version, false)};
        Scenario s = integralScenario(version, AssetType::MPT);
        s.fix = false;
        World const w = setup(env, s);
        auto const& holder = w.holders[0];
        Number const held = w.shares(holder);

        expectTer(withdrawAll(w, holder), tecPRECISION_LOSS);
        expectTer(issuerClawback(w, holder), tecINVARIANT_FAILED);
        BEAST_EXPECT(w.shares(holder) == held);
    }

    // A dust exit that presents an expired credential. With fixLendingProtocolV1_2 it fails with
    // tecEXPIRED and deletes the credential, as any withdrawal to self does, and the holder can
    // then leave without it. Without the fix there is no dust exit: the withdrawal fails with
    // tecPRECISION_LOSS, as in testWithoutFix, and the expired credential is ignored.
    void
    testDustExitExpiredCredential(bool fix)
    {
        using namespace test::jtx;
        testcase(
            std::string{"Dust exit with an expired credential"} +
            (fix ? "" : " without fixLendingProtocolV1_2"));

        Scenario s = integralScenario(VaultVersion::FixedPrecision, AssetType::MPT);
        s.fix = fix;
        Env env{*this, featuresFor(s.version, fix)};
        World const w = setup(env, s);
        auto const& holder = w.holders[0];
        Number const held = w.shares(holder);
        Keylet const credKeylet = expiredCredential(env, holder, w.issuer);
        BEAST_EXPECT(env.le(credKeylet));

        env(Vault::withdraw({
                .depositor = holder,
                .id = w.vaultKeylet.key,
                .amount = STAmount{w.share(), held},
            }),
            credentials::Ids({to_string(credKeylet.key)}),
            Ter(fix ? TER{tecEXPIRED} : TER{tecPRECISION_LOSS}));
        env.close();
        BEAST_EXPECT(w.shares(holder) == held);
        BEAST_EXPECT(static_cast<bool>(env.le(credKeylet)) == !fix);

        if (fix)
            expectDustExit(w, holder, [&] { return withdrawAll(w, holder); });
    }

    // Two holders of 1000 each, one loan of all 2000 with no cover, impaired: LossUnrealized is
    // the vault's whole total, so shares priced net of the loss are worth nothing. Each share
    // still claims its part of the loan should it recover. A closed-ended vault is taken to its
    // Redemption phase.
    World
    setupFullyImpaired(test::jtx::Env& env, VaultVersion version, AssetType assetType, bool fix)
    {
        Scenario s = integralScenario(version, assetType);
        s.deposits = {1'000, 1'000};
        s.coverRateMinimum = TenthBips32{0};
        s.coverRateLiquidation = TenthBips32{0};
        s.cover = Number{0};
        s.loanManageFlag = tfLoanImpair;
        s.fix = fix;
        if (assetType == AssetType::IOU)
            s.scale = 6;
        World w = setup(env, s);
        if (w.redemptionDate)
            env.close(*w.redemptionDate + std::chrono::seconds{10});
        if (auto const vault = env.le(w.vaultKeylet); BEAST_EXPECT(vault))
        {
            BEAST_EXPECT(getAssetsTotal(vault) == Number{2'000});
            BEAST_EXPECT(vault->at(sfLossUnrealized) == Number{2'000});
            BEAST_EXPECT(vault->at(sfAssetsAvailable) == beast::kZero);
        }
        return w;
    }

    // Repays the loan in full, late, and deletes it.
    static void
    repayAndDeleteLoan(World const& w)
    {
        using namespace test::jtx;
        auto const ter = submit(
            w.env,
            loan::pay(w.borrower, w.loanKeylet.key, w.amount(Number{2'000}), tfLoanLatePayment));
        if (isTesSuccess(ter))
            submit(w.env, loan::del(w.owner, w.loanKeylet.key));
    }

    // In a fully impaired vault, a redemption would burn shares for nothing while they still claim
    // half of the loan. fixLendingProtocolV1_2 refuses it, in any form; once the loan is repaid
    // both holders get their 1000 back. Without the fix the first holder's shares burn for nothing
    // and the second, now the only holder, takes all 2000 after the repayment.
    void
    testFullyImpairedRedemption(VaultVersion version, AssetType assetType, bool fix)
    {
        testcase(
            "Redemption from a fully impaired " + versionName(version) + " " + name(assetType) +
            " vault" + (fix ? "" : " without fixLendingProtocolV1_2"));
        using namespace test::jtx;
        Env env{*this, featuresFor(version, fix)};
        World const w = setupFullyImpaired(env, version, assetType, fix);
        auto const& first = w.holders[0];
        auto const& second = w.holders[1];
        Number const held = w.shares(first);
        Number const firstBalance = assetBalance(w, first, 0);
        Number const secondBalance = assetBalance(w, second, 0);
        int firstFees = 0;

        if (fix)
        {
            expectTer(withdrawAll(w, first), tecPRECISION_LOSS);
            expectTer(withdrawShares(w, first, held / 2), tecPRECISION_LOSS);
            // XRP has no issuer to return it to, and no third party can be paid.
            if (assetType != AssetType::XRP)
            {
                expectTer(withdrawShares(w, first, held, w.issuer), tecPRECISION_LOSS);
            }
            else
            {
                expectTer(withdrawShares(w, first, held, second), tecNO_PERMISSION);
            }
            firstFees += 3;
            if (assetType != AssetType::XRP)
                expectTer(issuerClawback(w, first), tecPRECISION_LOSS);
            BEAST_EXPECT(w.shares(first) == held);
        }
        else
        {
            expectTer(withdrawAll(w, first), tesSUCCESS);
            firstFees += 1;
            BEAST_EXPECT(w.shares(first) == beast::kZero);
            BEAST_EXPECT(assetBalance(w, first, firstFees) == firstBalance);
        }

        repayAndDeleteLoan(w);
        if (auto const vault = w.env.le(w.vaultKeylet); BEAST_EXPECT(vault))
        {
            BEAST_EXPECT(vault->at(sfLossUnrealized) == beast::kZero);
            BEAST_EXPECT(vault->at(sfAssetsAvailable) == Number{2'000});
        }

        expectTer(withdrawAll(w, second), tesSUCCESS);
        if (fix)
        {
            BEAST_EXPECT(assetBalance(w, second, 1) == secondBalance + Number{1'000});
            expectTer(withdrawAll(w, first), tesSUCCESS);
            firstFees += 1;
            BEAST_EXPECT(assetBalance(w, first, firstFees) == firstBalance + Number{1'000});
        }
        else
        {
            BEAST_EXPECT(assetBalance(w, second, 1) == secondBalance + Number{2'000});
        }
        BEAST_EXPECT(assetsTotal(w) == beast::kZero);
        deleteVault(w);
    }

    // The fully impaired loan defaults with no cover: the loss is realized and the vault holds
    // nothing. Both holders burn their shares for nothing, the second by a final withdrawal, and
    // the vault is deleted. The same with or without fixLendingProtocolV1_2.
    void
    testFullyImpairedDefault(VaultVersion version, AssetType assetType, bool fix)
    {
        testcase(
            "Exit after a fully impaired " + versionName(version) + " " + name(assetType) +
            " vault defaults" + (fix ? "" : " without fixLendingProtocolV1_2"));
        using namespace test::jtx;
        Env env{*this, featuresFor(version, fix)};
        World const w = setupFullyImpaired(env, version, assetType, fix);

        // Past the grace period.
        env.close(std::chrono::seconds{60});
        expectTer(submit(env, loan::manage(w.owner, w.loanKeylet.key, tfLoanDefault)), tesSUCCESS);
        if (auto const vault = env.le(w.vaultKeylet); BEAST_EXPECT(vault))
        {
            BEAST_EXPECT(getAssetsTotal(vault) == beast::kZero);
            BEAST_EXPECT(vault->at(sfAssetsTotal) == beast::kZero);
            BEAST_EXPECT(vault->at(sfLossUnrealized) == beast::kZero);
            BEAST_EXPECT(vault->at(sfAssetsAvailable) == beast::kZero);
        }
        expectTer(submit(env, loan::del(w.owner, w.loanKeylet.key)), tesSUCCESS);

        for (auto const& holder : w.holders)
        {
            Number const balance = assetBalance(w, holder, 0);
            expectTer(withdrawAll(w, holder), tesSUCCESS);
            BEAST_EXPECT(w.shares(holder) == beast::kZero);
            BEAST_EXPECT(assetBalance(w, holder, 1) == balance);
        }
        deleteVault(w);
    }

public:
    void
    run() override
    {
        for (auto const version :
             {VaultVersion::FixedPrecision, VaultVersion::CashBasis, VaultVersion::Legacy})
        {
            testTwoDustHoldersExit(integralScenario(version, AssetType::XRP));
            testTwoDustHoldersExit(integralScenario(version, AssetType::MPT));
            testTwoDustHoldersExit(iouScenario(version));
        }
        testThreeWaySplit(AssetType::MPT);
        testThreeWaySplit(AssetType::XRP);
        testNonTransferableShares();
        testGuards();
        testIssuerClawback();
        for (auto const version :
             {VaultVersion::FixedPrecision, VaultVersion::CashBasis, VaultVersion::Legacy})
            testWithdrawalNotDustWhenOnlyTheLossMakesItDust(version);
        testSubUnitShareKeepsGuard();
        testOwnerDustExit();
        testWithoutFix(VaultVersion::FixedPrecision);
        testWithoutFix(VaultVersion::CashBasis);
        testWithoutFix(VaultVersion::Legacy);
        testDustExitExpiredCredential(true);
        testDustExitExpiredCredential(false);
        for (auto const version :
             {VaultVersion::FixedPrecision, VaultVersion::CashBasis, VaultVersion::Legacy})
        {
            for (auto const assetType : {AssetType::XRP, AssetType::MPT, AssetType::IOU})
            {
                for (bool const fix : {true, false})
                {
                    testFullyImpairedRedemption(version, assetType, fix);
                    testFullyImpairedDefault(version, assetType, fix);
                }
            }
        }
    }
};

BEAST_DEFINE_TESTSUITE(VaultDustExit, app, xrpl);

}  // namespace xrpl
