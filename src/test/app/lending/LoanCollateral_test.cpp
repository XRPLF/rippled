#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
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
#include <functional>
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

        using Funclet = std::function<void(Env&, JTx&)>;
        std::vector<std::pair<std::string, Funclet>> const brokerFields{
            {"CollateralAsset", loan_broker::kCollateralAsset(Asset{EUR.issue()})},
            {"PriceOracles", loan_broker::kPriceOracles({{fx.issuer.id(), 1}})},
            {"PriceMaxAge", loan_broker::kPriceMaxAge(300)},
            {"LTVInitial", loan_broker::kLtvInitial(TenthBips32{60'000})},
            {"LTVMaintenance", loan_broker::kLtvMaintenance(TenthBips32{75'000})},
            {"LTVLiquidation", loan_broker::kLtvLiquidation(TenthBips32{85'000})},
            {"MarginCallPeriod", loan_broker::kMarginCallPeriod(86'400)},
            {"LiquidationBonus", loan_broker::kLiquidationBonus(TenthBips32{5'000})},
        };
        for (auto const& [name, field] : brokerFields)
        {
            testcase("amendment gate: LoanBrokerSet " + name);
            env(loan_broker::set(fx.lender, broker.vaultID), field, Ter(temDISABLED));
        }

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

public:
    void
    run() override
    {
        testAmendmentGate();
        testFieldsRoundTrip();
    }
};

BEAST_DEFINE_TESTSUITE(LoanCollateral, tx, xrpl);

}  // namespace xrpl::test
