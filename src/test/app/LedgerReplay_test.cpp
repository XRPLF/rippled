#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/PeerStub.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/offer.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/tags.h>
#include <test/jtx/ter.h>

#include <xrpld/app/ledger/BuildLedger.h>
#include <xrpld/app/ledger/InboundLedger.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/LedgerReplay.h>
#include <xrpld/app/ledger/LedgerReplayTask.h>
#include <xrpld/app/ledger/LedgerReplayer.h>
#include <xrpld/app/ledger/detail/LedgerDeltaAcquire.h>
#include <xrpld/app/ledger/detail/LedgerReplayMsgHandler.h>
#include <xrpld/app/ledger/detail/SkipListAcquire.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/PeerSet.h>
#include <xrpld/overlay/detail/Handshake.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/net/IPAddress.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/AmendmentTable.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/OrderBookDB.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerHeader.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/shamap/SHAMapItem.h>
#include <xrpl/tx/apply.h>

#include <boost/asio/ip/address.hpp>

#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace xrpl::test {

struct LedgerReplay_test : public beast::unit_test::Suite
{
    void
    testReplayLedger()
    {
        testcase("Replay ledger");

        using namespace jtx;

        // Build a ledger normally
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        Env env(*this);
        env.fund(XRP(100000), alice, bob);
        env.close();

        LedgerMaster& ledgerMaster = env.app().getLedgerMaster();
        auto const lastClosed = ledgerMaster.getClosedLedger();
        auto const lastClosedParent = ledgerMaster.getLedgerByHash(lastClosed->header().parentHash);

        auto const replayed = buildLedger(
            LedgerReplay(lastClosedParent, lastClosed), TapNone, env.app(), env.journal);

        BEAST_EXPECT(replayed->header().hash == lastClosed->header().hash);
    }

    void
    testReplayBatchLedger()
    {
        testcase("Replay ledger with batch transactions");

        using namespace jtx;

        Env env(*this, testableAmendments());

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        env.fund(XRP(100000), alice, bob);
        env.close();

        auto const seq = env.seq(alice);
        auto const batchFee = batch::calcBatchFee(env, 0, 2);
        env(batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(alice, bob, XRP(2)), seq + 2),
            Ter(tesSUCCESS));
        env.close();

        LedgerMaster& ledgerMaster = env.app().getLedgerMaster();
        auto const lastClosed = ledgerMaster.getClosedLedger();
        auto const lastClosedParent = ledgerMaster.getLedgerByHash(lastClosed->header().parentHash);

        auto const replayed = buildLedger(
            LedgerReplay(lastClosedParent, lastClosed), TapNone, env.app(), env.journal);

