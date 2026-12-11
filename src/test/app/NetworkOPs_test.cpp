#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/manifest.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/txflags.h>
#include <test/jtx/utility.h>
#include <test/overlay/ValidatorTrust.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/ledger/TransactionMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/app/misc/TxQ.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/CanonicalTXSet.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/apply.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

class NetworkOPs_test : public beast::unit_test::Suite
{
public:
    void
    run() override
    {
        testAllBadHeldTransactions();
        testSubmitTransactionPaths();
        testBadSignatureVerdict();
        testTrustRemoved();
        testListNotReceived();

        auto const all = jtx::testableAmendments();
        testPreProcessReferenceVerdict(all);
        testPreProcessReferenceVerdict(all - featureQuantumUOV);
        testApplyBatchOutcomes();
        testNoValidatedLedgerState();
        testFailHardOutOfSync();
        testPoppedTransactionLimit();
        testRoundStartReportsPhase();
        testRoundStartWithoutParent();
    }

    void
    testAllBadHeldTransactions()
    {
        // All transactions are already marked as SF_BAD, and we should be able
        // to handle the case properly without an assertion failure
        testcase("No valid transactions in batch");

        std::string logs;

        {
            using namespace jtx;
            auto const alice = Account{"alice"};
            Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::All};
            env.fund(XRP(1000), alice);
            env.close();

            // Held, so the next close replays a set containing only this transaction.
            auto const jtx = env.jt(ticket::create(alice, 1), Seq(env.seq(alice) + 1), Fee(10));
            auto const transactionId = jtx.stx->getTransactionID();

            env(jtx, Ter(terPRE_SEQ));

            env.app().getHashRouter().setFlags(transactionId, HashRouterFlags::BAD);

            env.close();
        }

