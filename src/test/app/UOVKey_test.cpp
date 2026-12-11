#include <test/jtx/AMM.h>
#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/batch.h>
#include <test/jtx/directory.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/publickeyset.h>
#include <test/jtx/regkey.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/txflags.h>
#include <test/jtx/utility.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Batch.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace xrpl::test {

namespace {

/**
 * The base fee of the open ledger, which the build sets with
 * UNIT_TEST_REFERENCE_FEE.
 */
XRPAmount
baseFee(jtx::Env const& env)
{
    return env.current()->fees().base;
}

/**
 * What a publishing PublicKeySet pays for the 46,593 bytes of an OV-Ip key form:
 * one base fee for each 10 bytes.
 */
XRPAmount
byteFee(jtx::Env const& env)
{
    return XRPAmount{baseFee(env).drops() * 46'593 / 10};
}

}  // namespace

class UOVKey_test : public beast::unit_test::Suite
{
    /**
     * Fund the account whose AccountID is the key id, so that the key is
     * the account's master key and its only key.
     */
    static jtx::Account
    fundKeyAccount(jtx::Env& env, jtx::UOVValidatorKey const& key)
    {
        jtx::Account const account{"uov", key.keyID};
        env(jtx::pay(env.master, account, jtx::XRP(10'000)));
        env.close();
        return account;
    }

    /**
     * Fund the account of a key and publish the key, signed by the key.
     */
    static jtx::Account
    fundAndPublish(jtx::Env& env, jtx::UOVValidatorKey const& key)
    {
        auto const account = fundKeyAccount(env, key);
        env(jtx::publicKeySet::set(account, key.keyForm),
            jtx::publicKeySet::Sig(key),
            jtx::publicKeySet::setFee(env));
        env.close();
        return account;
    }

    /**
     * The preflight result of a transaction.
     */
    static TER
    preflightResult(jtx::Env& env, jtx::JTx const& jt)
    {
        return preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal).ter;
    }

    /**
     * Apply a transaction to the open ledger directly, without the screen
     * that submit runs before it.
     */
    static TER
    applyDirect(jtx::Env& env, jtx::JTx const& jt)
    {
        TER ter = tefINTERNAL;
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
            auto const result = xrpl::apply(env.app(), view, *jt.stx, TapNone, j);
            ter = result.ter;
            return result.applied;
        });
        return ter;
    }

    /**
     * Submit a signed transaction through the submit RPC.
     *
     * @return The result object of the RPC.
     */
    static json::Value
    submitBlob(jtx::Env& env, jtx::JTx const& jt)
    {
        Serializer s;
        jt.stx->add(s);
        return env.rpc("submit", strHex(s.slice()))[jss::result];
    }

    /**
     * Deliver a transaction as a TMTransaction of `peer` and wait for the
     * jobs it starts.
     */
    static void
    relayTransaction(jtx::Env& env, CapturePeer& peer, STObject const& tx)
    {
        Serializer s;
        tx.add(s);
        auto const message = std::make_shared<protocol::TMTransaction>();
        message->set_rawtransaction(s.data(), s.size());
        message->set_status(protocol::tsNEW);
        peer.onMessage(message);
        env.app().getJobQueue().rendezvous();
    }