        BEAST_EXPECT(replayed->header().hash == lastClosed->header().hash);
    }

    void
    testVerifyLedgerTransition()
    {
        testcase("Verify ledger state transitions");

        using namespace jtx;
        using namespace std::chrono_literals;

        Env env(*this, testableAmendments());
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const mallory = Account("mallory");
        env.fund(XRP(10000), alice, bob, mallory);
        env.close();

        // 1. Valid normal ledger with signed payment passes verification.
        env(pay(alice, bob, XRP(50)));
        env.close();

        LedgerMaster& ledgerMaster = env.app().getLedgerMaster();
        auto const validClosed = ledgerMaster.getClosedLedger();
        auto const validParent = ledgerMaster.getLedgerByHash(validClosed->header().parentHash);
        BEAST_EXPECT(validParent != nullptr);

        auto const okNormal =
            verifyLedgerTransition(validParent, validClosed, env.app(), env.journal);
        BEAST_EXPECT(okNormal.ok());

        // 2. Valid Batch transaction ledger passes verification.
        auto const bSeq = env.seq(alice);
        auto const batchFee = batch::calcBatchFee(env, 0, 2);
        env(batch::outer(alice, bSeq, batchFee, tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), bSeq + 1),
            batch::Inner(pay(alice, bob, XRP(2)), bSeq + 2),
            Ter(tesSUCCESS));
        env.close();

        auto const batchClosed = ledgerMaster.getClosedLedger();
        auto const batchParent = ledgerMaster.getLedgerByHash(batchClosed->header().parentHash);
        BEAST_EXPECT(verifyLedgerTransition(batchParent, batchClosed, env.app(), env.journal).ok());

        // Helper to build an accepted forged ledger directly on top of a parent.
        auto buildForged = [&](std::shared_ptr<Ledger const> const& parent, auto&& mutate) {
            auto const closeTime = parent->header().closeTime + 10s;
            auto forged = std::make_shared<Ledger>(*parent, closeTime);
            {
                OpenView accum(forged.get());
                mutate(accum, forged);
                accum.apply(*forged);
            }
            forged->updateSkipList();
            forged->unshare();
            BEAST_EXPECT(
                forged->setAccepted(closeTime, parent->header().closeTimeResolution, true));
            return std::shared_ptr<Ledger const>(std::move(forged));
        };

        auto const base = ledgerMaster.getClosedLedger();

        // 3. Forged 0-tx balance transfer (Alice -> Mallory) is rejected.
        auto const forgedBalance = buildForged(base, [&](OpenView& accum, auto const&) {
            auto aSle = std::make_shared<SLE>(*accum.read(keylet::account(alice.id())));
            auto mSle = std::make_shared<SLE>(*accum.read(keylet::account(mallory.id())));
            aSle->setFieldAmount(sfBalance, aSle->getFieldAmount(sfBalance) - XRP(5000));
            mSle->setFieldAmount(sfBalance, mSle->getFieldAmount(sfBalance) + XRP(5000));
            accum.rawReplace(aSle);
            accum.rawReplace(mSle);
        });
        auto const resBalance = verifyLedgerTransition(base, forgedBalance, env.app(), env.journal);
        BEAST_EXPECT(resBalance.status == LedgerVerifyStatus::Invalid);

        // 4. Forged XRP inflation (balance + header.drops minted) is rejected.
        auto const forgedInflate = buildForged(base, [&](OpenView& accum, auto const&) {
            auto mSle = std::make_shared<SLE>(*accum.read(keylet::account(mallory.id())));
            mSle->setFieldAmount(sfBalance, mSle->getFieldAmount(sfBalance) + XRP(1000000));
            accum.rawReplace(mSle);
            accum.rawDestroyXRP(XRPAmount{-1000000000000LL});
        });
        BEAST_EXPECT(
            verifyLedgerTransition(base, forgedInflate, env.app(), env.journal).status ==
            LedgerVerifyStatus::Invalid);

        // 5. Forged unsigned / bad-signature Payment injected into txMap is rejected
        // (proving TapVerify runs full signature verification unlike TapDryRun).
        auto const forgedBadSig = buildForged(base, [&](OpenView& accum, auto const&) {
            auto aSle = std::make_shared<SLE>(*accum.read(keylet::account(alice.id())));
            auto mSle = std::make_shared<SLE>(*accum.read(keylet::account(mallory.id())));
            auto const seq = aSle->getFieldU32(sfSequence);
            STTx badTx(ttPAYMENT, [&](auto& obj) {
                obj.setAccountID(sfAccount, alice.id());
                obj.setAccountID(sfDestination, mallory.id());
                obj.setFieldAmount(sfAmount, XRP(5000));
                obj.setFieldAmount(sfFee, XRPAmount{12});
                obj.setFieldU32(sfSequence, seq);
                obj.setFieldVL(sfSigningPubKey, Blob(33, 0x02));
                obj.setFieldVL(sfTxnSignature, Blob(64, 0xAA));
            });
            aSle->setFieldAmount(
                sfBalance, aSle->getFieldAmount(sfBalance) - XRP(5000) - XRPAmount{12});
            aSle->setFieldU32(sfSequence, seq + 1);
            mSle->setFieldAmount(sfBalance, mSle->getFieldAmount(sfBalance) + XRP(5000));
            accum.rawReplace(aSle);
            accum.rawReplace(mSle);
            accum.rawDestroyXRP(XRPAmount{12});

            auto sTxn = std::make_shared<Serializer>();
            badTx.add(*sTxn);
            STObject meta(sfMetadata);
            meta.setFieldU8(sfTransactionResult, static_cast<unsigned char>(tesSUCCESS));
            meta.setFieldU32(sfTransactionIndex, 0);
            meta.setFieldArray(sfAffectedNodes, STArray{});
            auto sMeta = std::make_shared<Serializer>();
            meta.add(*sMeta);
            accum.rawTxInsert(badTx.getTransactionID(), sTxn, sMeta);
        });
        BEAST_EXPECT(
            verifyLedgerTransition(base, forgedBadSig, env.app(), env.journal).status ==
            LedgerVerifyStatus::Invalid);

        // 6. Forged EnableAmendment outside post-flag ledger is rejected, and
        // TapVerify never mutates global amendment-blocked state.
        UInt256 bogusAmendment;
        for (unsigned i = 0; i < 32; ++i)
            bogusAmendment.begin()[i] = static_cast<unsigned char>(0xA5 + i);

        auto const forgedAmend = buildForged(base, [&](OpenView& accum, auto const& built) {
            STTx fakeAmend(ttAMENDMENT, [&](auto& obj) {
                obj.setAccountID(sfAccount, beast::kZero);
                obj.setFieldAmount(sfFee, XRPAmount{0});
                obj.setFieldU32(sfSequence, 0);
                obj.setFieldH256(sfAmendment, bogusAmendment);
                obj.setFieldU32(sfLedgerSequence, built->header().seq);
            });
            applyTransaction(env.app(), accum, fakeAmend, false, TapVerify, env.journal);
        });
        BEAST_EXPECT(!env.app().getOPs().isAmendmentBlocked());
        auto const resAmend = verifyLedgerTransition(base, forgedAmend, env.app(), env.journal);
        BEAST_EXPECT(resAmend.status == LedgerVerifyStatus::Invalid);
        BEAST_EXPECT(!env.app().getOPs().isAmendmentBlocked());

        // 7. Inner Batch OfferCreate inside a rejected candidate must NOT mutate
        // global OrderBookDB (verifies TapVerify propagation into Batch inner txs).
        {
            auto const gw = Account("gw");
            auto const FOO = gw["FOO"];
            env.fund(XRP(10000), gw);
            env.close();
            env.trust(FOO(1000), alice);
            env.close();
            env(pay(gw, alice, FOO(100)));
            env.close();

            BEAST_EXPECT(!env.app().getOrderBookDB().isBookToXRP(FOO.issue()));

            auto const offerParent = ledgerMaster.getClosedLedger();
            auto const oSeq = env.seq(alice);
            auto const bFee = batch::calcBatchFee(env, 0, 1);
            // TakerPays = FOO(10), TakerGets = XRP(10) -> book.in = FOO, book.out = XRP
            auto const jvBatch = env.jt(
                batch::outer(alice, oSeq, bFee, tfAllOrNothing),
                batch::Inner(offer(alice, FOO(10), XRP(10)), oSeq + 1));
            BEAST_EXPECT(jvBatch.stx != nullptr);

            auto const forgedBatchOffer =
                buildForged(offerParent, [&](OpenView& accum, auto const&) {
                    applyTransaction(env.app(), accum, *jvBatch.stx, false, TapVerify, env.journal);
                    // Corrupt Mallory's balance so the candidate fails hash verification.
                    auto mSle = std::make_shared<SLE>(*accum.read(keylet::account(mallory.id())));
                    mSle->setFieldAmount(sfBalance, mSle->getFieldAmount(sfBalance) + XRP(1));
                    accum.rawReplace(mSle);
                });

            auto const resBatchOffer =
                verifyLedgerTransition(offerParent, forgedBatchOffer, env.app(), env.journal);
            BEAST_EXPECT(resBatchOffer.status == LedgerVerifyStatus::Invalid);
            BEAST_EXPECT(!env.app().getOrderBookDB().isBookToXRP(FOO.issue()));
            BEAST_EXPECT(env.app().getOrderBookDB().getBooksByTakerPays(FOO.issue()).empty());

            // Control check: executing the same offer genuinely DOES register the book.
            env(offer(alice, FOO(10), XRP(10)));
            env.close();
            BEAST_EXPECT(env.app().getOrderBookDB().isBookToXRP(FOO.issue()));
        }

        // 8. Missing/null ledger or missing SHAMap node reports Unavailable (not
        // Invalid) so transient local failures never quarantine an honest candidate.
        auto const resMissing =
            verifyLedgerTransition(nullptr, batchClosed, env.app(), env.journal);
        BEAST_EXPECT(resMissing.status == LedgerVerifyStatus::Unavailable);
        {
            auto brokenHeader = base->header();
            brokenHeader.accountHash = UInt256{1};
            auto const missingParent = std::make_shared<Ledger const>(
                brokenHeader, base->rules(), env.app().getNodeFamily());
            auto childHeader = base->header();
            childHeader.seq = missingParent->header().seq + 1;
            childHeader.parentHash = missingParent->header().hash;
            childHeader.parentCloseTime = missingParent->header().closeTime;
            childHeader.closeTime = missingParent->header().closeTime + 10s;
            childHeader.txHash = beast::kZero;
            auto const missingChild = std::make_shared<Ledger const>(
                childHeader, base->rules(), env.app().getNodeFamily());
            auto const resMissingNode =
                verifyLedgerTransition(missingParent, missingChild, env.app(), env.journal);
            BEAST_EXPECT(resMissingNode.status == LedgerVerifyStatus::Unavailable);
            BEAST_EXPECT(!ledgerMaster.isLedgerInvalid(missingChild->header().hash));
        }
        {
            // Interior SHAMapMissingNode during applyTransaction() replay:
            // Load validParent's root state node ONLY into a separate Env's
            // empty NodeStore so the root hash matches header.accountHash,
            // while child account leaves are absent. applyTransaction() under
            // TapVerify must propagate SHAMapMissingNode so verifyLedgerTransition()
            // returns Unavailable (never Invalid).
            auto cfgMissing = envconfig();
            cfgMissing->section("node_db").set("path", "isolated_missing_node_test");
            Env envMissing(*this, std::move(cfgMissing));
            auto const rootObj = env.app().getNodeStore().fetchNodeObject(
                validParent->header().accountHash, validParent->header().seq);
            BEAST_EXPECT(rootObj != nullptr);
            if (rootObj)
            {
                auto dataCopy = rootObj->getData();
                envMissing.app().getNodeStore().store(
                    rootObj->getType(),
                    std::move(dataCopy),
                    rootObj->getHash(),
                    validParent->header().seq);
                bool loaded = false;
                auto const partialParent = std::make_shared<Ledger const>(
                    validParent->header(),
                    loaded,
                    /*acquire=*/false,
                    validParent->rules(),
                    validParent->fees(),
                    envMissing.app().getNodeFamily(),
                    envMissing.journal);
                // setup() sets loaded=false because interior Fee/Amendment leaves
                // are absent, while stateMap root IS fetched and immutable.
                BEAST_EXPECT(!loaded);
                BEAST_EXPECT(partialParent->isImmutable());
                BEAST_EXPECT(partialParent->stateMap().isValid());
                BEAST_EXPECT(
                    partialParent->stateMap().getHash().asUInt256() ==
                    validParent->header().accountHash);
                auto const resInterior = verifyLedgerTransition(
                    partialParent, validClosed, envMissing.app(), envMissing.journal);
                BEAST_EXPECT(resInterior.status == LedgerVerifyStatus::Unavailable);
                BEAST_EXPECT(
                    resInterior.reason.find("missing SHAMap node during replay") !=
                    std::string::npos);
                BEAST_EXPECT(!ledgerMaster.isLedgerInvalid(validClosed->header().hash));
            }
        }

        // 9. Header linkage mismatch (skipping parent) is rejected as Invalid.
        BEAST_EXPECT(
            verifyLedgerTransition(validParent, batchClosed, env.app(), env.journal).status ==
            LedgerVerifyStatus::Invalid);

        // 10. Post-flag pseudo-transaction checks:
        //   (a) Instant enabling ttAMENDMENT without matured sfMajorities is rejected
        //       as Invalid and does NOT trigger setAmendmentBlocked().
        //   (b) Genuine ttFEE on flag+1 verifies Valid; duplicate ttFEE is Invalid.
        //   (c) Genuine matured ttAMENDMENT (tfGotMajority -> wait majorityTime ->
        //       enable) verifies Valid without mutating AmendmentTable under TapVerify.
        //   (d) Genuine ttUNL_MODIFY on a flag ledger verifies Valid.
        {
            auto const buildAt = [&](std::shared_ptr<Ledger const> const& parentL,
                                     NetClock::TimePoint closeTime,
                                     std::vector<STTx> const& txns) {
                auto built = std::make_shared<Ledger>(*parentL, closeTime);
                {
                    OpenView accum(built.get());
                    for (auto const& tx : txns)
                        applyTransaction(env.app(), accum, tx, false, TapVerify, env.journal);
                    accum.apply(*built);
                }
                built->updateSkipList();
                built->unshare();
                BEAST_EXPECT(
                    built->setAccepted(closeTime, parentL->header().closeTimeResolution, true));
                return std::shared_ptr<Ledger const>(std::move(built));
            };

            // Advance to a flag ledger (seq % 256 == 0).
            while (!ledgerMaster.getClosedLedger()->isFlagLedger())
                env.close();
            auto const flagLedger = ledgerMaster.getClosedLedger();
            BEAST_EXPECT(flagLedger->isFlagLedger());

            UInt256 bogusAmendment2;
            for (unsigned i = 0; i < 32; ++i)
                bogusAmendment2.begin()[i] = static_cast<unsigned char>(0xB7 + i);

            // (a) Forged instant enable on flag+1 (no prior sfMajorities entry).
            STTx const instantEnable(ttAMENDMENT, [&](auto& obj) {
                obj.setAccountID(sfAccount, beast::kZero);
                obj.setFieldAmount(sfFee, XRPAmount{0});
                obj.setFieldU32(sfSequence, 0);
                obj.setFieldH256(sfAmendment, bogusAmendment2);
                obj.setFieldU32(sfLedgerSequence, flagLedger->header().seq + 1);
            });
            auto const forgedInstant =
                buildAt(flagLedger, flagLedger->header().closeTime + 10s, {instantEnable});
            BEAST_EXPECT(forgedInstant != nullptr);
            auto const resInstant =
                verifyLedgerTransition(flagLedger, forgedInstant, env.app(), env.journal);
            BEAST_EXPECT(resInstant.status == LedgerVerifyStatus::Invalid);
            BEAST_EXPECT(!env.app().getOPs().isAmendmentBlocked());
            BEAST_EXPECT(!env.app().getAmendmentTable().isEnabled(bogusAmendment2));

            // (b) Genuine ttFEE on flag+1 verifies Valid; duplicate ttFEE is Invalid.
            auto const makeFeeTx = [&](std::int64_t baseDrops) {
                return STTx(ttFEE, [&](auto& obj) {
                    obj.setAccountID(sfAccount, beast::kZero);
                    obj.setFieldAmount(sfFee, XRPAmount{0});
                    obj.setFieldU32(sfSequence, 0);
                    obj.setFieldU32(sfLedgerSequence, flagLedger->header().seq + 1);
                    obj.setFieldAmount(sfBaseFeeDrops, XRPAmount{baseDrops});
                    obj.setFieldAmount(sfReserveBaseDrops, XRPAmount{10'000'000});
                    obj.setFieldAmount(sfReserveIncrementDrops, XRPAmount{2'000'000});
                    if (flagLedger->rules().enabled(featureSmartEscrow))
                    {
                        obj.setFieldU32(sfGasLimit, 1'000'000);
                        obj.setFieldU32(sfBytecodeSizeLimit, 65'536);
                        obj.setFieldU32(sfGasPrice, 1);
                    }
                });
            };
            auto const feeTx1 = makeFeeTx(10);
            auto const validFeeLedger =
                buildAt(flagLedger, flagLedger->header().closeTime + 10s, {feeTx1});
            BEAST_EXPECT(validFeeLedger != nullptr);
            BEAST_EXPECT(
                verifyLedgerTransition(flagLedger, validFeeLedger, env.app(), env.journal).status ==
                LedgerVerifyStatus::Valid);

            auto const feeTx2 = makeFeeTx(20);
            auto const dupFeeLedger =
                buildAt(flagLedger, flagLedger->header().closeTime + 10s, {feeTx1, feeTx2});
            BEAST_EXPECT(dupFeeLedger != nullptr);
            BEAST_EXPECT(
                verifyLedgerTransition(flagLedger, dupFeeLedger, env.app(), env.journal).status ==
                LedgerVerifyStatus::Invalid);

            // (c) Genuine matured amendment: tfGotMajority on flag+1 -> advance past
            //     majorityTime -> enabling ttAMENDMENT on next flag+1 verifies Valid.
            STTx const gotMaj(ttAMENDMENT, [&](auto& obj) {
                obj.setAccountID(sfAccount, beast::kZero);
                obj.setFieldAmount(sfFee, XRPAmount{0});
                obj.setFieldU32(sfSequence, 0);
                obj.setFieldH256(sfAmendment, bogusAmendment2);
                obj.setFieldU32(sfFlags, tfGotMajority);
                obj.setFieldU32(sfLedgerSequence, flagLedger->header().seq + 1);
            });
            auto const afterGotMaj =
                buildAt(flagLedger, flagLedger->header().closeTime + 10s, {gotMaj});
            BEAST_EXPECT(afterGotMaj != nullptr);
            BEAST_EXPECT(
                verifyLedgerTransition(flagLedger, afterGotMaj, env.app(), env.journal).status ==
                LedgerVerifyStatus::Valid);

            // Build forward to the next flag ledger, advancing closeTime past majorityTime,
            // and also test (d) genuine ttUNL_MODIFY on that flag ledger.
            auto cur = afterGotMaj;
            auto const reqMaj = env.app().getAmendmentTable().getMajorityTime();
            while ((cur->header().seq + 1) % 256 != 0)
                cur = buildAt(cur, cur->header().closeTime + 10s, {});
            auto const preNextFlag = cur;
            auto const [valPk, _valSk] = randomKeyPair(KeyType::Ed25519);
            STTx const unlMod(ttUNL_MODIFY, [&](auto& obj) {
                obj.setAccountID(sfAccount, beast::kZero);
                obj.setFieldAmount(sfFee, XRPAmount{0});
                obj.setFieldU32(sfSequence, 0);
                obj.setFieldU32(sfLedgerSequence, preNextFlag->header().seq + 1);
                obj.setFieldU8(sfUNLModifyDisabling, 1);
                obj.setFieldVL(sfUNLModifyValidator, valPk.slice());
            });
            auto const nextFlag =
                buildAt(preNextFlag, preNextFlag->header().closeTime + reqMaj + 10s, {unlMod});
            BEAST_EXPECT(nextFlag->isFlagLedger());
            BEAST_EXPECT(
                verifyLedgerTransition(preNextFlag, nextFlag, env.app(), env.journal).status ==
                LedgerVerifyStatus::Valid);

            STTx const maturedEnable(ttAMENDMENT, [&](auto& obj) {
                obj.setAccountID(sfAccount, beast::kZero);
                obj.setFieldAmount(sfFee, XRPAmount{0});
                obj.setFieldU32(sfSequence, 0);
                obj.setFieldH256(sfAmendment, bogusAmendment2);
                obj.setFieldU32(sfLedgerSequence, nextFlag->header().seq + 1);
            });
            auto const validMatured =
                buildAt(nextFlag, nextFlag->header().closeTime + 10s, {maturedEnable});
            BEAST_EXPECT(validMatured != nullptr);
            BEAST_EXPECT(
                verifyLedgerTransition(nextFlag, validMatured, env.app(), env.journal).status ==
                LedgerVerifyStatus::Valid);
            // TapVerify must NOT mutate AmendmentTable or trigger amendment-blocked.
            BEAST_EXPECT(!env.app().getOPs().isAmendmentBlocked());
            BEAST_EXPECT(!env.app().getAmendmentTable().isEnabled(bogusAmendment2));
        }

        // 11. LedgerMaster verification cache and quarantine.
        ledgerMaster.markLedgerVerified(base);
        BEAST_EXPECT(ledgerMaster.isLedgerVerified(base->header().hash));
        BEAST_EXPECT(!ledgerMaster.isLedgerInvalid(base->header().hash));

        ledgerMaster.markLedgerInvalid(forgedBalance->header().hash, "unit test forgery");
        BEAST_EXPECT(ledgerMaster.isLedgerInvalid(forgedBalance->header().hash));
        BEAST_EXPECT(!ledgerMaster.isLedgerVerified(forgedBalance->header().hash));
    }

    void
    run() override
    {
        testReplayLedger();
        testReplayBatchLedger();
        testVerifyLedgerTransition();
    }
};

