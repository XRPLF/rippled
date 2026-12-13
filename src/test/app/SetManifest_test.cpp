#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/manifest.h>
#include <test/jtx/pay.h>
#include <test/jtx/proposal.h>
#include <test/jtx/ter.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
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
     * Builds a manifest signed by `master` nominating `ephemeral`.
     *
     * A sequence of UINT32_MAX makes it a revocation, which by definition
     * names no signing key and carries no ephemeral signature.
     */
    static std::string
    makeManifest(jtx::Account const& master, jtx::Account const& ephemeral, std::uint32_t seq)
    {
        STObject st(sfGeneric);
        st[sfSequence] = seq;
        st[sfPublicKey] = master.pk();

        if (seq != std::numeric_limits<std::uint32_t>::max())
        {
            st[sfSigningPubKey] = ephemeral.pk();
            sign(st, HashPrefix::Manifest, *publicKeyType(ephemeral.pk()), ephemeral.sk());
        }

        sign(st, HashPrefix::Manifest, *publicKeyType(master.pk()), master.sk(), sfMasterSignature);

        Serializer s;
        st.add(s);
        return std::string(static_cast<char const*>(s.data()), s.size());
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

    /**
     * A well formed STObject that is not a well formed manifest.
     *
     * The manifest format requires sfPublicKey and sfMasterSignature, so this
     * parses as an object and then fails applyTemplate.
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
        TER ret = tesSUCCESS;
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
            if (prepare)
                prepare(view);
            ret = xrpl::apply(env.app(), view, *tx, TapNone, j).ter;
            return false;  // discard, corrupt or otherwise
        });
        return ret;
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

        // sfManifest parses as an object but not as a manifest.
        BEAST_EXPECT(
            applyDirect(env, envelope(env, makeUnparseableManifest(), master.id())) ==
            temMALFORMED);

        // A manifest whose signatures do not check out. checkValidity() would
        // stop this before preflight, so only a direct apply reaches the
        // transactor's own verify() call.
        {
            auto bad = good;
            bad[bad.size() - 1] ^= 0xFF;
            BEAST_EXPECT(applyDirect(env, envelope(env, bad, master.id())) == temMALFORMED);
        }

        // The envelope's account must be the manifest's master key.
        BEAST_EXPECT(applyDirect(env, envelope(env, good, other.id())) == temMALFORMED);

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
            BEAST_EXPECTS(applyDirect(env, variant) == expected, name);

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

        // The builder prices against the voted base fee of the open ledger.
        auto const build = [&](Env& env) -> std::shared_ptr<STTx const> {
            auto const hex = makeSetManifestTx(
                makeSlice(manifest),
                env.app().getNetworkIDService().getNetworkID(),
                *env.current(),
                env.app().getJournal("SetManifest_test"));
            if (!BEAST_EXPECT(hex))
                return nullptr;
            auto const bytes = strUnHex(*hex);
            if (!BEAST_EXPECT(bytes))
                return nullptr;
            SerialIter txIter{makeSlice(*bytes)};
            return std::make_shared<STTx const>(std::ref(txIter));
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

            // A zero base would make the transaction free, so there is no
            // canonical Fee for it at all.
            BEAST_EXPECT(!canonicalSetManifestFee(XRPAmount{0}, manifestOf(*ordinaryTx)));
        }

        // A different fee setting maps the same manifest to exactly one
        // different txid.
        Env expensive{*this, makeConfig(100'000), features};
        auto const expensiveTx = build(expensive);
        if (!expensiveTx)
            return;
        BEAST_EXPECT(
            (*expensiveTx)[sfFee].xrp().drops() == 100'000 * units(manifestOf(*expensiveTx)));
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
        env.fund(XRP(1000), master);
        env.close();

        BEAST_EXPECT(engineResult(submit(env, makeManifest(master, eph1, 1))) == "tesSUCCESS");
        env.close();

        auto const update = envelope(env, makeManifest(master, eph2, 2), master.id());

        // sfManifestID on the account root points at nothing.
        BEAST_EXPECT(applyDirect(env, update, [&](OpenView& view) {
                         rawErase(view, keylet::manifest(master.pk()));
                     }) == tefBAD_LEDGER);

        // The master copy survives but the ephemeral copy it points at is
        // gone.
        BEAST_EXPECT(applyDirect(env, update, [&](OpenView& view) {
                         rawErase(view, keylet::manifest(eph1.pk()));
                     }) == tefBAD_LEDGER);

        // The reverse: the account root has forgotten its manifest, so the
        // erase pass is skipped and the keylet is found occupied.
        BEAST_EXPECT(applyDirect(env, update, [&](OpenView& view) {
                         auto replacement = rawCopy(view.read(keylet::account(master.id())));
                         replacement->makeFieldAbsent(sfManifestID);
                         view.rawReplace(replacement);
                     }) == tefBAD_LEDGER);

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

    // A SetManifest whose manifest has an ML-DSA-65 master or signing key is a bad signature at
    // checkValidity, before any manifest signature check, with and without QuantumMLDSA65.
    void
    testMLDSA65Keys(FeatureBitset features)
    {
        using namespace jtx;
        using KeyPair = std::pair<PublicKey, SecretKey>;

        auto const makeManifest = [](KeyPair const& master, KeyPair const& signing) {
            STObject st(sfGeneric);
            st[sfSequence] = 1;
            st[sfPublicKey] = master.first;
            st[sfSigningPubKey] = signing.first;
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            sign(st, HashPrefix::Manifest, *publicKeyType(signing.first), signing.second);
            sign(
                st,
                HashPrefix::Manifest,
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                *publicKeyType(master.first),
                master.second,
                sfMasterSignature);
            Serializer s;
            st.add(s);
            return std::string(static_cast<char const*>(s.data()), s.size());
        };

        struct Case
        {
            char const* what;
            FeatureBitset features;
            KeyType master;
            KeyType signing;
        };
        for (auto const& c : {
                 Case{
                     .what = "signing key",
                     .features = features,
                     .master = KeyType::Secp256k1,
                     .signing = KeyType::MLDSA65},
                 Case{
                     .what = "master key",
                     .features = features,
                     .master = KeyType::MLDSA65,
                     .signing = KeyType::Secp256k1},
                 Case{
                     .what = "signing key without QuantumMLDSA65",
                     .features = features - featureQuantumMLDSA65,
                     .master = KeyType::Secp256k1,
                     .signing = KeyType::MLDSA65},
             })
        {
            testcase << "ML-DSA-65 " << c.what;
            Env env{*this, makeConfig(), c.features};
            auto const master = randomKeyPair(c.master);
            auto const account = fundMasterAccount(env, master.first, "master");
            auto const tx =
                envelope(env, makeManifest(master, randomKeyPair(c.signing)), account.id());
            auto& router = env.app().getHashRouter();
            auto const networkID = env.app().getNetworkIDService().getNetworkID();

            BEAST_EXPECT(!isSetManifestBeforeActivation(*tx, env.current()->rules(), networkID));
            auto const [validity, reason] =
                checkValidity(router, *tx, env.current()->rules(), networkID);
            BEAST_EXPECTS(validity == Validity::SigBad, reason);
            BEAST_EXPECTS(applyDirect(env, tx) == temMALFORMED, transToken(applyDirect(env, tx)));

            std::string status;
            auto transaction = std::make_shared<Transaction>(tx, status, env.app());
            env.app().getOPs().processTransaction(
                transaction, false, true, NetworkOPs::FailHard::No);
            BEAST_EXPECT(transaction->getStatus() == TransStatus::INVALID);
            BEAST_EXPECTS(
                transaction->getResult() == temBAD_SIGNATURE, transToken(transaction->getResult()));
            BEAST_EXPECT(any(router.getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));

            env.close();
            BEAST_EXPECT(!env.le(keylet::manifest(master.first)));
        }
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
        testVerdictAcrossActivation(sa);
        testUOVSubmission(sa);
        testUOVRotation(sa);
        testUOVKeyInUse(sa);
        testUOVAmendments(sa);
        testMLDSA65Keys(sa);
    }
};

BEAST_DEFINE_TESTSUITE(SetManifest, app, xrpl);

}  // namespace xrpl::test
