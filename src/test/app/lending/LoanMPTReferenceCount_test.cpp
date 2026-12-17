#include <test/app/lending/LoanManageFixedPrecisionBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/fee.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/tags.h>
#include <test/jtx/ter.h>
#include <test/jtx/vault.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/Sandbox.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace xrpl {

// The count of loans that an MPT issuance carries. LoanSet adds to it, the LoanPay that
// pays a loan off or the LoanManage that defaults it takes from it, and
// MPTokenIssuanceDestroy is refused while it is not zero.
class LoanMPTReferenceCount_test : public LoanManageFixedPrecisionBase
{
    // An MPT that its issuer can lock and claw back, with the borrower's 1'000 of it
    // in the owner's vault, and a broker on that vault that asks for no cover.
    struct MPTLendingSetup
    {
        test::jtx::Account issuer;
        test::jtx::Account owner;
        test::jtx::Account borrower;
        test::jtx::PrettyAsset asset;
        test::jtx::MPTTester mpt;
        LendingFixture fixture;
    };

    static MPTLendingSetup
    createMPTLendingSetup(test::jtx::Env& env)
    {
        using namespace test::jtx;

        auto const [issuer, owner, borrower, asset] = setupMpt(
            env,
            {
                .maxAmt = 100'000,
                .withDepositor = true,
                .holderFunds = 1'000,
                .clawback = true,
                .lock = true,
            });
        return {
            .issuer = issuer,
            .owner = owner,
            .borrower = borrower,
            .asset = asset,
            .mpt = MPTTester{env, issuer, asset.raw().get<MPTIssue>().getMptID()},
            .fixture = setupLendingVault(env, owner, borrower, asset, 1'000),
        };
    }

    // The amendments of a FixedPrecision vault, and of a vault that is not one. Both
    // have the fix, but only the loans of the FixedPrecision vault are counted.
    struct VaultFeatures
    {
        std::string name;
        FeatureBitset features;
    };

    static std::array<VaultFeatures, 2>
    vaultFeatures()
    {
        return {
            {
                {.name = "FixedPrecision", .features = features()},
                {.name = "not FixedPrecision", .features = features() - fixCleanup3_4_0},
            },
        };
    }

    // The count on the issuance, or nullopt when the issuance is gone. An issuance
    // without the field counts zero.
    static std::optional<std::uint64_t>
    referenceCount(test::jtx::Env& env, test::jtx::MPTTester const& mpt)
    {
        auto const issuance = env.le(keylet::mptokenIssuance(mpt.issuanceID()));
        if (!issuance)
            return std::nullopt;
        return issuance->at(sfReferenceCount);
    }

    // Lends the whole vault, has the loan repaid and sends every token back to
    // the issuer. The loan is not deleted.
    static Keylet
    repayLoanAndReturnTokensToIssuer(test::jtx::Env& env, MPTLendingSetup const& setup)
    {
        using namespace test::jtx;

        auto const loanKeylet = openLoan(env, setup.fixture, 1'000, 1);
        env(loan::pay(setup.borrower, loanKeylet.key, setup.asset(1'000)));
        env.close();
        // The vault is closed-ended, so the deposit can only be withdrawn after RedemptionDate.
        env.close(setup.fixture.redemptionDate + std::chrono::seconds{1});
        env(test::jtx::Vault::withdraw({
            .depositor = setup.borrower,
            .id = setup.fixture.vaultKeylet.key,
            .amount = setup.asset(1'000),
        }));
        env(pay(setup.borrower, setup.issuer, setup.asset(1'000)));
        env.close();
        return loanKeylet;
    }

    // Lends the whole vault, has every token sent back to the issuer and
    // defaults the loan once its grace period is over. The loan is not deleted.
    Keylet
    defaultLoanAndReturnTokensToIssuer(test::jtx::Env& env, MPTLendingSetup const& setup)
    {
        using namespace test::jtx;

        auto const loanKeylet = openLoan(env, setup.fixture, 1'000, 1);
        env(pay(setup.borrower, setup.issuer, setup.asset(1'000)));
        env.close();
        defaultAfterGrace(env, setup.owner, loanKeylet);
        return loanKeylet;
    }

    /**
     * The borrower sends every borrowed token back to the issuer, so nothing is
     * outstanding and only the loan's reference keeps the issuance from being destroyed.
     */
    void
    testMPTIssuanceDestroyWithOutstandingLoan()
    {
        testcase("MPT issuance destroy with an outstanding loan");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 1);
        env(pay(borrower, issuer, asset(1'000)));
        env.close();

        mpt.destroy({.err = tecHAS_OBLIGATIONS});
        env.close();

        BEAST_EXPECT(referenceCount(env, mpt) == 1);
        BEAST_EXPECT(env.le(loanKeylet) != nullptr);
    }

    /**
     * Only the loans of a FixedPrecision vault are counted. A loan of another vault leaves
     * the issuance alone, with the amendment on as well: it does not stop
     * MPTokenIssuanceDestroy, and its default has no reference to release.
     */
    void
    testLoanOutsideFixedPrecisionVaultIsNotCounted()
    {
        testcase("MPT loan of a vault that is not FixedPrecision is not counted");
        using namespace test::jtx;

        Env env(*this, features() - fixCleanup3_4_0);
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 1);
        BEAST_EXPECT(referenceCount(env, mpt) == 0);
        env(pay(borrower, issuer, asset(1'000)));
        env.close();

        mpt.destroy();
        env.close();
        BEAST_EXPECT(!referenceCount(env, mpt));

        defaultAfterGrace(env, owner, loanKeylet);
        auto const loan = env.le(loanKeylet);
        BEAST_EXPECT(loan && loan->at(sfPaymentRemaining) == 0);
    }

    /**
     * The issuer borrows the whole vault. Tokens that reach the issuer are
     * redeemed, so LoanSet alone leaves nothing outstanding while the loan is owed.
     */
    void
    testMPTIssuanceDestroyWithIssuerAsBorrower()
    {
        testcase("MPT issuance destroy with the issuer as the borrower");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        openLoan(env, fixture, 1'000, 1, {.borrower = issuer});

        mpt.destroy({.err = tecHAS_OBLIGATIONS});
        env.close();

        BEAST_EXPECT(referenceCount(env, mpt) == 1);
    }

    /**
     * The broker owner borrows from its own broker and sends the tokens back to
     * the issuer. A self-loan is counted like any other loan.
     */
    void
    testMPTIssuanceDestroyWithSelfLoan()
    {
        testcase("MPT issuance destroy with a self-loan");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        openLoan(env, fixture, 1'000, 1, {.borrower = owner});
        env(pay(owner, issuer, asset(1'000)));
        env.close();

        mpt.destroy({.err = tecHAS_OBLIGATIONS});
        env.close();

        BEAST_EXPECT(referenceCount(env, mpt) == 1);
    }

    /**
     * The issuer claws the borrowed tokens back, which leaves nothing
     * outstanding. The loan is still owed, so the issuance stays. The issuer has no way
     * to end the loan: only the broker owner can default it, and the issuance can be
     * destroyed after that.
     */
    void
    testMPTIssuanceDestroyAfterClawback()
    {
        testcase("MPT issuance destroy after the issuer claws the loan back");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 1);
        mpt.claw(issuer, borrower, 1'000);
        env.close();

        mpt.destroy({.err = tecHAS_OBLIGATIONS});
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 1);

        closePastGrace(env, loanKeylet);
        env(loan::manage(issuer, loanKeylet.key, tfLoanDefault), Ter(tecNO_PERMISSION));
        env(loan::del(issuer, loanKeylet.key), Ter(tecHAS_OBLIGATIONS));
        mpt.destroy({.err = tecHAS_OBLIGATIONS});
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 1);

        env(loan::manage(owner, loanKeylet.key, tfLoanDefault));
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 0);
        mpt.destroy();
        env.close();
        BEAST_EXPECT(!referenceCount(env, mpt));
    }

    // An impaired loan is still owed, so it stays counted until it is defaulted.
    void
    testMPTIssuanceDestroyWithImpairedLoan()
    {
        testcase("MPT issuance destroy with an impaired loan");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 1);
        env(pay(borrower, issuer, asset(1'000)));
        env.close();
        impairWhenLate(env, owner, loanKeylet);

        mpt.destroy({.err = tecHAS_OBLIGATIONS});
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 1);

        defaultAfterGrace(env, owner, loanKeylet);
        BEAST_EXPECT(referenceCount(env, mpt) == 0);
    }

    // A payment that leaves payments remaining does not release the loan's reference.
    void
    testLoanPayKeepsCountOfUnfinishedLoan()
    {
        testcase("LoanPay keeps a loan with payments remaining counted");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 2);

        env(loan::pay(borrower, loanKeylet.key, asset(500)));
        env.close();

        auto const loan = env.le(loanKeylet);
        BEAST_EXPECT(loan && loan->at(sfPaymentRemaining) == 1);
        BEAST_EXPECT(referenceCount(env, mpt) == 1);

        env(loan::pay(borrower, loanKeylet.key, asset(500)));
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 0);
    }

    /**
     * The last LoanPay releases the reference. The loan is not deleted, and
     * the issuance can be destroyed once no token is outstanding. LoanDelete, and
     * the broker and vault deletes, then work without the issuance.
     */
    void
    testMPTIssuanceDestroyWithRepaidLoan()
    {
        using namespace test::jtx;

        for (auto const& [name, features] : vaultFeatures())
        {
            testcase("MPT issuance destroy with a repaid loan that is not deleted, " + name);

            Env env(*this, features);
            auto setup = createMPTLendingSetup(env);
            auto const loanKeylet = repayLoanAndReturnTokensToIssuer(env, setup);
            auto const issuance = env.le(keylet::mptokenIssuance(setup.mpt.issuanceID()));
            BEAST_EXPECT(issuance && !issuance->isFieldPresent(sfReferenceCount));

            setup.mpt.destroy();
            env.close();
            BEAST_EXPECT(!referenceCount(env, setup.mpt));

            env(loan::del(setup.borrower, loanKeylet.key));
            env(loan_broker::del(setup.owner, setup.fixture.brokerKeylet.key));
            env(test::jtx::Vault::del({.owner = setup.owner, .id = setup.fixture.vaultKeylet.key}));
            env.close();

            BEAST_EXPECT(env.le(loanKeylet) == nullptr);
            BEAST_EXPECT(env.le(setup.fixture.brokerKeylet) == nullptr);
            BEAST_EXPECT(env.le(setup.fixture.vaultKeylet) == nullptr);
        }
    }

    /**
     * The default releases the reference. A default with no cover empties the vault
     * while the borrower still holds the shares of its deposit. The owner burns them
     * with VaultClawback and can then delete the vault.
     */
    void
    testMPTIssuanceDestroyWithDefaultedLoan()
    {
        using namespace test::jtx;

        for (auto const& [name, features] : vaultFeatures())
        {
            testcase("MPT issuance destroy with a defaulted loan that is not deleted, " + name);

            Env env(*this, features);
            auto setup = createMPTLendingSetup(env);
            auto const loanKeylet = defaultLoanAndReturnTokensToIssuer(env, setup);
            auto const issuance = env.le(keylet::mptokenIssuance(setup.mpt.issuanceID()));
            BEAST_EXPECT(issuance && !issuance->isFieldPresent(sfReferenceCount));

            setup.mpt.destroy();
            env.close();
            BEAST_EXPECT(!referenceCount(env, setup.mpt));

            env(loan::del(setup.owner, loanKeylet.key));
            env(loan_broker::del(setup.owner, setup.fixture.brokerKeylet.key));
            env(test::jtx::Vault::clawback({
                .issuer = setup.owner,
                .id = setup.fixture.vaultKeylet.key,
                .holder = setup.borrower,
            }));
            env(test::jtx::Vault::del({.owner = setup.owner, .id = setup.fixture.vaultKeylet.key}));
            env.close();

            BEAST_EXPECT(env.le(loanKeylet) == nullptr);
            BEAST_EXPECT(env.le(setup.fixture.brokerKeylet) == nullptr);
            BEAST_EXPECT(env.le(setup.fixture.vaultKeylet) == nullptr);
        }
    }

    // A full early payment ends the loan like its last scheduled payment does.
    void
    testFullPaymentReleasesIssuanceReference()
    {
        testcase("LoanPay full payment takes an MPT loan off the issuance");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 3);

        env(loan::pay(borrower, loanKeylet.key, asset(1'000), tfLoanFullPayment));
        env.close();

        auto const loan = env.le(loanKeylet);
        BEAST_EXPECT(loan && loan->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(referenceCount(env, mpt) == 0);
    }

    // A lock stops the MPT from moving, but a default still releases the reference.
    void
    testDefaultReleasesReferenceOnLockedMPT()
    {
        testcase("LoanManage default takes an MPT loan off a locked issuance");
        using namespace test::jtx;

        Env env(*this, features());
        auto setup = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, setup.fixture, 1'000, 1);
        setup.mpt.set({.account = setup.issuer, .flags = tfMPTLock});
        env.close();
        BEAST_EXPECT(referenceCount(env, setup.mpt) == 1);

        defaultAfterGrace(env, setup.owner, loanKeylet);

        BEAST_EXPECT(referenceCount(env, setup.mpt) == 0);
    }

    void
    testLoanSetCountsLoanOnMPTIssuance()
    {
        testcase("LoanSet counts each MPT loan on the issuance");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);

        openLoan(env, fixture, 500, 1);
        openLoan(env, fixture, 500, 1);

        BEAST_EXPECT(referenceCount(env, mpt) == 2);
    }

    // Every vault of an MPT shares the one count on its issuance.
    void
    testCountOfTwoBrokers()
    {
        testcase("The MPT loans of two brokers are counted on one issuance");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        env(pay(issuer, borrower, asset(1'000)));
        env.close();
        auto const secondFixture = setupLendingVault(env, owner, borrower, asset, 1'000);

        auto const firstLoanKeylet = openLoan(env, fixture, 1'000, 1);
        auto const secondLoanKeylet = openLoan(env, secondFixture, 1'000, 1);
        BEAST_EXPECT(referenceCount(env, mpt) == 2);

        env(loan::pay(borrower, firstLoanKeylet.key, asset(1'000)));
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 1);

        // The other loan is still owed, whatever happens to the first one.
        env(loan::del(borrower, firstLoanKeylet.key));
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 1);

        env(loan::pay(borrower, secondLoanKeylet.key, asset(1'000)));
        env.close();
        auto const issuance = env.le(keylet::mptokenIssuance(mpt.issuanceID()));
        BEAST_EXPECT(issuance && !issuance->isFieldPresent(sfReferenceCount));
    }

    // The last loan to end removes the field, and the next LoanSet must add it back.
    void
    testLoanSetCountsLoanAfterLastLoanEnded()
    {
        testcase("LoanSet counts an MPT loan after the last one was paid off");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const firstLoanKeylet = openLoan(env, fixture, 500, 1);
        env(loan::pay(borrower, firstLoanKeylet.key, asset(500)));
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 0);

        openLoan(env, fixture, 500, 1);
        BEAST_EXPECT(referenceCount(env, mpt) == 1);

        // Deleting the paid off loan does not touch the count of the open one.
        env(loan::del(borrower, firstLoanKeylet.key));
        env.close();
        BEAST_EXPECT(referenceCount(env, mpt) == 1);
    }

    // Each inner LoanSet of a Batch is counted, and the invariants check it on its own.
    void
    testLoanSetCountsLoansInBatch()
    {
        testcase("LoanSet counts each MPT loan of a Batch");
        using namespace test::jtx;

        // LoanSet is a Batch inner transaction only with featureLendingProtocolV1_3.
        Env env(*this, testableAmendments());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const borrowerSeq = env.seq(borrower);
        auto const makeInnerLoanSet = [&] {
            return env.json(
                loan::set(borrower, fixture.brokerKeylet.key, 500),
                loan::kCounterparty(owner.id()),
                Sig(kNone),
                Fee(kNone),
                Seq(kNone));
        };

        env(batch::outer(borrower, borrowerSeq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
            batch::Inner(makeInnerLoanSet(), borrowerSeq + 1),
            batch::Inner(makeInnerLoanSet(), borrowerSeq + 2),
            batch::Sig(owner));
        env.close();

        BEAST_EXPECT(referenceCount(env, mpt) == 2);
    }

    // Without the amendment nothing is counted and the issuance can still be destroyed.
    void
    testAmendmentDisabled()
    {
        testcase("MPT loans are not counted without fixLendingProtocolV1_2");
        using namespace test::jtx;

        Env env(*this, features() - fixLendingProtocolV1_2);
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 1);
        BEAST_EXPECT(referenceCount(env, mpt) == 0);
        env(pay(borrower, issuer, asset(1'000)));
        env.close();

        mpt.destroy();
        env.close();

        BEAST_EXPECT(!referenceCount(env, mpt));
        BEAST_EXPECT(env.le(loanKeylet) != nullptr);
    }

    /**
     * A loan created before the amendment was never counted. Once the amendment is on,
     * paying it off or defaulting it finds no reference to release and still succeeds,
     * and the loan, broker and vault can be deleted.
     */
    void
    testLoanCreatedBeforeAmendment()
    {
        using namespace test::jtx;

        for (bool const defaulted : {false, true})
        {
            testcase(
                std::string("Loan created before fixLendingProtocolV1_2 is ") +
                (defaulted ? "defaulted" : "paid off"));

            Env env(*this, features() - fixLendingProtocolV1_2);
            auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
            auto const loanKeylet = openLoan(env, fixture, 1'000, 1);
            env.enableFeature(fixLendingProtocolV1_2);
            env.close();
            BEAST_EXPECT(referenceCount(env, mpt) == 0);

            if (defaulted)
            {
                defaultAfterGrace(env, owner, loanKeylet);
            }
            else
            {
                env(loan::pay(borrower, loanKeylet.key, asset(1'000)));
                env.close();
            }
            auto const loan = env.le(loanKeylet);
            BEAST_EXPECT(loan && loan->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(referenceCount(env, mpt) == 0);

            env(loan::del(owner, loanKeylet.key));
            env(loan_broker::del(owner, fixture.brokerKeylet.key));
            env.close();
            BEAST_EXPECT(env.le(loanKeylet) == nullptr);
            BEAST_EXPECT(env.le(fixture.brokerKeylet) == nullptr);
        }
    }

    /**
     * A loan created before the amendment does not stop MPTokenIssuanceDestroy, with the
     * amendment on either. The broker can still default it and delete it afterwards.
     */
    void
    testMPTIssuanceDestroyWithLoanCreatedBeforeAmendment()
    {
        testcase("MPT issuance destroy with a loan created before fixLendingProtocolV1_2");
        using namespace test::jtx;

        Env env(*this, features() - fixLendingProtocolV1_2);
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        auto const loanKeylet = openLoan(env, fixture, 1'000, 1);
        env(pay(borrower, issuer, asset(1'000)));
        env.close();
        env.enableFeature(fixLendingProtocolV1_2);
        env.close();

        mpt.destroy();
        env.close();
        BEAST_EXPECT(!referenceCount(env, mpt));

        defaultAfterGrace(env, owner, loanKeylet);
        auto const loan = env.le(loanKeylet);
        BEAST_EXPECT(loan && loan->at(sfPaymentRemaining) == 0);

        env(loan::del(owner, loanKeylet.key));
        env.close();
        BEAST_EXPECT(env.le(loanKeylet) == nullptr);
    }

    /**
     * A loan created before the amendment and a counted loan share an MPT. The older loan
     * was never counted, so its ending must not release the reference of the counted
     * loan, and the issuance stays until the counted loan ends as well.
     */
    void
    testLoanCreatedBeforeAmendmentKeepsCountOfLaterLoan()
    {
        using namespace test::jtx;

        for (bool const defaulted : {false, true})
        {
            testcase(
                std::string("Loan created before fixLendingProtocolV1_2 is ") +
                (defaulted ? "defaulted" : "paid off") + " next to a counted loan");

            Env env(*this, features() - fixLendingProtocolV1_2);
            auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
            // The older loan is not due before the second vault is set up.
            auto const olderLoanKeylet =
                openLoan(env, fixture, 1'000, 1, {.paymentInterval = 10'000});
            env.enableFeature(fixLendingProtocolV1_2);
            env.close();

            // A vault created with the amendment is FixedPrecision, and its loan is counted.
            env(pay(issuer, borrower, asset(1'000)));
            env.close();
            auto const countedFixture = setupLendingVault(env, owner, borrower, asset, 1'000);
            auto const countedLoanKeylet = openLoan(env, countedFixture, 1'000, 1);
            BEAST_EXPECT(referenceCount(env, mpt) == 1);

            if (defaulted)
            {
                // Nothing is outstanding, so only the count keeps the issuance.
                env(pay(borrower, issuer, asset(2'000)));
                env.close();
                defaultAfterGrace(env, owner, olderLoanKeylet);
                auto const issuance = env.le(keylet::mptokenIssuance(mpt.issuanceID()));
                BEAST_EXPECT(issuance && issuance->at(sfOutstandingAmount) == 0);
            }
            else
            {
                env(loan::pay(borrower, olderLoanKeylet.key, asset(1'000)));
                env.close();
            }
            auto const olderLoan = env.le(olderLoanKeylet);
            BEAST_EXPECT(olderLoan && olderLoan->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(referenceCount(env, mpt) == 1);

            mpt.destroy({.err = tecHAS_OBLIGATIONS});
            env.close();
            BEAST_EXPECT(referenceCount(env, mpt) == 1);

            if (defaulted)
            {
                defaultAfterGrace(env, owner, countedLoanKeylet);
                BEAST_EXPECT(referenceCount(env, mpt) == 0);
                mpt.destroy();
                env.close();
                BEAST_EXPECT(!referenceCount(env, mpt));
            }
            else
            {
                env(loan::pay(borrower, countedLoanKeylet.key, asset(1'000)));
                env.close();
                BEAST_EXPECT(referenceCount(env, mpt) == 0);
            }
        }
    }

    // The results of the two helpers that the lending transactions never run into.
    void
    testIssuanceReferenceHelpers()
    {
        testcase("Issuance reference helpers");
        using namespace test::jtx;

        Env env(*this, features());
        auto [issuer, owner, borrower, asset, mpt, fixture] = createMPTLendingSetup(env);
        MPTIssue const issue = asset.raw().get<MPTIssue>();
        MPTIssue const missingIssue{makeMptID(1, Account{"nobody"}.id())};
        auto const issuanceKeylet = keylet::mptokenIssuance(issue.getMptID());
        Sandbox sb(env.current().get(), TapNone);

        BEAST_EXPECT(addIssuanceReference(sb, missingIssue) == tecOBJECT_NOT_FOUND);
        BEAST_EXPECT(removeIssuanceReference(sb, missingIssue) == tecINTERNAL);
        // There is no reference to release.
        BEAST_EXPECT(removeIssuanceReference(sb, issue) == tecINTERNAL);

        BEAST_EXPECT(isTesSuccess(addIssuanceReference(sb, issue)));
        BEAST_EXPECT(sb.read(issuanceKeylet)->at(sfReferenceCount) == 1);
        BEAST_EXPECT(isTesSuccess(removeIssuanceReference(sb, issue)));
        BEAST_EXPECT(!sb.read(issuanceKeylet)->isFieldPresent(sfReferenceCount));

        // The count does not wrap around.
        auto const issuance = sb.peek(issuanceKeylet);
        issuance->at(sfReferenceCount) = std::numeric_limits<std::uint64_t>::max();
        sb.update(issuance);
        BEAST_EXPECT(addIssuanceReference(sb, issue) == tecINTERNAL);
    }

public:
    void
    run() override
    {
        testMPTIssuanceDestroyWithOutstandingLoan();
        testMPTIssuanceDestroyWithIssuerAsBorrower();
        testMPTIssuanceDestroyWithSelfLoan();
        testMPTIssuanceDestroyAfterClawback();
        testMPTIssuanceDestroyWithImpairedLoan();
        testLoanPayKeepsCountOfUnfinishedLoan();
        testMPTIssuanceDestroyWithRepaidLoan();
        testMPTIssuanceDestroyWithDefaultedLoan();
        testFullPaymentReleasesIssuanceReference();
        testDefaultReleasesReferenceOnLockedMPT();
        testLoanSetCountsLoanOnMPTIssuance();
        testCountOfTwoBrokers();
        testLoanSetCountsLoanAfterLastLoanEnded();
        testLoanSetCountsLoansInBatch();
        testAmendmentDisabled();
        testLoanCreatedBeforeAmendment();
        testMPTIssuanceDestroyWithLoanCreatedBeforeAmendment();
        testLoanCreatedBeforeAmendmentKeepsCountOfLaterLoan();
        testLoanOutsideFixedPrecisionVaultIsNotCounted();
        testIssuanceReferenceHelpers();
    }
};

BEAST_DEFINE_TESTSUITE(LoanMPTReferenceCount, app, xrpl);

}  // namespace xrpl