enum class InboundLedgersBehavior {
    Good,
    DropAll,
};

/**
 * Simulate a network InboundLedgers.
 * Depending on the configured InboundLedgersBehavior,
 * it either provides the ledger or not
 */
class MagicInboundLedgers : public InboundLedgers
{
public:
    MagicInboundLedgers(
        LedgerMaster& ledgerSource,
        LedgerMaster& ledgerSink,
        InboundLedgersBehavior bhvr)
        : ledgerSource(ledgerSource), ledgerSink(ledgerSink), bhvr(bhvr)
    {
    }
    ~MagicInboundLedgers() override = default;

    std::shared_ptr<Ledger const>
    acquire(UInt256 const& hash, std::uint32_t seq, InboundLedger::Reason) override
    {
        if (bhvr == InboundLedgersBehavior::DropAll)
            return {};
        if (auto l = ledgerSource.getLedgerByHash(hash); l)
        {
            ledgerSink.storeLedger(l);
            return l;
        }

        return {};
    }

    void
    acquireAsync(UInt256 const& hash, std::uint32_t seq, InboundLedger::Reason reason) override
    {
    }

    std::shared_ptr<InboundLedger>
    find(LedgerHash const& hash) override
    {
        return {};
    }

    bool
    gotLedgerData(
        LedgerHash const& ledgerHash,
        std::shared_ptr<Peer>,
        std::shared_ptr<protocol::TMLedgerData>) override
    {
        return false;
    }

