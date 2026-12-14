#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <optional>

namespace xrpl::test {

class LoanValidation_test : public LoanTestBase
{
private:
    void
    testDisabled()
    {
        testcase("Disabled");
        // Lending Protocol depends on Single Asset Vault (SAV). Test
        // combinations of the two amendments.
        // Single Asset Vault depends on MPTokensV1, but don't test every combo
        // of that.
        using namespace jtx;
        auto const failAll = [this](FeatureBitset features) {
            Env env(*this, features);

            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10000), alice, bob);

            auto const keylet = keylet::loanBroker(alice, SeqProxy::rawSequence(env.seq(alice)));

            using namespace std::chrono_literals;
            using namespace loan;

            // counter party signature is optional on LoanSet. Confirm that by
            // sending transaction without one.
            auto setTx = env.jt(set(alice, keylet.key, Number(10000)), Ter(temDISABLED));
            env(setTx);

            // All loan transactions are disabled.
            // 1. LoanSet
            setTx = env.jt(setTx, Sig(sfCounterpartySignature, bob), Ter(temDISABLED));
            env(setTx);
            // Actual sequence will be based off the loan broker, but we
            // obviously don't have one of those if the amendment is disabled
            auto const loanKeylet = keylet::loan(keylet.key, SeqProxy::rawSequence(env.seq(alice)));
            // Other Loan transactions are disabled, too.
            // 2. LoanDelete
            env(del(alice, loanKeylet.key), Ter(temDISABLED));
            // 3. LoanManage
            env(manage(alice, loanKeylet.key, tfLoanImpair), Ter(temDISABLED));
            // 4. LoanPay
            env(pay(alice, loanKeylet.key, XRP(500)), Ter(temDISABLED));
        };
        failAll(all_ - featureMPTokensV1);
        failAll(all_ - featureSingleAssetVault - featureLendingProtocol);
        failAll(all_ - featureSingleAssetVault);
        failAll(all_ - featureLendingProtocol);
    }

    void
    testInvalidLoanSet(VaultKind vaultKind)
    {
        testcase(
            std::string("Invalid LoanSet (") +
            (vaultKind == VaultKind::OpenEnded ? "open-ended" : "closed-ended") + " vault)");
        using namespace jtx;
        using namespace loan;
        Account const lender{"lender"};
        Account const issuer{"issuer"};
        Account const borrower{"borrower"};
        Account const sponsor{"sponsor"};
        auto const iou = issuer["IOU"];

        auto const testWrapper = [&](auto&& test) {
            Env env(*this);
            env.fund(XRP(1'000), lender, issuer, borrower, sponsor);
            env(trust(lender, iou(10'000'000)));
            env(pay(issuer, lender, iou(5'000'000)));
            BrokerInfo const brokerInfo{
                createVaultAndBroker(env, issuer["IOU"], lender, {.vaultKind = vaultKind}),
            };

            auto const loanSetFee = Fee(env.current()->fees().base * 2);
            Number const debtMaximumRequest = brokerInfo.asset(1'000).value();
            test(env, brokerInfo, loanSetFee, debtMaximumRequest);
        };

        // preflight:
        testWrapper([&](Env& env,
                        BrokerInfo const& brokerInfo,
                        jtx::Fee const& loanSetFee,
                        Number const& debtMaximumRequest) {
            for (auto const sponsorFlags : {spfSponsorReserve, spfSponsorReserve | spfSponsorFee})
            {
                env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                    sponsor::As(sponsor, sponsorFlags),
                    Sig(sfCounterpartySignature, lender),
                    loanSetFee,
                    Ter(temINVALID_FLAG));
            }

            // first temBAD_SIGNER: TODO
            // invalid grace period
            {
                // zero grace period
                env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                    Sig(sfCounterpartySignature, lender),
                    kGracePeriod(0),
                    loanSetFee,
                    Ter(temINVALID));

                // grace period less than the minimum
                env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                    Sig(sfCounterpartySignature, lender),
                    kGracePeriod(lending::kMinLoanGracePeriod - 1),
                    loanSetFee,
                    Ter(temINVALID));

                // grace period greater than payment interval
                env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                    Sig(sfCounterpartySignature, lender),
                    kPaymentInterval(120),
                    kGracePeriod(121),
                    loanSetFee,
                    Ter(temINVALID));
            }
            // empty/zero broker ID
            {
                auto jv = set(borrower, UInt256{}, debtMaximumRequest);

                auto const testZeroBrokerID = [&](std::string const& id, std::uint32_t flags = 0) {
                    // empty broker ID
                    jv[sfLoanBrokerID] = id;
                    env(jv,
                        Sig(sfCounterpartySignature, lender),
                        loanSetFee,
                        Txflags(flags),
                        Ter(temINVALID));
                };
                // empty broker ID
                testZeroBrokerID(std::string(""));
                // zero broker ID
                // needs a flag to distinguish the parsed STTx from the prior
                // test
                testZeroBrokerID(to_string(UInt256{}), tfFullyCanonicalSig);
            }
            // zero broker ID under simulate: same result as a submitted transaction, whether
            // the unsigned CounterpartySignature is for a single signer or for multiple signers
            {
                auto const simulate = [&](json::Value const& counterpartySignature,
                                          bool withCounterparty) {
                    json::Value params;
                    params[jss::tx_json] = set(borrower, beast::kZero, debtMaximumRequest);
                    params[jss::tx_json][sfCounterpartySignature.jsonName] = counterpartySignature;
                    if (withCounterparty)
                        params[jss::tx_json][sfCounterparty.jsonName] = lender.human();
                    auto const result = env.rpc("json", "simulate", to_string(params))[jss::result];
                    BEAST_EXPECTS(
                        result[jss::engine_result] == "temINVALID",
                        result[jss::engine_result].asString());
                };

                json::Value const single{json::ValueType::Object};
                json::Value multi{json::ValueType::Object};
                {
                    json::Value signer{json::ValueType::Object};
                    signer[sfAccount.jsonName] = lender.human();
                    signer[sfSigningPubKey.jsonName] = strHex(lender.pk().slice());
                    signer[sfTxnSignature.jsonName] = "";
                    json::Value wrapper{json::ValueType::Object};
                    wrapper[sfSigner.jsonName] = signer;
                    multi[sfSigners.jsonName].append(wrapper);
                }
                for (bool const withCounterparty : {false, true})
                {
                    simulate(single, withCounterparty);
                    simulate(multi, withCounterparty);
                }
            }

            // preflightCheckSigningKey() failure:
            // can it happen? the signature is checked before transactor
            // executes

            JTx const tx = env.jt(
                set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                Sig(sfCounterpartySignature, lender),
                loanSetFee);
            STTx local = *tx.stx;
            auto counterpartySig = local.getFieldObject(sfCounterpartySignature);
            auto badPubKey = counterpartySig.getFieldVL(sfSigningPubKey);
            badPubKey[20] ^= 0xAA;
            counterpartySig.setFieldVL(sfSigningPubKey, badPubKey);
            local.setFieldObject(sfCounterpartySignature, counterpartySig);
            json::Value jvResult;
            jvResult[jss::tx_blob] = strHex(local.getSerializer().slice());
            auto res = env.rpc("json", "submit", to_string(jvResult))["result"];
            BEAST_EXPECT(
                res[jss::error] == "invalidTransaction" && !res.isMember(jss::error_code) &&
                res[jss::error_message].isNull() &&
                res[jss::error_exception] ==
                    "fails local checks: Counterparty: Invalid signature.");
        });

        // preclaim:
        testWrapper([&](Env& env,
                        BrokerInfo const& brokerInfo,
                        jtx::Fee const& loanSetFee,
                        Number const& debtMaximumRequest) {
            // canAddHoldingFailure (IOU only, if MPT doesn't have
            // MPTCanTransfer set, then can't create Vault/LoanBroker,
            // and LoanSet will fail with different error
            env(fclear(issuer, asfDefaultRipple));
            env.close();
            env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                Sig(sfCounterpartySignature, lender),
                loanSetFee,
                Ter(terNO_RIPPLE));
        });

        // doApply:
        testWrapper([&](Env& env,
                        BrokerInfo const& brokerInfo,
                        jtx::Fee const& loanSetFee,
                        Number const& debtMaximumRequest) {
            auto const amt =
                env.balance(borrower) - accountReserve(*env.current(), borrower.id(), env.journal);
            env(pay(borrower, issuer, amt));

            // tecINSUFFICIENT_RESERVE
            env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                Sig(sfCounterpartySignature, lender),
                loanSetFee,
                Ter(tecINSUFFICIENT_RESERVE));

            // addEmptyHolding failure
            env(pay(issuer, borrower, amt));
            env(fset(issuer, asfGlobalFreeze));
            env.close();

            env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                Sig(sfCounterpartySignature, lender),
                loanSetFee,
                Ter(tecFROZEN));
        });
    }

    void
    testInvalidLoanDelete()
    {
        testcase("Invalid LoanDelete");
        using namespace jtx;
        using namespace loan;

        // preflight: temINVALID, LoanID == zero
        {
            Account const alice{"alice"};
            Env env(*this);
            env.fund(XRP(1'000), alice);
            env.close();
            env(del(alice, beast::kZero), Ter(temINVALID));
        }
    }

    void
    testInvalidLoanManage()
    {
        testcase("Invalid LoanManage");
        using namespace jtx;
        using namespace loan;

        // preflight: temINVALID, LoanID == zero
        {
            Account const alice{"alice"};
            Env env(*this);
            env.fund(XRP(1'000), alice);
            env.close();
            env(manage(alice, beast::kZero, tfLoanDefault), Ter(temINVALID));
        }
    }

    void
    testInvalidLoanPay()
    {
        testcase("Invalid LoanPay");
        using namespace jtx;
        using namespace loan;

        // preflight: temINVALID, LoanID == zero. The simulate RPC estimates
        // the fee before preflight runs, so calculateBaseFee must tolerate a
        // zero LoanID instead of reading a zero key from the ledger.
        {
            Account const alice{"alice"};
            Env env(*this);
            env.fund(XRP(1'000), alice);
            env.close();
            json::Value params;
            params[jss::tx_json] = pay(alice, beast::kZero, XRP(100).value());

            auto const result = env.rpc("json", "simulate", to_string(params))[jss::result];

            BEAST_EXPECT(result[jss::engine_result] == "temINVALID");
        }

        Account const lender{"lender"};
        Account const issuer{"issuer"};
        Account const borrower{"borrower"};
        auto const iou = issuer["IOU"];

        // preclaim
        Env env(*this);
        env.fund(XRP(1'000), lender, issuer, borrower);
        env(trust(lender, iou(10'000'000)));
        env(pay(issuer, lender, iou(5'000'000)));
        BrokerInfo brokerInfo{createVaultAndBroker(env, issuer["IOU"], lender)};

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        STAmount const debtMaximumRequest = brokerInfo.asset(1'000).value();
        // A nonzero fee makes the deep-frozen broker payee below reject the payment.
        STAmount const serviceFee = brokerInfo.asset(1).value();
        STAmount const paymentAmount = debtMaximumRequest + serviceFee;

        // The loan proceeds alone don't cover the service fees.
        env(trust(borrower, iou(10'000)));
        env(pay(issuer, borrower, iou(100)));

        env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
            Sig(sfCounterpartySignature, lender),
            kLoanServiceFee(serviceFee),
            loanSetFee);

        env.close();

        std::uint32_t const loanSequence = 1;
        auto const loanKeylet =
            keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(loanSequence));

        env(fset(issuer, asfGlobalFreeze));
        env.close();

        // preclaim: tecFROZEN
        env(pay(borrower, loanKeylet.key, paymentAmount), Ter(tecFROZEN));
        env.close();

        env(fclear(issuer, asfGlobalFreeze));
        env.close();

        auto const pseudoBroker = [&] -> std::optional<Account> {
            if (auto const brokerSle = env.le(keylet::loanBroker(brokerInfo.brokerID));
                BEAST_EXPECT(brokerSle))
            {
                return Account{"pseudo", brokerSle->at(sfAccount)};
            }

            return std::nullopt;
        }();
        if (!pseudoBroker)
            return;

        // Lender and pseudoaccount must both be frozen
        env(trust(issuer, lender["IOU"](1'000), lender, tfSetFreeze | tfSetDeepFreeze));
        env(trust(
            issuer, (*pseudoBroker)["IOU"](1'000), *pseudoBroker, tfSetFreeze | tfSetDeepFreeze));
        env.close();

        // doApply: tecFROZEN due to deep frozen
        env(pay(borrower, loanKeylet.key, paymentAmount), Ter(tecFROZEN));
        env.close();

        // Only one needs to be unfrozen
        env(trust(issuer, lender["IOU"](1'000), tfClearFreeze | tfClearDeepFreeze));
        env.close();

        // The payment is late by this point. With fixCleanup3_4_0,
        // isPaymentLate() uses a strict (Exclusive) comparison, so advance
        // one more ledger close to be sure the due date instant itself has
        // passed, not merely reached.
        env.close();

        env(pay(borrower, loanKeylet.key, paymentAmount), Ter(tecEXPIRED));
        env.close();
        env(pay(borrower, loanKeylet.key, paymentAmount, tfLoanLatePayment));
        env.close();

        // preclaim: tecKILLED
        // note that tecKILLED in loanMakePayment()
        // doesn't happen because of the preclaim check.
        env(pay(borrower, loanKeylet.key, paymentAmount), Ter(tecKILLED));
    }

    void
    testRequireAuth()
    {
        testcase("Require Auth - Implicit Pseudo-account authorization");
        using namespace jtx;
        using namespace loan;
        Account const lender{"lender"};
        Account const issuer{"issuer"};
        Account const borrower{"borrower"};
        Env env(*this);

        env.fund(XRP(100'000), issuer, lender, borrower);
        env.close();

        auto asset = MPTTester({
            .env = env,
            .issuer = issuer,
            .holders = {lender, borrower},
            .flags = kMptDexFlags | tfMPTRequireAuth | tfMPTCanClawback | tfMPTCanLock,
            .authHolder = true,
        });

        env(pay(issuer, lender, asset(5'000'000)));
        BrokerInfo brokerInfo{createVaultAndBroker(env, asset, lender)};

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        STAmount const debtMaximumRequest = brokerInfo.asset(1'000).value();

        auto const forUnauthAuth = [&](auto&& doTx) {
            for (auto const flag : {tfMPTUnauthorize, 0u})
            {
                asset.authorize({.account = issuer, .holder = borrower, .flags = flag});
                env.close();
                doTx(flag == 0);
                env.close();
            }
        };

        // Can't create a loan if the borrower is not authorized
        forUnauthAuth([&](bool authorized) {
            auto const err = !authorized ? Ter(tecNO_AUTH) : Ter(tesSUCCESS);
            env(set(borrower, brokerInfo.brokerID, debtMaximumRequest),
                Sig(sfCounterpartySignature, lender),
                loanSetFee,
                err);
        });

        static constexpr std::uint32_t kLoanSequence = 1;
        auto const loanKeylet =
            keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(kLoanSequence));

        // Can't loan pay if the borrower is not authorized
        forUnauthAuth([&](bool authorized) {
            auto const err = !authorized ? Ter(tecNO_AUTH) : Ter(tesSUCCESS);
            env(pay(borrower, loanKeylet.key, debtMaximumRequest), err);
        });
    }

    void
    testLimitExceeded()
    {
        testcase("RIPD-4125 - overpayment");

        using namespace jtx;

        Account const issuer("issuer");
        Account const lender("lender");
        Account const borrower("borrower");

        BrokerParameters const brokerParams{
            .vaultDeposit = 100'000,
            .debtMax = 0,
            .coverRateMin = TenthBips32{0},
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };
        LoanParameters const loanParams{
            .account = lender,
            .counter = borrower,
            .principalRequest = Number{200000, -6},
            .interest = TenthBips32{50000},
            .payTotal = 3,
            .payInterval = 200,
            .gracePd = 60,
            .flags = tfLoanOverpayment,
        };

        auto const assetType = AssetType::XRP;

        Env env(*this, makeConfig(), all_, nullptr, beast::Severity::Warning);

        auto loanResult =
            createLoan(env, assetType, brokerParams, loanParams, issuer, lender, borrower);

        if (BEAST_EXPECT(loanResult); !loanResult.has_value())
            return;

        auto const broker = std::get<BrokerInfo>(*loanResult);
        auto const loanKeylet = std::get<Keylet>(*loanResult);
        auto const pseudoAcct = std::get<Account>(*loanResult);

        VerifyLoanStatus const verifyLoanStatus(env, broker, pseudoAcct, loanKeylet);

        auto const state = getCurrentState(env, broker, loanKeylet);

        env(loan::pay(
            borrower,
            loanKeylet.key,
            STAmount{broker.asset, state.periodicPayment * 3 / 2 + 1},
            tfLoanOverpayment));
        env.close();

        PaymentParameters const paymentParams{
            .showStepBalances = false,
            .validateBalances = true,
        };

        makeLoanPayments(
            env,
            broker,
            loanParams,
            loanKeylet,
            verifyLoanStatus,
            issuer,
            lender,
            borrower,
            paymentParams);
    }

    void
    testWrongMaxDebtBehavior(FeatureBitset features)
    {
        // From FIND-003
        testcase << "Wrong Max Debt Behavior";

        using namespace jtx;
        using namespace std::chrono_literals;
        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};

        BrokerParameters const brokerParams{.debtMax = 0};
        env.fund(XRP(brokerParams.vaultDeposit * 100), issuer, noripple(lender));
        env.close();

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};

        BrokerInfo const broker{createVaultAndBroker(env, xrpAsset, lender, brokerParams)};

        if (auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
            BEAST_EXPECT(brokerSle))
        {
            BEAST_EXPECT(brokerSle->at(sfDebtMaximum) == 0);
        }

        using namespace loan;

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        Number const principalRequest{1, 3};

        // The lender is both the borrower and the counterparty here, but the
        // two roles sign different bytes, so each signature must be made for
        // the field it goes into.
        auto const createJson = env.json(
            set(lender, broker.brokerID, principalRequest),
            Sig(sfCounterpartySignature, lender),
            Fee(loanSetFee));
        env(createJson);

        env.close();
    }

    // Under featureLendingProtocolV1_1 LoanBrokerSet::preclaim rejects
    // attaching a broker to an open-ended vault. VaultCreate itself is
    // not gated by the amendment, so the same open-ended vault can be
    // built under either feature set; only the broker create is
    // amendment-sensitive. Cover both branches: LP V1.1 disabled lets
    // the broker create succeed, LP V1.1 enabled rejects it. The gate
    // only fires on the create path; existing brokers keep working.
    void
    testLoanBrokerRequiresClosedEndedVault()
    {
        testcase("LoanBrokerSet requires closed-ended vault under LP V1.1");
        using namespace jtx;

        Account const owner{"lp11_owner"};

        auto const build = [&](FeatureBitset features,
                               TER expected,
                               std::optional<TER> updateExpected = std::nullopt) {
            Env env(*this, features);
            env.fund(XRP(1'000), owner);
            env.close();

            Vault const vault{env};
            auto [tx, vaultKeylet] = vault.create({.owner = owner, .asset = xrpIssue()});
            env(tx);
            env.close();
            env(vault.deposit({.depositor = owner, .id = vaultKeylet.key, .amount = XRP(100)}));
            env.close();

            auto const brokerKeylet =
                keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
            env(loan_broker::set(owner, vaultKeylet.key), Ter(expected));
            env.close();

            // The create-path gate is the only new check; updates to an
            // existing broker on the same open-ended vault are not
            // affected. Only exercise the update path when the create
            // succeeded (so there is a broker to update).
            if (updateExpected && expected == tesSUCCESS)
            {
                env(loan_broker::set(owner, vaultKeylet.key),
                    loan_broker::kLoanBrokerId(brokerKeylet.key),
                    loan_broker::kDebtMaximum(XRP(1'000).value()),
                    Ter(*updateExpected));
                env.close();
            }
        };

        // Baseline: LP V1.1 disabled -> open-ended vault + broker succeeds.
        build(all_, tesSUCCESS, tesSUCCESS);

        // LP V1.1 enabled -> open-ended vault + broker rejected on create.
        build(all_ | featureLendingProtocolV1_1, tecNO_PERMISSION);
    }

    void
    testOverpaymentChargesConsumeOverpayment(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_5_0];
        testcase(
            std::string("LoanSet rejects overpayment charges of 100% or more, fixCleanup3_5_0 ") +
            (fixEnabled ? "enabled" : "disabled"));

        using namespace jtx;
        using namespace lending;
        using namespace loan;

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        Env env(*this, features);
        env.fund(XRP(100'000'000), lender, borrower);
        env.close();

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerInfo const broker{createVaultAndBroker(env, xrpAsset, lender)};
        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        Number const principal = broker.asset(100).value();

        auto const loanSet =
            [&](std::uint32_t flags, TenthBips32 interestRate, TenthBips32 fee, TER expected) {
                env(set(borrower, broker.brokerID, principal, flags),
                    Sig(sfCounterpartySignature, lender),
                    kOverpaymentInterestRate(interestRate),
                    kOverpaymentFee(fee),
                    loanSetFee,
                    Ter(expected));
                env.close();
            };

        TER const rejected = fixEnabled ? TER{temINVALID} : TER{tesSUCCESS};

        // Interest and fee together take the whole overpayment.
        loanSet(tfLoanOverpayment, percentageToTenthBips(50), percentageToTenthBips(50), rejected);
        loanSet(tfLoanOverpayment, TenthBips32{0}, kMaxOverpaymentFee, rejected);
        loanSet(tfLoanOverpayment, kMaxOverpaymentInterestRate, TenthBips32{0}, rejected);
        loanSet(tfLoanOverpayment, kMaxOverpaymentInterestRate, kMaxOverpaymentFee, rejected);

        // Just below 100% leaves part of the overpayment for principal.
        loanSet(tfLoanOverpayment, percentageToTenthBips(50), TenthBips32{49'999}, TER{tesSUCCESS});

        // Without tfLoanOverpayment the rates are never used.
        loanSet(0, kMaxOverpaymentInterestRate, kMaxOverpaymentFee, TER{tesSUCCESS});

        if (fixEnabled)
            return;

        // Before the fix such a loan is created, and LoanPay succeeds but ignores the
        // overpayment, so principal only drops by the scheduled amount.
        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(brokerSle))
            return;
        Keylet const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        env(set(borrower, broker.brokerID, principal, tfLoanOverpayment),
            Sig(sfCounterpartySignature, lender),
            kOverpaymentInterestRate(percentageToTenthBips(50)),
            kOverpaymentFee(percentageToTenthBips(50)),
            kPaymentTotal(4),
            loanSetFee);
        env.close();

        auto const before = getCurrentState(env, broker, loanKeylet);
        env(
            pay(borrower,
                loanKeylet.key,
                STAmount{broker.asset, before.periodicPayment * 3 / 2},
                tfLoanOverpayment));
        env.close();

        auto const after = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(after.paymentRemaining == before.paymentRemaining - 1);
        BEAST_EXPECT(
            after.principalOutstanding == before.principalOutstanding - before.periodicPayment);
    }

    // A LoanSet without a Counterparty takes the counter-signer from the LoanBroker. When the
    // LoanBroker does not exist, that is a ledger-state failure like any other missing object,
    // not a malformed transaction.
    void
    testLoanSetMissingBroker(FeatureBitset features)
    {
        bool const fixEnabled = features[fixLendingProtocolV1_2];
        testcase(
            std::string("LoanSet for a missing LoanBroker, fixLendingProtocolV1_2 ") +
            (fixEnabled ? "enabled" : "disabled"));

        using namespace jtx;
        using namespace loan;

        Account const lender{"lender"};
        Account const evan{"evan"};

        Env env(*this, features);
        env.fund(XRP(10'000), lender, evan);
        env.close();

        uint256 const missingBroker =
            keylet::loanBroker(lender.id(), SeqProxy::rawSequence(12'345)).key;
        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        auto const baseFee = env.current()->fees().base;

        // A tec result uses a sequence number and pays the fee; the others do neither.
        auto const submit = [&](TER expected, auto const&... args) {
            auto const seqBefore = env.seq(lender);
            auto const xrpBefore = env.balance(lender, XRP);
            bool const claimed = isTecClaim(expected);
            env(set(lender, missingBroker, Number{100}), args..., loanSetFee, Ter(expected));
            env.close();
            BEAST_EXPECT(env.seq(lender) == seqBefore + (claimed ? 1u : 0u));
            BEAST_EXPECT(
                env.balance(lender, XRP) == xrpBefore - (claimed ? drops(2 * baseFee) : drops(0)));
        };

        TER const noCounterparty = fixEnabled ? TER{tecNO_ENTRY} : TER{temBAD_SIGNER};
        // No Counterparty. Nobody can be the right counter-signer, so who signed does not
        // matter.
        submit(noCounterparty, Sig(sfCounterpartySignature, evan));
        submit(noCounterparty, Sig(sfCounterpartySignature, lender));
        // Repeated. Before the fix the malformed result used no sequence number, so this is the
        // first transaction again, and it is refused as one already known to be bad.
        submit(
            fixEnabled ? TER{tecNO_ENTRY} : TER{temBAD_SIGNATURE},
            Sig(sfCounterpartySignature, evan));
        // With a Counterparty the signature is checked against it, under both sets of rules.
        submit(tecNO_ENTRY, kCounterparty(evan), Sig(sfCounterpartySignature, evan));
        submit(tefBAD_AUTH, kCounterparty(evan), Sig(sfCounterpartySignature, lender));

        // The same signed transaction submitted twice over RPC. A malformed result marks the
        // transaction as bad, so the second submission is refused for a different reason.
        {
            auto const jtx = env.jt(
                set(lender, missingBroker, Number{100}),
                Sig(sfCounterpartySignature, evan),
                loanSetFee);
            Serializer s;
            jtx.stx->add(s);
            auto const first = env.rpc("submit", strHex(s.slice()))[jss::result];
            auto const second = env.rpc("submit", strHex(s.slice()))[jss::result];
            BEAST_EXPECTS(
                first[jss::engine_result] == transToken(noCounterparty),
                first[jss::engine_result].asString());
            BEAST_EXPECTS(
                second[jss::engine_result] == (fixEnabled ? "tefPAST_SEQ" : "temBAD_SIGNATURE"),
                second[jss::engine_result].asString());
            env.close();
        }
    }

    void
    runAmendmentIndependent()
    {
        testDisabled();
        for (auto const kind : {VaultKind::OpenEnded, VaultKind::ClosedEnded})
            testInvalidLoanSet(kind);
        testInvalidLoanDelete();
        testInvalidLoanManage();
        testInvalidLoanPay();
        testRequireAuth();
        testLimitExceeded();
        testLoanBrokerRequiresClosedEndedVault();
    }

    // Tests run under each entry in amendmentCombinations().
    void
    runAmendmentSensitive(FeatureBitset features)
    {
        testWrongMaxDebtBehavior(features);
    }

public:
    void
    run() override
    {
        runAmendmentIndependent();
        for (auto const& features : jtx::amendmentCombinations(
                 {fixCleanup3_1_3, fixCleanup3_2_0, featureMPTokensV2}, all_))
            runAmendmentSensitive(features);
        for (auto const& features : {all_, all_ - fixCleanup3_5_0})
            testOverpaymentChargesConsumeOverpayment(features);
        for (auto const& features : {all_, all_ - fixLendingProtocolV1_2})
            testLoanSetMissingBroker(features);
    }
};

BEAST_DEFINE_TESTSUITE(LoanValidation, tx, xrpl);

}  // namespace xrpl::test
