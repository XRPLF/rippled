#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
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

#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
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
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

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
        std::optional<BrokerInfo> broker;
        std::optional<Keylet> loanKeylet;
    };

    // Creates the vault, the broker and a 1,000 XRP loan of LoanFixture in env.
    bool
    createFixture(jtx::Env& env, LoanFixture& fx)
    {
        using namespace jtx;

        env.fund(XRP(10'000'000), fx.issuer, fx.lender, fx.borrower);
        env.close();

        fx.broker.emplace(createVaultAndBroker(env, fx.asset, fx.lender));
        auto const brokerSle = env.le(fx.broker->brokerKeylet());
        if (!BEAST_EXPECT(brokerSle))
            return false;
        fx.loanKeylet =
            keylet::loan(fx.broker->brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        env(loan::set(fx.borrower, fx.broker->brokerID, fx.asset(1'000).value()),
            Sig(sfCounterpartySignature, fx.lender),
            loan::kPaymentTotal(12),
            loan::kPaymentInterval(600),
            Fee(env.current()->fees().base * 2));
        env.close();
        return BEAST_EXPECT(env.le(*fx.loanKeylet));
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
        if (!BEAST_EXPECT(blob))
            return nullptr;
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
        std::optional<BrokerInfo> vault;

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

    // Funds the accounts and gives the lender and the borrower funded USD and EUR lines.
    static void
    fundAccounts(jtx::Env& env, CollateralFixture const& fx)
    {
        using namespace jtx;

        // OracleSet needs a close time past its 300-second update window.
        env.close(std::chrono::seconds{10'000});
        env.fund(XRP(10'000'000), fx.gw, fx.lender, fx.borrower, fx.oracleOwner);
        env.close();
        for (auto const& asset : {fx.usd(), fx.eur()})
        {
            env(trust(fx.lender, asset(1'000'000'000)));
            env(trust(fx.borrower, asset(1'000'000'000)));
            env(pay(fx.gw, fx.lender, asset(2'000'000)));
            env(pay(fx.gw, fx.borrower, asset(100'000)));
        }
        env.close();
    }

    // Funds the accounts of fx and creates its vault in asset with an unsecured broker.
    void
    createCollateralVault(jtx::Env& env, CollateralFixture& fx, jtx::PrettyAsset const& asset)
    {
        fundAccounts(env, fx);
        fx.vault.emplace(createVaultAndBroker(env, asset, fx.lender));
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
    };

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

    void
    testAmendmentGate()
    {
        testcase("amendment gate");

        using namespace jtx;

        Env env(*this, all_ - featureLoanCollateral);
        BEAST_EXPECT(!env.enabled(featureLoanCollateral));

        LoanFixture fx;
        if (!createFixture(env, fx))
            return;
        auto const& broker = *fx.broker;
        auto const loanID = fx.loanKeylet->key;
        auto const EUR = fx.issuer["EUR"];

        auto const brokerSetDisabled = [&](std::string const& name, auto const& field) {
            testcase("amendment gate: LoanBrokerSet " + name);
            env(loan_broker::set(fx.lender, broker.vaultID), field, Ter(temDISABLED));
        };
        brokerSetDisabled("CollateralAsset", loan_broker::kCollateralAsset(Asset{EUR.issue()}));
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
            loan::kCollateralAmount(EUR(1'500).value()),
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
        auto const loanSle = env.le(*fx.loanKeylet);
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

        LoanFixture fx;
        if (!createFixture(env, fx))
            return;
        auto const brokerKeylet = fx.broker->brokerKeylet();
        auto const loanKeylet = *fx.loanKeylet;
        auto const EUR = fx.issuer["EUR"];
        Asset const collateralAsset{EUR.issue()};
        STAmount const collateralAmount = EUR(1'500).value();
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
        CollateralFixture fx;
        createCollateralVault(env, fx, fx.usd());
        auto const vaultID = fx.vault->vaultID;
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
        CollateralFixture fx;
        createCollateralVault(env, fx, fx.usd());
        auto const vaultID = fx.vault->vaultID;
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
        CollateralFixture fx;
        createCollateralVault(env, fx, fx.usd());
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
            fx.vault->vaultID,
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
            fx.vault->vaultID,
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
            fx.vault->vaultID,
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
        CollateralFixture fx;
        createCollateralVault(env, fx, fx.usd());
        auto const& broker = *fx.vault;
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
        CollateralFixture fx;
        createCollateralVault(env, fx, CollateralFixture::xrp());
        auto const vaultID = fx.vault->vaultID;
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
    }
};

BEAST_DEFINE_TESTSUITE(LoanCollateral, tx, xrpl);

}  // namespace xrpl::test