    void
    logFailure(UInt256 const& h, std::uint32_t seq) override
    {
    }

    bool
    isFailure(UInt256 const& h) override
    {
        return false;
    }

    void
    clearFailures() override
    {
    }

    json::Value
    getInfo() override
    {
        return {};
    }

    std::size_t
    fetchRate() override
    {
        return 0;
    }

    void
    onLedgerFetched() override
    {
    }

    void
    gotFetchPack() override
    {
    }
    void
    sweep() override
    {
    }

    void
    stop() override
    {
    }

    size_t
    cacheSize() override
    {
        return 0;
    }

    LedgerMaster& ledgerSource;
    LedgerMaster& ledgerSink;
    InboundLedgersBehavior bhvr;
};

enum class PeerFeature {
    LedgerReplayEnabled,
    None,
};

/**
 * Simulate a network peer.
 * Depending on the configured PeerFeature,
 * it either supports the ProtocolFeature::LedgerReplay or not
 *
 * `PeerStub` supplies the rest of the `Peer` interface as no-ops.
 */
class TestPeer : public PeerStub
{
public:
    // Arbitrary but fixed: the replay code only compares ids.
    explicit TestPeer(bool enableLedgerReplay)
        : PeerStub(1234), ledgerReplayEnabled_(enableLedgerReplay)
    {
    }

    [[nodiscard]] bool
    supportsFeature(ProtocolFeature f) const override
    {
        return f == ProtocolFeature::LedgerReplay && ledgerReplayEnabled_;
    }

    // The replay code only asks peers that already have the ledger.
    [[nodiscard]] bool
    hasLedger(UInt256 const&, std::uint32_t) const override
    {
        return true;
    }

private:
    bool ledgerReplayEnabled_;
};

enum class PeerSetBehavior {
    Good,
    DropAlternate,
    DropAll,
    DropSkipListReply,
    DropLedgerDeltaReply,
    Repeat,
};

/**
 * Simulate a peerSet that supplies peers to ledger replay subtasks.
 * It connects the ledger replay client side and server side message handlers.
 * Depending on the configured PeerSetBehavior,
 * it may drop or repeat some of the messages.
 */
struct TestPeerSet : public PeerSet
{
    TestPeerSet(
        LedgerReplayMsgHandler& me,
        LedgerReplayMsgHandler& other,
        PeerSetBehavior bhvr,
        bool enableLedgerReplay)
        : local(me)
        , remote(other)
        , dummyPeer(std::make_shared<TestPeer>(enableLedgerReplay))
        , behavior(bhvr)
    {
    }

    void
    addPeers(
        std::size_t limit,
        std::function<bool(std::shared_ptr<Peer> const&)> hasItem,
        Candidates candidates,
        std::function<void(std::shared_ptr<Peer> const&)> onPeerAdded) override
    {
        hasItem(dummyPeer);
        onPeerAdded(dummyPeer);
    }

    void
    sendRequest(
        ::google::protobuf::Message const& msg,
        protocol::MessageType type,
        std::shared_ptr<Peer> const& peer) override
    {
        if (behavior == PeerSetBehavior::DropAll)
            return;

        // Drop every other message deterministically. Alternating drops
        // still exercise the timeout/retry path while guaranteeing every
        // subtask eventually gets a reply.
        if (behavior == PeerSetBehavior::DropAlternate && sendCount++ % 2 == 0)
            return;

        switch (type)
        {
            case protocol::mtPROOF_PATH_REQ: {
                if (behavior == PeerSetBehavior::DropSkipListReply)
                    return;
                auto const request = std::make_shared<protocol::TMProofPathRequest>(
                    dynamic_cast<protocol::TMProofPathRequest const&>(msg));
                auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                    remote.processProofPathRequest(request));
                local.processProofPathResponse(reply);
                if (behavior == PeerSetBehavior::Repeat)
                    local.processProofPathResponse(reply);
                break;
            }
            case protocol::mtREPLAY_DELTA_REQ: {
                if (behavior == PeerSetBehavior::DropLedgerDeltaReply)
                    return;
                auto const request = std::make_shared<protocol::TMReplayDeltaRequest>(
                    dynamic_cast<protocol::TMReplayDeltaRequest const&>(msg));
                auto const reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                    remote.processReplayDeltaRequest(request));
                local.processReplayDeltaResponse(reply);
                if (behavior == PeerSetBehavior::Repeat)
                    local.processReplayDeltaResponse(reply);
                break;
            }
            default:
                return;
        }
    }

    [[nodiscard]] std::set<Peer::ID> const&
    getPeerIds() const override
    {
        static std::set<Peer::ID> const kEmptyPeers;
        return kEmptyPeers;
    }

    LedgerReplayMsgHandler& local;
    LedgerReplayMsgHandler& remote;
    std::shared_ptr<TestPeer> dummyPeer;
    PeerSetBehavior behavior;
    std::atomic<int> sendCount{0};
};