    void
    testSingleSign(FeatureBitset features)
    {
        testcase("Single-sign by reference");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundAndPublish(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        env(pay(account, bob, XRP(100)), publicKeySet::Sig(key));
        env.close();
        env.require(Balance(bob, XRP(10'100)));

        // The reference names the master key: a flag that only the master key
        // may set.
        env(fset(account, asfNoFreeze), publicKeySet::Sig(key));
        env.close();
        env.require(Flags(account, asfNoFreeze));
    }

    void
    testCacheTakesLedgerKeys(FeatureBitset features)
    {
        testcase("The account key cache takes only keys of ledger entries that verified");
        using namespace jtx;

        Env env{*this, features};

        // A key that signs the PublicKeySet that publishes it is not read from a
        // ledger entry.
        auto const key = randomUOVValidatorKey();
        auto const account = fundAndPublish(env, key);
        BEAST_EXPECTS(!uov::detail::isExpansionCached(makeSlice(key.keyForm)), strHex(key.seed));

        // A KeySignature that does not verify.
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();
        auto const junk = randomUOVValidatorKey();
        env(publicKeySet::set(alice, junk.keyForm),
            publicKeySet::KeySig(randomUOVValidatorKey()),
            publicKeySet::setFee(env),
            Ter(telENV_RPC_FAILED));
        env.close();
        BEAST_EXPECTS(!uov::detail::isExpansionCached(makeSlice(junk.keyForm)), strHex(junk.seed));

        // A signature by reference to the published key.
        env(noop(account), publicKeySet::Sig(key));
        env.close();
        BEAST_EXPECTS(uov::detail::isExpansionCached(makeSlice(key.keyForm)), strHex(key.seed));
    }

    void
    testMultiSignMixed(FeatureBitset features)
    {
        testcase("Multi-sign with secp256k1, Ed25519 and UOV signers");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const secp{"secp", KeyType::Secp256k1};
        Account const ed{"ed", KeyType::Ed25519};
        auto const key = uovVectorKey(1);
        Account const uov{"uovSigner", key.keyID};
        env.fund(XRP(10'000), alice);
        env.close();

        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env(signers(alice, 3, {{secp, 1}, {ed, 1}, {uov, 1}}));
        env.close();

        auto const seq = env.seq(alice);
        env(noop(alice),
            publicKeySet::Msig({
                {.account = secp, .key = secp},
                {.account = ed, .key = ed},
                {.account = uov, .key = key},
            }),
            Fee(drops(baseFee(env) * (1 + 3))));
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
    }

    void
    testBatchSigner(FeatureBitset features)
    {
        testcase("Batch inner signer by reference");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundAndPublish(env, key);
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const seq = env.seq(alice);
        env(batch::outer(alice, seq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(account, bob, XRP(2)), env.seq(account)),
            publicKeySet::BatchSig(account, key));
        env.close();
        env.require(Balance(bob, XRP(10'003)));
    }

    void
    testSponsor(FeatureBitset features)
    {
        testcase("Sponsor signature by reference");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const sponsor = fundAndPublish(env, key);
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const aliceBefore = env.balance(alice).value();
        auto const sponsorBefore = env.balance(sponsor).value();
        env(noop(alice),
            sponsor::As(sponsor, spfSponsorFee),
            publicKeySet::Sig(key, &sfSponsorSignature),
            Fee(drops(baseFee(env))));
        env.close();

        // The sponsor paid the fee.
        BEAST_EXPECTS(
            env.balance(alice).value() == aliceBefore, env.balance(alice).value().getText());
        auto const paid = sponsorBefore - env.balance(sponsor).value();
        BEAST_EXPECTS(paid == drops(baseFee(env)).value(), paid.getText());
    }

    void
    testReserveSponsor(FeatureBitset features)
    {
        testcase("A sponsor holds the reserve of a PublishedKey entry");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const sponsor{"sponsor"};
        env.fund(XRP(10'000), alice, sponsor);
        env.close();

        auto const key = uovVectorKey(1);
        env(publicKeySet::set(alice, key.keyForm),
            sponsor::As(sponsor, spfSponsorReserve),
            Sig(sfSponsorSignature, sponsor),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();

        auto const sle = env.le(keylet::publishedKey(key.keyID));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(~sfSponsor) == sponsor.id());
        BEAST_EXPECTS(sle->at(sfOwner) == alice.id(), to_string(sle->at(sfOwner)));
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
        BEAST_EXPECTS(
            env.sponsoredOwnerCount(alice) == 1, std::to_string(env.sponsoredOwnerCount(alice)));
        BEAST_EXPECTS(
            env.sponsoringOwnerCount(sponsor) == 1,
            std::to_string(env.sponsoringOwnerCount(sponsor)));

        env(publicKeySet::del(alice, key.keyID));
        env.close();
        BEAST_EXPECT(!env.le(keylet::publishedKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
        BEAST_EXPECTS(
            env.sponsoredOwnerCount(alice) == 0, std::to_string(env.sponsoredOwnerCount(alice)));
        BEAST_EXPECTS(
            env.sponsoringOwnerCount(sponsor) == 0,
            std::to_string(env.sponsoringOwnerCount(sponsor)));
    }

    void
    testPublishWithTicket(FeatureBitset features)
    {
        testcase("A PublicKeySet that uses a Ticket");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const ticketSeq = env.seq(alice) + 1;
        env(ticket::create(alice, 1));
        env.close();
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));

        // The Ticket is consumed and the entry is added: the owner count stays 1.
        auto const key = uovVectorKey(1);
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            ticket::Use(ticketSeq),
            publicKeySet::setFee(env));
        env.close();
        BEAST_EXPECT(env.le(keylet::publishedKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
    }

    void
    testFullOwnerDirectory(FeatureBitset features)
    {
        testcase("A PublicKeySet with no room in the owner directory");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // 64 tickets fill two pages of 32 entries. The second page becomes the last page that
        // a directory can have. All of it is in one open ledger, which is where bumpLastPage
        // has its effect.
        std::uint32_t const ticketSeq{env.seq(alice) + 1};
        env(ticket::create(alice, 64));
        env.close();
        BEAST_EXPECT(
            directory::bumpLastPage(
                env,
                directory::maximumPageIndex(env),
                keylet::ownerDir(alice.id()),
                directory::adjustOwnerNode));

        // No room for the entry: the transaction takes its fee and adds nothing.
        auto const key = uovVectorKey(1);
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env),
            Ter(tecDIR_FULL));
        BEAST_EXPECT(!env.le(keylet::publishedKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 64, std::to_string(env.ownerCount(alice)));

        // A ticket of the last page goes: room for the entry.
        env(noop(alice), ticket::Use(ticketSeq + 40));
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        BEAST_EXPECT(env.le(keylet::publishedKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 64, std::to_string(env.ownerCount(alice)));
    }

    void
    testPublishNotSignedByTheKey(FeatureBitset features)
    {
        testcase("A PublicKeySet that the published key does not sign names the reason in the log");
        using namespace jtx;

        // The Debug line goes to a string, which has it when the server is gone.
        std::string logs;
        {
            Env env{
                *this,
                envconfig(),
                features,
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Debug};
            Account const alice{"alice"};
            env.fund(XRP(10'000), alice);
            env.close();

            // alice signs with her own key, and the transaction has no KeySignature.
            env(publicKeySet::set(alice, uovVectorKey(1).keyForm),
                publicKeySet::setFee(env),
                Ter(temMALFORMED));
        }
        BEAST_EXPECT(
            logs.contains("PublicKeySet: the key signs neither the transaction nor KeySignature."));
    }

    void
    testPublishMultiSignedWithoutKeySignature(FeatureBitset features)
    {
        testcase("A multi-signed PublicKeySet that publishes a key needs KeySignature");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        // The SigningPubKey of a multi-signed transaction is empty, so the
        // published key does not sign the transaction.
        auto const key = uovVectorKey(1);
        auto const seq = env.seq(alice);
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::Msig({{.account = bob, .key = bob}}),
            publicKeySet::setFee(env),
            Ter(temMALFORMED));
        env.close();

        BEAST_EXPECT(!env.le(keylet::publishedKey(key.keyID)));
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testCounterparty(FeatureBitset features)
    {
        testcase("Counterparty signature by reference");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const counterparty = fundKeyAccount(env, key);
        Account const lender{"lender"};
        env.fund(XRP(10'000), lender);
        env.close();

        // No loan broker: once the signatures pass, LoanSet stops at its
        // missing broker.
        auto const loanSet = [&] {
            auto jv = loan::set(lender, UInt256{1}, Number{100});
            jv[sfCounterparty] = counterparty.human();
            return jv;
        };
        env(loanSet(),
            publicKeySet::Sig(key, &sfCounterpartySignature),
            Fee(drops(baseFee(env) * 2)),
            Ter(terNO_PUBLISHED_KEY));
        env.close();

        env(publicKeySet::set(counterparty, key.keyForm),
            publicKeySet::Sig(key),
            publicKeySet::setFee(env));
        env.close();
        env(loanSet(),
            publicKeySet::Sig(key, &sfCounterpartySignature),
            Fee(drops(baseFee(env) * 2)),
            Ter(tecNO_ENTRY));
        env.close();
    }

    void
    testAccountDeleteByReference(FeatureBitset features)
    {
        testcase("A UOV-only account deletes itself by reference");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundAndPublish(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        incLgrSeqForAccDel(env, account);
        env(acctdelete(account, bob),
            publicKeySet::Sig(key),
            Fee{drops(env.current()->fees().increment)});
        env.close();

        BEAST_EXPECT(!env.le(keylet::account(account.id())));
        BEAST_EXPECT(!env.le(keylet::publishedKey(key.keyID)));
    }

    void
    testNoKeyThenPublish(FeatureBitset features)
    {
        testcase("terNO_PUBLISHED_KEY, then the same blob applies after publication");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = uovVectorKey(2);
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();

        // The local submission is held.
        auto const seq = env.seq(bob);
        auto const jt = env.jt(noop(bob), publicKeySet::Sig(key));
        Serializer blob;
        jt.stx->add(blob);
        auto const submitted = env.rpc("submit", strHex(blob.slice()))[jss::result];
        BEAST_EXPECTS(
            submitted[jss::engine_result] == "terNO_PUBLISHED_KEY", submitted.toStyledString());
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq, std::to_string(env.seq(bob)));

        // After publication, the held blob applies with its own signature.
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq + 1, std::to_string(env.seq(bob)));
        auto const [tx, meta] = env.closed()->txRead(jt.stx->getTransactionID());
        if (!BEAST_EXPECT(tx && meta))
            return;
        BEAST_EXPECTS(
            meta->getFieldU8(sfTransactionResult) == TERtoInt(tesSUCCESS),
            std::to_string(meta->getFieldU8(sfTransactionResult)));
    }

    void
    testBadSignature(FeatureBitset features)
    {
        testcase("A signature that does not verify");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        // No cache holds the expansion of this key, so preflight2, which has
        // no ledger, does not verify the reference.
        auto const key = randomUOVValidatorKey();
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();

        // Applied without the screen of submit: preclaim verifies the
        // reference against its view.
        auto const seq = env.seq(bob);
        auto const forgedTer =
            applyDirect(env, env.jt(noop(bob), publicKeySet::Sig(key).signedWith(uovVectorKey(0))));
        BEAST_EXPECTS(forgedTer == temINVALID, transToken(forgedTer));

        // Submitted: the screen refuses it.
        auto const result =
            submitBlob(env, env.jt(noop(bob), publicKeySet::Sig(key).signedWith(uovVectorKey(0))));
        BEAST_EXPECTS(result[jss::error] == "invalidTransaction", to_string(result));
        BEAST_EXPECTS(
            result[jss::error_exception] == "fails local checks: Invalid signature.",
            to_string(result));
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq, std::to_string(env.seq(bob)));
    }

    void
    testScreening(FeatureBitset features)
    {
        testcase("Screening keeps a good or bad verdict, never a miss");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        // No cache holds the expansion of this key, so a signature by it is
        // verified only from a ledger entry.
        auto const key = randomUOVValidatorKey();
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();

        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const rules = env.current()->rules();
        auto const good = env.jt(noop(bob), publicKeySet::Sig(key));
        auto const bad = env.jt(noop(bob), publicKeySet::Sig(key).signedWith(uovVectorKey(0)));

        // The key is not published: a miss is neither bad nor kept, and the
        // transaction does not apply.
        {
            auto const [validity, reason] =
                checkValidity(router, *bad.stx, rules, networkID, env.current().get());
            BEAST_EXPECTS(validity == Validity::Valid, reason);
        }
        {
            auto const [validity, reason] =
                checkValidity(router, *good.stx, rules, networkID, env.current().get());
            BEAST_EXPECTS(validity == Validity::Valid, reason);
        }
        auto const seq = env.seq(bob);
        auto const goodTer = applyDirect(env, good);
        BEAST_EXPECTS(goodTer == terNO_PUBLISHED_KEY, transToken(goodTer));
        BEAST_EXPECTS(env.seq(bob) == seq, std::to_string(env.seq(bob)));

        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();

        auto const [badValidity, badReason] =
            checkValidity(router, *bad.stx, rules, networkID, env.current().get());
        BEAST_EXPECTS(badValidity == Validity::SigBad, badReason);
        auto const [goodValidity, goodReason] =
            checkValidity(router, *good.stx, rules, networkID, env.current().get());
        BEAST_EXPECTS(goodValidity == Validity::Valid, goodReason);

        // Without a ledger the bad verdict is kept.
        auto const [keptValidity, keptReason] = checkValidity(router, *bad.stx, rules, networkID);
        BEAST_EXPECTS(
            keptValidity == Validity::SigBad && keptReason == "Transaction has bad signature.",
            keptReason);
    }

    void
    testVerdictPerAmendment(FeatureBitset features)
    {
        testcase("A signature verdict holds only for its QuantumUOV value");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundAndPublish(env, key);
        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const on = env.current()->rules();
        // The rules of every amendment but QuantumUOV.
        Env envOff{*this, features - featureQuantumUOV};
        auto const off = envOff.current()->rules();

        // A bad verdict reached without QuantumUOV is not read with it.
        auto const first = env.jt(noop(account), publicKeySet::Sig(key));
        auto const [firstOff, firstOffReason] = checkValidity(router, *first.stx, off, networkID);
        BEAST_EXPECTS(
            firstOff == Validity::SigBad &&
                firstOffReason == "Transaction signs with a UOV reference before QuantumUOV.",
            firstOffReason);
        auto const [firstOn, firstReason] =
            checkValidity(router, *first.stx, on, networkID, env.current().get());
        BEAST_EXPECTS(firstOn == Validity::Valid, firstReason);

        // A good verdict reached with QuantumUOV is not read without it.
        auto const second =
            env.jt(noop(account), publicKeySet::Sig(key), Seq(env.seq(account) + 1));
        auto const [secondOn, secondOnReason] =
            checkValidity(router, *second.stx, on, networkID, env.current().get());
        BEAST_EXPECTS(secondOn == Validity::Valid, secondOnReason);
        auto const [secondOff, secondOffReason] =
            checkValidity(router, *second.stx, off, networkID);
        BEAST_EXPECTS(
            secondOff == Validity::SigBad &&
                secondOffReason == "Transaction signs with a UOV reference before QuantumUOV.",
            secondOffReason);

        // A bad verdict on a reference is final only with QuantumUOV.
        BEAST_EXPECT(!sigBadIsFinal(*first.stx, off));
        BEAST_EXPECT(sigBadIsFinal(*first.stx, on));

        // A bad verdict on a role signature is final only with fixCleanup3_4_0.
        Env envNoCleanup{*this, features - fixCleanup3_4_0};
        auto const noCleanup = envNoCleanup.current()->rules();
        Account const alice{"alice"};
        Account const other{"other"};
        env.fund(XRP(10'000), alice, other);
        env.close();
        auto const sponsored =
            env.jt(noop(alice), sponsor::As(other, spfSponsorFee), Sig(sfSponsorSignature, other));
        BEAST_EXPECT(!sigBadIsFinal(*sponsored.stx, noCleanup));
        BEAST_EXPECT(sigBadIsFinal(*sponsored.stx, on));
        auto loanSet = loan::set(alice, UInt256{1}, Number{100});
        loanSet[sfCounterparty] = other.human();
        auto const countersigned =
            env.jt(loanSet, Sig(sfCounterpartySignature, other), Fee(drops(baseFee(env) * 2)));
        BEAST_EXPECT(!sigBadIsFinal(*countersigned.stx, noCleanup));

        // A bad verdict on a classical signature is final under any rules.
        BEAST_EXPECT(sigBadIsFinal(*env.jt(noop(alice)).stx, off));
    }

    void
    testRefusedBeforeActivationIsNotBad(FeatureBitset features)
    {
        testcase("A transaction refused before QuantumUOV is not BAD after it");
        using namespace jtx;

        // alice names the account of a UOV key as her regular key before QuantumUOV, and
        // signs two payments with that key: one submitted to this server, one relayed by a
        // peer. Both are refused, and neither is marked BAD, so both apply once QuantumUOV
        // is enabled and the key is published.
        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = uovVectorKey(1);
        Account const uov{"uovSigner", key.keyID};
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(alice, uov));
        env.close();

        auto const seq = env.seq(alice);
        auto const fee = Fee(drops(baseFee(env)));
        auto const submitted =
            env.jt(pay(alice, bob, XRP(1)), publicKeySet::Sig(key), Seq(seq + 1), fee);
        auto const relayed =
            env.jt(pay(alice, bob, XRP(2)), publicKeySet::Sig(key), Seq(seq + 2), fee);

        auto const before = submitBlob(env, submitted);
        BEAST_EXPECTS(before[jss::error] == "invalidTransaction", to_string(before));
        BEAST_EXPECTS(
            before[jss::error_exception] ==
                "fails local checks: Transaction signs with a UOV reference before QuantumUOV.",
            to_string(before));
        {
            auto const refusal =
                checkIngressValidity(env.app(), *submitted.stx, env.current()->rules()).refusal;
            BEAST_EXPECTS(
                refusal == IngressRefusal::BeforeActivation,
                std::to_string(std::to_underlying(refusal)));
        }

        // A bad signature of a key that is no reference does not wait for QuantumUOV: it is
        // invalid.
        {
            STTx local = *env.jt(pay(alice, bob, XRP(3)), Sig(alice), Seq(seq + 3), fee).stx;
            auto signature = local.getFieldVL(sfTxnSignature);
            signature.back() ^= 0x01;
            local.setFieldVL(sfTxnSignature, signature);
            // An STTx keeps the ID of its bytes at construction, so parse the changed bytes
            // to get their ID.
            Serializer s;
            local.add(s);
            SerialIter sit{s.slice()};
            auto const refusal =
                checkIngressValidity(env.app(), STTx{sit}, env.current()->rules()).refusal;
            BEAST_EXPECTS(
                refusal == IngressRefusal::Invalid, std::to_string(std::to_underlying(refusal)));
        }

        auto const peer = makeCapturePeer(env);
        relayTransaction(env, *peer, *relayed.stx);

        // The peer can hold a newer validated ledger: it is charged as for useless data.
        if (BEAST_EXPECTS(peer->charges().size() == 1, std::to_string(peer->charges().size())))
        {
            BEAST_EXPECTS(
                peer->charges().back() == resource::kFeeUselessData,
                peer->charges().back().label());
        }

        auto& router = env.app().getHashRouter();
        for (auto const& [name, jt] : {std::pair{"submitted", &submitted}, {"relayed", &relayed}})
        {
            BEAST_EXPECTS(
                !any(router.getFlags(jt->stx->getTransactionID()) & HashRouterFlags::BAD), name);
        }

        env.enableFeature(featureQuantumUOV);
        env.close();
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env),
            Sig(alice));
        env.close();

        for (auto const& [name, jt] : {std::pair{"submitted", &submitted}, {"relayed", &relayed}})
        {
            auto const after = submitBlob(env, *jt);
            BEAST_EXPECTS(
                after[jss::engine_result] == "tesSUCCESS",
                std::string(name) + " " + after[jss::engine_result].asString());
        }
        env.close();
        env.require(Balance(bob, XRP(10'003)));
    }

    void
    testClusterPeerUovSignature(FeatureBitset features)
    {
        testcase("A cluster peer cannot stand in for a UOV signature");
        using namespace jtx;

        // A server that is not a validator, with the peer's node key in [cluster_nodes].
        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        Env env{
            *this,
            envconfig([&nodeKey](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kClusterNodes)
                    .append(toBase58(TokenType::NodePublic, nodeKey));
                return cfg;
            }),
            features};
        auto const key = uovVectorKey(0);
        auto const account = fundAndPublish(env, key);
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env, nodeKey);
        BEAST_EXPECT(peer->cluster());

        // A transaction signed by a UOV reference, with a forged signature: refused.
        auto const seq = env.seq(account);
        auto const signedByUov = env.jt(noop(account), publicKeySet::Sig(key));
        STObject forged = *signedByUov.stx;
        auto sig = forged.getFieldVL(sfTxnSignature);
        sig[0] ^= 0xFF;
        forged.setFieldVL(sfTxnSignature, sig);
        relayTransaction(env, *peer, forged);
        env.close();
        BEAST_EXPECTS(env.seq(account) == seq, std::to_string(env.seq(account)));
        BEAST_EXPECT(std::ranges::any_of(peer->charges(), [](auto const& c) {
            return c == resource::kFeeInvalidSignature;
        }));

        // A secp256k1 transaction from a cluster peer applies, as before.
        auto const aliceSeq = env.seq(alice);
        auto const charged = peer->charges().size();
        relayTransaction(env, *peer, *env.jt(noop(alice)).stx);
        env.close();
        BEAST_EXPECTS(env.seq(alice) == aliceSeq + 1, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().size() == charged, std::to_string(peer->charges().size()));

        // Under local load a cluster peer's transaction pays the unscaled fee, with a UOV
        // reference as with a secp256k1 key. The first raise only counts; the next two
        // take the load factor from 256 to 400, less than four times the base.
        auto& feeTrack = env.app().getFeeTrack();
        feeTrack.raiseLocalFee();
        feeTrack.raiseLocalFee();
        feeTrack.raiseLocalFee();
        BEAST_EXPECTS(feeTrack.getLoadFactor() == 400, std::to_string(feeTrack.getLoadFactor()));
        BEAST_EXPECTS(feeTrack.getLoadBase() == 256, std::to_string(feeTrack.getLoadBase()));

        auto const uovSeq = env.seq(account);
        auto const loadedAliceSeq = env.seq(alice);
        relayTransaction(
            env,
            *peer,
            *env.jt(noop(account), publicKeySet::Sig(key), Fee(drops(baseFee(env)))).stx);
        relayTransaction(env, *peer, *env.jt(noop(alice), Fee(drops(baseFee(env)))).stx);
        env.close();
        BEAST_EXPECTS(env.seq(account) == uovSeq + 1, std::to_string(env.seq(account)));
        BEAST_EXPECTS(env.seq(alice) == loadedAliceSeq + 1, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().size() == charged, std::to_string(peer->charges().size()));
    }

    void
    testClusterPeerWithoutQuantumUOV(FeatureBitset features)
    {
        testcase("A cluster peer's transaction by a UOV reference is refused without QuantumUOV");
        using namespace jtx;

        // A server that is not a validator, with the peer's node key in [cluster_nodes].
        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        Env env{
            *this,
            envconfig([&nodeKey](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kClusterNodes)
                    .append(toBase58(TokenType::NodePublic, nodeKey));
                return cfg;
            }),
            features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = uovVectorKey(1);
        env.fund(XRP(10'000), alice, bob);
        env.close();
        // An AccountID has no key type: alice names the account of a UOV key as her regular
        // key without QuantumUOV.
        env(regkey(alice, Account{"uovSigner", key.keyID}));
        env.close();

        auto const peer = makeCapturePeer(env, nodeKey);
        BEAST_EXPECT(peer->cluster());

        auto const seq = env.seq(alice);
        auto const payment =
            env.jt(pay(alice, bob, XRP(1)), publicKeySet::Sig(key), Fee(drops(baseFee(env))));
        relayTransaction(env, *peer, *payment.stx);
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        env.require(Balance(bob, XRP(10'000)));

        // The peer can hold a newer validated ledger: it is charged as for useless data, and
        // the transaction is not marked BAD.
        if (BEAST_EXPECTS(peer->charges().size() == 1, chargesText(peer->charges())))
        {
            BEAST_EXPECTS(
                peer->charges().back() == resource::kFeeUselessData,
                peer->charges().back().label());
        }
        BEAST_EXPECT(!any(
            env.app().getHashRouter().getFlags(payment.stx->getTransactionID()) &
            HashRouterFlags::BAD));
    }

    void
    testSignerEntryWithoutQuantumUOV(FeatureBitset features)
    {
        testcase("A SignerEntry names the account of a UOV key without QuantumUOV");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const uov{"uovSigner", uovVectorKey(1).keyID};
        env.fund(XRP(10'000), alice);
        env.close();

        env(signers(alice, 1, {{uov, 1}}));
        env.close();

        auto const signerList = env.le(keylet::signerList(alice));
        if (!BEAST_EXPECT(signerList))
            return;
        auto const& entries = signerList->getFieldArray(sfSignerEntries);
        if (!BEAST_EXPECTS(entries.size() == 1, std::to_string(entries.size())))
            return;
        auto const signer = strHex(entries[0].getAccountID(sfAccount));
        BEAST_EXPECTS(signer == "41EF5307956C374A7F5F65ACE840BB520DB772F9", signer);
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));
    }

    void
    testNoKeyFromPeerHeldThenApplied(FeatureBitset features)
    {
        testcase(
            "A peer's transaction with terNO_PUBLISHED_KEY is held and applies after publication");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = uovVectorKey(2);
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();

        // A peer relays bob's transaction before the key is published.
        auto const peer = makeCapturePeer(env);
        auto const seq = env.seq(bob);
        auto const jt = env.jt(noop(bob), publicKeySet::Sig(key));
        relayTransaction(env, *peer, *jt.stx);

        // The key is published in the same open ledger.
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq + 1, std::to_string(env.seq(bob)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        auto const [tx, meta] = env.closed()->txRead(jt.stx->getTransactionID());
        if (!BEAST_EXPECT(tx && meta))
            return;
        BEAST_EXPECTS(
            meta->getFieldU8(sfTransactionResult) == TERtoInt(tesSUCCESS),
            std::to_string(meta->getFieldU8(sfTransactionResult)));
    }

    void
    testNoKeyFromPeerDropped(FeatureBitset features)
    {
        testcase("A peer's transaction with terNO_PUBLISHED_KEY is dropped after it was held once");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const key = uovVectorKey(2);
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();

        auto const peer = makeCapturePeer(env);
        auto const seq = env.seq(bob);
        relayTransaction(env, *peer, *env.jt(noop(bob), publicKeySet::Sig(key)).stx);

        // Two ledgers close with no publication: the transaction is no longer held when the
        // key is published.
        env.close();
        env.close();
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();
        BEAST_EXPECTS(env.seq(bob) == seq, std::to_string(env.seq(bob)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    testSecp256k1ToUov(FeatureBitset features)
    {
        using namespace jtx;

        // A secp256k1 account publishes a UOV key, names it as its regular key
        // or its only signer, and then disables its secp256k1 master key. From
        // then on only the UOV key signs for it.
        for (bool const signerList : {false, true})
        {
            testcase << "secp256k1 to UOV by " << (signerList ? "SignerList" : "SetRegularKey");

            Env env{*this, features};
            Account const alice{"alice", KeyType::Secp256k1};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            auto const key = uovVectorKey(1);
            Account const uov{"uovSigner", key.keyID};
            env(publicKeySet::set(alice, key.keyForm),
                publicKeySet::KeySig(key),
                publicKeySet::setFee(env));
            if (signerList)
            {
                env(signers(alice, 1, {{uov, 1}}));
            }
            else
            {
                env(regkey(alice, uov));
            }
            env.close();

            // A transaction signed by the UOV key, as the regular key or as the signer.
            auto const byUov = [&](json::Value const& jv, TER ter) {
                if (signerList)
                {
                    env(jv,
                        publicKeySet::Msig({{.account = uov, .key = key}}),
                        Fee(drops(baseFee(env) * 2)),
                        Ter(ter));
                }
                else
                {
                    env(jv, publicKeySet::Sig(key), Ter(ter));
                }
                env.close();
            };

            env(fset(alice, asfDisableMaster), Sig(alice));
            env.close();
            BEAST_EXPECT(env.le(alice)->isFlag(lsfDisableMaster));

            env(pay(alice, bob, XRP(1)), Sig(alice), Ter(tefMASTER_DISABLED));
            env.close();
            byUov(pay(alice, bob, XRP(1)), tesSUCCESS);
            env.require(Balance(bob, XRP(10'001)));
        }
    }

    void
    testPreclaimKeepsVerdict(FeatureBitset features)
    {
        testcase("Preclaim keeps the verdict of the screen");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const secp{"secp", KeyType::Secp256k1};
        auto const key = randomUOVValidatorKey();
        Account const uov{"uovSigner", key.keyID};
        env.fund(XRP(10'000), alice);
        env.close();
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env(signers(alice, 2, {{secp, 1}, {uov, 1}}));
        env.close();

        // A multi-signed noop whose signature by `badSigner` is changed.
        auto const withBadSignature = [&](Account const& badSigner) {
            auto jt = env.jt(
                noop(alice),
                publicKeySet::Msig({{.account = secp, .key = secp}, {.account = uov, .key = key}}),
                Fee(drops(baseFee(env) * (1 + 2))));
            for (auto& signer : jt.jv[sfSigners])
            {
                auto& jo = signer[sfSigner];
                if (jo[jss::Account].asString() != badSigner.human())
                    continue;
                auto sig = *strUnHex(jo[sfTxnSignature].asString());
                sig[sig.size() / 2] ^= 0x01;
                jo[sfTxnSignature] = strHex(sig);
            }
            jt.stx = std::make_shared<STTx const>(parse(jt.jv));
            return jt;
        };

        // Without a verdict, preflight refuses a bad secp256k1 signature, and
        // preclaim refuses a bad signature by reference: preflight has no
        // ledger to read the key from. Both give temINVALID.
        auto const seq = env.seq(alice);
        auto const secpTer = applyDirect(env, withBadSignature(secp));
        BEAST_EXPECTS(secpTer == temINVALID, transToken(secpTer));
        auto const uovTer = applyDirect(env, withBadSignature(uov));
        BEAST_EXPECTS(uovTer == temINVALID, transToken(uovTer));
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));

        // With a good verdict kept for the transaction ID, preclaim verifies
        // no signature again, by a secp256k1 key or by a reference.
        auto& router = env.app().getHashRouter();
        auto const badSecp = withBadSignature(secp);
        forceValidity(router, badSecp.stx->getTransactionID(), Validity::Valid);
        auto const keptSecpTer = applyDirect(env, badSecp);
        BEAST_EXPECTS(keptSecpTer == tesSUCCESS, transToken(keptSecpTer));
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
        auto const badReference = withBadSignature(uov);
        forceValidity(router, badReference.stx->getTransactionID(), Validity::Valid);
        auto const keptReferenceTer = applyDirect(env, badReference);
        BEAST_EXPECTS(keptReferenceTer == tesSUCCESS, transToken(keptReferenceTer));
        BEAST_EXPECTS(env.seq(alice) == seq + 2, std::to_string(env.seq(alice)));
    }

    void
    testVerifyOnceOwnKey(FeatureBitset features)
    {
        testcase("A PublicKeySet signed by the key it publishes expands the key once");
        using namespace jtx;

        Env env{*this, features};
        auto const key = randomUOVValidatorKey();
        auto const account = fundKeyAccount(env, key);

        // One verify for one transaction ID: the screen of submit verifies,
        // and apply and the close read the verdict it kept.
        auto const before = uov::detail::expansionCount();
        env(publicKeySet::set(account, key.keyForm),
            publicKeySet::Sig(key),
            publicKeySet::setFee(env));
        env.close();
        auto const expansions = uov::detail::expansionCount() - before;
        BEAST_EXPECTS(
            expansions == 1, std::to_string(expansions) + " with seed " + strHex(key.seed));
        BEAST_EXPECT(env.le(keylet::publishedKey(key.keyID)));
    }

    /**
     * Fund `publisher` and `signer`, publish `key` from `publisher`, make it
     * the regular key of `signer`, and apply a noop of `signer` that is
     * signed by reference, so that the expansion of `key` is cached.
     */
    static void
    publishAndSign(
        jtx::Env& env,
        jtx::UOVValidatorKey const& key,
        jtx::Account const& publisher,
        jtx::Account const& signer)
    {
        using namespace jtx;
        env.fund(XRP(10'000), publisher, signer);
        env.close();
        env(regkey(signer, Account{"regular", key.keyID}));
        env(publicKeySet::set(publisher, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();
        env(noop(signer), publicKeySet::Sig(key));
        env.close();
    }

    void
    testVerifyOnceDeletedKey(FeatureBitset features)
    {
        testcase("A kept verdict and a cached key do not stand in for a deleted entry");
        using namespace jtx;

        Env env{*this, features};
        auto const key = randomUOVValidatorKey();
        Account const alice{"alice"};
        Account const bob{"bob"};
        publishAndSign(env, key, alice, bob);
        BEAST_EXPECTS(uov::detail::isExpansionCached(makeSlice(key.keyForm)), strHex(key.seed));

        auto const kept = env.jt(noop(bob), publicKeySet::Sig(key));
        auto const [validity, reason] = checkValidity(
            env.app().getHashRouter(),
            *kept.stx,
            env.current()->rules(),
            env.app().getNetworkIDService().getNetworkID(),
            env.current().get());
        BEAST_EXPECTS(validity == Validity::Valid, reason);

        env(publicKeySet::del(alice, key.keyID));
        env.close();
        BEAST_EXPECT(!env.le(keylet::publishedKey(key.keyID)));

        auto const seq = env.seq(bob);
        auto const keptTer = applyDirect(env, kept);
        BEAST_EXPECTS(keptTer == terNO_PUBLISHED_KEY, transToken(keptTer));
        BEAST_EXPECTS(env.seq(bob) == seq, std::to_string(env.seq(bob)));
    }

    void
    testVerifyOncePublishedAgain(FeatureBitset features)
    {
        testcase("A kept verdict holds for a key that is deleted and published again");
        using namespace jtx;

        Env env{*this, features};
        auto const key = randomUOVValidatorKey();
        Account const alice{"alice"};
        Account const bob{"bob"};
        publishAndSign(env, key, alice, bob);

        auto const kept = env.jt(noop(bob), publicKeySet::Sig(key));
        auto const [validity, reason] = checkValidity(
            env.app().getHashRouter(),
            *kept.stx,
            env.current()->rules(),
            env.app().getNetworkIDService().getNetworkID(),
            env.current().get());
        BEAST_EXPECTS(validity == Validity::Valid, reason);

        env(publicKeySet::del(alice, key.keyID));
        env.close();
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();

        // The entry holds the same key bytes, so the verdict is still true.
        auto const seq = env.seq(bob);
        auto const before = uov::detail::expansionCount();
        auto const keptTer = applyDirect(env, kept);
        BEAST_EXPECTS(keptTer == tesSUCCESS, transToken(keptTer));
        auto const expansions = uov::detail::expansionCount() - before;
        BEAST_EXPECTS(
            expansions == 0, std::to_string(expansions) + " with seed " + strHex(key.seed));
        BEAST_EXPECTS(env.seq(bob) == seq + 1, std::to_string(env.seq(bob)));
    }

    void
    testKeySignatureVerifiedOnce(FeatureBitset features)
    {
        testcase("A KeySignature of another key is verified once for the transaction ID");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const published = randomUOVValidatorKey();
        auto const other = randomUOVValidatorKey();
        auto const jt = env.jt(
            publicKeySet::set(alice, published.keyForm),
            publicKeySet::KeySig(other),
            publicKeySet::setFee(env));
        auto const seq = env.seq(alice);

        // One verify for one transaction ID: the second apply reads the verdict
        // that the first one kept.
        auto const before = uov::detail::expansionCount();
        auto const first = applyDirect(env, jt);
        auto const second = applyDirect(env, jt);
        auto const expansions = uov::detail::expansionCount() - before;
        BEAST_EXPECTS(first == temINVALID, transToken(first));
        BEAST_EXPECTS(second == temINVALID, transToken(second));
        BEAST_EXPECTS(
            expansions == 1,
            std::to_string(expansions) + " with seeds " + strHex(published.seed) + " and " +
                strHex(other.seed));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        BEAST_EXPECT(!env.le(keylet::publishedKey(published.keyID)));
    }

    void
    testInnerKeySignature(FeatureBitset features)
    {
        testcase("A KeySignature of another key in a Batch inner PublicKeySet");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // No signature of an inner transaction is checked with the signatures
        // of the Batch, so the inner PublicKeySet itself refuses the signature, and
        // a Batch with an inner transaction that fails preflight is malformed.
        auto const published = randomUOVValidatorKey();
        auto const seq = env.seq(alice);
        auto inner = publicKeySet::innerSet(alice, published, seq + 1);
        auto other = publicKeySet::innerSet(alice, randomUOVValidatorKey(), seq + 1);
        inner[sfKeySignature] = other[sfKeySignature];
        env(batch::outer(
                alice, seq, batch::calcBatchFee(env, 0, 2) + drops(byteFee(env)), tfAllOrNothing),
            inner,
            batch::Inner(noop(alice), seq + 2),
            Ter(temINVALID_INNER_BATCH));
        env.close();

        BEAST_EXPECT(!env.le(keylet::publishedKey(published.keyID)));
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
    }

    void
    testInnerKeySignatureDryRun(FeatureBitset features)
    {
        testcase("A dry run does not verify the KeySignature of a Batch inner PublicKeySet");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // An inner PublicKeySet with the KeySignature of another key.
        auto const seq = env.seq(alice);
        auto inner = publicKeySet::innerSet(alice, uovVectorKey(1), seq + 1);
        auto other = publicKeySet::innerSet(alice, uovVectorKey(0), seq + 1);
        inner[sfKeySignature] = other[sfKeySignature];
        STTx const tx{parse(inner.getTxn())};

        // Batch::preflight runs this preflight for each inner transaction,
        // with TapDryRun when the Batch is itself in a dry run.
        auto const rules = env.current()->rules();
        UInt256 const parentBatchId{1};
        TER const applied =
            preflight(env.app(), rules, parentBatchId, tx, TapBatch, env.journal).ter;
        BEAST_EXPECTS(applied == temINVALID, transToken(applied));
        TER const dryRun =
            preflight(env.app(), rules, parentBatchId, tx, TapBatch | TapDryRun, env.journal).ter;
        BEAST_EXPECTS(dryRun == tesSUCCESS, transToken(dryRun));
    }

    void
    testKeyFormRefused(FeatureBitset features)
    {
        testcase("The UOV key form is not a SigningPubKey");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundAndPublish(env, key);
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();
        Account const uov{"uovSigner", key.keyID};
        env(signers(alice, 1, {{uov, 1}}));
        env.close();

        // The results of a key of unknown type at each place.
        auto const single =
            preflightResult(env, env.jt(noop(account), publicKeySet::Sig(key).withKeyForm()));
        BEAST_EXPECTS(single == temBAD_SIGNATURE, transToken(single));
        auto const multi = preflightResult(
            env,
            env.jt(
                noop(alice),
                publicKeySet::Msig({{.account = uov, .key = key, .keyForm = true}}),
                Fee(drops(baseFee(env) * 2))));
        BEAST_EXPECTS(multi == temBAD_SIGNATURE, transToken(multi));
    }

    void
    testPlacesDisabled(FeatureBitset features)
    {
        using namespace jtx;

        // Without QuantumUOV a reference is a key of unknown type at every
        // place.
        {
            testcase("References refused without QuantumUOV");

            Env env{*this, features};
            auto const key = uovVectorKey(0);
            auto const account = fundKeyAccount(env, key);
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            auto const single = preflightResult(env, env.jt(noop(account), publicKeySet::Sig(key)));
            BEAST_EXPECTS(single == temBAD_SIGNATURE, transToken(single));
            auto const multi = preflightResult(
                env,
                env.jt(
                    noop(alice),
                    publicKeySet::Msig({{.account = account, .key = key}}),
                    Fee(drops(baseFee(env) * 2))));
            BEAST_EXPECTS(multi == temINVALID, transToken(multi));
            auto const sponsored = preflightResult(
                env,
                env.jt(
                    noop(alice),
                    sponsor::As(account, spfSponsorFee),
                    publicKeySet::Sig(key, &sfSponsorSignature)));
            BEAST_EXPECTS(sponsored == temBAD_SIGNATURE, transToken(sponsored));

            auto loanSet = loan::set(alice, UInt256{1}, Number{100});
            loanSet[sfCounterparty] = account.human();
            auto const counterparty = preflightResult(
                env,
                env.jt(
                    loanSet,
                    publicKeySet::Sig(key, &sfCounterpartySignature),
                    Fee(drops(baseFee(env) * 2))));
            BEAST_EXPECTS(counterparty == temBAD_SIGNATURE, transToken(counterparty));

            auto const seq = env.seq(alice);
            auto const batched = preflightResult(
                env,
                env.jt(
                    batch::outer(alice, seq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
                    batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
                    batch::Inner(pay(account, bob, XRP(2)), env.seq(account)),
                    publicKeySet::BatchSig(account, key)));
            BEAST_EXPECTS(batched == temINVALID, transToken(batched));
        }
    }

    void
    testMessageKeyRefused(FeatureBitset features)
    {
        using namespace jtx;

        testcase << "AccountSet.MessageKey refuses UOV forms "
                 << (features[featureQuantumUOV] ? "with" : "without") << " QuantumUOV";

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // The account reference, the validator reference and the key form of one key.
        auto const& keyForm = uovVectorKey(0).keyForm;
        BEAST_EXPECTS(keyForm.size() == 46'593, std::to_string(keyForm.size()));
        for (auto const& form : {
                 std::string{"F16CC356BC0F87F99450C66C29043BC4EC314B4CDD"},
                 std::string{"F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7"},
                 strHex(keyForm),
             })
        {
            auto jv = noop(alice);
            jv[sfMessageKey] = form;
            env(jv, Ter(telBAD_PUBLIC_KEY));
        }
        env.close();
        BEAST_EXPECT(!env.le(alice)->isFieldPresent(sfMessageKey));
    }

    void
    testRelayScreen(FeatureBitset features)
    {
        testcase("Relay screen of a publishing PublicKeySet");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const frank{"frank"};
        env.fund(XRP(10'000), alice, frank);
        env.close();

        auto const broadcast = [](json::Value const& result) {
            return result[jss::broadcast].asBool();
        };

        // One publishing PublicKeySet per account per ledger is relayed.
        auto const first = submitBlob(
            env,
            env.jt(
                publicKeySet::set(alice, uovVectorKey(0).keyForm),
                publicKeySet::KeySig(uovVectorKey(0)),
                publicKeySet::setFee(env)));
        BEAST_EXPECTS(first[jss::engine_result] == "tesSUCCESS", first.toStyledString());
        BEAST_EXPECTS(broadcast(first), first.toStyledString());
        auto const secondTx = env.jt(
            publicKeySet::set(alice, uovVectorKey(1).keyForm),
            publicKeySet::KeySig(uovVectorKey(1)),
            publicKeySet::setFee(env));
        auto const second = submitBlob(env, secondTx);
        BEAST_EXPECTS(second[jss::engine_result] == "tesSUCCESS", second.toStyledString());
        BEAST_EXPECTS(!broadcast(second), second.toStyledString());
        // The refusal took no relay time of the HashRouter for the transaction ID.
        BEAST_EXPECT(
            env.app().getHashRouter().shouldRelay(secondTx.stx->getTransactionID()).has_value());
        env.close();
        auto const third = submitBlob(
            env,
            env.jt(
                publicKeySet::set(alice, uovVectorKey(2).keyForm),
                publicKeySet::KeySig(uovVectorKey(2)),
                publicKeySet::setFee(env)));
        BEAST_EXPECTS(broadcast(third), third.toStyledString());

        // A publishing PublicKeySet that the HashRouter refuses to relay does not take the one
        // relay of its account in the ledger.
        auto const frankFirstKey = randomUOVValidatorKey();
        auto const frankFirstTx = env.jt(
            publicKeySet::set(frank, frankFirstKey.keyForm),
            publicKeySet::KeySig(frankFirstKey),
            publicKeySet::setFee(env));
        BEAST_EXPECT(env.app()
                         .getHashRouter()
                         .shouldRelay(frankFirstTx.stx->getTransactionID())
                         .has_value());
        auto const frankFirst = submitBlob(env, frankFirstTx);
        BEAST_EXPECTS(frankFirst[jss::engine_result] == "tesSUCCESS", frankFirst.toStyledString());
        BEAST_EXPECTS(!broadcast(frankFirst), frankFirst.toStyledString());
        auto const frankSecondKey = randomUOVValidatorKey();
        auto const frankSecond = submitBlob(
            env,
            env.jt(
                publicKeySet::set(frank, frankSecondKey.keyForm),
                publicKeySet::KeySig(frankSecondKey),
                publicKeySet::setFee(env)));
        BEAST_EXPECTS(
            frankSecond[jss::engine_result] == "tesSUCCESS", frankSecond.toStyledString());
        BEAST_EXPECTS(broadcast(frankSecond), frankSecond.toStyledString());

        // A publishing PublicKeySet inside a Batch counts against the same limit.
        auto const batchFee = batch::calcBatchFee(env, 0, 2) + drops(byteFee(env));
        auto const inBatch = [&](Account const& account, jtx::UOVValidatorKey const& key) {
            auto const seq = env.seq(account);
            return submitBlob(
                env,
                env.jt(
                    batch::outer(account, seq, batchFee, tfAllOrNothing),
                    publicKeySet::innerSet(account, key, seq + 1),
                    batch::Inner(noop(account), seq + 2)));
        };
        auto const batched = inBatch(alice, randomUOVValidatorKey());
        BEAST_EXPECTS(batched[jss::engine_result] == "tesSUCCESS", batched.toStyledString());
        BEAST_EXPECTS(!broadcast(batched), batched.toStyledString());
        Account const carol{"carol"};
        env.fund(XRP(10'000), carol);
        env.close();
        auto const carolBatch = inBatch(carol, randomUOVValidatorKey());
        BEAST_EXPECTS(carolBatch[jss::engine_result] == "tesSUCCESS", carolBatch.toStyledString());
        BEAST_EXPECTS(broadcast(carolBatch), carolBatch.toStyledString());
        Account const dave{"dave"};
        env.fund(XRP(10'000), dave);
        env.close();
        auto const daveSeq = env.seq(dave);
        auto const twoInOne = submitBlob(
            env,
            env.jt(
                batch::outer(dave, daveSeq, batchFee + drops(byteFee(env)), tfAllOrNothing),
                publicKeySet::innerSet(dave, randomUOVValidatorKey(), daveSeq + 1),
                publicKeySet::innerSet(dave, randomUOVValidatorKey(), daveSeq + 2)));
        BEAST_EXPECTS(twoInOne[jss::engine_result] == "tesSUCCESS", twoInOne.toStyledString());
        BEAST_EXPECTS(!broadcast(twoInOne), twoInOne.toStyledString());
        env.close();

        // Out of full mode a server relays its own failed submissions, but not
        // a Batch that carries a publishing PublicKeySet and does not apply. The
        // screen of submit refuses a publishing PublicKeySet whose possession
        // signature fails.
        Account const bob{"bob"};
        Account const erin{"erin"};
        env.fund(XRP(10'000), bob, erin);
        env.close();
        env.app().getOPs().setMode(OperatingMode::TRACKING);
        auto const badKey = submitBlob(
            env,
            env.jt(
                publicKeySet::set(bob, uovVectorKey(0).keyForm),
                publicKeySet::KeySig(uovVectorKey(1)),
                publicKeySet::setFee(env)));
        BEAST_EXPECTS(badKey[jss::error] == "invalidTransaction", badKey.toStyledString());
        BEAST_EXPECTS(!broadcast(badKey), badKey.toStyledString());
        auto const erinSeq = env.seq(erin) + 5;
        auto const heldBatch = submitBlob(
            env,
            env.jt(
                batch::outer(erin, erinSeq, batchFee, tfAllOrNothing),
                publicKeySet::innerSet(erin, randomUOVValidatorKey(), erinSeq + 1),
                batch::Inner(noop(erin), erinSeq + 2)));
        BEAST_EXPECTS(heldBatch[jss::engine_result] == "terPRE_SEQ", heldBatch.toStyledString());
        BEAST_EXPECTS(!broadcast(heldBatch), heldBatch.toStyledString());
        auto const preSeq = submitBlob(env, env.jt(noop(bob), Seq(env.seq(bob) + 5)));
        BEAST_EXPECTS(preSeq[jss::engine_result] == "terPRE_SEQ", preSeq.toStyledString());
        BEAST_EXPECTS(broadcast(preSeq), preSeq.toStyledString());
        // The failed transaction of a peer is not relayed.
        auto const fromPeer = env.jt(noop(bob), Seq(env.seq(bob) + 6));
        relayTransaction(env, *makeCapturePeer(env), *fromPeer.stx);
        BEAST_EXPECT(
            env.app().getHashRouter().shouldRelay(fromPeer.stx->getTransactionID()).has_value());
        env.app().getOPs().setMode(OperatingMode::FULL);
    }

    void
    testRPCEndToEnd(FeatureBitset features)
    {
        testcase("wallet_propose, then publish, sign and submit by RPC");
        using namespace jtx;

        Env env{*this, features};
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        json::Value propose;
        propose[jss::key_type] = "uov";
        auto const wallet = env.rpc("json", "wallet_propose", to_string(propose))[jss::result];
        auto const id = parseBase58<AccountID>(wallet[jss::account_id].asString());
        if (!BEAST_EXPECTS(id, to_string(wallet)))
            return;
        Account const account{"uov", *id};
        env(pay(env.master, account, XRP(10'000)));
        env.close();

        // submit signs the PublicKeySet with the key's reference and publishes
        // the key form that wallet_propose gave.
        json::Value publishRequest;
        publishRequest[jss::seed] = wallet[jss::master_seed];
        publishRequest[jss::key_type] = "uov";
        publishRequest[jss::tx_json][jss::TransactionType] = jss::PublicKeySet;
        publishRequest[jss::tx_json][jss::Account] = account.human();
        publishRequest[jss::tx_json][sfKeyForm] = wallet[jss::key_form];
        auto const published = env.rpc("json", "submit", to_string(publishRequest))[jss::result];
        BEAST_EXPECTS(published[jss::engine_result] == "tesSUCCESS", to_string(published));
        BEAST_EXPECTS(
            published[jss::tx_json][jss::SigningPubKey] == wallet[jss::public_key].asString(),
            to_string(published[jss::tx_json][jss::SigningPubKey]));
        env.close();
        BEAST_EXPECT(env.le(keylet::publishedKey(*id)));

        // sign writes the reference; the signed blob is then submitted.
        json::Value signRequest;
        signRequest[jss::seed] = wallet[jss::master_seed];
        signRequest[jss::key_type] = "uov";
        signRequest[jss::tx_json] = pay(account, bob, XRP(100));
        auto const signedTx = env.rpc("json", "sign", to_string(signRequest))[jss::result];
        BEAST_EXPECTS(
            signedTx[jss::tx_json][jss::SigningPubKey] == wallet[jss::public_key_hex].asString(),
            to_string(signedTx));
        auto const submitted = env.rpc("submit", signedTx[jss::tx_blob].asString())[jss::result];
        BEAST_EXPECTS(submitted[jss::engine_result] == "tesSUCCESS", to_string(submitted));
        env.close();
        env.require(Balance(bob, XRP(10'100)));
    }

    void
    testSimulateByReference(FeatureBitset features)
    {
        testcase("simulate of a transaction signed by reference");
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundAndPublish(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();
        // bob's regular key is a UOV key that nobody published.
        env(regkey(bob, Account{"regular", uovVectorKey(2).keyID}));
        env.close();

        // A simulation carries the reference and no signature.
        auto const simulate = [&env](Account const& from, std::string const& reference) {
            json::Value params;
            params[jss::tx_json] = noop(from);
            params[jss::tx_json][jss::SigningPubKey] = reference;
            return env.rpc("json", "simulate", to_string(params))[jss::result];
        };

        auto const seq = env.seq(account);
        auto const published = simulate(account, "F16CC356BC0F87F99450C66C29043BC4EC314B4CDD");
        BEAST_EXPECTS(published[jss::engine_result] == "tesSUCCESS", to_string(published));
        BEAST_EXPECTS(published[jss::applied] == false, to_string(published));
        env.close();
        BEAST_EXPECTS(env.seq(account) == seq, std::to_string(env.seq(account)));

        auto const missing = simulate(bob, "F15A66A1F04CD0EAA38D098A5A5CE68AF152D2300C");
        BEAST_EXPECTS(missing[jss::engine_result] == "terNO_PUBLISHED_KEY", to_string(missing));
        BEAST_EXPECTS(missing[jss::applied] == false, to_string(missing));
    }

    void
    testReferencesAtApplyWithoutQuantumUOV(FeatureBitset features)
    {
        testcase("simulate of a role or multi-signer reference without QuantumUOV");
        using namespace jtx;

        // The preflight refuses a reference in SponsorSignature as a key of unknown type. A
        // simulation runs no signature check before the signer check, so a reference in
        // Signers reaches the signer check as a key of unknown type.
        Env env{*this, features};
        AccountID keyID;
        if (!BEAST_EXPECT(keyID.parseHex("6CC356BC0F87F99450C66C29043BC4EC314B4CDD")))
            return;
        Account const uov{"uovSigner", keyID};
        Account const alice{"alice"};
        Account const other{"other"};
        env.fund(XRP(10'000), alice, other);
        env.close();
        env(signers(alice, 1, {{uov, 1}}));
        env.close();

        std::string const reference = "F16CC356BC0F87F99450C66C29043BC4EC314B4CDD";
        auto const seq = env.seq(alice);
        auto const simulate = [&env](json::Value const& tx) {
            json::Value params;
            params[jss::tx_json] = tx;
            return env.rpc("json", "simulate", to_string(params))[jss::result];
        };

        // The sponsor signs by the reference; alice names her own key.
        auto sponsored = noop(alice);
        sponsored[jss::SigningPubKey] = strHex(alice.pk().slice());
        sponsored[sfSponsor] = other.human();
        sponsored[sfSponsorFlags] = spfSponsorFee;
        sponsored[sfSponsorSignature][jss::SigningPubKey] = reference;
        sponsored[jss::Fee] = to_string(baseFee(env));
        auto const sponsoredResult = simulate(sponsored);
        BEAST_EXPECTS(
            sponsoredResult[jss::engine_result] == "temBAD_SIGNATURE", to_string(sponsoredResult));
        BEAST_EXPECTS(sponsoredResult[jss::applied] == false, to_string(sponsoredResult));

        // A signer of alice's signer list signs by the reference.
        auto multiSigned = noop(alice);
        auto& signer = multiSigned[sfSigners][0u][sfSigner];
        signer[jss::Account] = uov.human();
        signer[jss::SigningPubKey] = reference;
        multiSigned[jss::Fee] = to_string(baseFee(env) * 2);
        auto const multiSignedResult = simulate(multiSigned);
        BEAST_EXPECTS(
            multiSignedResult[jss::engine_result] == "tefBAD_SIGNATURE",
            to_string(multiSignedResult));
        BEAST_EXPECTS(multiSignedResult[jss::applied] == false, to_string(multiSignedResult));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testVerdictReadsTheLedger(FeatureBitset features)
    {
        testcase("A signature verdict reads the lookup ledger it is given");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        // No cache holds the expansion of this key, so each verdict comes
        // from the ledger the call is given.
        auto const key = randomUOVValidatorKey();
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env(regkey(bob, Account{"regular", key.keyID}));
        env.close();
        auto const beforePublish = env.closed();
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            publicKeySet::setFee(env));
        env.close();

        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const rules = env.current()->rules();
        auto const good = env.jt(noop(bob), publicKeySet::Sig(key));
        // Signed with another seed under the key's reference.
        auto const bad =
            env.jt(noop(bob), publicKeySet::Sig(key).signedWith(randomUOVValidatorKey()));

        // The ledger before the publication does not resolve the reference: the signature is
        // left to apply, and no verdict is kept.
        for (auto const* const jt : {&good, &bad})
        {
            auto const [validity, reason] =
                checkValidity(router, *jt->stx, rules, networkID, beforePublish.get());
            BEAST_EXPECTS(validity == Validity::Valid && reason.empty(), reason);
        }

        // The ledger that holds the entry verifies both.
        auto const [goodValidity, goodReason] =
            checkValidity(router, *good.stx, rules, networkID, env.closed().get());
        BEAST_EXPECTS(goodValidity == Validity::Valid && goodReason.empty(), goodReason);
        auto const [badValidity, badReason] =
            checkValidity(router, *bad.stx, rules, networkID, env.closed().get());
        BEAST_EXPECTS(
            badValidity == Validity::SigBad && badReason == "Invalid signature.", badReason);
    }

    void
    testSimulatePublish(FeatureBitset features)
    {
        testcase("simulate of a publishing PublicKeySet");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // A simulation does not verify KeySignature: 135 zero bytes pass.
        auto const key = uovVectorKey(1);
        json::Value params;
        auto& tx = params[jss::tx_json];
        tx = publicKeySet::set(alice, key.keyForm);
        tx[sfKeySignature] = std::string(2 * 135, '0');
        tx[jss::Fee] = to_string(baseFee(env) + byteFee(env));
        auto const result = env.rpc("json", "simulate", to_string(params))[jss::result];
        BEAST_EXPECTS(result[jss::engine_result] == "tesSUCCESS", to_string(result));
        BEAST_EXPECTS(result[jss::applied] == false, to_string(result));

        env.close();
        BEAST_EXPECT(!env.le(keylet::publishedKey(key.keyID)));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
    }

    void
    testSetRegularKeyFee(FeatureBitset features)
    {
        using namespace jtx;

        bool const uovEnabled = features[featureQuantumUOV];
        testcase << "SetRegularKey fee of a master key reference "
                 << (uovEnabled ? "with" : "without") << " QuantumUOV";

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundKeyAccount(env, key);
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        // The base fee of a SetRegularKey that the reference of the master key signs.
        auto const referenceFee = [&]() -> std::optional<XRPAmount> {
            auto const jt = env.jt(regkey(account, bob), publicKeySet::Sig(key));
            auto const fee = calculateBaseFee(*env.current(), *jt.stx);
            if (!BEAST_EXPECT(fee))
                return std::nullopt;
            return *fee;
        };

        if (!uovEnabled)
        {
            // The reference is a key of unknown type, so it is not the master key.
            auto const fee = referenceFee();
            BEAST_EXPECTS(fee == baseFee(env), fee ? to_string(*fee) : "no fee");
            return;
        }

        env(publicKeySet::set(account, key.keyForm),
            publicKeySet::Sig(key),
            publicKeySet::setFee(env));
        env.close();

        // The first SetRegularKey that the master key signs is free.
        auto const firstFee = referenceFee();
        BEAST_EXPECTS(firstFee == XRPAmount{0}, firstFee ? to_string(*firstFee) : "no fee");
        auto const before = env.balance(account).value();
        env(regkey(account, bob), publicKeySet::Sig(key), Fee(drops(0)));
        env.close();
        env.require(Balance(account, before));
        BEAST_EXPECT(env.le(account)->isFlag(lsfPasswordSpent));

        // The second one pays the base fee.
        auto const secondFee = referenceFee();
        BEAST_EXPECTS(secondFee == baseFee(env), secondFee ? to_string(*secondFee) : "no fee");
        env(regkey(account, bob), publicKeySet::Sig(key), Fee(drops(0)), Ter(telINSUF_FEE_P));
        env(regkey(account, bob), publicKeySet::Sig(key));
        env.close();
        env.require(Balance(account, before - drops(baseFee(env)).value()));
    }

    void
    testRecoveredRelayScreen(FeatureBitset features)
    {
        testcase("Relay screen of the transactions a new open ledger recovers");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();
        auto const peer = makeCapturePeer(env);

        // Applied to the open ledger without a submission, so that nothing relayed them: two
        // publishing PublicKeySets of alice, and a transaction that publishes no key.
        auto const firstKey = uovVectorKey(0);
        auto const secondKey = uovVectorKey(1);
        std::vector<UInt256> ids;
        auto const applyToOpenLedger = [&](JTx const& jt) {
            auto const ter = applyDirect(env, jt);
            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
            ids.push_back(jt.stx->getTransactionID());
        };
        applyToOpenLedger(env.jt(
            publicKeySet::set(alice, firstKey.keyForm),
            publicKeySet::KeySig(firstKey),
            publicKeySet::setFee(env)));
        applyToOpenLedger(env.jt(
            publicKeySet::set(alice, secondKey.keyForm),
            publicKeySet::KeySig(secondKey),
            publicKeySet::setFee(env)));
        applyToOpenLedger(env.jt(noop(bob)));

        // Rebuild the open ledger on the same parent, as after a consensus round that left the
        // three out.
        auto const sentBefore = peer->sent().size();
        OrderedTxs retries{UInt256{}};
        env.app().getOpenLedger().accept(
            env.app(),
            env.current()->rules(),
            env.app().getLedgerMaster().getClosedLedger(),
            OrderedTxs{UInt256{}},
            false,
            retries,
            TapNone,
            "test");
        BEAST_EXPECT(retries.empty());
        for (auto const& id : ids)
            BEAST_EXPECTS(env.current()->txExists(id), to_string(id));

        // One publishing PublicKeySet of an account is relayed for each ledger.
        std::size_t publications = 0;
        std::size_t others = 0;
        for (auto i = sentBefore; i < peer->sent().size(); ++i)
        {
            auto const& buffer = peer->sent()[i]->getBuffer(compression::Compressed::Off);
            // The message header is 6 bytes: 4 of size and 2 of type.
            protocol::TMTransaction message;
            if (!BEAST_EXPECT(
                    buffer.size() > 6 &&
                    ((buffer[4] << 8) | buffer[5]) == protocol::mtTRANSACTION &&
                    message.ParseFromArray(buffer.data() + 6, buffer.size() - 6)))
                continue;
            SerialIter sit{makeSlice(message.rawtransaction())};
            STTx const tx{sit};
            if (tx.getTxnType() == ttPUBLIC_KEY_SET && tx[sfAccount] == alice.id())
            {
                ++publications;
            }
            else if (tx.getTransactionID() == ids.back())
            {
                ++others;
            }
        }
        BEAST_EXPECTS(peer->sent().size() == sentBefore + 2, std::to_string(peer->sent().size()));
        BEAST_EXPECTS(publications == 1, std::to_string(publications));
        BEAST_EXPECTS(others == 1, std::to_string(others));
    }

    void
    testPreflightFeeAndAccount(FeatureBitset features)
    {
        testcase("PublicKeySet with a zero Account or a malformed Fee");
        using namespace jtx;

        Env env{*this, features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // A publishing PublicKeySet with every field well formed.
        auto const key = uovVectorKey(1);
        auto wellFormed = publicKeySet::set(alice, key.keyForm);
        wellFormed[sfKeySignature] = std::string(2 * 135, 'A');
        wellFormed[jss::Sequence] = env.seq(alice);
        wellFormed[jss::Fee] = to_string(baseFee(env) + byteFee(env));
        wellFormed[jss::SigningPubKey] = strHex(alice.pk().slice());

        auto const preflightOf = [&env](json::Value const& jv) -> TER {
            STTx const tx{parse(jv)};
            return preflight(env.app(), env.current()->rules(), tx, TapNone, env.journal).ter;
        };

        auto zeroAccount = wellFormed;
        zeroAccount[jss::Account] = toBase58(AccountID{});
        auto const zeroAccountResult = preflightOf(zeroAccount);
        BEAST_EXPECTS(zeroAccountResult == temBAD_SRC_ACCOUNT, transToken(zeroAccountResult));

        auto issuedFee = wellFormed;
        issuedFee[jss::Fee] = alice["USD"](1).value().getJson(JsonOptions::Values::None);
        auto const issuedFeeResult = preflightOf(issuedFee);
        BEAST_EXPECTS(issuedFeeResult == temBAD_FEE, transToken(issuedFeeResult));

        auto negativeFee = wellFormed;
        negativeFee[jss::Fee] = "-1";
        auto const negativeFeeResult = preflightOf(negativeFee);
        BEAST_EXPECTS(negativeFeeResult == temBAD_FEE, transToken(negativeFeeResult));

        // One drop above the 100 billion XRP in existence. No JSON amount holds it, so the
        // fee goes into the serialized transaction: the 0x68 field code of Fee, then eight
        // bytes with the 0x40 bit of a positive XRP amount.
        auto oneDropFee = wellFormed;
        oneDropFee[jss::Fee] = "1";
        Serializer serialized;
        STTx{parse(oneDropFee)}.add(serialized);
        Blob blob = serialized.peekData();
        Blob const oneDrop{0x68, 0x40, 0, 0, 0, 0, 0, 0, 1};
        // 100'000'000'000'000'001 is 0x016345785D8A0001.
        Blob const excess{0x68, 0x41, 0x63, 0x45, 0x78, 0x5D, 0x8A, 0x00, 0x01};
        auto const at = std::ranges::search(blob, oneDrop);
        if (!BEAST_EXPECT(!at.empty()))
            return;
        std::ranges::copy(excess, at.begin());
        SerialIter sit{makeSlice(blob)};
        auto const excessFeeResult =
            preflight(env.app(), env.current()->rules(), STTx{sit}, TapNone, env.journal).ter;
        BEAST_EXPECTS(excessFeeResult == temBAD_FEE, transToken(excessFeeResult));
    }

    void
    testByteFeeFollowsBaseFee(FeatureBitset features)
    {
        testcase("The byte fee of a PublicKeySet at a base fee of 20 drops");
        using namespace jtx;

        Env env{
            *this,
            envconfig([](std::unique_ptr<Config> cfg) {
                cfg->fees.referenceFee = 20;
                return cfg;
            }),
            features};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // One base fee for each 10 bytes of the key form: 46'593 * 20 / 10 drops.
        auto const key = uovVectorKey(1);
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            Fee(drops(20 + 46'593)),
            Ter(telINSUF_FEE_P));
        env.close();
        BEAST_EXPECT(!env.le(keylet::publishedKey(key.keyID)));

        auto const before = env.balance(alice).value();
        env(publicKeySet::set(alice, key.keyForm),
            publicKeySet::KeySig(key),
            Fee(drops(20 + 93'186)));
        env.close();
        BEAST_EXPECT(env.le(keylet::publishedKey(key.keyID)));
        auto const paid = before - env.balance(alice).value();
        BEAST_EXPECTS(paid == drops(93'206).value(), paid.getText());
    }

    void
    testInnerBatchFlagWithoutBatch(FeatureBitset features)
    {
        using namespace jtx;

        bool const batchEnabled = features[featureBatchV1_1];
        testcase << "tfInnerBatchTxn on a transaction of no Batch, "
                 << (batchEnabled ? "with" : "without") << " BatchV1_1";

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        auto const account = fundKeyAccount(env, key);

        TER const ter = preflightResult(
            env, env.jt(noop(account), publicKeySet::Sig(key), Txflags(tfInnerBatchTxn)));
        TER const expected = batchEnabled ? TER{temINVALID_INNER_BATCH} : TER{temINVALID_FLAG};
        BEAST_EXPECTS(ter == expected, transToken(ter));
    }

    void
    testPseudoAccountSigner(FeatureBitset features)
    {
        testcase << "A reference does not sign for a pseudo-account, "
                 << (features[fixCleanup3_3_0] ? "with" : "without") << " fixCleanup3_3_0";
        using namespace jtx;

        Env env{*this, features};
        auto const key = uovVectorKey(0);
        fundAndPublish(env, key);
        Account const alice{"alice"};
        Account const gw{"gw"};
        auto const usd = gw["USD"];
        env.fund(XRP(10'000), alice, gw);
        env.close();
        env.trust(usd(10'000), alice);
        env.close();
        env(pay(gw, alice, usd(1'000)));
        env.close();
        AMM const amm(env, alice, XRP(1'000), usd(1'000), Ter(tesSUCCESS));
        Account const pseudo{"amm", amm.ammAccount()};

        auto const seq = env.seq(pseudo);
        env(noop(pseudo), publicKeySet::Sig(key), Ter(tefBAD_AUTH));
        env.close();
        BEAST_EXPECTS(env.seq(pseudo) == seq, std::to_string(env.seq(pseudo)));
    }

    void
    testPseudoAccountMultiSigner(FeatureBitset features)
    {
        testcase("A multi-signature does not sign for a pseudo-account with fixCleanup3_3_0 alone");
        using namespace jtx;

        // Of the three amendments that turn the check on, only fixCleanup3_3_0
        // is enabled.
        Env env{*this, features - featureLendingProtocol - featureBatchV1_1};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const gw{"gw"};
        auto const usd = gw["USD"];
        env.fund(XRP(10'000), alice, bob, gw);
        env.close();
        env.trust(usd(10'000), alice);
        env.close();
        env(pay(gw, alice, usd(1'000)));
        env.close();
        AMM const amm(env, alice, XRP(1'000), usd(1'000), Ter(tesSUCCESS));
        Account const pseudo{"amm", amm.ammAccount()};

        // The pseudo-account has no signer list: without the check the result
        // is tefNOT_MULTI_SIGNING.
        auto const seq = env.seq(pseudo);
        env(noop(pseudo),
            publicKeySet::Msig({{.account = bob, .key = bob}}),
            Fee(drops(baseFee(env) * 2)),
            Ter(tefBAD_AUTH));
        env.close();
        BEAST_EXPECTS(env.seq(pseudo) == seq, std::to_string(env.seq(pseudo)));
    }

    void
    testWithFeats(FeatureBitset features)
    {
        testSingleSign(features);
        testCacheTakesLedgerKeys(features);
        testMultiSignMixed(features);
        testBatchSigner(features);
        testSponsor(features);
        testReserveSponsor(features);
        testPublishWithTicket(features);
        testFullOwnerDirectory(features);
        testCounterparty(features);
        testAccountDeleteByReference(features);
        testNoKeyThenPublish(features);
        testBadSignature(features);
        testScreening(features);
        testVerdictPerAmendment(features);
        testSecp256k1ToUov(features);
        testClusterPeerUovSignature(features);
        testNoKeyFromPeerHeldThenApplied(features);
        testNoKeyFromPeerDropped(features);
        testPreclaimKeepsVerdict(features);
        testVerifyOnceOwnKey(features);
        testVerifyOnceDeletedKey(features);
        testVerifyOncePublishedAgain(features);
        testKeySignatureVerifiedOnce(features);
        testInnerKeySignature(features);
        testInnerKeySignatureDryRun(features);
        testKeyFormRefused(features);
        testMessageKeyRefused(features);
        testRelayScreen(features);
        testRPCEndToEnd(features);
        testSimulateByReference(features);
        testVerdictReadsTheLedger(features);
        testSimulatePublish(features);
        testSetRegularKeyFee(features);
        testRecoveredRelayScreen(features);
        testPreflightFeeAndAccount(features);
        testByteFeeFollowsBaseFee(features);
        testInnerBatchFlagWithoutBatch(features);
        testPseudoAccountSigner(features);
        testPseudoAccountMultiSigner(features);
        testPublishNotSignedByTheKey(features);
        testPublishMultiSignedWithoutKeySignature(features);
    }

public:
    void
    run() override
    {
        auto const all = jtx::testableAmendments();
        testWithFeats(all);

        // The tests of the state without QuantumUOV.
        testRefusedBeforeActivationIsNotBad(all - featureQuantumUOV);
        testClusterPeerWithoutQuantumUOV(all - featureQuantumUOV);
        testSignerEntryWithoutQuantumUOV(all - featureQuantumUOV);
        testPlacesDisabled(all - featureQuantumUOV);
        testMessageKeyRefused(all - featureQuantumUOV);
        testReferencesAtApplyWithoutQuantumUOV(all - featureQuantumUOV);
        testSetRegularKeyFee(all - featureQuantumUOV);

        testInnerBatchFlagWithoutBatch(all - featureBatchV1_1);
        testPseudoAccountSigner(all - fixCleanup3_3_0);
    }
};

BEAST_DEFINE_TESTSUITE(UOVKey, app, xrpl);

}  // namespace xrpl::test