        BEAST_EXPECT(logs.contains("No transaction to process!"));
    }

    void
    testSubmitTransactionPaths()
    {
        testcase("submitTransaction paths");
        using namespace jtx;

        // Every log level is on, so that each log statement on these paths
        // runs. The text is not checked.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::All};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto& ops = env.app().getOPs();
        // submitTransaction is asynchronous: wait for its job, then close.
        auto const submitAndClose = [&](std::shared_ptr<STTx const> const& stx) {
            ops.submitTransaction(stx);
            env.app().getJobQueue().rendezvous();
            env.close();
        };

        // Each Payment has its own amount, so that each has its own
        // transaction ID. None of the first four is applied.
        {
            // The server has never been in sync with the network.
            JTx const jt = env.jt(pay(alice, bob, XRP(2)));
            // The close above queued a job that clears the flag, so the job
            // must end before the flag is set.
            env.app().getJobQueue().rendezvous();
            ops.setNeedNetworkLedger();
            ops.submitTransaction(jt.stx);
            env.app().getJobQueue().rendezvous();
            ops.clearNeedNetworkLedger();
            env.close();
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // An inner transaction of a Batch, submitted alone.
            JTx const jt = env.jt(pay(alice, bob, XRP(3)), Txflags(tfInnerBatchTxn));
            submitAndClose(jt.stx);
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // A transaction ID that the HashRouter holds as bad.
            JTx const jt = env.jt(pay(alice, bob, XRP(4)));
            env.app().getHashRouter().setFlags(jt.stx->getTransactionID(), HashRouterFlags::BAD);
            submitAndClose(jt.stx);
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // A signature with changed bits.
            JTx const jt = env.jt(pay(alice, bob, XRP(5)));
            STTx local = *jt.stx;
            auto badSig = local.getFieldVL(sfTxnSignature);
            badSig[20] ^= 0xAA;
            local.setFieldVL(sfTxnSignature, badSig);
            submitAndClose(std::make_shared<STTx const>(local));
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // A valid Payment is applied.
            JTx const jt = env.jt(pay(alice, bob, XRP(1)));
            submitAndClose(jt.stx);
            env.require(Balance(bob, XRP(10'001)));
        }
    }

    void
    testBadSignatureVerdict()
    {
        testcase("Bad signature verdict before fixCleanup3_4_0");
        using namespace jtx;

        Env env{*this, testableAmendments() - fixCleanup3_4_0};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        // Changes bits of the TxnSignature of `jt`, gives the transaction to
        // processTransaction, and returns whether its ID is marked bad.
        auto const markedBad = [&](JTx const& jt) {
            STTx local = *jt.stx;
            auto badSig = local.getFieldVL(sfTxnSignature);
            badSig[20] ^= 0xAA;
            local.setFieldVL(sfTxnSignature, badSig);
            // An STTx keeps the ID of its bytes at construction, so parse the
            // changed bytes to get their ID.
            Serializer s;
            local.add(s);
            SerialIter sit{s.slice()};
            auto const stx = std::make_shared<STTx const>(sit);

            std::string reason;
            auto transaction = std::make_shared<Transaction>(stx, reason, env.app());
            env.app().getOPs().processTransaction(
                transaction, false, true, NetworkOPs::FailHard::No);
            BEAST_EXPECTS(
                transaction->getResult() == temBAD_SIGNATURE, transToken(transaction->getResult()));
            return any(
                env.app().getHashRouter().getFlags(stx->getTransactionID()) & HashRouterFlags::BAD);
        };

        // A transaction with no role signature: the verdict is final.
        BEAST_EXPECT(markedBad(env.jt(pay(alice, bob, XRP(1)))));

        // Before fixCleanup3_4_0 a transaction with a role signature can be
        // valid under the rules that follow, so its ID is not marked bad.
        BEAST_EXPECT(!markedBad(env.jt(
            pay(alice, bob, XRP(2)),
            sponsor::As(bob, spfSponsorFee),
            Sig(sfSponsorSignature, bob))));
        BEAST_EXPECT(!markedBad(env.jt(
            loan::set(alice.id(), UInt256{1}, Number{1}), Sig(sfCounterpartySignature, bob))));

        // No Payment was applied.
        env.close();
        env.require(Balance(bob, XRP(10'000)));
    }

    void
    testTrustRemoved()
    {
        testcase("A validator that leaves the trusted set loses the trust of its validations");
        using namespace jtx;

        Env env{*this};
        Account const validator{"validator", KeyType::Secp256k1};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};

        // The validator is in the trusted set after the round of this close.
        BEAST_EXPECT(env.app().getValidators().load(
            std::nullopt, {toBase58(TokenType::NodePublic, validator.pk())}, {}));
        env.close();
        BEAST_EXPECT(env.app().getValidators().trusted(validator.pk()));

        // The validator has no manifest, so it signs with its master key.
        auto const hash = env.closed()->header().hash;
        auto const val = std::make_shared<STValidation>(
            env.timeKeeper().now(),
            validator.pk(),
            validator.sk(),
            calcNodeID(validator.pk()),
            [&](STValidation& v) {
                v.setFieldH256(sfLedgerHash, hash);
                v.setFieldU32(sfLedgerSequence, env.closed()->header().seq);
                v.setFlag(kVfFullValidation);
            });
        // The constructor trusts the validation, and a validation from a
        // peer is not trusted until the handler finds its key trusted.
        val->setUntrusted();
        handleNewValidation(env.app(), val, "test", env.journal);
        auto& validations = env.app().getValidations();
        {
            auto const trusted = validations.numTrustedForLedger(hash);
            BEAST_EXPECTS(trusted == 1, std::to_string(trusted));
        }

        // A revocation takes the validator out of the trusted set at the
        // start of the next round. The round adds no validator, and it
        // removes the trust of the validation that the server holds.
        auto revocation = deserializeManifest(
            makeManifest(validator, ephemeral, std::numeric_limits<std::uint32_t>::max()));
        if (BEAST_EXPECT(revocation); !revocation.has_value())
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*revocation), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        env.close();

        BEAST_EXPECT(!env.app().getValidators().trusted(validator.pk()));
        {
            auto const trusted = validations.numTrustedForLedger(hash);
            BEAST_EXPECTS(trusted == 0, std::to_string(trusted));
        }
    }

    // Submit `stx` through processTransaction and wait for the jobs that it
    // started. The Transaction that NetworkOPs worked on is returned.
    static std::shared_ptr<Transaction>
    process(
        jtx::Env& env,
        std::shared_ptr<STTx const> const& stx,
        bool local,
        NetworkOPs::FailHard failType = NetworkOPs::FailHard::No)
    {
        std::string reason;
        auto transaction = std::make_shared<Transaction>(stx, reason, env.app());
        env.app().getOPs().processTransaction(transaction, false, local, failType);
        env.app().getJobQueue().rendezvous();
        return transaction;
    }

    void
    testListNotReceived()
    {
        using namespace jtx;

        // A server in network mode with a validation key and one key in [validators]. With
        // `publisher` it also has a publisher key, and it gets no list of that publisher.
        Account const listed{"listed", KeyType::Secp256k1};
        for (bool const publisher : {false, true})
        {
            testcase << "A validator in network mode "
                     << (publisher ? "does not validate before it has the list of a publisher"
                                   : "validates with the keys of its config");
            TempDir const databases;
            auto config = validator(networkModeConfig(databases, listed.pk()), "");
            if (publisher)
            {
                config->section(Sections::kValidatorListKeys)
                    .append(strHex(randomKeyPair(KeyType::Ed25519).first));
            }
            // The Error line of the refusal goes to a string, which has it when the server
            // is gone.
            std::string logs;
            {
                Env env{
                    *this,
                    std::move(config),
                    std::make_unique<CaptureLogs>(&logs),
                    beast::Severity::Error};

                env.app().getOPs().beginConsensus(env.closed()->header().hash, {});
                auto const validating = env.app().getOPs().getConsensusInfo()["validating"];
                BEAST_EXPECTS(validating == !publisher, to_string(validating));
            }
            BEAST_EXPECTS(logs.contains("expired validator list") == publisher, logs);
        }
    }

    void
    testPreProcessReferenceVerdict(FeatureBitset features)
    {
        testcase("Bad signature of a transaction signed with a UOV reference");
        using namespace jtx;

        bool const uov = features[featureQuantumUOV];
        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const seed =
            strUnHex("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F");
        if (!BEAST_EXPECT(seed))
            return;
        auto const keyForm = uovKeyForm(makeSlice(*seed));
        auto const reference = uov::makeAccountReference(uov::calcKeyID(makeSlice(keyForm)));

        // An AccountSet of alice signed by the key, with the key's account
        // reference as SigningPubKey.
        auto const signedNoop = [&](bool changeSignature) {
            STTx tx = *env.jt(noop(alice)).stx;
            tx.setFieldVL(sfSigningPubKey, reference);
            Serializer data;
            data.add32(HashPrefix::TxSign);
            tx.addWithoutSigningFields(data);
            auto signature = uovSign(makeSlice(*seed), data.slice());
            if (changeSignature)
                signature[10] ^= 0xFF;
            tx.setFieldVL(sfTxnSignature, signature);
            // Parsed again, so that the transaction ID covers the new fields.
            Serializer s;
            tx.add(s);
            SerialIter sit{s.slice()};
            return std::make_shared<STTx const>(std::ref(sit));
        };

        auto& router = env.app().getHashRouter();
        std::shared_ptr<STTx const> stx;
        if (uov)
        {
            // alice publishes the key. The key signs the transaction for
            // her account, which shows that she has the key.
            json::Value publish;
            publish[jss::TransactionType] = jss::PublicKeySet;
            publish[jss::Account] = alice.human();
            publish[sfKeyForm.jsonName] = strHex(keyForm);
            auto const possession = [&](Env&, JTx& jt) {
                jt.postSigners.emplace_back([&](Env&, JTx& jtx) {
                    auto const data =
                        buildMultiSigningData(parse(jtx.jv), alice.id(), HashPrefix::TxMultiSign);
                    jtx.jv[sfKeySignature.jsonName] =
                        strHex(uovSign(makeSlice(*seed), data.slice()));
                });
            };
            // The fee is the base fee and one base fee for each 10 of the
            // 46'593 bytes of the key form.
            auto const base = env.current()->fees().base;
            env(publish, possession, Fee(drops(base + XRPAmount{base.drops() * 46'593 / 10})));
            env.close();

            // The signature verifies with the published key; with one byte
            // changed it does not.
            auto const good = signedNoop(false);
            BEAST_EXPECT(
                checkValidity(
                    router,
                    *good,
                    env.current()->rules(),
                    env.app().getNetworkIDService().getNetworkID(),
                    env.current().get())
                    .first == Validity::Valid);
            stx = signedNoop(true);
        }
        else
        {
            // Without QuantumUOV no reference verifies.
            stx = signedNoop(false);
        }

        auto const transaction = process(env, stx, true);
        BEAST_EXPECT(transaction->getStatus() == TransStatus::INVALID);
        BEAST_EXPECTS(
            transaction->getResult() == temBAD_SIGNATURE, transToken(transaction->getResult()));
        BEAST_EXPECT(!env.current()->txExists(stx->getTransactionID()));
        // The verdict is kept only with QuantumUOV: without it, the same
        // transaction can verify after the amendment.
        BEAST_EXPECT(any(router.getFlags(stx->getTransactionID()) & HashRouterFlags::BAD) == uov);
    }

    // The result, the status and the relay of a transaction that
    // processTransaction or processTransactionSet applied.
    void
    expectOutcome(
        std::shared_ptr<Transaction> const& transaction,
        TER result,
        TransStatus status,
        bool broadcast,
        int line)
    {
        if (!BEAST_EXPECTS(transaction, "no transaction, line " + std::to_string(line)))
            return;
        auto const where = " line " + std::to_string(line);
        BEAST_EXPECTS(
            transaction->getResult() == result, transToken(transaction->getResult()) + where);
        BEAST_EXPECTS(
            transaction->getStatus() == status,
            std::to_string(static_cast<int>(transaction->getStatus())) + where);
        BEAST_EXPECTS(
            transaction->getSubmitResult().broadcast == broadcast,
            (broadcast ? "not relayed," : "relayed,") + where);
    }

    void
    testApplyBatchOutcomes()
    {
        testcase("Outcomes of a transaction batch");
        using namespace jtx;

        {
            // One batch of two transactions: the first does not apply and
            // the second does.
            Env env{*this};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            // The set gives its transactions in the order of their
            // accounts.
            bool const aliceFirst = alice.id() < bob.id();
            auto const& first = aliceFirst ? alice : bob;
            auto const& second = aliceFirst ? bob : alice;
            auto const lowFee = env.jt(noop(first), Fee(1)).stx;
            auto const paid = env.jt(noop(second)).stx;
            CanonicalTXSet set{uint256{}};
            set.insert(lowFee);
            set.insert(paid);
            BEAST_EXPECT(set.begin()->second->getTransactionID() == lowFee->getTransactionID());

            env.app().getOPs().processTransactionSet(set);
            env.app().getJobQueue().rendezvous();

            auto& master = env.app().getMasterTransaction();
            expectOutcome(
                master.fetchFromCache(lowFee->getTransactionID()),
                telINSUF_FEE_P,
                TransStatus::HELD,
                false,
                __LINE__);
            expectOutcome(
                master.fetchFromCache(paid->getTransactionID()),
                tesSUCCESS,
                TransStatus::INCLUDED,
                true,
                __LINE__);
            BEAST_EXPECT(!env.current()->txExists(lowFee->getTransactionID()));
            BEAST_EXPECT(env.current()->txExists(paid->getTransactionID()));
        }
        {
            // A fail-hard transaction that does not apply is neither held
            // nor relayed.
            Env env{*this};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();

            auto const stx = env.jt(noop(alice), Seq(env.seq(alice) + 1)).stx;
            auto const transaction = process(env, stx, true, NetworkOPs::FailHard::Yes);
            expectOutcome(transaction, terPRE_SEQ, TransStatus::NEW, false, __LINE__);
            BEAST_EXPECT(!transaction->getSubmitResult().any());
            BEAST_EXPECT(!env.current()->txExists(stx->getTransactionID()));
        }
        {
            // A queued transaction is relayed. The open ledger has more
            // transactions than the three that it expects, so the next one
            // at the base fee is queued.
            Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                        cfg->section(Sections::kTransactionQueue)
                            .set(Keys::kMinimumTxnInLedgerStandalone, "3");
                        return cfg;
                    })};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();
            auto const metrics = env.app().getTxQ().getMetrics(*env.current());
            BEAST_EXPECTS(metrics.txPerLedger == 3, std::to_string(metrics.txPerLedger));
            for (auto i = metrics.txInLedger; i <= metrics.txPerLedger; ++i)
                env(noop(alice));

            auto const stx = env.jt(noop(alice)).stx;
            auto const transaction = process(env, stx, true);
            expectOutcome(transaction, terQUEUED, TransStatus::HELD, true, __LINE__);
            BEAST_EXPECT(transaction->getSubmitResult().queued);
            BEAST_EXPECT(!transaction->getSubmitResult().applied);
            BEAST_EXPECT(!env.current()->txExists(stx->getTransactionID()));
        }
        {
            // A transaction submitted a second time is not relayed again.
            Env env{*this};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();

            auto const stx = env.jt(noop(alice)).stx;
            expectOutcome(
                process(env, stx, true), tesSUCCESS, TransStatus::INCLUDED, true, __LINE__);

            // A server that is not in sync relays a local transaction that
            // did not apply, unless it relayed that transaction before.
            auto& ops = env.app().getOPs();
            ops.setMode(OperatingMode::SYNCING);
            BEAST_EXPECT(ops.getOperatingMode() != OperatingMode::FULL);
            auto const again = process(env, stx, true);
            ops.setMode(OperatingMode::FULL);
            expectOutcome(again, tefPAST_SEQ, TransStatus::OBSOLETE, false, __LINE__);
            BEAST_EXPECT(env.current()->txExists(stx->getTransactionID()));
        }
        {
            // A transaction of an account that is not in the ledger is not
            // held: no account authorises its signer. Its ledger state has
            // sequence 0 for the account.
            Env env{*this};
            Account const carol{"carol"};
            env.memoize(carol);

            auto const stx = env.jt(noop(carol), Seq(1), Fee(10)).stx;
            auto const transaction = process(env, stx, true);
            expectOutcome(transaction, terNO_ACCOUNT, TransStatus::NEW, false, __LINE__);
            auto const state = transaction->getCurrentLedgerState();
            BEAST_EXPECT(state);
            if (!state)
                return;
            BEAST_EXPECTS(state->accountSeqNext == 0, std::to_string(state->accountSeqNext));
            BEAST_EXPECTS(state->accountSeqAvail == 0, std::to_string(state->accountSeqAvail));
        }
    }

    void
    testNoValidatedLedgerState()
    {
        testcase("A transaction applied with no validated ledger has no ledger state");
        using namespace jtx;

        // A server in network mode has no validated ledger before it gets a
        // quorum of validations.
        Account const validator{"validator", KeyType::Secp256k1};
        TempDir const databases;
        Env env{*this, networkModeConfig(databases, validator.pk())};
        BEAST_EXPECT(!env.app().getLedgerMaster().getValidatedLedger());

        // The transaction applies to the open ledger. The server is not in
        // sync and the transaction applied, so it is relayed. Its ledger
        // state names a validated ledger, and there is none to name.
        auto const stx = env.jt(noop(env.master)).stx;
        auto const transaction = process(env, stx, true);
        expectOutcome(transaction, tesSUCCESS, TransStatus::INCLUDED, true, __LINE__);
        BEAST_EXPECT(env.current()->txExists(stx->getTransactionID()));
        BEAST_EXPECT(!transaction->getCurrentLedgerState());
    }

    void
    testFailHardOutOfSync()
    {
        testcase("A fail-hard transaction that does not apply on a server out of sync");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // A server that is not in sync relays a local transaction that did
        // not apply, but not a fail-hard one: it is neither held nor relayed.
        auto const stx = env.jt(noop(alice), Seq(env.seq(alice) + 1)).stx;
        auto& ops = env.app().getOPs();
        ops.setMode(OperatingMode::SYNCING);
        BEAST_EXPECT(ops.getOperatingMode() != OperatingMode::FULL);
        auto const transaction = process(env, stx, true, NetworkOPs::FailHard::Yes);
        ops.setMode(OperatingMode::FULL);
        expectOutcome(transaction, terPRE_SEQ, TransStatus::NEW, false, __LINE__);
        BEAST_EXPECT(!transaction->getSubmitResult().any());
        BEAST_EXPECT(!env.current()->txExists(stx->getTransactionID()));
    }

    void
    testPoppedTransactionLimit()
    {
        testcase("Limit of held transactions of one account");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // 11 transactions of alice, each with a ticket that she does not
        // have yet. They are not local, so the server holds them only in
        // its set of held transactions. That set takes 10 transactions of
        // one account: the server does not hold the eleventh.
        std::uint32_t const createSeq = env.seq(alice);
        std::vector<std::shared_ptr<STTx const>> held;
        for (std::uint32_t i = 1; i <= 11; ++i)
        {
            held.push_back(env.jt(noop(alice), ticket::Use(createSeq + i)).stx);
            expectOutcome(
                process(env, held.back(), false),
                terPRE_TICKET,
                i <= 10 ? TransStatus::HELD : TransStatus::NEW,
                false,
                __LINE__);
        }

        // The TicketCreate that makes the 11 tickets applies. The server
        // then takes the held transactions of alice, and applies the 10.
        expectOutcome(
            process(env, env.jt(ticket::create(alice, 11)).stx, true),
            tesSUCCESS,
            TransStatus::INCLUDED,
            true,
            __LINE__);
        for (std::size_t i = 0; i < 10; ++i)
        {
            BEAST_EXPECTS(env.current()->txExists(held[i]->getTransactionID()), std::to_string(i));
        }
        BEAST_EXPECT(!env.current()->txExists(held[10]->getTransactionID()));

        // The eleventh was not held: the next ledger does not apply it, and
        // its ticket stays.
        env.close();
        BEAST_EXPECT(!env.closed()->txExists(held[10]->getTransactionID()));
        BEAST_EXPECT(!env.current()->txExists(held[10]->getTransactionID()));
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
    }

    void
    testRoundStartReportsPhase()
    {
        testcase("A round start reports the open phase after the timer recorded another phase");
        using namespace jtx;
        using namespace std::chrono_literals;

        // With a peer quorum of zero, the heartbeat timer of a server that has
        // no peer reads the phase of consensus.
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->networkQuorum = 0;
                    return cfg;
                })};

        auto wsc = makeWSClient(env.app().config());
        {
            json::Value stream;
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("consensus");
            auto const jv = wsc->invoke("subscribe", stream);
            BEAST_EXPECTS(jv[jss::status] == "success", jv.toStyledString());
        }
        auto const published = [&](std::string const& phase) {
            return wsc
                ->findMsg(
                    5s,
                    [&](json::Value const& jv) {
                        return jv[jss::type] == "consensusPhase" && jv[jss::consensus] == phase;
                    })
                .has_value();
        };

        // The round of this close ends in the accepted phase. A jtx server
        // starts no timer, so the test starts the heartbeat timer, as a
        // server in network mode does. The timer records and publishes the
        // accepted phase.
        env.close();
        env.app().getOPs().setStateTimer();
        BEAST_EXPECT(published("accepted"));

        // The start of the next round finds the open phase, which is not the
        // phase that the timer recorded, and publishes it. The timer cannot
        // publish it: the round is in the accepted phase again when the close
        // returns.
        env.close();
        BEAST_EXPECT(published("open"));
    }

    void
    testRoundStartWithoutParent()
    {
        testcase("No round starts when the server does not hold the parent of the open ledger");
        using namespace jtx;

        Env env{*this};
        env.close();

        auto& ledgerMaster = env.app().getLedgerMaster();
        auto& ops = env.app().getOPs();
        auto const closed = ledgerMaster.getClosedLedger();

        // The server gives each ledger that it builds an open ledger on to
        // the LedgerMaster as the last closed ledger. Here the open ledger
        // follows a ledger that the LedgerMaster did not get.
        auto const orphan =
            std::make_shared<Ledger>(*closed, env.app().getTimeKeeper().closeTime());
        if (!BEAST_EXPECT(orphan->setAccepted(
                orphan->header().closeTime, orphan->header().closeTimeResolution, true)))
            return;
        {
            OrderedTxs retries{UInt256{}};
            env.app().getOpenLedger().accept(
                env.app(),
                orphan->rules(),
                orphan,
                OrderedTxs{UInt256{}},
                false,
                retries,
                TapNone,
                "test");
        }
        BEAST_EXPECT(!ledgerMaster.getLedgerByHash(orphan->header().hash));

        auto const modeText = [&] { return ops.strOperatingMode(); };
        BEAST_EXPECTS(ops.getOperatingMode() == OperatingMode::FULL, modeText());

        // A full server goes to tracking and starts no round.
        BEAST_EXPECT(!ops.beginConsensus(closed->header().hash, {}));
        BEAST_EXPECTS(ops.getOperatingMode() == OperatingMode::TRACKING, modeText());

        // A server that is not full keeps its mode and starts no round.
        BEAST_EXPECT(!ops.beginConsensus(closed->header().hash, {}));
        BEAST_EXPECTS(ops.getOperatingMode() == OperatingMode::TRACKING, modeText());

        // The log of the round gives the reason.
        ops.setStandAlone();
        BEAST_EXPECTS(ops.getOperatingMode() == OperatingMode::FULL, modeText());
        auto const clog = std::make_unique<std::stringstream>();
        BEAST_EXPECT(!ops.beginConsensus(closed->header().hash, clog));
        BEAST_EXPECTS(ops.getOperatingMode() == OperatingMode::TRACKING, modeText());
        BEAST_EXPECTS(
            clog->str() ==
                "beginConsensus Don't have LCL, going to tracking. "
                "beginConsensus no previous ledger. ",
            clog->str());
    }
};

BEAST_DEFINE_TESTSUITE(NetworkOPs, app, xrpl);

}  // namespace xrpl::test