/**
 * Build the TestPeerSet.
 */
class TestPeerSetBuilder : public PeerSetBuilder
{
public:
    TestPeerSetBuilder(
        LedgerReplayMsgHandler& me,
        LedgerReplayMsgHandler& other,
        PeerSetBehavior bhvr,
        PeerFeature peerFeature)
        : local_(me)
        , remote_(other)
        , behavior_(bhvr)
        , enableLedgerReplay_(peerFeature == PeerFeature::LedgerReplayEnabled)
    {
    }

    std::unique_ptr<PeerSet>
    build() override
    {
        return std::make_unique<TestPeerSet>(local_, remote_, behavior_, enableLedgerReplay_);
    }

private:
    LedgerReplayMsgHandler& local_;
    LedgerReplayMsgHandler& remote_;
    PeerSetBehavior behavior_;
    bool enableLedgerReplay_;
};

/**
 * Utility class for (1) creating ledgers with txns and
 * (2) providing the ledgers via the ledgerMaster
 */
struct LedgerServer
{
    struct Parameter
    {
        int initLedgers;
        int initAccounts = 10;
        int initAmount = 1'000'000;
        int numTxPerLedger = 10;
        int txAmount = 10;
    };

    LedgerServer(beast::unit_test::Suite& suite, Parameter const& p)
        : env(suite)
        , app(env.app())
        , ledgerMaster(env.app().getLedgerMaster())
        , msgHandler(env.app(), env.app().getLedgerReplayer())
        , param(p)
    {
        assert(param.initLedgers > 0);
        createAccounts(param.initAccounts);
        createLedgerHistory();
        app.getLogs().threshold(beast::Severity::Warning);
    }

    /**
     * @note close a ledger
     */
    void
    createAccounts(int newAccounts)
    {
        auto const fundedAccounts = accounts.size();
        for (int i = 0; i < newAccounts; ++i)
        {
            accounts.emplace_back("alice_" + std::to_string(fundedAccounts + i));
            env.fund(jtx::XRP(param.initAmount), accounts.back());
        }
        env.close();
    }

    /**
     * @note close a ledger
     */
    void
    sendPayments(int newTxes)
    {
        int fundedAccounts = accounts.size();
        assert(fundedAccounts >= newTxes);
        std::unordered_set<int> senders;

        // somewhat random but reproducible
        int r = ledgerMaster.getClosedLedger()->seq() * 7;
        int fromIdx = 0;
        int toIdx = 0;
        auto const updateIdx = [&] {
            assert(fundedAccounts > senders.size());
            fromIdx = (fromIdx + r) % fundedAccounts;
            while (senders.contains(fromIdx))
                fromIdx = (fromIdx + 1) % fundedAccounts;
            senders.insert(fromIdx);
            toIdx = (toIdx + (r * 2)) % fundedAccounts;
            if (toIdx == fromIdx)
                toIdx = (toIdx + 1) % fundedAccounts;
        };

        for (int i = 0; i < newTxes; ++i)
        {
            updateIdx();
            env(pay(accounts[fromIdx],
                    accounts[toIdx],
                    jtx::drops(ledgerMaster.getClosedLedger()->fees().base) +
                        jtx::XRP(param.txAmount)),
                jtx::Seq(jtx::kAutofill),
                jtx::Fee(jtx::kAutofill),
                jtx::Sig(jtx::kAutofill));
        }
        env.close();
    }

    /**
     * create ledger history
     */
    void
    createLedgerHistory()
    {
        for (int i = 0; i < param.initLedgers - 1; ++i)
        {
            sendPayments(param.numTxPerLedger);
        }
    }

    jtx::Env env;
    Application& app;
    LedgerMaster& ledgerMaster;
    LedgerReplayMsgHandler msgHandler;
    Parameter param;
    std::vector<jtx::Account> accounts;
};

enum class TaskStatus {
    Failed,
    Completed,
    NotDone,
    NotExist,
};

/**
 * Ledger replay client side.
 * It creates the LedgerReplayer which has the client side logic.
 * The client side and server side message handlers are connect via
 * the peerSet to pass the requests and responses.
 * It also has utility functions for checking task status
 */
class LedgerReplayClient
{
public:
    LedgerReplayClient(
        beast::unit_test::Suite& suite,
        LedgerServer& server,
        PeerSetBehavior behavior = PeerSetBehavior::Good,
        InboundLedgersBehavior inboundBhvr = InboundLedgersBehavior::Good,
        PeerFeature peerFeature = PeerFeature::LedgerReplayEnabled)
        : env(suite, jtx::envconfig(), nullptr, beast::Severity::Disabled)
        , app(env.app())
        , ledgerMaster(env.app().getLedgerMaster())
        , inboundLedgers(server.app.getLedgerMaster(), ledgerMaster, inboundBhvr)
        , serverMsgHandler(server.app, server.app.getLedgerReplayer())
        , clientMsgHandler(env.app(), replayer)
        , replayer(
              env.app(),
              inboundLedgers,
              std::make_unique<TestPeerSetBuilder>(
                  clientMsgHandler,
                  serverMsgHandler,
                  behavior,
                  peerFeature))
    {
    }

    void
    addLedger(std::shared_ptr<Ledger const> const& l)
    {
        ledgerMaster.storeLedger(l);
    }

    bool
    haveLedgers(UInt256 const& finishLedgerHash, int totalReplay)
    {
        UInt256 hash = finishLedgerHash;
        int i = 0;
        for (; i < totalReplay; ++i)
        {
            auto const l = ledgerMaster.getLedgerByHash(hash);
            if (!l)
                return false;
            hash = l->header().parentHash;
        }
        return true;
    }

    bool
    waitForLedgers(UInt256 const& finishLedgerHash, int totalReplay)
    {
        int const totalRound = 100;
        for (int i = 0; i < totalRound; ++i)
        {
            if (haveLedgers(finishLedgerHash, totalReplay))
                return true;
            if (i < totalRound - 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

    bool
    waitForDone()
    {
        int const totalRound = 100;
        for (int i = 0; i < totalRound; ++i)
        {
            bool allDone = true;
            {
                std::unique_lock<std::mutex> const lock(replayer.mtx_);
                for (auto const& t : replayer.tasks_)
                {
                    if (!t->finished())
                    {
                        allDone = false;
                        break;
                    }
                }
            }
            if (allDone)
                return true;
            if (i < totalRound - 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

    std::vector<std::shared_ptr<LedgerReplayTask>>
    getTasks()
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.tasks_;
    }

    std::shared_ptr<LedgerReplayTask>
    findTask(UInt256 const& hash, int totalReplay)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        auto const i = std::ranges::find_if(replayer.tasks_, [&](auto const& t) {
            return t->parameter_.finishHash == hash && t->parameter_.totalLedgers == totalReplay;
        });
        if (i == replayer.tasks_.end())
            return {};
        return *i;
    }

    std::size_t
    countDeltas()
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.deltas_.size();
    }

    std::size_t
    countSkipLists()
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.skipLists_.size();
    }

    bool
    countsAsExpected(std::size_t tasks, std::size_t skipLists, std::size_t deltas)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.tasks_.size() == tasks && replayer.skipLists_.size() == skipLists &&
            replayer.deltas_.size() == deltas;
    }

    std::shared_ptr<SkipListAcquire>
    findSkipListAcquire(UInt256 const& hash)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        auto const i = replayer.skipLists_.find(hash);
        if (i == replayer.skipLists_.end())
            return {};
        return i->second.lock();
    }

