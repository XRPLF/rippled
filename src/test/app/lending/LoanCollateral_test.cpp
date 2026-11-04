#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/Oracle.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STIssue.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

namespace {

// Collateral terms of a LoanBrokerSet; an absent member leaves its field out.
struct CollateralTerms
{
    std::optional<Asset> collateralAsset;
    std::vector<std::pair<AccountID, std::uint32_t>> oracles;
    std::optional<std::uint32_t> priceMaxAge;
    std::optional<std::uint32_t> ltvInitial = 50'000;
    std::optional<std::uint32_t> ltvMaintenance = 70'000;
    std::optional<std::uint32_t> ltvLiquidation = 80'000;
    std::optional<std::uint32_t> marginCallPeriod = 86'400;
    std::optional<std::uint32_t> liquidationBonus = 5'000;
    std::optional<std::uint16_t> managementFeeRate;
};

// Terms of a LoanSet beyond its principal and 600-second interval; an absent member leaves its
// field out.
struct LoanTerms
{
    std::uint32_t paymentTotal = 12;
    std::optional<TenthBips32> interestRate;
    std::optional<TenthBips32> lateInterestRate;
    std::optional<TenthBips32> closeInterestRate;
    std::optional<Number> latePaymentFee;
    std::optional<Number> closePaymentFee;
    std::optional<std::uint32_t> gracePeriod;
};

}  // namespace

class LoanCollateral_test : public LoanTestBase
{
private:
    // A broker on an XRP vault with one unsecured loan to the borrower.
    struct LoanFixture
    {
        jtx::Account issuer{"issuer"};
        jtx::Account lender{"lender"};
        jtx::Account borrower{"borrower"};
        jtx::PrettyAsset asset{xrpIssue(), 1'000'000};
    };

    // The broker created for a LoanFixture and the keylet of its loan.
    struct LoanSetup
    {
        BrokerInfo broker;
        Keylet loanKeylet;
    };

