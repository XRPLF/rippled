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
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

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
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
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
#include <xrpl/tx/applySteps.h>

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
    std::optional<Asset> collateralAsset = std::nullopt;
    std::optional<std::vector<std::pair<AccountID, std::uint32_t>>> oracles = std::nullopt;
    std::optional<std::uint32_t> priceMaxAge = std::nullopt;
    std::optional<std::uint32_t> ltvInitial = 50'000;
    std::optional<std::uint32_t> ltvMaintenance = 70'000;
    std::optional<std::uint32_t> ltvLiquidation = 80'000;
    std::optional<std::uint32_t> marginCallPeriod = 86'400;
    std::optional<std::uint32_t> liquidationBonus = 5'000;
    std::optional<std::uint16_t> managementFeeRate = std::nullopt;
    std::optional<std::uint32_t> coverRateMinimum = std::nullopt;
    std::optional<std::uint32_t> coverRateLiquidation = std::nullopt;
    std::optional<Number> coverDeposit = std::nullopt;
};

// Terms of a LoanSet beyond its principal; an absent member leaves its field out.
struct LoanTerms
{
    std::uint32_t paymentTotal = 12;
    std::uint32_t paymentInterval = 600;
    std::optional<TenthBips32> interestRate = std::nullopt;
    std::optional<TenthBips32> lateInterestRate = std::nullopt;
    std::optional<TenthBips32> closeInterestRate = std::nullopt;
    std::optional<Number> latePaymentFee = std::nullopt;
    std::optional<Number> closePaymentFee = std::nullopt;
    std::optional<std::uint32_t> gracePeriod = std::nullopt;
    std::optional<Number> serviceFee = std::nullopt;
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
        if (terms.oracles && !terms.oracles->empty())
            jv[sfPriceOracles.jsonName] = PriceOraclesField(sfPriceOracles, *terms.oracles).value();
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
        setUInt(sfCoverRateMinimum, terms.coverRateMinimum);
        setUInt(sfCoverRateLiquidation, terms.coverRateLiquidation);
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
        if (loanTerms.serviceFee)
            loan::kLoanServiceFee (*loanTerms.serviceFee)(env, jt);
        env(jt,
            Sig(sfCounterpartySignature, fx.lender),
            loan::kPaymentTotal(loanTerms.paymentTotal),
            loan::kPaymentInterval(loanTerms.paymentInterval),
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
    // price × 10^-1 USD by Oracles 1 to 3 of the oracle owner (no Oracle for USD collateral) with
    // the cover deposit of terms, and a 500 USD loan of loanTerms to the borrower posting
    // collateral.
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
        if (terms.coverDeposit)
        {
            env(jtx::loan_broker::coverDeposit(
                fx.lender, broker.key, STAmount{fx.usd().raw(), *terms.coverDeposit}));
            env.close();
        }
        auto const loan = submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), collateral, tesSUCCESS, loanTerms);
        return {.broker = broker, .loan = loan, .pseudo = brokerPseudo(env, broker)};
    }

    // Creates a USD vault and a broker taking EUR priced at 1 USD by Oracles 1 to 3 of the oracle
    // owner, and returns the broker's keylet.
    Keylet
    createEurBroker(jtx::Env& env, CollateralFixture const& fx)
    {
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        CollateralTerms terms;
        terms.collateralAsset = fx.eur().raw();
        terms.oracles = createOracles(env, fx.oracleOwner, "EUR", "USD", {10, 10, 10});
        terms.priceMaxAge = 300;
        return submitCollateralBroker(env, fx.lender, vaultID, terms);
    }

    // Returns the Vault pseudo-account of the broker at brokerKeylet.
    jtx::Account
    vaultPseudo(jtx::Env& env, Keylet const& brokerKeylet)
    {
        auto const vault = env.le(vaultOf(env, brokerKeylet));
        if (!BEAST_EXPECT(vault))
            return jtx::Account{"missing vault"};
        jtx::Account const pseudo{"vault pseudo-account", vault->at(sfAccount)};
        env.memoize(pseudo);
        return pseudo;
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

    // Moves Oracles 1 to 3 of the oracle owner to quote base/quote at price × 10^-scale.
    static void
    setOraclePrice(
        jtx::Env& env,
        CollateralFixture const& fx,
        std::string const& base,
        std::uint32_t price,
        std::uint8_t scale = 1,
        std::string const& quote = "USD")
    {
        using namespace jtx::oracle;

        // OracleSet needs a LastUpdateTime later than the Oracle's current one.
        env.close(std::chrono::seconds{20});
        auto const baseFee = static_cast<int>(env.current()->fees().base.drops());
        for (std::uint32_t documentID = 1; documentID <= 3; ++documentID)
        {
            Oracle oracle(env, {.owner = fx.oracleOwner.id(), .documentID = documentID}, false);
            oracle.set(UpdateArg{.series = {{base, quote, price, scale}}, .fee = baseFee});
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

    // Cover terms under which the default of a 500 USD Loan draws 50 USD of a 100 USD cover
    // deposit: 10 % minimum cover, all of it liquidated.
    static CollateralTerms
    coveredTerms()
    {
        return {
            .coverRateMinimum = 10'000,
            .coverRateLiquidation = 100'000,
            .coverDeposit = Number{100},
        };
    }

    // Submits a tfLoanDefault by the broker owner on the Loan at loanKeylet.
    static void
    submitDefault(
        jtx::Env& env,
        CollateralFixture const& fx,
        Keylet const& loanKeylet,
        TER expected = tesSUCCESS)
    {
        env(jtx::loan::manage(fx.lender, loanKeylet.key, tfLoanDefault), jtx::Ter(expected));
        env.close();
    }

    // The Vault, LoanBroker and Loan fields a default or a recovery moves, and the broker owner's
    // USD; an absent sfRecoveryVault or sfRecoveryCover reads as 0.
    struct RecoveryState
    {
        Number assetsAvailable;
        Number assetsTotal;
        Number assetsDeployed;
        Number coverAvailable;
        Number recoveryVault;
        Number recoveryCover;
        STAmount collateral;
        STAmount lenderUsd;
    };

    // Returns the RecoveryState of the secured loan sl.
    RecoveryState
    recoveryState(jtx::Env& env, CollateralFixture const& fx, SecuredLoan const& sl)
    {
        RecoveryState state;
        auto const vault = env.le(vaultOf(env, sl.broker));
        auto const broker = env.le(sl.broker);
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(vault && broker && loan))
            return state;
        state.assetsAvailable = vault->at(sfAssetsAvailable);
        state.assetsTotal = vault->at(sfAssetsTotal);
        state.assetsDeployed = vault->at(sfAssetsDeployed);
        state.coverAvailable = broker->at(sfCoverAvailable);
        state.recoveryVault = loan->at(~sfRecoveryVault).value_or(Number{});
        state.recoveryCover = loan->at(~sfRecoveryCover).value_or(Number{});
        state.collateral = loan->at(~sfCollateralAmount).value_or(STAmount{});
        state.lenderUsd = env.balance(fx.lender, fx.usd()).value();
        return state;
    }

    // Returns whether the Loan at loanKeylet carries sfRecoveryVault or sfRecoveryCover.
    static bool
    hasRecoveryClaims(jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        return loan &&
            (loan->isFieldPresent(sfRecoveryVault) || loan->isFieldPresent(sfRecoveryCover));
    }

    // Closes the ledger past the grace period of the next payment of the Loan at loanKeylet.
    void
    closePastGrace(jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        if (BEAST_EXPECT(loan))
            closeAt(env, loan->at(sfNextPaymentDueDate) + loan->at(sfGracePeriod) + 10);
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
        withoutAsset.oracles = std::nullopt;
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
        missing.oracles->emplace_back(fx.oracleOwner.id(), 9);
        expect("Oracle does not exist", missing, tecNO_ENTRY);

        CollateralTerms withoutPair = valid;
        withoutPair.oracles->push_back(eurOracle.front());
        expect("Oracle without the pair", withoutPair, tecNO_ENTRY);

        CollateralTerms sameAsset = valid;
        sameAsset.collateralAsset = Asset{fx.usd().raw()};
        sameAsset.liquidationBonus = 0;
        expect("same-asset collateral with oracles", sameAsset, tecNO_PERMISSION);

        CollateralTerms noOracles = valid;
        noOracles.oracles->clear();
        noOracles.priceMaxAge.reset();
        expect("different asset without oracles", noOracles, tecNO_PERMISSION);

        CollateralTerms six = valid;
        for (std::uint32_t documentID = 10; documentID < 13; ++documentID)
            six.oracles->emplace_back(fx.oracleOwner.id(), documentID);
        expect("six oracles", six, temMALFORMED);

        CollateralTerms duplicate = valid;
        duplicate.oracles->push_back(oracles.front());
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
    testBrokerPriceMaxAgeZero()
    {
        testcase("LoanBrokerSet: PriceMaxAge of 0");

        using namespace jtx;

        // A quote is at most 0 seconds old only while its LastUpdateTime is ahead of the ledger.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        CollateralTerms const terms{
            .collateralAsset = Asset{xrpIssue()},
            .oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20}),
            .priceMaxAge = 0};
        auto const broker = submitCollateralBroker(env, fx.lender, vaultID, terms, temMALFORMED);
        BEAST_EXPECT(!env.le(broker));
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
            tecNO_PERMISSION);

        expect(
            "same-asset MPT with lsfMPTCanClawback",
            clawbackVault.vaultID,
            {.collateralAsset = Asset{clawbackMpt.issuanceID()}, .liquidationBonus = 0},
            tecNO_PERMISSION);

        expect(
            "same-asset with LiquidationBonus",
            vaultID,
            {.collateralAsset = Asset{fx.usd().raw()}, .liquidationBonus = 1},
            tecNO_PERMISSION);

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
            env, fx, brokerKeylet, fx.usd()(500).value(), XRP(1'000).value(), tecNO_PERMISSION);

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
        submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), std::nullopt, tecINSUFFICIENT_COLLATERAL);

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

        testcase("LoanSet XRP reserve: a fee above the reserve");
        {
            auto const borrowerSle = env.le(fx.borrower);
            if (!BEAST_EXPECT(borrowerSle))
                return;
            STAmount const highFee{
                env.current()->fees().accountReserve(borrowerSle->at(sfOwnerCount) + 1, 1) +
                XRPAmount{1}};
            auto const balance = env.balance(fx.borrower).value();
            auto jv = loan::set(fx.borrower, broker.key, principal);
            jv[sfCollateralAmount.jsonName] = aboveReserve(1).getJson(JsonOptions::Values::None);
            env(jv,
                Sig(sfCounterpartySignature, fx.lender),
                loan::kPaymentTotal(12),
                loan::kPaymentInterval(600),
                Fee(highFee),
                Ter(tecINSUFFICIENT_RESERVE));
            env.close();
            BEAST_EXPECT(env.balance(fx.borrower).value() == balance - highFee);
        }

        testcase("LoanSet XRP reserve: collateral leaves the reserve with the Loan");
        auto const collateral = aboveReserve(1);
        auto const pseudo = brokerPseudo(env, broker);
        auto const pseudoBefore = env.balance(pseudo).value();
        auto const accepted = submitCollateralLoan(env, fx, broker, principal, collateral);
        if (auto const loan = env.le(accepted); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(~sfCollateralAmount) == collateral);
        BEAST_EXPECT(env.balance(pseudo).value() == pseudoBefore + collateral);

        testcase("LoanSet XRP reserve: a sponsored fee above the reserve");
        env(pay(fx.gw, fx.borrower, XRP(10'000)));
        env.close();
        {
            auto const borrowerSle = env.le(fx.borrower);
            if (!BEAST_EXPECT(borrowerSle))
                return;
            STAmount const highFee{
                env.current()->fees().accountReserve(borrowerSle->at(sfOwnerCount) + 1, 1) +
                XRPAmount{1}};
            auto const sponsoredCollateral = aboveReserve(1);
            auto jv = loan::set(fx.borrower, broker.key, principal);
            jv[sfCollateralAmount.jsonName] =
                sponsoredCollateral.getJson(JsonOptions::Values::None);
            env(jv,
                Sig(sfCounterpartySignature, fx.lender),
                sponsor::As(fx.liquidator, spfSponsorFee),
                Sig(sfSponsorSignature, fx.liquidator),
                loan::kPaymentTotal(12),
                loan::kPaymentInterval(600),
                Fee(highFee));
            env.close();
            BEAST_EXPECT(
                env.balance(pseudo).value() == pseudoBefore + collateral + sponsoredCollateral);
        }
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
    testLiquidateDeliverMinAfterUnimpair()
    {
        testcase("LoanPay liquidate: DeliverMin against the seizure after unimpairment");

        using namespace jtx;

        // Without fixCleanup3_4_0 an impairment moves sfNextPaymentDueDate to now and the
        // unimpairment before the payment moves it back to the end of the period.
        Env env(*this, all_ - fixCleanup3_4_0);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, {}, {.gracePeriod = 60});
        env(loan::manage(fx.lender, sl.loan.key, tfLoanImpair));
        env.close();
        auto const impaired = env.le(sl.loan);
        if (!BEAST_EXPECT(impaired))
            return;
        closeAt(env, impaired->at(sfNextPaymentDueDate) + 100);

        // Past the grace period preclaim seizes for the whole settlement, about 875 XRP at 0.6
        // USD per XRP; once unimpaired the Loan is within its period and the repayment stops at
        // the 50 % LTVInitial, about 737 XRP.
        setOraclePrice(env, fx, "XRP", 6);
        auto const loanBefore = serializedEntry(env, sl.loan);
        liquidate(
            env, fx.liquidator, sl.loan, usd(1'000).value(), tecPATH_PARTIAL, XRP(800).value());
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(1'000));

        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());
        BEAST_EXPECT(collateralOf(env, sl.loan) > XRP(200).value());

        testcase("LoanPay liquidate: eligible only before unimpairment");

        // At 0.7 USD per XRP the LTV is 71 %, so only the passed grace period made the Loan
        // eligible, and the unimpairment ends it.
        Env healthyEnv(*this, all_ - fixCleanup3_4_0);
        auto const healthy =
            createSecuredLoan(healthyEnv, fx, XRP(1'000).value(), 20, {}, {.gracePeriod = 60});
        healthyEnv(loan::manage(fx.lender, healthy.loan.key, tfLoanImpair));
        healthyEnv.close();
        closeAt(healthyEnv, parentCloseTime(healthyEnv) + 100);
        setOraclePrice(healthyEnv, fx, "XRP", 7);
        auto const healthyBefore = serializedEntry(healthyEnv, healthy.loan);
        liquidate(healthyEnv, fx.liquidator, healthy.loan, usd(1'000).value(), tecNO_PERMISSION);
        BEAST_EXPECT(serializedEntry(healthyEnv, healthy.loan) == healthyBefore);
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

    void
    testLiquidateByBrokerOwner()
    {
        testcase("LoanPay liquidate: by the broker owner, its own fee payee");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        LoanTerms const loanTerms{
            .interestRate = TenthBips32{10'000},
            .lateInterestRate = TenthBips32{10'000},
            .latePaymentFee = Number{1}};
        auto const sl = createSecuredLoan(
            env, fx, XRP(1'000).value(), 20, {.managementFeeRate = 1'000}, loanTerms);
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return;
        closeAt(env, loan->at(sfNextPaymentDueDate) + loan->at(sfGracePeriod) + 100);
        setOraclePrice(env, fx, "XRP", 20);
        auto const lenderUsd = env.balance(fx.lender, usd).value();
        auto const lenderXrp = env.balance(fx.lender).value();

        // The fee goes to the liquidator itself, so it pays the Vault's credit alone and is paid
        // collateral for that.
        auto const fee = liquidate(env, fx.lender, sl.loan, usd(1'000).value());

        if (auto const after = env.le(sl.loan); BEAST_EXPECT(after))
            BEAST_EXPECT(after->at(sfPaymentRemaining) == 0);
        Number const paid = Number{lenderUsd} - Number{env.balance(fx.lender, usd).value()};
        BEAST_EXPECT(paid > Number{500});
        BEAST_EXPECT(
            env.balance(fx.lender).value() == lenderXrp - fee + seizedXrp(paid, Number{2}, 5'000));
    }

    void
    testDefaultSetOff()
    {
        testcase("LoanManage default: same-asset collateral repays the loan");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, usd(1'000).value());
        closePastGrace(env, sl.loan);
        auto const before = recoveryState(env, fx, sl);
        auto const borrowerUsd = env.balance(fx.borrower, usd).value();

        submitDefault(env, fx, sl.loan);

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(!loan->isFlag(lsfLoanDefault));
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == 0);
        }
        BEAST_EXPECT(!hasRecoveryClaims(env, sl.loan));

        // The zero-interest loan settles for its 500 USD principal; the other 500 USD returns.
        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{500});
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable);
        BEAST_EXPECT(after.lenderUsd == before.lenderUsd);
        BEAST_EXPECT(after.collateral == usd(0).value());
        BEAST_EXPECT(env.balance(fx.borrower, usd).value() == borrowerUsd + usd(500).value());
        BEAST_EXPECT(env.balance(sl.pseudo, usd).value() == usd(0).value());
    }

    void
    testMptCollateralLifecycle()
    {
        testcase("Same-asset MPT collateral: LoanSet, deposit, withdrawal and default set-off");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        fundAccounts(env, fx);
        MPTTester mpt{env, fx.gw, kMptInitNoFund};
        mpt.create({.flags = tfMPTCanTransfer});
        mpt.authorize({.account = fx.lender});
        mpt.authorize({.account = fx.borrower});
        mpt.pay(fx.gw, fx.lender, 10'000'000);
        mpt.pay(fx.gw, fx.borrower, 100'000);
        env.close();
        PrettyAsset const asset{mpt.issuanceID()};
        auto const vaultID = createVaultAndBroker(env, asset, fx.lender).vaultID;
        auto const broker = submitCollateralBroker(
            env, fx.lender, vaultID, {.collateralAsset = asset.raw(), .liquidationBonus = 0});
        auto const loan = submitCollateralLoan(env, fx, broker, Number{500}, asset(1'000).value());
        SecuredLoan const sl{.broker = broker, .loan = loan, .pseudo = brokerPseudo(env, broker)};
        BEAST_EXPECT(collateralOf(env, sl.loan) == asset(1'000).value());
        BEAST_EXPECT(env.balance(sl.pseudo, asset.raw()) == asset(1'000));
        BEAST_EXPECT(env.balance(fx.borrower, asset.raw()) == asset(99'500));

        testcase("Same-asset MPT collateral: deposit");
        env(loan::pay(fx.borrower, sl.loan.key, asset(100).value(), tfLoanCollateralDeposit));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == asset(1'100).value());
        BEAST_EXPECT(env.balance(sl.pseudo, asset.raw()) == asset(1'100));

        testcase("Same-asset MPT collateral: withdrawal");
        env(loan::pay(fx.borrower, sl.loan.key, asset(50).value(), tfLoanCollateralWithdraw));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == asset(1'050).value());
        BEAST_EXPECT(env.balance(sl.pseudo, asset.raw()) == asset(1'050));
        BEAST_EXPECT(env.balance(fx.borrower, asset.raw()) == asset(99'450));

        testcase("Same-asset MPT collateral: default set-off");
        closePastGrace(env, sl.loan);
        auto const before = recoveryState(env, fx, sl);
        submitDefault(env, fx, sl.loan);

        // The zero-interest Loan settles for its 500 principal; the other 550 return.
        if (auto const after = env.le(sl.loan); BEAST_EXPECT(after))
        {
            BEAST_EXPECT(!after->isFlag(lsfLoanDefault));
            BEAST_EXPECT(after->at(sfPaymentRemaining) == 0);
        }
        BEAST_EXPECT(!hasRecoveryClaims(env, sl.loan));
        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{500});
        BEAST_EXPECT(after.collateral == asset(0).value());
        BEAST_EXPECT(env.balance(sl.pseudo, asset.raw()) == asset(0));
        BEAST_EXPECT(env.balance(fx.borrower, asset.raw()) == asset(100'000));

        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
    }

    void
    testDefaultSetOffPartial()
    {
        testcase("LoanManage default: same-asset collateral short of the settlement");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        CollateralTerms terms = coveredTerms();
        terms.ltvInitial = 90'000;
        terms.ltvMaintenance = 95'000;
        terms.ltvLiquidation = 99'000;
        LoanTerms const loanTerms{.latePaymentFee = Number{100}};
        auto const sl = createSecuredLoan(env, fx, usd(556).value(), 20, terms, loanTerms);
        closePastGrace(env, sl.loan);
        auto const before = recoveryState(env, fx, sl);
        auto const borrowerUsd = env.balance(fx.borrower, usd).value();

        // The late payment with its 100 USD fee and the rest of the debt need 600 USD, more than
        // the 556 USD held: the loan defaults, drawing 50 USD of cover, and the collateral then
        // repays the vault's 450 USD loss, then the cover's 50 USD, and returns the other 56 USD.
        submitDefault(env, fx, sl.loan);

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->isFlag(lsfLoanDefault));
        BEAST_EXPECT(hasRecoveryClaims(env, sl.loan));
        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT(after.recoveryCover == beast::kZero);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{500});
        BEAST_EXPECT(after.assetsTotal == before.assetsTotal);
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable);
        BEAST_EXPECT(after.lenderUsd == before.lenderUsd);
        BEAST_EXPECT(after.collateral == usd(0).value());
        BEAST_EXPECT(env.balance(fx.borrower, usd).value() == borrowerUsd + usd(56).value());
    }

    void
    testDefaultSetOffAfterExpiredCall()
    {
        testcase("LoanManage default: same-asset collateral after an expired margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        CollateralTerms terms;
        terms.ltvMaintenance = 50'001;
        terms.ltvLiquidation = 50'002;
        terms.marginCallPeriod = 100;
        LoanTerms const loanTerms{.paymentInterval = 6'000, .interestRate = TenthBips32{100'000}};
        auto const sl = createSecuredLoan(env, fx, usd(1'000).value(), 20, terms, loanTerms);
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return;

        // 1,000 seconds of 100 % interest lift the 50 % loan-to-value above 50.001 %.
        closeAt(env, loan->at(sfStartDate) + 1'000);
        auto const callTime = openMarginCall(env, fx, sl.loan);
        BEAST_EXPECT(marginCallOf(env, sl.loan) == callTime);

        testcase("LoanManage default after a margin call: within the cure period");
        closeAt(env, callTime + 50);
        submitDefault(env, fx, sl.loan, tecTOO_SOON);

        testcase("LoanManage default after a margin call: cure period over");
        closeAt(env, callTime + 100);
        BEAST_EXPECT(parentCloseTime(env) < loan->at(sfNextPaymentDueDate));
        auto const before = recoveryState(env, fx, sl);
        auto const borrowerUsd = env.balance(fx.borrower, usd).value();

        submitDefault(env, fx, sl.loan);

        if (auto const repaid = env.le(sl.loan); BEAST_EXPECT(repaid))
        {
            BEAST_EXPECT(!repaid->isFlag(lsfLoanDefault));
            BEAST_EXPECT(repaid->at(sfPaymentRemaining) == 0);
        }
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
        auto const after = recoveryState(env, fx, sl);
        Number const paid = (after.assetsAvailable - before.assetsAvailable) +
            (after.coverAvailable - before.coverAvailable) +
            Number{after.lenderUsd - before.lenderUsd};
        BEAST_EXPECT(paid > Number{500});
        BEAST_EXPECT(after.collateral == usd(0).value());
        BEAST_EXPECT(
            env.balance(fx.borrower, usd).value() ==
            borrowerUsd + usd(1'000).value() - STAmount(usd.raw(), paid));
    }

    void
    testDefaultOracleCollateralWaits()
    {
        testcase("LoanManage default: fresh-priced collateral waits for the cure period");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl =
            createSecuredLoan(env, fx, XRP(1'000).value(), 20, {.marginCallPeriod = 1'000});
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return;
        std::uint32_t const graceEnd = loan->at(sfNextPaymentDueDate) + loan->at(sfGracePeriod);

        testcase("LoanManage default fresh price: past the grace period");
        closeAt(env, graceEnd + 10);
        setOraclePrice(env, fx, "XRP", 20);
        BEAST_EXPECT(parentCloseTime(env) > graceEnd);
        submitDefault(env, fx, sl.loan, tecTOO_SOON);

        testcase("LoanManage default fresh price: past the grace and cure periods");
        closeAt(env, graceEnd + 1'010);
        setOraclePrice(env, fx, "XRP", 20);
        submitDefault(env, fx, sl.loan);

        if (auto const defaulted = env.le(sl.loan); BEAST_EXPECT(defaulted))
            BEAST_EXPECT(defaulted->isFlag(lsfLoanDefault));
        auto const state = recoveryState(env, fx, sl);
        BEAST_EXPECT(state.collateral == XRP(1'000).value());
        BEAST_EXPECT(state.recoveryVault == Number{500});
        BEAST_EXPECT(state.recoveryCover == beast::kZero);
        BEAST_EXPECT(hasRecoveryClaims(env, sl.loan));
    }

    void
    testDefaultOracleCollateralStale()
    {
        struct Version
        {
            std::string name;
            FeatureBitset features;
            VaultVersion version;
        };
        std::vector<Version> const versions{
            {.name = "Legacy", .features = all_, .version = VaultVersion::Legacy},
            // Without VaultContinuousAccrual the vault keeps cash-basis accounting, so its
            // exposure is the Loan's sfPrincipalOutstanding.
            {.name = "CashBasis",
             .features = (all_ | featureLendingProtocolV1_1) - featureLendingProtocolV1_2 -
                 featureVaultContinuousAccrual,
             .version = VaultVersion::CashBasis}};
        for (auto const& v : versions)
        {
            testcase("LoanManage default: stale-priced collateral stays on the loan, " + v.name);

            using namespace jtx;

            Env env(*this, v.features);
            CollateralFixture const fx;
            LoanTerms const loanTerms{.interestRate = TenthBips32{10'000}};
            auto const sl =
                createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms(), loanTerms);
            auto const loan = env.le(sl.loan);
            if (auto const vault = env.le(vaultOf(env, sl.broker)); BEAST_EXPECT(vault && loan))
                BEAST_EXPECT(getVaultVersion(vault) == v.version);
            if (!loan)
                return;
            Number const exposure = v.version == VaultVersion::Legacy
                ? loan->at(sfTotalValueOutstanding) - loan->at(sfManagementFeeOutstanding)
                : Number{loan->at(sfPrincipalOutstanding)};
            auto const before = recoveryState(env, fx, sl);

            // Past the grace period every Oracle quote is older than PriceMaxAge.
            defaultSecuredLoan(env, fx, sl.loan);

            auto const after = recoveryState(env, fx, sl);
            Number const covered = before.coverAvailable - after.coverAvailable;
            BEAST_EXPECT(covered > beast::kZero);
            BEAST_EXPECT(after.recoveryCover == covered);
            BEAST_EXPECT(after.recoveryVault == exposure - covered);
            BEAST_EXPECT(after.recoveryVault > beast::kZero);
            BEAST_EXPECT(after.collateral == XRP(1'000).value());
            BEAST_EXPECT(after.lenderUsd == before.lenderUsd);
        }
    }

    void
    testDefaultOracleCollateralFixedPrecision()
    {
        testcase("LoanManage default: collateral on a FixedPrecision vault");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2);
        CollateralFixture const fx;
        LoanTerms const loanTerms{.interestRate = TenthBips32{10'000}};
        auto const sl =
            createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms(), loanTerms);
        auto const loan = env.le(sl.loan);
        if (auto const vault = env.le(vaultOf(env, sl.broker)); BEAST_EXPECT(vault && loan))
            BEAST_EXPECT(getVaultVersion(vault) == VaultVersion::FixedPrecision);
        if (!loan)
            return;
        Number const principal = loan->at(sfPrincipalOutstanding);
        auto const before = recoveryState(env, fx, sl);

        defaultSecuredLoan(env, fx, sl.loan);

        auto const after = recoveryState(env, fx, sl);
        Number const covered = before.coverAvailable - after.coverAvailable;
        BEAST_EXPECT(covered > beast::kZero);
        BEAST_EXPECT(after.recoveryCover == covered);
        BEAST_EXPECT(after.recoveryVault == principal - covered);
        BEAST_EXPECT(after.collateral == XRP(1'000).value());
    }

    void
    testDefaultCoverCoversAll()
    {
        testcase("LoanManage default: cover absorbs the whole default");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        CollateralTerms terms;
        terms.coverRateMinimum = 100'000;
        terms.coverRateLiquidation = 100'000;
        terms.coverDeposit = Number{1'000};
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, terms);
        auto const before = recoveryState(env, fx, sl);

        defaultSecuredLoan(env, fx, sl.loan);

        auto const defaulted = recoveryState(env, fx, sl);
        BEAST_EXPECT(defaulted.recoveryVault == beast::kZero);
        BEAST_EXPECT(defaulted.recoveryCover == Number{500});
        BEAST_EXPECT(defaulted.coverAvailable == before.coverAvailable - Number{500});
        BEAST_EXPECT(defaulted.collateral == XRP(1'000).value());

        testcase("LoanManage default cover covers all: recovery repays the cover");
        setOraclePrice(env, fx, "XRP", 20);
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());
        auto const recovered = recoveryState(env, fx, sl);
        BEAST_EXPECT(recovered.recoveryCover == beast::kZero);
        BEAST_EXPECT(recovered.coverAvailable == before.coverAvailable);
        BEAST_EXPECT(recovered.assetsAvailable == defaulted.assetsAvailable);
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(500));
    }

    void
    testDefaultZeroCollateral()
    {
        testcase("LoanManage default: liquidation used up the collateral");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);

        testcase("LoanManage default zero collateral: collateral held, before the due date");
        submitDefault(env, fx, sl.loan, tecTOO_SOON);

        // 1,000 XRP at 0.4 USD per XRP is worth less than the 500 USD debt; all of it is seized.
        testcase("LoanManage default zero collateral: no collateral, before the due date");
        setOraclePrice(env, fx, "XRP", 4);
        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value());
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(0).value());
        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) > beast::kZero);
            BEAST_EXPECT(parentCloseTime(env) < loan->at(sfNextPaymentDueDate));
        }

        submitDefault(env, fx, sl.loan);

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->isFlag(lsfLoanDefault));
        BEAST_EXPECT(!hasRecoveryClaims(env, sl.loan));
    }

    void
    testRecoveryPreclaim()
    {
        testcase("LoanPay recovery: a defaulted loan with claims");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);

        testcase("LoanPay recovery preclaim: payment by the borrower");
        env(loan::pay(fx.borrower, sl.loan.key, usd(100).value()), Ter(tecKILLED));
        env.close();

        testcase("LoanPay recovery preclaim: liquidation");
        liquidate(env, fx.liquidator, sl.loan, usd(100).value());
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(900));
        BEAST_EXPECT(collateralOf(env, sl.loan) < XRP(1'000).value());
    }

    void
    testRecoveryVaultFirst()
    {
        testcase("LoanPay recovery: repayment below the vault's claim");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        BEAST_EXPECT(before.recoveryVault == Number{450});
        BEAST_EXPECT(before.recoveryCover == Number{50});
        auto const liquidatorXrp = env.balance(fx.liquidator).value();
        STAmount const seized = seizedXrp(Number{300}, Number{2}, 5'000);

        auto const fee = liquidate(env, fx.liquidator, sl.loan, usd(300).value());

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{300});
        BEAST_EXPECT(after.assetsTotal == before.assetsTotal + Number{300});
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable);
        BEAST_EXPECT(after.recoveryVault == Number{150});
        BEAST_EXPECT(after.recoveryCover == Number{50});
        BEAST_EXPECT(after.collateral == XRP(1'000).value() - seized);
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(700));
        BEAST_EXPECT(env.balance(fx.liquidator).value() == liquidatorXrp - fee + seized);
    }

    void
    testRecoveryThenCover()
    {
        testcase("LoanPay recovery: repayment above the vault's claim");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        auto const pseudoUsd = env.balance(sl.pseudo, usd).value();

        liquidate(env, fx.liquidator, sl.loan, usd(480).value());

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{450});
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable + Number{30});
        BEAST_EXPECT(env.balance(sl.pseudo, usd).value() == pseudoUsd + usd(30).value());
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT(after.recoveryCover == Number{20});
        BEAST_EXPECT(
            after.collateral == XRP(1'000).value() - seizedXrp(Number{480}, Number{2}, 5'000));
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(520));
    }

    void
    testRecoverySurplus()
    {
        testcase("LoanPay recovery: both claims repaid, surplus to the borrower");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        auto const borrowerXrp = env.balance(fx.borrower).value();
        STAmount const seized = seizedXrp(Number{500}, Number{2}, 5'000);

        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{450});
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable + Number{50});
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT(after.recoveryCover == beast::kZero);
        BEAST_EXPECT(after.collateral == XRP(0).value());
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(500));
        BEAST_EXPECT(env.balance(fx.borrower).value() == borrowerXrp + XRP(1'000).value() - seized);
    }

    void
    testRecoverySurplusFrozen()
    {
        testcase("LoanPay recovery: the borrower cannot receive the surplus");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const eur = fx.eur();
        auto const sl = createSecuredLoan(env, fx, eur(1'000).value(), 10, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        env(trust(fx.gw, eur(0), fx.borrower, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        setOraclePrice(env, fx, "EUR", 10);
        auto const liquidatorEur = env.balance(fx.liquidator, eur).value();

        // 500 USD of claims at 1 USD per EUR with the 5 % bonus seize 525 EUR.
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());
        auto const state = recoveryState(env, fx, sl);
        BEAST_EXPECT(state.recoveryVault == beast::kZero);
        BEAST_EXPECT(state.recoveryCover == beast::kZero);
        BEAST_EXPECT(state.collateral == eur(475).value());
        BEAST_EXPECT(env.balance(fx.liquidator, eur).value() == liquidatorEur + eur(525).value());

        testcase("LoanPay recovery surplus frozen: LoanDelete while frozen");
        env(loan::del(fx.borrower, sl.loan.key), Ter(tecNO_PERMISSION));
        env.close();
        BEAST_EXPECT(env.le(sl.loan));

        testcase("LoanPay recovery surplus frozen: LoanDelete returns the surplus");
        env(trust(fx.gw, eur(0), fx.borrower, tfClearFreeze | tfClearDeepFreeze));
        env.close();
        auto const borrowerEur = env.balance(fx.borrower, eur).value();
        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
        BEAST_EXPECT(env.balance(fx.borrower, eur).value() == borrowerEur + eur(475).value());
        BEAST_EXPECT(env.balance(sl.pseudo, eur).value() == eur(0).value());
    }

    void
    testRecoveryStale()
    {
        testcase("LoanPay recovery: stale price");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        auto const loanBefore = serializedEntry(env, sl.loan);

        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), tecSTALE_PRICE);
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(env.balance(fx.liquidator, fx.usd()) == fx.usd()(1'000));
    }

    void
    testRecoveryCollateralCap()
    {
        testcase("LoanPay recovery: collateral worth less than the claims");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);

        // 1,000 XRP at 0.4 USD per XRP, with the 5 % bonus, repays 400 / 1.05 USD of the vault's
        // 450 USD claim.
        setOraclePrice(env, fx, "XRP", 4);
        Number const repay = roundToAsset(
            usd.raw(),
            Number{400} * Number{100'000} / Number{105'000},
            loanScaleOf(env, sl.loan),
            Number::RoundingMode::Upward);
        auto const before = recoveryState(env, fx, sl);

        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.collateral == XRP(0).value());
        BEAST_EXPECT(after.recoveryVault == Number{450} - repay);
        BEAST_EXPECT(after.recoveryCover == Number{50});
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + repay);
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() ==
            usd(1'000).value() - STAmount(usd.raw(), repay));

        testcase("LoanPay recovery collateral cap: LoanDelete with claims and no collateral");
        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
    }

    void
    testRecoveryFixedPrecisionVault()
    {
        testcase("LoanPay recovery: FixedPrecision vault");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        if (auto const vault = env.le(vaultOf(env, sl.broker)); BEAST_EXPECT(vault))
            BEAST_EXPECT(getVaultVersion(vault) == VaultVersion::FixedPrecision);
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        BEAST_EXPECT(before.recoveryVault == Number{450});

        liquidate(env, fx.liquidator, sl.loan, fx.usd()(300).value());

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{300});
        BEAST_EXPECT(after.assetsTotal == before.assetsTotal + Number{300});
        BEAST_EXPECT(after.assetsDeployed == before.assetsDeployed);
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable);
        BEAST_EXPECT(after.recoveryVault == Number{150});
    }

    void
    testRecoveryOwnerNeverPaid()
    {
        testcase("LoanPay recovery: the broker owner receives nothing");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        CollateralTerms terms = coveredTerms();
        terms.managementFeeRate = 1'000;
        LoanTerms const loanTerms{.interestRate = TenthBips32{10'000}};
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, terms, loanTerms);
        auto const lenderUsd = env.balance(fx.lender, usd).value();

        defaultSecuredLoan(env, fx, sl.loan);
        BEAST_EXPECT(env.balance(fx.lender, usd).value() == lenderUsd);

        setOraclePrice(env, fx, "XRP", 20);
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());
        auto const state = recoveryState(env, fx, sl);
        BEAST_EXPECT(state.recoveryVault == beast::kZero);
        BEAST_EXPECT(state.recoveryCover == beast::kZero);
        BEAST_EXPECT(state.collateral == XRP(0).value());
        BEAST_EXPECT(env.balance(fx.lender, usd).value() == lenderUsd);
    }

    void
    testLoanDeleteDefaultedWithCollateral()
    {
        testcase("LoanDelete: defaulted loan with collateral and claims");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);

        env(loan::del(fx.borrower, sl.loan.key), Ter(tecHAS_OBLIGATIONS));
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());

        testcase("LoanDelete defaulted: after the recovery");
        setOraclePrice(env, fx, "XRP", 20);
        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value());
        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
    }

    void
    testFinalPaymentReturnsCollateral()
    {
        testcase("LoanPay: the final payment returns the collateral");

        using namespace jtx;

        {
            Env env(*this, all_);
            CollateralFixture const fx;
            auto const eur = fx.eur();
            auto const sl = createSecuredLoan(env, fx, eur(1'000).value(), 10);
            auto const borrowerEur = env.balance(fx.borrower, eur).value();

            repaySecuredLoan(env, fx, sl.loan);

            BEAST_EXPECT(collateralOf(env, sl.loan) == eur(0).value());
            BEAST_EXPECT(env.balance(fx.borrower, eur).value() == borrowerEur + eur(1'000).value());
            BEAST_EXPECT(env.balance(sl.pseudo, eur).value() == eur(0).value());
        }

        testcase("LoanPay final payment: regular payment, collateral in the vault asset");
        {
            Env env(*this, all_);
            CollateralFixture const fx;
            auto const usd = fx.usd();
            auto const sl =
                createSecuredLoan(env, fx, usd(1'000).value(), 20, {}, {.paymentTotal = 1});
            auto const borrowerUsd = env.balance(fx.borrower, usd).value();

            env(loan::pay(fx.borrower, sl.loan.key, usd(500).value()));
            env.close();

            if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
                BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(collateralOf(env, sl.loan) == usd(0).value());
            BEAST_EXPECT(env.balance(fx.borrower, usd).value() == borrowerUsd + usd(500).value());
            BEAST_EXPECT(env.balance(sl.pseudo, usd).value() == usd(0).value());
        }
    }

    void
    testFinalPaymentFrozenCollateral()
    {
        testcase("LoanPay: the final payment succeeds when the collateral cannot return");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const sl = createSecuredLoan(env, fx, eur(1'000).value(), 10);
        env(trust(fx.gw, eur(0), fx.borrower, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        auto const borrowerEur = env.balance(fx.borrower, eur).value();

        repaySecuredLoan(env, fx, sl.loan);

        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(1'000).value());
        BEAST_EXPECT(env.balance(fx.borrower, eur).value() == borrowerEur);
        BEAST_EXPECT(env.balance(sl.pseudo, eur).value() == eur(1'000).value());
    }

    void
    testLoanDeleteReturnsCollateral()
    {
        testcase("LoanDelete: a repaid loan returns its collateral");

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
        env.close();
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(1'000).value());
        auto const borrowerEur = env.balance(fx.borrower, eur).value();

        env(loan::del(fx.borrower, sl.loan.key));
        env.close();

        BEAST_EXPECT(!env.le(sl.loan));
        BEAST_EXPECT(env.balance(fx.borrower, eur).value() == borrowerEur + eur(1'000).value());
        BEAST_EXPECT(env.balance(sl.pseudo, eur).value() == eur(0).value());
    }

    void
    testLoanDeleteFrozenCollateral()
    {
        testcase("LoanDelete: a repaid loan whose collateral cannot return");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const sl = createSecuredLoan(env, fx, eur(1'000).value(), 10);
        env(trust(fx.gw, eur(0), fx.borrower, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        repaySecuredLoan(env, fx, sl.loan);
        auto const borrowerEur = env.balance(fx.borrower, eur).value();

        env(loan::del(fx.borrower, sl.loan.key), Ter(tecNO_PERMISSION));
        env.close();

        BEAST_EXPECT(env.le(sl.loan));
        BEAST_EXPECT(collateralOf(env, sl.loan) == eur(1'000).value());
        BEAST_EXPECT(env.balance(fx.borrower, eur).value() == borrowerEur);
        BEAST_EXPECT(env.balance(sl.pseudo, eur).value() == eur(1'000).value());
    }

    void
    testLatePaymentBelowLateDue()
    {
        testcase("LoanPay: late payment below the late payment due");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl =
            createSecuredLoan(env, fx, XRP(1'000).value(), 20, {}, {.latePaymentFee = Number{10}});
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(loan))
            return;
        closeAt(env, loan->at(sfNextPaymentDueDate) + 100);
        auto const loanBefore = serializedEntry(env, sl.loan);

        // The late payment of the interest-free 500 USD loan over 12 payments is 41.67 USD plus
        // the 10 USD late fee.
        env(loan::pay(fx.borrower, sl.loan.key, usd(45).value(), tfLoanLatePayment),
            Ter(tecINSUFFICIENT_PAYMENT));
        env.close();
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
    }

    void
    testLoanSetCollateralNoRipple()
    {
        testcase("LoanSet: collateral line rippling disabled on both sides");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const broker = createEurBroker(env, fx);
        auto const pseudo = brokerPseudo(env, broker);

        // The issuer can disable rippling on its side of a line only while the line holds nothing.
        env(pay(fx.borrower, fx.gw, eur(100'000)));
        env(trust(fx.gw, eur(0), pseudo, tfSetNoRipple));
        env(trust(fx.gw, eur(0), fx.borrower, tfSetNoRipple));
        env.close();
        env(pay(fx.gw, fx.borrower, eur(1'000)));
        env.close();

        auto const loanKeylet = submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), eur(1'000).value(), terNO_RIPPLE);
        BEAST_EXPECT(!env.le(loanKeylet));
        BEAST_EXPECT(env.balance(fx.borrower, eur) == eur(1'000));
        BEAST_EXPECT(env.balance(pseudo, eur) == eur(0));
    }

    void
    testLoanBrokerDeleteCrossAssetCollateral()
    {
        testcase("LoanBrokerDelete: collateral asset other than the vault asset");

        using namespace jtx;

        CollateralFixture const fx;
        auto const expectDeleted = [&](Env& env, Keylet const& broker, Account const& pseudo) {
            env(loan_broker::del(fx.lender, broker.key));
            env.close();
            BEAST_EXPECT(!env.le(broker));
            BEAST_EXPECT(!env.le(keylet::account(pseudo.id())));
            BEAST_EXPECT(!env.le(keylet::trustLine(pseudo.id(), fx.eur().raw().get<Issue>())));
        };

        {
            Env env(*this, all_);
            auto const broker = createEurBroker(env, fx);
            auto const pseudo = brokerPseudo(env, broker);
            BEAST_EXPECT(env.le(keylet::trustLine(pseudo.id(), fx.eur().raw().get<Issue>())));
            expectDeleted(env, broker, pseudo);
        }

        testcase("LoanBrokerDelete: collateral returned by a repaid Loan");

        {
            Env env(*this, all_);
            auto const sl = createSecuredLoan(env, fx, fx.eur()(1'000).value(), 10);
            repaySecuredLoan(env, fx, sl.loan);
            env(loan::del(fx.borrower, sl.loan.key));
            env.close();
            BEAST_EXPECT(!env.le(sl.loan));
            expectDeleted(env, sl.broker, sl.pseudo);
        }

        // XRP collateral is integral and leaves no residue to settle.
        testcase("LoanBrokerDelete: XRP collateral returned by a repaid Loan");

        Env env(*this, all_);
        auto const sl = createSecuredLoan(env, fx);
        repaySecuredLoan(env, fx, sl.loan);
        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
        env(loan_broker::del(fx.lender, sl.broker.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.broker));
        BEAST_EXPECT(!env.le(keylet::account(sl.pseudo.id())));
    }

    void
    testLoanBrokerDeleteCollateralDust()
    {
        using namespace jtx;

        // 90,000 EUR posted after 1,000.000000000006 or 1,000.000000000004 EUR takes the
        // pseudo-account's line to its 10^-11 EUR digit, and the large Loan records the line's
        // change rounded down, so returning both leaves dust held on the line whichever way the
        // line rounds.
        auto const run = [this](std::int64_t smallMantissa) {
            Env env(*this, all_);
            CollateralFixture const fx;
            auto const eur = fx.eur();
            auto const usd = fx.usd();
            auto const broker = createEurBroker(env, fx);
            auto const pseudo = brokerPseudo(env, broker);
            auto const small = submitCollateralLoan(
                env, fx, broker, usd(500).value(), STAmount{eur.raw(), Number{smallMantissa, -12}});
            auto const large =
                submitCollateralLoan(env, fx, broker, usd(500).value(), eur(90'000).value());
            repaySecuredLoan(env, fx, large);
            repaySecuredLoan(env, fx, small);
            for (auto const& loan : {large, small})
            {
                env(loan::del(fx.borrower, loan.key));
                env.close();
            }
            auto const lineKeylet = keylet::trustLine(pseudo.id(), eur.raw().get<Issue>());
            if (auto const line = env.le(lineKeylet); BEAST_EXPECT(line))
            {
                STAmount balance = line->getFieldAmount(sfBalance);
                if (pseudo.id() > fx.gw.id())
                    balance.negate();
                BEAST_EXPECT(balance.signum() == 1);
            }

            env(loan_broker::del(fx.lender, broker.key));
            env.close();
            BEAST_EXPECT(!env.le(broker));
            BEAST_EXPECT(!env.le(keylet::account(pseudo.id())));
            BEAST_EXPECT(!env.le(lineKeylet));
        };

        testcase("LoanBrokerDelete: collateral line rounding up leaves dust held");
        run(1'000'000'000'000'006);
        testcase("LoanBrokerDelete: collateral line rounding down leaves dust held");
        run(1'000'000'000'000'004);
    }

    void
    testSameAssetIouCollateralDust()
    {
        using namespace jtx;

        // USD collateral shares the pseudo-account's line with 1,000 USD of cover. 90,000 USD
        // posted after 1,000.000000000006 or 1,000.000000000004 USD takes the line to its 10^-11
        // USD digit, and the large Loan records the line's change rounded down, so returning both
        // leaves the line above the cover whichever way the line rounds.
        auto const run = [this](std::int64_t smallMantissa) {
            Env env(*this, all_);
            CollateralFixture const fx;
            auto const usd = fx.usd();
            auto const sl = createSecuredLoan(
                env,
                fx,
                STAmount{usd.raw(), Number{smallMantissa, -12}},
                20,
                {.coverDeposit = Number{1'000}});
            auto const large =
                submitCollateralLoan(env, fx, sl.broker, usd(500).value(), usd(90'000).value());
            repaySecuredLoan(env, fx, large);
            repaySecuredLoan(env, fx, sl.loan);
            for (auto const& loan : {large, sl.loan})
            {
                env(loan::del(fx.borrower, loan.key));
                env.close();
                BEAST_EXPECT(!env.le(loan));
            }

            auto const brokerSle = env.le(sl.broker);
            if (!BEAST_EXPECT(brokerSle))
                return;
            STAmount const cover{usd.raw(), brokerSle->at(sfCoverAvailable)};
            BEAST_EXPECT(cover == usd(1'000).value());
            BEAST_EXPECT(env.balance(sl.pseudo, usd).value() > cover);

            env(loan_broker::coverWithdraw(fx.lender, sl.broker.key, cover));
            env.close();
            if (auto const after = env.le(sl.broker); BEAST_EXPECT(after))
                BEAST_EXPECT(Number{after->at(sfCoverAvailable)} == Number{});

            auto const lineKeylet = keylet::trustLine(sl.pseudo.id(), usd.raw().get<Issue>());
            env(loan_broker::del(fx.lender, sl.broker.key));
            env.close();
            BEAST_EXPECT(!env.le(sl.broker));
            BEAST_EXPECT(!env.le(keylet::account(sl.pseudo.id())));
            BEAST_EXPECT(!env.le(lineKeylet));
        };

        testcase("Same-asset IOU collateral: line rounding up leaves dust above the cover");
        run(1'000'000'000'000'006);
        testcase("Same-asset IOU collateral: line rounding down leaves dust above the cover");
        run(1'000'000'000'000'004);
    }

    void
    testLoanSetCollateralBelowLineDigit()
    {
        testcase("LoanSet: collateral below the last digit of the pseudo-account's line");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl =
            createSecuredLoan(env, fx, usd(90'000).value(), 20, {.coverDeposit = Number{1'000}});
        submitCollateralLoan(
            env,
            fx,
            sl.broker,
            usd(500).value(),
            STAmount{usd.raw(), Number{4, -12}},
            tecPRECISION_LOSS);
    }

    // The sfCoverAvailable of the broker of sl and the USD its pseudo-account holds.
    std::pair<Number, Number>
    coverAndLine(jtx::Env& env, CollateralFixture const& fx, SecuredLoan const& sl)
    {
        auto const broker = env.le(sl.broker);
        if (!BEAST_EXPECT(broker))
            return {Number{}, Number{}};
        return {broker->at(sfCoverAvailable), env.balance(sl.pseudo, fx.usd()).value()};
    }

    // Whether the USD line of the pseudo-account of sl holds at least its cover and the
    // collateral of loans.
    bool
    lineHoldsRecords(
        jtx::Env& env,
        CollateralFixture const& fx,
        SecuredLoan const& sl,
        std::vector<Keylet> const& loans)
    {
        auto const [cover, line] = coverAndLine(env, fx, sl);
        Number recorded = cover;
        for (auto const& loan : loans)
            recorded += Number{collateralOf(env, loan).value_or(STAmount{})};
        return line >= recorded;
    }

    // Gives the borrower collateral USD more and posts it on a 500 USD loan from the broker of sl,
    // taking the pseudo-account's USD line's last digit to 10^exponent USD; returns that Loan's
    // keylet.
    Keylet
    postLargeCollateral(
        jtx::Env& env,
        CollateralFixture const& fx,
        SecuredLoan const& sl,
        std::int64_t collateral = 10'000'000,
        int exponent = -8)
    {
        auto const usd = fx.usd();
        env(jtx::trust(fx.borrower, usd(100'000'000'000)));
        env(jtx::pay(fx.gw, fx.borrower, usd(collateral)));
        env.close();
        auto const loan =
            submitCollateralLoan(env, fx, sl.broker, usd(500).value(), usd(collateral).value());
        BEAST_EXPECT(env.balance(sl.pseudo, usd).value().exponent() == exponent);
        return loan;
    }

    void
    testCoverDepositSharedLineDigit()
    {
        testcase("LoanBrokerCoverDeposit: cover sharing a line with collateral moves exactly");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl =
            createSecuredLoan(env, fx, usd(90'000).value(), 20, {.coverDeposit = Number{1'000}});
        auto const [cover, line] = coverAndLine(env, fx, sl);
        BEAST_EXPECT(env.balance(sl.pseudo, usd).value().exponent() == -11);

        // 4 × 10^-12 USD is below the line's last digit; 1.4 × 10^-11 USD moves one digit.
        env(loan_broker::coverDeposit(
                fx.lender, sl.broker.key, STAmount{usd.raw(), Number{4, -12}}),
            Ter(tecPRECISION_LOSS));
        env.close();
        BEAST_EXPECT(coverAndLine(env, fx, sl) == std::pair(cover, line));
        env(loan_broker::coverDeposit(
            fx.lender, sl.broker.key, STAmount{usd.raw(), Number{14, -12}}));
        env.close();
        BEAST_EXPECT(
            coverAndLine(env, fx, sl) == std::pair(cover + Number{1, -11}, line + Number{1, -11}));
    }

    void
    testCoverWithdrawSharedLineDigit()
    {
        testcase("LoanBrokerCoverWithdraw: cover sharing a line with collateral moves exactly");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl =
            createSecuredLoan(env, fx, usd(90'000).value(), 20, {.coverDeposit = Number{1'000}});
        auto const [cover, line] = coverAndLine(env, fx, sl);

        // 6 × 10^-12 USD is below the line's last digit; 1.6 × 10^-11 USD moves one digit.
        env(loan_broker::coverWithdraw(
                fx.lender, sl.broker.key, STAmount{usd.raw(), Number{6, -12}}),
            Ter(tecPRECISION_LOSS));
        env.close();
        BEAST_EXPECT(coverAndLine(env, fx, sl) == std::pair(cover, line));
        env(loan_broker::coverWithdraw(
            fx.lender, sl.broker.key, STAmount{usd.raw(), Number{16, -12}}));
        env.close();
        BEAST_EXPECT(
            coverAndLine(env, fx, sl) == std::pair(cover - Number{1, -11}, line - Number{1, -11}));
    }

    void
    testFeeToCoverSharedLine()
    {
        testcase("LoanPay: a fee to cover sharing a line with collateral moves exactly");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl =
            createSecuredLoan(env, fx, usd(90'000).value(), 20, {.coverDeposit = Number{1'000}});
        auto const large = postLargeCollateral(env, fx, sl);

        // With the broker owner deep frozen a 0.123456781 USD service fee goes to the cover, finer
        // than the line's last digit.
        auto const feeLoan = submitCollateralLoan(
            env,
            fx,
            sl.broker,
            usd(500).value(),
            usd(1'000).value(),
            tesSUCCESS,
            {.serviceFee = Number{123'456'781, -9}});
        env(trust(fx.gw, usd(0), fx.lender, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        auto const [cover, line] = coverAndLine(env, fx, sl);
        env(loan::pay(fx.borrower, feeLoan.key, usd(100).value()));
        env.close();
        auto const [coverAfter, lineAfter] = coverAndLine(env, fx, sl);
        BEAST_EXPECT(coverAfter > cover);
        BEAST_EXPECT(coverAfter - cover <= lineAfter - line);
        BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {sl.loan, large, feeLoan}));
    }

    void
    testDefaultDrawdownSharedLine()
    {
        using namespace jtx;

        // A loan of principal puts DebtTotal's 10 % minimum cover, the drawdown, finer than the
        // line's last digit; its 556 USD of collateral is short of the late payment with its 100
        // USD fee, so the loan defaults, draws the cover, and the collateral then repays both
        // claims. The Borrower is deep frozen, so the surplus stays on the Loan.
        auto const run = [this](
                             FeatureBitset features,
                             std::int64_t largeCollateral,
                             int lineExponent,
                             Number const& principal) {
            Env env(*this, features);
            CollateralFixture const fx;
            auto const usd = fx.usd();
            CollateralTerms terms = coveredTerms();
            terms.coverDeposit = Number{1'000};
            terms.ltvInitial = 90'000;
            terms.ltvMaintenance = 95'000;
            terms.ltvLiquidation = 99'000;
            auto const sl = createSecuredLoan(env, fx, usd(90'000).value(), 20, terms);
            auto const large = postLargeCollateral(env, fx, sl, largeCollateral, lineExponent);
            LoanTerms const loanTerms{.latePaymentFee = Number{100}};
            auto const shortLoan = submitCollateralLoan(
                env, fx, sl.broker, principal, usd(556).value(), tesSUCCESS, loanTerms);
            closePastGrace(env, shortLoan);
            env(trust(fx.gw, usd(0), fx.borrower, tfSetFreeze | tfSetDeepFreeze));
            env.close();
            submitDefault(env, fx, shortLoan);
            if (auto const loan = env.le(shortLoan); BEAST_EXPECT(loan))
            {
                BEAST_EXPECT(loan->isFlag(lsfLoanDefault));
                BEAST_EXPECT(loanRecoveryClaims(loan) == beast::kZero);
                BEAST_EXPECT(*collateralOf(env, shortLoan) > usd(0).value());
            }
            BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {sl.loan, large, shortLoan}));
        };

        testcase("LoanManage default: a Legacy vault's cover drawdown on a line with collateral");
        run(all_, 10'000'000, -8, Number{500'123'456'789, -9});
        testcase(
            "LoanManage default: a FixedPrecision vault's cover drawdown on a line with "
            "collateral");
        run(all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2,
            10'000'000'000,
            -5,
            Number{500'123'470, -6});
    }

    void
    testCoverDepositSeventeenthDigit()
    {
        using namespace jtx;

        // The cover's sum with a deposit needs a 17th digit; the cover rounds it down, never above
        // what the shared line gained.
        auto const run =
            [this](Number const& cover, STAmount const& collateral, STAmount const& deposit) {
                Env env(*this, all_);
                CollateralFixture const fx;
                // A loan-to-value of up to 90 % lets 700 USD of collateral secure the 500 USD loan.
                auto const sl = createSecuredLoan(
                    env,
                    fx,
                    collateral,
                    20,
                    {.ltvInitial = 90'000,
                     .ltvMaintenance = 95'000,
                     .ltvLiquidation = 99'000,
                     .coverDeposit = cover});
                auto const [coverBefore, lineBefore] = coverAndLine(env, fx, sl);
                env(loan_broker::coverDeposit(fx.lender, sl.broker.key, deposit));
                env.close();
                auto const [coverAfter, lineAfter] = coverAndLine(env, fx, sl);
                BEAST_EXPECT(coverAfter > coverBefore);
                BEAST_EXPECT(coverAfter - coverBefore <= lineAfter - lineBefore);
                BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {sl.loan}));
            };

        auto const usd = CollateralFixture{}.usd();
        testcase("LoanBrokerCoverDeposit: 1.4e-11 USD onto 999.9999999999996 USD of cover");
        run(Number{9'999'999'999'999'996, -13},
            usd(81'000).value(),
            STAmount{usd.raw(), Number{14, -12}});
        testcase("LoanBrokerCoverDeposit: 90,000 USD onto 300.000000000001 USD of cover");
        run(Number{3'000'000'000'000'010, -13},
            STAmount{usd.raw(), Number{7'000'000'000'000'030, -13}},
            usd(90'000).value());
    }

    void
    testDefaultSetOffFeeToCover()
    {
        testcase("LoanManage default: a set-off's fee to cover sharing a line with collateral");

        using namespace jtx;

        // With the broker owner deep frozen, the late payment's 10 USD fee that the full set-off
        // pays from the collateral goes to the cover on the same line.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl =
            createSecuredLoan(env, fx, usd(1'000).value(), 20, {}, {.latePaymentFee = Number{10}});
        closePastGrace(env, sl.loan);
        env(trust(fx.gw, usd(0), fx.lender, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        auto const [cover, line] = coverAndLine(env, fx, sl);
        submitDefault(env, fx, sl.loan);
        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(!loan->isFlag(lsfLoanDefault));
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
        }
        BEAST_EXPECT(coverAndLine(env, fx, sl).first == cover + Number{10});
        BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {sl.loan}));
    }

    void
    testReturnBelowLineDigit()
    {
        testcase("LoanDelete: collateral below the last digit of the pseudo-account's line");

        using namespace jtx;

        // 1,000.000000000004 EUR posted before 90,000 EUR keeps its last digit on the Loan while
        // the line's last digit becomes 10^-11 EUR. A frozen Borrower keeps the collateral on the
        // repaid Loan, withdraws 1,000 EUR, and LoanDelete returns the 4 × 10^-12 EUR left, which
        // the line cannot move: the Loan forgives it to the line.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const usd = fx.usd();
        auto const broker = createEurBroker(env, fx);
        auto const pseudo = brokerPseudo(env, broker);
        auto const small = submitCollateralLoan(
            env,
            fx,
            broker,
            usd(500).value(),
            STAmount{eur.raw(), Number{1'000'000'000'000'004, -12}});
        auto const large =
            submitCollateralLoan(env, fx, broker, usd(500).value(), eur(90'000).value());
        env(trust(fx.gw, eur(0), fx.borrower, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        repaySecuredLoan(env, fx, small);
        env(trust(fx.gw, eur(0), fx.borrower, tfClearFreeze | tfClearDeepFreeze));
        env.close();
        env(loan::pay(fx.borrower, small.key, eur(1'000).value(), tfLoanCollateralWithdraw));
        env.close();
        BEAST_EXPECT(collateralOf(env, small) == STAmount(eur.raw(), Number{4, -12}));

        auto const line = env.balance(pseudo, eur).value();
        env(loan::del(fx.borrower, small.key));
        env.close();
        BEAST_EXPECT(!env.le(small));
        BEAST_EXPECT(env.balance(pseudo, eur).value() == line);
        BEAST_EXPECT(line >= collateralOf(env, large).value_or(STAmount{eur.raw(), Number{1, 10}}));
    }

    void
    testRecoveryCoverRoundsLegacy()
    {
        testcase("LoanPay recovery: a Legacy cover credit finer than the cover's last digit");

        using namespace jtx;

        // 100,000,000 USD of cover puts its last digit at 10^-7 USD. A recovery of
        // 480.123456789 USD repays the 450 USD vault claim and 30.123456789 USD of the 50 USD cover
        // claim, finer than that digit, so the cover claim stays positive.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        env(pay(fx.gw, fx.lender, usd(100'000'000)));
        env(loan_broker::coverDeposit(fx.lender, sl.broker.key, usd(100'000'000)));
        env.close();
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        BEAST_EXPECT(before.recoveryVault == Number{450});
        BEAST_EXPECT(before.recoveryCover == Number{50});

        liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), Number{480'123'456'789, -9}});

        // The claim falls by the 30.123456789 USD repaid; the cover rises by that rounded down to
        // its last digit.
        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT((after.recoveryCover == Number{19'876'543'211, -9}));
        BEAST_EXPECT((after.coverAvailable - before.coverAvailable == Number{301'234'567, -7}));
    }

    void
    testCoverDepositWholeLiquidXrp()
    {
        testcase(
            "LoanBrokerCoverDeposit: an XRP owner's whole liquid balance with a fee above its "
            "reserve");

        using namespace jtx;

        // Preclaim compares the deposit with the owner's balance less its reserve before the fee;
        // the send compares it with the balance after the fee, so a fee above the reserve leaves
        // too little for it, which the open ledger reports as telFAILED_PROCESSING.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const broker = createCollateralVault(env, fx, CollateralFixture::xrp());
        auto const owner = env.le(keylet::account(fx.lender));
        auto const brokerKeylet = keylet::loanBroker(broker.brokerID);
        auto const brokerBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(owner && brokerBefore))
            return;
        Number const cover = brokerBefore->at(sfCoverAvailable);
        XRPAmount const liquid = xrpLiquid(*env.current(), fx.lender.id(), 0, env.journal);
        XRPAmount const reserve = owner->getFieldAmount(sfBalance).xrp() - liquid;
        env(loan_broker::coverDeposit(fx.lender, broker.brokerID, STAmount{liquid}),
            Fee(reserve + drops(1)),
            Ter(telFAILED_PROCESSING));
        env.close();
        if (auto const brokerSle = env.le(brokerKeylet); BEAST_EXPECT(brokerSle))
            BEAST_EXPECT(Number{brokerSle->at(sfCoverAvailable)} == cover);
    }

    void
    testRecoveryCoverClaimCrossesMagnitude()
    {
        using namespace jtx;

        // 59 USD of cover less the 50 USD drawdown leaves 9 USD; a deposit of 10^-15 USD gives it a
        // 16th digit. A recovery repaying the 450 USD vault claim and 1 or 1.5 USD of the 50 USD
        // cover claim carries the cover past 10, where that digit no longer fits: the claim falls
        // exactly, and the cover by that rounded down to its 16 digits.
        auto const run =
            [this](Number const& repay, Number const& claimAfter, Number const& coverAfter) {
                Env env(*this, all_);
                CollateralFixture const fx;
                auto const usd = fx.usd();
                CollateralTerms terms = coveredTerms();
                terms.coverDeposit = Number{59};
                auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, terms);
                defaultSecuredLoan(env, fx, sl.loan);
                env(loan_broker::coverDeposit(
                    fx.lender, sl.broker.key, STAmount{usd.raw(), Number{1, -15}}));
                env.close();
                setOraclePrice(env, fx, "XRP", 20);
                auto const before = recoveryState(env, fx, sl);
                BEAST_EXPECT((before.coverAvailable == Number{9'000'000'000'000'001, -15}));
                BEAST_EXPECT(before.recoveryVault == Number{450});
                BEAST_EXPECT(before.recoveryCover == Number{50});

                liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), repay});

                auto const after = recoveryState(env, fx, sl);
                BEAST_EXPECT(after.recoveryVault == beast::kZero);
                BEAST_EXPECT(after.recoveryCover == claimAfter);
                BEAST_EXPECT(after.coverAvailable == coverAfter);
                BEAST_EXPECT(
                    env.balance(sl.pseudo, usd).value() == STAmount(usd.raw(), coverAfter));
            };

        testcase("LoanPay recovery: a Legacy cover credit carrying the cover to 10");
        run(Number{451}, Number{49}, Number{10});
        testcase("LoanPay recovery: a Legacy cover credit carrying the cover past 10");
        run(Number{4'515, -1}, Number{485, -1}, Number{105, -1});
    }

    void
    testRecoveryVaultClaimFineDigitLegacy()
    {
        testcase(
            "LoanPay recovery: a Legacy vault claim with a fine digit falls past its magnitude");

        using namespace jtx;

        // A second loan of 400.000000003 USD defaults with a 90.000000001 USD drawdown, leaving a
        // 310.000000002 USD vault claim; a recovery of 300 USD takes it to 10.000000002 USD.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        auto const fine = submitCollateralLoan(
            env, fx, sl.broker, Number{400'000'000'003, -9}, XRP(1'000).value());
        defaultSecuredLoan(env, fx, fine);
        setOraclePrice(env, fx, "XRP", 20);
        SecuredLoan const fineLoan{.broker = sl.broker, .loan = fine, .pseudo = sl.pseudo};
        auto const before = recoveryState(env, fx, fineLoan);
        BEAST_EXPECT((before.recoveryVault == Number{310'000'000'002, -9}));

        liquidate(env, fx.liquidator, fine, usd(300).value());

        auto const after = recoveryState(env, fx, fineLoan);
        BEAST_EXPECT((after.recoveryVault == Number{10'000'000'002, -9}));
        BEAST_EXPECT(
            after.assetsAvailable - before.assetsAvailable ==
            before.recoveryVault - after.recoveryVault);
    }

    void
    testRecoveryBothClaimsFixedPrecisionExact()
    {
        testcase("LoanPay recovery: a FixedPrecision credit to the cover equals its claim's fall");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);

        liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), Number{480'123'456, -6}});

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT(after.recoveryCover > beast::kZero);
        BEAST_EXPECT(
            after.coverAvailable - before.coverAvailable ==
            before.recoveryCover - after.recoveryCover);
    }

    // A Legacy vault whose AssetsAvailable carries a 10^-9 USD digit below 10^7 USD and a defaulted
    // 9,000,000 USD loan on 9,500,000 XRP with no cover, its vault claim 9,000,000 USD; the 500 USD
    // deposit after the default puts AssetsAvailable at 1,000,0xx.666666666 USD, so a recovery
    // credit of about 9,000,000 USD carries it past 10^7 USD, where that digit no longer fits.
    struct VaultCrossing
    {
        SecuredLoan big;
        RecoveryState before;
    };

    VaultCrossing
    setUpVaultCrossing(jtx::Env& env, CollateralFixture const& fx)
    {
        using namespace jtx;

        auto const usd = fx.usd();
        LoanTerms loanTerms;
        loanTerms.paymentTotal = 3;
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, {}, loanTerms);
        Vault const vault{env};
        auto const vaultKeylet = vaultOf(env, sl.broker);
        env(pay(fx.gw, fx.lender, usd(20'000'000)));
        env(pay(fx.gw, fx.liquidator, usd(20'000'000)));
        env.close();
        env(loan::pay(fx.borrower, sl.loan.key, usd(170).value()));
        env.close();
        env(vault.deposit(
            {.depositor = fx.lender, .id = vaultKeylet.key, .amount = usd(9'000'000).value()}));
        env.close();
        auto const big =
            submitCollateralLoan(env, fx, sl.broker, Number{9'000'000}, XRP(9'500'000).value());
        defaultSecuredLoan(env, fx, big);
        setOraclePrice(env, fx, "XRP", 20);
        env(vault.deposit(
            {.depositor = fx.lender, .id = vaultKeylet.key, .amount = usd(500).value()}));
        env.close();
        SecuredLoan const bigLoan{.broker = sl.broker, .loan = big, .pseudo = sl.pseudo};
        return {.big = bigLoan, .before = recoveryState(env, fx, bigLoan)};
    }

    void
    testRecoveryVaultAvailableCrossesLegacy()
    {
        using namespace jtx;

        // The claim falls by the repayment; AssetsAvailable rises by that rounded down to its 16
        // digits, at most one unit of its last digit less.
        auto const run = [this](Number const& repay, Number const& claimAfter) {
            Env env(*this, all_);
            CollateralFixture const fx;
            auto const [big, before] = setUpVaultCrossing(env, fx);
            BEAST_EXPECT(before.recoveryVault == Number{9'000'000});
            BEAST_EXPECT(before.assetsAvailable < Number{10'000'000});

            liquidate(env, fx.liquidator, big.loan, STAmount{fx.usd().raw(), repay});

            auto const after = recoveryState(env, fx, big);
            BEAST_EXPECT(after.assetsAvailable > Number{10'000'000});
            BEAST_EXPECT(after.recoveryVault == claimAfter);
            Number const credit = after.assetsAvailable - before.assetsAvailable;
            Number const fall = before.recoveryVault - after.recoveryVault;
            BEAST_EXPECT(credit <= fall);
            BEAST_EXPECT((fall - credit < Number{1, -8}));
        };

        testcase("LoanPay recovery: a Legacy vault credit carrying AssetsAvailable past 10^7");
        run(Number{9'000'000}, Number{});
        testcase("LoanPay recovery: a Legacy vault credit past 10^7 with the claim left owed");
        run(Number{8'999'999}, Number{1});
    }

    void
    testRecoveryVaultCreditTwoSendsLegacy()
    {
        using namespace jtx;

        // A 20,000,000 USD loan on a vault grown by 20,000,000 USD defaults, leaving AssetsTotal
        // near 10^6 USD; a late instalment on a loan of paymentTotal payments then gives
        // AssetsAvailable a 10^-9 USD digit, and a recovery past 2 × 10^7 USD needs a 17th digit
        // to reach the sum. With that digit at 4 the first send lands a unit short of the sum and
        // at 5 half a unit short, which rounds to the even neighbour; a second send of the unit
        // left lands on it.
        auto const run =
            [this](std::uint32_t paymentTotal, Number const& repay, Number const& claimAfter) {
                Env env(*this, all_);
                CollateralFixture const fx;
                auto const usd = fx.usd();
                LoanTerms loanTerms;
                loanTerms.paymentTotal = paymentTotal;
                auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 200, {}, loanTerms);
                Vault const vault{env};
                auto const vaultKeylet = vaultOf(env, sl.broker);
                env(pay(fx.gw, fx.lender, usd(30'000'000)));
                env(pay(fx.gw, fx.liquidator, usd(30'000'000)));
                env.close();
                env(vault.deposit(
                    {.depositor = fx.lender,
                     .id = vaultKeylet.key,
                     .amount = usd(20'000'000).value()}));
                env.close();
                auto const big = submitCollateralLoan(
                    env, fx, sl.broker, Number{20'000'000}, XRP(2'500'000).value());
                defaultSecuredLoan(env, fx, big);
                setOraclePrice(env, fx, "XRP", 200);
                env(loan::pay(fx.borrower, sl.loan.key, usd(400).value(), tfLoanLatePayment));
                env.close();
                SecuredLoan const bigLoan{.broker = sl.broker, .loan = big, .pseudo = sl.pseudo};
                auto const before = recoveryState(env, fx, bigLoan);
                BEAST_EXPECT(before.assetsAvailable < Number{1'000'000});

                liquidate(env, fx.liquidator, big, STAmount{usd.raw(), repay});

                auto const after = recoveryState(env, fx, bigLoan);
                BEAST_EXPECT(after.recoveryVault == claimAfter);
                Number const credit = after.assetsAvailable - before.assetsAvailable;
                Number const fall = before.recoveryVault - after.recoveryVault;
                BEAST_EXPECT(credit <= fall);
                BEAST_EXPECT((fall - credit < Number{1, -8}));
                BEAST_EXPECT(
                    env.balance(vaultPseudo(env, sl.broker), usd).value() ==
                    STAmount(usd.raw(), after.assetsAvailable));
            };

        testcase("LoanPay recovery: a Legacy vault credit landing a unit short of the sum");
        run(11, Number{20'000'000}, Number{});
        testcase("LoanPay recovery: a Legacy vault credit landing half a unit short of the sum");
        run(9, Number{20'000'000}, Number{});
        testcase("LoanPay recovery: half a unit short of the sum with the claim left owed");
        run(9, Number{19'999'999}, Number{1});
    }

    void
    testDefaultSetOffFeeToCoverCrossing()
    {
        testcase("LoanManage default: a set-off's fee carrying the cover past a power of ten");

        using namespace jtx;

        // 9.999999999999999 USD of cover plus the late payment's 10 USD fee needs a 17th digit. The
        // fee stays on the line the cover shares with the collateral, and the Loan's collateral
        // records the cover's actual rise. The line takes 1,000 USD posted onto that cover only to
        // its last digit, so 1,001 USD keeps the loan within its initial loan-to-value.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(
            env,
            fx,
            usd(1'001).value(),
            20,
            {.coverDeposit = Number{9'999'999'999'999'999, -15}},
            {.latePaymentFee = Number{10}});
        closePastGrace(env, sl.loan);
        env(trust(fx.gw, usd(0), fx.lender, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        auto const [cover, line] = coverAndLine(env, fx, sl);
        BEAST_EXPECT(cover < Number{10});
        submitDefault(env, fx, sl.loan);
        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(coverAndLine(env, fx, sl).first > Number{19});
        BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {sl.loan}));
    }

    void
    testCoverDepositCrossesPowerOfTen()
    {
        using namespace jtx;

        // 99,999,999,999,999.99 USD of cover and 899,999,999,999,999.8 USD of collateral put the
        // shared line at 999,999,999,999,999.8 USD; a deposit of 1,000,000,000,000,001 USD carries
        // it past 10^15, where its last digit is 1 USD. The line rounds up past what is sent, and
        // the cover or the Loan records the gain rounded down to its own last digit.
        auto const run = [this](std::uint32_t flag) {
            Env env(*this, all_);
            CollateralFixture const fx;
            auto const usd = fx.usd();
            auto const vaultID = createCollateralVault(env, fx, usd).vaultID;
            env(trust(fx.lender, usd(9'000'000'000'000'000)));
            env(trust(fx.borrower, usd(9'000'000'000'000'000)));
            env(pay(fx.gw, fx.lender, STAmount{usd.raw(), Number{12, 14}}));
            env(pay(fx.gw, fx.borrower, STAmount{usd.raw(), Number{2, 15}}));
            env.close();
            CollateralTerms terms;
            terms.collateralAsset = usd.raw();
            terms.liquidationBonus = 0;
            terms.ltvInitial = 90'000;
            terms.ltvMaintenance = 95'000;
            terms.ltvLiquidation = 99'000;
            auto const broker = submitCollateralBroker(env, fx.lender, vaultID, terms);
            env(loan_broker::coverDeposit(
                fx.lender, broker.key, STAmount{usd.raw(), Number{9'999'999'999'999'999, -2}}));
            env.close();
            auto const loan = submitCollateralLoan(
                env,
                fx,
                broker,
                usd(500).value(),
                STAmount{usd.raw(), Number{8'999'999'999'999'999, -1}});
            SecuredLoan const sl{
                .broker = broker, .loan = loan, .pseudo = brokerPseudo(env, broker)};
            BEAST_EXPECT((coverAndLine(env, fx, sl).second == Number{9'999'999'999'999'998, -1}));

            STAmount const deposit{usd.raw(), Number{1'000'000'000'000'001, 0}};
            if (flag == 0)
            {
                env(loan_broker::coverDeposit(fx.lender, broker.key, deposit));
            }
            else
            {
                env(loan::pay(fx.borrower, loan.key, deposit, flag));
            }
            env.close();
            BEAST_EXPECT((coverAndLine(env, fx, sl).second > Number{1, 15}));
            BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {loan}));
        };

        testcase("LoanBrokerCoverDeposit: a shared line carried past a power of ten");
        run(0);
        testcase("LoanPay collateral deposit: a shared line carried past a power of ten");
        run(tfLoanCollateralDeposit);
    }

    void
    testRecoveryXrpVault()
    {
        testcase("LoanPay recovery: an XRP vault's integral credits");

        using namespace jtx;

        // EUR collateral priced at 2 XRP on an XRP vault; the recovery repays both claims in drops,
        // which the Vault and the cover store exactly.
        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, CollateralFixture::xrp()).vaultID;
        CollateralTerms terms = coveredTerms();
        terms.collateralAsset = Asset{fx.eur().raw()};
        terms.oracles = createOracles(env, fx.oracleOwner, "EUR", "XRP", {20, 20, 20});
        terms.priceMaxAge = 300;
        auto const broker = submitCollateralBroker(env, fx.lender, vaultID, terms);
        env(loan_broker::coverDeposit(fx.lender, broker.key, XRP(100)));
        env.close();
        auto const loan =
            submitCollateralLoan(env, fx, broker, Number{500'000'000}, fx.eur()(1'000).value());
        defaultSecuredLoan(env, fx, loan);
        setOraclePrice(env, fx, "EUR", 20, 1, "XRP");
        auto const before = env.le(loan);
        if (!BEAST_EXPECT(before))
            return;
        Number const claims = loanRecoveryClaims(before);
        BEAST_EXPECT(claims > beast::kZero);

        liquidate(env, fx.liquidator, loan, XRP(480).value());

        auto const after = env.le(loan);
        if (BEAST_EXPECT(after))
            BEAST_EXPECT(loanRecoveryClaims(after) == claims - Number{480'000'000});
    }

    void
    testCollateralDustDriftAttack()
    {
        using namespace jtx;

        // A victim's 90,000 USD and an attacker's 1,100 USD of collateral share the
        // pseudo-account's USD line with 1,000 USD of cover, so the line's last digit is 10^-11
        // USD. The attacker cycles deposits and withdrawals finer than that digit, each of which
        // the line rounds.
        auto const run = [this](bool repay) {
            Env env(*this, all_);
            CollateralFixture const fx;
            auto const usd = fx.usd();
            auto const sl = createSecuredLoan(
                env, fx, usd(90'000).value(), 20, {.coverDeposit = Number{1'000}});
            auto const attacker =
                submitCollateralLoan(env, fx, sl.broker, usd(500).value(), usd(1'100).value());
            auto const line = [&] { return env.balance(sl.pseudo, usd).value(); };
            BEAST_EXPECT(line().exponent() == -11);

            // Each move is below the line's last digit, so none moves anything.
            auto const move = [&](std::int64_t mantissa, std::uint32_t flag) {
                env(loan::pay(
                        fx.borrower,
                        attacker.key,
                        STAmount{usd.raw(), Number{mantissa, -12}},
                        flag),
                    Ter(tecPRECISION_LOSS));
            };
            for (int cycle = 0; cycle < 202; ++cycle)
            {
                move(4, tfLoanCollateralDeposit);
                move(6, tfLoanCollateralWithdraw);
                move(2, tfLoanCollateralDeposit);
                if (cycle % 40 == 39)
                    env.close();
            }
            env.close();

            // The line holds at least the cover and both Loans' collateral.
            auto const brokerSle = env.le(sl.broker);
            auto const victimCollateral = collateralOf(env, sl.loan);
            auto const attackerCollateral = collateralOf(env, attacker);
            if (!BEAST_EXPECT(brokerSle && victimCollateral && attackerCollateral))
                return;
            BEAST_EXPECT(
                Number{line()} >= Number{brokerSle->at(sfCoverAvailable)} +
                    Number{*victimCollateral} + Number{*attackerCollateral});

            repaySecuredLoan(env, fx, attacker);
            if (repay)
            {
                env(loan::pay(fx.borrower, sl.loan.key, usd(1'000).value(), tfLoanFullPayment));
                env.close();
            }
            else
            {
                closeAt(env, parentCloseTime(env) + 1'000'000);
                submitDefault(env, fx, sl.loan);
            }
            if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            {
                BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
                BEAST_EXPECT(*collateralOf(env, sl.loan) == usd(0).value());
            }

            for (auto const& loan : {attacker, sl.loan})
            {
                env(loan::del(fx.borrower, loan.key));
                env.close();
                BEAST_EXPECT(!env.le(loan));
            }
            auto const lineKeylet = keylet::trustLine(sl.pseudo.id(), usd.raw().get<Issue>());
            env(loan_broker::del(fx.lender, sl.broker.key));
            env.close();
            BEAST_EXPECT(!env.le(sl.broker));
            BEAST_EXPECT(!env.le(keylet::account(sl.pseudo.id())));
            BEAST_EXPECT(!env.le(lineKeylet));
        };

        testcase("Collateral dust drift: the victim repays after the attack");
        run(true);
        testcase("Collateral dust drift: the owner defaults the victim after the attack");
        run(false);
    }

    void
    testLoanSetCollateralWithoutLine()
    {
        testcase("LoanSet: borrower without a collateral line");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const broker = createEurBroker(env, fx);
        env(pay(fx.borrower, fx.gw, env.balance(fx.borrower, eur)));
        env(trust(fx.borrower, eur(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(fx.borrower.id(), eur.raw().get<Issue>())));

        auto const loanKeylet = submitCollateralLoan(
            env, fx, broker, fx.usd()(500).value(), eur(1'000).value(), tecNO_LINE);
        BEAST_EXPECT(!env.le(loanKeylet));
    }

    void
    testLiquidateCollateralNoRipple()
    {
        testcase("LoanPay liquidate: collateral line rippling disabled on both sides");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const eur = fx.eur();
        auto const broker = createEurBroker(env, fx);
        auto const pseudo = brokerPseudo(env, broker);

        // Rippling stays enabled on the issuer's side of the borrower's line, so the collateral
        // posts; the liquidator's line then holds nothing when its side is disabled.
        env(trust(fx.gw, eur(0), pseudo, tfSetNoRipple));
        env.close();
        auto const loanKeylet =
            submitCollateralLoan(env, fx, broker, fx.usd()(500).value(), eur(1'000).value());
        BEAST_EXPECT(collateralOf(env, loanKeylet) == eur(1'000).value());
        env(pay(fx.liquidator, fx.gw, eur(1'000)));
        env(trust(fx.gw, eur(0), fx.liquidator, tfSetNoRipple));
        env.close();

        // 500 USD against 1,000 EUR at 0.6 USD per EUR is a loan-to-value of 83.3 %.
        setOraclePrice(env, fx, "EUR", 6);
        liquidate(env, fx.liquidator, loanKeylet, fx.usd()(1'000).value(), terNO_RIPPLE);
        BEAST_EXPECT(collateralOf(env, loanKeylet) == eur(1'000).value());
        BEAST_EXPECT(env.balance(fx.liquidator, fx.usd()) == fx.usd()(1'000));
    }

    void
    testLiquidateZeroPrice()
    {
        testcase("LoanPay liquidate: Oracles quoting 0");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        auto const loanBefore = serializedEntry(env, sl.loan);

        // A quote of 0 is no quote, so no Oracle prices the collateral.
        setOraclePrice(env, fx, "XRP", 0);
        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), tecSTALE_PRICE);
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(env.balance(fx.liquidator, fx.usd()) == fx.usd()(1'000));
    }

    void
    testLiquidateUnrepresentableSeizure()
    {
        testcase("LoanPay liquidate: a seizure no XRP amount can hold");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        std::int32_t const loanScale = loanScaleOf(env, sl.loan);
        auto const liquidatorXrp = env.balance(fx.liquidator).value();

        // At 10^-20 USD per XRP, 500 USD seizes more drops than XRP holds, so all 1,000 XRP are
        // seized and the repayment is their 10^-17 USD / 1.05 rounded up to the loan scale: one
        // unit of it.
        BEAST_EXPECT(loanScale > -17);
        Number const repay{1, loanScale};
        setOraclePrice(env, fx, "XRP", 1, 20);
        auto const fee = liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{500} - repay);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(0).value());
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() ==
            usd(1'000).value() - STAmount(usd.raw(), repay));
        BEAST_EXPECT(
            env.balance(fx.liquidator).value() == liquidatorXrp - fee + XRP(1'000).value());
    }

    void
    testLiquidateSeizesNothing()
    {
        testcase("LoanPay liquidate: a repayment worth less than one drop");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        auto const liquidatorXrp = env.balance(fx.liquidator).value();

        // 5 × 10^-7 USD with the 5 % bonus is 0.875 drops at 0.6 USD per XRP, rounded down to 0.
        Number const repay{5, -7};
        auto const fee = liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), repay});

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{500} - repay);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() ==
            usd(1'000).value() - STAmount(usd.raw(), repay));
        BEAST_EXPECT(env.balance(fx.liquidator).value() == liquidatorXrp - fee);
    }

    void
    testLiquidateRecoveredLoan()
    {
        testcase("LoanPay liquidate: defaulted loan whose claims are repaid");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());
        auto const recovered = recoveryState(env, fx, sl);
        BEAST_EXPECT(recovered.recoveryVault == beast::kZero);
        BEAST_EXPECT(recovered.recoveryCover == beast::kZero);

        liquidate(env, fx.liquidator, sl.loan, usd(100).value(), tecKILLED);
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(500));
    }

    // Deposits 10^12 USD of the lender into the Vault of the broker at brokerKeylet, which
    // coarsens the Vault's live scale to -3.
    void
    depositTrillion(jtx::Env& env, CollateralFixture const& fx, Keylet const& brokerKeylet)
    {
        using namespace jtx;

        auto const usd = fx.usd();
        env(trust(fx.lender, usd(10'000'000'000'000)));
        env(pay(fx.gw, fx.lender, usd(1'000'000'000'000)));
        env.close();
        Vault const vault{env};
        auto const vaultKeylet = vaultOf(env, brokerKeylet);
        env(vault.deposit(
            {.depositor = fx.lender, .id = vaultKeylet.key, .amount = usd(1'000'000'000'000)}));
        env.close();
        if (auto const vaultSle = env.le(vaultKeylet); BEAST_EXPECT(vaultSle))
            BEAST_EXPECT(getVaultScale(vaultSle) == -3);
    }

    void
    testPayNoPrincipalWithPaymentsRemaining()
    {
        testcase("LoanPay: no principal left with payments remaining");

        using namespace jtx;

        // Before fixCleanup3_2_0 a payment rounds the principal target to nearest, so an
        // integer-scale Loan can be left with no principal and payments remaining. A Debug build
        // asserts in doPayment on that payment, so the Loan is written directly.
        Env env(*this, all_ - fixCleanup3_2_0);
        LoanFixture const fx;
        auto const [broker, loanKeylet] = createFixture(env, fx);
        bool const ok = env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal) {
            auto const loanSle = view.read(loanKeylet);
            if (!loanSle)
                return false;
            auto const loan = std::make_shared<SLE>(*loanSle);
            loan->at(sfPrincipalOutstanding) = Number{};
            view.rawReplace(loan);
            return true;
        });
        if (!BEAST_EXPECT(ok))
            return;
        auto const loanBefore = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanBefore))
            return;
        BEAST_EXPECT(loanBefore->at(sfPrincipalOutstanding) == beast::kZero);
        BEAST_EXPECT(loanBefore->at(sfPaymentRemaining) == 12);

        env(loan::pay(fx.borrower, loanKeylet.key, fx.asset(100).value()), Ter(tecKILLED));
        BEAST_EXPECT(serializedEntry(env, loanKeylet) == loanBefore->getSerializer().peekData());
    }

    void
    testRecoveryCrossesBothClaimsCoarseScale()
    {
        testcase("LoanPay recovery: both claims at a coarse vault scale");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        LoanTerms const loanTerms{.interestRate = TenthBips32{12'345}};
        auto const sl =
            createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms(), loanTerms);
        defaultSecuredLoan(env, fx, sl.loan);
        depositTrillion(env, fx, sl.broker);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        BEAST_EXPECT(before.recoveryVault > beast::kZero && before.recoveryCover > beast::kZero);
        auto const liquidatorUsd = env.balance(fx.liquidator, usd).value();

        // The repayment covers the vault's claim and half the cover's; the vault is credited its
        // claim rounded down at the vault's scale of -3, the cover the rest.
        Number const repay = roundToAsset(
            usd.raw(),
            before.recoveryVault + before.recoveryCover / 2,
            loanScaleOf(env, sl.loan),
            Number::RoundingMode::TowardsZero);
        Number const vaultCredit =
            roundToAsset(usd.raw(), before.recoveryVault, -3, Number::RoundingMode::Downward);
        Number const coverCredit = repay - before.recoveryVault;
        BEAST_EXPECT(vaultCredit < before.recoveryVault);
        liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), repay});

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + vaultCredit);
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable + coverCredit);
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT(after.recoveryCover == before.recoveryCover - coverCredit);
        BEAST_EXPECT(
            after.collateral ==
            XRP(1'000).value() - seizedXrp(vaultCredit + coverCredit, Number{2}, 5'000));
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() ==
            liquidatorUsd - STAmount(usd.raw(), vaultCredit + coverCredit));
    }

    void
    testRecoveryDeliverMinAfterRounding()
    {
        testcase("LoanPay recovery: DeliverMin above the seizure of the rounded credit");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        depositTrillion(env, fx, sl.broker);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);

        // Preclaim prices DeliverMin against the seizure of the repayment; doApply refuses it
        // against the seizure of the Vault credit, rounded down at the Vault's scale of -3.
        Number const repay{3'000'001'234, -7};
        BEAST_EXPECT(repay < before.recoveryVault);
        liquidate(
            env,
            fx.liquidator,
            sl.loan,
            STAmount{usd.raw(), repay},
            tecPATH_PARTIAL,
            seizedXrp(repay, Number{2}, 5'000));
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
        liquidate(
            env,
            fx.liquidator,
            sl.loan,
            STAmount{usd.raw(), repay},
            tesSUCCESS,
            seizedXrp(Number{300}, Number{2}, 5'000));
        BEAST_EXPECT(
            collateralOf(env, sl.loan) ==
            XRP(1'000).value() - seizedXrp(Number{300}, Number{2}, 5'000));
    }

    void
    testRecoveryCrossesBothClaimsFixedPrecision()
    {
        testcase("LoanPay recovery: both claims on a FixedPrecision vault at its open limit");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        // A closed-ended Vault takes deposits only before its first Loan, so the Vault deposit
        // and the cover come first, each 8 × 10^9 USD of the 9 × 10^9 open limit at scale -6.
        fundAccounts(env, fx);
        env(trust(fx.lender, usd(100'000'000'000)));
        env(pay(fx.gw, fx.lender, usd(17'000'000'000)));
        env.close();
        BrokerParameters params;
        params.vaultDeposit = Number{8'000'000'000};
        auto const vaultID = createVaultAndBroker(env, usd, fx.lender, params).vaultID;
        CollateralTerms terms = coveredTerms();
        terms.collateralAsset = xrpIssue();
        terms.oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20});
        terms.priceMaxAge = 300;
        auto const broker = submitCollateralBroker(env, fx.lender, vaultID, terms);
        env(loan_broker::coverDeposit(fx.lender, broker.key, usd(8'000'000'000)));
        env.close();
        // Cover past the open limit is refused, so CoverAvailable never reaches a coarser scale.
        env(loan_broker::coverDeposit(fx.lender, broker.key, usd(1'000'000'001)),
            Ter(tecLIMIT_EXCEEDED));
        env.close();
        auto const loan = submitCollateralLoan(
            env,
            fx,
            broker,
            usd(500).value(),
            XRP(1'000).value(),
            tesSUCCESS,
            {.interestRate = TenthBips32{12'345}});
        SecuredLoan const sl{.broker = broker, .loan = loan, .pseudo = brokerPseudo(env, broker)};
        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        BEAST_EXPECT(before.recoveryVault == Number{450} && before.recoveryCover == Number{50});
        // The inflow checks keep AssetsTotal and CoverAvailable on the base scale, which is the
        // Loan's, so a repayment at the loan scale is credited without rounding.
        if (auto const vault = env.le(vaultOf(env, sl.broker)); BEAST_EXPECT(vault))
        {
            BEAST_EXPECT(getVaultVersion(vault) == VaultVersion::FixedPrecision);
            BEAST_EXPECT(getVaultScale(vault) == -6 && getVaultBaseScale(vault) == -6);
        }
        BEAST_EXPECT(loanScaleOf(env, sl.loan) == -6);
        auto const liquidatorUsd = env.balance(fx.liquidator, usd).value();

        // 460.1234569999 USD is truncated to 460.123456 at the loan scale: 450 to the vault,
        // 10.123456 to the cover.
        Number const repay{460'123'456, -6};
        liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), Number{4'601'234'569'999, -10}});

        Number const coverCredit{10'123'456, -6};
        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + Number{450});
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable + coverCredit);
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT(after.recoveryCover == Number{50} - coverCredit);
        BEAST_EXPECT(after.collateral == XRP(1'000).value() - seizedXrp(repay, Number{2}, 5'000));
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() == liquidatorUsd - STAmount(usd.raw(), repay));
    }

    void
    testRecoveryCoarseCoverGrid()
    {
        testcase("LoanPay recovery: both claims with the cover past the open limit");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        fundAccounts(env, fx);
        env(trust(fx.lender, usd(100'000'000'000)));
        env(trust(fx.borrower, usd(100'000'000'000)));
        env(pay(fx.gw, fx.lender, usd(17'000'000'000)));
        env(pay(fx.gw, fx.borrower, usd(2'000'000'000)));
        env.close();
        BrokerParameters params;
        params.vaultDeposit = Number{1'000'000'000};
        auto const vaultID = createVaultAndBroker(env, usd, fx.lender, params).vaultID;
        CollateralTerms terms = coveredTerms();
        terms.collateralAsset = xrpIssue();
        terms.oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20});
        terms.priceMaxAge = 300;
        auto const broker = submitCollateralBroker(env, fx.lender, vaultID, terms);
        env(loan_broker::coverDeposit(fx.lender, broker.key, usd(8'500'000'000)));
        env.close();

        auto const loan = submitCollateralLoan(
            env,
            fx,
            broker,
            usd(500).value(),
            XRP(1'000).value(),
            tesSUCCESS,
            {.interestRate = TenthBips32{12'345}});
        SecuredLoan const sl{.broker = broker, .loan = loan, .pseudo = brokerPseudo(env, broker)};

        // A Loan's 1.6 × 10^9 USD service fee goes into the cover while the broker owner is deep
        // frozen, carrying it past 10^16 units at the base scale of -6.
        auto const feeLoan = submitCollateralLoan(
            env,
            fx,
            broker,
            usd(1'000).value(),
            XRP(2'000).value(),
            tesSUCCESS,
            {.paymentTotal = 1, .serviceFee = Number{1'600'000'000}});
        env(trust(fx.gw, usd(0), fx.lender, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        env(loan::pay(fx.borrower, feeLoan.key, usd(1'600'001'000).value()));
        env.close();
        if (auto const loanSle = env.le(feeLoan); BEAST_EXPECT(loanSle))
            BEAST_EXPECT(loanSle->at(sfPaymentRemaining) == 0);
        auto const vault = env.le(vaultOf(env, sl.broker));
        auto const brokerSle = env.le(sl.broker);
        if (!BEAST_EXPECT(vault && brokerSle))
            return;
        BEAST_EXPECT(getVaultBaseScale(vault) == -6);
        BEAST_EXPECT(Number{brokerSle->at(sfCoverAvailable)} > Number(1, 10));

        defaultSecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const before = recoveryState(env, fx, sl);
        BEAST_EXPECT(before.recoveryVault > beast::kZero && before.recoveryCover > beast::kZero);
        BEAST_EXPECT(loanScaleOf(env, sl.loan) == -6);

        // The cover is credited its share rounded down at its grid of -5, so the liquidator pays
        // and is paid for that credit.
        Number const coverRaw{5'123'456, -6};
        Number const coverCredit{512'345, -5};
        Number const repay = before.recoveryVault + coverRaw;
        auto const liquidatorUsd = env.balance(fx.liquidator, usd).value();
        liquidate(env, fx.liquidator, sl.loan, STAmount{usd.raw(), repay});

        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.assetsAvailable == before.assetsAvailable + before.recoveryVault);
        BEAST_EXPECT(after.coverAvailable == before.coverAvailable + coverCredit);
        BEAST_EXPECT(after.recoveryVault == beast::kZero);
        BEAST_EXPECT(after.recoveryCover == before.recoveryCover - coverCredit);
        Number const credited = before.recoveryVault + coverCredit;
        BEAST_EXPECT(
            after.collateral == XRP(1'000).value() - seizedXrp(credited, Number{2}, 5'000));
        BEAST_EXPECT(
            env.balance(fx.liquidator, usd).value() ==
            liquidatorUsd - STAmount(usd.raw(), credited));
    }

    void
    testLiquidateCoarseVaultScale()
    {
        testcase("LoanPay liquidate: vault scale coarser than the loan scale");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        BEAST_EXPECT(loanScaleOf(env, sl.loan) == -9);
        depositTrillion(env, fx, sl.broker);

        // The repayment at the loan scale reaches the Vault rounded down to its scale of -3, and
        // the liquidator is paid for that credit.
        setOraclePrice(env, fx, "XRP", 6);
        Number const price{6, -1};
        Number const repay = repayToInitial(usd.raw(), price, -9);
        STAmount const seized = seizedXrp(
            roundToAsset(usd.raw(), repay, -3, Number::RoundingMode::Downward), price, 5'000);
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{500} - repay);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value() - seized);

        testcase("LoanPay recovery: vault scale coarser than the loan scale");

        Env recoveryEnv(*this, all_);
        auto const defaulted =
            createSecuredLoan(recoveryEnv, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(recoveryEnv, fx, defaulted.loan);
        depositTrillion(recoveryEnv, fx, defaulted.broker);
        setOraclePrice(recoveryEnv, fx, "XRP", 20);
        Number const recoveryRepay{3'000'001'234, -7};
        STAmount const recoverySeized = seizedXrp(Number{300}, Number{2}, 5'000);
        liquidate(recoveryEnv, fx.liquidator, defaulted.loan, STAmount{usd.raw(), recoveryRepay});

        BEAST_EXPECT(
            collateralOf(recoveryEnv, defaulted.loan) == XRP(1'000).value() - recoverySeized);
    }

    void
    testMarginCallCollateralUsedUp()
    {
        testcase("LoanManage margin call: collateral used up by a liquidation");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        openMarginCall(env, fx, sl.loan);
        BEAST_EXPECT(marginCallOf(env, sl.loan));

        // 1,000 XRP at 0.4 USD per XRP is worth less than the 500 USD debt; all of it is seized,
        // which closes the call.
        setOraclePrice(env, fx, "XRP", 4);
        liquidate(env, fx.liquidator, sl.loan, fx.usd()(1'000).value());
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(0).value());
        BEAST_EXPECT(!marginCallOf(env, sl.loan));

        setOraclePrice(env, fx, "XRP", 4);
        openMarginCall(env, fx, sl.loan, tecNO_PERMISSION);
        BEAST_EXPECT(!marginCallOf(env, sl.loan));
    }

    void
    testDefaultClosesMarginCall()
    {
        testcase("LoanManage default: an open margin call");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        openMarginCall(env, fx, sl.loan);
        BEAST_EXPECT(marginCallOf(env, sl.loan));

        // Past the grace period every Oracle quote is older than PriceMaxAge.
        defaultSecuredLoan(env, fx, sl.loan);

        BEAST_EXPECT(!marginCallOf(env, sl.loan));
        BEAST_EXPECT(hasRecoveryClaims(env, sl.loan));
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());
    }

    void
    testDefaultSetOffFrozen()
    {
        testcase("LoanManage default: same-asset set-off from a deep-frozen pseudo-account");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, usd(1'000).value());

        // With the broker owner deep frozen the payment's fee goes to the pseudo-account, which
        // cannot receive it either.
        env(trust(fx.gw, usd(0), fx.lender, tfSetFreeze | tfSetDeepFreeze));
        env(trust(fx.gw, usd(0), sl.pseudo, tfSetFreeze | tfSetDeepFreeze));
        env.close();
        closePastGrace(env, sl.loan);
        auto const loanBefore = serializedEntry(env, sl.loan);

        submitDefault(env, fx, sl.loan, tecFROZEN);
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(collateralOf(env, sl.loan) == usd(1'000).value());
    }

    void
    testLiquidateFinalLatePayment()
    {
        testcase("LoanPay liquidate: the late payment is the final payment");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        LoanTerms const loanTerms{.paymentTotal = 1, .latePaymentFee = Number{10}};
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, {}, loanTerms);
        closePastGrace(env, sl.loan);
        setOraclePrice(env, fx, "XRP", 20);
        auto const borrowerXrp = env.balance(fx.borrower).value();
        auto const liquidatorXrp = env.balance(fx.liquidator).value();

        // The settlement is the late payment of the 500 USD principal and its 10 USD fee, with
        // no debt after it; 510 USD with the 5 % bonus at 2 USD per XRP seizes 267.75 XRP.
        STAmount const seized = seizedXrp(Number{510}, Number{2}, 5'000);
        auto const fee = liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());

        if (auto const loan = env.le(sl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(seized == XRP(267.75).value());
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(490));
        BEAST_EXPECT(env.balance(fx.liquidator).value() == liquidatorXrp - fee + seized);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(0).value());
        BEAST_EXPECT(env.balance(fx.borrower).value() == borrowerXrp + XRP(1'000).value() - seized);
    }

    void
    testLoanDeleteOneOfTwo()
    {
        testcase("LoanDelete: a broker's other loan remains");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const brokerKeylet = createCollateralVault(env, fx, usd).brokerKeylet();
        auto const first =
            submitCollateralLoan(env, fx, brokerKeylet, usd(500).value(), std::nullopt);
        auto const second =
            submitCollateralLoan(env, fx, brokerKeylet, usd(500).value(), std::nullopt);
        repaySecuredLoan(env, fx, first);
        repaySecuredLoan(env, fx, second);

        env(loan::del(fx.borrower, first.key));
        env.close();

        BEAST_EXPECT(!env.le(first));
        BEAST_EXPECT(env.le(second));
        if (auto const broker = env.le(brokerKeylet); BEAST_EXPECT(broker))
            BEAST_EXPECT(broker->at(sfOwnerCount) == 1);
    }

    void
    testBrokerSetAnotherVault()
    {
        testcase("LoanBrokerSet: modifying a broker with another vault's VaultID");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const brokerA = createCollateralVault(env, fx, fx.usd());
        auto const brokerB =
            createVaultAndBroker(env, fx.usd(), fx.lender, {.vaultDeposit = 10'000});
        BEAST_EXPECT(brokerA.vaultID != brokerB.vaultID);

        auto jv = loan_broker::set(fx.lender, brokerB.vaultID);
        jv[sfLoanBrokerID.jsonName] = to_string(brokerA.brokerID);
        env(jv, Ter(tecNO_PERMISSION));
        env.close();
        if (auto const broker = env.le(brokerA.brokerKeylet()); BEAST_EXPECT(broker))
            BEAST_EXPECT(broker->at(sfVaultID) == brokerA.vaultID);
    }

    void
    testBrokerSetZeroDomainWithoutDomain()
    {
        testcase("LoanBrokerSet: DomainID 0 on a private broker without one");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_2);
        CollateralFixture const fx;
        fundAccounts(env, fx);
        auto const broker =
            createVaultAndBroker(env, fx.usd(), fx.lender, {.flags = tfLoanBrokerPrivate});
        if (auto const sle = env.le(broker.brokerKeylet()); BEAST_EXPECT(sle))
            BEAST_EXPECT(sle->isFlag(lsfLoanBrokerPrivate) && !sle->isFieldPresent(sfDomainID));

        auto jv = loan_broker::set(fx.lender, broker.vaultID);
        jv[sfLoanBrokerID.jsonName] = to_string(broker.brokerID);
        jv[sfDomainID.jsonName] = to_string(uint256{});
        env(jv);
        env.close();
        if (auto const sle = env.le(broker.brokerKeylet()); BEAST_EXPECT(sle))
            BEAST_EXPECT(!sle->isFieldPresent(sfDomainID));
    }

    void
    testBrokerSetFrozenCollateral()
    {
        testcase("LoanBrokerSet: collateral whose issuer is globally frozen");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        Account const frozenIssuer{"frozenIssuer"};
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;
        env.fund(XRP(100'000), frozenIssuer);
        env(fset(frozenIssuer, asfGlobalFreeze));
        env.close();
        auto const oracles = createOracles(env, fx.oracleOwner, "EUR", "USD", {10, 10, 10});

        // The pseudo-account cannot open a line to a globally frozen issuer.
        auto const brokerKeylet = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = Asset{frozenIssuer["EUR"].issue()},
             .oracles = oracles,
             .priceMaxAge = 300},
            tecFROZEN);
        BEAST_EXPECT(!env.le(brokerKeylet));
    }

    void
    testBrokerOracleSeveralPairs()
    {
        testcase("LoanBrokerSet: an Oracle quoting other pairs before the collateral's");

        using namespace jtx;
        using namespace jtx::oracle;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const vaultID = createCollateralVault(env, fx, fx.usd()).vaultID;

        // The series is kept in pair order, so XRP/USD precedes EUR/USD.
        Oracle const oracle(
            env,
            {.owner = fx.oracleOwner.id(),
             .documentID = 1,
             .series = {{"XRP", "USD", 20, 1}, {"EUR", "USD", 10, 1}},
             .fee = static_cast<int>(env.current()->fees().base.drops())});
        env.close();

        auto const brokerKeylet = submitCollateralBroker(
            env,
            fx.lender,
            vaultID,
            {.collateralAsset = fx.eur().raw(),
             .oracles = {{{fx.oracleOwner.id(), 1}}},
             .priceMaxAge = 300});
        if (auto const broker = env.le(brokerKeylet); BEAST_EXPECT(broker))
            BEAST_EXPECT(broker->at(~sfCollateralAsset) == fx.eur().raw());
    }

    void
    testLoanSetBrokerPseudoDeepFrozen()
    {
        testcase("LoanSet: deep-frozen broker pseudo-account");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const brokerKeylet = createCollateralVault(env, fx, usd).brokerKeylet();
        env(trust(fx.gw, usd(0), brokerPseudo(env, brokerKeylet), tfSetFreeze | tfSetDeepFreeze));
        env.close();

        auto const loanKeylet =
            submitCollateralLoan(env, fx, brokerKeylet, usd(500).value(), std::nullopt, tecFROZEN);
        BEAST_EXPECT(!env.le(loanKeylet));
    }

    void
    testLoanPayVaultPseudoDeepFrozen()
    {
        testcase("LoanPay: deep-frozen vault pseudo-account");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        env(trust(fx.gw, usd(0), vaultPseudo(env, sl.broker), tfSetFreeze | tfSetDeepFreeze));
        env.close();
        auto const loanBefore = serializedEntry(env, sl.loan);

        env(loan::pay(fx.borrower, sl.loan.key, usd(100).value()), Ter(tecFROZEN));
        env.close();
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
    }

    void
    testLoanSetMalformed()
    {
        testcase("LoanSet: malformed transactions");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const brokerKeylet = createCollateralVault(env, fx, usd).brokerKeylet();
        auto const fee = Fee(env.current()->fees().base * 2);
        auto const loanSet = [&](Number const& principal) {
            return loan::set(fx.borrower, brokerKeylet.key, principal);
        };

        testcase("LoanSet malformed: reserve sponsorship");
        env(loanSet(Number{500}),
            Sig(sfCounterpartySignature, fx.lender),
            sponsor::As(fx.liquidator, spfSponsorReserve),
            Sig(sfSponsorSignature, fx.liquidator),
            fee,
            Ter(temINVALID_FLAG));

        testcase("LoanSet malformed: counterparty signing key");
        {
            // Submission refuses the bad signature locally, so preflight is called directly.
            auto jv = loanSet(Number{500});
            jv[sfCounterpartySignature.jsonName][sfSigningPubKey.jsonName] = "0102";
            jv[sfCounterpartySignature.jsonName][sfTxnSignature.jsonName] = "00";
            auto const jt = env.jt(jv, fee);
            if (BEAST_EXPECT(jt.stx))
            {
                auto const pf =
                    preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal);
                BEAST_EXPECT(pf.ter == temBAD_SIGNATURE);
            }
        }

        testcase("LoanSet malformed: negative LoanServiceFee");
        env(loanSet(Number{500}),
            Sig(sfCounterpartySignature, fx.lender),
            loan::kLoanServiceFee(Number{-1}),
            fee,
            Ter(temINVALID));

        testcase("LoanSet malformed: PrincipalRequested 0");
        env(loanSet(Number{0}), Sig(sfCounterpartySignature, fx.lender), fee, Ter(temINVALID));
        env.close();

        testcase("LoanSet malformed: empty Data is no Data");
        auto const brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        auto jv = loanSet(Number{500});
        jv[sfData.jsonName] = "";
        env(jv, Sig(sfCounterpartySignature, fx.lender), fee);
        env.close();
        BEAST_EXPECT(env.le(loanKeylet));
    }

    void
    testLiquidateBelowLoanScale()
    {
        testcase("LoanPay liquidate: an amount below one unit of the loan scale");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        auto const loanBefore = serializedEntry(env, sl.loan);

        // The amount truncates to 0 at the loan scale, so the liquidation repays nothing.
        Number const amount{1, loanScaleOf(env, sl.loan) - 1};
        liquidate(
            env, fx.liquidator, sl.loan, STAmount{usd.raw(), amount}, tecINSUFFICIENT_PAYMENT);
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(env.balance(fx.liquidator, usd) == usd(1'000));
    }

    // Funds the accounts of fx with 2 × 10^9 more USD for the lender and returns a new 1,000 USD
    // Vault with an unsecured broker, at a Vault scale of 10^-12.
    BrokerInfo
    createSmallUsdVault(jtx::Env& env, CollateralFixture const& fx)
    {
        using namespace jtx;

        fundAccounts(env, fx);
        env(trust(fx.lender, fx.usd()(Number{1, 10})));
        env(pay(fx.gw, fx.lender, fx.usd()(Number{2, 9})));
        env.close();
        return createVaultAndBroker(env, fx.usd(), fx.lender, {.vaultDeposit = 1'000});
    }

    // Deposits 10^9 USD of the lender into the Vault of broker, coarsening its scale to 10^-6, or
    // withdraws it when deposit is false.
    static void
    moveBillion(jtx::Env& env, CollateralFixture const& fx, BrokerInfo const& broker, bool deposit)
    {
        using namespace jtx;

        STAmount const amount = fx.usd()(Number{1, 9}).value();
        if (deposit)
        {
            env(Vault::deposit({.depositor = fx.lender, .id = broker.vaultID, .amount = amount}));
        }
        else
        {
            env(Vault::withdraw({.depositor = fx.lender, .id = broker.vaultID, .amount = amount}));
        }
        env.close();
    }

    void
    testLoanPayCreditBelowVaultScale()
    {
        testcase("LoanPay: a Legacy Vault credit that rounds to zero");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const broker = createSmallUsdVault(env, fx);
        auto const loanKeylet =
            submitCollateralLoan(env, fx, broker.brokerKeylet(), Number{1, -6}, std::nullopt);
        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        STAmount const periodic{usd.raw(), Number{loan->at(sfPeriodicPayment)}};

        // A period's payment of a 10^-6 USD loan is below the 10^-6 Vault scale.
        moveBillion(env, fx, broker, true);
        auto const loanBefore = serializedEntry(env, loanKeylet);
        auto const vaultBefore = serializedEntry(env, broker.vaultKeylet());
        env(loan::pay(fx.borrower, loanKeylet.key, periodic), Ter(tecPRECISION_LOSS));
        env.close();
        BEAST_EXPECT(serializedEntry(env, loanKeylet) == loanBefore);
        BEAST_EXPECT(serializedEntry(env, broker.vaultKeylet()) == vaultBefore);
    }

    void
    testLoanDeleteForgivesDebtDust()
    {
        testcase("LoanDelete: the last Loan leaves DebtTotal below the Vault scale");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const broker = createSmallUsdVault(env, fx);
        auto const loanKeylet = submitCollateralLoan(
            env,
            fx,
            broker.brokerKeylet(),
            Number{100},
            std::nullopt,
            tesSUCCESS,
            {.paymentTotal = 2, .interestRate = TenthBips32{10'000}});

        // The first payment rounds DebtTotal at the coarse scale and the last one at the fine
        // scale, leaving that rounding behind.
        moveBillion(env, fx, broker, true);
        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        Number const periodic = roundToAsset(
            usd.raw(),
            loan->at(sfPeriodicPayment),
            loan->at(sfLoanScale),
            Number::RoundingMode::Upward);
        env(loan::pay(fx.borrower, loanKeylet.key, STAmount{usd.raw(), periodic}));
        env.close();
        moveBillion(env, fx, broker, false);
        auto const lastLoan = env.le(loanKeylet);
        if (!BEAST_EXPECT(lastLoan))
            return;
        env(loan::pay(
            fx.borrower,
            loanKeylet.key,
            STAmount{usd.raw(), Number{lastLoan->at(sfTotalValueOutstanding)}}));
        env.close();
        moveBillion(env, fx, broker, true);

        auto const brokerBefore = env.le(broker.brokerKeylet());
        if (!BEAST_EXPECT(brokerBefore))
            return;
        Number const dust = brokerBefore->at(sfDebtTotal);
        BEAST_EXPECT(dust > beast::kZero && dust < Number(1, -6));

        env(loan::del(fx.borrower, loanKeylet.key));
        env.close();
        BEAST_EXPECT(!env.le(loanKeylet));
        auto const brokerAfter = env.le(broker.brokerKeylet());
        if (!BEAST_EXPECT(brokerAfter))
            return;
        BEAST_EXPECT(brokerAfter->at(sfOwnerCount) == 0);
        BEAST_EXPECT(Number{brokerAfter->at(sfDebtTotal)} == beast::kZero);
    }

    void
    testDefaultVaultTotalDust()
    {
        testcase("LoanManage default: AssetsAvailable a dust above AssetsTotal");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const broker = createSmallUsdVault(env, fx);
        auto const loanKeylet = submitCollateralLoan(
            env,
            fx,
            broker.brokerKeylet(),
            Number{100},
            std::nullopt,
            tesSUCCESS,
            {.paymentTotal = 2, .interestRate = TenthBips32{10'000}});

        // A 99,000 USD deposit and withdrawal round AssetsTotal to 16 digits, dropping the
        // 10^-12 digit of the Loan's interest.
        STAmount const amount = fx.usd()(99'000).value();
        env(Vault::deposit({.depositor = fx.lender, .id = broker.vaultID, .amount = amount}));
        env.close();
        env(Vault::withdraw({.depositor = fx.lender, .id = broker.vaultID, .amount = amount}));
        env.close();
        auto const vaultBefore = env.le(broker.vaultKeylet());
        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(vaultBefore && loan))
            return;
        Number const exposure =
            loan->at(sfTotalValueOutstanding) - loan->at(sfManagementFeeOutstanding);
        Number const tracked = vaultBefore->at(sfAssetsTotal) - vaultBefore->at(sfAssetsAvailable);
        BEAST_EXPECT(tracked < exposure && exposure - tracked < Number(1, -11));

        // The default then leaves AssetsAvailable that dust above AssetsTotal, which it raises.
        closePastGrace(env, loanKeylet);
        submitDefault(env, fx, loanKeylet);
        auto const defaulted = env.le(loanKeylet);
        auto const vaultAfter = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(defaulted && vaultAfter))
            return;
        BEAST_EXPECT(defaulted->isFlag(lsfLoanDefault));
        BEAST_EXPECT(Number{vaultAfter->at(sfAssetsTotal)} == vaultAfter->at(sfAssetsAvailable));
        BEAST_EXPECT(
            Number{vaultAfter->at(sfAssetsAvailable)} > vaultBefore->at(sfAssetsAvailable));
    }

    // Liquidates a 500 USD Loan on 1,000 EUR at 0.57 USD per EUR, where (1 + bonus) / price does
    // not terminate, by a liquidator holding eurHeld EUR and usdHeld USD, so that both of its
    // trust lines round the change.
    void
    liquidateRoundedBalances(Number const& eurHeld, Number const& usdHeld)
    {
        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const brokerKeylet = createEurBroker(env, fx);
        auto const loanKeylet = submitCollateralLoan(
            env, fx, brokerKeylet, fx.usd()(500).value(), fx.eur()(1'000).value());
        for (auto const& [asset, held] : {std::pair{fx.eur(), eurHeld}, {fx.usd(), usdHeld}})
        {
            env(
                pay(fx.gw,
                    fx.liquidator,
                    STAmount{asset.raw(), held} - env.balance(fx.liquidator, asset).value()));
        }
        env.close();
        BEAST_EXPECT(
            env.balance(fx.liquidator, fx.eur()).value() == STAmount(fx.eur().raw(), eurHeld));
        BEAST_EXPECT(
            env.balance(fx.liquidator, fx.usd()).value() == STAmount(fx.usd().raw(), usdHeld));
        setOraclePrice(env, fx, "EUR", 57, 2);

        liquidate(env, fx.liquidator, loanKeylet, fx.usd()(1'000).value());

        BEAST_EXPECT(collateralOf(env, loanKeylet) < fx.eur()(1'000).value());
        BEAST_EXPECT(
            env.balance(fx.liquidator, fx.usd()).value() < STAmount(fx.usd().raw(), usdHeld));
    }

    void
    testLiquidateRoundedBalances()
    {
        testcase("LoanPay liquidate rounded balances: 1,000,000 EUR and USD");
        liquidateRoundedBalances(Number{1'000'000}, Number{1'000'000});

        testcase("LoanPay liquidate rounded balances: 999,999.9999999999 EUR and USD");
        liquidateRoundedBalances(
            Number{9'999'999'999'999'999, -10}, Number{9'999'999'999'999'999, -10});
    }

    // Defaults a 100 %-interest Loan of twelve 30-day payments on 556.1234567890123 USD, short of
    // its settlement and of its Vault claim, which counts the interest, on a Legacy Vault whose
    // 10^-9 scale is coarser than the collateral's last digit, with the broker on terms. The
    // Vault takes the collateral down to its scale, and the 1.23 × 10^-11 USD below it goes to
    // the cover when toCover and otherwise to the Borrower; LoanDelete then succeeds.
    void
    setOffSubGridRemainder(CollateralTerms terms, bool toCover)
    {
        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        terms.ltvInitial = 90'000;
        terms.ltvMaintenance = 95'000;
        terms.ltvLiquidation = 99'000;
        LoanTerms const loanTerms{
            .paymentInterval = 30 * 86'400,
            .interestRate = TenthBips32{100'000},
            .latePaymentFee = Number{100}};
        STAmount const collateral{usd.raw(), Number{5'561'234'567'890'123, -13}};
        auto const sl = createSecuredLoan(env, fx, collateral, 20, terms, loanTerms);
        closePastGrace(env, sl.loan);
        auto const borrowerUsd = env.balance(fx.borrower, usd).value();
        auto const before = recoveryState(env, fx, sl);

        submitDefault(env, fx, sl.loan);

        auto const after = recoveryState(env, fx, sl);
        auto const vault = env.le(vaultOf(env, sl.broker));
        auto const loan = env.le(sl.loan);
        if (!BEAST_EXPECT(vault && loan))
            return;
        BEAST_EXPECT(loan->isFlag(lsfLoanDefault));
        BEAST_EXPECT(getVaultScale(vault) == -9);
        STAmount const toVault{usd.raw(), Number{556'123'456'789, -9}};
        STAmount const remainder{usd.raw(), Number{123, -13}};
        BEAST_EXPECT(
            after.assetsAvailable == before.assetsAvailable + after.recoveryCover + toVault);
        BEAST_EXPECT(after.recoveryVault > beast::kZero);
        BEAST_EXPECT(after.collateral == usd(0).value());
        if (toCover)
        {
            BEAST_EXPECT(after.recoveryCover > beast::kZero);
            BEAST_EXPECT(
                after.coverAvailable == before.coverAvailable - after.recoveryCover + remainder);
            BEAST_EXPECT(env.balance(fx.borrower, usd).value() == borrowerUsd);
        }
        else
        {
            BEAST_EXPECT(after.recoveryCover == beast::kZero);
            BEAST_EXPECT(after.coverAvailable == before.coverAvailable);
            BEAST_EXPECT(env.balance(fx.borrower, usd).value() == borrowerUsd + remainder);
        }
        BEAST_EXPECT(
            env.balance(sl.pseudo, usd).value() == STAmount(usd.raw(), after.coverAvailable));

        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
    }

    void
    testSetOffSubGridRemainder()
    {
        testcase("LoanManage default set-off: remainder below the Vault scale to the cover");
        setOffSubGridRemainder(coveredTerms(), true);

        testcase("LoanManage default set-off: remainder below the Vault scale to the Borrower");
        setOffSubGridRemainder({}, false);
    }

    void
    testDeliverMinInvalid()
    {
        testcase("LoanPay liquidate: DeliverMin of 0 or below");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        setOraclePrice(env, fx, "XRP", 6);
        auto const loanBefore = serializedEntry(env, sl.loan);

        liquidate(
            env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), temBAD_AMOUNT, XRP(0).value());
        liquidate(
            env, fx.liquidator, sl.loan, fx.usd()(1'000).value(), temBAD_AMOUNT, -XRP(1).value());
        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
    }

    void
    testLoanPayInvalidAmountFee()
    {
        testcase("LoanPay fee: Amount of 0 or below");

        using namespace jtx;

        for (auto const& features : {all_, all_ - fixCleanup3_4_0})
        {
            Env env(*this, features);
            CollateralFixture const fx;
            auto const sl = createSecuredLoan(env, fx);
            for (auto const& amount : {fx.usd()(0).value(), -fx.usd()(1).value()})
            {
                auto const jt = env.jt(loan::pay(fx.borrower, sl.loan.key, amount));
                auto const fee = calculateBaseFee(*env.current(), *jt.stx);
                BEAST_EXPECT(fee && *fee == env.current()->fees().base);
            }
        }
    }

    void
    testLiquidateRepaidLoan()
    {
        testcase("LoanPay liquidate: repaid loan");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);
        repaySecuredLoan(env, fx, sl.loan);
        setOraclePrice(env, fx, "XRP", 4);

        liquidate(env, fx.liquidator, sl.loan, fx.usd()(100).value(), tecKILLED);
        BEAST_EXPECT(env.balance(fx.liquidator, fx.usd()) == fx.usd()(1'000));
    }

    void
    testFinalPaymentFeeToCoverReturn()
    {
        testcase("LoanPay: final payment with its fee to a shared-line cover and a full return");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const vaultID = createCollateralVault(env, fx, usd).vaultID;
        CollateralTerms terms;
        terms.collateralAsset = usd.raw();
        terms.liquidationBonus = 0;
        terms.ltvInitial = 90'000;
        terms.ltvMaintenance = 95'000;
        terms.ltvLiquidation = 99'000;
        auto const broker = submitCollateralBroker(env, fx.lender, vaultID, terms);
        env(loan_broker::coverDeposit(fx.lender, broker.key, usd(5).value()));
        env.close();
        auto const loan = submitCollateralLoan(
            env,
            fx,
            broker,
            Number{4},
            STAmount{usd.raw(), Number{4'999'999'999'999'999, -15}},
            tesSUCCESS,
            {.closePaymentFee = Number{1}});
        SecuredLoan const sl{.broker = broker, .loan = loan, .pseudo = brokerPseudo(env, broker)};
        // The owner's deep freeze sends the fee to the cover, on the line the collateral shares.
        env(trust(fx.gw, usd(0), fx.lender, tfSetFreeze | tfSetDeepFreeze));
        env.close();

        env(loan::pay(fx.borrower, loan.key, usd(1'000).value(), tfLoanFullPayment));
        env.close();
        if (auto const l = env.le(loan); BEAST_EXPECT(l))
        {
            BEAST_EXPECT(l->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(collateralOf(env, loan).value_or(STAmount{}) == beast::kZero);
        }
        BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {loan}));
    }

    void
    testSetOffLineCoarserThanVault()
    {
        testcase(
            "LoanManage default: same-asset set-off from a line coarser than the vault credit");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        CollateralTerms terms;
        terms.ltvInitial = 90'000;
        terms.ltvMaintenance = 95'000;
        terms.ltvLiquidation = 99'000;
        LoanTerms const loanTerms{
            .paymentInterval = 2'592'000,
            .interestRate = TenthBips32{100'000},
            .latePaymentFee = Number{100}};
        auto const sl = createSecuredLoan(
            env, fx, STAmount{usd.raw(), Number{556'123'456'789, -9}}, 20, terms, loanTerms);
        // A large posting takes the pseudo-account's line's last digit to 10^-8 USD, coarser than
        // the vault's credit.
        auto const large = postLargeCollateral(env, fx, sl, 20'000'000, -8);
        closePastGrace(env, sl.loan);

        submitDefault(env, fx, sl.loan);
        if (auto const l = env.le(sl.loan); BEAST_EXPECT(l))
            BEAST_EXPECT(l->isFlag(lsfLoanDefault));
        BEAST_EXPECT(lineHoldsRecords(env, fx, sl, {sl.loan, large}));
    }

    void
    testRecoveryUnderWaterCoarseVault()
    {
        testcase("LoanPay recovery: under water at a vault scale coarser than the loan scale");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        depositTrillion(env, fx, sl.broker);
        setOraclePrice(env, fx, "XRP", 4);

        // The collateral is worth less than the claims, so the recovery seizes all of it.
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());
        auto const after = recoveryState(env, fx, sl);
        BEAST_EXPECT(after.collateral == XRP(0).value());
        BEAST_EXPECT(after.recoveryVault + after.recoveryCover > beast::kZero);

        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
    }

    void
    testLoanDeleteCollateralBelowLineDigit()
    {
        testcase("LoanDelete: a defaulted Loan holding collateral no recovery can seize");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const eur = fx.eur();
        auto const sl = createSecuredLoan(
            env, fx, STAmount{eur.raw(), Number{1'000'000'000'000'004, -12}}, 10, coveredTerms());
        // Another Loan's posting takes the pseudo-account's EUR line's last digit to 10^-6 EUR.
        env(trust(fx.borrower, eur(10'000'000'000)));
        env(pay(fx.gw, fx.borrower, eur(1'000'000'000)));
        env.close();
        submitCollateralLoan(env, fx, sl.broker, usd(500).value(), eur(1'000'000'000).value());
        BEAST_EXPECT(env.balance(sl.pseudo, eur).value().exponent() == -6);
        defaultSecuredLoan(env, fx, sl.loan);

        // At 0.21 USD per EUR with the 5 % bonus a 200 USD recovery seizes 1,000 EUR, leaving
        // 4e-12 EUR the line cannot send while claims remain.
        setOraclePrice(env, fx, "EUR", 21, 2);
        liquidate(env, fx.liquidator, sl.loan, usd(200).value());
        auto const state = recoveryState(env, fx, sl);
        BEAST_EXPECT(state.collateral == STAmount(eur.raw(), Number{4, -12}));
        BEAST_EXPECT(state.recoveryVault + state.recoveryCover > beast::kZero);

        auto const line = env.balance(sl.pseudo, eur).value();
        env(loan::del(fx.borrower, sl.loan.key));
        env.close();
        BEAST_EXPECT(!env.le(sl.loan));
        BEAST_EXPECT(env.balance(sl.pseudo, eur).value() == line);
    }

    // Deletes Oracle documentID of the oracle owner.
    static void
    deleteOracle(jtx::Env& env, CollateralFixture const& fx, std::uint32_t documentID)
    {
        using namespace jtx::oracle;

        auto const baseFee = static_cast<int>(env.current()->fees().base.drops());
        Oracle oracle(env, {.owner = fx.oracleOwner.id(), .documentID = documentID}, false);
        oracle.remove({.fee = baseFee});
        env.close();
    }

    // Submits a LoanBrokerSet by the owner of the broker of sl replacing its Oracles with oracles
    // and its sfPriceMaxAge with maxAge.
    void
    replaceOracles(
        jtx::Env& env,
        CollateralFixture const& fx,
        SecuredLoan const& sl,
        std::vector<std::pair<AccountID, std::uint32_t>> const& oracles,
        TER expected,
        std::uint32_t maxAge = 300)
    {
        auto const broker = env.le(sl.broker);
        if (!BEAST_EXPECT(broker))
            return;
        auto jv = jtx::loan_broker::set(fx.lender, broker->at(sfVaultID));
        jv[sfLoanBrokerID.jsonName] = to_string(sl.broker.key);
        jv[sfPriceOracles.jsonName] = jtx::PriceOraclesField(sfPriceOracles, oracles).value();
        jv[sfPriceMaxAge.jsonName] = maxAge;
        env(jv, jtx::Ter(expected));
        env.close();
    }

    void
    testBrokerSetReplacesDeadOracles()
    {
        testcase("LoanBrokerSet: a broker whose Oracles are all deleted takes new ones");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const usd = fx.usd();
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        defaultSecuredLoan(env, fx, sl.loan);
        for (std::uint32_t documentID = 1; documentID <= 3; ++documentID)
            deleteOracle(env, fx, documentID);
        // With no listed Oracle left no recovery can be priced.
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value(), tecSTALE_PRICE);

        auto const fresh = createOracles(env, fx.oracleOwner, "XRP", "USD", {4, 4, 4}, 4);
        replaceOracles(env, fx, sl, fresh, tesSUCCESS);
        if (auto const broker = env.le(sl.broker); BEAST_EXPECT(broker))
        {
            std::vector<std::pair<AccountID, std::uint32_t>> listed;
            for (auto const& oracle : broker->getFieldArray(sfPriceOracles))
                listed.emplace_back(oracle[sfOwner], oracle[sfOracleDocumentID]);
            BEAST_EXPECT(listed == fresh);
            BEAST_EXPECT(broker->at(sfPriceMaxAge) == 300);
        }

        // At 0.4 USD per XRP the collateral is worth less than the claims; the recovery takes it
        // all.
        liquidate(env, fx.liquidator, sl.loan, usd(1'000).value());
        BEAST_EXPECT(recoveryState(env, fx, sl).collateral == XRP(0).value());
    }

    void
    testBrokerSetKeepsLiveOracles()
    {
        testcase("LoanBrokerSet: a broker with a live Oracle keeps its Oracles");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx, XRP(1'000).value(), 20, coveredTerms());
        deleteOracle(env, fx, 1);
        deleteOracle(env, fx, 2);
        auto const fresh = createOracles(env, fx.oracleOwner, "XRP", "USD", {4, 4, 4}, 4);
        auto const before = serializedEntry(env, sl.broker);
        replaceOracles(env, fx, sl, fresh, tecNO_PERMISSION);
        BEAST_EXPECT(serializedEntry(env, sl.broker) == before);

        testcase("LoanBrokerSet live Oracle: a zero PriceMaxAge is malformed");
        replaceOracles(env, fx, sl, fresh, temMALFORMED, 0);

        testcase("LoanBrokerSet live Oracle: a broker without Oracles takes none");
        Env usdEnv(*this, all_);
        auto const usdLoan =
            createSecuredLoan(usdEnv, fx, fx.usd()(1'000).value(), 20, coveredTerms());
        auto const fresher = createOracles(usdEnv, fx.oracleOwner, "XRP", "USD", {4, 4, 4}, 4);
        replaceOracles(usdEnv, fx, usdLoan, fresher, tecNO_PERMISSION);
    }

    // The collateral of a secured Loan sits on its broker's line, so a LoanTransfer of the Loan
    // to another broker is refused and changes nothing; an unsecured Loan still transfers.
    void
    testTransferOfSecuredLoanRefused()
    {
        testcase("LoanTransfer: a secured Loan does not move");

        using namespace jtx;

        Env env(*this, all_);
        CollateralFixture const fx;
        auto const sl = createSecuredLoan(env, fx);

        // A second USD vault with a broker on the same collateral terms.
        BrokerParameters const small{.vaultDeposit = 10'000};
        auto const other = createVaultAndBroker(env, fx.usd(), fx.lender, small);
        CollateralTerms terms;
        terms.collateralAsset = xrpIssue();
        terms.oracles = createOracles(env, fx.oracleOwner, "XRP", "USD", {20, 20, 20}, 4);
        terms.priceMaxAge = 300;
        auto const buying = submitCollateralBroker(env, fx.lender, other.vaultID, terms);
        auto const buyingPseudo = brokerPseudo(env, buying);

        auto const loanBefore = serializedEntry(env, sl.loan);
        auto const sellingBefore = serializedEntry(env, sl.broker);
        auto const buyingBefore = serializedEntry(env, buying);
        auto const sellingCollateral = env.balance(sl.pseudo).value();
        auto const buyingCollateral = env.balance(buyingPseudo).value();

        env(loan::transfer(fx.lender, sl.loan.key, buying.key), Ter(tecNO_PERMISSION));
        env.close();

        BEAST_EXPECT(serializedEntry(env, sl.loan) == loanBefore);
        BEAST_EXPECT(serializedEntry(env, sl.broker) == sellingBefore);
        BEAST_EXPECT(serializedEntry(env, buying) == buyingBefore);
        BEAST_EXPECT(env.balance(sl.pseudo).value() == sellingCollateral);
        BEAST_EXPECT(env.balance(buyingPseudo).value() == buyingCollateral);
        BEAST_EXPECT(collateralOf(env, sl.loan) == XRP(1'000).value());

        testcase("LoanTransfer: an unsecured Loan still moves");
        auto const unsecuredLoan = submitCollateralLoan(
            env, fx, other.brokerKeylet(), fx.usd()(500).value(), std::nullopt);
        auto const third = createVaultAndBroker(env, fx.usd(), fx.lender, small);
        env(loan::transfer(fx.lender, unsecuredLoan.key, third.brokerID));
        env.close();
        if (auto const moved = env.le(unsecuredLoan); BEAST_EXPECT(moved))
        {
            BEAST_EXPECT(moved->at(sfLoanBrokerID) == third.brokerID);
            BEAST_EXPECT(!moved->isFieldPresent(sfCollateralAmount));
        }
    }

public:
    void
    run() override
    {
        testAmendmentGate();
        testFieldsRoundTrip();
        testBrokerOrdering();
        testBrokerOracleChecks();
        testBrokerPriceMaxAgeZero();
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
        testLiquidateDeliverMinAfterUnimpair();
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
        testLiquidateByBrokerOwner();
        testDefaultSetOff();
        testMptCollateralLifecycle();
        testDefaultSetOffPartial();
        testDefaultSetOffAfterExpiredCall();
        testDefaultOracleCollateralWaits();
        testDefaultOracleCollateralStale();
        testDefaultOracleCollateralFixedPrecision();
        testDefaultCoverCoversAll();
        testDefaultZeroCollateral();
        testRecoveryPreclaim();
        testRecoveryVaultFirst();
        testRecoveryThenCover();
        testRecoverySurplus();
        testRecoverySurplusFrozen();
        testRecoveryStale();
        testRecoveryCollateralCap();
        testRecoveryFixedPrecisionVault();
        testRecoveryOwnerNeverPaid();
        testLoanDeleteDefaultedWithCollateral();
        testFinalPaymentReturnsCollateral();
        testFinalPaymentFrozenCollateral();
        testLoanDeleteReturnsCollateral();
        testLoanDeleteFrozenCollateral();
        testLatePaymentBelowLateDue();
        testLoanSetCollateralNoRipple();
        testLoanSetCollateralWithoutLine();
        testLiquidateCollateralNoRipple();
        testLiquidateZeroPrice();
        testLiquidateUnrepresentableSeizure();
        testLiquidateSeizesNothing();
        testLiquidateRecoveredLoan();
        testLiquidateCoarseVaultScale();
        testRecoveryCrossesBothClaimsCoarseScale();
        testRecoveryCrossesBothClaimsFixedPrecision();
        testRecoveryDeliverMinAfterRounding();
        testRecoveryCoarseCoverGrid();
        testPayNoPrincipalWithPaymentsRemaining();
        testLoanBrokerDeleteCrossAssetCollateral();
        testLoanBrokerDeleteCollateralDust();
        testSameAssetIouCollateralDust();
        testCollateralDustDriftAttack();
        testRecoveryXrpVault();
        testCoverDepositCrossesPowerOfTen();
        testRecoveryVaultAvailableCrossesLegacy();
        testRecoveryVaultCreditTwoSendsLegacy();
        testDefaultSetOffFeeToCoverCrossing();
        testRecoveryCoverClaimCrossesMagnitude();
        testRecoveryVaultClaimFineDigitLegacy();
        testRecoveryBothClaimsFixedPrecisionExact();
        testRecoveryCoverRoundsLegacy();
        testCoverDepositWholeLiquidXrp();
        testReturnBelowLineDigit();
        testCoverDepositSharedLineDigit();
        testCoverWithdrawSharedLineDigit();
        testFeeToCoverSharedLine();
        testDefaultDrawdownSharedLine();
        testCoverDepositSeventeenthDigit();
        testDefaultSetOffFeeToCover();
        testLoanSetCollateralBelowLineDigit();
        testMarginCallCollateralUsedUp();
        testDefaultClosesMarginCall();
        testDefaultSetOffFrozen();
        testLiquidateFinalLatePayment();
        testLoanDeleteOneOfTwo();
        testBrokerSetAnotherVault();
        testBrokerSetZeroDomainWithoutDomain();
        testBrokerSetFrozenCollateral();
        testBrokerOracleSeveralPairs();
        testLoanSetBrokerPseudoDeepFrozen();
        testLoanPayVaultPseudoDeepFrozen();
        testLoanSetMalformed();
        testLiquidateBelowLoanScale();
        testLoanPayCreditBelowVaultScale();
        testLoanDeleteForgivesDebtDust();
        testDefaultVaultTotalDust();
        testLiquidateRoundedBalances();
        testSetOffSubGridRemainder();
        testDeliverMinInvalid();
        testLoanPayInvalidAmountFee();
        testLiquidateRepaidLoan();
        testFinalPaymentFeeToCoverReturn();
        testSetOffLineCoarserThanVault();
        testRecoveryUnderWaterCoarseVault();
        testLoanDeleteCollateralBelowLineDigit();
        testBrokerSetReplacesDeadOracles();
        testBrokerSetKeepsLiveOracles();
        testTransferOfSecuredLoanRefused();
    }
};

BEAST_DEFINE_TESTSUITE(LoanCollateral, tx, xrpl);

}  // namespace xrpl::test