    std::shared_ptr<LedgerDeltaAcquire>
    findLedgerDeltaAcquire(UInt256 const& hash)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        auto const i = replayer.deltas_.find(hash);
        if (i == replayer.deltas_.end())
            return {};
        return i->second.lock();
    }

    template <typename T>
    TaskStatus
    taskStatus(std::shared_ptr<T> const& t)
    {
        if (t->failed_)
            return TaskStatus::Failed;
        if (t->complete_)
            return TaskStatus::Completed;
        return TaskStatus::NotDone;
    }

    bool
    asExpected(
        std::shared_ptr<LedgerReplayTask> const& task,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        if (taskStatus(task) == taskExpect &&
            taskStatus(task->skipListAcquirer_) == skiplistExpect &&
            task->deltas_.size() == deltaExpects.size())
        {
            for (int i = 0; i < deltaExpects.size(); ++i)
            {
                if (taskStatus(task->deltas_[i]) != deltaExpects[i])
                    return false;
            }
            return true;
        }
        return false;
    }

    bool
    asExpected(
        UInt256 const& hash,
        int totalReplay,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        auto const t = findTask(hash, totalReplay);
        if (!t)
        {
            return taskExpect == TaskStatus::NotExist;
        }

        return asExpected(t, taskExpect, skiplistExpect, deltaExpects);
    }

    bool
    checkStatus(
        UInt256 const& hash,
        int totalReplay,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        auto const t = findTask(hash, totalReplay);
        if (!t)
        {
            return taskExpect == TaskStatus::NotExist;
        }

        return asExpected(t, taskExpect, skiplistExpect, deltaExpects);
    }

    bool
    waitAndCheckStatus(
        UInt256 const& hash,
        int totalReplay,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        if (!waitForDone())
            return false;

        return checkStatus(hash, totalReplay, taskExpect, skiplistExpect, deltaExpects);
    }

    jtx::Env env;
    Application& app;
    LedgerMaster& ledgerMaster;
    MagicInboundLedgers inboundLedgers;
    LedgerReplayMsgHandler serverMsgHandler;
    LedgerReplayMsgHandler clientMsgHandler;
    LedgerReplayer replayer;
};

using beast::Severity;
void
logAll(LedgerServer& server, LedgerReplayClient& client, beast::Severity level = Severity::Trace)
{
    server.app.getLogs().threshold(level);
    client.app.getLogs().threshold(level);
}
// logAll(net.server, net.client);

/*
 * Create a LedgerServer and a LedgerReplayClient
 */
struct NetworkOfTwo
{
    NetworkOfTwo(
        beast::unit_test::Suite& suite,
        LedgerServer::Parameter const& param,
        PeerSetBehavior behavior = PeerSetBehavior::Good,
        InboundLedgersBehavior inboundBhvr = InboundLedgersBehavior::Good,
        PeerFeature peerFeature = PeerFeature::LedgerReplayEnabled)
        : server(suite, param), client(suite, server, behavior, inboundBhvr, peerFeature)
    {
        // logAll(server, client);
    }
    LedgerServer server;
    LedgerReplayClient client;
};

/**
 * Test cases:
 * LedgerReplayer_test:
 * -- process TMProofPathRequest and TMProofPathResponse
 * -- process TMReplayDeltaRequest and TMReplayDeltaResponse
 * -- update and merge LedgerReplayTask::TaskParameter
 * -- process [ledger_replay] section in config
 * -- peer handshake
 * -- replay a range of ledgers that the local node already has
 * -- replay a range of ledgers and fallback to InboundLedgers because
 *    peers do not support ProtocolFeature::LedgerReplay
 * -- replay a range of ledgers and the network drops or repeats messages
 * -- call stop() and the tasks and subtasks are removed
 * -- process a bad skip list
 * -- process a bad ledger delta
 * -- replay ledger ranges with different overlaps
 *
 * LedgerReplayerTimeout_test:
 * -- timeouts of SkipListAcquire
 * -- timeouts of LedgerDeltaAcquire
 *
 * LedgerReplayerLong_test: (MANUAL)
 * -- call replayer.replay() 4 times to replay 1000 ledgers
 */

struct LedgerReplayer_test : public beast::unit_test::Suite
{
    void
    testProofPath()
    {
        testcase("ProofPath");
        LedgerServer server(*this, {.initLedgers = 1});
        auto const l = server.ledgerMaster.getClosedLedger();

        {
            // request, missing key
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processProofPathResponse(reply) == ReplayMsgStatus::BadData);
        }
        {
            // request, wrong hash
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            request->set_key(keylet::skip().key.data(), keylet::skip().key.size());
            UInt256 hash(1234567);
            request->set_ledgerhash(hash.data(), hash.size());
            auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(reply->has_error());
        }

