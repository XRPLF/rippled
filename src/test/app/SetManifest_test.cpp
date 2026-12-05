#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/batch.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/manifest.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/proposal.h>
#include <test/jtx/ter.h>
#include <test/overlay/CapturePeer.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <xrpl.pb.h>

#include <array>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

/**
 * Tests the OnChainManifests amendment: the SetManifest transactor, the
 * submit RPC path that builds its transaction, and reading manifests back out
 * of the ledger into the manifest cache.
 */
struct SetManifest_test : public beast::unit_test::Suite
{
    // A manifest transaction is unsigned, so the network id is mandatory and
    // the network must be one that requires it (id > 1024).
    static std::unique_ptr<Config>
    makeConfig(std::int64_t fee = 10)
    {
        return jtx::envconfig([fee](std::unique_ptr<Config> cfg) {
            cfg->networkId = 21337;
            cfg->fees.referenceFee = XRPAmount{fee};
            return cfg;
        });
    }

    /**
     * Submits a manifest through the submit RPC.
     *
     * The transaction is unsigned -- authority comes from the manifest's own
     * master and ephemeral signatures -- so it cannot be submitted through
     * env() the way a signed transaction can.
     */
    static json::Value
    submit(jtx::Env& env, std::string const& manifest)
    {
        return jtx::submitManifest(env, manifest);
    }

    /**
     * Submits an already formed SetManifest transaction.
     */
    static json::Value
    submit(jtx::Env& env, std::shared_ptr<STTx const> const& tx)
    {
        Serializer s;
        tx->add(s);
        return env.rpc("submit", strHex(s.slice()))[jss::result];
    }

    static std::string
    engineResult(json::Value const& result)
    {
        return result[jss::engine_result].asString();
    }

    // Fails with the engine result that `result` holds when it is not
    // `expected`, and with the line of the caller.
    void
    expectEngineResult(
        json::Value const& result,
        std::string const& expected,
        std::source_location const location = std::source_location::current())
    {
        auto const actual = engineResult(result);
        BEAST_EXPECTS(
            actual == expected,
            actual + ", expected " + expected + ", at line " + std::to_string(location.line()));
    }

    /**
     * A well formed STObject that is not a well formed manifest.
     *
     * It has no sfPublicKey, so the canonical shape check of the envelope
     * refuses it before the manifest is parsed.
     */
    static std::string
    makeUnparseableManifest()
    {
        STObject st(sfGeneric);
        st[sfSequence] = 1;

        Serializer s;
        st.add(s);
        return std::string(static_cast<char const*>(s.data()), s.size());
    }

    // A manifest object with a sequence and a master key and no signature.
    // The envelope that carries it has the canonical shape, and the manifest
    // does not parse.
    static std::string
    makeManifestWithoutMasterSignature(jtx::Account const& master)
    {
        STObject st(sfGeneric);
        st[sfSequence] = 1;
        st[sfPublicKey] = master.pk();

        Serializer s;
        st.add(s);
        return std::string(static_cast<char const*>(s.data()), s.size());
    }

    /**
     * The envelope Submit would build for `manifest`, optionally tweaked.
     *
     * makeSetManifestTx() rejects any manifest the transactor would reject,
     * and checkValidity() rejects any envelope whose signatures do not check
     * out, so several of the transactor's own rejections cannot be provoked
     * through the submit RPC at all. Building the envelope here and applying
     * it straight to the open view reaches them.
     */
    static std::shared_ptr<STTx const>
    envelope(
        jtx::Env& env,
        std::string const& manifest,
        AccountID const& account,
        std::function<void(STObject&)> const& tweak = {})
    {
        auto const build = [&](XRPAmount fee, bool tweaked) {
            return std::make_shared<STTx const>(ttMANIFEST_SET, [&](STObject& obj) {
                obj.setAccountID(sfAccount, account);
                obj.setFieldU32(sfSequence, 0);
                obj.setFieldU32(sfNetworkID, env.app().getNetworkIDService().getNetworkID());
                obj.setFieldAmount(sfFee, fee);
                obj.setFieldVL(sfSigningPubKey, Blob{});
                obj.setFieldVL(sfTxnSignature, Blob{});

                SerialIter mit{makeSlice(manifest)};
                obj.peekFieldObject(sfManifest).set(mit);

                if (tweaked && tweak)
                    tweak(obj);
            });
        };

        // The canonical Fee makeSetManifestTx() uses for the open ledger.
        SerialIter mit{makeSlice(manifest)};
        STObject const manifestObject{mit, sfManifest};
        return build(
            canonicalSetManifestFee(env.current()->fees().base, manifestObject)
                .value_or(XRPAmount{0}),
            true);
    }

    /**
     * A mutable copy of a ledger object, suitable for the RawView interface.
     *
     * Round-tripped through the wire format rather than copy constructed.
     * applyTemplate() rejects an object carrying a present soeDEFAULT field
     * that holds its default value, and that is exactly what reading one out
     * of a view hands back: an AccountRoot arrives with sfMintedNFTokens
     * present and zero. Serializing omits those fields and deserializing
     * adds them back.
     */
    static std::shared_ptr<SLE>
    rawCopy(std::shared_ptr<SLE const> const& sle)
    {
        Serializer s;
        sle->add(s);
        SerialIter sit{s.slice()};
        return std::make_shared<SLE>(sit, sle->key());
    }

    /**
     * Removes a ledger object from a view, if present.
     *
     * OpenView exposes only the RawView interface, so the entry has to be
     * copied off the read side before it can be handed back to rawErase.
     */
    static void
    rawErase(OpenView& view, Keylet const& kl)
    {
        if (auto const sle = view.read(kl))
            view.rawErase(rawCopy(sle));
    }

    /**
     * Applies `tx` to a throwaway copy of the open ledger and reports the TER.
     *
     * `prepare` runs against the same view first, so a test can corrupt state
     * that no ordinary transaction could produce. Nothing is retained.
     */
    static TER
    applyDirect(
        jtx::Env& env,
        std::shared_ptr<STTx const> const& tx,
        std::function<void(OpenView&)> const& prepare = {})
    {
        return applyDirectLog(env, tx, prepare).first;
    }

