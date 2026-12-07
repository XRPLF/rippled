#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/manifest.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/txflags.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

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
            env.memoize(env.master);
            env.memoize(alice);

            auto const jtx = env.jt(ticket::create(alice, 1), Seq(1), Fee(10));

            auto const transactionId = jtx.stx->getTransactionID();
            env.app().getHashRouter().setFlags(transactionId, HashRouterFlags::HELD);

            env(jtx, Json(jss::Sequence, 1), Ter(terNO_ACCOUNT));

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
        handleNewValidation(env.app(), val, "test");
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
        if (!BEAST_EXPECT(revocation))
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access) BEAST_EXPECT checked it
            std::move(*revocation),
            ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        env.close();

        BEAST_EXPECT(!env.app().getValidators().trusted(validator.pk()));
        {
            auto const trusted = validations.numTrustedForLedger(hash);
            BEAST_EXPECTS(trusted == 0, std::to_string(trusted));
        }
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