        {
            // good request
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            request->set_key(keylet::skip().key.data(), keylet::skip().key.size());
            // generate response
            auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(!reply->has_error());
            BEAST_EXPECT(server.msgHandler.processProofPathResponse(reply) == ReplayMsgStatus::Ok);

            {
                // bad reply: invalid hash/key sizes
                {
                    // reply with undersized ledgerhash (31 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_ledgerhash(std::string(31, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with oversized ledgerhash (33 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_ledgerhash(std::string(33, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with empty ledgerhash
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_ledgerhash(std::string());
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with undersized key (31 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_key(std::string(31, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with oversized key (33 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_key(std::string(33, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with empty key
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_key(std::string());
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
            }

            {
                // bad reply
                // bad header
                std::string r(reply->ledgerheader());
                r.back()--;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processProofPathResponse(reply) ==
                    ReplayMsgStatus::Malformed);
                r.back()++;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processProofPathResponse(reply) == ReplayMsgStatus::Ok);
                // bad proof path
                reply->mutable_path()->RemoveLast();
                BEAST_EXPECT(
                    server.msgHandler.processProofPathResponse(reply) ==
                    ReplayMsgStatus::Malformed);
            }
        }
    }

    void
    testReplayDelta()
    {
        testcase("ReplayDelta");
        LedgerServer server(*this, {.initLedgers = 1});
        auto const l = server.ledgerMaster.getClosedLedger();

        {
            // request, missing hash
            auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
            auto reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::BadData);
            // request, wrong hash
            UInt256 hash(1234567);
            request->set_ledgerhash(hash.data(), hash.size());
            reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::BadData);
        }

        {
            // good request
            auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            auto const reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(!reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::Ok);

            {
                // bad reply: invalid hash sizes
                {
                    // reply with undersized ledgerhash (31 bytes)
                    auto const bad = std::make_shared<protocol::TMReplayDeltaResponse>(*reply);
                    bad->set_ledgerhash(std::string(31, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processReplayDeltaResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with oversized ledgerhash (33 bytes)
                    auto const bad = std::make_shared<protocol::TMReplayDeltaResponse>(*reply);
                    bad->set_ledgerhash(std::string(33, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processReplayDeltaResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with empty ledgerhash
                    auto const bad = std::make_shared<protocol::TMReplayDeltaResponse>(*reply);
                    bad->set_ledgerhash(std::string());
                    BEAST_EXPECT(
                        server.msgHandler.processReplayDeltaResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
            }

            {
                // bad reply
                // bad header
                std::string r(reply->ledgerheader());
                r.back()--;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processReplayDeltaResponse(reply) ==
                    ReplayMsgStatus::Malformed);
                r.back()++;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::Ok);
                // bad txns
                reply->mutable_transaction()->RemoveLast();
                BEAST_EXPECT(
                    server.msgHandler.processReplayDeltaResponse(reply) ==
                    ReplayMsgStatus::Malformed);
            }
        }
    }

    void
    testTruncatedHeader()
    {
        testcase("TruncatedLedgerHeader");
        LedgerServer server(*this, {.initLedgers = 1});
        auto const l = server.ledgerMaster.getClosedLedger();

        auto const runNoThrow = [this](auto fn, char const* what) {
            try
            {
                BEAST_EXPECT(fn() == ReplayMsgStatus::Malformed);
            }
            catch (std::exception const& e)
            {
                fail(
                    std::format("processor threw on truncated header ({}): {}", what, e.what()),
                    __FILE__,
                    __LINE__);
            }
            catch (...)
            {
                fail(
                    std::format("processor threw unknown exception ({}) on truncated header", what),
                    __FILE__,
                    __LINE__);
            }
        };

        {
            auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            auto reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(!reply->has_error());

            reply->set_ledgerheader(std::string(1, '\x00'));
            runNoThrow(
                [&] { return server.msgHandler.processReplayDeltaResponse(reply); }, "ReplayDelta");
        }

        {
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            request->set_key(keylet::skip().key.data(), keylet::skip().key.size());
            auto reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(!reply->has_error());

            reply->set_ledgerheader(std::string(1, '\x00'));
            runNoThrow(
                [&] { return server.msgHandler.processProofPathResponse(reply); }, "ProofPath");
        }
    }

    void
    testTaskParameter()
    {
        testcase("TaskParameter");

        auto const makeSkipList = [](int count) -> std::vector<UInt256> {
            std::vector<UInt256> sList;
            sList.reserve(count);
            for (int i = 0; i < count; ++i)
                sList.emplace_back(i);
            return sList;
        };

        LedgerReplayTask::TaskParameter tp10(InboundLedger::Reason::GENERIC, UInt256(10), 10);
        BEAST_EXPECT(!tp10.update(UInt256(777), 5, makeSkipList(10)));
        BEAST_EXPECT(!tp10.update(UInt256(10), 5, makeSkipList(8)));
        BEAST_EXPECT(tp10.update(UInt256(10), 10, makeSkipList(10)));

        // can merge to self
        BEAST_EXPECT(tp10.canMergeInto(tp10));

        // smaller task
        LedgerReplayTask::TaskParameter tp9(InboundLedger::Reason::GENERIC, UInt256(9), 9);

        BEAST_EXPECT(tp9.canMergeInto(tp10));
        BEAST_EXPECT(!tp10.canMergeInto(tp9));

        tp9.totalLedgers++;
        BEAST_EXPECT(!tp9.canMergeInto(tp10));
        tp9.totalLedgers--;
        BEAST_EXPECT(tp9.canMergeInto(tp10));

        tp9.reason = InboundLedger::Reason::CONSENSUS;
        BEAST_EXPECT(!tp9.canMergeInto(tp10));
        tp9.reason = InboundLedger::Reason::GENERIC;
        BEAST_EXPECT(tp9.canMergeInto(tp10));

        tp9.finishHash = UInt256(1234);
        BEAST_EXPECT(!tp9.canMergeInto(tp10));
        tp9.finishHash = UInt256(9);
        BEAST_EXPECT(tp9.canMergeInto(tp10));

        // larger task
        LedgerReplayTask::TaskParameter tp20(InboundLedger::Reason::GENERIC, UInt256(20), 20);
        BEAST_EXPECT(tp20.update(UInt256(20), 20, makeSkipList(20)));
        BEAST_EXPECT(tp10.canMergeInto(tp20));
        BEAST_EXPECT(tp9.canMergeInto(tp20));
        BEAST_EXPECT(!tp20.canMergeInto(tp10));
        BEAST_EXPECT(!tp20.canMergeInto(tp9));
    }

    void
    testConfig()
    {
        testcase("config test");
        {
            Config const c;
            BEAST_EXPECT(c.ledgerReplay == false);
        }

        {
            Config c;
            std::string const toLoad(R"xrpldConfig(
[ledger_replay]
1
)xrpldConfig");
            c.loadFromString(toLoad);
            BEAST_EXPECT(c.ledgerReplay == true);
        }

        {
            Config c;
            std::string const toLoad = R"xrpldConfig(
[ledger_replay]
0
)xrpldConfig";
            c.loadFromString(toLoad);
            BEAST_EXPECT(c.ledgerReplay == false);
        }
    }

    void
    testHandshake()
    {
        testcase("handshake test");
        auto const handshake = [&](bool client, bool server, bool expecting) -> bool {
            auto request = xrpl::makeRequest(true, false, client, false, false);
            HttpRequestType httpRequest;
            httpRequest.version(request.version());
            httpRequest.base() = request.base();
            bool const serverResult = peerFeatureEnabled(httpRequest, kFeatureLedgerReplay, server);
            if (serverResult != expecting)
                return false;

            beast::ip::Address const addr = boost::asio::ip::make_address("172.1.1.100");
            jtx::Env serverEnv(*this);
            serverEnv.app().config().ledgerReplay = server;
            auto const httpResp = xrpl::makeResponse(
                true, httpRequest, addr, addr, UInt256{1}, 1, {1, 0}, serverEnv.app());
            auto const clientResult = peerFeatureEnabled(httpResp, kFeatureLedgerReplay, client);
            return clientResult == expecting;
        };

        BEAST_EXPECT(handshake(false, false, false));
        BEAST_EXPECT(handshake(false, true, false));
        BEAST_EXPECT(handshake(true, false, false));
        BEAST_EXPECT(handshake(true, true, true));
    }

    void
    testAllLocal(int totalReplay)
    {
        testcase("local node has all the ledgers");
        auto const psBhvr = PeerSetBehavior::DropAll;
        auto const ilBhvr = InboundLedgersBehavior::DropAll;
        auto const peerFeature = PeerFeature::None;

        NetworkOfTwo net(*this, {.initLedgers = totalReplay + 1}, psBhvr, ilBhvr, peerFeature);

        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        for (int i = 0; i < totalReplay; ++i)
        {
            BEAST_EXPECT(l);
            if (l)
            {
                net.client.ledgerMaster.storeLedger(l);
                l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
            }
            else
            {
                break;
            }
        }

        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testAllInboundLedgers(int totalReplay)
    {
        testcase("all the ledgers from InboundLedgers");
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::None);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));

        // sweep() cleans up skipLists_ and deltas_ by removing entries whose
        // weak_ptr can no longer be locked. Those weak_ptrs expire only when the
        // last shared_ptr holder releases the sub-task. The sole owner is the
        // LedgerReplayTask, but a JobQueue worker thread may still hold a
        // temporary shared_ptr to a sub-task (from wptr.lock()) while executing
        // the timer job that drove the task to completion. If sweep() runs before
        // that thread unwinds, the weak_ptr is still lockable and the map entry
        // is not removed. We retry until the worker thread finishes.
        auto const waitForSweep = [&net] {
            for (auto numAttempts = 0; numAttempts < 20; ++numAttempts)
            {
                net.client.replayer.sweep();
                if (net.client.countsAsExpected(0, 0, 0))
                {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            return false;
        };
        BEAST_EXPECT(waitForSweep());
    }

    void
    testPeerSetBehavior(PeerSetBehavior peerSetBehavior, int totalReplay = 4)
    {
        switch (peerSetBehavior)
        {
            case PeerSetBehavior::Good:
                testcase("good network");
                break;
            case PeerSetBehavior::DropAlternate:
                testcase("network drops 50% messages");
                break;
            case PeerSetBehavior::Repeat:
                testcase("network repeats all messages");
                break;
            default:
                return;
        }

        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            peerSetBehavior,
            InboundLedgersBehavior::DropAll,
            PeerFeature::LedgerReplayEnabled);

        // feed client with start ledger since InboundLedgers drops all
        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        for (int i = 0; i < totalReplay - 1; ++i)
        {
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        }
        net.client.ledgerMaster.storeLedger(l);

        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testStop()
    {
        testcase("stop before timeout");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses;
        BEAST_EXPECT(net.client.checkStatus(
            finalHash, totalReplay, TaskStatus::NotDone, TaskStatus::NotDone, deltaStatuses));

        BEAST_EXPECT(net.client.countsAsExpected(1, 1, 0));
        net.client.replayer.stop();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testSkipListBadReply()
    {
        testcase("SkipListAcquire bad reply");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1 + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::DropAll,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        auto const skipList = net.client.findSkipListAcquire(finalHash);

        std::uint8_t payload[55] = {0x6A, 0x09, 0xE6, 0x67, 0xF3, 0xBC, 0xC9, 0x08, 0xB2};
        auto const item = makeShamapitem(UInt256(12345), Slice(payload, sizeof(payload)));
        skipList->processData(l->seq(), item);

        std::vector<TaskStatus> const deltaStatuses;
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Failed, deltaStatuses));

        // add another task
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay + 1);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Failed, deltaStatuses));
        BEAST_EXPECT(net.client.countsAsExpected(2, 1, 0));
    }

    void
    testLedgerDeltaBadReply()
    {
        testcase("LedgerDeltaAcquire bad reply");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropLedgerDeltaReply,
            InboundLedgersBehavior::DropAll,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.ledgerMaster.storeLedger(l);
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        auto const delta = net.client.findLedgerDeltaAcquire(l->header().parentHash);
        delta->processData(
            l->header(),  // wrong ledger info
            std::map<std::uint32_t, std::shared_ptr<STTx const>>());
        BEAST_EXPECT(net.client.taskStatus(delta) == TaskStatus::Failed);
        BEAST_EXPECT(
            net.client.taskStatus(net.client.findTask(finalHash, totalReplay)) ==
            TaskStatus::Failed);

        // add another task
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay + 1);
        BEAST_EXPECT(
            net.client.taskStatus(net.client.findTask(finalHash, totalReplay + 1)) ==
            TaskStatus::Failed);
    }