    // As applyDirect, and also returns what the transaction engine logged at
    // debug severity or above, so a test can tell which return refused.
    static std::pair<TER, std::string>
    applyDirectLog(
        jtx::Env& env,
        std::shared_ptr<STTx const> const& tx,
        std::function<void(OpenView&)> const& prepare = {})
    {
        TER ret = tesSUCCESS;
        test::StreamSink sink{beast::Severity::Debug};
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal) {
            if (prepare)
                prepare(view);
            ret = xrpl::apply(env.app(), view, *tx, TapNone, beast::Journal{sink}).ter;
            return false;  // discard, corrupt or otherwise
        });
        return {ret, sink.messages().str()};
    }

    // The transaction that the server builds for `manifest` on the open
    // ledger of `env`, or null when the server builds none.
    static std::shared_ptr<STTx const>
    canonicalTx(jtx::Env& env, std::string const& manifest)
    {
        auto const hex = makeSetManifestTx(
            makeSlice(manifest),
            env.app().getNetworkIDService().getNetworkID(),
            *env.current(),
            env.app().getJournal("SetManifest_test"));
        if (!hex)
            return nullptr;
        auto const bytes = strUnHex(*hex);
        if (!bytes)
            return nullptr;
        SerialIter txIter{makeSlice(*bytes)};
        return std::make_shared<STTx const>(std::ref(txIter));
    }

    // Lists `masterKey` as a validator of this server. The key is in the
    // trusted set after the next close, which updates the trusted set at the
    // start of its round.
    static void
    trust(jtx::Env& env, PublicKey const& masterKey)
    {
        if (!env.app().getValidators().load(
                std::nullopt, {toBase58(TokenType::NodePublic, masterKey)}, {}))
            Throw<std::runtime_error>("trust: the validator key does not load");
    }

    // Gives `tx` to `peer` as a transaction message from the network and
    // waits for the jobs that check it.
    static void
    relay(jtx::Env& env, CapturePeer& peer, STTx const& tx)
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
    testSubmission(FeatureBitset features)
    {
        testcase("submission");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        env.fund(XRP(1000), master);
        env.close();

        BEAST_EXPECT(engineResult(submit(env, makeManifest(master, ephemeral, 1))) == "tesSUCCESS");
        env.close();

        // A manifest is written twice so it can be found from either key, and
        // each copy points at the other.
        auto const byMaster = env.le(keylet::manifest(master.pk()));
        auto const byEphemeral = env.le(keylet::manifest(ephemeral.pk()));
        if (!BEAST_EXPECT(byMaster))
            return;
        if (!BEAST_EXPECT(byEphemeral))
            return;

        BEAST_EXPECT(byMaster->getAccountID(sfAccount) == master.id());
        BEAST_EXPECT(byEphemeral->getAccountID(sfAccount) == master.id());
        BEAST_EXPECT(byMaster->getFieldU32(sfSequence) == 1);
        BEAST_EXPECT(byMaster->getFieldH256(sfManifestID) == keylet::manifest(ephemeral.pk()).key);
        BEAST_EXPECT(byEphemeral->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key);

        // Both signatures are mirrored so the object can be verified, and
        // re-served, by any node that reads it.
        BEAST_EXPECT(byMaster->isFieldPresent(sfMasterSignature));
        BEAST_EXPECT(byMaster->isFieldPresent(sfSignature));

        // The account root points at the master key's copy.
        auto const sleAcct = env.le(master);
        if (!BEAST_EXPECT(sleAcct))
            return;
        BEAST_EXPECT(sleAcct->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key);

        // The account sequence must be untouched: the transaction is unsigned
        // and pinned to sequence 0, so consuming a sequence would let a third
        // party burn the validator's sequence numbers -- and writing seq + 1
        // would reset the account to 1.
        BEAST_EXPECT(sleAcct->getFieldU32(sfSequence) == env.seq(master));
    }

    void
    testUpdate(FeatureBitset features)
    {
        testcase("update and stale rejection");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const eph1 = Account("eph1", KeyType::Ed25519);
        auto const eph2 = Account("eph2", KeyType::Ed25519);
        env.fund(XRP(1000), master);
        env.close();

        submit(env, makeManifest(master, eph1, 1));
        env.close();

        // Rotating the ephemeral key erases both old copies and writes two
        // new ones, so the two can never drift apart.
        BEAST_EXPECT(engineResult(submit(env, makeManifest(master, eph2, 2))) == "tesSUCCESS");
        env.close();

        BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
        if (!BEAST_EXPECT(env.le(keylet::manifest(eph2.pk()))))
            return;
        BEAST_EXPECT(env.le(keylet::manifest(master.pk()))->getFieldU32(sfSequence) == 2);

        // Replaying the manifest we just applied, and anything older, is
        // rejected on sequence. This is what prevents replay: the transaction
        // is unsigned, so nothing else would.
        BEAST_EXPECT(
            engineResult(submit(env, makeManifest(master, eph2, 2))) == "tefPAST_MANIFEST_SEQ");
        BEAST_EXPECT(
            engineResult(submit(env, makeManifest(master, eph1, 1))) == "tefPAST_MANIFEST_SEQ");
    }

    void
    testRevocation(FeatureBitset features)
    {
        testcase("revocation");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        env.fund(XRP(1000), master);
        env.close();

        submit(env, makeManifest(master, ephemeral, 1));
        env.close();

        BEAST_EXPECT(
            engineResult(submit(
                env, makeManifest(master, ephemeral, std::numeric_limits<std::uint32_t>::max()))) ==
            "tesSUCCESS");
        env.close();

        // A revocation has no signing key, so only the master key's copy
        // exists and it points at nothing.
        auto const byMaster = env.le(keylet::manifest(master.pk()));
        if (!BEAST_EXPECT(byMaster))
            return;
        BEAST_EXPECT(!env.le(keylet::manifest(ephemeral.pk())));
        BEAST_EXPECT(!byMaster->isFieldPresent(sfManifestID));
        BEAST_EXPECT(!byMaster->isFieldPresent(sfSigningPubKey));
        BEAST_EXPECT(
            byMaster->getFieldU32(sfSequence) == std::numeric_limits<std::uint32_t>::max());

        // Nothing supersedes a revocation.
        BEAST_EXPECT(
            engineResult(submit(env, makeManifest(master, ephemeral, 2))) == "tefREVOKED_MANIFEST");
    }

    void
    testRetrieval(FeatureBitset features)
    {
        testcase("retrieval into the manifest cache");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const eph1 = Account("eph1", KeyType::Ed25519);
        auto const eph2 = Account("eph2", KeyType::Ed25519);
        env.fund(XRP(1000), master);
        env.close();

        submit(env, makeManifest(master, eph1, 1));
        env.close();

        auto& cache = env.app().getValidatorManifests();

        // Nothing has fed the cache yet, so an unknown key maps to itself.
        BEAST_EXPECT(cache.getMasterKey(eph1.pk()) == eph1.pk());

        // Reading the ledger resolves both directions of the mapping. The
        // manifest is reconstructed from the ledger object and verified, so a
        // lossy round trip would fail here rather than be accepted.
        BEAST_EXPECT(applyLedgerManifests(cache, *env.closed(), {master.pk()}) == 1);
        BEAST_EXPECT(cache.getMasterKey(eph1.pk()) == master.pk());
        BEAST_EXPECT(cache.getSigningKey(master.pk()) == eph1.pk());
        BEAST_EXPECT(cache.getSequence(master.pk()) == 1);

        // Applying the same ledger again is a no-op: the cache is already at
        // that sequence.
        BEAST_EXPECT(applyLedgerManifests(cache, *env.closed(), {master.pk()}) == 0);

        // A rotation on-ledger is picked up, and the superseded ephemeral key
        // stops resolving.
        submit(env, makeManifest(master, eph2, 2));
        env.close();

        BEAST_EXPECT(applyLedgerManifests(cache, *env.closed(), {master.pk()}) == 1);
        BEAST_EXPECT(cache.getSigningKey(master.pk()) == eph2.pk());
        BEAST_EXPECT(cache.getMasterKey(eph1.pk()) == eph1.pk());

        // A key we never ask about is never read.
        BEAST_EXPECT(applyLedgerManifests(cache, *env.closed(), {eph2.pk()}) == 0);

        // A revocation reaches the cache too, and is the one thing that must
        // never be lost: forgetting it would mean trusting the old key again.
        submit(env, makeManifest(master, eph2, std::numeric_limits<std::uint32_t>::max()));
        env.close();

        BEAST_EXPECT(applyLedgerManifests(cache, *env.closed(), {master.pk()}) == 1);
        BEAST_EXPECT(cache.revoked(master.pk()));
    }

    void
    testSigningKeyRetrieval(FeatureBitset features)
    {
        testcase("retrieval by ephemeral key");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const eph1 = Account("eph1", KeyType::Ed25519);
        auto const eph2 = Account("eph2", KeyType::Ed25519);
        auto const stranger = Account("stranger", KeyType::Ed25519);
        env.fund(XRP(1000), master);
        env.close();

        submit(env, makeManifest(master, eph1, 1));
        env.close();

        auto& cache = env.app().getValidatorManifests();

        // The situation applyLedger() cannot serve: a validation arrives
        // signed by eph1 and the node holds no manifest naming it, so the
        // master key to probe for is exactly what is missing.
        BEAST_EXPECT(cache.getMasterKey(eph1.pk()) == eph1.pk());

        BEAST_EXPECT(applyLedgerSigningKey(cache, *env.closed(), eph1.pk()) == master.pk());
        BEAST_EXPECT(cache.getMasterKey(eph1.pk()) == master.pk());
        BEAST_EXPECT(cache.getSigningKey(master.pk()) == eph1.pk());
        BEAST_EXPECT(cache.getSequence(master.pk()) == 1);

        // A key with no manifest on-ledger resolves to nothing and leaves the
        // cache untouched.
        BEAST_EXPECT(!applyLedgerSigningKey(cache, *env.closed(), stranger.pk()));
        BEAST_EXPECT(cache.getMasterKey(stranger.pk()) == stranger.pk());

        // A rotation is recovered from the new ephemeral key alone, and the
        // superseded key stops resolving because its object is gone.
        submit(env, makeManifest(master, eph2, 2));
        env.close();

        BEAST_EXPECT(applyLedgerSigningKey(cache, *env.closed(), eph2.pk()) == master.pk());
        BEAST_EXPECT(cache.getSigningKey(master.pk()) == eph2.pk());
        BEAST_EXPECT(cache.getMasterKey(eph1.pk()) == eph1.pk());
        BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
        BEAST_EXPECT(!applyLedgerSigningKey(cache, *env.closed(), eph1.pk()));

        // Asking again is answered from the cache, ahead of the per-ledger
        // probe bookkeeping.
        BEAST_EXPECT(applyLedgerSigningKey(cache, *env.closed(), eph2.pk()) == master.pk());

        // A master key is not a signing key. The object at its keylet is a
        // perfectly good manifest and is ingested, but it binds eph2, not the
        // master key, so nothing is reported for the key asked about.
        BEAST_EXPECT(!applyLedgerSigningKey(cache, *env.closed(), master.pk()));

        // A revoked master publishes no ephemeral object at all, so this
        // direction goes quiet. The revocation still reaches the cache by
        // master key, which is what applyLedger() is for.
        submit(env, makeManifest(master, eph2, std::numeric_limits<std::uint32_t>::max()));
        env.close();

        BEAST_EXPECT(!env.le(keylet::manifest(eph2.pk())));
        BEAST_EXPECT(applyLedgerManifests(cache, *env.closed(), {master.pk()}) == 1);
        BEAST_EXPECT(cache.revoked(master.pk()));
    }

    void
    testMalformed(FeatureBitset features)
    {
        testcase("malformed submissions");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const other = Account("other", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        env.fund(XRP(1000), master, other);
        env.close();

        // Not a manifest at all.
        {
            auto const result = submit(env, "not a manifest");
            BEAST_EXPECT(result[jss::error].asString() == "invalidParams");
            BEAST_EXPECT(
                result[jss::error_message].asString().starts_with("The manifest does not"));
        }

        // A manifest whose ephemeral signature does not check out.
        {
            auto blob = makeManifest(master, ephemeral, 1);
            blob[blob.size() - 1] ^= 0xFF;
            auto const result = submit(env, blob);
            BEAST_EXPECT(result[jss::error].asString() == "invalidParams");
            BEAST_EXPECT(
                result[jss::error_message].asString().starts_with("The manifest does not"));
        }

        // The master key's account must exist: it pays the fee and holds the
        // pointer to the manifest.
        auto const unfunded = Account("unfunded", KeyType::Ed25519);
        BEAST_EXPECT(
            engineResult(submit(env, makeManifest(unfunded, ephemeral, 1))) == "terNO_ACCOUNT");

        // An ephemeral key already claimed by a different account would
        // collide with -- and clobber -- that account's manifest object.
        submit(env, makeManifest(master, ephemeral, 1));
        env.close();

        // Every refusal over a key in use is tef. The transaction is unsigned
        // and consumes no sequence, so anyone holding it could resubmit it in
        // every ledger; a tec would charge the master account each time.
        auto const masterBalance = env.balance(master);
        auto const otherBalance = env.balance(other);

        BEAST_EXPECT(
            engineResult(submit(env, makeManifest(other, ephemeral, 1))) ==
            "tefMANIFEST_KEY_IN_USE");

        // A newer manifest that keeps the current ephemeral key. Every
        // manifest cache refuses it, so the ledger must too, or it would stay
        // ahead of what any node believes.
        BEAST_EXPECT(
            engineResult(submit(env, makeManifest(master, ephemeral, 2))) ==
            "tefMANIFEST_KEY_IN_USE");

        // A master key that is already another account's ephemeral key: the
        // two kinds of manifest keylet share one namespace.
        auto const third = Account("third", KeyType::Ed25519);
        auto const thirdEph = Account("thirdEph", KeyType::Ed25519);
        env.fund(XRP(1000), third);
        env.close();

        auto const thirdBalance = env.balance(third);
        BEAST_EXPECT(engineResult(submit(env, makeManifest(other, third, 1))) == "tesSUCCESS");
        env.close();

        BEAST_EXPECT(
            engineResult(submit(env, makeManifest(third, thirdEph, 1))) ==
            "tefMANIFEST_KEY_IN_USE");
        env.close();

        // Nothing was charged and nothing was written.
        BEAST_EXPECT(env.balance(master) == masterBalance);
        BEAST_EXPECT(env.balance(third) == thirdBalance);
        BEAST_EXPECT(env.balance(other) < otherBalance);
        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
        }
        if (auto const sle = env.le(keylet::manifest(third.pk())); BEAST_EXPECT(sle))
            BEAST_EXPECT(sle->getAccountID(sfAccount) == other.id());
        BEAST_EXPECT(!env.le(keylet::manifest(thirdEph.pk())));
        BEAST_EXPECT(!env.le(keylet::account(third.id()))->isFieldPresent(sfManifestID));
    }

    void
    testAccountDelete(FeatureBitset features)
    {
        testcase("account delete");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        auto const plain = Account("plain", KeyType::Ed25519);
        auto const dest = Account("dest");
        env.fund(XRP(1000), master, plain, dest);
        env.close();

        BEAST_EXPECT(engineResult(submit(env, makeManifest(master, ephemeral, 1))) == "tesSUCCESS");
        env.close();

        // Old enough to delete, so the manifest is the only obstacle.
        incLgrSeqForAccDel(env, master);
        incLgrSeqForAccDel(env, plain);

        // An on-ledger manifest outlives its account: neither copy is in the
        // owner directory, and sfManifestID is the only link to them.
        env(acctdelete(master, dest),
            Fee(drops(env.current()->fees().increment)),
            Ter(tecHAS_OBLIGATIONS));
        env.close();

        BEAST_EXPECT(env.le(keylet::account(master.id())));
        BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
        BEAST_EXPECT(env.le(keylet::manifest(ephemeral.pk())));

        // An account of the same age without one goes as usual.
        env(acctdelete(plain, dest), Fee(drops(env.current()->fees().increment)));
        env.close();

        BEAST_EXPECT(!env.le(keylet::account(plain.id())));
    }

    void
    testRefusedCarriers(FeatureBitset features)
    {
        testcase("refused carriers");
        using namespace jtx;
        using namespace std::chrono_literals;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const other = Account("other", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        env.fund(XRP(10'000), master, other);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);

        // A SetManifest carries no account signature, so no field that names
        // another account's authority may ride on it.
        for (auto const& [name, tweak] :
             std::vector<std::pair<char const*, std::function<void(STObject&)>>>{
                 {"Delegate", [&](STObject& obj) { obj.setAccountID(sfDelegate, other.id()); }},
                 {"Sponsor", [&](STObject& obj) { obj.setAccountID(sfSponsor, other.id()); }},
                 {"SponsorFlags", [](STObject& obj) { obj.setFieldU32(sfSponsorFlags, 1); }},
                 {"SponsorSignature", [](STObject& obj) {
                      STObject sig{sfSponsorSignature};
                      sig.setFieldVL(sfSigningPubKey, Blob{});
                      obj.setFieldObject(sfSponsorSignature, sig);
                  }}})
        {
            auto const ter = applyDirect(env, envelope(env, good, master.id(), tweak));
            BEAST_EXPECTS(isTemMalformed(ter), std::string(name) + ": " + transToken(ter));
        }

        // CounterpartySignature is not in the SetManifest format at all, so
        // an envelope carrying one does not even deserialize.
        {
            Serializer bytes;
            envelope(env, good, master.id())->add(bytes);
            SerialIter it{bytes.slice()};
            STObject raw{it, sfTransaction};
            STObject sig{sfCounterpartySignature};
            sig.setFieldVL(sfSigningPubKey, Blob{});
            raw.setFieldObject(sfCounterpartySignature, sig);

            Serializer tweaked;
            raw.add(tweaked);
            SerialIter tweakedIt{tweaked.slice()};
            bool threw = false;
            try
            {
                STTx const tx{tweakedIt};
            }
            catch (std::exception const&)
            {
                threw = true;
            }
            BEAST_EXPECT(threw);
        }

        auto const manifestTx =
            envelope(env, good, master.id())->getJson(JsonOptions::Values::None);

        // Not as a Batch inner transaction: no Batch account can authorize it.
        {
            auto const seq = env.seq(master);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            auto payment = pay(master, other, XRP(1));
            payment[jss::NetworkID] = env.app().getNetworkIDService().getNetworkID();
            auto const jt = env.jt(
                batch::outer(master, seq, batchFee, tfAllOrNothing),
                batch::Inner(payment, seq + 1),
                batch::Inner(manifestTx, 0));
            if (!BEAST_EXPECT(jt.stx))
                return;

            // The inner preflight would refuse it later as well, so the log
            // line is what shows Batch::preflight refused the type itself.
            test::StreamSink sink{beast::Severity::Debug};
            auto const pf = xrpl::preflight(
                env.app(), env.current()->rules(), *jt.stx, TapNone, beast::Journal{sink});
            BEAST_EXPECTS(pf.ter == temINVALID_INNER_BATCH, transToken(pf.ter));
            BEAST_EXPECTS(
                sink.messages().str().contains("SetManifest cannot be an inner transaction"),
                sink.messages().str());

            env(jt, Ter(temINVALID_INNER_BATCH));
            env.close();
        }

        // Not as a Cosign proposed transaction: there is no account signature
        // for cosigners to collect.
        env(proposal::create(master, manifestTx, proposal::expiration(env, 100s)), Ter(temINVALID));
        env.close();

        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        BEAST_EXPECT(env.ownerCount(master) == 0);
    }

    void
    testEnvelopeRejections(FeatureBitset features)
    {
        testcase("envelope rejections");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const other = Account("other", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        env.fund(XRP(1000), master, other);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);

        // Sanity check: the unmodified envelope is the one Submit builds, so
        // every rejection below is attributable to the tweak and nothing else.
        BEAST_EXPECT(applyDirect(env, envelope(env, good, master.id())) == tesSUCCESS);

        // Any bit but tfFullyCanonicalSig (0x80000000), which is tfUniversal
        // and so permitted on every transaction.
        BEAST_EXPECT(applyDirect(env, envelope(env, good, master.id(), [](STObject& obj) {
                                     obj.setFieldU32(sfFlags, 0x00000001);
                                 })) == temINVALID_FLAG);

        // Each refusal of preflight has the same code, so the log line shows
        // which return refused the envelope.
        auto const expectMalformed = [&](std::shared_ptr<STTx const> const& tx,
                                         std::string const& logPart,
                                         std::string const& name) {
            auto const [ter, logText] = applyDirectLog(env, tx);
            BEAST_EXPECTS(ter == temMALFORMED, name + ": " + transToken(ter));
            BEAST_EXPECTS(logText.contains(logPart), name + ": " + logText);
        };
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const expectBadManifestSignature = [&](STTx const& tx, std::string const& name) {
            auto const [validity, reason] =
                checkValidity(env.app().getHashRouter(), tx, env.current()->rules(), networkID);
            BEAST_EXPECTS(validity == Validity::SigBad, name + ": " + reason);
            BEAST_EXPECTS(reason == "Manifest signature is bad", name + ": " + reason);
        };

        // sfManifest parses as an object and has no master key, so the
        // envelope does not have the canonical shape.
        expectMalformed(
            envelope(env, makeUnparseableManifest(), master.id()),
            "non-canonical envelope",
            "no master key");

        // The envelope has the canonical shape and its manifest does not
        // parse. Ingress refuses the same envelope for its manifest.
        {
            auto const unsignedTx =
                envelope(env, makeManifestWithoutMasterSignature(master), master.id());
            expectMalformed(unsignedTx, "parseManifest failed", "no master signature");
            expectBadManifestSignature(*unsignedTx, "no master signature");
        }

        // A manifest whose signatures do not check out. checkValidity() would
        // stop this before preflight, so only a direct apply reaches the
        // transactor's own verify() call.
        {
            auto bad = good;
            bad[bad.size() - 1] ^= 0xFF;
            auto const badTx = envelope(env, bad, master.id());
            expectMalformed(badTx, "manifest.verify failed", "changed signature");
            expectBadManifestSignature(*badTx, "changed signature");
        }

        // The envelope's account must be the manifest's master key.
        expectMalformed(
            envelope(env, good, other.id()), "non-canonical envelope", "another account");

        // Every envelope field a relayer could otherwise choose is pinned: the
        // envelope is one exact transaction, with Account and NetworkID derived
        // rather than mirrored.
        for (auto const& [name, tweak] :
             std::vector<std::pair<char const*, std::function<void(STObject&)>>>{
                 {"Sequence", [](STObject& obj) { obj.setFieldU32(sfSequence, 1); }},
                 {"AccountTxnID",
                  [](STObject& obj) { obj.setFieldH256(sfAccountTxnID, uint256{1}); }},
                 {"TicketSequence", [](STObject& obj) { obj.setFieldU32(sfTicketSequence, 1); }},
                 {"SigningPubKey",
                  [&](STObject& obj) { obj.setFieldVL(sfSigningPubKey, master.pk().slice()); }},
                 {"Memos",
                  [](STObject& obj) {
                      obj.setFieldArray(sfMemos, STArray(sfMemos, 1));
                      STObject memo{sfMemo};
                      memo.setFieldVL(sfMemoData, Blob{0x01});
                      obj.peekFieldArray(sfMemos).emplaceBack(std::move(memo));
                  }},
                 {"SourceTag", [](STObject& obj) { obj.setFieldU32(sfSourceTag, 1); }},
                 {"LastLedgerSequence",
                  [](STObject& obj) { obj.setFieldU32(sfLastLedgerSequence, 1'000'000); }},
                 {"NetworkID", [](STObject& obj) { obj.setFieldU32(sfNetworkID, 21338); }}})
        {
            auto const variant = envelope(env, good, master.id(), tweak);
            // The generic network check runs first for a foreign NetworkID.
            auto const expected =
                std::string(name) == "NetworkID" ? TER{telWRONG_NETWORK} : TER{temMALFORMED};
            auto const [ter, logText] = applyDirectLog(env, variant);
            BEAST_EXPECTS(ter == expected, std::string(name) + ": " + transToken(ter));
            // The canonical shape check is the return that refuses a changed
            // envelope field.
            if (expected == temMALFORMED)
            {
                BEAST_EXPECTS(
                    logText.contains("non-canonical envelope"), std::string(name) + ": " + logText);
            }

            // Ingress rejects the variant as a bad envelope before any
            // manifest signature work, and never as a soft fee miss.
            auto const [validity, reason] = checkValidity(
                env.app().getHashRouter(),
                *variant,
                env.current()->rules(),
                env.app().getNetworkIDService().getNetworkID());
            BEAST_EXPECTS(validity == Validity::SigBad, name);
            BEAST_EXPECTS(
                checkManifestIngressFee(env.app(), *variant, env.current()->rules()).first ==
                    ManifestIngressFee::NotApplicable,
                name);
        }

        // The Fee is pinned to the one canonical value for the applying view's
        // base fee. A different value is a local miss, not a malformed
        // transaction, and ingress drops it before manifest crypto.
        auto const priced = envelope(env, good, master.id());
        auto const canonicalFee = priced->getFieldAmount(sfFee).xrp();
        BEAST_EXPECT(
            checkManifestIngressFee(env.app(), *priced, env.current()->rules()).first ==
            ManifestIngressFee::Canonical);
        for (auto const fee : {canonicalFee + XRPAmount{1}, canonicalFee - XRPAmount{1}})
        {
            auto const variant = envelope(
                env, good, master.id(), [&](STObject& obj) { obj.setFieldAmount(sfFee, fee); });
            BEAST_EXPECT(
                checkManifestIngressFee(env.app(), *variant, env.current()->rules()).first ==
                ManifestIngressFee::Refused);
            BEAST_EXPECT(applyDirect(env, variant) == telMANIFEST_FEE_MISMATCH);
        }

        // At the canonical value exactly, which is what Submit sends.
        BEAST_EXPECT(applyDirect(env, priced) == tesSUCCESS);

        // The manifest `serialized` with another master key field. Its
        // signatures no longer verify.
        auto const withMasterKey = [](std::string const& serialized, Slice const& key) {
            SerialIter sit{makeSlice(serialized)};
            STObject st{sit, sfGeneric};
            st[sfPublicKey] = key;
            Serializer s;
            st.add(s);
            return std::string(static_cast<char const*>(s.data()), s.size());
        };

        // A master key field of 33 bytes whose first byte names no key type:
        // no account follows from it, so the envelope has no canonical shape.
        {
            std::array<std::uint8_t, 33> const noTypeKey{
                0x99, 0x30, 0xE7, 0xFC, 0x9D, 0x56, 0xBB, 0x25, 0xD6, 0x89, 0x3B,
                0xA3, 0xF3, 0x17, 0xAE, 0x5B, 0xCF, 0x33, 0xB3, 0x29, 0x1B, 0xD6,
                0x3D, 0xB3, 0x26, 0x54, 0xA3, 0x13, 0x22, 0x2F, 0x7F, 0xD0, 0x20,
            };
            auto const tx = envelope(env, withMasterKey(good, makeSlice(noTypeKey)), master.id());
            expectMalformed(tx, "non-canonical envelope", "master key of no type");

            auto const [validity, reason] =
                checkValidity(env.app().getHashRouter(), *tx, env.current()->rules(), networkID);
            BEAST_EXPECTS(validity == Validity::SigBad, reason);
            BEAST_EXPECTS(reason == "Manifest-authorized envelope is not canonical", reason);
        }

        // A master key field that holds a uov validator reference in place of
        // the key form. The envelope of the reference's account has the
        // canonical shape, and the manifest's keys are refused.
        {
            auto const reference =
                strUnHex("F26BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4");
            BEAST_EXPECT(reference);
            if (!reference)
                return;
            PublicKey const referenceKey{makeSlice(*reference)};
            Account const secp{"secp", KeyType::Secp256k1};
            expectMalformed(
                envelope(
                    env,
                    withMasterKey(makeManifest(master, secp, 1), makeSlice(*reference)),
                    calcAccountID(referenceKey)),
                "manifest keys not accepted under these rules",
                "uov reference as master key");
        }
    }

    void
    testCanonicalFee(FeatureBitset features)
    {
        testcase("canonical fee");
        using namespace jtx;

        auto const master = Account("master", KeyType::Ed25519);
        auto const eph1 = Account("eph1", KeyType::Ed25519);
        auto const units = [](STObject const& manifestObject) {
            return 100 +
                (10 * static_cast<std::int64_t>(manifestObject.getSerializer().getDataLength()));
        };
        auto const manifest = makeManifest(master, eph1, 1);

        // A sequence of 5 bytes, two keys of 35 bytes each, a signature of 66
        // bytes and a master signature of 67 bytes.
        BEAST_EXPECTS(manifest.size() == 208, std::to_string(manifest.size()));

        // The builder prices against the voted base fee of the open ledger.
        auto const build = [&](Env& env) -> std::shared_ptr<STTx const> {
            auto tx = canonicalTx(env, manifest);
            BEAST_EXPECT(tx);
            return tx;
        };
        auto const feeText = [](std::optional<XRPAmount> const& fee) {
            return fee ? to_string(*fee) : std::string{"no fee"};
        };
        auto const manifestOf = [](STTx const& tx) -> STObject const& {
            return tx.peekAtField(sfManifest).downcast<STObject>();
        };

        std::shared_ptr<STTx const> ordinaryTx;
        {
            Env ordinary{*this, makeConfig(10), features};
            ordinaryTx = build(ordinary);
            if (!ordinaryTx)
                return;
            BEAST_EXPECT((*ordinaryTx)[sfFee].xrp().drops() == 10 * units(manifestOf(*ordinaryTx)));

            // 10 * (100 + 10 * 208)
            auto const ordinaryFee = (*ordinaryTx)[sfFee].xrp();
            BEAST_EXPECTS(ordinaryFee == XRPAmount{21'800}, to_string(ordinaryFee));

            // A zero base would make the transaction free, so there is no
            // canonical Fee for it at all.
            BEAST_EXPECT(!canonicalSetManifestFee(XRPAmount{0}, manifestOf(*ordinaryTx)));

            // 1 * (100 + 10 * 208)
            auto const unitFee = canonicalSetManifestFee(XRPAmount{1}, manifestOf(*ordinaryTx));
            BEAST_EXPECTS(unitFee == XRPAmount{2'180}, feeText(unitFee));

            // A negative base has no canonical Fee.
            auto const negativeFee =
                canonicalSetManifestFee(XRPAmount{-1}, manifestOf(*ordinaryTx));
            BEAST_EXPECTS(!negativeFee, feeText(negativeFee));

            // The product of the largest base and 2'180 units does not fit.
            auto const overflowFee = canonicalSetManifestFee(
                XRPAmount{std::numeric_limits<std::int64_t>::max()}, manifestOf(*ordinaryTx));
            BEAST_EXPECTS(!overflowFee, feeText(overflowFee));

            // 2.18e17 drops is more than the 1e17 drops that exist.
            auto const illegalFee =
                canonicalSetManifestFee(XRPAmount{100'000'000'000'000}, manifestOf(*ordinaryTx));
            BEAST_EXPECTS(!illegalFee, feeText(illegalFee));

            // A manifest object of no bytes has no canonical Fee.
            auto const emptyFee = canonicalSetManifestFee(XRPAmount{10}, STObject{sfManifest});
            BEAST_EXPECTS(!emptyFee, feeText(emptyFee));

            // The minimum fee of the transaction is the base fee of 10 drops
            // and 1 drop for each of the 208 bytes of the manifest.
            auto const baseFee = xrpl::calculateBaseFee(*ordinary.current(), *ordinaryTx);
            BEAST_EXPECTS(
                baseFee == XRPAmount{218},
                baseFee ? to_string(*baseFee) : transToken(baseFee.error()));
        }

        // A different fee setting maps the same manifest to exactly one
        // different txid.
        Env expensive{*this, makeConfig(100'000), features};
        auto const expensiveTx = build(expensive);
        if (!expensiveTx)
            return;
        BEAST_EXPECT(
            (*expensiveTx)[sfFee].xrp().drops() == 100'000 * units(manifestOf(*expensiveTx)));

        // 100'000 * (100 + 10 * 208)
        auto const expensiveFee = (*expensiveTx)[sfFee].xrp();
        BEAST_EXPECTS(expensiveFee == XRPAmount{218'000'000}, to_string(expensiveFee));
        BEAST_EXPECT(expensiveTx->getTransactionID() != ordinaryTx->getTransactionID());

        expensive.fund(XRP(10000), master);
        expensive.close();

        // A wrapper priced for another fee setting is a local miss, not a bad
        // signature: ingress drops it before manifest crypto without marking
        // it bad, and preclaim refuses it with a tel result.
        BEAST_EXPECT(
            checkManifestIngressFee(expensive.app(), *ordinaryTx, expensive.current()->rules())
                .first == ManifestIngressFee::Refused);
        BEAST_EXPECT(submit(expensive, ordinaryTx)[jss::error] == "invalidTransaction");
        BEAST_EXPECT(!any(
            expensive.app().getHashRouter().getFlags(ordinaryTx->getTransactionID()) &
            HashRouterFlags::BAD));
        BEAST_EXPECT(applyDirect(expensive, ordinaryTx) == telMANIFEST_FEE_MISMATCH);

        BEAST_EXPECT(
            checkManifestIngressFee(expensive.app(), *expensiveTx, expensive.current()->rules())
                .first == ManifestIngressFee::Canonical);
        BEAST_EXPECT(engineResult(submit(expensive, manifest)) == "tesSUCCESS");
        expensive.close();
        BEAST_EXPECT(expensive.le(keylet::manifest(master.pk())));

        // An amendment-blocked server has no base fee it can trust, so ingress
        // refuses even the canonical transaction rather than verify it.
        Env blocked{*this, makeConfig(10), features};
        auto const blockedTx = build(blocked);
        if (!blockedTx)
            return;
        BEAST_EXPECT(
            checkManifestIngressFee(blocked.app(), *blockedTx, blocked.current()->rules()).first ==
            ManifestIngressFee::Canonical);
        blocked.app().getOPs().setAmendmentBlocked();
        BEAST_EXPECT(
            checkManifestIngressFee(blocked.app(), *blockedTx, blocked.current()->rules()).first ==
            ManifestIngressFee::Refused);
    }

    void
    testCorruptLedger(FeatureBitset features)
    {
        testcase("corrupt manifest state");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = Account("master", KeyType::Ed25519);
        auto const eph1 = Account("eph1", KeyType::Ed25519);
        auto const eph2 = Account("eph2", KeyType::Ed25519);
        Account const other{"other", KeyType::Ed25519};
        Account const otherEph{"otherEph", KeyType::Ed25519};
        env.fund(XRP(1000), master, other);
        env.close();

        BEAST_EXPECT(engineResult(submit(env, makeManifest(master, eph1, 1))) == "tesSUCCESS");
        expectEngineResult(submit(env, makeManifest(other, otherEph, 1)), "tesSUCCESS");
        env.close();

        auto const update = envelope(env, makeManifest(master, eph2, 2), master.id());

        // Each corrupt state has the same code, so the log line shows which
        // check of doApply found it.
        auto const expectBadLedger = [&](std::function<void(OpenView&)> const& prepare,
                                         std::string const& logPart,
                                         std::string const& name) {
            auto const [ter, logText] = applyDirectLog(env, update, prepare);
            BEAST_EXPECTS(ter == tefBAD_LEDGER, name + ": " + transToken(ter));
            BEAST_EXPECTS(logText.contains(logPart), name + ": " + logText);
        };

        // sfManifestID on the account root points at nothing.
        expectBadLedger(
            [&](OpenView& view) { rawErase(view, keylet::manifest(master.pk())); },
            "(ID1)",
            "no master copy");

        // The master copy survives but the ephemeral copy it points at is
        // gone.
        expectBadLedger(
            [&](OpenView& view) { rawErase(view, keylet::manifest(eph1.pk())); },
            "(ID2)",
            "no ephemeral copy");

        // The reverse: the account root has forgotten its manifest, so the
        // erase pass is skipped and the keylet is found occupied.
        expectBadLedger(
            [&](OpenView& view) {
                auto replacement = rawCopy(view.read(keylet::account(master.id())));
                replacement->makeFieldAbsent(sfManifestID);
                view.rawReplace(replacement);
            },
            "already occupied",
            "account without sfManifestID");

        // sfManifestID on the account root points at the master copy of
        // another account.
        expectBadLedger(
            [&](OpenView& view) {
                rawErase(view, keylet::manifest(master.pk()));
                rawErase(view, keylet::manifest(eph1.pk()));
                auto replacement = rawCopy(view.read(keylet::account(master.id())));
                replacement->setFieldH256(sfManifestID, keylet::manifest(other.pk()).key);
                view.rawReplace(replacement);
            },
            "(ID1)",
            "master copy of another account");

        // The master copy points at the ephemeral copy of another account.
        expectBadLedger(
            [&](OpenView& view) {
                auto replacement = rawCopy(view.read(keylet::manifest(master.pk())));
                replacement->setFieldH256(sfManifestID, keylet::manifest(otherEph.pk()).key);
                view.rawReplace(replacement);
            },
            "(ID2)",
            "ephemeral copy of another account");

        // The master copy points at itself.
        expectBadLedger(
            [&](OpenView& view) {
                auto replacement = rawCopy(view.read(keylet::manifest(master.pk())));
                replacement->setFieldH256(sfManifestID, keylet::manifest(master.pk()).key);
                view.rawReplace(replacement);
            },
            "(ID2)",
            "master copy that points at itself");

        // The master copy of a manifest that is not a revocation has lost its
        // sfManifestID. The update erases the master copy only, so the old
        // ephemeral copy stays in the ledger.
        {
            TER ter = tefINTERNAL;
            std::optional<std::uint32_t> masterSequence;
            bool oldEphemeralCopy = false;
            bool newEphemeralCopy = false;
            env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
                auto replacement = rawCopy(view.read(keylet::manifest(master.pk())));
                replacement->makeFieldAbsent(sfManifestID);
                view.rawReplace(replacement);

                ter = xrpl::apply(env.app(), view, *update, TapNone, j).ter;
                if (auto const sle = view.read(keylet::manifest(master.pk())))
                    masterSequence = sle->getFieldU32(sfSequence);
                oldEphemeralCopy = view.exists(keylet::manifest(eph1.pk()));
                newEphemeralCopy = view.exists(keylet::manifest(eph2.pk()));
                return false;  // discard
            });
            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
            BEAST_EXPECTS(
                masterSequence == 2u,
                masterSequence ? std::to_string(*masterSequence) : std::string{"no master copy"});
            BEAST_EXPECT(oldEphemeralCopy);
            BEAST_EXPECT(newEphemeralCopy);
        }

        // None of the above was retained, so the ledger is still intact and an
        // ordinary update still works.
        BEAST_EXPECT(applyDirect(env, update) == tesSUCCESS);
    }

    void
    testRawRetrieval(FeatureBitset features)
    {
        testcase("raw manifest retrieval");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        std::vector<Account> masters;
        for (int i = 0; i < 4; ++i)
            masters.emplace_back("gm" + std::to_string(i), KeyType::Ed25519);

        auto const ephemeral = Account("gossipeph", KeyType::Ed25519);

        for (auto const& m : masters)
            env.fund(XRP(1000), m);
        env.close();

        // Each master needs its own ephemeral key: preclaim rejects a key
        // already claimed by another account.
        std::vector<Account> ephs;
        for (int i = 0; i < 4; ++i)
            ephs.emplace_back("ge" + std::to_string(i), KeyType::Ed25519);

        for (int i = 0; i < 4; ++i)
        {
            BEAST_EXPECT(
                engineResult(submit(env, makeManifest(masters[i], ephs[i], 1))) == "tesSUCCESS");
            env.close();
        }

        ManifestCache cache;

        HashSet<PublicKey> all;
        for (auto const& m : masters)
            all.insert(m.pk());

        BEAST_EXPECT(applyLedgerManifests(cache, *env.closed(), all) == 4);

        // The raw form is what a republishing node needs: the exact bytes the
        // master key signed, plus the sequence to compare against the ledger.
        auto const raw = cache.getRawManifest(masters[0].pk());
        if (BEAST_EXPECT(raw))
        {
            BEAST_EXPECT(raw->first == 1);
            BEAST_EXPECT(!raw->second.empty());
        }
        BEAST_EXPECT(!cache.getRawManifest(ephemeral.pk()));
    }

    void
    testDisabled(FeatureBitset features)
    {
        testcase("amendment gate");
        using namespace jtx;

        Env env{*this, makeConfig(), features - featureOnChainManifests};

        auto const master = Account("master", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        env.fund(XRP(1000), master);
        env.close();

        // The submitted transaction carries no account signature, so with the
        // amendment off it would otherwise be rejected as unsigned and never
        // reach preflight's temDISABLED. The RPC therefore refuses it up
        // front, and says why.
        auto const result = submit(env, makeManifest(master, ephemeral, 1));
        BEAST_EXPECT(result[jss::error].asString() == "notEnabled");
        BEAST_EXPECT(!result.isMember(jss::engine_result));
        env.close();

        // Applied directly, preflight refuses the type itself.
        auto const tx = envelope(env, makeManifest(master, ephemeral, 1), master.id());
        BEAST_EXPECTS(applyDirect(env, tx) == temDISABLED, transToken(applyDirect(env, tx)));

        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
    }

    void
    testLegacyNetwork(FeatureBitset features)
    {
        testcase("Network that does not use NetworkID");
        using namespace jtx;

        // The network ID of this configuration is 0, so the envelope must not
        // carry sfNetworkID. The reference fee is held at 10 drops, as
        // makeConfig holds it, so the fee below does not depend on
        // UNIT_TEST_REFERENCE_FEE.
        Env env{
            *this,
            envconfig([](std::unique_ptr<Config> cfg) {
                cfg->fees.referenceFee = 10;
                return cfg;
            }),
            features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const result = submit(env, makeManifest(master, ephemeral, 1));
        expectEngineResult(result, "tesSUCCESS");
        BEAST_EXPECTS(!result[jss::tx_json].isMember(jss::NetworkID), result.toStyledString());
        env.close();

        BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
        BEAST_EXPECT(env.le(keylet::manifest(ephemeral.pk())));

        // 10 * (100 + 10 * 208)
        env.require(Balance(master, XRP(1000) - drops(21'800)));
    }

    void
    testBatchInnerDisabled(FeatureBitset features)
    {
        testcase("Batch inner without the amendment");
        using namespace jtx;

        Env env{*this, makeConfig(), features - featureOnChainManifests};

        Account const master{"master", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(10'000), master, other);
        env.close();

        auto const manifestTx = envelope(env, makeManifest(master, ephemeral, 1), master.id())
                                    ->getJson(JsonOptions::Values::None);

        auto const seq = env.seq(master);
        auto const batchFee = batch::calcBatchFee(env, 0, 2);
        auto payment = pay(master, other, XRP(1));
        payment[jss::NetworkID] = env.app().getNetworkIDService().getNetworkID();
        auto const jt = env.jt(
            batch::outer(master, seq, batchFee, tfAllOrNothing),
            batch::Inner(payment, seq + 1),
            batch::Inner(manifestTx, 0));
        if (!BEAST_EXPECT(jt.stx))
            return;

        // Batch::preflight does not refuse the type itself without the
        // amendment, so its log line is absent. The inner transaction is then
        // refused for its TxnSignature field, which the envelope carries empty.
        test::StreamSink sink{beast::Severity::Debug};
        auto const pf = xrpl::preflight(
            env.app(), env.current()->rules(), *jt.stx, TapNone, beast::Journal{sink});
        BEAST_EXPECTS(pf.ter == temBAD_SIGNATURE, transToken(pf.ter));
        BEAST_EXPECTS(
            !sink.messages().str().contains("SetManifest cannot be an inner transaction"),
            sink.messages().str());
    }

    void
    testAccountDeleteDisabled(FeatureBitset features)
    {
        testcase("Account delete without the amendment");
        using namespace jtx;

        Env env{*this, makeConfig(), features - featureOnChainManifests};

        Account const master{"master", KeyType::Ed25519};
        Account const dest{"dest"};
        env.fund(XRP(1000), master, dest);
        env.close();

        // Old enough to delete.
        incLgrSeqForAccDel(env, master);

        // No transaction can set sfManifestID without the amendment, so the
        // field is put on the account root of the open ledger and kept.
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal) {
            auto root = rawCopy(view.read(keylet::account(master.id())));
            root->setFieldH256(sfManifestID, keylet::manifest(master.pk()).key);
            view.rawReplace(root);
            return true;
        });
        if (auto const sle = env.le(master); BEAST_EXPECT(sle))
            BEAST_EXPECT(sle->isFieldPresent(sfManifestID));

        // Without the amendment the field does not keep the account.
        env(acctdelete(master, dest), Fee(drops(env.current()->fees().increment)));
        env.close();

        BEAST_EXPECT(!env.le(keylet::account(master.id())));
    }

    void
    testSubmitParameters(FeatureBitset features)
    {
        testcase("Submit parameters");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);
        auto const request = [&](json::Value const& params) {
            return env.rpc("json", "submit", to_string(params))[jss::result];
        };
        auto const expectInvalidParams = [&](json::Value const& result,
                                             std::string const& message) {
            BEAST_EXPECTS(result[jss::error] == "invalidParams", result.toStyledString());
            BEAST_EXPECTS(result[jss::error_message] == message, result.toStyledString());
        };

        // A request holds a manifest or a transaction, not both.
        {
            json::Value params;
            params[jss::manifest] = strHex(good);
            params[jss::tx_blob] = "00";
            expectInvalidParams(
                request(params), "Specify exactly one of either `tx_blob` or `manifest`");
        }

        // A manifest that is not hex.
        {
            json::Value params;
            params[jss::manifest] = "zz";
            expectInvalidParams(request(params), "Invalid parameters.");
        }

        // A manifest of no bytes.
        {
            json::Value params;
            params[jss::manifest] = "";
            expectInvalidParams(request(params), "Invalid parameters.");
        }

        env.close();
        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
    }

    void
    testIngressFeeMiss(FeatureBitset features)
    {
        testcase("A Fee of another fee setting is dropped before the manifest is verified");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);
        auto const priced = envelope(env, good, master.id());
        auto const canonicalFee = priced->getFieldAmount(sfFee).xrp();
        auto& router = env.app().getHashRouter();
        auto const flagsText = [](HashRouterFlags flags) {
            return std::to_string(std::to_underlying(flags));
        };

        // Each variant has its own ID, so each check starts with no stored
        // flag.
        auto const variant = [&](std::int64_t extra) {
            return envelope(env, good, master.id(), [&](STObject& obj) {
                obj.setFieldAmount(sfFee, canonicalFee + XRPAmount{extra});
            });
        };

        // A fee miss is dropped before checkValidity, which stores its
        // verdict as a flag. So no flag is stored for the ID.
        {
            auto const tx = variant(1);
            env.app().getOPs().submitTransaction(tx);
            env.app().getJobQueue().rendezvous();
            auto const flags = router.getFlags(tx->getTransactionID());
            BEAST_EXPECTS(flags == HashRouterFlags::UNDEFINED, flagsText(flags));
        }

        {
            auto const tx = variant(2);
            std::string reason;
            auto transaction = std::make_shared<Transaction>(tx, reason, env.app());
            env.app().getOPs().processTransaction(
                transaction, false, true, NetworkOPs::FailHard::No);
            BEAST_EXPECTS(
                transaction->getStatus() == TransStatus::INVALID,
                std::to_string(std::to_underlying(transaction->getStatus())));
            BEAST_EXPECTS(
                transaction->getResult() == telMANIFEST_FEE_MISMATCH,
                transToken(transaction->getResult()));
            auto const flags = router.getFlags(tx->getTransactionID());
            BEAST_EXPECTS(flags == HashRouterFlags::UNDEFINED, flagsText(flags));
        }

        env.close();
        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        env.require(Balance(master, XRP(1000)));

        // The envelope with the canonical Fee passes the same path.
        env.app().getOPs().submitTransaction(priced);
        env.app().getJobQueue().rendezvous();
        env.close();

        BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
        // 10 * (100 + 10 * 208)
        env.require(Balance(master, XRP(1000) - drops(21'800)));
    }

    void
    testRoundStartLoad(FeatureBitset features)
    {
        testcase("Round start loads a trusted validator's manifest");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        trust(env, master.pk());
        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");

        // This close makes the ledger that holds the entry. Its round read the
        // ledger before it, which holds no entry.
        env.close();

        auto& cache = env.app().getValidatorManifests();
        auto const keyText = [](PublicKey const& key) {
            return toBase58(TokenType::NodePublic, key);
        };
        {
            auto const resolved = cache.getMasterKey(eph1.pk());
            BEAST_EXPECTS(resolved == eph1.pk(), keyText(resolved));
        }

        // The round of this close reads the ledger that holds the entry.
        env.close();

        {
            auto const resolved = cache.getMasterKey(eph1.pk());
            BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
        }
        {
            auto const signing = cache.getSigningKey(master.pk());
            BEAST_EXPECTS(
                signing == eph1.pk(), signing ? keyText(*signing) : std::string{"no key"});
        }
        {
            auto const sequence = cache.getSequence(master.pk());
            BEAST_EXPECTS(
                sequence == 1u, sequence ? std::to_string(*sequence) : std::string{"no sequence"});
        }
    }

    void
    testPublishNewer(FeatureBitset features)
    {
        testcase("A newer cached manifest of a trusted validator is published");
        using namespace jtx;

        // The log is captured at info severity so that the line which reports
        // the publish is written. Its text is not checked.
        std::string logs;
        Env env{
            *this,
            makeConfig(),
            features,
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Info};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        trust(env, master.pk());
        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
        env.close();

        // The cache gets a newer manifest than the ledger holds, as from a
        // peer or a validator list.
        auto newer =
            deserializeManifest(makeManifest(master, eph2, 2), EnabledAlgorithms::compiled());
        if (!BEAST_EXPECT(newer))
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*newer), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // The round of this close submits the newer manifest from a job. The
        // job can apply it before or after the ledger of this close is built,
        // so the next close puts it in a ledger in both orders.
        env.close();
        env.app().getJobQueue().rendezvous();
        env.close();
        env.app().getJobQueue().rendezvous();

        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 2, std::to_string(sle->getFieldU32(sfSequence)));
        }
        BEAST_EXPECT(env.le(keylet::manifest(eph2.pk())));
        BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));

        // 2 * 10 * (100 + 10 * 208)
        env.require(Balance(master, XRP(1000) - drops(2 * 21'800)));
    }

    void
    testPublishNotOptedIn(FeatureBitset features)
    {
        testcase("A validator with no ledger manifest is not published");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        trust(env, master.pk());
        env.close();

        auto manifest =
            deserializeManifest(makeManifest(master, eph1, 1), EnabledAlgorithms::compiled());
        if (!BEAST_EXPECT(manifest))
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*manifest), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // The validator is trusted and the cache holds its manifest, but the
        // ledger holds none, so the round submits nothing.
        env.close();
        env.app().getJobQueue().rendezvous();
        env.close();

        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        env.require(Balance(master, XRP(1000)));
    }

    void
    testPublishCannotPay(FeatureBitset features)
    {
        testcase("A validator that cannot pay is not submitted");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        trust(env, master.pk());
        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
        env.close();

        // The account pays all but 100 drops as a fee. The Fee of the next
        // manifest is 21'800 drops.
        env(noop(master), Fee(env.balance(master) - drops(100)));
        env.close();
        env.require(Balance(master, drops(100)));

        auto newer =
            deserializeManifest(makeManifest(master, eph2, 2), EnabledAlgorithms::compiled());
        if (!BEAST_EXPECT(newer))
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*newer), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // The transaction that the round would submit for the newer manifest.
        auto const tx = canonicalTx(env, makeManifest(master, eph2, 2));
        if (!BEAST_EXPECT(tx))
            return;

        env.close();
        env.app().getJobQueue().rendezvous();

        // The transaction did not reach processTransaction, whose
        // checkValidity stores a flag for the ID.
        auto const flags = env.app().getHashRouter().getFlags(tx->getTransactionID());
        BEAST_EXPECTS(
            flags == HashRouterFlags::UNDEFINED, std::to_string(std::to_underlying(flags)));
        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
        }
    }

    void
    testValidationResolvesSigningKey(FeatureBitset features)
    {
        testcase("A validation resolves its signing key from the ledger");
        using namespace jtx;

        // A validation is signed with a secp256k1 key only.
        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};

        // A validation of the last closed ledger of `env`, as a peer sends it.
        auto const validation = [&](Env& env) {
            auto val = std::make_shared<STValidation>(
                env.timeKeeper().now(),
                ephemeral.pk(),
                ephemeral.sk(),
                calcNodeID(master.pk()),
                [&](STValidation& v) {
                    v.setFieldH256(sfLedgerHash, env.closed()->header().hash);
                    v.setFieldU32(sfLedgerSequence, env.closed()->header().seq);
                    v.setFlag(kVfFullValidation);
                });
            // The constructor trusts the validation, and a validation from a
            // peer is not trusted.
            val->setUntrusted();
            return val;
        };
        auto const keyText = [](PublicKey const& key) {
            return toBase58(TokenType::NodePublic, key);
        };

        // With the amendment, the handler reads the copy at the signing key.
        std::shared_ptr<SLE> ephemeralCopy;
        {
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
            env.close();

            auto& cache = env.app().getValidatorManifests();
            {
                auto const resolved = cache.getMasterKey(ephemeral.pk());
                BEAST_EXPECTS(resolved == ephemeral.pk(), keyText(resolved));
            }

            handleNewValidation(env.app(), validation(env), "test");

            {
                auto const resolved = cache.getMasterKey(ephemeral.pk());
                BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
            }
            {
                auto const signing = cache.getSigningKey(master.pk());
                BEAST_EXPECTS(
                    signing == ephemeral.pk(), signing ? keyText(*signing) : std::string{"no key"});
            }

            auto const sle = env.le(keylet::manifest(ephemeral.pk()));
            if (!BEAST_EXPECT(sle))
                return;
            ephemeralCopy = rawCopy(sle);
        }

        // Without the amendment, the handler does not read the copy. No
        // transaction can write the copy in this state, so it is put in the
        // open ledger and kept.
        {
            Env env{*this, makeConfig(), features - featureOnChainManifests};
            env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal) {
                view.rawInsert(ephemeralCopy);
                return true;
            });
            BEAST_EXPECT(env.le(keylet::manifest(ephemeral.pk())));

            handleNewValidation(env.app(), validation(env), "test");

            auto const resolved = env.app().getValidatorManifests().getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == ephemeral.pk(), keyText(resolved));
        }
    }

    void
    testPeerRelayBeforeActivation(FeatureBitset features)
    {
        testcase("A relayed envelope before activation is not charged");
        using namespace jtx;

        Env env{*this, makeConfig(), features - featureOnChainManifests};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);
        auto const tx = envelope(env, good, master.id());
        auto const junk = envelope(
            env, good, master.id(), [](STObject& obj) { obj.setFieldU32(sfSourceTag, 1); });
        auto& router = env.app().getHashRouter();
        auto const peer = makeCapturePeer(env);

        // The canonical envelope can verify after activation, so the peer is
        // not charged and the ID is not marked bad.
        relay(env, *peer, *tx);
        BEAST_EXPECTS(peer->charges().empty(), std::to_string(peer->charges().size()));
        BEAST_EXPECT(!any(router.getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));

        // An envelope that is not canonical can never verify, so it is an
        // invalid signature.
        relay(env, *peer, *junk);
        if (!BEAST_EXPECTS(peer->charges().size() == 1, std::to_string(peer->charges().size())))
            return;
        BEAST_EXPECTS(
            peer->charges().back() == resource::kFeeInvalidSignature,
            peer->charges().back().toString());
        BEAST_EXPECT(any(router.getFlags(junk->getTransactionID()) & HashRouterFlags::BAD));
    }

    void
    testPeerRelayFeeMiss(FeatureBitset features)
    {
        testcase("A relayed envelope with another Fee is dropped");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);
        auto const priced = envelope(env, good, master.id());
        auto const canonicalFee = priced->getFieldAmount(sfFee).xrp();
        auto const variant = envelope(env, good, master.id(), [&](STObject& obj) {
            obj.setFieldAmount(sfFee, canonicalFee + XRPAmount{1});
        });
        auto& router = env.app().getHashRouter();
        auto const peer = makeCapturePeer(env);

        // A fee miss costs the peer the charge for useless data. The same
        // bytes can be canonical on another server, so the ID is not marked
        // bad.
        relay(env, *peer, *variant);
        if (!BEAST_EXPECTS(peer->charges().size() == 1, std::to_string(peer->charges().size())))
            return;
        BEAST_EXPECTS(
            peer->charges().back() == resource::kFeeUselessData, peer->charges().back().toString());
        BEAST_EXPECT(!any(router.getFlags(variant->getTransactionID()) & HashRouterFlags::BAD));
        env.close();
        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));

        // The envelope with the canonical Fee is applied and adds no charge.
        relay(env, *peer, *priced);
        BEAST_EXPECTS(peer->charges().size() == 1, std::to_string(peer->charges().size()));
        env.close();
        BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
    }

    void
    testDomain(FeatureBitset features)
    {
        testcase("Manifest with a domain");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        // The domain adds a field of 1 + 1 + 11 bytes to the 208 bytes.
        std::string const domain{"example.com"};
        auto const manifest = makeManifest(master, ephemeral, 1, domain);
        BEAST_EXPECTS(manifest.size() == 221, std::to_string(manifest.size()));

        expectEngineResult(submit(env, manifest), "tesSUCCESS");
        env.close();

        for (auto const& key : {master.pk(), ephemeral.pk()})
        {
            auto const sle = env.le(keylet::manifest(key));
            if (!BEAST_EXPECT(sle))
                return;
            if (!BEAST_EXPECT(sle->isFieldPresent(sfDomain)))
                return;
            auto const stored = sle->getFieldVL(sfDomain);
            BEAST_EXPECTS(makeSlice(stored) == makeSlice(domain), strHex(stored));
        }

        // The manifest that is rebuilt from the entry verifies, so the entry
        // keeps the domain that the master key signed.
        ManifestCache cache;
        auto const accepted = applyLedgerManifests(cache, *env.closed(), {master.pk()});
        BEAST_EXPECTS(accepted == 1, std::to_string(accepted));

        // 10 * (100 + 10 * 221)
        env.require(Balance(master, XRP(1000) - drops(23'100)));
    }

    void
    testRevocationFirst(FeatureBitset features)
    {
        testcase("Revocation as the first manifest");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        // A sequence of 5 bytes, a key of 35 bytes and a master signature of
        // 67 bytes.
        auto const revocation =
            makeManifest(master, ephemeral, std::numeric_limits<std::uint32_t>::max());
        BEAST_EXPECTS(revocation.size() == 107, std::to_string(revocation.size()));

        expectEngineResult(submit(env, revocation), "tesSUCCESS");
        env.close();

        auto const byMaster = env.le(keylet::manifest(master.pk()));
        if (!BEAST_EXPECT(byMaster))
            return;
        BEAST_EXPECTS(
            byMaster->getFieldU32(sfSequence) == 0xFFFFFFFF,
            std::to_string(byMaster->getFieldU32(sfSequence)));
        BEAST_EXPECT(!byMaster->isFieldPresent(sfManifestID));
        BEAST_EXPECT(!byMaster->isFieldPresent(sfSigningPubKey));
        BEAST_EXPECT(!env.le(keylet::manifest(ephemeral.pk())));

        auto const sleAcct = env.le(master);
        if (!BEAST_EXPECT(sleAcct))
            return;
        if (!BEAST_EXPECT(sleAcct->isFieldPresent(sfManifestID)))
            return;
        BEAST_EXPECTS(
            sleAcct->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key,
            to_string(sleAcct->getFieldH256(sfManifestID)));

        // 10 * (100 + 10 * 107)
        env.require(Balance(master, XRP(1000) - drops(11'700)));

        ManifestCache cache;
        auto const accepted = applyLedgerManifests(cache, *env.closed(), {master.pk()});
        BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        BEAST_EXPECT(cache.revoked(master.pk()));
    }

    void
    testSigningKeyProbeLimit(FeatureBitset)
    {
        testcase("One ledger read for each unknown key and ledger");

        ManifestCache cache;
        int reads = 0;
        ManifestLedgerReader const reader = [&](Keylet const&) {
            ++reads;
            return std::shared_ptr<SLE const>{};
        };
        // An Ed25519 key form with the number in its second and third bytes.
        auto const key = [](std::uint32_t number) {
            std::array<std::uint8_t, 33> bytes{};
            bytes[0] = 0xED;
            bytes[1] = static_cast<std::uint8_t>(number >> 8);
            bytes[2] = static_cast<std::uint8_t>(number & 0xFF);
            return PublicKey{makeSlice(bytes)};
        };

        // The second call for the same key and ledger does not read.
        BEAST_EXPECT(!cache.applyLedgerSigningKey(reader, 5, key(0)));
        BEAST_EXPECTS(reads == 1, std::to_string(reads));
        BEAST_EXPECT(!cache.applyLedgerSigningKey(reader, 5, key(0)));
        BEAST_EXPECTS(reads == 1, std::to_string(reads));

        // The same key reads again for a new ledger.
        BEAST_EXPECT(!cache.applyLedgerSigningKey(reader, 6, key(0)));
        BEAST_EXPECTS(reads == 2, std::to_string(reads));

        // 4'095 more keys fill the table of 4'096 probed keys.
        bool resolved = false;
        for (std::uint32_t number = 1; number <= 4'095; ++number)
            resolved = resolved || cache.applyLedgerSigningKey(reader, 6, key(number)).has_value();
        BEAST_EXPECT(!resolved);
        BEAST_EXPECTS(reads == 2 + 4'095, std::to_string(reads));

        // A full table is cleared, so the first key reads again for the same
        // ledger.
        BEAST_EXPECT(!cache.applyLedgerSigningKey(reader, 6, key(0)));
        BEAST_EXPECTS(reads == 4'098, std::to_string(reads));
    }

    void
    testZeroBaseFee(FeatureBitset features)
    {
        testcase("No canonical Fee with a base fee of zero");
        using namespace jtx;

        Env env{*this, makeConfig(0), features};
        BEAST_EXPECTS(
            env.current()->fees().base == XRPAmount{0}, to_string(env.current()->fees().base));

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const manifest = makeManifest(master, ephemeral, 1);

        // The server builds no transaction, because the manifest would be
        // free.
        {
            auto const result = submit(env, manifest);
            BEAST_EXPECTS(result[jss::error] == "invalidParams", result.toStyledString());
            BEAST_EXPECTS(
                result[jss::error_message] ==
                    "The manifest does not parse or verify, or it has no canonical Fee.",
                result.toStyledString());
        }

        // An envelope with a Fee of zero is not canonical either: the
        // transactor has no Fee to compare it with.
        auto const tx = envelope(env, manifest, master.id(), [](STObject& obj) {
            obj.setFieldAmount(sfFee, XRPAmount{0});
        });
        {
            auto const ter = applyDirect(env, tx);
            BEAST_EXPECTS(ter == telMANIFEST_FEE_MISMATCH, transToken(ter));
        }

        // Ingress refuses the same envelope as a fee miss.
        {
            auto const [fee, reason] =
                checkManifestIngressFee(env.app(), *tx, env.current()->rules());
            BEAST_EXPECTS(
                fee == ManifestIngressFee::Refused, std::to_string(std::to_underlying(fee)));
            BEAST_EXPECTS(
                reason == "Fee is not the canonical SetManifest fee for this server's open ledger",
                reason);
        }

        env.close();
        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        env.require(Balance(master, XRP(1000)));
    }

    void
    testLedgerReaderEdges(FeatureBitset features)
    {
        testcase("Ledger entries that are not a manifest are not applied");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
        env.close();

        ManifestCache cache;
        HashSet<PublicKey> const masterKeys{master.pk()};
        auto const expectNotApplied = [&](ManifestLedgerReader const& reader,
                                          std::string const& name) {
            auto const accepted = cache.applyLedger(reader, masterKeys);
            BEAST_EXPECTS(accepted == 0, name + ": " + std::to_string(accepted));
        };

        // The ledger holds no entry at the keylet.
        expectNotApplied([](Keylet const&) { return std::shared_ptr<SLE const>{}; }, "no entry");

        // The entry at the keylet is of another type.
        std::shared_ptr<SLE const> const root = std::make_shared<SLE>(keylet::account(master.id()));
        ManifestLedgerReader const rootReader = [&](Keylet const&) { return root; };
        expectNotApplied(rootReader, "account root");
        BEAST_EXPECT(!cache.applyLedgerSigningKey(rootReader, 5, ephemeral.pk()));

        // A Manifest entry with no signing key and no signature rebuilds no
        // manifest.
        auto const partial = std::make_shared<SLE>(keylet::manifest(master.pk()));
        partial->setAccountID(sfAccount, master.id());
        partial->setFieldVL(sfPublicKey, master.pk().slice());
        partial->setFieldU32(sfSequence, 1);
        ManifestLedgerReader const partialReader = [&](Keylet const&) {
            return std::shared_ptr<SLE const>{partial};
        };
        expectNotApplied(partialReader, "entry without signatures");
        // Another ledger sequence, so that the key is read again.
        BEAST_EXPECT(!cache.applyLedgerSigningKey(partialReader, 6, ephemeral.pk()));

        BEAST_EXPECT(!cache.getSequence(master.pk()));
        {
            auto const resolved = cache.getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == ephemeral.pk(), toBase58(TokenType::NodePublic, resolved));
        }

        // The entry of the closed ledger is applied one time. The second read
        // finds the sequence that the cache already holds.
        ManifestLedgerReader const ledgerReader = [&](Keylet const& k) {
            return env.closed()->read(k);
        };
        {
            auto const accepted = cache.applyLedger(ledgerReader, masterKeys);
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        expectNotApplied(ledgerReader, "entry already applied");
        {
            auto const sequence = cache.getSequence(master.pk());
            BEAST_EXPECTS(
                sequence == 1u, sequence ? std::to_string(*sequence) : std::string{"no sequence"});
        }
    }

    void
    testLedgerCopyUnderOtherMaster(FeatureBitset features)
    {
        testcase("A ledger manifest stored under another master key is not applied");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
        env.close();

        // No transaction stores, under one master key, the manifest of another
        // master key. A ledger that peers supply and that is not validated can
        // hold one.
        ManifestCache cache;
        ManifestLedgerReader const reader = [&](Keylet const&) {
            return env.closed()->read(keylet::manifest(master.pk()));
        };
        {
            auto const accepted = cache.applyLedger(reader, HashSet<PublicKey>{other.pk()});
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.pk()));
        BEAST_EXPECT(!cache.getSequence(other.pk()));

        // The same entry under its own key is applied.
        {
            auto const accepted = cache.applyLedger(reader, HashSet<PublicKey>{master.pk()});
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }

        // The same rule for a uov master, which the ledger stores under its
        // reference.
        auto const uovMaster = randomUOVValidatorKey();
        auto const uovOther = randomUOVValidatorKey();
        fundMasterAccount(env, uovMaster.reference, "uov master");
        expectEngineResult(
            submit(env, uovMasterManifest(uovMaster, randomUOVValidatorKey(), 1)), "tesSUCCESS");
        env.close();

        ManifestLedgerReader const uovReader = [&](Keylet const&) {
            return env.closed()->read(keylet::manifest(uovMaster.reference));
        };
        {
            auto const accepted =
                cache.applyLedger(uovReader, HashSet<PublicKey>{uovOther.reference});
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(uovMaster.reference));
        BEAST_EXPECT(!cache.getSequence(uovOther.reference));
        {
            auto const accepted =
                cache.applyLedger(uovReader, HashSet<PublicKey>{uovMaster.reference});
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
    }

    void
    testAuthorityMarkers(FeatureBitset features)
    {
        testcase("Manifest authority markers");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);

        // SigningPubKey and TxnSignature are both present and empty.
        BEAST_EXPECT(hasManifestAuthorityMarkers(*envelope(env, good, master.id())));

        // TxnSignature is not empty.
        BEAST_EXPECT(
            !hasManifestAuthorityMarkers(*envelope(env, good, master.id(), [](STObject& obj) {
                obj.setFieldVL(sfTxnSignature, Blob{0x00});
            })));

        // SigningPubKey is not empty.
        BEAST_EXPECT(
            !hasManifestAuthorityMarkers(*envelope(env, good, master.id(), [&](STObject& obj) {
                obj.setFieldVL(sfSigningPubKey, master.pk().slice());
            })));

        // Another transaction type.
        auto const jt = env.jt(noop(master));
        if (!BEAST_EXPECT(jt.stx))
            return;
        BEAST_EXPECT(!hasManifestAuthorityMarkers(*jt.stx));

        // TxnSignature is absent.
        BEAST_EXPECT(!hasManifestAuthorityMarkers(*envelope(
            env, good, master.id(), [](STObject& obj) { obj.makeFieldAbsent(sfTxnSignature); })));
    }

    void
    testVerdictAcrossActivation(FeatureBitset features)
    {
        testcase("verdict before activation is not cached");
        using namespace jtx;

        Env env{*this, makeConfig(), features - featureOnChainManifests};

        auto const master = Account("master", KeyType::Ed25519);
        auto const ephemeral = Account("ephemeral", KeyType::Ed25519);
        env.fund(XRP(1000), master);
        env.close();

        auto const tx = envelope(env, makeManifest(master, ephemeral, 1), master.id());
        auto const id = tx->getTransactionID();
        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const validity = [&] {
            return checkValidity(router, *tx, env.current()->rules(), networkID).first;
        };

        // Before activation the envelope has no authority, so every check
        // refuses it. None of them may leave a verdict against its ID.
        BEAST_EXPECT(validity() == Validity::SigBad);
        BEAST_EXPECT(submit(env, tx)[jss::error] == "invalidTransaction");

        std::string reason;
        auto transaction = std::make_shared<Transaction>(tx, reason, env.app());
        env.app().getOPs().processTransaction(transaction, false, true, NetworkOPs::FailHard::No);
        BEAST_EXPECT(transaction->getStatus() == TransStatus::INVALID);
        BEAST_EXPECT(!any(router.getFlags(id) & HashRouterFlags::BAD));

        // A non-canonical SetManifest can never verify, so it takes the
        // ordinary path before activation: its bad verdict is cached.
        auto const junk =
            envelope(env, makeManifest(master, ephemeral, 1), master.id(), [](STObject& obj) {
                obj.setFieldU32(sfSourceTag, 1);
            });
        BEAST_EXPECT(!isSetManifestBeforeActivation(*junk, env.current()->rules(), networkID));
        BEAST_EXPECT(
            checkValidity(router, *junk, env.current()->rules(), networkID).first ==
            Validity::SigBad);
        auto junkTransaction = std::make_shared<Transaction>(junk, reason, env.app());
        env.app().getOPs().processTransaction(
            junkTransaction, false, true, NetworkOPs::FailHard::No);
        BEAST_EXPECT(junkTransaction->getStatus() == TransStatus::INVALID);
        BEAST_EXPECT(any(router.getFlags(junk->getTransactionID()) & HashRouterFlags::BAD));
        BEAST_EXPECT(isSetManifestBeforeActivation(*tx, env.current()->rules(), networkID));

        env.enableFeature(featureOnChainManifests);
        env.close();

        // The same transaction ID verifies and applies once the amendment is
        // enabled.
        BEAST_EXPECT(validity() == Validity::Valid);
        BEAST_EXPECT(engineResult(submit(env, tx)) == "tesSUCCESS");
        env.close();
        BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
    }

    /**
     * Funds the account of `masterKey`, which pays for its manifest.
     *
     * No key signs for the account of a uov master key's reference, so the
     * account is funded by a payment and set no flags.
     */
    static jtx::Account
    fundMasterAccount(jtx::Env& env, PublicKey const& masterKey, std::string const& name)
    {
        jtx::Account const account{name, calcAccountID(masterKey)};
        env.fund(jtx::XRP(1000), jtx::noripple(account));
        env.close();
        return account;
    }

    void
    testUOVSubmission(FeatureBitset features)
    {
        testcase("uov keys stored by their references");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = randomUOVValidatorKey();
        auto const signing = randomUOVValidatorKey();
        auto const manifest = uovMasterManifest(master, signing, 1);

        // The account of the reference pays. Until a payment creates it, the
        // envelope cannot apply.
        jtx::Account const unfunded{"uov master", calcAccountID(master.reference)};
        BEAST_EXPECT(applyDirect(env, envelope(env, manifest, unfunded.id())) == terNO_ACCOUNT);

        auto const account = fundMasterAccount(env, master.reference, "uov master");
        auto const balance = [&] { return env.le(account)->getFieldAmount(sfBalance).xrp(); };
        auto const before = balance();

        // The fee follows the size of the serialized sfManifest, which holds
        // both key forms.
        SerialIter mit{makeSlice(manifest)};
        STObject const manifestObject{mit, sfManifest};
        auto const bytes =
            static_cast<std::int64_t>(manifestObject.getSerializer().getDataLength());
        auto const base = env.current()->fees().base;
        auto const fee = canonicalSetManifestFee(base, manifestObject);
        BEAST_EXPECT(bytes > 2 * 46'593);
        BEAST_EXPECT(fee == XRPAmount{base.drops() * (100 + (10 * bytes))});

        BEAST_EXPECT(engineResult(submit(env, manifest)) == "tesSUCCESS");
        env.close();
        BEAST_EXPECT(balance() == before - *fee);

        // Both copies are keyed by the 33 byte references and hold the key
        // forms, so either copy rebuilds the manifest both keys signed.
        auto const byMaster = env.le(keylet::manifest(master.reference));
        auto const bySigning = env.le(keylet::manifest(signing.reference));
        if (!BEAST_EXPECT(byMaster && bySigning))
            return;
        BEAST_EXPECT(byMaster->getFieldVL(sfPublicKey) == master.keyForm);
        BEAST_EXPECT(bySigning->getFieldVL(sfSigningPubKey) == signing.keyForm);
        BEAST_EXPECT(
            byMaster->getFieldH256(sfManifestID) == keylet::manifest(signing.reference).key);
        BEAST_EXPECT(
            bySigning->getFieldH256(sfManifestID) == keylet::manifest(master.reference).key);
        BEAST_EXPECT(
            env.le(account)->getFieldH256(sfManifestID) == keylet::manifest(master.reference).key);

        auto const rebuilt = manifestFromLedgerEntry(*bySigning, env.journal);
        if (!BEAST_EXPECT(rebuilt))
            return;
        BEAST_EXPECT(rebuilt->masterKey == master.reference);
        BEAST_EXPECT(rebuilt->signingKey == signing.reference);
        BEAST_EXPECT(rebuilt->verify());

        // The transition step: a classical master key over a uov signing key.
        auto const classical = randomKeyPair(KeyType::Ed25519);
        auto const next = randomUOVValidatorKey();
        std::ignore = fundMasterAccount(env, classical.first, "classical master");
        BEAST_EXPECT(
            engineResult(submit(env, uovValidatorManifest(classical, next, 1))) == "tesSUCCESS");
        env.close();
        auto const byNext = env.le(keylet::manifest(next.reference));
        if (!BEAST_EXPECT(byNext))
            return;
        BEAST_EXPECT(makeSlice(byNext->getFieldVL(sfPublicKey)) == classical.first.slice());

        // A uov master key over a classical signing key protects nothing.
        auto const other = randomUOVValidatorKey();
        auto const otherAccount = fundMasterAccount(env, other.reference, "uov over classical");
        auto const overClassical = uovMasterManifest(other, randomKeyPair(KeyType::Secp256k1), 1);
        BEAST_EXPECT(
            applyDirect(env, envelope(env, overClassical, otherAccount.id())) == temMALFORMED);
    }

    void
    testUOVRotation(FeatureBitset features)
    {
        testcase("uov rotation and revocation");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const master = randomUOVValidatorKey();
        auto const first = randomUOVValidatorKey();
        auto const second = randomUOVValidatorKey();
        std::ignore = fundMasterAccount(env, master.reference, "uov master");

        BEAST_EXPECT(
            engineResult(submit(env, uovMasterManifest(master, first, 1))) == "tesSUCCESS");
        env.close();

        // A rotation erases the copy at the old signing reference.
        BEAST_EXPECT(
            engineResult(submit(env, uovMasterManifest(master, second, 2))) == "tesSUCCESS");
        env.close();
        BEAST_EXPECT(!env.le(keylet::manifest(first.reference)));
        BEAST_EXPECT(env.le(keylet::manifest(second.reference)));
        auto const byMaster = env.le(keylet::manifest(master.reference));
        if (!BEAST_EXPECT(byMaster))
            return;
        BEAST_EXPECT(byMaster->getFieldU32(sfSequence) == 2);

        // A revocation keeps only the master copy, with no signing key.
        BEAST_EXPECT(engineResult(submit(env, uovMasterRevocation(master))) == "tesSUCCESS");
        env.close();
        BEAST_EXPECT(!env.le(keylet::manifest(second.reference)));
        auto const revoked = env.le(keylet::manifest(master.reference));
        if (!BEAST_EXPECT(revoked))
            return;
        BEAST_EXPECT(revoked->getFieldU32(sfSequence) == std::numeric_limits<std::uint32_t>::max());
        BEAST_EXPECT(!revoked->isFieldPresent(sfSigningPubKey));
        BEAST_EXPECT(!revoked->isFieldPresent(sfManifestID));
        BEAST_EXPECT(
            engineResult(submit(env, uovMasterManifest(master, first, 3))) ==
            "tefREVOKED_MANIFEST");
    }

    void
    testUOVKeyInUse(FeatureBitset features)
    {
        testcase("uov references already in use");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const first = randomUOVValidatorKey();
        auto const second = randomUOVValidatorKey();
        auto const signing = randomUOVValidatorKey();
        std::ignore = fundMasterAccount(env, first.reference, "first");
        std::ignore = fundMasterAccount(env, second.reference, "second");

        BEAST_EXPECT(
            engineResult(submit(env, uovMasterManifest(first, signing, 1))) == "tesSUCCESS");
        env.close();

        // Another master key names the same signing reference.
        BEAST_EXPECT(
            engineResult(submit(env, uovMasterManifest(second, signing, 1))) ==
            "tefMANIFEST_KEY_IN_USE");

        // A newer manifest of the same master key keeps its signing reference.
        BEAST_EXPECT(
            engineResult(submit(env, uovMasterManifest(first, signing, 2))) ==
            "tefMANIFEST_KEY_IN_USE");

        // A master reference already held as another account's signing key.
        auto const classical = randomKeyPair(KeyType::Ed25519);
        auto const claimed = randomUOVValidatorKey();
        std::ignore = fundMasterAccount(env, classical.first, "classical");
        std::ignore = fundMasterAccount(env, claimed.reference, "claimed");
        BEAST_EXPECT(
            engineResult(submit(env, uovValidatorManifest(classical, claimed, 1))) == "tesSUCCESS");
        env.close();
        BEAST_EXPECT(
            engineResult(submit(env, uovMasterManifest(claimed, randomUOVValidatorKey(), 1))) ==
            "tefMANIFEST_KEY_IN_USE");
    }

    void
    testUOVAmendments(FeatureBitset features)
    {
        testcase("uov keys need QuantumUOV and OnChainManifests");
        using namespace jtx;

        auto const master = randomUOVValidatorKey();
        auto const signing = randomUOVValidatorKey();
        auto const manifest = uovMasterManifest(master, signing, 1);

        // OnChainManifests without QuantumUOV: a uov key form is a key of
        // unknown type. The verdict is not kept, so the same transaction ID
        // verifies once QuantumUOV is enabled.
        {
            Env env{*this, makeConfig(), features - featureQuantumUOV};
            auto const account = fundMasterAccount(env, master.reference, "uov master");
            auto const tx = envelope(env, manifest, account.id());
            auto& router = env.app().getHashRouter();
            auto const networkID = env.app().getNetworkIDService().getNetworkID();

            BEAST_EXPECT(isSetManifestBeforeActivation(*tx, env.current()->rules(), networkID));
            BEAST_EXPECT(
                checkValidity(router, *tx, env.current()->rules(), networkID).first ==
                Validity::SigBad);
            BEAST_EXPECT(applyDirect(env, tx) == temDISABLED);

            std::string reason;
            auto transaction = std::make_shared<Transaction>(tx, reason, env.app());
            env.app().getOPs().processTransaction(
                transaction, false, true, NetworkOPs::FailHard::No);
            BEAST_EXPECT(!any(router.getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));

            env.enableFeature(featureQuantumUOV);
            env.close();

            BEAST_EXPECT(!isSetManifestBeforeActivation(*tx, env.current()->rules(), networkID));
            BEAST_EXPECT(
                checkValidity(router, *tx, env.current()->rules(), networkID).first ==
                Validity::Valid);
            BEAST_EXPECT(engineResult(submit(env, tx)) == "tesSUCCESS");
            env.close();
            BEAST_EXPECT(env.le(keylet::manifest(signing.reference)));
        }

        // QuantumUOV without OnChainManifests: no manifest is stored.
        {
            Env env{*this, makeConfig(), features - featureOnChainManifests};
            auto const account = fundMasterAccount(env, master.reference, "uov master");
            BEAST_EXPECT(submit(env, manifest)[jss::error].asString() == "notEnabled");
            BEAST_EXPECT(applyDirect(env, envelope(env, manifest, account.id())) == temDISABLED);
            BEAST_EXPECT(!env.le(keylet::manifest(master.reference)));
        }

        // OnChainManifests without QuantumUOV, by the keys of the manifest:
        // only a uov key form makes a manifest wait for QuantumUOV.
        {
            Env env{*this, makeConfig(), features - featureQuantumUOV};
            auto& router = env.app().getHashRouter();
            auto const networkID = env.app().getNetworkIDService().getNetworkID();

            // Classical keys: the manifest is stored.
            Account const classicalMaster{"classical master", KeyType::Ed25519};
            Account const ephemeral{"ephemeral", KeyType::Ed25519};
            env.fund(XRP(1000), classicalMaster);
            env.close();
            auto const classicalTx =
                envelope(env, makeManifest(classicalMaster, ephemeral, 1), classicalMaster.id());
            BEAST_EXPECT(
                !isSetManifestBeforeActivation(*classicalTx, env.current()->rules(), networkID));
            {
                auto const [validity, reason] =
                    checkValidity(router, *classicalTx, env.current()->rules(), networkID);
                BEAST_EXPECTS(validity == Validity::Valid, reason);
            }
            expectEngineResult(submit(env, classicalTx), "tesSUCCESS");
            env.close();
            auto const stored = env.le(keylet::manifest(classicalMaster.pk()));
            if (!BEAST_EXPECT(stored))
                return;
            BEAST_EXPECTS(
                stored->getFieldU32(sfSequence) == 1,
                std::to_string(stored->getFieldU32(sfSequence)));

            // A classical master key over a uov signing key: refused, and the
            // verdict is not kept.
            auto const uovSigned = randomKeyPair(KeyType::Ed25519);
            auto const uovSignedAccount =
                fundMasterAccount(env, uovSigned.first, "master of a uov key");
            auto const uovTx =
                envelope(env, uovValidatorManifest(uovSigned, signing, 1), uovSignedAccount.id());
            BEAST_EXPECT(isSetManifestBeforeActivation(*uovTx, env.current()->rules(), networkID));
            {
                auto const [validity, reason] =
                    checkValidity(router, *uovTx, env.current()->rules(), networkID);
                BEAST_EXPECTS(validity == Validity::SigBad, reason);
                BEAST_EXPECTS(
                    reason == "An amendment this SetManifest needs is not enabled.", reason);
            }
            {
                auto const ter = applyDirect(env, uovTx);
                BEAST_EXPECTS(ter == temDISABLED, transToken(ter));
            }

            std::string reason;
            auto transaction = std::make_shared<Transaction>(uovTx, reason, env.app());
            env.app().getOPs().processTransaction(
                transaction, false, true, NetworkOPs::FailHard::No);
            BEAST_EXPECT(transaction->getStatus() == TransStatus::INVALID);
            BEAST_EXPECT(!any(router.getFlags(uovTx->getTransactionID()) & HashRouterFlags::BAD));
            BEAST_EXPECT(!env.le(keylet::manifest(uovSigned.first)));
            BEAST_EXPECT(!env.le(keylet::manifest(signing.reference)));

            // A revocation of a classical master key names no signing key.
            auto const revocation = envelope(
                env,
                makeManifest(classicalMaster, ephemeral, std::numeric_limits<std::uint32_t>::max()),
                classicalMaster.id());
            BEAST_EXPECT(
                !isSetManifestBeforeActivation(*revocation, env.current()->rules(), networkID));
            {
                auto const ter = applyDirect(env, revocation);
                BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
            }
        }
    }

public:
    void
    run() override
    {
        using namespace test::jtx;
        auto const sa = testableAmendments();
        testSubmission(sa);
        testUpdate(sa);
        testRevocation(sa);
        testRetrieval(sa);
        testSigningKeyRetrieval(sa);
        testMalformed(sa);
        testAccountDelete(sa);
        testRefusedCarriers(sa);
        testEnvelopeRejections(sa);
        testCanonicalFee(sa);
        testCorruptLedger(sa);
        testRawRetrieval(sa);
        testDisabled(sa);
        testLegacyNetwork(sa);
        testBatchInnerDisabled(sa);
        testAccountDeleteDisabled(sa);
        testSubmitParameters(sa);
        testIngressFeeMiss(sa);
        testRoundStartLoad(sa);
        testPublishNewer(sa);
        testPublishNotOptedIn(sa);
        testPublishCannotPay(sa);
        testValidationResolvesSigningKey(sa);
        testPeerRelayBeforeActivation(sa);
        testPeerRelayFeeMiss(sa);
        testDomain(sa);
        testRevocationFirst(sa);
        testSigningKeyProbeLimit(sa);
        testZeroBaseFee(sa);
        testLedgerReaderEdges(sa);
        testLedgerCopyUnderOtherMaster(sa);
        testAuthorityMarkers(sa);
        testVerdictAcrossActivation(sa);
        testUOVSubmission(sa);
        testUOVRotation(sa);
        testUOVKeyInUse(sa);
        testUOVAmendments(sa);
    }
};

BEAST_DEFINE_TESTSUITE(SetManifest, app, xrpl);

}  // namespace xrpl::test