    // Creates the vault, the broker and a 1,000 XRP loan of LoanFixture in env.
    LoanSetup
    createFixture(jtx::Env& env, LoanFixture const& fx)
    {
        using namespace jtx;

        env.fund(XRP(10'000'000), fx.issuer, fx.lender, fx.borrower);
        env.close();

        auto broker = createVaultAndBroker(env, fx.asset, fx.lender);
        auto const loanKeylet = nextLoanKeylet(env, broker);

        env(loan::set(fx.borrower, broker.brokerID, fx.asset(1'000).value()),
            Sig(sfCounterpartySignature, fx.lender),
            loan::kPaymentTotal(12),
            loan::kPaymentInterval(600),
            Fee(env.current()->fees().base * 2));
        env.close();
        BEAST_EXPECT(env.le(loanKeylet));
        return {.broker = std::move(broker), .loanKeylet = loanKeylet};
    }

    // Returns the ledger_entry RPC result for key in the open ledger.
    static json::Value
    ledgerEntry(jtx::Env& env, uint256 const& key, bool binary)
    {
        json::Value params;
        params[jss::index] = to_string(key);
        params[jss::ledger_index] = jss::current;
        params[jss::binary] = binary;
        return env.rpc("json", "ledger_entry", to_string(params))[jss::result];
    }

    // Deserializes the binary ledger_entry result for key.
    std::shared_ptr<SLE const>
    ledgerEntryBinary(jtx::Env& env, uint256 const& key)
    {
        auto const result = ledgerEntry(env, key, true);
        if (!BEAST_EXPECT(result.isMember(jss::node_binary)))
            return nullptr;
        auto const blob = strUnHex(result[jss::node_binary].asString());
        if (!blob)
        {
            fail("ledger_entry node_binary is not hex");
            return nullptr;
        }
        SerialIter sit{makeSlice(*blob)};
        return std::make_shared<SLE const>(sit, key);
    }

    // Accounts of the collateral scenarios and the vault with its unsecured broker.
    struct CollateralFixture
    {
        jtx::Account gw{"gateway"};
        jtx::Account lender{"lender"};
        jtx::Account borrower{"borrower"};
        jtx::Account oracleOwner{"oracleOwner"};
        jtx::Account liquidator{"liquidator"};

        [[nodiscard]] jtx::PrettyAsset
        usd() const
        {
            return jtx::PrettyAsset{gw["USD"]};
        }

        [[nodiscard]] jtx::PrettyAsset
        eur() const
        {
            return jtx::PrettyAsset{gw["EUR"]};
        }

        static jtx::PrettyAsset
        xrp()
        {
            return jtx::PrettyAsset{xrpIssue(), 1'000'000};
        }
    };

    // Funds the accounts and gives the lender, the borrower and the liquidator funded USD and EUR
    // lines; the liquidator's 1,000 keeps its balance exact at the loan scale.
    static void
    fundAccounts(jtx::Env& env, CollateralFixture const& fx)
    {
        using namespace jtx;

        // OracleSet needs a close time past its 300-second update window.
        env.close(std::chrono::seconds{10'000});
        env.fund(XRP(10'000'000), fx.gw, fx.lender, fx.borrower, fx.oracleOwner, fx.liquidator);
        env.close();
        for (auto const& asset : {fx.usd(), fx.eur()})
        {
            env(trust(fx.lender, asset(1'000'000'000)));
            env(trust(fx.borrower, asset(1'000'000'000)));
            env(trust(fx.liquidator, asset(1'000'000'000)));
            env(pay(fx.gw, fx.lender, asset(2'000'000)));
            env(pay(fx.gw, fx.borrower, asset(100'000)));
            env(pay(fx.gw, fx.liquidator, asset(1'000)));
        }
        env.close();
    }

    // Funds the accounts of fx and returns its new vault in asset with an unsecured broker.
    BrokerInfo
    createCollateralVault(jtx::Env& env, CollateralFixture const& fx, jtx::PrettyAsset const& asset)
    {
        fundAccounts(env, fx);
        return createVaultAndBroker(env, asset, fx.lender);
    }

    // Creates one Oracle of owner per price, documents firstDocumentID onwards, each quoting
    // base/quote at price × 10^-1, and returns their (Owner, OracleDocumentID) list.
    static std::vector<std::pair<AccountID, std::uint32_t>>
    createOracles(
        jtx::Env& env,
        jtx::Account const& owner,
        std::string const& base,
        std::string const& quote,
        std::vector<std::uint32_t> const& prices,
        std::uint32_t firstDocumentID = 1)
    {
        using namespace jtx::oracle;

        auto const baseFee = static_cast<int>(env.current()->fees().base.drops());
        std::vector<std::pair<AccountID, std::uint32_t>> listed;
        std::uint32_t documentID = firstDocumentID;
        for (auto const price : prices)
        {
            Oracle const oracle(
                env,
                {.owner = owner.id(),
                 .documentID = documentID,
                 .series = {{base, quote, price, 1}},
                 .fee = baseFee});
            listed.emplace_back(owner.id(), documentID);
            ++documentID;
        }
        env.close();
        return listed;
    }

    // Builds a LoanBrokerSet creating a broker on vaultID with terms.
    static json::Value
    collateralBrokerSet(
        jtx::Account const& lender,
        uint256 const& vaultID,
        CollateralTerms const& terms)
    {
        using namespace jtx;

        auto jv = loan_broker::set(lender, vaultID);
        if (terms.collateralAsset)
            jv[sfCollateralAsset.jsonName] = toJson(*terms.collateralAsset);
        if (!terms.oracles.empty())
            jv[sfPriceOracles.jsonName] = PriceOraclesField(sfPriceOracles, terms.oracles).value();
        auto const setUInt = [&jv](SField const& field, std::optional<std::uint32_t> value) {
            if (value)
                jv[field.jsonName] = *value;
        };
        setUInt(sfPriceMaxAge, terms.priceMaxAge);
        setUInt(sfLTVInitial, terms.ltvInitial);
        setUInt(sfLTVMaintenance, terms.ltvMaintenance);
        setUInt(sfLTVLiquidation, terms.ltvLiquidation);
        setUInt(sfMarginCallPeriod, terms.marginCallPeriod);
        setUInt(sfLiquidationBonus, terms.liquidationBonus);
        if (terms.managementFeeRate)
            jv[sfManagementFeeRate.jsonName] = *terms.managementFeeRate;
        return jv;
    }

    // Submits collateralBrokerSet and returns the keylet of the broker it creates.
    static Keylet
    submitCollateralBroker(
        jtx::Env& env,
        jtx::Account const& lender,
        uint256 const& vaultID,
        CollateralTerms const& terms,
        TER expected = tesSUCCESS)
    {
        auto const keylet = keylet::loanBroker(lender.id(), SeqProxy::rawSequence(env.seq(lender)));
        env(collateralBrokerSet(lender, vaultID, terms), jtx::Ter(expected));
        env.close();
        return keylet;
    }

    // Submits a LoanSet of principal from the borrower on the broker at brokerKeylet with
    // loanTerms, posting collateral when given, and returns the keylet of the Loan it creates.
    Keylet
    submitCollateralLoan(
        jtx::Env& env,
        CollateralFixture const& fx,
        Keylet const& brokerKeylet,
        Number const& principal,
        std::optional<STAmount> const& collateral,
        TER expected = tesSUCCESS,
        LoanTerms const& loanTerms = {})
    {
        using namespace jtx;

        auto const brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(0));
        auto const loanKeylet =
            keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        auto jv = loan::set(fx.borrower, brokerKeylet.key, principal);
        if (collateral)
            jv[sfCollateralAmount.jsonName] = collateral->getJson(JsonOptions::Values::None);
        JTx jt{jv};
        if (loanTerms.interestRate)
            loan::kInterestRate (*loanTerms.interestRate)(env, jt);
        if (loanTerms.lateInterestRate)
            loan::kLateInterestRate (*loanTerms.lateInterestRate)(env, jt);
        if (loanTerms.closeInterestRate)
            loan::kCloseInterestRate (*loanTerms.closeInterestRate)(env, jt);
        if (loanTerms.latePaymentFee)
            loan::kLatePaymentFee (*loanTerms.latePaymentFee)(env, jt);
        if (loanTerms.closePaymentFee)
            loan::kClosePaymentFee (*loanTerms.closePaymentFee)(env, jt);
        if (loanTerms.gracePeriod)
            loan::kGracePeriod (*loanTerms.gracePeriod)(env, jt);
        env(jt,
            Sig(sfCounterpartySignature, fx.lender),
            loan::kPaymentTotal(loanTerms.paymentTotal),
            loan::kPaymentInterval(600),
            Fee(env.current()->fees().base * 2),
            Ter(expected));
        env.close();
        return loanKeylet;
    }

    // Returns the pseudo-account of the broker at brokerKeylet.
    jtx::Account
    brokerPseudo(jtx::Env& env, Keylet const& brokerKeylet)
    {
        auto const brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return jtx::Account{"missing broker"};
        jtx::Account const pseudo{"broker pseudo-account", brokerSle->at(sfAccount)};
        env.memoize(pseudo);
        return pseudo;
    }

    // A secured loan of createSecuredLoan: its broker, its Loan and the broker pseudo-account.
    struct SecuredLoan
    {
        Keylet broker;
        Keylet loan;
        jtx::Account pseudo;
    };

    // Returns the Oracle currency code of an XRP or IOU amount.
    static std::string
    currencyCode(STAmount const& amount)
    {
        return to_string(amount.asset().get<Issue>().currency);
    }

    // Creates a USD vault, a broker with terms taking the asset of collateral priced at
    // price × 10^-1 USD by Oracles 1 to 3 of the oracle owner (no Oracle for USD collateral), and
    // a 500 USD loan of loanTerms to the borrower posting collateral.
    SecuredLoan
    createSecuredLoan(
        jtx::Env& env,
        CollateralFixture const& fx,
        STAmount const& collateral = jtx::XRP(1'000).value(),
        std::uint32_t price = 20,
        CollateralTerms terms = {},
        LoanTerms const& loanTerms = {})
    {
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        terms.collateralAsset = collateral.asset();
        if (collateral.asset() == fx.usd().raw())
        {
            terms.liquidationBonus = 0;
        }
        else
        {
            terms.oracles = createOracles(
                env, fx.oracleOwner, currencyCode(collateral), "USD", {price, price, price});
            terms.priceMaxAge = 300;
        }
        auto const broker = submitCollateralBroker(env, fx.lender, vaultID, terms);
        auto const loan = submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), collateral, tesSUCCESS, loanTerms);
        return {.broker = broker, .loan = loan, .pseudo = brokerPseudo(env, broker)};
    }

    // Returns the serialized ledger entry at keylet, empty when it does not exist.
    static Blob
    serializedEntry(jtx::Env& env, Keylet const& keylet)
    {
        auto const sle = env.le(keylet);
        if (!sle)
            return {};
        return sle->getSerializer().peekData();
    }

    // Returns the keylet of the Vault of the broker at brokerKeylet.
    Keylet
    vaultOf(jtx::Env& env, Keylet const& brokerKeylet)
    {
        auto const brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return keylet::vault(uint256{});
        return keylet::vault(brokerSle->at(sfVaultID));
    }

    // Returns the sfCollateralAmount of the Loan at loanKeylet, absent when it has none.
    static std::optional<STAmount>
    collateralOf(jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        if (!loan)
            return std::nullopt;
        return loan->at(~sfCollateralAmount);
    }

    // Defaults the Loan at loanKeylet after its first payment and grace period have passed.
    void
    defaultSecuredLoan(jtx::Env& env, CollateralFixture const& fx, Keylet const& loanKeylet)
    {
        env.close(std::chrono::seconds{2'000});
        env(jtx::loan::manage(fx.lender, loanKeylet.key, tfLoanDefault));
        env.close();
        auto const loan = env.le(loanKeylet);
        BEAST_EXPECT(loan && loan->isFlag(lsfLoanDefault));
    }

    // Moves Oracles 1 to 3 of the oracle owner to quote base/USD at price × 10^-1.
    static void
    setOraclePrice(
        jtx::Env& env,
        CollateralFixture const& fx,
        std::string const& base,
        std::uint32_t price)
    {
        using namespace jtx::oracle;

        // OracleSet needs a LastUpdateTime later than the Oracle's current one.
        env.close(std::chrono::seconds{20});
        auto const baseFee = static_cast<int>(env.current()->fees().base.drops());
        for (std::uint32_t documentID = 1; documentID <= 3; ++documentID)
        {
            Oracle oracle(env, {.owner = fx.oracleOwner.id(), .documentID = documentID}, false);
            oracle.set(UpdateArg{.series = {{base, "USD", price, 1}}, .fee = baseFee});
        }
        env.close();
    }

    // Submits a margin call by the broker owner on the Loan at loanKeylet and returns the parent
    // close time it applies at.
    static std::uint32_t
    openMarginCall(
        jtx::Env& env,
        CollateralFixture const& fx,
        Keylet const& loanKeylet,
        TER expected = tesSUCCESS)
    {
        auto const parentCloseTime = env.current()->parentCloseTime().time_since_epoch().count();
        env(jtx::loan::manage(fx.lender, loanKeylet.key, tfLoanMarginCall), jtx::Ter(expected));
        env.close();
        return parentCloseTime;
    }

    // Returns the sfMarginCallTime of the Loan at loanKeylet, absent when no call is open.
    static std::optional<std::uint32_t>
    marginCallOf(jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        if (!loan)
            return std::nullopt;
        return loan->at(~sfMarginCallTime);
    }

    // Repays the Loan at loanKeylet with one tfLoanFullPayment.
    void
    repaySecuredLoan(jtx::Env& env, CollateralFixture const& fx, Keylet const& loanKeylet)
    {
        env(jtx::loan::pay(
            fx.borrower, loanKeylet.key, fx.usd()(1'000).value(), tfLoanFullPayment));
        env.close();
        auto const loan = env.le(loanKeylet);
        BEAST_EXPECT(loan && loan->at(sfPaymentRemaining) == 0);
    }

    // Closes the ledger at closeTime seconds of the network clock.
    static void
    closeAt(jtx::Env& env, std::uint32_t closeTime)
    {
        env.close(NetClock::time_point{NetClock::duration{closeTime}});
    }

    // Returns the parent close time of the open ledger.
    static std::uint32_t
    parentCloseTime(jtx::Env& env)
    {
        return env.current()->parentCloseTime().time_since_epoch().count();
    }

    // Submits a tfLoanLiquidate LoanPay of amount by account on the Loan at loanKeylet, with
    // sfDeliverMin when given, at 20 base fees, the most a LoanPay is charged; returns that fee.
    static STAmount
    liquidate(
        jtx::Env& env,
        jtx::Account const& account,
        Keylet const& loanKeylet,
        STAmount const& amount,
        TER expected = tesSUCCESS,
        std::optional<STAmount> const& deliverMin = std::nullopt)
    {
        auto jv = jtx::loan::pay(account, loanKeylet.key, amount, tfLoanLiquidate);
        if (deliverMin)
            jv[sfDeliverMin.jsonName] = deliverMin->getJson(JsonOptions::Values::None);
        STAmount const fee{env.current()->fees().base * 20};
        env(jv, jtx::Fee(fee), jtx::Ter(expected));
        env.close();
        return fee;
    }

    // Returns the XRP a repayment of repay USD seizes at usdPerXrp with a liquidation bonus in
    // 1/10 bps: repay × (1 + bonus) / price, rounded down to the drop.
    static STAmount
    seizedXrp(Number const& repay, Number const& usdPerXrp, std::uint32_t bonus)
    {
        Number const perDrop = usdPerXrp / Number{1'000'000};
        Number const drops = repay * Number{100'000 + bonus} / Number{100'000} / perDrop;
        NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
        return STAmount{xrpIssue(), drops};
    }

    // Returns the repayment that brings a 500 USD Loan on 1,000 XRP at usdPerXrp to the 50 %
    // LTVInitial with the 5 % bonus, (500 − 50 % × C) / (1 − 50 % × 105 %), rounded up to scale.
    static Number
    repayToInitial(Asset const& usd, Number const& usdPerXrp, std::int32_t scale)
    {
        Number const collateralValue = Number{1'000} * usdPerXrp;
        return roundToAsset(
            usd,
            (Number{500} - (collateralValue / 2)) / Number{475, -3},
            scale,
            Number::RoundingMode::Upward);
    }

    // Returns the sfLoanScale of the Loan at loanKeylet.
    std::int32_t
    loanScaleOf(jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return 0;
        return loan->at(sfLoanScale);
    }

    // Returns the Vault, LoanBroker and Loan fields a LoanPay moves and the broker owner's USD.
    std::vector<Number>
    paymentState(jtx::Env& env, CollateralFixture const& fx, SecuredLoan const& sl)
    {
        std::vector<Number> state;
        auto const vault = env.le(vaultOf(env, sl.broker));
        auto const broker = env.le(sl.broker);
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(vault && broker && loan))
            return state;
        for (auto const* field :
             {&sfAssetsTotal,
              &sfAssetsAvailable,
              &sfLossUnrealized,
              &sfYieldUnrealized,
              &sfAssetsDeployed})
        {
            Number const value = vault->at(*field);
            state.push_back(value);
        }
        for (auto const* field : {&sfDebtTotal, &sfCoverAvailable})
        {
            Number const value = broker->at(*field);
            state.push_back(value);
        }
        for (auto const* field :
             {&sfPrincipalOutstanding, &sfTotalValueOutstanding, &sfManagementFeeOutstanding})
        {
            Number const value = loan->at(*field);
            state.push_back(value);
        }
        std::uint32_t const paymentRemaining = loan->at(sfPaymentRemaining);
        std::uint32_t const nextPaymentDueDate = loan->at(sfNextPaymentDueDate);
        state.emplace_back(paymentRemaining);
        state.emplace_back(nextPaymentDueDate);
        state.push_back(Number{env.balance(fx.lender, fx.usd()).value()});
        return state;
    }

    // Makes the missed payment of a 10 %-interest Loan on a 1 % management fee broker in a vault
    // of features, by the borrower when liquidation is absent and otherwise as a liquidation of
    // that amount, each payer holding exactly 100 USD; returns the amount paid and paymentState.
    std::pair<Number, std::vector<Number>>
    missedPaymentState(
        FeatureBitset features,
        VaultVersion version,
        std::optional<Number> const& liquidation)
    {
        using namespace jtx;

        Env env(*this, features);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        LoanTerms const loanTerms{
            .interestRate = TenthBips32{10'000},
            .lateInterestRate = TenthBips32{10'000},
            .latePaymentFee = Number{1}};
        auto const sl = createSecuredLoan(
            env, fx, XRP(1'000).value(), 20, {.managementFeeRate = 1'000}, loanTerms);
        if (auto const vault = env.le(vaultOf(env, sl.broker)); BEAST_EXPECT(vault))
            BEAST_EXPECT(getVaultVersion(vault) == version);

        auto const& payer = liquidation ? fx.liquidator : fx.borrower;
        env(pay(payer, fx.gw, env.balance(payer, usd).value() - usd(100).value()));
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return {Number{}, std::vector<Number>{}};
        closeAt(env, loan->at(sfNextPaymentDueDate) + 100);
        setOraclePrice(env, fx, "XRP", 20);

        if (liquidation)
        {
            liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), *liquidation});
            BEAST_EXPECT(collateralOf(env, sl.loan) < XRP(1'000).value());
        }
        else
        {
            env(loan::pay(fx.borrower, sl.loan.key, usd(100).value(), tfLoanLatePayment));
            env.close();
        }
        Number const paid = Number{100} - Number{env.balance(payer, usd).value()};
        return {paid, paymentState(env, fx, sl)};
    }

    void
    testAmendmentGate()
    {
        testcase("amendment gate");

        using namespace jtx;

        Env env(*this, all_ - featureLoanCollateral);
        BEAST_EXPECT(!env.enabled(featureLoanCollateral));

        LoanFixture const fx;
        auto const [broker, loanKeylet] = createFixture(env, fx);
        auto const loanID = loanKeylet.key;
        auto const eur = fx.issuer["EUR"];

        auto const brokerSetDisabled = [&](std::string const& name, auto const& field) {
            testcase("amendment gate: LoanBrokerSet " + name);
            env(loan_broker::set(fx.lender, broker.vaultID), field, Ter(temDISABLED));
        };
        brokerSetDisabled("CollateralAsset", loan_broker::kCollateralAsset(Asset{eur.issue()}));
        brokerSetDisabled("PriceOracles", loan_broker::kPriceOracles({{fx.issuer.id(), 1}}));
        brokerSetDisabled("PriceMaxAge", loan_broker::kPriceMaxAge(300));
        brokerSetDisabled("LTVInitial", loan_broker::kLtvInitial(TenthBips32{60'000}));
        brokerSetDisabled("LTVMaintenance", loan_broker::kLtvMaintenance(TenthBips32{75'000}));
        brokerSetDisabled("LTVLiquidation", loan_broker::kLtvLiquidation(TenthBips32{85'000}));
        brokerSetDisabled("MarginCallPeriod", loan_broker::kMarginCallPeriod(86'400));
        brokerSetDisabled("LiquidationBonus", loan_broker::kLiquidationBonus(TenthBips32{5'000}));

        testcase("amendment gate: LoanSet CollateralAmount");
        env(loan::set(fx.borrower, broker.brokerID, fx.asset(100).value()),
            Sig(sfCounterpartySignature, fx.lender),
            loan::kCollateralAmount(eur(1'500).value()),
            Fee(env.current()->fees().base * 2),
            Ter(temDISABLED));

        testcase("amendment gate: LoanPay DeliverMin");
        env(loan::pay(fx.borrower, loanID, fx.asset(10).value()),
            loan::kDeliverMin(fx.asset(10).value()),
            Ter(temDISABLED));

        for (auto const flag : {tfLoanCollateralDeposit, tfLoanCollateralWithdraw, tfLoanLiquidate})
        {
            testcase("amendment gate: LoanPay flag " + std::to_string(flag));
            env(loan::pay(fx.borrower, loanID, fx.asset(10).value(), flag), Ter(temINVALID_FLAG));
        }

        testcase("amendment gate: LoanManage tfLoanMarginCall");
        env(loan::manage(fx.lender, loanID, tfLoanMarginCall), Ter(temINVALID_FLAG));

        env.close();
        auto const loanSle = env.le(loanKeylet);
        if (BEAST_EXPECT(loanSle))
        {
            BEAST_EXPECT(!loanSle->isFieldPresent(sfCollateralAmount));
            BEAST_EXPECT(!loanSle->isFieldPresent(sfMarginCallTime));
        }
    }

    void
    testFieldsRoundTrip()
    {
        testcase("fields round trip");

        using namespace jtx;

        Env env(*this, all_);
        BEAST_EXPECT(env.enabled(featureLoanCollateral));

        LoanFixture const fx;
        auto const [broker, loanKeylet] = createFixture(env, fx);
        auto const brokerKeylet = broker.brokerKeylet();
        auto const eur = fx.issuer["EUR"];
        Asset const collateralAsset{eur.issue()};
        STAmount const collateralAmount = eur(1'500).value();
        std::uint32_t const marginCallTime =
            env.current()->parentCloseTime().time_since_epoch().count();

        // Writes every new field onto the broker and the loan in the open ledger.
        bool const ok = env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal) {
            auto const brokerSle = view.read(brokerKeylet);
            auto const loanSle = view.read(loanKeylet);
            if (!brokerSle || !loanSle)
                return false;

            auto const broker = std::make_shared<SLE>(*brokerSle);
            broker->setFieldIssue(sfCollateralAsset, STIssue{sfCollateralAsset, collateralAsset});
            STArray oracles{sfPriceOracles};
            for (std::uint32_t const documentID : {1u, 2u})
            {
                auto oracle = STObject::makeInnerObject(sfPriceOracle);
                oracle[sfOwner] = fx.issuer.id();
                oracle[sfOracleDocumentID] = documentID;
                oracles.push_back(std::move(oracle));
            }
            broker->setFieldArray(sfPriceOracles, oracles);
            (*broker)[sfPriceMaxAge] = 300;
            (*broker)[sfLTVInitial] = 60'000;
            (*broker)[sfLTVMaintenance] = 75'000;
            (*broker)[sfLTVLiquidation] = 85'000;
            (*broker)[sfMarginCallPeriod] = 86'400;
            (*broker)[sfLiquidationBonus] = 5'000;
            view.rawReplace(broker);

            auto const loan = std::make_shared<SLE>(*loanSle);
            (*loan)[sfCollateralAmount] = collateralAmount;
            (*loan)[sfMarginCallTime] = marginCallTime;
            (*loan)[sfRecoveryVault] = Number(400);
            (*loan)[sfRecoveryCover] = Number(100);
            associateAsset(*loan, fx.asset.raw());
            view.rawReplace(loan);
            return true;
        });
        if (!BEAST_EXPECT(ok))
            return;

        // JSON rendering of the broker.
        auto const brokerJson = ledgerEntry(env, brokerKeylet.key, false)[jss::node];
        BEAST_EXPECT(brokerJson[sfCollateralAsset.jsonName] == toJson(collateralAsset));
        auto const& oraclesJson = brokerJson[sfPriceOracles.jsonName];
        if (BEAST_EXPECT(oraclesJson.isArray() && oraclesJson.size() == 2))
        {
            for (std::uint32_t i = 0; i < 2; ++i)
            {
                auto const& oracle = oraclesJson[i][sfPriceOracle.jsonName];
                BEAST_EXPECT(oracle[sfOwner.jsonName] == toBase58(fx.issuer.id()));
                BEAST_EXPECT(oracle[sfOracleDocumentID.jsonName].asUInt() == i + 1);
            }
        }
        BEAST_EXPECT(brokerJson[sfPriceMaxAge.jsonName].asUInt() == 300);
        BEAST_EXPECT(brokerJson[sfLTVInitial.jsonName].asUInt() == 60'000);
        BEAST_EXPECT(brokerJson[sfLTVMaintenance.jsonName].asUInt() == 75'000);
        BEAST_EXPECT(brokerJson[sfLTVLiquidation.jsonName].asUInt() == 85'000);
        BEAST_EXPECT(brokerJson[sfMarginCallPeriod.jsonName].asUInt() == 86'400);
        BEAST_EXPECT(brokerJson[sfLiquidationBonus.jsonName].asUInt() == 5'000);

        // JSON rendering of the loan: CollateralAmount in the collateral asset.
        auto const loanJson = ledgerEntry(env, loanKeylet.key, false)[jss::node];
        BEAST_EXPECT(
            loanJson[sfCollateralAmount.jsonName] ==
            collateralAmount.getJson(JsonOptions::Values::None));
        BEAST_EXPECT(loanJson[sfCollateralAmount.jsonName][jss::currency] == "EUR");
        BEAST_EXPECT(
            loanJson[sfCollateralAmount.jsonName][jss::issuer] == toBase58(fx.issuer.id()));
        BEAST_EXPECT(loanJson[sfMarginCallTime.jsonName].asUInt() == marginCallTime);
        BEAST_EXPECT(loanJson[sfRecoveryVault.jsonName] == "400");
        BEAST_EXPECT(loanJson[sfRecoveryCover.jsonName] == "100");

        // Binary round trip through the ledger entry templates.
        if (auto const broker = ledgerEntryBinary(env, brokerKeylet.key); BEAST_EXPECT(broker))
        {
            BEAST_EXPECT(broker->getType() == ltLOAN_BROKER);
            BEAST_EXPECT(broker->at(sfCollateralAsset) == collateralAsset);
            auto const& oracles = broker->getFieldArray(sfPriceOracles);
            if (BEAST_EXPECT(oracles.size() == 2))
            {
                BEAST_EXPECT(oracles[0].getFName() == sfPriceOracle);
                BEAST_EXPECT(oracles[1][sfOwner] == fx.issuer.id());
                BEAST_EXPECT(oracles[1][sfOracleDocumentID] == 2);
            }
            BEAST_EXPECT(broker->at(sfPriceMaxAge) == 300);
            BEAST_EXPECT(broker->at(sfLTVInitial) == 60'000);
            BEAST_EXPECT(broker->at(sfLTVMaintenance) == 75'000);
            BEAST_EXPECT(broker->at(sfLTVLiquidation) == 85'000);
            BEAST_EXPECT(broker->at(sfMarginCallPeriod) == 86'400);
            BEAST_EXPECT(broker->at(sfLiquidationBonus) == 5'000);
        }
        if (auto const loan = ledgerEntryBinary(env, loanKeylet.key); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(loan->getType() == ltLOAN);
            BEAST_EXPECT(loan->at(sfCollateralAmount) == collateralAmount);
            BEAST_EXPECT(loan->at(sfMarginCallTime) == marginCallTime);
            BEAST_EXPECT(loan->at(sfRecoveryVault) == Number(400));
            BEAST_EXPECT(loan->at(sfRecoveryCover) == Number(100));
        }
    }

    void
    testBrokerOrdering()
    {
        testcase("LoanBrokerSet: loan-to-value ordering");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 22, 25});

        auto const terms = [&](std::uint32_t initial,
                               std::uint32_t maintenance,
                               std::uint32_t liquidation,
                               std::uint32_t bonus) {
            return CollateralTerms{
                .collateralAsset = Asset{xrpIssue()},
                .oracles = oracles,
                .priceMaxAge = 300,
                .ltvInitial = initial,
                .ltvMaintenance = maintenance,
                .ltvLiquidation = liquidation,
                .liquidationBonus = bonus};
        };
        auto const expect = [&](std::string const& name, CollateralTerms const& t, TER expected) {
            testcase("LoanBrokerSet ordering: " + name);
            submitCollateralBroker(env, fx.lender, vaultID, t, expected);
        };

        CollateralTerms withoutAsset = terms(50'000, 70'000, 80'000, 5'000);
        withoutAsset.collateralAsset.reset();
        withoutAsset.oracles.clear();
        withoutAsset.priceMaxAge.reset();
        expect("terms without CollateralAsset", withoutAsset, temMALFORMED);

        CollateralTerms withoutInitial = terms(50'000, 70'000, 80'000, 5'000);
        withoutInitial.ltvInitial.reset();
        expect("LTVInitial absent", withoutInitial, temMALFORMED);
        expect("LTVInitial 0", terms(0, 70'000, 80'000, 5'000), temMALFORMED);
        expect("LTVInitial 1", terms(1, 70'000, 80'000, 5'000), tesSUCCESS);

        expect("LTVInitial = LTVMaintenance", terms(70'000, 70'000, 80'000, 5'000), temMALFORMED);
        expect("LTVInitial = LTVMaintenance - 1", terms(69'999, 70'000, 80'000, 5'000), tesSUCCESS);

        expect(
            "LTVMaintenance = LTVLiquidation", terms(50'000, 80'000, 80'000, 5'000), temMALFORMED);
        expect(
            "LTVMaintenance = LTVLiquidation - 1",
            terms(50'000, 79'999, 80'000, 5'000),
            tesSUCCESS);

        // 100,000 × 100,000 / 105,000 = 95,238.09...
        expect(
            "LTVLiquidation 95,239, bonus 5,000",
            terms(50'000, 70'000, 95'239, 5'000),
            temMALFORMED);
        expect(
            "LTVLiquidation 95,238, bonus 5,000", terms(50'000, 70'000, 95'238, 5'000), tesSUCCESS);

        expect("LTVLiquidation 100,000, bonus 0", terms(50'000, 70'000, 100'000, 0), temMALFORMED);
        expect("LTVLiquidation 99,999, bonus 0", terms(50'000, 70'000, 99'999, 0), tesSUCCESS);

        // 100,000 × 100,000 / 115,000 = 86,956.52...
        expect(
            "LTVLiquidation 86,957, bonus 15,000",
            terms(50'000, 70'000, 86'957, 15'000),
            temMALFORMED);
        expect(
            "LTVLiquidation 86,956, bonus 15,000",
            terms(50'000, 70'000, 86'956, 15'000),
            tesSUCCESS);
        expect("LiquidationBonus 15,001", terms(50'000, 70'000, 80'000, 15'001), temMALFORMED);
    }

    void
    testBrokerOracleChecks()
    {
        testcase("LoanBrokerSet: oracle checks");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 22, 25});
        auto const eurOracle = createOracles(env, fx.oracleOwner, "XRP", "EUR", {30}, 4);

        CollateralTerms const valid{
            .collateralAsset = Asset{xrpIssue()}, .oracles = oracles, .priceMaxAge = 300};
        auto const expect = [&](std::string const& name, CollateralTerms const& t, TER expected) {
            testcase("LoanBrokerSet oracles: " + name);
            submitCollateralBroker(env, fx.lender, vaultID, t, expected);
        };

        CollateralTerms missing = valid;
        missing.oracles.emplace_back(fx.oracleOwner.id(), 9);
        expect("Oracle does not exist", missing, tecNO_ENTRY);

        CollateralTerms withoutPair = valid;
        withoutPair.oracles.push_back(eurOracle.front());
        expect("Oracle without the pair", withoutPair, tecNO_ENTRY);

        CollateralTerms sameAsset = valid;
        sameAsset.collateralAsset = Asset{fx.usd().raw()};
        sameAsset.liquidationBonus = 0;
        expect("same-asset collateral with oracles", sameAsset, temMALFORMED);

        CollateralTerms noOracles = valid;
        noOracles.oracles.clear();
        noOracles.priceMaxAge.reset();
        expect("different asset without oracles", noOracles, temMALFORMED);

        CollateralTerms six = valid;
        for (std::uint32_t documentID = 10; documentID < 13; ++documentID)
            six.oracles.emplace_back(fx.oracleOwner.id(), documentID);
        expect("six oracles", six, temMALFORMED);

        CollateralTerms duplicate = valid;
        duplicate.oracles.push_back(oracles.front());
        expect("Oracle listed twice", duplicate, temMALFORMED);

        CollateralTerms noMaxAge = valid;
        noMaxAge.priceMaxAge.reset();
        expect("PriceOracles without PriceMaxAge", noMaxAge, temMALFORMED);

        CollateralTerms maxAgeOnly = noOracles;
        maxAgeOnly.collateralAsset = Asset{fx.usd().raw()};
        maxAgeOnly.liquidationBonus = 0;
        maxAgeOnly.priceMaxAge = 300;
        expect("PriceMaxAge without PriceOracles", maxAgeOnly, temMALFORMED);

        {
            testcase("LoanBrokerSet oracles: empty PriceOracles");
            auto jv = collateralBrokerSet(fx.lender, vaultID, valid);
            jv[sfPriceOracles.jsonName] = json::Value{json::ValueType::Array};
            env(jv, Ter(temMALFORMED));
        }

        {
            testcase("LoanBrokerSet oracles: inner object other than PriceOracle");
            auto jv = collateralBrokerSet(fx.lender, vaultID, valid);
            json::Value entry;
            entry[sfSignerEntry.jsonName][sfAccount.jsonName] = toBase58(fx.oracleOwner.id());
            entry[sfSignerEntry.jsonName][sfSignerWeight.jsonName] = 1;
            jv[sfPriceOracles.jsonName].append(entry);
            env(jv, Ter(temMALFORMED));
        }

        expect("valid", valid, tesSUCCESS);
    }

    void
    testBrokerAssetRestrictions()
    {
        testcase("LoanBrokerSet: collateral asset restrictions");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 22, 25});
        auto const expect = [&](std::string const& name,
                                uint256 const& vaultID,
                                CollateralTerms const& t,
                                TER expected) {
            testcase("LoanBrokerSet asset: " + name);
            submitCollateralBroker(env, fx.lender, vaultID, t, expected);
        };

        MPTTester clawbackMpt{env, fx.gw, kMptInitNoFund};
        clawbackMpt.create({.flags = tfMPTCanTransfer | tfMPTCanClawback});
        clawbackMpt.authorize({.account = fx.lender});
        clawbackMpt.pay(fx.gw, fx.lender, 10'000'000);
        MPTTester plainMpt{env, fx.gw, kMptInitNoFund};
        plainMpt.create({.flags = tfMPTCanTransfer});
        plainMpt.authorize({.account = fx.lender});
        plainMpt.pay(fx.gw, fx.lender, 10'000'000);
        env.close();
        auto const clawbackVault =
            createVaultAndBroker(env, PrettyAsset{clawbackMpt.issuanceID()}, fx.lender);
        auto const plainVault =
            createVaultAndBroker(env, PrettyAsset{plainMpt.issuanceID()}, fx.lender);

        expect(
            "MPT collateral with oracles",
            vaultID,
            {.collateralAsset = Asset{plainMpt.issuanceID()},
             .oracles = oracles,
             .priceMaxAge = 300},
            temMALFORMED);

        expect(
            "oracle-priced collateral on an MPT vault",
            plainVault.vaultID,
            {.collateralAsset = Asset{xrpIssue()}, .oracles = oracles, .priceMaxAge = 300},
            temMALFORMED);

        expect(
            "same-asset MPT with lsfMPTCanClawback",
            clawbackVault.vaultID,
            {.collateralAsset = Asset{clawbackMpt.issuanceID()}, .liquidationBonus = 0},
            tecNO_PERMISSION);

        expect(
            "same-asset with LiquidationBonus",
            vaultID,
            {.collateralAsset = Asset{fx.usd().raw()}, .liquidationBonus = 1},
            temMALFORMED);

        expect(
            "same-asset MPT",
            plainVault.vaultID,
            {.collateralAsset = Asset{plainMpt.issuanceID()}, .liquidationBonus = 0},
            tesSUCCESS);

        // An issuer that enables clawback before any trust line exists.
        Account const clawbackIssuer{"clawbackIssuer"};
        env.fund(XRP(100'000), clawbackIssuer);
        env.close();
        env(fset(clawbackIssuer, asfAllowTrustLineClawback));
        env.close();
        auto const gbp = createOracles(env, fx.oracleOwner, "GBP", "USD", {15, 16, 17}, 20);
        expect(
            "IOU issuer with lsfAllowTrustLineClawback",
            vaultID,
            {.collateralAsset = Asset{clawbackIssuer["GBP"].issue()},
             .oracles = gbp,
             .priceMaxAge = 300},
            tecNO_PERMISSION);
    }

    void
    testBrokerImmutable()
    {
        testcase("LoanBrokerSet: collateral terms are immutable");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const broker = createCollateralVault(env, fx, fx.usd());
        auto const update = [&](std::string const& name, auto const& field) {
            testcase("LoanBrokerSet immutable: " + name);
            auto jv = loan_broker::set(fx.lender, broker.vaultID);
            jv[sfLoanBrokerID.jsonName] = to_string(broker.brokerID);
            env(jv, field, Ter(temINVALID));
        };
        update("CollateralAsset", loan_broker::kCollateralAsset(Asset{xrpIssue()}));
        update("PriceOracles", loan_broker::kPriceOracles({{fx.oracleOwner.id(), 1}}));
        update("PriceMaxAge", loan_broker::kPriceMaxAge(300));
        update("LTVInitial", loan_broker::kLtvInitial(TenthBips32{50'000}));
        update("LTVMaintenance", loan_broker::kLtvMaintenance(TenthBips32{70'000}));
        update("LTVLiquidation", loan_broker::kLtvLiquidation(TenthBips32{80'000}));
        update("MarginCallPeriod", loan_broker::kMarginCallPeriod(86'400));
        update("LiquidationBonus", loan_broker::kLiquidationBonus(TenthBips32{5'000}));

        auto const brokerSle = env.le(broker.brokerKeylet());
        if (BEAST_EXPECT(brokerSle))
            BEAST_EXPECT(!brokerSle->isFieldPresent(sfCollateralAsset));
    }

    void
    testBrokerCollateralLine()
    {
        testcase("LoanBrokerSet: collateral holding of the pseudo-account");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, CollateralFixture::xrp()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "EUR", "XRP", {20, 22, 25});
        Asset const eur{fx.eur().raw()};

        // Returns the broker's pseudo-account and its owner count.
        auto const pseudoOf =
            [&](Keylet const& brokerKeylet) -> std::pair<AccountID, std::uint32_t> {
            auto const brokerSle = env.le(brokerKeylet);
            if (!BEAST_EXPECT(brokerSle))
                return {};
            auto const pseudo = env.le(keylet::account(brokerSle->at(sfAccount)));
            if (!BEAST_EXPECT(pseudo))
                return {};
            return {brokerSle->at(sfAccount), pseudo->at(sfOwnerCount)};
        };

        testcase("LoanBrokerSet collateral line: IOU collateral on an XRP vault");
        auto const eurBroker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = eur, .oracles = oracles, .priceMaxAge = 300});
        auto const [eurPseudo, eurOwnerCount] = pseudoOf(eurBroker);
        BEAST_EXPECT(env.le(keylet::trustLine(eurPseudo, fx.eur().raw().get<Issue>())));
        BEAST_EXPECT(eurOwnerCount == 1);
        if (auto const brokerSle = env.le(eurBroker); BEAST_EXPECT(brokerSle))
        {
            BEAST_EXPECT(brokerSle->at(~sfCollateralAsset) == eur);
            auto const& listed = brokerSle->getFieldArray(sfPriceOracles);
            if (BEAST_EXPECT(listed.size() == oracles.size()))
            {
                for (std::size_t i = 0; i < oracles.size(); ++i)
                {
                    BEAST_EXPECT(listed[i][sfOwner] == oracles[i].first);
                    BEAST_EXPECT(listed[i][sfOracleDocumentID] == oracles[i].second);
                }
            }
            BEAST_EXPECT(brokerSle->at(sfPriceMaxAge) == 300);
            BEAST_EXPECT(brokerSle->at(sfLTVInitial) == 50'000);
            BEAST_EXPECT(brokerSle->at(sfLTVMaintenance) == 70'000);
            BEAST_EXPECT(brokerSle->at(sfLTVLiquidation) == 80'000);
            BEAST_EXPECT(brokerSle->at(sfMarginCallPeriod) == 86'400);
            BEAST_EXPECT(brokerSle->at(sfLiquidationBonus) == 5'000);
        }

        testcase("LoanBrokerSet collateral line: same-asset collateral adds no holding");
        auto const xrpBroker = submitCollateralBroker(
            env, fx.lender, vaultID, {.collateralAsset = Asset{xrpIssue()}, .liquidationBonus = 0});
        auto const [xrpPseudo, xrpOwnerCount] = pseudoOf(xrpBroker);
        BEAST_EXPECT(xrpOwnerCount == 0);
        BEAST_EXPECT(!env.le(keylet::trustLine(xrpPseudo, fx.eur().raw().get<Issue>())));
        if (auto const brokerSle = env.le(xrpBroker); BEAST_EXPECT(brokerSle))
        {
            BEAST_EXPECT(brokerSle->at(~sfCollateralAsset) == Asset{xrpIssue()});
            BEAST_EXPECT(!brokerSle->isFieldPresent(sfPriceOracles));
            BEAST_EXPECT(!brokerSle->isFieldPresent(sfPriceMaxAge));
            BEAST_EXPECT(!brokerSle->isFieldPresent(sfLiquidationBonus));
        }

        testcase("LoanBrokerSet collateral line: issuer without DefaultRipple");
        Account const noRippleIssuer{"noRippleIssuer"};
        env.fund(XRP(100'000), noripple(noRippleIssuer));
        env.close();
        auto const chf = createOracles(env, fx.oracleOwner, "CHF", "XRP", {20, 22, 25}, 10);
        submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{noRippleIssuer["CHF"].issue()},
             .oracles = chf,
             .priceMaxAge = 300},
            terNO_RIPPLE);
    }

    void
    testLoanSetCollateral()
    {
        testcase("LoanSet: collateral moves to the broker pseudo-account");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const usd = fx.usd();
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20});
        STAmount const fee{env.current()->fees().base * 2};

        testcase("LoanSet collateral: XRP collateral on a USD vault");
        auto const xrpBroker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{xrpIssue()}, .oracles = oracles, .priceMaxAge = 300});
        auto const xrpPseudo = brokerPseudo(env, xrpBroker);
        auto const borrowerXrp = env.balance(fx.borrower).value();
        auto const borrowerUsd = env.balance(fx.borrower, usd).value();
        auto const pseudoXrp = env.balance(xrpPseudo).value();

        // 500 USD against 1,000 XRP at 2.0 USD per XRP is a loan-to-value of 25 %.
        auto const xrpLoan =
            submitCollateralLoan(env, fx, xrpBroker, usd(500).value(), XRP(1'000).value());
        if (auto const loan = env.le(xrpLoan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(~sfCollateralAmount) == XRP(1'000).value());
        BEAST_EXPECT(env.balance(fx.borrower).value() == borrowerXrp - XRP(1'000).value() - fee);
        BEAST_EXPECT(env.balance(fx.borrower, usd).value() == borrowerUsd + usd(500).value());
        BEAST_EXPECT(env.balance(xrpPseudo).value() == pseudoXrp + XRP(1'000).value());

        testcase("LoanSet collateral: more than the borrower holds");
        submitCollateralLoan(
            env, fx, xrpBroker, usd(500).value(), XRP(20'000'000).value(), tecINSUFFICIENT_FUNDS);

        testcase("LoanSet collateral: same-asset collateral");
        auto const sameBroker = submitCollateralBroker(
            env, fx.lender, vaultID, {.collateralAsset = Asset{usd.raw()}, .liquidationBonus = 0});
        auto const samePseudo = brokerPseudo(env, sameBroker);
        auto const usdBefore = env.balance(fx.borrower, usd).value();
        auto const pseudoUsd = env.balance(samePseudo, usd).value();
        auto const sameLoan =
            submitCollateralLoan(env, fx, sameBroker, usd(1'000).value(), usd(3'000).value());
        if (auto const loan = env.le(sameLoan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(~sfCollateralAmount) == usd(3'000).value());
        BEAST_EXPECT(
            env.balance(fx.borrower, usd).value() ==
            usdBefore + usd(1'000).value() - usd(3'000).value());
        BEAST_EXPECT(env.balance(samePseudo, usd).value() == pseudoUsd + usd(3'000).value());

        testcase("LoanSet collateral: frozen collateral line");
        auto const eurOracles = createOracles(env, fx.oracleOwner, "EUR", "USD", {10, 10, 10}, 10);
        auto const eurBroker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{fx.eur().raw()}, .oracles = eurOracles, .priceMaxAge = 300});
        env(trust(fx.gw, fx.eur()(0), fx.borrower, tfSetFreeze));
        env.close();
        submitCollateralLoan(
            env, fx, eurBroker, usd(100).value(), fx.eur()(1'000).value(), tecFROZEN);
    }

    void
    testLoanSetInitialBoundary()
    {
        testcase("LoanSet: loan-to-value at LTVInitial");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, CollateralFixture::xrp()).vaultID;
        // EUR/XRP at 2.0, 2.0, 2.5 and 2.5: priceLow 2.0, priceHigh 2.5.
        auto const oracles = createOracles(env, fx.oracleOwner, "EUR", "XRP", {20, 20, 25, 25});
        auto const broker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{fx.eur().raw()}, .oracles = oracles, .priceMaxAge = 300});
        auto const collateral = fx.eur()(1'000).value();

        // 1,000 EUR at 2,000,000 drops is 2,000,000,000 drops; 50 % of it is 1,000,000,000.
        testcase("LoanSet boundary: one drop above LTVInitial");
        auto const above = submitCollateralLoan(
            env, fx, broker, Number{1'000'000'001}, collateral, tecINSUFFICIENT_COLLATERAL);
        BEAST_EXPECT(!env.le(above));

        testcase("LoanSet boundary: at LTVInitial");
        auto const at = submitCollateralLoan(env, fx, broker, Number{1'000'000'000}, collateral);
        if (auto const loan = env.le(at); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(loan->at(~sfCollateralAmount) == collateral);
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{1'000'000'000});
        }
    }

    void
    testLoanSetStale()
    {
        testcase("LoanSet: stale price");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20});
        auto const broker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{xrpIssue()}, .oracles = oracles, .priceMaxAge = 300});
        env.close(std::chrono::seconds{400});

        auto const borrowerXrp = env.balance(fx.borrower).value();
        auto const loan = submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), XRP(1'000).value(), tecSTALE_PRICE);
        BEAST_EXPECT(!env.le(loan));
        BEAST_EXPECT(
            env.balance(fx.borrower).value() ==
            borrowerXrp - STAmount{env.current()->fees().base * 2});
    }

    void
    testLoanSetUnsecuredBroker()
    {
        testcase("LoanSet: unsecured broker");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const brokerKeylet = createCollateralVault(env, fx, fx.usd()).brokerKeylet();

        testcase("LoanSet unsecured: CollateralAmount");
        submitCollateralLoan(
            env, fx, brokerKeylet, fx.usd()(500).value(), XRP(1'000).value(), temMALFORMED);

        testcase("LoanSet unsecured: no CollateralAmount");
        auto const loan =
            submitCollateralLoan(env, fx, brokerKeylet, fx.usd()(500).value(), std::nullopt);
        if (auto const sle = env.le(loan); BEAST_EXPECT(sle))
            BEAST_EXPECT(!sle->isFieldPresent(sfCollateralAmount));
    }

    void
    testLoanSetMissingCollateral()
    {
        testcase("LoanSet: secured broker without collateral");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20});
        auto const broker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{xrpIssue()}, .oracles = oracles, .priceMaxAge = 300});

        testcase("LoanSet missing collateral: no CollateralAmount");
        submitCollateralLoan(env, fx, broker, fx.usd()(500).value(), std::nullopt, temMALFORMED);

        testcase("LoanSet missing collateral: CollateralAmount 0");
        submitCollateralLoan(env, fx, broker, fx.usd()(500).value(), XRP(0).value(), temBAD_AMOUNT);

        testcase("LoanSet missing collateral: negative CollateralAmount");
        submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), XRP(-1).value(), temBAD_AMOUNT);
    }

    void
    testLoanSetWrongCollateralAsset()
    {
        testcase("LoanSet: collateral in another asset");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20});
        auto const broker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{xrpIssue()}, .oracles = oracles, .priceMaxAge = 300});

        auto const loan = submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), fx.usd()(1'000).value(), tecWRONG_ASSET);
        BEAST_EXPECT(!env.le(loan));
    }

    void
    testLoanSetXrpCollateralReserve()
    {
        testcase("LoanSet: XRP collateral counts towards the reserve");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        auto const oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20});
        auto const broker = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{xrpIssue()}, .oracles = oracles, .priceMaxAge = 300});
        auto const principal = fx.usd()(500).value();
        STAmount const fee{env.current()->fees().base * 2};

        // Returns the Borrower's XRP balance less the reserve of its owner count plus extraOwners.
        auto const aboveReserve = [&](std::uint32_t extraOwners) {
            auto const borrowerSle = env.le(fx.borrower);
            if (!BEAST_EXPECT(borrowerSle))
                return STAmount{};
            auto const reserve = env.current()->fees().accountReserve(
                borrowerSle->at(sfOwnerCount) + extraOwners, 1);
            return env.balance(fx.borrower).value() - STAmount{reserve};
        };

        testcase("LoanSet XRP reserve: collateral leaves no reserve for the Loan");
        auto const balanceBefore = env.balance(fx.borrower).value();
        auto const refused = submitCollateralLoan(
            env, fx, broker, principal, aboveReserve(0), tecINSUFFICIENT_RESERVE);
        BEAST_EXPECT(!env.le(refused));
        BEAST_EXPECT(env.balance(fx.borrower).value() == balanceBefore - fee);

        testcase("LoanSet XRP reserve: collateral leaves the reserve with the Loan");
        auto const collateral = aboveReserve(1);
        auto const pseudo = brokerPseudo(env, broker);
        auto const pseudoBefore = env.balance(pseudo).value();
        auto const accepted = submitCollateralLoan(env, fx, broker, principal, collateral);
        if (auto const loan = env.le(accepted); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(~sfCollateralAmount) == collateral);
        BEAST_EXPECT(env.balance(pseudo).value() == pseudoBefore + collateral);
    }

    void
    testFlagCombinations()
    {
        testcase("LoanPay: collateral flag combinations");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const amount = XRP(10).value();

        std::vector<std::uint32_t> const flags{
            tfLoanOverpayment,
            tfLoanFullPayment,
            tfLoanLatePayment,
            tfLoanCollateralDeposit,
            tfLoanCollateralWithdraw,
            tfLoanLiquidate};
        std::uint32_t const newFlags =
            tfLoanCollateralDeposit | tfLoanCollateralWithdraw | tfLoanLiquidate;
        for (std::size_t i = 0; i < flags.size(); ++i)
        {
            for (std::size_t k = i + 1; k < flags.size(); ++k)
            {
                if (((flags[i] | flags[k]) & newFlags) == 0)
                    continue;
                testcase("LoanPay flags: " + std::to_string(flags[i] | flags[k]));
                env(loan::pay(fx.borrower, sl.loan.key, amount, flags[i] | flags[k]),
                    Ter(temINVALID_FLAG));
            }
        }

        testcase("LoanPay flags: DeliverMin without tfLoanLiquidate");
        env(loan::pay(fx.borrower, sl.loan.key, fx.usd()(10).value()),
            loan::kDeliverMin(fx.usd()(10).value()),
            Ter(temMALFORMED));
        env(loan::pay(fx.borrower, sl.loan.key, amount, tfLoanCollateralDeposit),
            loan::kDeliverMin(amount),
            Ter(temMALFORMED));
        env(loan::pay(fx.borrower, sl.loan.key, amount, tfLoanCollateralWithdraw),
            loan::kDeliverMin(amount),
            Ter(temMALFORMED));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testWrongAsset()
    {
        testcase("LoanPay: collateral and vault assets");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);

        testcase("LoanPay asset: payment in the collateral asset");
        env(loan::pay(fx.borrower, sl.loan.key, XRP(10).value()), Ter(tecWRONG_ASSET));

        testcase("LoanPay asset: deposit in the vault asset");
        env(loan::pay(fx.borrower, sl.loan.key, fx.usd()(10).value(), tfLoanCollateralDeposit),
            Ter(tecWRONG_ASSET));

        testcase("LoanPay asset: withdrawal in the vault asset");
        env(loan::pay(fx.borrower, sl.loan.key, fx.usd()(10).value(), tfLoanCollateralWithdraw),
            Ter(tecWRONG_ASSET));

        testcase("LoanPay asset: collateral flag on an unsecured broker");
        auto const unsecured = submitCollateralBroker(
            env,
            fx.lender,
            vaultOf(env, sl.broker).key,
            {.ltvInitial = std::nullopt,
             .ltvMaintenance = std::nullopt,
             .ltvLiquidation = std::nullopt,
             .marginCallPeriod = std::nullopt,
             .liquidationBonus = std::nullopt});
        auto const unsecuredLoan =
            submitCollateralLoan(env, fx, unsecured, fx.usd()(500).value(), std::nullopt);
        for (auto const flag : {tfLoanCollateralDeposit, tfLoanCollateralWithdraw})
        {
            env(loan::pay(fx.borrower, unsecuredLoan.key, XRP(10).value(), flag),
                Ter(tecNO_PERMISSION));
        }
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
        BEAST_EXPECT(!collateralOf(env, unsecuredLoan));
    }

    void
    testDepositStalePrice()
    {
        testcase("LoanPay deposit: no price needed");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const vaultKeylet = vaultOf(env, sl.broker);
        env.close(std::chrono::seconds{400});

        auto const vaultBefore = serializedEntry(env, vaultKeylet);
        auto const brokerBefore = serializedEntry(env, sl.broker);
        auto const borrowerBefore = env.balance(fx.borrower).value();
        auto const pseudoBefore = env.balance(sl.pseudo).value();
        STAmount const fee{env.current()->fees().base};

        testcase("LoanPay deposit: every Oracle stale");
        env(loan::pay(fx.borrower, sl.loan.key, XRP(100).value(), tfLoanCollateralDeposit),
            Fee(fee));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'100).value());
        BEAST_EXPECT(env.balance(fx.borrower).value() == borrowerBefore - XRP(100).value() - fee);
        BEAST_EXPECT(env.balance(sl.pseudo).value() == pseudoBefore + XRP(100).value());
        BEAST_EXPECT(serializedEntry(env, vaultKeylet) == vaultBefore);
        BEAST_EXPECT(serializedEntry(env, sl.broker) == brokerBefore);

        testcase("LoanPay deposit: more than the borrower holds");
        env(loan::pay(fx.borrower, sl.loan.key, XRP(20'000'000).value(), tfLoanCollateralDeposit),
            Ter(tecINSUFFICIENT_FUNDS));

        testcase("LoanPay deposit: frozen collateral line");
        auto const eurLoan = [&] {
            auto const eurOracles =
                createOracles(env, fx.oracleOwner, "EUR", "USD", {10, 10, 10}, 10);
            auto const eurBroker = submitCollateralBroker(
                env,
                fx.lender,
                vaultKeylet.key,
                {.collateralAsset = Asset{fx.eur().raw()},
                 .oracles = eurOracles,
                 .priceMaxAge = 300});
            return submitCollateralLoan(
                env, fx, eurBroker, fx.usd()(100).value(), fx.eur()(1'000).value());
        }();
        env(trust(fx.gw, fx.eur()(0), fx.borrower, tfSetFreeze));
        env.close();
        env(loan::pay(fx.borrower, eurLoan.key, fx.eur()(10).value(), tfLoanCollateralDeposit),
            Ter(tecFROZEN));
        env.close();
        BEAST_EXPECT(collateralOf(env, eurLoan) == fx.eur()(1'000).value());
    }

    void
    testDepositSameAssetFee()
    {
        testcase("LoanPay deposit: same-asset collateral at the base fee");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx, fx.usd()(3'000).value());
        auto const vaultKeylet = vaultOf(env, sl.broker);
        auto const vaultBefore = serializedEntry(env, vaultKeylet);
        auto const brokerBefore = serializedEntry(env, sl.broker);
        auto const pseudoBefore = env.balance(sl.pseudo, fx.usd()).value();

        // 50,000 USD is 600 periodic payments, which a payment would charge for.
        env(loan::pay(fx.borrower, sl.loan.key, fx.usd()(50'000).value(), tfLoanCollateralDeposit),
            Fee(env.current()->fees().base));
        env(loan::pay(fx.borrower, sl.loan.key, fx.usd()(20'000).value(), tfLoanCollateralWithdraw),
            Fee(env.current()->fees().base));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == fx.usd()(33'000).value());
        BEAST_EXPECT(
            env.balance(sl.pseudo, fx.usd()).value() == pseudoBefore + fx.usd()(30'000).value());
        BEAST_EXPECT(serializedEntry(env, vaultKeylet) == vaultBefore);
        BEAST_EXPECT(serializedEntry(env, sl.broker) == brokerBefore);
    }

    void
    testDepositNotBorrower()
    {
        testcase("LoanPay collateral: account other than the borrower");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);

        for (auto const flag : {tfLoanCollateralDeposit, tfLoanCollateralWithdraw})
        {
            testcase("LoanPay collateral not borrower: " + std::to_string(flag));
            env(loan::pay(fx.lender, sl.loan.key, XRP(10).value(), flag), Ter(tecNO_PERMISSION));
        }
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testDepositDefaultedOrRepaid()
    {
        testcase("LoanPay deposit: defaulted or repaid loan");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const repaid =
            submitCollateralLoan(env, fx, sl.broker, fx.usd()(500).value(), XRP(1'000).value());

        testcase("LoanPay deposit: repaid loan");
        repaySecuredLoan(env, fx, repaid);
        env(loan::pay(fx.borrower, repaid.key, XRP(10).value(), tfLoanCollateralDeposit),
            Ter(tecNO_PERMISSION));

        testcase("LoanPay deposit: defaulted loan");
        defaultSecuredLoan(env, fx, sl.loan);
        env(loan::pay(fx.borrower, sl.loan.key, XRP(10).value(), tfLoanCollateralDeposit),
            Ter(tecNO_PERMISSION));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testWithdrawBoundary()
    {
        testcase("LoanPay withdraw: loan-to-value at LTVInitial");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const vaultKeylet = vaultOf(env, sl.broker);
        auto const vaultBefore = serializedEntry(env, vaultKeylet);
        auto const brokerBefore = serializedEntry(env, sl.broker);

        testcase("LoanPay withdraw boundary: more than the loan holds");
        env(loan::pay(fx.borrower, sl.loan.key, XRP(1'001).value(), tfLoanCollateralWithdraw),
            Ter(tecINSUFFICIENT_FUNDS));

        // 500 USD against 500 XRP at 2.0 USD per XRP is a loan-to-value of 50 %.
        testcase("LoanPay withdraw boundary: one drop above LTVInitial");
        env(loan::pay(
                fx.borrower,
                sl.loan.key,
                XRP(500).value() + STAmount{XRPAmount{1}},
                tfLoanCollateralWithdraw),
            Ter(tecINSUFFICIENT_COLLATERAL));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());

        testcase("LoanPay withdraw boundary: at LTVInitial");
        auto const borrowerBefore = env.balance(fx.borrower).value();
        auto const pseudoBefore = env.balance(sl.pseudo).value();
        STAmount const fee{env.current()->fees().base};
        env(loan::pay(fx.borrower, sl.loan.key, XRP(500).value(), tfLoanCollateralWithdraw),
            Fee(fee));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(500).value());
        BEAST_EXPECT(env.balance(fx.borrower).value() == borrowerBefore + XRP(500).value() - fee);
        BEAST_EXPECT(env.balance(sl.pseudo).value() == pseudoBefore - XRP(500).value());
        BEAST_EXPECT(serializedEntry(env, vaultKeylet) == vaultBefore);
        BEAST_EXPECT(serializedEntry(env, sl.broker) == brokerBefore);
    }

    void
    testWithdrawStale()
    {
        testcase("LoanPay withdraw: stale price");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        env.close(std::chrono::seconds{400});

        env(loan::pay(fx.borrower, sl.loan.key, XRP(1).value(), tfLoanCollateralWithdraw),
            Ter(tecSTALE_PRICE));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testWithdrawRepaidNoPrice()
    {
        testcase("LoanPay withdraw: repaid loan needs no price");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const sl = createSecuredLoan(env, fx, eur(1'000).value(), 10);

        // The deep-frozen line keeps the collateral on the Loan through the final payment.
        env(trust(fx.gw, eur(0), fx.borrower, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        repaySecuredLoan(env, fx, sl.loan);
        env(trust(fx.gw, eur(0), fx.borrower, tfClearFreeze | tfClearDeepFreeze));
        env.close(std::chrono::seconds{400});
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(1'000).value());

        auto const borrowerBefore = env.balance(fx.borrower, eur).value();
        env(loan::pay(fx.borrower, sl.loan.key, eur(1'000).value(), tfLoanCollateralWithdraw));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(0).value());
        BEAST_EXPECT(env.balance(fx.borrower, eur).value() == borrowerBefore + eur(1'000).value());
        BEAST_EXPECT(env.balance(sl.pseudo, eur).value() == eur(0).value());

        env(loan::pay(fx.borrower, sl.loan.key, eur(1).value(), tfLoanCollateralWithdraw),
            Ter(tecINSUFFICIENT_FUNDS));
    }

    void
    testWithdrawDefaulted()
    {
        testcase("LoanPay withdraw: defaulted loan");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        defaultSecuredLoan(env, fx, sl.loan);

        env(loan::pay(fx.borrower, sl.loan.key, XRP(1).value(), tfLoanCollateralWithdraw),
            Ter(tecNO_PERMISSION));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testWithdrawFrozenCollateral()
    {
        testcase("LoanPay withdraw: frozen collateral");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const sl = createSecuredLoan(env, fx, eur(2'000).value(), 10);

        testcase("LoanPay withdraw frozen: broker pseudo-account line");
        env(trust(fx.gw, eur(0), sl.pseudo, tfSetFreeze));
        env.close();
        env(loan::pay(fx.borrower, sl.loan.key, eur(10).value(), tfLoanCollateralWithdraw),
            Ter(tecFROZEN));
        env.close();
        env(trust(fx.gw, eur(0), sl.pseudo, tfClearFreeze));
        env.close();

        testcase("LoanPay withdraw frozen: deep-frozen borrower line");
        env(trust(fx.gw, eur(0), fx.borrower, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        env(loan::pay(fx.borrower, sl.loan.key, eur(10).value(), tfLoanCollateralWithdraw),
            Ter(tecFROZEN));
        env.close();
        env(trust(fx.gw, eur(0), fx.borrower, tfClearFreeze | tfClearDeepFreeze));
        env.close();

        testcase("LoanPay withdraw frozen: global freeze");
        env(fset(fx.gw, asfGlobalFreeze));
        env.close();
        env(loan::pay(fx.borrower, sl.loan.key, eur(10).value(), tfLoanCollateralWithdraw),
            Ter(tecFROZEN));
        env.close();
        env(fclear(fx.gw, asfGlobalFreeze));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(2'000).value());

        testcase("LoanPay withdraw frozen: every freeze cleared");
        env(loan::pay(fx.borrower, sl.loan.key, eur(10).value(), tfLoanCollateralWithdraw));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(1'990).value());

        testcase("LoanPay withdraw frozen: borrower without a line");
        env(pay(fx.borrower, fx.gw, env.balance(fx.borrower, eur)));
        env(trust(fx.borrower, eur(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(fx.borrower.id(), eur.raw().get<Issue>())));
        env(loan::pay(fx.borrower, sl.loan.key, eur(10).value(), tfLoanCollateralWithdraw),
            Ter(tecNO_LINE));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(1'990).value());
    }

    void
    testMarginCall()
    {
        testcase("LoanManage: margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const vaultKeylet = vaultOf(env, sl.broker);

        // 500 USD against 1,000 XRP at 0.7 USD per XRP is a loan-to-value of 71.4 %.
        setOraclePrice(env, fx, "XRP", 7);
        auto const vaultBefore = serializedEntry(env, vaultKeylet);
        auto const brokerBefore = serializedEntry(env, sl.broker);
        auto const callTime = openMarginCall(env, fx, sl.loan);
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
        BEAST_EXPECT(serializedEntry(env, vaultKeylet) == vaultBefore);
        BEAST_EXPECT(serializedEntry(env, sl.broker) == brokerBefore);
    }

    void
    testMarginCallHealthy()
    {
        testcase("LoanManage margin call: loan-to-value at most LTVMaintenance");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);

        testcase("LoanManage margin call healthy: 25 %");
        openMarginCall(env, fx, sl.loan, tecNO_PERMISSION);

        // 500 USD against 1,000 XRP at 0.8 USD per XRP is a loan-to-value of 62.5 %.
        testcase("LoanManage margin call healthy: 62.5 %");
        setOraclePrice(env, fx, "XRP", 8);
        openMarginCall(env, fx, sl.loan, tecNO_PERMISSION);
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testMarginCallTwice()
    {
        testcase("LoanManage margin call: call already open");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);
        auto const callTime = openMarginCall(env, fx, sl.loan);

        openMarginCall(env, fx, sl.loan, tecNO_PERMISSION);
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);
    }

    void
    testMarginCallNotOwner()
    {
        testcase("LoanManage margin call: account other than the broker owner");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);

        env(loan::manage(fx.borrower, sl.loan.key, tfLoanMarginCall), Ter(tecNO_PERMISSION));
        env.close();
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testMarginCallUnsecured()
    {
        testcase("LoanManage margin call: loan without collateral");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const brokerKeylet = createCollateralVault(env, fx, fx.usd()).brokerKeylet();
        auto const loan =
            submitCollateralLoan(env, fx, brokerKeylet, fx.usd()(500).value(), std::nullopt);

        openMarginCall(env, fx, loan, tecNO_PERMISSION);
        BEAST_EXPECT(!marginCallOf(env, loan));
    }

    void
    testMarginCallStale()
    {
        testcase("LoanManage margin call: stale price");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);
        env.close(std::chrono::seconds{400});

        openMarginCall(env, fx, sl.loan, tecSTALE_PRICE);
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testMarginCallWithOtherFlag()
    {
        testcase("LoanManage margin call: with another LoanManage flag");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);

        for (auto const flag : {tfLoanDefault, tfLoanImpair, tfLoanUnimpair})
        {
            testcase("LoanManage margin call with flag " + std::to_string(flag));
            env(loan::manage(fx.lender, sl.loan.key, tfLoanMarginCall | flag),
                Ter(temINVALID_FLAG));
        }
        env.close();
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testMarginCallClearedByPayment()
    {
        testcase("LoanPay: payment clears the margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const second =
            submitCollateralLoan(env, fx, sl.broker, fx.usd()(500).value(), XRP(1'000).value());
        setOraclePrice(env, fx, "XRP", 7);
        auto const callTime = openMarginCall(env, fx, sl.loan);
        openMarginCall(env, fx, second);
        auto const payment = fx.usd()(50).value();

        // One payment of 500 / 12 leaves 458.33 USD, 65.5 % of 1,000 XRP at 0.7 USD.
        testcase("LoanPay margin call: payment with a stale price");
        env.close(std::chrono::seconds{400});
        env(loan::pay(fx.borrower, sl.loan.key, payment));
        env.close();
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);

        testcase("LoanPay margin call: final payment with a stale price");
        repaySecuredLoan(env, fx, second);
        BEAST_EXPECT(!marginCallOf(env, second));

        // A second payment leaves 416.67 USD, 59.5 %.
        testcase("LoanPay margin call: payment with a fresh price");
        setOraclePrice(env, fx, "XRP", 7);
        env(loan::pay(fx.borrower, sl.loan.key, payment));
        env.close();
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testDepositCuresCall()
    {
        testcase("LoanPay deposit: clears the margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);
        auto const callTime = openMarginCall(env, fx, sl.loan);

        // 500 USD against 1,010 XRP at 0.7 USD per XRP is a loan-to-value of 70.7 %.
        testcase("LoanPay deposit cure: deposit short of LTVMaintenance");
        env(loan::pay(fx.borrower, sl.loan.key, XRP(10).value(), tfLoanCollateralDeposit));
        env.close();
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);

        // 1,030 XRP is 69.3 %, but the price is stale.
        testcase("LoanPay deposit cure: stale price");
        env.close(std::chrono::seconds{400});
        env(loan::pay(fx.borrower, sl.loan.key, XRP(20).value(), tfLoanCollateralDeposit));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'030).value());
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);

        testcase("LoanPay deposit cure: fresh price");
        setOraclePrice(env, fx, "XRP", 7);
        env(loan::pay(fx.borrower, sl.loan.key, XRP(1).value(), tfLoanCollateralDeposit));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'031).value());
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testWithdrawDuringCall()
    {
        testcase("LoanPay withdraw: open margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);
        auto const callTime = openMarginCall(env, fx, sl.loan);

        env(loan::pay(fx.borrower, sl.loan.key, XRP(1).value(), tfLoanCollateralWithdraw),
            Ter(tecNO_PERMISSION));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);
    }

    void
    testWithdrawAfterPriceRecovery()
    {
        testcase("LoanPay withdraw: price recovered after a margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);
        openMarginCall(env, fx, sl.loan);

        // 500 USD against 900 XRP at 2.0 USD per XRP is a loan-to-value of 27.8 %.
        setOraclePrice(env, fx, "XRP", 20);
        env(loan::pay(fx.borrower, sl.loan.key, XRP(100).value(), tfLoanCollateralWithdraw));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(900).value());
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testLiquidateHealthy()
    {
        testcase("LoanPay liquidate: loan-to-value at most LTVLiquidation");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const amount = fx.usd()(1'000).value();

        testcase("LoanPay liquidate healthy: 25 %");
        liquidate(env, fx.liquidator, sl.loan, amount, tecNO_PERMISSION);

        // 500 USD against 1,000 XRP at 0.7 USD per XRP is a loan-to-value of 71.4 %.
        testcase("LoanPay liquidate healthy: above LTVMaintenance without a margin call");
        setOraclePrice(env, fx, "XRP", 7);
        liquidate(env, fx.liquidator, sl.loan, amount, tecNO_PERMISSION);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
        BEAST_EXPECT(env.balance(fx.liquidator, fx.usd()) == fx.usd()(1'000));
    }

    void
    testLiquidateDuringCurePeriod()
    {
        testcase("LoanPay liquidate: margin call within its cure period");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 7);
        auto const callTime = openMarginCall(env, fx, sl.loan);

        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), tecNO_PERMISSION);
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
        BEAST_EXPECT(env.balance(fx.liquidator, fx.usd()) == fx.usd()(1'000));
    }

    void
    testLiquidateAboveLiquidationLine()
    {
        testcase("LoanPay liquidate: loan-to-value above LTVLiquidation");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);

        // 500 USD against 1,000 XRP at 0.6 USD per XRP is a loan-to-value of 83.3 %.
        setOraclePrice(env, fx, "XRP", 6);
        Number const price{6, -1};
        Number const repay = repayToInitial(usd.raw(), price, loanScaleOf(env, sl.loan));
        STAmount const seized = seizedXrp(repay, price, 5'000);
        auto const liquidatorUsd = env.balance(fx.liquidator, usd).value();
        auto const liquidatorXrp = env.balance(fx.liquidator).value();

        auto const fee = liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return;
        Number const debt = loan->at(sfPrincipalOutstanding);
        STAmount const collateral = XRP(1'000).value() - seized;
        BEAST_EXPECT(debt == Number{500} - repay);
        BEAST_EXPECT(loan->at(sfPaymentRemaining) == 12);
        BEAST_EXPECT(collateralOf(env, sl.loan) == collateral);
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() == liquidatorUsd - STAmount(usd.raw(), repay));
        BEAST_EXPECT(env.balance(fx.liquidator).value() == liquidatorXrp - fee + seized);

        // The loan lands on LTVInitial: at it, and above it one drop of collateral lower.
        Number const perDrop = price / Number{1'000'000};
        TenthBips32 const initial{50'000};
        BEAST_EXPECT(!loanLTVAbove(debt, collateral, perDrop, initial));
        BEAST_EXPECT(loanLTVAbove(debt, collateral - STAmount{XRPAmount{1}}, perDrop, initial));

        testcase("LoanPay liquidate above LTVLiquidation: not liquidatable again");
        liquidate(env, fx.liquidator, sl.loan, usd(500).value(), tecNO_PERMISSION);
    }

    void
    testLiquidateExpiredCall()
    {
        testcase("LoanPay liquidate: expired margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl =
            createSecuredLoan(env, fx, XRP(1'000).value(), 20, {.marginCallPeriod = 100});
        setOraclePrice(env, fx, "XRP", 7);
        auto const callTime = openMarginCall(env, fx, sl.loan);
        closeAt(env, callTime + 100);

        // 500 USD against 1,000 XRP at 0.8 USD per XRP is a loan-to-value of 62.5 %.
        testcase("LoanPay liquidate expired call: period over, loan-to-value recovered");
        setOraclePrice(env, fx, "XRP", 8);
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value(), tecNO_PERMISSION);
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);

        testcase("LoanPay liquidate expired call: period over, above LTVMaintenance");
        setOraclePrice(env, fx, "XRP", 7);
        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(parentCloseTime(env) < loan->at(sfNextPaymentDueDate));
        Number const price{7, -1};
        Number const repay = repayToInitial(usd.raw(), price, loanScaleOf(env, sl.loan));
        STAmount const seized = seizedXrp(repay, price, 5'000);
        auto const liquidatorUsd = env.balance(fx.liquidator, usd).value();

        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{500} - repay);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value() - seized);
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() == liquidatorUsd - STAmount(usd.raw(), repay));
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testLiquidateMissedPayment()
    {
        testcase("LoanPay liquidate: payment past due and grace");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        LoanTerms const loanTerms{.latePaymentFee = Number{5}, .gracePeriod = 300};
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, {}, loanTerms);
        auto const settled = submitCollateralLoan(
            env, fx, sl.broker, usd(500).value(), XRP(1'000).value(), tesSUCCESS, loanTerms);
        auto const partialLoan = env.le(sl.loan);
        auto const settledLoan = env.le(settled);
        if (!BEAST_EXPECT(partialLoan && settledLoan))
            return;
        std::uint32_t const partialDue = partialLoan->at(sfNextPaymentDueDate);
        std::uint32_t const settledDue = settledLoan->at(sfNextPaymentDueDate);
        Number const periodic = roundPeriodicPayment(
            usd.raw(), partialLoan->at(sfPeriodicPayment), partialLoan->at(sfLoanScale));
        Number const lateDue = periodic + Number{5};

        testcase("LoanPay liquidate missed payment: late within the grace period");
        closeAt(env, partialDue + 10);
        setOraclePrice(env, fx, "XRP", 20);
        BEAST_EXPECT(parentCloseTime(env) > partialDue);
        BEAST_EXPECT(parentCloseTime(env) <= partialDue + 300);
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value(), tecNO_PERMISSION);

        testcase("LoanPay liquidate missed payment: below the late payment");
        closeAt(env, settledDue + 310);
        setOraclePrice(env, fx, "XRP", 20);
        BEAST_EXPECT(parentCloseTime(env) > settledDue + 300);
        liquidate(
            env,
            fx.liquidator,
            sl.loan,
            STAmount{usd.raw(), lateDue - Number{1}},
            tecINSUFFICIENT_PAYMENT);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());

        testcase("LoanPay liquidate missed payment: late payment, then principal");
        Number const repay = lateDue + Number{100};
        STAmount const seized = seizedXrp(repay, Number{2}, 5'000);
        auto const lenderUsd = env.balance(fx.lender, usd).value();
        auto liquidatorUsd = env.balance(fx.liquidator, usd).value();
        auto liquidatorXrp = env.balance(fx.liquidator).value();
        auto fee = liquidate(env, fx.liquidator, sl.loan, STAmount(usd.raw(), repay));
        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == 11);
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{500} - periodic - Number{100});
        }
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value() - seized);
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() == liquidatorUsd - STAmount(usd.raw(), repay));
        BEAST_EXPECT(env.balance(fx.liquidator).value() == liquidatorXrp - fee + seized);
        BEAST_EXPECT(env.balance(fx.lender, usd).value() == lenderUsd + usd(5).value());

        // The late payment and the principal after it settle the loan for 505 USD.
        testcase("LoanPay liquidate missed payment: late payment, then the rest of the debt");
        STAmount const seizedAll = seizedXrp(Number{505}, Number{2}, 5'000);
        auto const borrowerXrp = env.balance(fx.borrower).value();
        liquidatorUsd = env.balance(fx.liquidator, usd).value();
        liquidatorXrp = env.balance(fx.liquidator).value();
        fee = liquidate(env, fx.liquidator, settled, usd(600).value());
        if (auto const loan = env.le(settled); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(collateralOf(env, settled) == XRP(0).value());
        BEAST_EXPECT(env.balance(fx.liquidator, usd).value() == liquidatorUsd - usd(505).value());
        BEAST_EXPECT(env.balance(fx.liquidator).value() == liquidatorXrp - fee + seizedAll);
        BEAST_EXPECT(
            env.balance(fx.borrower).value() == borrowerXrp + XRP(1'000).value() - seizedAll);
    }

    void
    testLiquidateCollateralCap()
    {
        testcase("LoanPay liquidate: collateral worth less than the debt");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);

        // 1,000 XRP at 0.4 USD per XRP, with the 5 % bonus, repays 400 / 1.05 USD.
        setOraclePrice(env, fx, "XRP", 4);
        Number const repay = roundToAsset(
            usd.raw(),
            Number{400} * Number{100'000} / Number{105'000},
            loanScaleOf(env, sl.loan),
            Number::RoundingMode::Upward);
        auto const liquidatorUsd = env.balance(fx.liquidator, usd).value();
        auto const liquidatorXrp = env.balance(fx.liquidator).value();

        auto const fee = liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{500} - repay);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(0).value());
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() == liquidatorUsd - STAmount(usd.raw(), repay));
        BEAST_EXPECT(
            env.balance(fx.liquidator).value() == liquidatorXrp - fee + XRP(1'000).value());

        testcase("LoanPay liquidate collateral cap: no collateral left");
        liquidate(env, fx.liquidator, sl.loan, usd(500).value(), tecNO_PERMISSION);
    }

    void
    testLiquidateDeliverMin()
    {
        testcase("LoanPay liquidate: DeliverMin");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        Number const price{6, -1};
        STAmount const seized =
            seizedXrp(repayToInitial(usd.raw(), price, loanScaleOf(env, sl.loan)), price, 5'000);

        testcase("LoanPay liquidate DeliverMin: above the collateral seized");
        auto const loanBefore = serializedEntry(env, sl.loan);
        liquidate(
            env,
            fx.liquidator,
            sl.loan,
            usd(1'000).value(),
            tecPATH_PARTIAL,
            seized + STAmount{XRPAmount{1}});
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(1'000));

        testcase("LoanPay liquidate DeliverMin: at the collateral seized");
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value(), tesSUCCESS, seized);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value() - seized);
    }

    void
    testLiquidateFullDebtWithCloseTerms()
    {
        testcase("LoanPay liquidate: full debt of a loan with close terms");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        LoanTerms loanTerms{
            .paymentTotal = 4,
            .interestRate = TenthBips32{10'000},
            .closeInterestRate = TenthBips32{10'000},
            .closePaymentFee = Number{2}};
        auto const sl = createSecuredLoan(env, fx, XRP(600).value(), 20, {}, loanTerms);
        loanTerms.paymentTotal = 3;
        auto const lastPeriod = submitCollateralLoan(
            env, fx, sl.broker, usd(500).value(), XRP(600).value(), tesSUCCESS, loanTerms);

        // Payments ahead of their due dates leave no accrued interest.
        env(loan::pay(fx.borrower, sl.loan.key, usd(130).value()));
        env(loan::pay(fx.borrower, lastPeriod.key, usd(170).value()));
        env.close();
        env(loan::pay(fx.borrower, lastPeriod.key, usd(170).value()));
        env.close();
        setOraclePrice(env, fx, "XRP", 20);

        struct Case
        {
            Keylet loan;
            std::uint32_t paymentRemaining;
            TER fullPayment;
            Number debt = Number{};
            STAmount collateral = STAmount{XRPAmount{0}};
        };
        std::vector<Case> cases{
            {.loan = sl.loan, .paymentRemaining = 3, .fullPayment = tecINSUFFICIENT_PAYMENT},
            {.loan = lastPeriod, .paymentRemaining = 1, .fullPayment = tecKILLED}};
        for (auto& c : cases)
        {
            auto const loan = env.le(c.loan);
            if (!BEAST_EXPECT(loan))
                return;
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == c.paymentRemaining);
            BEAST_EXPECT(parentCloseTime(env) < loan->at(sfPreviousPaymentDueDate));
            c.debt = loanCollateralDebt(*env.current(), loan, env.le(sl.broker), usd.raw());
            BEAST_EXPECT(c.debt == loan->at(sfPrincipalOutstanding));

            // The borrower's full payment of Debt is short of the close fee and close interest,
            // and is refused with one payment remaining.
            env(loan::pay(fx.borrower, c.loan.key, STAmount{usd.raw(), c.debt}, tfLoanFullPayment),
                Ter(c.fullPayment));

            // At 0.5 USD per XRP, collateral worth Debt × 105 % is seized whole by Debt.
            c.collateral = seizedXrp(c.debt, Number{5, -1}, 5'000);
            STAmount const held = XRP(600).value();
            if (c.collateral > held)
            {
                env(loan::pay(
                    fx.borrower, c.loan.key, c.collateral - held, tfLoanCollateralDeposit));
            }
            else
            {
                env(loan::pay(
                    fx.borrower, c.loan.key, held - c.collateral, tfLoanCollateralWithdraw));
            }
            env.close();
            BEAST_EXPECT(collateralOf(env, c.loan) == c.collateral);
        }

        setOraclePrice(env, fx, "XRP", 5);
        for (auto const& c : cases)
        {
            testcase(
                "LoanPay liquidate full debt: " + std::to_string(c.paymentRemaining) +
                " payments remaining");
            auto const liquidatorUsd = env.balance(fx.liquidator, usd).value();
            auto const liquidatorXrp = env.balance(fx.liquidator).value();
            auto const fee = liquidate(env, fx.liquidator, c.loan, usd(500).value());
            if (auto const loan = env.le(c.loan); BEAST_EXPECT(loan))
            {
                BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
                BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == 0);
            }
            BEAST_EXPECT(collateralOf(env, c.loan) == XRP(0).value());
            BEAST_EXPECT(
                env.balance(fx.liquidator, usd).value() ==
                liquidatorUsd - STAmount(usd.raw(), c.debt));
            BEAST_EXPECT(env.balance(fx.liquidator).value() == liquidatorXrp - fee + c.collateral);
        }
    }

    void
    testLiquidateOverpaymentRefused()
    {
        testcase("LoanPay liquidate: principal reduction the loan refuses");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return;
        closeAt(env, loan->at(sfNextPaymentDueDate) + 100);
        setOraclePrice(env, fx, "XRP", 20);

        // 500 USD settles the loan. One unit of the loan scale less makes the late payment, then
        // leaves that unit of principal over 11 payments, which the re-amortization refuses.
        Number const unit{1, loanScaleOf(env, sl.loan)};
        auto const loanBefore = serializedEntry(env, sl.loan);
        liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), Number{500} - unit}, tecKILLED);
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(1'000));
    }

    void
    testLiquidateImpaired()
    {
        testcase("LoanPay liquidate: impaired loan");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const vaultKeylet = vaultOf(env, sl.broker);
        auto const loanBefore = env.le(sl.loan);
        if (!BEAST_EXPECT(loanBefore))
            return;

        // A loan is impaired only once its payment is late.
        closeAt(env, loanBefore->at(sfNextPaymentDueDate) + 10);
        env(loan::manage(fx.lender, sl.loan.key, tfLoanImpair));
        env.close();
        if (auto const vault = env.le(vaultKeylet); BEAST_EXPECT(vault))
            BEAST_EXPECT(vault->at(sfLossUnrealized) > beast::kZero);

        setOraclePrice(env, fx, "XRP", 6);
        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value());

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(!loan->isFlag(lsfLoanImpaired));
        if (auto const vault = env.le(vaultKeylet); BEAST_EXPECT(vault))
            BEAST_EXPECT(vault->at(sfLossUnrealized) == beast::kZero);
        BEAST_EXPECT(collateralOf(env, sl.loan) < XRP(1'000).value());
    }

    void
    testLiquidateVaultDeltas()
    {
        struct Version
        {
            std::string name;
            FeatureBitset features;
            VaultVersion version;
        };
        std::vector<Version> const versions{
            {.name = "Legacy", .features = all_, .version = VaultVersion::Legacy},
            {.name = "CashBasis",
             .features = (all_ | featureLendingProtocolV1_1) - featureLendingProtocolV1_2,
             .version = VaultVersion::CashBasis},
            {.name = "FixedPrecision",
             .features = all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2,
             .version = VaultVersion::FixedPrecision}};
        for (auto const& v : versions)
        {
            testcase(
                "LoanPay liquidate: vault and broker deltas of the borrower's payment, " + v.name);
            auto const [paid, byBorrower] = missedPaymentState(v.features, v.version, std::nullopt);
            auto const [repaid, byLiquidator] = missedPaymentState(v.features, v.version, paid);
            BEAST_EXPECT(paid > beast::kZero);
            BEAST_EXPECT(repaid == paid);
            BEAST_EXPECT(!byBorrower.empty());
            BEAST_EXPECT(byLiquidator == byBorrower);
        }
    }

    void
    testLiquidateSameAssetRefused()
    {
        testcase("LoanPay liquidate: same-asset collateral");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx, fx.usd()(3'000).value());
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return;
        closeAt(env, loan->at(sfNextPaymentDueDate) + 100);

        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), tecNO_PERMISSION);
        BEAST_EXPECT(collateralOf(env, sl.loan) == fx.usd()(3'000).value());
    }

    void
    testLiquidateUnsecuredBroker()
    {
        testcase("LoanPay liquidate: loan without collateral");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const brokerKeylet = createCollateralVault(env, fx, fx.usd()).brokerKeylet();
        auto const loanKeylet =
            submitCollateralLoan(env, fx, brokerKeylet, fx.usd()(500).value(), std::nullopt);
        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        closeAt(env, loan->at(sfNextPaymentDueDate) + 100);

        liquidate(env, fx.liquidator, loanKeylet, fx.usd()(1'000).value(), tecNO_PERMISSION);
        BEAST_EXPECT(env.balance(fx.liquidator, fx.usd()) == fx.usd()(1'000));
    }

    void
    testLiquidateStale()
    {
        testcase("LoanPay liquidate: stale price");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        env.close(std::chrono::seconds{400});

        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), tecSTALE_PRICE);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testLiquidateWrongAsset()
    {
        testcase("LoanPay liquidate: Amount and DeliverMin assets");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);

        testcase("LoanPay liquidate asset: Amount in the collateral asset");
        liquidate(env, fx.liquidator, sl.loan, XRP(1'000).value(), tecWRONG_ASSET);

        testcase("LoanPay liquidate asset: DeliverMin in the vault asset");
        liquidate(
            env,
            fx.liquidator,
            sl.loan,
            fx.usd()(1'000).value(),
            tecWRONG_ASSET,
            fx.usd()(1).value());
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testLiquidatorWithoutLine()
    {
        testcase("LoanPay liquidate: liquidator cannot hold the collateral");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const sl = createSecuredLoan(env, fx, eur(1'000).value(), 10);
        env(pay(fx.liquidator, fx.gw, env.balance(fx.liquidator, eur)));
        env(trust(fx.liquidator, eur(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(fx.liquidator.id(), eur.raw().get<Issue>())));

        // 500 USD against 1,000 EUR at 0.6 USD per EUR is a loan-to-value of 83.3 %.
        setOraclePrice(env, fx, "EUR", 6);
        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), tecNO_LINE);
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(1'000).value());
    }

    void
    testLiquidateByBorrower()
    {
        testcase("LoanPay liquidate: by the borrower");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        Number const price{6, -1};
        Number const repay = repayToInitial(usd.raw(), price, loanScaleOf(env, sl.loan));
        STAmount const seized = seizedXrp(repay, price, 5'000);
        auto const borrowerUsd = env.balance(fx.borrower, usd).value();
        auto const borrowerXrp = env.balance(fx.borrower).value();

        auto const fee = liquidate(env, fx.borrower, sl.loan, usd(1'000).value());

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{500} - repay);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value() - seized);
        BEAST_EXPECT(
            env.balance(fx.borrower, usd).value() == borrowerUsd - STAmount(usd.raw(), repay));
        BEAST_EXPECT(env.balance(fx.borrower).value() == borrowerXrp - fee + seized);
    }

public:
    void
    run() override
    {
        testAmendmentGate();
        testFieldsRoundTrip();
        testBrokerOrdering();
        testBrokerOracleChecks();
        testBrokerAssetRestrictions();
        testBrokerImmutable();
        testBrokerCollateralLine();
        testLoanSetCollateral();
        testLoanSetInitialBoundary();
        testLoanSetStale();
        testLoanSetUnsecuredBroker();
        testLoanSetMissingCollateral();
        testLoanSetWrongCollateralAsset();
        testLoanSetXrpCollateralReserve();
        testFlagCombinations();
        testWrongAsset();
        testDepositStalePrice();
        testDepositSameAssetFee();
        testDepositNotBorrower();
        testDepositDefaultedOrRepaid();
        testWithdrawBoundary();
        testWithdrawStale();
        testWithdrawRepaidNoPrice();
        testWithdrawDefaulted();
        testWithdrawFrozenCollateral();
        testMarginCall();
        testMarginCallHealthy();
        testMarginCallTwice();
        testMarginCallNotOwner();
        testMarginCallUnsecured();
        testMarginCallStale();
        testMarginCallWithOtherFlag();
        testMarginCallClearedByPayment();
        testDepositCuresCall();
        testWithdrawDuringCall();
        testWithdrawAfterPriceRecovery();
        testLiquidateHealthy();
        testLiquidateDuringCurePeriod();
        testLiquidateAboveLiquidationLine();
        testLiquidateExpiredCall();
        testLiquidateMissedPayment();
        testLiquidateCollateralCap();
        testLiquidateDeliverMin();
        testLiquidateFullDebtWithCloseTerms();
        testLiquidateOverpaymentRefused();
        testLiquidateImpaired();
        testLiquidateVaultDeltas();
        testLiquidateSameAssetRefused();
        testLiquidateUnsecuredBroker();
        testLiquidateStale();
        testLiquidateWrongAsset();
        testLiquidatorWithoutLine();
        testLiquidateByBorrower();
    }
};

BEAST_DEFINE_TESTSUITE(LoanCollateral, tx, xrpl);

}  // namespace xrpl::test