    void
    testLedgerReplayOverlap()
    {
        testcase("Overlap tasks");
        int const totalReplay = 5;
        NetworkOfTwo net(
            *this,
            {.initLedgers = (totalReplay * 3) + 1},
            PeerSetBehavior::Good,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);
        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);
        std::vector<TaskStatus> deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        // same range, same reason
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);
        BEAST_EXPECT(net.client.countsAsExpected(1, 1, totalReplay - 1));
        // same range, different reason
        net.client.replayer.replay(InboundLedger::Reason::CONSENSUS, finalHash, totalReplay);
        BEAST_EXPECT(net.client.countsAsExpected(2, 1, totalReplay - 1));

        // no overlap
        for (int i = 0; i < totalReplay + 2; ++i)
        {
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        }
        auto const finalHashEarly = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHashEarly, totalReplay);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHashEarly,
            totalReplay,
            TaskStatus::Completed,
            TaskStatus::Completed,
            deltaStatuses));  // deltaStatuses no change
        BEAST_EXPECT(net.client.waitForLedgers(finalHashEarly, totalReplay));
        BEAST_EXPECT(net.client.countsAsExpected(3, 2, 2 * (totalReplay - 1)));

        // partial overlap
        l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        auto const finalHashMoreEarly = l->header().parentHash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHashMoreEarly, totalReplay);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHashMoreEarly,
            totalReplay,
            TaskStatus::Completed,
            TaskStatus::Completed,
            deltaStatuses));  // deltaStatuses no change
        BEAST_EXPECT(net.client.waitForLedgers(finalHashMoreEarly, totalReplay));
        BEAST_EXPECT(net.client.countsAsExpected(4, 3, (2 * (totalReplay - 1)) + 2));

        // cover
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay * 3);
        deltaStatuses = std::vector<TaskStatus>((totalReplay * 3) - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash,
            totalReplay * 3,
            TaskStatus::Completed,
            TaskStatus::Completed,
            deltaStatuses));  // deltaStatuses changed
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay * 3));
        BEAST_EXPECT(net.client.countsAsExpected(5, 3, (totalReplay * 3) - 1));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    run() override
    {
        testProofPath();
        testReplayDelta();
        testTruncatedHeader();
        testTaskParameter();
        testConfig();
        testHandshake();
        testAllLocal(1);
        testAllLocal(3);
        testAllInboundLedgers(1);
        testAllInboundLedgers(4);
        testPeerSetBehavior(PeerSetBehavior::Good, 1);
        testPeerSetBehavior(PeerSetBehavior::Good);
        testPeerSetBehavior(PeerSetBehavior::DropAlternate);
        testPeerSetBehavior(PeerSetBehavior::Repeat);
        testStop();
        testSkipListBadReply();
        testLedgerDeltaBadReply();
        testLedgerReplayOverlap();
    }
};

struct LedgerReplayerTimeout_test : public beast::unit_test::Suite
{
    void
    testSkipListTimeout()
    {
        testcase("SkipListAcquire timeout");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses;
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Failed, deltaStatuses));

        // sweep
        BEAST_EXPECT(net.client.countsAsExpected(1, 1, 0));
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testLedgerDeltaTimeout()
    {
        testcase("LedgerDeltaAcquire timeout");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.ledgerMaster.storeLedger(l);
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> deltaStatuses(totalReplay - 1, TaskStatus::Failed);
        deltaStatuses.back() = TaskStatus::Completed;  // in client ledgerMaster
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Completed, deltaStatuses));

        // sweep
        BEAST_EXPECT(net.client.countsAsExpected(1, 1, totalReplay - 1));
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    run() override
    {
        testSkipListTimeout();
        testLedgerDeltaTimeout();
    }
};

struct LedgerReplayerLong_test : public beast::unit_test::Suite
{
    void
    run() override
    {
        testcase("Acquire 1000 ledgers");
        int const totalReplay = 250;
        int const rounds = 4;
        NetworkOfTwo net(
            *this,
            {.initLedgers = (totalReplay * rounds) + 1},
            PeerSetBehavior::Good,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        std::vector<UInt256> finishHashes;
        auto l = net.server.ledgerMaster.getClosedLedger();
        for (int i = 0; i < rounds; ++i)
        {
            finishHashes.push_back(l->header().hash);
            for (int j = 0; j < totalReplay; ++j)
            {
                l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
            }
        }
        BEAST_EXPECT(finishHashes.size() == rounds);

        for (int i = 0; i < rounds; ++i)
        {
            net.client.replayer.replay(
                InboundLedger::Reason::GENERIC, finishHashes[i], totalReplay);
        }

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        for (int i = 0; i < rounds; ++i)
        {
            BEAST_EXPECT(net.client.waitAndCheckStatus(
                finishHashes[i],
                totalReplay,
                TaskStatus::Completed,
                TaskStatus::Completed,
                deltaStatuses));
        }

        BEAST_EXPECT(net.client.waitForLedgers(finishHashes[0], totalReplay * rounds));
        BEAST_EXPECT(net.client.countsAsExpected(rounds, rounds, rounds * (totalReplay - 1)));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }
};

BEAST_DEFINE_TESTSUITE(LedgerReplay, app, xrpl);
BEAST_DEFINE_TESTSUITE_PRIO(LedgerReplayer, app, xrpl, 1);
BEAST_DEFINE_TESTSUITE(LedgerReplayerTimeout, app, xrpl);
BEAST_DEFINE_TESTSUITE_MANUAL(LedgerReplayerLong, app, xrpl);

}  // namespace xrpl::test
