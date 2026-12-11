#include <test/app/invariants/InvariantsBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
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
#include <test/jtx/manifest.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/proposal.h>
#include <test/jtx/publickeyset.h>
#include <test/jtx/seq.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/overlay/CapturePeer.h>
#include <test/overlay/ValidatorTrust.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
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
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <source_location>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

// Tests the OnChainManifests amendment: the SetManifest transactor, the
// submit RPC path that builds its transaction, and reading manifests back out
// of the ledger into the manifest cache.
class SetManifest_test : public beast::unit_test::Suite
{
    // The suite runs on a network whose ID is above 1024, so each envelope
    // carries sfNetworkID. testLegacyNetwork covers the other form.
    static std::unique_ptr<Config>
    makeConfig(std::int64_t fee = 10)
    {
        return jtx::envconfig([fee](std::unique_ptr<Config> cfg) {
            cfg = jtx::networkID(std::move(cfg), jtx::kManifestTestNetworkID);
            cfg->fees.referenceFee = XRPAmount{fee};
            return cfg;
        });
    }

    // Submits a manifest through the submit RPC.
    //
    // The transaction is unsigned -- authority comes from the manifest's own
    // master and ephemeral signatures -- so it cannot be submitted through
    // env() the way a signed transaction can.
    static json::Value
    submit(jtx::Env& env, std::string const& manifest)
    {
        return jtx::submitManifest(env, manifest);
    }

    // Submits an already formed SetManifest transaction.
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

    static std::string
    keyText(PublicKey const& key)
    {
        return toBase58(TokenType::NodePublic, key);
    }

    static std::string
    keyText(std::optional<PublicKey> const& key)
    {
        return key ? keyText(*key) : std::string{"no key"};
    }

    static std::string
    sequenceText(std::optional<std::uint32_t> const& sequence)
    {
        return sequence ? std::to_string(*sequence) : std::string{"no sequence"};
    }

    // The number of times that `text` holds `part`.
    static std::size_t
    occurrences(std::string const& text, std::string const& part)
    {
        std::size_t found = 0;
        for (auto at = text.find(part); at != std::string::npos;
             at = text.find(part, at + part.size()))
            ++found;
        return found;
    }

    // More than the metadata of a SetManifest whose manifest has two uov
    // keys. That of a publication has 1,172 bytes, that of a rotation 2,035
    // and that of a revocation 1,388.
    static constexpr std::size_t kUovMetadataBytes = 2'500;

    // Checks the metadata of the transaction of `result` in the last closed
    // ledger: it names MasterSignature, a field of each Manifest entry that
    // the transaction touched, it holds no key form, and it is smaller than
    // `maxBytes`.
    void
    expectMetadataWithMasterSignature(
        jtx::Env& env,
        json::Value const& result,
        std::size_t maxBytes = 2'000,
        std::source_location const location = std::source_location::current())
    {
        UInt256 id;
        if (!id.parseHex(result[jss::tx_json][jss::hash].asString()))
        {
            expect(false, result.toStyledString(), location.file_name(), location.line());
            return;
        }
        auto const meta = env.closed()->txRead(id).second;
        if (!meta)
        {
            expect(false, "no metadata", location.file_name(), location.line());
            return;
        }
        auto const text = to_string(meta->getJson(JsonOptions::Values::None));
        expect(text.contains("\"MasterSignature\""), text, location.file_name(), location.line());
        for (std::string const name : {"MasterKeyForm", "SigningKeyForm"})
        {
            expect(
                !text.contains('"' + name + '"'),
                name + " in metadata",
                location.file_name(),
                location.line());
        }
        Serializer s;
        meta->add(s);
        expect(
            s.size() < maxBytes, std::to_string(s.size()), location.file_name(), location.line());
    }

    // The manifest object that `tx` carries.
    static STObject const&
    manifestOf(STTx const& tx)
    {
        return tx.peekAtField(sfManifest).downcast<STObject>();
    }

    // Checks that `sle` holds sfMasterSignature, sfSignature and sfDomain as
    // the serialized `manifest` does: the same value, or absent in both.
    void
    expectSignedFields(
        SLE const& sle,
        std::string const& manifest,
        std::source_location const location = std::source_location::current())
    {
        SerialIter sit{makeSlice(manifest)};
        STObject const fields{sit, sfGeneric};
        auto const text = [](std::optional<Slice> const& value) {
            return value ? strHex(*value) : std::string{"absent"};
        };
        expect(
            sle.at(sfMasterSignature) == fields.at(sfMasterSignature),
            "MasterSignature: " + strHex(sle.at(sfMasterSignature)),
            location.file_name(),
            location.line());
        expect(
            sle.at(~sfSignature) == fields.at(~sfSignature),
            "Signature: " + text(sle.at(~sfSignature)),
            location.file_name(),
            location.line());
        expect(
            sle.at(~sfDomain) == fields.at(~sfDomain),
            "Domain: " + text(sle.at(~sfDomain)),
            location.file_name(),
            location.line());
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

    // An object with sfSequence only. The canonical-shape check cannot read
    // sfPublicKey.
    static std::string
    makeManifestWithoutPublicKey()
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

    // The sfSequence of `account` in the open ledger of `env`, or 0 when
    // that ledger has no such account. A SetManifest envelope carries it.
    static std::uint32_t
    accountSequence(jtx::Env& env, AccountID const& account)
    {
        auto const sle = env.current()->read(keylet::account(account));
        return sle ? sle->at(sfSequence) : 0;
    }

    // The envelope Submit would build for `manifest`, optionally tweaked.
    //
    // The manifest parameter of submit refuses any manifest that does not
    // parse or verify, and checkValidity() rejects any envelope whose
    // signatures do not check out, so several of the transactor's own rejections cannot be provoked
    // through the submit RPC at all. Building the envelope here and applying
    // it straight to the open view reaches them.
    //
    // For a network ID above 1024 only: it always sets sfNetworkID.
    static std::shared_ptr<STTx const>
    envelope(
        jtx::Env& env,
        std::string const& manifest,
        AccountID const& account,
        std::function<void(STObject&)> const& tweak = {})
    {
        auto const build = [&](XRPAmount fee) {
            return std::make_shared<STTx const>(ttMANIFEST_SET, [&](STObject& obj) {
                obj.setAccountID(sfAccount, account);
                obj.setFieldU32(sfSequence, accountSequence(env, account));
                obj.setFieldU32(sfNetworkID, env.app().getNetworkIDService().getNetworkID());
                obj.setFieldAmount(sfFee, fee);
                obj.setFieldVL(sfSigningPubKey, Blob{});
                obj.setFieldVL(sfTxnSignature, Blob{});

                SerialIter mit{makeSlice(manifest)};
                obj.peekFieldObject(sfManifest).set(mit);

                if (tweak)
                    tweak(obj);
            });
        };

        // The canonical Fee makeSetManifestTx() uses for the open ledger.
        SerialIter mit{makeSlice(manifest)};
        STObject const manifestObject{mit, sfManifest};
        return build(canonicalSetManifestFee(env.current()->fees().base, manifestObject)
                         .value_or(XRPAmount{0}));
    }

    // A mutable copy of a ledger object, suitable for the RawView interface.
    //
    // Round-tripped through the wire format rather than copy constructed.
    // applyTemplate() rejects an object carrying a present soeDEFAULT field
    // that holds its default value, and that is exactly what reading one out
    // of a view hands back: an AccountRoot arrives with sfMintedNFTokens
    // present and zero. Serializing omits those fields and deserializing
    // adds them back.
    static std::shared_ptr<SLE>
    rawCopy(std::shared_ptr<SLE const> const& sle)
    {
        Serializer s;
        sle->add(s);
        SerialIter sit{s.slice()};
        return std::make_shared<SLE>(sit, sle->key());
    }

    // Removes a ledger object from a view, if present.
    //
    // OpenView exposes only the RawView interface, so the entry has to be
    // copied off the read side before it can be handed back to rawErase.
    static void
    rawErase(OpenView& view, Keylet const& kl)
    {
        if (auto const sle = view.read(kl))
            view.rawErase(rawCopy(sle));
    }

    // Applies `tx` to a throwaway copy of the open ledger and reports the TER.
    //
    // `prepare` runs against the same view first, so a test can corrupt state
    // that no ordinary transaction could produce. Nothing is retained.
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

    // What applyClosed gives: the result, and the balance of the account of
    // the transaction in the view that the transaction was applied to.
    struct ClosedApply
    {
        TER ter;
        bool applied;
        XRPAmount balance;
    };

    // Applies `tx` to a closed view that follows the last closed ledger, as a
    // server does when it builds a ledger from a transaction set. Nothing is
    // kept.
    static ClosedApply
    applyClosed(jtx::Env& env, STTx const& tx)
    {
        auto const next = std::make_shared<Ledger>(
            *env.app().getLedgerMaster().getClosedLedger(), env.app().getTimeKeeper().closeTime());
        OpenView view{next.get()};
        auto const result = xrpl::apply(env.app(), view, tx, TapNone, env.journal);
        auto const root = view.read(keylet::account(tx[sfAccount]));
        return {
            .ter = result.ter,
            .applied = result.applied,
            .balance = root ? root->at(sfBalance).xrp() : XRPAmount{0},
        };
    }

    // The transaction that the server builds for `manifest` on the open
    // ledger of `env`, or null when the server builds none.
    static std::shared_ptr<STTx const>
    canonicalTx(jtx::Env& env, std::string const& manifest)
    {
        auto const parsed = deserializeManifest(manifest);
        if (!parsed || !parsed->verify())
            return nullptr;
        auto tx = makeSetManifestTx(
            *parsed,
            env.app().getNetworkIDService().getNetworkID(),
            accountSequence(env, calcAccountID(parsed->masterKey)),
            env.current()->fees().base);
        if (!tx)
            return nullptr;
        return std::make_shared<STTx const>(std::move(*tx));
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

    // A closed ledger that follows the last closed ledger of `env` and holds
    // `sle`, which no transaction wrote. A ledger that peers supply can hold
    // such an entry.
    static std::shared_ptr<Ledger>
    nextLedgerWith(jtx::Env& env, std::shared_ptr<SLE> const& sle)
    {
        auto next = std::make_shared<Ledger>(
            *env.app().getLedgerMaster().getClosedLedger(), env.app().getTimeKeeper().closeTime());
        next->rawInsert(sle);
        next->updateSkipList();
        next->stateMap().flushDirty(NodeObjectType::AccountNode);
        next->txMap().flushDirty(NodeObjectType::TransactionNode);
        next->unshare();
        if (!next->setAccepted(next->header().closeTime, next->header().closeTimeResolution, true))
            Throw<std::runtime_error>("nextLedgerWith: the ledger is not accepted");
        return next;
    }

    // A copy of the serialized `manifest`, as SetManifest writes it at `key`
    // for the account of `master`. `partner` is the key of the other copy.
    static std::shared_ptr<SLE>
    manifestCopy(
        Keylet const& key,
        jtx::Account const& master,
        std::string const& manifest,
        std::optional<UInt256> const& partner)
    {
        SerialIter sit{makeSlice(manifest)};
        STObject const fields{sit, sfGeneric};
        auto sle = std::make_shared<SLE>(key);
        sle->setAccountID(sfAccount, master.id());
        sle->at(sfPublicKey) = fields.at(sfPublicKey);
        sle->at(~sfSigningPubKey) = fields.at(~sfSigningPubKey);
        sle->at(sfSequence) = fields.at(sfSequence);
        sle->at(~sfDomain) = fields.at(~sfDomain);
        sle->at(sfMasterSignature) = fields.at(sfMasterSignature);
        sle->at(~sfSignature) = fields.at(~sfSignature);
        if (partner)
            sle->setFieldH256(sfManifestID, *partner);
        sle->setFieldU64(sfOwnerNode, 0);
        return sle;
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
        testcase("Submission");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const seqBefore = env.seq(master);

        auto const manifest = makeManifest(master, ephemeral, 1);
        auto const result = submit(env, manifest);
        expectEngineResult(result, "tesSUCCESS");
        BEAST_EXPECTS(result[jss::tx_json][jss::NetworkID] == 21337, result.toStyledString());
        env.close();
        expectMetadataWithMasterSignature(env, result);

        // 10 * (100 + 10 * 208)
        env.require(Balance(master, XRP(1000) - drops(21'800)));

        // A manifest is written twice so it can be found from either key, and
        // each copy points at the other.
        auto const byMaster = env.le(keylet::manifest(master.pk()));
        auto const byEphemeral = env.le(keylet::manifest(ephemeral.pk()));
        if (!BEAST_EXPECT(byMaster))
            return;
        if (!BEAST_EXPECT(byEphemeral))
            return;

        // Only a uov key has a key form field.
        for (auto const& copy : {byMaster, byEphemeral})
        {
            BEAST_EXPECT(!copy->isFieldPresent(sfMasterKeyForm));
            BEAST_EXPECT(!copy->isFieldPresent(sfSigningKeyForm));
        }

        BEAST_EXPECTS(
            byMaster->getAccountID(sfAccount) == master.id(),
            to_string(byMaster->getAccountID(sfAccount)));
        BEAST_EXPECTS(
            byEphemeral->getAccountID(sfAccount) == master.id(),
            to_string(byEphemeral->getAccountID(sfAccount)));
        BEAST_EXPECTS(
            byMaster->getFieldU32(sfSequence) == 1,
            std::to_string(byMaster->getFieldU32(sfSequence)));
        BEAST_EXPECTS(
            byMaster->getFieldH256(sfManifestID) == keylet::manifest(ephemeral.pk()).key,
            to_string(byMaster->getFieldH256(sfManifestID)));
        BEAST_EXPECTS(
            byEphemeral->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key,
            to_string(byEphemeral->getFieldH256(sfManifestID)));

        // The copy at the signing key holds the same sequence and keys.
        BEAST_EXPECTS(
            byEphemeral->getFieldU32(sfSequence) == 1,
            std::to_string(byEphemeral->getFieldU32(sfSequence)));
        BEAST_EXPECTS(
            makeSlice(byEphemeral->getFieldVL(sfPublicKey)) == master.pk().slice(),
            strHex(byEphemeral->getFieldVL(sfPublicKey)));
        BEAST_EXPECTS(
            makeSlice(byEphemeral->getFieldVL(sfSigningPubKey)) == ephemeral.pk().slice(),
            strHex(byEphemeral->getFieldVL(sfSigningPubKey)));

        // Each copy holds the signatures of the manifest and no domain, so
        // any node that reads it can rebuild the bytes that the keys signed,
        // verify them and serve them.
        for (auto const& copy : {byMaster, byEphemeral})
        {
            expectSignedFields(*copy, manifest);
            BEAST_EXPECT(copy->isFieldPresent(sfSignature));
            BEAST_EXPECT(!copy->isFieldPresent(sfDomain));
        }
        {
            ManifestCache cache;
            auto const accepted =
                applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
            auto const raw = cache.getRawManifest(master.pk());
            BEAST_EXPECT(raw);
            if (!raw)
                return;
            BEAST_EXPECTS(raw->second == manifest, strHex(raw->second));
        }

        // Each copy holds one owner reserve of the account.
        BEAST_EXPECTS(env.ownerCount(master) == 2, std::to_string(env.ownerCount(master)));

        // The account root points at the master key's copy.
        auto const sleAcct = env.le(master);
        if (!BEAST_EXPECT(sleAcct))
            return;
        BEAST_EXPECTS(
            sleAcct->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key,
            to_string(sleAcct->getFieldH256(sfManifestID)));

        // The account sequence must be untouched: the account did not sign
        // the transaction, so consuming a sequence would let a third party
        // burn the validator's sequence numbers.
        BEAST_EXPECTS(env.seq(master) == seqBefore, std::to_string(env.seq(master)));
    }

    void
    testUpdate(FeatureBitset features)
    {
        testcase("Update and stale rejection");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const seqBefore = env.seq(master);

        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
        env.close();

        // Rotating the ephemeral key erases both old copies and writes two
        // new ones, so the two can never drift apart.
        {
            auto const result = submit(env, makeManifest(master, eph2, 2));
            expectEngineResult(result, "tesSUCCESS");
            env.close();
            expectMetadataWithMasterSignature(env, result);
        }

        BEAST_EXPECTS(env.seq(master) == seqBefore, std::to_string(env.seq(master)));
        BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
        if (!BEAST_EXPECT(env.le(keylet::manifest(eph2.pk()))))
            return;
        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 2, std::to_string(sle->getFieldU32(sfSequence)));
        }

        // The account root names the master copy, and each copy names the
        // other.
        if (auto const sle = env.le(master); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key,
                to_string(sle->getFieldH256(sfManifestID)));
        }
        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldH256(sfManifestID) == keylet::manifest(eph2.pk()).key,
                to_string(sle->getFieldH256(sfManifestID)));
        }
        if (auto const sle = env.le(keylet::manifest(eph2.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key,
                to_string(sle->getFieldH256(sfManifestID)));
        }

        // Replaying the manifest we just applied, and anything older, is
        // rejected on sequence. This is what prevents replay: the transaction
        // is unsigned, so nothing else would.
        expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "tefPAST_MANIFEST_SEQ");
        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tefPAST_MANIFEST_SEQ");
        BEAST_EXPECTS(env.seq(master) == seqBefore, std::to_string(env.seq(master)));

        // The refusals charged nothing and changed nothing: the account paid
        // for its two manifests of 208 bytes, 2 * 10 * (100 + 10 * 208).
        env.close();
        env.require(Balance(master, XRP(1000) - drops(2 * 21'800)));
        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 2, std::to_string(sle->getFieldU32(sfSequence)));
        }
        BEAST_EXPECT(env.le(keylet::manifest(eph2.pk())));
        BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
    }

    void
    testRevocation(FeatureBitset features)
    {
        testcase("Revocation");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
        env.close();

        {
            auto const result = submit(
                env, makeManifest(master, ephemeral, std::numeric_limits<std::uint32_t>::max()));
            expectEngineResult(result, "tesSUCCESS");
            env.close();
            expectMetadataWithMasterSignature(env, result);
        }

        // The first manifest has 208 bytes and the revocation has 107 bytes:
        // 10 * (100 + 10 * 208) and 10 * (100 + 10 * 107).
        env.require(Balance(master, XRP(1000) - drops(21'800) - drops(11'700)));

        // A revocation has no signing key, so only the master key's copy
        // exists and it points at nothing.
        auto const byMaster = env.le(keylet::manifest(master.pk()));
        if (!BEAST_EXPECT(byMaster))
            return;
        BEAST_EXPECT(!env.le(keylet::manifest(ephemeral.pk())));
        BEAST_EXPECT(!byMaster->isFieldPresent(sfManifestID));
        BEAST_EXPECT(!byMaster->isFieldPresent(sfSigningPubKey));
        BEAST_EXPECTS(
            byMaster->getFieldU32(sfSequence) == std::numeric_limits<std::uint32_t>::max(),
            std::to_string(byMaster->getFieldU32(sfSequence)));

        // Nothing supersedes a revocation.
        expectEngineResult(submit(env, makeManifest(master, ephemeral, 2)), "tefREVOKED_MANIFEST");

        // The refusal charged nothing and changed nothing.
        env.close();
        env.require(Balance(master, XRP(1000) - drops(21'800) - drops(11'700)));
        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 0xFFFFFFFF,
                std::to_string(sle->getFieldU32(sfSequence)));
        }
        BEAST_EXPECT(!env.le(keylet::manifest(ephemeral.pk())));
    }

    void
    testRetrieval(FeatureBitset features)
    {
        testcase("Retrieval into the manifest cache");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
        env.close();

        auto& cache = env.app().getValidatorManifests();

        // Nothing has fed the cache yet, so an unknown key maps to itself.
        BEAST_EXPECTS(
            cache.getMasterKey(eph1.pk()) == eph1.pk(), keyText(cache.getMasterKey(eph1.pk())));

        // Reading the ledger resolves both directions of the mapping. The
        // manifest is reconstructed from the ledger object and verified, so a
        // lossy round trip would fail here rather than be accepted.
        {
            auto const accepted =
                applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        BEAST_EXPECTS(
            cache.getMasterKey(eph1.pk()) == master.pk(), keyText(cache.getMasterKey(eph1.pk())));
        BEAST_EXPECTS(
            cache.getSigningKey(master.pk()) == eph1.pk(),
            keyText(cache.getSigningKey(master.pk())));
        BEAST_EXPECTS(
            cache.getSequence(master.pk()) == 1, sequenceText(cache.getSequence(master.pk())));

        // Applying the same ledger again is a no-op: the cache is already at
        // that sequence.
        {
            auto const accepted =
                applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }

        // A rotation on-ledger is picked up, and the superseded ephemeral key
        // stops resolving.
        expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "tesSUCCESS");
        env.close();

        {
            auto const accepted =
                applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        BEAST_EXPECTS(
            cache.getSigningKey(master.pk()) == eph2.pk(),
            keyText(cache.getSigningKey(master.pk())));
        BEAST_EXPECTS(
            cache.getMasterKey(eph1.pk()) == eph1.pk(), keyText(cache.getMasterKey(eph1.pk())));

        // applyLedger reads one entry for each key it is asked about, and no
        // other.
        {
            std::vector<uint256> keysRead;
            ManifestCache counted;
            auto const accepted = counted
                                      .applyLedger(
                                          [&](Keylet const& k) {
                                              keysRead.push_back(k.key);
                                              return env.closed()->read(k);
                                          },
                                          {master.pk()})
                                      .accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
            if (BEAST_EXPECTS(keysRead.size() == 1, std::to_string(keysRead.size())))
            {
                BEAST_EXPECTS(
                    keysRead[0] == keylet::manifest(master.pk()).key, to_string(keysRead[0]));
            }
        }

        // A revocation reaches the cache too, and is the one thing that must
        // never be lost: forgetting it would mean trusting the old key again.
        expectEngineResult(
            submit(env, makeManifest(master, eph2, std::numeric_limits<std::uint32_t>::max())),
            "tesSUCCESS");
        env.close();

        {
            auto const accepted =
                applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        BEAST_EXPECT(cache.revoked(master.pk()));

        // The signing key of the ledger copy of `listed` is the signing key of
        // the manifest that the cache holds for `held`, so the cache refuses
        // the copy. It verifies a refused copy one time.
        Account const listed{"listed", KeyType::Ed25519};
        Account const held{"held", KeyType::Ed25519};
        Account const shared{"shared", KeyType::Ed25519};
        env.fund(XRP(1000), listed);
        env.close();
        expectEngineResult(submit(env, makeManifest(listed, shared, 1)), "tesSUCCESS");
        env.close();
        {
            test::StreamSink sink{beast::Severity::Warning};
            ManifestCache refusing{beast::Journal{sink}};
            auto heldManifest = deserializeManifest(makeManifest(held, shared, 1));
            if (BEAST_EXPECT(heldManifest); !heldManifest.has_value())
                return;
            BEAST_EXPECT(
                refusing.applyManifest(
                    std::move(*heldManifest), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);

            for (int round = 0; round < 2; ++round)
            {
                auto const accepted =
                    applyLedgerManifests(refusing, *env.closed(), {listed.pk()}).accepted;
                BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
            }

            auto const text = sink.messages().str();
            std::string const refusal{"Ephemeral key already used as ephemeral key"};
            std::size_t refusals = 0;
            for (auto at = text.find(refusal); at != std::string::npos;
                 at = text.find(refusal, at + refusal.size()))
                ++refusals;
            BEAST_EXPECTS(refusals == 1, text);
        }

        // A cache that holds sequence 2 while the ledger holds sequence 1
        // names the key. A cache that holds the sequence of the ledger names
        // no key.
        for (std::uint32_t const heldSequence : {2u, 1u})
        {
            ManifestCache ahead;
            auto heldManifest = deserializeManifest(makeManifest(listed, shared, heldSequence));
            if (BEAST_EXPECT(heldManifest); !heldManifest.has_value())
                return;
            BEAST_EXPECT(
                ahead.applyManifest(
                    std::move(*heldManifest), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);

            auto const found = applyLedgerManifests(ahead, *env.closed(), {listed.pk()});
            BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            if (heldSequence == 2)
            {
                if (BEAST_EXPECTS(
                        found.heldNewer.size() == 1, std::to_string(found.heldNewer.size())))
                    BEAST_EXPECTS(found.heldNewer[0] == listed.pk(), keyText(found.heldNewer[0]));
            }
            else
            {
                BEAST_EXPECTS(found.heldNewer.empty(), std::to_string(found.heldNewer.size()));
            }
        }
    }

    void
    testSigningKeyRetrieval(FeatureBitset features)
    {
        testcase("Retrieval by ephemeral key");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        Account const stranger{"stranger", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
        env.close();

        auto& cache = env.app().getValidatorManifests();

        // The situation applyLedger() cannot serve: a validation arrives
        // signed by eph1 and the node holds no manifest naming it, so the
        // master key to probe for is exactly what is missing.
        BEAST_EXPECTS(
            cache.getMasterKey(eph1.pk()) == eph1.pk(), keyText(cache.getMasterKey(eph1.pk())));

        {
            auto const resolved =
                applyLedgerSigningKey(cache, env.app().getLedgerMaster(), eph1.pk());
            BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
        }
        BEAST_EXPECTS(
            cache.getMasterKey(eph1.pk()) == master.pk(), keyText(cache.getMasterKey(eph1.pk())));
        BEAST_EXPECTS(
            cache.getSigningKey(master.pk()) == eph1.pk(),
            keyText(cache.getSigningKey(master.pk())));
        BEAST_EXPECTS(
            cache.getSequence(master.pk()) == 1, sequenceText(cache.getSequence(master.pk())));

        // A key with no manifest on-ledger resolves to nothing and leaves the
        // cache untouched.
        BEAST_EXPECT(!applyLedgerSigningKey(cache, env.app().getLedgerMaster(), stranger.pk()));
        BEAST_EXPECTS(
            cache.getMasterKey(stranger.pk()) == stranger.pk(),
            keyText(cache.getMasterKey(stranger.pk())));

        // A rotation is recovered from the new ephemeral key alone, and the
        // superseded key stops resolving because its object is gone.
        expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "tesSUCCESS");
        env.close();

        {
            auto const resolved =
                applyLedgerSigningKey(cache, env.app().getLedgerMaster(), eph2.pk());
            BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
        }
        BEAST_EXPECTS(
            cache.getSigningKey(master.pk()) == eph2.pk(),
            keyText(cache.getSigningKey(master.pk())));
        BEAST_EXPECTS(
            cache.getMasterKey(eph1.pk()) == eph1.pk(), keyText(cache.getMasterKey(eph1.pk())));
        BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
        BEAST_EXPECT(!applyLedgerSigningKey(cache, env.app().getLedgerMaster(), eph1.pk()));

        // Asking again is answered from the cache, ahead of the per-ledger
        // probe bookkeeping.
        {
            auto const resolved =
                applyLedgerSigningKey(cache, env.app().getLedgerMaster(), eph2.pk());
            BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
        }

        // A master key is not a signing key. The object at its keylet is a
        // perfectly good manifest and is ingested, but it binds eph2, not the
        // master key, so nothing is reported for the key asked about.
        BEAST_EXPECT(!applyLedgerSigningKey(cache, env.app().getLedgerMaster(), master.pk()));

        // A revoked master publishes no ephemeral object at all, so this
        // direction goes quiet. The revocation still reaches the cache by
        // master key, which is what applyLedger() is for.
        expectEngineResult(
            submit(env, makeManifest(master, eph2, std::numeric_limits<std::uint32_t>::max())),
            "tesSUCCESS");
        env.close();

        BEAST_EXPECT(!env.le(keylet::manifest(eph2.pk())));
        {
            auto const accepted =
                applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        BEAST_EXPECT(cache.revoked(master.pk()));
    }

    void
    testNoAccount(FeatureBitset features)
    {
        testcase("No account");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const unfunded{"unfunded", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};

        // The master key's account must exist: it pays the fee and holds the
        // pointer to the manifest.
        expectEngineResult(submit(env, makeManifest(unfunded, ephemeral, 1)), "terNO_ACCOUNT");

        // The fee check reads no balance of an account that is not in the
        // ledger. The ordinary rule gives the result.
        {
            auto const tx = envelope(env, makeManifest(unfunded, ephemeral, 1), unfunded.id());
            PreclaimContext const ctx{
                env.app(), *env.current(), tesSUCCESS, *tx, TapNone, env.journal};
            auto const ter = SetManifest::checkFee(ctx, env.current()->fees().base);
            BEAST_EXPECTS(ter == terNO_ACCOUNT, transToken(ter));
        }

        // preclaim itself refuses a missing account. The submission above stops at
        // Transactor::checkSeqProxy, so preclaim is called here with no check
        // before it.
        {
            auto const tx = envelope(env, makeManifest(unfunded, ephemeral, 1), unfunded.id());
            PreclaimContext const ctx{
                env.app(), *env.current(), tesSUCCESS, *tx, TapNone, env.journal};
            auto const ter = SetManifest::preclaim(ctx);
            BEAST_EXPECTS(ter == terNO_ACCOUNT, transToken(ter));
        }

        env.close();
        BEAST_EXPECT(!env.le(keylet::account(unfunded.id())));
        BEAST_EXPECT(!env.le(keylet::manifest(unfunded.pk())));
        BEAST_EXPECT(!env.le(keylet::manifest(ephemeral.pk())));
    }

    void
    testKeyInUse(FeatureBitset features)
    {
        testcase("Key in use");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master, other);
        env.close();

        // An ephemeral key already claimed by a different account would
        // collide with -- and clobber -- that account's manifest object.
        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
        env.close();

        // Every refusal over a key in use is tef. The transaction is unsigned
        // and consumes no sequence, so anyone holding it could resubmit it in
        // every ledger; a tec would charge the master account each time.
        expectEngineResult(
            submit(env, makeManifest(other, ephemeral, 1)), "tefMANIFEST_KEY_IN_USE");
        env.close();
        env.require(Balance(other, XRP(1000)));

        // A newer manifest that keeps the current ephemeral key. Every
        // manifest cache refuses it, so the ledger must too, or it would stay
        // ahead of what any node believes.
        expectEngineResult(
            submit(env, makeManifest(master, ephemeral, 2)), "tefMANIFEST_KEY_IN_USE");
        env.close();
        // 10 * (100 + 10 * 208)
        env.require(Balance(master, XRP(1000) - drops(21'800)));

        // A master key that is already another account's ephemeral key: the
        // two kinds of manifest keylet share one namespace.
        Account const third{"third", KeyType::Ed25519};
        Account const thirdEph{"thirdEph", KeyType::Ed25519};
        env.fund(XRP(1000), third);
        env.close();

        expectEngineResult(submit(env, makeManifest(other, third, 1)), "tesSUCCESS");
        env.close();

        expectEngineResult(submit(env, makeManifest(third, thirdEph, 1)), "tefMANIFEST_KEY_IN_USE");
        env.close();

        // The refusals charged nothing: each balance is the funded amount
        // minus the fee of that account's one success.
        env.require(Balance(master, XRP(1000) - drops(21'800)));
        env.require(Balance(third, XRP(1000)));
        env.require(Balance(other, XRP(1000) - drops(21'800)));
        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
        }
        if (auto const sle = env.le(keylet::manifest(third.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getAccountID(sfAccount) == other.id(),
                to_string(sle->getAccountID(sfAccount)));
        }
        BEAST_EXPECT(!env.le(keylet::manifest(thirdEph.pk())));
        BEAST_EXPECT(!env.le(keylet::account(third.id()))->isFieldPresent(sfManifestID));
    }

    void
    testAccountDelete(FeatureBitset features)
    {
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        Account const dest{"dest"};
        auto const revocationSequence = std::numeric_limits<std::uint32_t>::max();
        auto const blockers = [&](Env& env) { return accountObjects(env, master, true); };

        // The fee of each first manifest of 208 bytes is
        // 10 * (100 + 10 * 208) = 21'800 drops.
        {
            testcase("Account delete: the Manifest entries go with the account");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master, dest);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            env.close();

            // Neither entry blocks the deletion.
            BEAST_EXPECTS(blockers(env).empty(), std::to_string(blockers(env).size()));

            incLgrSeqForAccDel(env, master);
            auto const deleteFee = drops(env.current()->fees().increment);
            env(acctdelete(master, dest), Fee(deleteFee));
            env.close();

            BEAST_EXPECT(!env.le(keylet::account(master.id())));
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
            BEAST_EXPECT(!env.le(keylet::ownerDir(master.id())));
            env.require(Balance(dest, XRP(1000) + XRP(1000) - drops(21'800) - deleteFee));
        }

        {
            testcase("Account delete: after a rotation");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master, dest);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            env.close();
            expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "tesSUCCESS");
            env.close();

            incLgrSeqForAccDel(env, master);
            env(acctdelete(master, dest), Fee(drops(env.current()->fees().increment)));
            env.close();

            BEAST_EXPECT(!env.le(keylet::account(master.id())));
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
            BEAST_EXPECT(!env.le(keylet::manifest(eph2.pk())));
        }

        // The fee of the revocation of 107 bytes is
        // 10 * (100 + 10 * 107) = 11'700 drops.
        {
            testcase("Account delete: a revocation keeps the account");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master, dest);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            env.close();
            expectEngineResult(
                submit(env, makeManifest(master, eph1, revocationSequence)), "tesSUCCESS");
            env.close();

            incLgrSeqForAccDel(env, master);
            auto const deleteFee = drops(env.current()->fees().increment);
            env(acctdelete(master, dest), Fee(deleteFee), Ter(tecHAS_OBLIGATIONS));
            env.close();

            // The revocation is the one entry that blocks the deletion.
            auto const masterKey = keylet::manifest(master.pk()).key;
            BEAST_EXPECTS(
                blockers(env) == std::set<std::string>{to_string(masterKey)},
                std::to_string(blockers(env).size()));

            BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
            if (auto const sle = env.le(master); BEAST_EXPECT(sle))
            {
                BEAST_EXPECTS(
                    sle->getFieldH256(sfManifestID) == masterKey,
                    to_string(sle->getFieldH256(sfManifestID)));
            }
            BEAST_EXPECTS(env.ownerCount(master) == 1, std::to_string(env.ownerCount(master)));

            // A tec result claims the Fee of the refused delete.
            env.require(Balance(master, XRP(1000) - drops(21'800) - drops(11'700) - deleteFee));
        }

        {
            testcase("Account delete: the first envelope does not apply to the new account");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master, dest);
            env.close();

            auto const manifest = makeManifest(master, eph1, 1);
            auto const first = canonicalTx(env, manifest);
            if (!BEAST_EXPECT(first))
                return;
            expectEngineResult(submit(env, first), "tesSUCCESS");
            env.close();

            incLgrSeqForAccDel(env, master);
            env(acctdelete(master, dest), Fee(drops(env.current()->fees().increment)));
            env.close();
            BEAST_EXPECT(!env.le(keylet::account(master.id())));

            env(pay(env.master, master, XRP(1000)));
            env.close();

            // The new account starts at the sequence of its ledger, which is
            // above the sequence that the first envelope carries.
            {
                auto const ter = applyDirect(env, first);
                BEAST_EXPECTS(ter == tefPAST_SEQ, transToken(ter));
            }

            auto const second = canonicalTx(env, manifest);
            if (!BEAST_EXPECT(second))
                return;
            BEAST_EXPECTS(
                second->getTransactionID() != first->getTransactionID(),
                to_string(second->getTransactionID()));
            expectEngineResult(submit(env, second), "tesSUCCESS");
            env.close();
            BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
            BEAST_EXPECT(env.le(keylet::manifest(eph1.pk())));
            BEAST_EXPECTS(env.ownerCount(master) == 2, std::to_string(env.ownerCount(master)));
        }

        {
            testcase("Account delete: the signing key is free for another account");
            Env env{*this, makeConfig(), features};
            Account const other{"other", KeyType::Ed25519};
            env.fund(XRP(1000), master, other, dest);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            env.close();

            incLgrSeqForAccDel(env, master);
            env(acctdelete(master, dest), Fee(drops(env.current()->fees().increment)));
            env.close();

            expectEngineResult(submit(env, makeManifest(other, eph1, 1)), "tesSUCCESS");
            env.close();
            if (auto const sle = env.le(keylet::manifest(eph1.pk())); BEAST_EXPECT(sle))
            {
                BEAST_EXPECTS(
                    sle->getAccountID(sfAccount) == other.id(),
                    to_string(sle->getAccountID(sfAccount)));
            }
        }

        {
            testcase("Account delete: an account with no manifest");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master, dest);
            env.close();

            incLgrSeqForAccDel(env, master);
            auto const deleteFee = drops(env.current()->fees().increment);
            env(acctdelete(master, dest), Fee(deleteFee));
            env.close();

            BEAST_EXPECT(!env.le(keylet::account(master.id())));
            env.require(Balance(dest, XRP(1000) + XRP(1000) - deleteFee));
        }

        // The account names a master copy that is not in the ledger, and the
        // owner directory still holds its key. No transaction builds such a
        // ledger.
        {
            testcase("Account delete: the master copy is missing");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master, dest);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            env.close();

            incLgrSeqForAccDel(env, master);
            auto const jt =
                env.jt(acctdelete(master, dest), Fee(drops(env.current()->fees().increment)));
            if (!BEAST_EXPECT(jt.stx))
                return;
            auto const [ter, logText] = applyDirectLog(env, jt.stx, [&](OpenView& view) {
                rawErase(view, keylet::manifest(master.pk()));
            });
            BEAST_EXPECTS(ter == tefBAD_LEDGER, transToken(ter));
            BEAST_EXPECTS(logText.contains("has index to object that is missing"), logText);
        }

        // The master copy names a page of the owner directory that is not in
        // the ledger. No transaction builds such a ledger.
        {
            testcase("Account delete: the master copy names a page that is missing");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master, dest);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            env.close();

            incLgrSeqForAccDel(env, master);
            auto const jt =
                env.jt(acctdelete(master, dest), Fee(drops(env.current()->fees().increment)));
            if (!BEAST_EXPECT(jt.stx))
                return;
            auto const [ter, logText] = applyDirectLog(env, jt.stx, [&](OpenView& view) {
                auto const replacement = rawCopy(view.read(keylet::manifest(master.pk())));
                replacement->setFieldU64(sfOwnerNode, 7);
                view.rawReplace(replacement);
            });
            BEAST_EXPECTS(ter == tefBAD_LEDGER, transToken(ter));
            BEAST_EXPECTS(logText.contains("Unable to delete Manifest from owner."), logText);
        }
    }

    void
    testEnvelopeSequence(FeatureBitset features)
    {
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        auto const manifest = makeManifest(master, ephemeral, 1);
        auto const withSequence = [](std::uint32_t sequence) {
            return [sequence](STObject& obj) { obj.setFieldU32(sfSequence, sequence); };
        };

        {
            testcase("Envelope sequence: the account sequence applies and is not consumed");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            // The server builds the envelope of a submitted manifest with
            // the account sequence.
            auto const sequence = env.seq(master);
            auto const result = submit(env, manifest);
            expectEngineResult(result, "tesSUCCESS");
            BEAST_EXPECTS(result[jss::tx_json][jss::Sequence] == sequence, result.toStyledString());
            BEAST_EXPECTS(env.seq(master) == sequence, std::to_string(env.seq(master)));
            env.close();
            BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
            BEAST_EXPECTS(env.seq(master) == sequence, std::to_string(env.seq(master)));
        }

        {
            testcase("Envelope sequence: another sequence does not apply");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            auto const sequence = env.seq(master);
            auto const past = envelope(env, manifest, master.id(), withSequence(sequence - 1));
            auto const future = envelope(env, manifest, master.id(), withSequence(sequence + 1));
            {
                auto const ter = applyDirect(env, past);
                BEAST_EXPECTS(ter == tefPAST_SEQ, transToken(ter));
            }
            {
                auto const ter = applyDirect(env, future);
                BEAST_EXPECTS(ter == terPRE_SEQ, transToken(ter));
            }

            // Neither result takes a fee. The account holds 1000 XRP.
            for (auto const& tx : {past, future})
            {
                auto const closed = applyClosed(env, *tx);
                BEAST_EXPECT(!closed.applied);
                BEAST_EXPECTS(
                    closed.balance == XRPAmount{1'000'000'000}, to_string(closed.balance));
            }

            // The server refuses each of them before it verifies the
            // manifest.
            auto const ingress = [&](std::shared_ptr<STTx const> const& tx) {
                return checkManifestIngressFee(env.app(), *tx, env.current()->rules());
            };
            std::string const refusal{
                "Sequence is not the SetManifest sequence for this server's open ledger"};
            {
                auto const [fee, reason] = ingress(envelope(env, manifest, master.id()));
                BEAST_EXPECTS(
                    fee == ManifestIngressFee::Canonical, std::to_string(std::to_underlying(fee)));
                BEAST_EXPECTS(reason.empty(), reason);
            }
            {
                auto const [fee, reason] = ingress(future);
                BEAST_EXPECTS(
                    fee == ManifestIngressFee::Refused, std::to_string(std::to_underlying(fee)));
                BEAST_EXPECTS(reason == refusal, reason);
            }
            {
                auto const result = submit(env, future);
                BEAST_EXPECTS(result[jss::error] == "invalidTransaction", result.toStyledString());
                BEAST_EXPECTS(
                    result[jss::error_exception] == "fails local checks: " + refusal,
                    result.toStyledString());
            }

            env.close();
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            env.require(Balance(master, XRP(1000)));
        }

        {
            testcase("Envelope sequence: no account");
            Env env{*this, makeConfig(), features};
            env.close();

            // The builder gives 0 for an account that is not in the ledger.
            auto const tx = canonicalTx(env, manifest);
            if (!BEAST_EXPECT(tx))
                return;
            BEAST_EXPECTS((*tx)[sfSequence] == 0, std::to_string((*tx)[sfSequence]));
            {
                auto const ter = applyDirect(env, tx);
                BEAST_EXPECTS(ter == terNO_ACCOUNT, transToken(ter));
            }

            auto const ingress = [&](std::shared_ptr<STTx const> const& candidate) {
                return checkManifestIngressFee(env.app(), *candidate, env.current()->rules());
            };
            {
                auto const fee = ingress(tx).first;
                BEAST_EXPECTS(
                    fee == ManifestIngressFee::Canonical, std::to_string(std::to_underlying(fee)));
            }
            {
                auto const [fee, reason] =
                    ingress(envelope(env, manifest, master.id(), withSequence(1)));
                BEAST_EXPECTS(
                    fee == ManifestIngressFee::Refused, std::to_string(std::to_underlying(fee)));
                BEAST_EXPECTS(
                    reason ==
                        "Sequence is not the SetManifest sequence for this server's open ledger",
                    reason);
            }
        }

        {
            testcase("Envelope sequence: processTransaction refuses another sequence");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            auto const tx = envelope(env, manifest, master.id(), withSequence(env.seq(master) + 1));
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
            auto const flags = env.app().getHashRouter().getFlags(tx->getTransactionID());
            BEAST_EXPECTS(
                flags == HashRouterFlags::UNDEFINED, std::to_string(std::to_underlying(flags)));

            env.close();
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            env.require(Balance(master, XRP(1000)));
        }

        // The same bytes are canonical on a server whose open ledger holds
        // another sequence for the account, so the ID is not marked bad.
        {
            testcase("Envelope sequence: a relayed envelope with another sequence is dropped");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            auto const tx = envelope(env, manifest, master.id(), withSequence(env.seq(master) + 1));
            auto const peer = makeCapturePeer(env);

            relay(env, *peer, *tx);
            if (!BEAST_EXPECTS(peer->charges().size() == 1, std::to_string(peer->charges().size())))
                return;
            BEAST_EXPECTS(
                peer->charges().back() == resource::kFeeUselessData,
                peer->charges().back().toString());
            BEAST_EXPECT(!any(
                env.app().getHashRouter().getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));
            env.close();
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            env.require(Balance(master, XRP(1000)));
        }

        {
            testcase("Envelope sequence: a transaction of the account ends the envelope");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            auto const before = canonicalTx(env, manifest);
            if (!BEAST_EXPECT(before))
                return;
            env(noop(master));

            {
                auto const ter = applyDirect(env, before);
                BEAST_EXPECTS(ter == tefPAST_SEQ, transToken(ter));
            }

            auto const after = canonicalTx(env, manifest);
            if (!BEAST_EXPECT(after))
                return;
            BEAST_EXPECTS(
                after->getTransactionID() != before->getTransactionID(),
                to_string(after->getTransactionID()));
            {
                auto const ter = applyDirect(env, after);
                BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
            }
        }

        {
            testcase("Envelope sequence: each sequence has the canonical shape");
            Env env{*this, makeConfig(), features};
            auto const networkID = env.app().getNetworkIDService().getNetworkID();
            for (std::uint32_t const sequence :
                 {std::uint32_t{0}, std::uint32_t{5}, std::numeric_limits<std::uint32_t>::max()})
            {
                BEAST_EXPECTS(
                    hasCanonicalSetManifestShape(
                        *envelope(env, manifest, master.id(), withSequence(sequence)), networkID),
                    std::to_string(sequence));
            }
        }

        // A held transaction of the account waits for the sequence before
        // its own. A SetManifest does not consume that sequence, so the
        // server does not submit the held transaction again after it.
        {
            testcase("Envelope sequence: a held transaction of the account stays held");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            auto const sequence = env.seq(master);
            auto const held = env.jt(noop(master), Seq(sequence + 1));
            if (!BEAST_EXPECT(held.stx))
                return;
            env(held, Ter(terPRE_SEQ));

            expectEngineResult(submit(env, manifest), "tesSUCCESS");
            env.app().getJobQueue().rendezvous();

            // The server marks a transaction that it holds again after a
            // new submission.
            auto const flags = env.app().getHashRouter().getFlags(held.stx->getTransactionID());
            BEAST_EXPECTS(
                !any(flags & HashRouterFlags::HELD), std::to_string(std::to_underlying(flags)));

            // The transaction with the sequence before it frees the held
            // transaction.
            env(noop(master), Seq(sequence));
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECTS(env.seq(master) == sequence + 2, std::to_string(env.seq(master)));
        }
    }

    void
    testRefusedFields(FeatureBitset features)
    {
        testcase("Refused fields");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(10'000), master, other);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);

        // A SetManifest carries no account signature, so no field that names
        // another account's authority may ride on it. These returns are in
        // Transactor::preflight1, before SetManifest::preflight.
        for (auto const& [name, tweak, expected] :
             std::vector<std::tuple<char const*, std::function<void(STObject&)>, TER>>{
                 {
                     "Delegate",
                     [&](STObject& obj) { obj.setAccountID(sfDelegate, other.id()); },
                     temINVALID,
                 },
                 {
                     "Sponsor",
                     [&](STObject& obj) { obj.setAccountID(sfSponsor, other.id()); },
                     temINVALID_FLAG,
                 },
                 {
                     "SponsorFlags",
                     [](STObject& obj) { obj.setFieldU32(sfSponsorFlags, 1); },
                     temINVALID_FLAG,
                 },
                 {
                     "SponsorSignature",
                     [](STObject& obj) {
                         STObject sig{sfSponsorSignature};
                         sig.setFieldVL(sfSigningPubKey, Blob{});
                         obj.setFieldObject(sfSponsorSignature, sig);
                     },
                     temMALFORMED,
                 },
             })
        {
            auto const ter = applyDirect(env, envelope(env, good, master.id(), tweak));
            BEAST_EXPECTS(ter == expected, std::string(name) + ": " + transToken(ter));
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
            std::string what{"no exception"};
            try
            {
                STTx const tx{tweakedIt};
            }
            catch (std::exception const& e)
            {
                what = e.what();
            }
            BEAST_EXPECTS(what.contains("CounterpartySignature"), what);
        }

        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        BEAST_EXPECTS(env.ownerCount(master) == 0, std::to_string(env.ownerCount(master)));
    }

    void
    testBatchInner(FeatureBitset features)
    {
        testcase("Batch inner");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(10'000), master, other);
        env.close();

        auto const manifestTx = envelope(env, makeManifest(master, ephemeral, 1), master.id())
                                    ->getJson(JsonOptions::Values::None);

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

        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        BEAST_EXPECTS(env.ownerCount(master) == 0, std::to_string(env.ownerCount(master)));
    }

    void
    testProposal(FeatureBitset features)
    {
        testcase("Proposed transaction");
        using namespace jtx;
        using namespace std::chrono_literals;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(10'000), master);
        env.close();

        auto const manifestTx = envelope(env, makeManifest(master, ephemeral, 1), master.id())
                                    ->getJson(JsonOptions::Values::None);

        // Not as a Cosign proposed transaction: there is no account signature
        // for cosigners to collect.
        env(proposal::create(master, manifestTx, proposal::expiration(env, 100s)), Ter(temINVALID));
        env.close();

        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        BEAST_EXPECTS(env.ownerCount(master) == 0, std::to_string(env.ownerCount(master)));
    }

    void
    testEnvelopeRejections(FeatureBitset features)
    {
        testcase("Envelope rejections");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master, other);
        env.close();

        auto const good = makeManifest(master, ephemeral, 1);

        // Sanity check: the unmodified envelope is the one Submit builds, so
        // every rejection below is attributable to the tweak and nothing else.
        {
            auto const ter = applyDirect(env, envelope(env, good, master.id()));
            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
        }

        // Any bit but tfFullyCanonicalSig (0x80000000), which is tfUniversal
        // and so permitted on every transaction.
        {
            auto const ter = applyDirect(env, envelope(env, good, master.id(), [](STObject& obj) {
                                             obj.setFieldU32(sfFlags, 0x00000001);
                                         }));
            BEAST_EXPECTS(ter == temINVALID_FLAG, transToken(ter));
        }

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
            envelope(env, makeManifestWithoutPublicKey(), master.id()),
            "non-canonical envelope",
            "no master key");

        // sfPublicKey holds 33 bytes that are not a key of a known type, so
        // the envelope does not have the canonical shape.
        {
            STObject st(sfGeneric);
            st[sfSequence] = 1;
            st.setFieldVL(sfPublicKey, Blob(33, 0x99));
            Serializer s;
            st.add(s);
            std::string const unknownKey(static_cast<char const*>(s.data()), s.size());
            auto const tx = envelope(env, unknownKey, master.id());
            BEAST_EXPECT(!hasCanonicalSetManifestShape(*tx, networkID));
            expectMalformed(tx, "non-canonical envelope", "master key of an unknown type");
        }

        // The envelope has the canonical shape and its manifest does not
        // parse. Ingress refuses the same envelope for its manifest.
        {
            auto const unsignedTx =
                envelope(env, makeManifestWithoutMasterSignature(master), master.id());
            expectMalformed(unsignedTx, "deserializeManifest failed", "no master signature");
            expectBadManifestSignature(*unsignedTx, "no master signature");
        }

        // A manifest whose signatures do not check out. Only checkValidity()
        // verifies them: it gives the reason once and keeps the verdict for
        // the transaction ID, and the apply path refuses the transaction for
        // that verdict.
        {
            auto bad = good;
            bad[bad.size() - 1] ^= 0xFF;
            auto const badTx = envelope(env, bad, master.id());
            expectBadManifestSignature(*badTx, "changed signature");
            auto const [ter, logText] = applyDirectLog(env, badTx);
            BEAST_EXPECTS(ter == temINVALID, transToken(ter));
            BEAST_EXPECTS(logText.contains("preflight2: bad signature"), logText);
        }

        // Account is derived from the master key, so another account is a
        // non-canonical envelope.
        expectMalformed(
            envelope(env, good, other.id()), "non-canonical envelope", "another account");

        // The shape fixes every envelope field but the Fee and the Sequence,
        // with Account and NetworkID derived rather than mirrored.
        // testEnvelopeSequence covers the Sequence.
        for (auto const& [name, tweak] :
             std::vector<std::pair<char const*, std::function<void(STObject&)>>>{
                 {
                     "AccountTxnID",
                     [](STObject& obj) { obj.setFieldH256(sfAccountTxnID, uint256{1}); },
                 },
                 {"TicketSequence", [](STObject& obj) { obj.setFieldU32(sfTicketSequence, 1); }},
                 {
                     "SigningPubKey",
                     [&](STObject& obj) { obj.setFieldVL(sfSigningPubKey, master.pk().slice()); },
                 },
                 {
                     "Memos",
                     [](STObject& obj) {
                         obj.setFieldArray(sfMemos, STArray(sfMemos, 1));
                         STObject memo{sfMemo};
                         memo.setFieldVL(sfMemoData, Blob{0x01});
                         obj.peekFieldArray(sfMemos).emplaceBack(std::move(memo));
                     },
                 },
                 {"SourceTag", [](STObject& obj) { obj.setFieldU32(sfSourceTag, 1); }},
                 {
                     "LastLedgerSequence",
                     [](STObject& obj) { obj.setFieldU32(sfLastLedgerSequence, 1'000'000); },
                 },
                 {"NetworkID", [](STObject& obj) { obj.setFieldU32(sfNetworkID, 21338); }},
             })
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
            BEAST_EXPECTS(
                validity == Validity::SigBad,
                std::string(name) + ": " + std::to_string(std::to_underlying(validity)));
            auto const ingressFee =
                checkManifestIngressFee(env.app(), *variant, env.current()->rules()).first;
            BEAST_EXPECTS(
                ingressFee == ManifestIngressFee::NotApplicable,
                std::string(name) + ": " + std::to_string(std::to_underlying(ingressFee)));
        }

        // The Fee is pinned to the one canonical value for the applying view's
        // base fee. A different value is a local miss, not a malformed
        // transaction, and ingress drops it before manifest crypto.
        auto const priced = envelope(env, good, master.id());
        auto const canonicalFee = priced->getFieldAmount(sfFee).xrp();
        // 10 * (100 + 10 * 208)
        BEAST_EXPECTS(canonicalFee == XRPAmount{21'800}, to_string(canonicalFee));
        {
            auto const ingressFee =
                checkManifestIngressFee(env.app(), *priced, env.current()->rules()).first;
            BEAST_EXPECTS(
                ingressFee == ManifestIngressFee::Canonical,
                std::to_string(std::to_underlying(ingressFee)));
        }
        for (auto const fee : {canonicalFee + XRPAmount{1}, canonicalFee - XRPAmount{1}})
        {
            auto const variant = envelope(
                env, good, master.id(), [&](STObject& obj) { obj.setFieldAmount(sfFee, fee); });
            auto const ingressFee =
                checkManifestIngressFee(env.app(), *variant, env.current()->rules()).first;
            BEAST_EXPECTS(
                ingressFee == ManifestIngressFee::Refused,
                std::to_string(std::to_underlying(ingressFee)));
            auto const ter = applyDirect(env, variant);
            BEAST_EXPECTS(ter == telMANIFEST_FEE_MISMATCH, transToken(ter));
        }

        // At the canonical value exactly, which is what Submit sends.
        {
            auto const ter = applyDirect(env, priced);
            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
        }

        // A forced verdict does not cover the manifest signatures. A server
        // that does not check signatures still verifies the manifest.
        {
            auto bad = makeManifest(other, ephemeral, 1);
            bad[bad.size() - 1] ^= 0xFF;
            env.app().checkSigs(false);
            auto const result = submit(env, envelope(env, bad, other.id()));
            env.app().checkSigs(true);
            BEAST_EXPECTS(result[jss::error] == "invalidTransaction", to_string(result));
            env.close();
            BEAST_EXPECT(!env.le(keylet::manifest(other.pk())));
        }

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
        // the key form: a reference is no manifest key, so no account follows
        // from it and the envelope has no canonical shape.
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
                "non-canonical envelope",
                "uov reference as master key");
        }
    }

    void
    testCanonicalFee(FeatureBitset features)
    {
        testcase("Canonical fee");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        auto const manifest = makeManifest(master, eph1, 1);

        // A sequence of 5 bytes, two keys of 35 bytes each, a signature of 66
        // bytes and a master signature of 67 bytes.
        BEAST_EXPECTS(manifest.size() == 208, std::to_string(manifest.size()));

        auto const feeText = [](std::optional<XRPAmount> const& fee) {
            return fee ? to_string(*fee) : std::string{"no fee"};
        };

        // The builder prices against the voted base fee of the open ledger.
        std::shared_ptr<STTx const> ordinaryTx;
        {
            Env ordinary{*this, makeConfig(10), features};
            ordinaryTx = canonicalTx(ordinary, manifest);
            if (!BEAST_EXPECT(ordinaryTx))
                return;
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

            // The base fee of the transaction is the base fee of the ledger.
            auto const baseFee = xrpl::calculateBaseFee(*ordinary.current(), *ordinaryTx);
            BEAST_EXPECTS(
                baseFee == XRPAmount{10},
                baseFee ? to_string(*baseFee) : transToken(baseFee.error()));
        }

        // At a load factor of 1000 the open ledger asks for 10 * 1000 = 10'000
        // drops, and the fixed fee of 21'800 drops is above that.
        {
            Env loaded{*this, makeConfig(10), features};
            loaded.fund(XRP(1000), master);
            loaded.close();
            loaded.app().getFeeTrack().setRemoteFee(256 * 1000);
            expectEngineResult(submit(loaded, manifest), "tesSUCCESS");
            loaded.close();
            loaded.require(Balance(master, XRP(1000) - drops(21'800)));
        }

        // A different fee setting maps the same manifest to exactly one
        // different txid.
        Env expensive{*this, makeConfig(100'000), features};
        auto const expensiveTx = canonicalTx(expensive, manifest);
        if (!BEAST_EXPECT(expensiveTx))
            return;
        // 100'000 * (100 + 10 * 208)
        auto const expensiveFee = (*expensiveTx)[sfFee].xrp();
        BEAST_EXPECTS(expensiveFee == XRPAmount{218'000'000}, to_string(expensiveFee));
        BEAST_EXPECTS(
            expensiveTx->getTransactionID() != ordinaryTx->getTransactionID(),
            to_string(expensiveTx->getTransactionID()));
    }

    void
    testFeeMismatch(FeatureBitset features)
    {
        testcase("Fee of another fee setting");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        auto const manifest = makeManifest(master, eph1, 1);

        // The transaction that a server with a base fee of 10 drops builds.
        // The account has the same sequence on both servers, so only the Fee
        // differs.
        std::shared_ptr<STTx const> ordinaryTx;
        {
            Env ordinary{*this, makeConfig(10), features};
            ordinary.fund(XRP(10'000), master);
            ordinary.close();
            ordinaryTx = canonicalTx(ordinary, manifest);
        }
        if (!BEAST_EXPECT(ordinaryTx))
            return;

        Env expensive{*this, makeConfig(100'000), features};
        expensive.fund(XRP(10'000), master);
        expensive.close();
        auto const expensiveTx = canonicalTx(expensive, manifest);
        if (!BEAST_EXPECT(expensiveTx))
            return;
        BEAST_EXPECTS(
            (*ordinaryTx)[sfSequence] == (*expensiveTx)[sfSequence],
            std::to_string((*ordinaryTx)[sfSequence]));
        auto const ingressFeeText = [](ManifestIngressFee fee) {
            return std::to_string(std::to_underlying(fee));
        };

        // A wrapper priced for another fee setting is a local miss, not a bad
        // signature: ingress drops it before manifest crypto without marking
        // it bad, and preclaim refuses it with a tel result.
        {
            auto const ingressFee =
                checkManifestIngressFee(expensive.app(), *ordinaryTx, expensive.current()->rules())
                    .first;
            BEAST_EXPECTS(ingressFee == ManifestIngressFee::Refused, ingressFeeText(ingressFee));
        }
        {
            auto const refusal =
                checkIngressValidity(expensive.app(), *ordinaryTx, expensive.current()->rules())
                    .refusal;
            BEAST_EXPECTS(
                refusal == IngressRefusal::FeeMismatch,
                std::to_string(std::to_underlying(refusal)));
        }
        {
            auto const result = submit(expensive, ordinaryTx);
            BEAST_EXPECTS(result[jss::error] == "invalidTransaction", result.toStyledString());
        }
        BEAST_EXPECT(!any(
            expensive.app().getHashRouter().getFlags(ordinaryTx->getTransactionID()) &
            HashRouterFlags::BAD));
        {
            auto const ter = applyDirect(expensive, ordinaryTx);
            BEAST_EXPECTS(ter == telMANIFEST_FEE_MISMATCH, transToken(ter));
        }

        {
            auto const ingressFee =
                checkManifestIngressFee(expensive.app(), *expensiveTx, expensive.current()->rules())
                    .first;
            BEAST_EXPECTS(ingressFee == ManifestIngressFee::Canonical, ingressFeeText(ingressFee));
        }
        expectEngineResult(submit(expensive, manifest), "tesSUCCESS");
        expensive.close();
        BEAST_EXPECT(expensive.le(keylet::manifest(master.pk())));

        // 100'000 * (100 + 10 * 208)
        expensive.require(Balance(master, XRP(10'000) - drops(218'000'000)));
    }

    void
    testAmendmentBlocked(FeatureBitset features)
    {
        testcase("Amendment blocked server");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};

        // An amendment-blocked server has no base fee it can trust, so ingress
        // refuses even the canonical transaction rather than verify it. The
        // refusal names the state of the server, not a wrong Fee.
        Env blocked{*this, makeConfig(10), features};
        auto const blockedTx = canonicalTx(blocked, makeManifest(master, eph1, 1));
        if (!BEAST_EXPECT(blockedTx))
            return;
        auto const ingressFee = [&] {
            return checkManifestIngressFee(blocked.app(), *blockedTx, blocked.current()->rules())
                .first;
        };
        {
            auto const before = ingressFee();
            BEAST_EXPECTS(
                before == ManifestIngressFee::Canonical,
                std::to_string(std::to_underlying(before)));
        }
        blocked.app().getOPs().setAmendmentBlocked();
        {
            auto const after = ingressFee();
            BEAST_EXPECTS(
                after == ManifestIngressFee::NoTrustedFee,
                std::to_string(std::to_underlying(after)));
        }
        {
            auto const refusal =
                checkIngressValidity(blocked.app(), *blockedTx, blocked.current()->rules()).refusal;
            BEAST_EXPECTS(
                refusal == IngressRefusal::NoTrustedFee,
                std::to_string(std::to_underlying(refusal)));
        }

        // processTransaction drops the transaction for the same cause. The
        // cause is not final, so the ID is not marked bad.
        {
            std::string reason;
            auto transaction = std::make_shared<Transaction>(blockedTx, reason, blocked.app());
            blocked.app().getOPs().processTransaction(
                transaction, false, true, NetworkOPs::FailHard::No);
            BEAST_EXPECTS(
                transaction->getStatus() == TransStatus::INVALID,
                std::to_string(std::to_underlying(transaction->getStatus())));
            BEAST_EXPECTS(
                transaction->getResult() == telMANIFEST_FEE_MISMATCH,
                transToken(transaction->getResult()));
            auto const flags =
                blocked.app().getHashRouter().getFlags(blockedTx->getTransactionID());
            BEAST_EXPECTS(
                flags == HashRouterFlags::UNDEFINED, std::to_string(std::to_underlying(flags)));
        }
    }

    void
    testNoValidatedLedger(FeatureBitset features)
    {
        testcase("Server with no validated ledger");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const validator{"validator", KeyType::Ed25519};

        // A server in network mode has no validated ledger before it gets a
        // quorum of validations. It has no base fee that the network agreed
        // on, so ingress refuses the canonical transaction and names the
        // state of the server.
        TempDir const databases;
        Env env{*this, networkModeConfig(databases, validator.pk()), features};
        BEAST_EXPECT(!env.app().getLedgerMaster().getValidatedLedger());

        auto const tx = canonicalTx(env, makeManifest(master, eph1, 1));
        if (!BEAST_EXPECT(tx))
            return;
        {
            auto const [fee, reason] =
                checkManifestIngressFee(env.app(), *tx, env.current()->rules());
            BEAST_EXPECTS(
                fee == ManifestIngressFee::NoTrustedFee, std::to_string(std::to_underlying(fee)));
            BEAST_EXPECTS(reason == "no validated ledger", reason);
        }
        {
            auto const refusal =
                checkIngressValidity(env.app(), *tx, env.current()->rules()).refusal;
            BEAST_EXPECTS(
                refusal == IngressRefusal::NoTrustedFee,
                std::to_string(std::to_underlying(refusal)));
        }
    }

    void
    testCorruptLedger(FeatureBitset features)
    {
        testcase("Corrupt manifest state");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const otherEph{"otherEph", KeyType::Ed25519};
        env.fund(XRP(1000), master, other);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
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
                auto const replacement = rawCopy(view.read(keylet::account(master.id())));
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
                auto const replacement = rawCopy(view.read(keylet::account(master.id())));
                replacement->setFieldH256(sfManifestID, keylet::manifest(other.pk()).key);
                view.rawReplace(replacement);
            },
            "(ID1)",
            "master copy of another account");

        // The master copy points at the ephemeral copy of another account.
        expectBadLedger(
            [&](OpenView& view) {
                auto const replacement = rawCopy(view.read(keylet::manifest(master.pk())));
                replacement->setFieldH256(sfManifestID, keylet::manifest(otherEph.pk()).key);
                view.rawReplace(replacement);
            },
            "(ID2)",
            "ephemeral copy of another account");

        // The master copy points at itself.
        expectBadLedger(
            [&](OpenView& view) {
                auto const replacement = rawCopy(view.read(keylet::manifest(master.pk())));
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
                auto const replacement = rawCopy(view.read(keylet::manifest(master.pk())));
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

        // The owner directory of the account is gone, so the first copy that
        // the update erases, the ephemeral copy, is not in it.
        expectBadLedger(
            [&](OpenView& view) { rawErase(view, keylet::ownerDir(master.id())); },
            "not in the owner directory !! " + to_string(keylet::manifest(eph1.pk()).key),
            "no owner directory");

        // The owner directory holds the ephemeral copy and not the master
        // copy.
        expectBadLedger(
            [&](OpenView& view) {
                auto const replacement = rawCopy(view.read(keylet::ownerDir(master.id())));
                auto indexes = replacement->getFieldV256(sfIndexes);
                indexes.erase(std::ranges::find(indexes, keylet::manifest(master.pk()).key));
                replacement->setFieldV256(sfIndexes, indexes);
                view.rawReplace(replacement);
            },
            "not in the owner directory !! " + to_string(keylet::manifest(master.pk()).key),
            "master copy not in the owner directory");

        // preclaim refuses a signing key whose keylet holds an entry, so only
        // an apply that does not run preclaim finds the entry in doApply.
        // The signing key of this manifest is the signing key of `other`.
        {
            auto const taken = envelope(env, makeManifest(master, otherEph, 2), master.id());
            test::StreamSink sink{beast::Severity::Debug};
            OpenView view{*env.current()};
            ApplyContext ac{
                env.app(),
                view,
                *taken,
                tesSUCCESS,
                env.current()->fees().base,
                TapNone,
                beast::Journal{sink}};
            CurrentTransactionRulesGuard const rulesGuard{view.rules()};
            auto const transactor = makeTransactor(ac);
            if (!BEAST_EXPECT(transactor))
                return;
            auto const result = (*transactor)();
            BEAST_EXPECTS(result.ter == tefBAD_LEDGER, transToken(result.ter));
            BEAST_EXPECT(!result.applied);
            BEAST_EXPECTS(
                sink.messages().str().contains("already occupied"), sink.messages().str());

            // The view keeps the manifest of each account.
            if (auto const sle = view.read(keylet::manifest(otherEph.pk())); BEAST_EXPECT(sle))
                BEAST_EXPECT(sle->getAccountID(sfAccount) == other.id());
            if (auto const sle = view.read(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
            {
                BEAST_EXPECTS(
                    sle->getFieldU32(sfSequence) == 1,
                    std::to_string(sle->getFieldU32(sfSequence)));
            }
        }

        // None of the above was retained, so the ledger is still intact and an
        // ordinary update still works.
        {
            auto const ter = applyDirect(env, update);
            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
        }
    }

    void
    testRawRetrieval(FeatureBitset features)
    {
        testcase("Raw manifest retrieval");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        std::vector<Account> masters;
        masters.reserve(4);
        for (int i = 0; i < 4; ++i)
            masters.emplace_back("gm" + std::to_string(i), KeyType::Ed25519);

        Account const ephemeral{"gossipeph", KeyType::Ed25519};

        for (auto const& m : masters)
            env.fund(XRP(1000), m);
        env.close();

        // Each master needs its own ephemeral key: preclaim rejects a key
        // already claimed by another account.
        std::vector<Account> ephs;
        ephs.reserve(4);
        for (int i = 0; i < 4; ++i)
            ephs.emplace_back("ge" + std::to_string(i), KeyType::Ed25519);

        std::vector<std::string> manifests;
        for (int i = 0; i < 4; ++i)
        {
            manifests.push_back(makeManifest(masters[i], ephs[i], 1));
            expectEngineResult(submit(env, manifests[i]), "tesSUCCESS");
            env.close();
        }

        ManifestCache cache;

        HashSet<PublicKey> all;
        for (auto const& m : masters)
            all.insert(m.pk());

        {
            auto const accepted = applyLedgerManifests(cache, *env.closed(), all).accepted;
            BEAST_EXPECTS(accepted == 4, std::to_string(accepted));
        }

        // The raw form is what a republishing node needs: the exact bytes the
        // master key signed, plus the sequence to compare against the ledger.
        for (int i = 0; i < 4; ++i)
        {
            auto const raw = cache.getRawManifest(masters[i].pk());
            if (BEAST_EXPECT(raw); !raw.has_value())
                continue;
            BEAST_EXPECTS(raw->first == 1, std::to_string(raw->first));
            BEAST_EXPECTS(raw->second == manifests[i], strHex(raw->second));
        }
        BEAST_EXPECT(!cache.getRawManifest(ephemeral.pk()));
    }

    void
    testDisabled(FeatureBitset features)
    {
        testcase("Amendment gate");
        using namespace jtx;

        Env env{*this, makeConfig(), features - featureOnChainManifests};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        // The submitted transaction carries no account signature, so with the
        // amendment off it would otherwise be rejected as unsigned and never
        // reach preflight's temDISABLED. The RPC therefore refuses it up
        // front, and says why.
        auto const result = submit(env, makeManifest(master, ephemeral, 1));
        BEAST_EXPECTS(result[jss::error] == "notEnabled", result.toStyledString());
        BEAST_EXPECT(!result.isMember(jss::engine_result));
        env.close();

        // Applied directly, preflight refuses the type itself.
        auto const tx = envelope(env, makeManifest(master, ephemeral, 1), master.id());
        {
            auto const ter = applyDirect(env, tx);
            BEAST_EXPECTS(ter == temDISABLED, transToken(ter));
        }

        // With the amendment off, the ingress fee check does not apply to the
        // transaction.
        {
            auto const ingressFee =
                checkManifestIngressFee(env.app(), *tx, env.current()->rules()).first;
            BEAST_EXPECTS(
                ingressFee == ManifestIngressFee::NotApplicable,
                std::to_string(std::to_underlying(ingressFee)));
        }

        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        BEAST_EXPECT(!env.le(keylet::manifest(ephemeral.pk())));
        if (auto const sle = env.le(master); BEAST_EXPECT(sle))
            BEAST_EXPECT(!sle->isFieldPresent(sfManifestID));
        env.require(Balance(master, XRP(1000)));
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

        // A manifest that is not a string.
        for (char const* const params :
             {R"({"manifest": {}})", R"({"manifest": []})", R"({"manifest": 7})"})
        {
            expectInvalidParams(
                env.rpc("json", "submit", params)[jss::result], "Invalid parameters.");
        }

        // Not a manifest at all.
        {
            auto const result = submit(env, "not a manifest");
            BEAST_EXPECTS(result[jss::error] == "invalidParams", result.toStyledString());
            BEAST_EXPECTS(
                result[jss::error_message].asString().starts_with("The manifest does not"),
                result.toStyledString());
        }

        // A manifest whose ephemeral signature does not check out.
        {
            auto blob = good;
            blob[blob.size() - 1] ^= 0xFF;
            auto const result = submit(env, blob);
            BEAST_EXPECTS(result[jss::error] == "invalidParams", result.toStyledString());
            BEAST_EXPECTS(
                result[jss::error_message].asString().starts_with("The manifest does not"),
                result.toStyledString());
        }

        // A uov master key with a secp256k1 signing key: the signatures check out, and no
        // manifest may carry that pair of keys.
        if (features[featureQuantumUOV])
        {
            auto const result =
                submit(env, uovMasterManifest(uovKey(1), randomKeyPair(KeyType::Secp256k1), 1));
            BEAST_EXPECTS(result[jss::error] == "invalidParams", result.toStyledString());
            BEAST_EXPECTS(
                result[jss::error_message].asString().starts_with("The manifest does not"),
                result.toStyledString());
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

        auto const& cache = env.app().getValidatorManifests();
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
        auto newer = deserializeManifest(makeManifest(master, eph2, 2));
        if (BEAST_EXPECT(newer); !newer.has_value())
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

        // A later manifest of the same validator has another transaction ID,
        // so the server submits it too.
        Account const eph3{"eph3", KeyType::Ed25519};
        auto later = deserializeManifest(makeManifest(master, eph3, 3));
        if (BEAST_EXPECT(later); !later.has_value())
            return;
        auto const laterDisposition = env.app().getValidatorManifests().applyManifest(
            std::move(*later), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(
            laterDisposition == ManifestDisposition::Accepted, to_string(laterDisposition));

        env.close();
        env.app().getJobQueue().rendezvous();
        env.close();
        env.app().getJobQueue().rendezvous();

        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 3, std::to_string(sle->getFieldU32(sfSequence)));
        }
        BEAST_EXPECT(env.le(keylet::manifest(eph3.pk())));
        BEAST_EXPECT(!env.le(keylet::manifest(eph2.pk())));
        env.require(Balance(master, XRP(1000) - drops(3 * 21'800)));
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

        auto manifest = deserializeManifest(makeManifest(master, eph1, 1));
        if (BEAST_EXPECT(manifest); !manifest.has_value())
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

        auto newer = deserializeManifest(makeManifest(master, eph2, 2));
        if (BEAST_EXPECT(newer); !newer.has_value())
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
    testPublishOnce(FeatureBitset features)
    {
        testcase("A newer cached manifest is submitted one time");
        using namespace jtx;

        // The log is captured at info severity, which is the severity of the
        // line that reports a publish. The capture gives its text when the
        // Env is destroyed.
        std::string logs;
        {
            Env env{
                *this,
                makeConfig(),
                features,
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Info};

            Account const master{"master", KeyType::Ed25519};
            Account const other{"other", KeyType::Ed25519};
            Account const eph1{"eph1", KeyType::Ed25519};
            Account const eph2{"eph2", KeyType::Ed25519};
            env.fund(XRP(1000), master, other);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            expectEngineResult(submit(env, makeManifest(other, eph2, 1)), "tesSUCCESS");
            env.close();
            trust(env, master.pk());
            env.close();

            // The cache gets a newer manifest whose signing key is the signing
            // key of `other` in the ledger, so the ledger refuses it in each
            // round.
            auto const newerBytes = makeManifest(master, eph2, 2);
            auto newer = deserializeManifest(newerBytes);
            if (BEAST_EXPECT(newer); !newer.has_value())
                return;
            auto const disposition = env.app().getValidatorManifests().applyManifest(
                std::move(*newer), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

            auto const tx = canonicalTx(env, newerBytes);
            if (!BEAST_EXPECT(tx))
                return;

            env.close();
            env.app().getJobQueue().rendezvous();

            // The transaction reached processTransaction, whose checkValidity
            // stores a flag for the ID.
            auto const flags = env.app().getHashRouter().getFlags(tx->getTransactionID());
            BEAST_EXPECTS(
                flags != HashRouterFlags::UNDEFINED, std::to_string(std::to_underlying(flags)));

            for (int round = 0; round < 2; ++round)
            {
                env.close();
                env.app().getJobQueue().rendezvous();
            }

            if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
            {
                BEAST_EXPECTS(
                    sle->getFieldU32(sfSequence) == 1,
                    std::to_string(sle->getFieldU32(sfSequence)));
            }
        }

        std::string const publish{"publishing manifest seq 2"};
        std::size_t publishes = 0;
        for (auto at = logs.find(publish); at != std::string::npos;
             at = logs.find(publish, at + publish.size()))
            ++publishes;
        BEAST_EXPECTS(publishes == 1, std::to_string(publishes));
    }

    void
    testPublishAfterRetry(FeatureBitset features)
    {
        testcase("A publication that got a retry result is submitted again");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        Account const eph3{"eph3", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        trust(env, master.pk());
        expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
        env.close();

        // The open ledger holds manifest 2 of the account and the cache
        // holds manifest 3. A ledger takes one SetManifest of an account, so
        // this open ledger gives terRETRY for manifest 3.
        expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "tesSUCCESS");
        auto const newerBytes = makeManifest(master, eph3, 3);
        auto newer = deserializeManifest(newerBytes);
        if (BEAST_EXPECT(newer); !newer.has_value())
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*newer), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        auto const tx = canonicalTx(env, newerBytes);
        if (!BEAST_EXPECT(tx))
            return;

        // A round starts and no ledger closes, so the job applies the
        // transaction to the open ledger that holds manifest 2.
        BEAST_EXPECT(env.app().getOPs().beginConsensus(env.closed()->header().hash, {}));
        env.app().getJobQueue().rendezvous();

        // The transaction reached processTransaction, whose checkValidity
        // stores a flag for the ID, and the open ledger did not take it.
        auto const flags = env.app().getHashRouter().getFlags(tx->getTransactionID());
        BEAST_EXPECTS(
            flags != HashRouterFlags::UNDEFINED, std::to_string(std::to_underlying(flags)));
        BEAST_EXPECT(!env.current()->txExists(tx->getTransactionID()));

        // The round of the first close submits the same transaction again.
        // Its job can apply it before or after the ledger of that close is
        // built. Before, it gets terRETRY again and the round of the second
        // close submits it. The third close puts it in a ledger in each
        // order.
        for (int round = 0; round < 3; ++round)
        {
            env.close();
            env.app().getJobQueue().rendezvous();
        }

        if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 3, std::to_string(sle->getFieldU32(sfSequence)));
        }
        BEAST_EXPECT(env.le(keylet::manifest(eph3.pk())));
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

        Env env{*this, makeConfig(), features};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");

        auto const& cache = env.app().getValidatorManifests();

        // The copy is in the open ledger only. Servers can differ on an open
        // ledger, so the handler does not read it.
        BEAST_EXPECT(env.le(keylet::manifest(ephemeral.pk())));
        handleNewValidation(env.app(), validation(env), "test", env.journal);
        {
            auto const resolved = cache.getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == ephemeral.pk(), keyText(resolved));
        }

        // The handler reads the copy from the last validated ledger.
        env.close();
        handleNewValidation(env.app(), validation(env), "test", env.journal);
        {
            auto const resolved = cache.getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
        }
        {
            auto const signing = cache.getSigningKey(master.pk());
            BEAST_EXPECTS(
                signing == ephemeral.pk(), signing ? keyText(*signing) : std::string{"no key"});
        }
    }

    void
    testValidationResolvesListedKey(FeatureBitset features)
    {
        testcase("A listed key that a validation resolves has no untrusted tier");
        using namespace jtx;

        // A validation is signed with a secp256k1 key only.
        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};

        // The probation tier holds 4 keys for each key of this count.
        auto config = makeConfig();
        config->maxUntrustedCount = 1;
        Env env{*this, std::move(config), features};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
        env.close();

        // No round starts after this, so the key is listed and the cache
        // holds no manifest of it.
        trust(env, master.pk());

        // A validation of the last closed ledger, as a peer sends it.
        auto const validation = std::make_shared<STValidation>(
            env.timeKeeper().now(),
            ephemeral.pk(),
            ephemeral.sk(),
            calcNodeID(master.pk()),
            [&](STValidation& v) {
                v.setFieldH256(sfLedgerHash, env.closed()->header().hash);
                v.setFieldU32(sfLedgerSequence, env.closed()->header().seq);
                v.setFlag(kVfFullValidation);
            });
        validation->setUntrusted();

        auto& cache = env.app().getValidatorManifests();
        handleNewValidation(env.app(), validation, "test", env.journal);
        {
            auto const resolved = cache.getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
        }
        BEAST_EXPECTS(cache.untrustedKeyCount() == 0, std::to_string(cache.untrustedKeyCount()));

        // The listed key holds no place in the probation tier: four keys
        // that are not listed fill it, and it refuses the fifth.
        int const probationCount = 4;
        for (int number = 0; number <= probationCount; ++number)
        {
            Account const stranger{"stranger" + std::to_string(number), KeyType::Ed25519};
            Account const strangerEphemeral{
                "strangerEphemeral" + std::to_string(number), KeyType::Ed25519};
            auto manifest = deserializeManifest(makeManifest(stranger, strangerEphemeral, 1));
            if (BEAST_EXPECT(manifest); !manifest.has_value())
                return;
            auto const disposition =
                cache.applyManifest(std::move(*manifest), ManifestRateLimitCapPolicy::Capped);
            auto const expected = number < probationCount ? ManifestDisposition::AcceptedProbation
                                                          : ManifestDisposition::UntrustedCapacity;
            BEAST_EXPECTS(disposition == expected, to_string(disposition));
        }
        {
            auto const resolved = cache.getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
        }
    }

    void
    testPeerRelayBeforeActivation(FeatureBitset features)
    {
        testcase("A relayed envelope before activation is not marked bad");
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

        // The canonical envelope can verify after activation, so the ID is
        // not marked bad. This server cannot use it, so the peer gets the
        // charge for useless data.
        relay(env, *peer, *tx);
        if (!BEAST_EXPECTS(peer->charges().size() == 1, std::to_string(peer->charges().size())))
            return;
        BEAST_EXPECTS(
            peer->charges().back() == resource::kFeeUselessData, peer->charges().back().toString());
        BEAST_EXPECT(!any(router.getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));

        // An envelope that is not canonical can never verify, so it is an
        // invalid signature.
        relay(env, *peer, *junk);
        if (!BEAST_EXPECTS(peer->charges().size() == 2, std::to_string(peer->charges().size())))
            return;
        BEAST_EXPECTS(
            peer->charges().back() == resource::kFeeInvalidSignature,
            peer->charges().back().toString());
        BEAST_EXPECT(any(router.getFlags(junk->getTransactionID()) & HashRouterFlags::BAD));
    }

    void
    testPeerRelayBlocked(FeatureBitset features)
    {
        testcase("A relayed envelope on an amendment blocked server is not charged");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const tx = envelope(env, makeManifest(master, ephemeral, 1), master.id());
        auto const peer = makeCapturePeer(env);
        env.app().getOPs().setAmendmentBlocked();

        // The server has no base fee that it can trust, so it cannot judge
        // the Fee. That is the state of this server, not a fault of the peer.
        relay(env, *peer, *tx);
        BEAST_EXPECTS(peer->charges().empty(), std::to_string(peer->charges().size()));
        BEAST_EXPECT(!any(
            env.app().getHashRouter().getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));
        BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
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
            // The entry holds the domain that the master key signed.
            if (!BEAST_EXPECT(sle->isFieldPresent(sfDomain)))
                return;
            BEAST_EXPECTS(sle->at(sfDomain) == makeSlice(domain), strHex(sle->at(sfDomain)));
            expectSignedFields(*sle, manifest);
        }

        // The manifest that the fields of the entry make verifies, and it has
        // the bytes that the keys signed.
        ManifestCache cache;
        auto const accepted = applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
        BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        auto const raw = cache.getRawManifest(master.pk());
        BEAST_EXPECT(raw);
        if (!raw)
            return;
        BEAST_EXPECTS(raw->second == manifest, strHex(raw->second));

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
        BEAST_EXPECT(!byMaster->isFieldPresent(sfSignature));
        expectSignedFields(*byMaster, revocation);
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

        // The manifest that the fields of the entry make verifies, and it has
        // the bytes that the master key signed.
        ManifestCache cache;
        auto const accepted = applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
        BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        BEAST_EXPECT(cache.revoked(master.pk()));
        auto const raw = cache.getRawManifest(master.pk());
        BEAST_EXPECT(raw);
        if (!raw)
            return;
        BEAST_EXPECTS(raw->second == revocation, strHex(raw->second));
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
    testSigningKeyAtFullProbation(FeatureBitset)
    {
        testcase("A signing key resolves from the ledger at a full probation tier");
        using namespace jtx;

        // The probation tier holds 4 keys for each key of this count.
        ManifestCache cache{beast::Journal{beast::Journal::getNullSink()}, 1};
        for (int number = 0; number < 4; ++number)
        {
            Account const stranger{"stranger" + std::to_string(number), KeyType::Ed25519};
            Account const strangerEphemeral{
                "strangerEphemeral" + std::to_string(number), KeyType::Ed25519};
            auto manifest = deserializeManifest(makeManifest(stranger, strangerEphemeral, 1));
            if (BEAST_EXPECT(manifest); !manifest.has_value())
                return;
            auto const disposition =
                cache.applyManifest(std::move(*manifest), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(
                disposition == ManifestDisposition::AcceptedProbation, to_string(disposition));
        }

        // The ledger holds the signing copy of the manifest of `master`.
        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        auto const sle = manifestCopy(
            keylet::manifest(ephemeral.pk()),
            master,
            makeManifest(master, ephemeral, 1),
            keylet::manifest(master.pk()).key);
        ManifestLedgerReader const reader = [&](Keylet const&) {
            return std::shared_ptr<SLE const>{sle};
        };

        auto const resolved = cache.applyLedgerSigningKey(reader, 5, ephemeral.pk());
        BEAST_EXPECTS(resolved == master.pk(), keyText(resolved));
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
            auto const accepted = cache.applyLedger(reader, masterKeys).accepted;
            BEAST_EXPECTS(accepted == 0, name + ": " + std::to_string(accepted));
        };

        // The ledger holds no entry at the keylet.
        expectNotApplied([](Keylet const&) { return std::shared_ptr<SLE const>{}; }, "no entry");

        // The entry at the keylet is of another type.
        ManifestLedgerReader const rootReader = [&](Keylet const&) -> std::shared_ptr<SLE const> {
            return std::make_shared<SLE>(keylet::account(master.id()));
        };
        expectNotApplied(rootReader, "account root");
        BEAST_EXPECT(!cache.applyLedgerSigningKey(rootReader, 5, ephemeral.pk()));

        // A Manifest entry whose sfMasterSignature the master key did not
        // make gives a manifest that does not verify: the empty value that
        // the entry template gives, and other bytes of the length of a
        // signature. Each has its own cache, because a cache does not read a
        // refused sequence of a key again.
        for (auto const& signature : {Blob{}, Blob(64, 0x01)})
        {
            auto const unsignedCopy = manifestCopy(
                keylet::manifest(master.pk()),
                master,
                makeManifest(master, ephemeral, 1),
                keylet::manifest(ephemeral.pk()).key);
            unsignedCopy->at(sfMasterSignature) = makeSlice(signature);
            ManifestLedgerReader const unsignedReader = [&](Keylet const&) {
                return std::shared_ptr<SLE const>{unsignedCopy};
            };
            auto const name = "master signature of " + std::to_string(signature.size()) + " bytes";

            ManifestCache unverified;
            auto const accepted = unverified.applyLedger(unsignedReader, masterKeys).accepted;
            BEAST_EXPECTS(accepted == 0, name + ": " + std::to_string(accepted));
            BEAST_EXPECTS(
                !unverified.applyLedgerSigningKey(unsignedReader, 5, ephemeral.pk()), name);
            BEAST_EXPECTS(!unverified.getSequence(master.pk()), name);
            auto const resolved = unverified.getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == ephemeral.pk(), name + ": " + keyText(resolved));
        }

        // A Manifest entry whose fields make no manifest: the sequence 1 is
        // not that of a revocation, and the entry has no sfSigningPubKey. It
        // has its own cache, for the same reason.
        auto const partial = manifestCopy(
            keylet::manifest(master.pk()),
            master,
            makeManifest(master, ephemeral, 1),
            keylet::manifest(ephemeral.pk()).key);
        partial->at(~sfSigningPubKey) = std::nullopt;
        ManifestLedgerReader const partialReader = [&](Keylet const&) {
            return std::shared_ptr<SLE const>{partial};
        };
        {
            ManifestCache unparsed;
            auto const accepted = unparsed.applyLedger(partialReader, masterKeys).accepted;
            BEAST_EXPECTS(accepted == 0, "entry without a manifest: " + std::to_string(accepted));
            BEAST_EXPECT(!unparsed.applyLedgerSigningKey(partialReader, 5, ephemeral.pk()));
            BEAST_EXPECT(!unparsed.getSequence(master.pk()));
            auto const resolved = unparsed.getMasterKey(ephemeral.pk());
            BEAST_EXPECTS(resolved == ephemeral.pk(), toBase58(TokenType::NodePublic, resolved));
        }

        BEAST_EXPECT(!cache.getSequence(master.pk()));

        // The entry of the closed ledger is applied one time. The second read
        // finds the sequence that the cache already holds.
        ManifestLedgerReader const ledgerReader = [&](Keylet const& k) {
            return env.closed()->read(k);
        };
        {
            auto const accepted = cache.applyLedger(ledgerReader, masterKeys).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        expectNotApplied(ledgerReader, "entry already applied");
        {
            auto const sequence = cache.getSequence(master.pk());
            BEAST_EXPECTS(
                sequence == 1u, sequence ? std::to_string(*sequence) : std::string{"no sequence"});
        }

        // A reader that gives the master copy of `manifest` of `listed`.
        Account const listed{"listed", KeyType::Ed25519};
        Account const held{"held", KeyType::Ed25519};
        Account const shared{"shared", KeyType::Ed25519};
        Account const fresh{"fresh", KeyType::Ed25519};
        auto const entryReader = [&](std::string const& manifest) {
            auto const sle =
                manifestCopy(keylet::manifest(listed.pk()), listed, manifest, std::nullopt);
            return ManifestLedgerReader{
                [sle](Keylet const&) { return std::shared_ptr<SLE const>{sle}; }};
        };
        auto const holds = [&](ManifestCache& into, std::string const& manifest) {
            auto parsed = deserializeManifest(manifest);
            return parsed &&
                into.applyManifest(std::move(*parsed), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted;
        };
        HashSet<PublicKey> const listedKeys{listed.pk()};
        auto const sequenceOf = [&](ManifestCache const& from) {
            return sequenceText(from.getSequence(listed.pk()));
        };

        // The cache refuses the copy with sequence 1, because its signing key
        // is the signing key of `held`. A refused copy is remembered for its
        // sequence only, so the copy with sequence 2 is applied.
        {
            ManifestCache refusing;
            BEAST_EXPECT(holds(refusing, makeManifest(held, shared, 1)));
            auto const refused =
                refusing.applyLedger(entryReader(makeManifest(listed, shared, 1)), listedKeys);
            BEAST_EXPECTS(refused.accepted == 0, std::to_string(refused.accepted));
            auto const applied =
                refusing.applyLedger(entryReader(makeManifest(listed, fresh, 2)), listedKeys);
            BEAST_EXPECTS(applied.accepted == 1, std::to_string(applied.accepted));
            BEAST_EXPECTS(refusing.getSequence(listed.pk()) == 2u, sequenceOf(refusing));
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
            auto const accepted =
                cache.applyLedger(reader, HashSet<PublicKey>{other.pk()}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(master.pk()));
        BEAST_EXPECT(!cache.getSequence(other.pk()));

        // The same entry under its own key is applied.
        {
            auto const accepted =
                cache.applyLedger(reader, HashSet<PublicKey>{master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }

        // The same rule for a uov master, which the ledger stores under its
        // reference.
        auto const& uovMaster = uovKey(0);
        auto const& uovOther = uovKey(1);
        jtx::fundMasterAccount(env, uovMaster.reference, "uov master");
        expectEngineResult(submit(env, uovMasterManifest(uovMaster, uovKey(2), 1)), "tesSUCCESS");
        env.close();

        ManifestLedgerReader const uovReader = [&](Keylet const&) {
            return env.closed()->read(keylet::manifest(uovMaster.reference));
        };
        {
            auto const accepted =
                cache.applyLedger(uovReader, HashSet<PublicKey>{uovOther.reference}).accepted;
            BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        }
        BEAST_EXPECT(!cache.getSequence(uovMaster.reference));
        BEAST_EXPECT(!cache.getSequence(uovOther.reference));
        {
            auto const accepted =
                cache.applyLedger(uovReader, HashSet<PublicKey>{uovMaster.reference}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
    }

    void
    testValidationBeforeActivation(FeatureBitset features)
    {
        testcase("A validation resolves no signing key before activation");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};

        // The validated ledger of a server holds the signing copy of a
        // manifest, which no transaction wrote. Returns the master key that
        // the cache gives for the signing key after a validation that the
        // signing key signed.
        auto const resolved = [&](FeatureBitset amendments) -> PublicKey {
            Env env{*this, makeConfig(), amendments};
            env.close();

            auto const ledger = nextLedgerWith(
                env,
                manifestCopy(
                    keylet::manifest(ephemeral.pk()),
                    master,
                    makeManifest(master, ephemeral, 1),
                    keylet::manifest(master.pk()).key));
            auto& ledgerMaster = env.app().getLedgerMaster();
            ledgerMaster.checkAccept(ledger);
            BEAST_EXPECT(ledgerMaster.getValidatedLedger() == ledger);

            auto const val = std::make_shared<STValidation>(
                env.timeKeeper().now(),
                ephemeral.pk(),
                ephemeral.sk(),
                calcNodeID(master.pk()),
                [&](STValidation& v) {
                    v.setFieldH256(sfLedgerHash, ledger->header().hash);
                    v.setFieldU32(sfLedgerSequence, ledger->header().seq);
                    v.setFlag(kVfFullValidation);
                });
            val->setUntrusted();
            handleNewValidation(env.app(), val, "test", env.journal);
            return env.app().getValidatorManifests().getMasterKey(ephemeral.pk());
        };

        // With OnChainManifests the handler takes the master key from the
        // entry.
        {
            auto const key = resolved(features);
            BEAST_EXPECTS(key == master.pk(), keyText(key));
        }

        // Without OnChainManifests the handler does not read the entry.
        {
            auto const key = resolved(features - featureOnChainManifests);
            BEAST_EXPECTS(key == ephemeral.pk(), keyText(key));
        }
    }

    void
    testValidationNoValidatedLedger(FeatureBitset features)
    {
        testcase("A validation resolves no signing key with no validated ledger");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};
        Account const validator{"validator", KeyType::Ed25519};

        // The server gets no validation from the validator that it trusts,
        // so it validates no ledger.
        TempDir const databases;
        Env env{*this, networkModeConfig(databases, validator.pk()), features};

        // The last closed ledger holds the signing copy of a manifest.
        auto const ledger = nextLedgerWith(
            env,
            manifestCopy(
                keylet::manifest(ephemeral.pk()),
                master,
                makeManifest(master, ephemeral, 1),
                keylet::manifest(master.pk()).key));
        auto& ledgerMaster = env.app().getLedgerMaster();
        ledgerMaster.switchLCL(ledger);
        BEAST_EXPECT(ledgerMaster.getClosedLedger() == ledger);
        BEAST_EXPECT(!ledgerMaster.getValidatedLedger());

        auto const val = std::make_shared<STValidation>(
            env.timeKeeper().now(),
            ephemeral.pk(),
            ephemeral.sk(),
            calcNodeID(master.pk()),
            [&](STValidation& v) {
                v.setFieldH256(sfLedgerHash, ledger->header().hash);
                v.setFieldU32(sfLedgerSequence, ledger->header().seq);
                v.setFlag(kVfFullValidation);
            });
        val->setUntrusted();
        handleNewValidation(env.app(), val, "test", env.journal);

        // The handler reads the validated ledger only, so the signing key
        // stays its own master key.
        auto const key = env.app().getValidatorManifests().getMasterKey(ephemeral.pk());
        BEAST_EXPECTS(key == ephemeral.pk(), keyText(key));
    }

    void
    testPublishNoAccount(FeatureBitset features)
    {
        testcase("A master copy with no account is not published");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const validator{"validator", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        Account const newerEphemeral{"newerEphemeral", KeyType::Ed25519};

        trust(env, validator.pk());
        env.close();

        auto held = deserializeManifest(makeManifest(validator, newerEphemeral, 2));
        if (BEAST_EXPECT(held); !held.has_value())
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*held), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // The transaction that a round would submit for the held manifest.
        auto const tx = canonicalTx(env, makeManifest(validator, newerEphemeral, 2));
        if (!BEAST_EXPECT(tx))
            return;

        // The last closed ledger holds the master copy of an older manifest
        // of the validator, and no AccountRoot of the validator. No
        // transaction builds such a ledger. The open ledger follows it.
        auto const ledger = nextLedgerWith(
            env,
            manifestCopy(
                keylet::manifest(validator.pk()),
                validator,
                makeManifest(validator, ephemeral, 1),
                keylet::manifest(ephemeral.pk()).key));
        auto& ledgerMaster = env.app().getLedgerMaster();
        ledgerMaster.storeLedger(ledger);
        ledgerMaster.switchLCL(ledger);
        {
            OrderedTxs retries{UInt256{}};
            env.app().getOpenLedger().accept(
                env.app(),
                ledger->rules(),
                ledger,
                OrderedTxs{UInt256{}},
                false,
                retries,
                TapNone,
                "test");
        }

        // The round of this close finds the held manifest newer than the
        // master copy. No account can pay, so it submits nothing.
        env.close();
        env.app().getJobQueue().rendezvous();

        auto const flags = env.app().getHashRouter().getFlags(tx->getTransactionID());
        BEAST_EXPECTS(
            flags == HashRouterFlags::UNDEFINED, std::to_string(std::to_underlying(flags)));
        BEAST_EXPECT(!env.le(keylet::account(validator.id())));
        if (auto const sle = env.le(keylet::manifest(validator.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
        }
    }

    void
    testPublishNoCanonicalFee(FeatureBitset features)
    {
        testcase("A newer cached manifest is not published with a base fee of zero");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};

        // The log is captured at info severity, which is the severity of the
        // line that reports a publish. The capture gives its text when the
        // Env is destroyed.
        std::string logs;
        {
            Env env{
                *this,
                makeConfig(0),
                features,
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Info};
            BEAST_EXPECTS(
                env.current()->fees().base == XRPAmount{0}, to_string(env.current()->fees().base));

            env.fund(XRP(1000), master);
            trust(env, master.pk());
            env.close();

            auto newer = deserializeManifest(makeManifest(master, eph2, 2));
            if (BEAST_EXPECT(newer); !newer.has_value())
                return;
            auto const disposition = env.app().getValidatorManifests().applyManifest(
                std::move(*newer), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

            // The last closed ledger holds the master copy of an older
            // manifest of the validator. With a base fee of zero no
            // transaction writes it: the ledger got it before the fee
            // setting changed, or from peers. The open ledger follows it.
            auto const ledger = nextLedgerWith(
                env,
                manifestCopy(
                    keylet::manifest(master.pk()),
                    master,
                    makeManifest(master, eph1, 1),
                    keylet::manifest(eph1.pk()).key));
            auto& ledgerMaster = env.app().getLedgerMaster();
            ledgerMaster.storeLedger(ledger);
            ledgerMaster.switchLCL(ledger);
            {
                OrderedTxs retries{UInt256{}};
                env.app().getOpenLedger().accept(
                    env.app(),
                    ledger->rules(),
                    ledger,
                    OrderedTxs{UInt256{}},
                    false,
                    retries,
                    TapNone,
                    "test");
            }

            // The round of this close finds the held manifest newer than the
            // master copy. No transaction has a canonical Fee, so the round
            // submits nothing, and the next round starts as well.
            env.close();
            env.app().getJobQueue().rendezvous();
            env.close();
            env.app().getJobQueue().rendezvous();

            if (auto const sle = env.le(keylet::manifest(master.pk())); BEAST_EXPECT(sle))
            {
                BEAST_EXPECTS(
                    sle->getFieldU32(sfSequence) == 1,
                    std::to_string(sle->getFieldU32(sfSequence)));
            }
            BEAST_EXPECT(!env.le(keylet::manifest(eph2.pk())));
            env.require(Balance(master, XRP(1000)));
        }

        BEAST_EXPECTS(!logs.contains("publishing manifest seq"), logs);
    }

    void
    testTxFromBytes(FeatureBitset)
    {
        testcase("The transaction for the bytes of a manifest");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        auto const manifest = makeManifest(master, ephemeral, 1);
        beast::Journal const journal{beast::Journal::getNullSink()};

        // The bytes of a manifest give its transaction.
        {
            auto const tx = makeSetManifestTx(
                makeSlice(manifest), kManifestTestNetworkID, 5, XRPAmount{10}, journal);
            if (BEAST_EXPECT(tx); !tx.has_value())
                return;
            BEAST_EXPECTS((*tx)[sfAccount] == master.id(), to_string((*tx)[sfAccount]));
            BEAST_EXPECTS((*tx)[sfSequence] == 5, std::to_string((*tx)[sfSequence]));
            // 10 * (100 + 10 * 208)
            auto const fee = (*tx)[sfFee].xrp();
            BEAST_EXPECTS(fee == XRPAmount{21'800}, to_string(fee));
            auto const carried = strHex(manifestOf(*tx).getSerializer().slice());
            BEAST_EXPECTS(carried == strHex(manifest), carried);
        }

        // Bytes that do not parse as a manifest give no transaction. One
        // byte is missing here.
        BEAST_EXPECT(!makeSetManifestTx(
            makeSlice(manifest.substr(0, manifest.size() - 1)),
            kManifestTestNetworkID,
            5,
            XRPAmount{10},
            journal));

        // A base fee with no canonical Fee gives no transaction: 2.18e17
        // drops is more than the 1e17 drops that exist.
        BEAST_EXPECT(!makeSetManifestTx(
            makeSlice(manifest),
            kManifestTestNetworkID,
            5,
            XRPAmount{100'000'000'000'000},
            journal));
    }

    void
    testHeldManifestTx(FeatureBitset)
    {
        testcase("The transaction for the manifest that a cache holds");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        auto const serialized = makeManifest(master, ephemeral, 7);
        beast::Journal const journal{beast::Journal::getNullSink()};

        ManifestCache cache;
        auto manifest = deserializeManifest(serialized);
        if (BEAST_EXPECT(manifest); !manifest.has_value())
            return;
        auto const disposition =
            cache.applyManifest(std::move(*manifest), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // A key with a held manifest gives the sequence of the manifest and
        // the transaction, which carries the account sequence it is built
        // with.
        {
            auto const built = makeHeldManifestTx(
                cache, master.pk(), kManifestTestNetworkID, 9, XRPAmount{10}, journal);
            if (BEAST_EXPECT(built); !built.has_value())
                return;
            BEAST_EXPECTS(built->first == 7, std::to_string(built->first));
            BEAST_EXPECTS(
                built->second[sfSequence] == 9, std::to_string(built->second[sfSequence]));
            auto const carried = strHex(manifestOf(built->second).getSerializer().slice());
            BEAST_EXPECTS(carried == strHex(serialized), carried);
        }

        // A key that the cache holds no manifest for gives nothing.
        BEAST_EXPECT(!makeHeldManifestTx(
            cache, other.pk(), kManifestTestNetworkID, 9, XRPAmount{10}, journal));

        // A base fee with no canonical Fee gives nothing.
        BEAST_EXPECT(!makeHeldManifestTx(
            cache, master.pk(), kManifestTestNetworkID, 9, XRPAmount{0}, journal));
    }

    void
    testHeldNewerMasterCopyOnly(FeatureBitset features)
    {
        testcase("A held newer manifest is reported only for a master copy");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const validator{"validator", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        Account const otherEphemeral{"otherEphemeral", KeyType::Ed25519};
        env.fund(XRP(1000), other);
        env.close();

        // The signing key of the manifest of `other` is the master key of
        // `validator`, so the entry at the key of `validator` is the signing
        // copy of `other`.
        expectEngineResult(submit(env, makeManifest(other, validator, 1)), "tesSUCCESS");
        env.close();

        ManifestCache cache;
        ManifestLedgerReader const reader = [&](Keylet const& k) { return env.closed()->read(k); };
        auto const hold = [&](std::string const& manifest) {
            auto parsed = deserializeManifest(manifest);
            if (!BEAST_EXPECT(parsed))
                return;
            auto const disposition =
                cache.applyManifest(std::move(*parsed), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
        };

        // The cache holds a manifest of `validator` with a higher sequence
        // than the entry at its key. The entry is not a manifest of
        // `validator`, so the cache does not report the key.
        hold(makeManifest(validator, ephemeral, 2));
        {
            auto const found = cache.applyLedger(reader, HashSet<PublicKey>{validator.pk()});
            BEAST_EXPECTS(found.heldNewer.empty(), std::to_string(found.heldNewer.size()));
            BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
        }

        // The entry at the key of `other` is its master copy, so the cache
        // reports the key when it holds a newer manifest of `other`.
        hold(makeManifest(other, otherEphemeral, 2));
        {
            auto const found = cache.applyLedger(reader, HashSet<PublicKey>{other.pk()});
            BEAST_EXPECT(found.heldNewer == std::vector<PublicKey>{other.pk()});
            BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
        }
    }

    void
    testPublishSigningCopyOfOther(FeatureBitset features)
    {
        testcase("A signing copy of another account at a trusted key is not published");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const validator{"validator", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), validator, other);
        env.close();

        // The entry at the key of the trusted validator is the signing copy
        // of `other`.
        trust(env, validator.pk());
        expectEngineResult(submit(env, makeManifest(other, validator, 1)), "tesSUCCESS");
        env.close();

        auto held = deserializeManifest(makeManifest(validator, ephemeral, 2));
        if (BEAST_EXPECT(held); !held.has_value())
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*held), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // The transaction that a round would submit for the held manifest.
        auto const tx = canonicalTx(env, makeManifest(validator, ephemeral, 2));
        if (!BEAST_EXPECT(tx))
            return;

        env.close();
        env.app().getJobQueue().rendezvous();
        env.close();

        // The transaction did not reach processTransaction, whose
        // checkValidity stores a flag for the ID.
        auto const flags = env.app().getHashRouter().getFlags(tx->getTransactionID());
        BEAST_EXPECTS(
            flags == HashRouterFlags::UNDEFINED, std::to_string(std::to_underlying(flags)));

        // The validator has no Manifest entry, and the entries of `other`
        // are as they were.
        BEAST_EXPECT(!env.le(keylet::account(validator.id()))->isFieldPresent(sfManifestID));
        BEAST_EXPECT(!env.le(keylet::manifest(ephemeral.pk())));
        env.require(Balance(validator, XRP(1000)));
        if (auto const sle = env.le(keylet::manifest(validator.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getAccountID(sfAccount) == other.id(),
                to_string(sle->getAccountID(sfAccount)));
        }
        if (auto const sle = env.le(keylet::manifest(other.pk())); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
        }
        // 10 * (100 + 10 * 208)
        env.require(Balance(other, XRP(1000) - drops(21'800)));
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
    testSecp256k1Keys(FeatureBitset features)
    {
        testcase("secp256k1 keys");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Secp256k1};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};
        env.fund(XRP(1000), master);
        env.close();

        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
        env.close();

        // Each copy points at the other.
        auto const byMaster = env.le(keylet::manifest(master.pk()));
        auto const byEphemeral = env.le(keylet::manifest(ephemeral.pk()));
        if (!BEAST_EXPECT(byMaster))
            return;
        if (!BEAST_EXPECT(byEphemeral))
            return;
        BEAST_EXPECTS(
            byMaster->getFieldH256(sfManifestID) == keylet::manifest(ephemeral.pk()).key,
            to_string(byMaster->getFieldH256(sfManifestID)));
        BEAST_EXPECTS(
            byEphemeral->getFieldH256(sfManifestID) == keylet::manifest(master.pk()).key,
            to_string(byEphemeral->getFieldH256(sfManifestID)));

        // The manifest built from the entry passes both signature checks.
        auto& cache = env.app().getValidatorManifests();
        {
            auto const accepted =
                applyLedgerManifests(cache, *env.closed(), {master.pk()}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
        }
        BEAST_EXPECTS(
            cache.getSigningKey(master.pk()) == ephemeral.pk(),
            keyText(cache.getSigningKey(master.pk())));
    }

    void
    testReplayInOpenLedger(FeatureBitset features)
    {
        testcase("Replay in the same open ledger");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        // The second copy has the transaction ID of the first, which is
        // already in the open ledger.
        auto const manifest = makeManifest(master, ephemeral, 1);
        expectEngineResult(submit(env, manifest), "tesSUCCESS");
        expectEngineResult(submit(env, manifest), "tefALREADY");
        env.close();

        // The fee is paid one time: 10 * (100 + 10 * 208)
        env.require(Balance(master, XRP(1000) - drops(21'800)));
    }

    void
    testAccountTxnID(FeatureBitset features)
    {
        testcase("AccountTxnID is unchanged");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        env(fset(master, asfAccountTxnID));
        env(noop(master));
        env.close();

        auto const before = env.le(master);
        if (!BEAST_EXPECT(before) || !BEAST_EXPECT(before->isFieldPresent(sfAccountTxnID)))
            return;
        auto const lastSigned = before->at(sfAccountTxnID);

        // The account does not sign the SetManifest, so the field keeps the ID
        // of the last transaction that the account signed.
        expectEngineResult(submit(env, makeManifest(master, ephemeral, 1)), "tesSUCCESS");
        env.close();
        BEAST_EXPECT(env.le(keylet::manifest(master.pk())));

        auto const after = env.le(master);
        if (!BEAST_EXPECT(after) || !BEAST_EXPECT(after->isFieldPresent(sfAccountTxnID)))
            return;
        BEAST_EXPECTS(
            after->at(sfAccountTxnID) == lastSigned, to_string(after->at(sfAccountTxnID)));

        auto next = noop(master);
        next[sfAccountTxnID.jsonName] = to_string(lastSigned);
        env(next);
        env.close();
    }

    void
    testClosedLedgerFee(FeatureBitset features)
    {
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};

        // The envelope consumes no sequence, so a result that claims a fee
        // and changes nothing else would claim again in each later ledger.
        {
            testcase("Closed ledger: balance below the fee");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();
            env(noop(master), Fee(XRP(1000) - drops(100)));
            env.close();
            env.require(Balance(master, drops(100)));

            // The fee is 10 * (100 + 10 * 208) = 21'800 drops.
            auto const tx = envelope(env, makeManifest(master, ephemeral, 1), master.id());
            auto const result = applyClosed(env, *tx);
            BEAST_EXPECTS(result.ter == terINSUF_FEE_B, transToken(result.ter));
            BEAST_EXPECT(!result.applied);
            BEAST_EXPECTS(result.balance == XRPAmount{100}, to_string(result.balance));
        }

        // A tel result is for the open ledger of this server only.
        {
            testcase("Closed ledger: fee mismatch");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            auto const tx =
                envelope(env, makeManifest(master, ephemeral, 1), master.id(), [](STObject& obj) {
                    obj.setFieldAmount(sfFee, XRPAmount{1});
                });
            auto const result = applyClosed(env, *tx);
            BEAST_EXPECTS(result.ter == tefFAILURE, transToken(result.ter));
            BEAST_EXPECT(!result.applied);
            BEAST_EXPECTS(result.balance == XRPAmount{1'000'000'000}, to_string(result.balance));
        }
    }

    void
    testOnePerLedger(FeatureBitset features)
    {
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};

        {
            testcase("One ledger: a second manifest of the account waits");

            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "terRETRY");
            env.close();

            // The ledger that closed holds the first manifest only, and the
            // account paid for one: 10 * (100 + 10 * 208).
            auto const closed = env.closed();
            auto const sle = closed->read(keylet::manifest(master.pk()));
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
            BEAST_EXPECT(closed->exists(keylet::manifest(eph1.pk())));
            BEAST_EXPECT(!closed->exists(keylet::manifest(eph2.pk())));
            auto const root = closed->read(keylet::account(master.id()));
            if (!BEAST_EXPECT(root))
                return;
            BEAST_EXPECTS(
                root->getFieldAmount(sfBalance) == XRP(1000) - drops(21'800),
                to_string(root->getFieldAmount(sfBalance)));
        }

        // A closed ledger threads each copy to its own sequence, which is the
        // sequence of the view that the second manifest is applied to.
        {
            testcase("One ledger: a second manifest waits in a closed ledger");

            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            auto const first = envelope(env, makeManifest(master, eph1, 1), master.id());
            auto const second = envelope(env, makeManifest(master, eph2, 2), master.id());

            auto const next = std::make_shared<Ledger>(
                *env.app().getLedgerMaster().getClosedLedger(),
                env.app().getTimeKeeper().closeTime());
            OpenView view{next.get()};
            auto const firstResult = xrpl::apply(env.app(), view, *first, TapNone, env.journal);
            BEAST_EXPECTS(firstResult.ter == tesSUCCESS, transToken(firstResult.ter));
            BEAST_EXPECT(firstResult.applied);
            auto const secondResult = xrpl::apply(env.app(), view, *second, TapNone, env.journal);
            BEAST_EXPECTS(secondResult.ter == terRETRY, transToken(secondResult.ter));
            BEAST_EXPECT(!secondResult.applied);

            // The view holds the first manifest only.
            auto const sle = view.read(keylet::manifest(master.pk()));
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
            BEAST_EXPECT(view.exists(keylet::manifest(eph1.pk())));
            BEAST_EXPECT(!view.exists(keylet::manifest(eph2.pk())));
        }

        {
            testcase("One ledger: a revocation does not wait");

            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            expectEngineResult(
                submit(env, makeManifest(master, eph1, std::numeric_limits<std::uint32_t>::max())),
                "tesSUCCESS");
            env.close();

            auto const closed = env.closed();
            auto const sle = closed->read(keylet::manifest(master.pk()));
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 0xFFFFFFFF,
                std::to_string(sle->getFieldU32(sfSequence)));
            BEAST_EXPECT(!closed->exists(keylet::manifest(eph1.pk())));
        }
    }

    void
    testVerdictAcrossActivation(FeatureBitset features)
    {
        testcase("Verdict before activation is not cached");
        using namespace jtx;

        Env env{*this, makeConfig(), features - featureOnChainManifests};

        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(1000), master);
        env.close();

        auto const tx = envelope(env, makeManifest(master, ephemeral, 1), master.id());
        auto const id = tx->getTransactionID();
        auto& router = env.app().getHashRouter();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();
        auto const validity = [&] {
            return checkValidity(router, *tx, env.current()->rules(), networkID).first;
        };
        auto const validityText = [](Validity value) {
            return std::to_string(std::to_underlying(value));
        };
        auto const statusText = [](TransStatus value) {
            return std::to_string(std::to_underlying(value));
        };

        // Before activation the envelope has no authority, so every check
        // refuses it. None of them may leave a verdict against its ID.
        {
            auto const before = validity();
            BEAST_EXPECTS(before == Validity::SigBad, validityText(before));
        }
        {
            auto const result = submit(env, tx);
            BEAST_EXPECTS(result[jss::error] == "invalidTransaction", result.toStyledString());
        }

        std::string reason;
        auto transaction = std::make_shared<Transaction>(tx, reason, env.app());
        env.app().getOPs().processTransaction(transaction, false, true, NetworkOPs::FailHard::No);
        BEAST_EXPECTS(
            transaction->getStatus() == TransStatus::INVALID, statusText(transaction->getStatus()));
        BEAST_EXPECT(!any(router.getFlags(id) & HashRouterFlags::BAD));

        // A non-canonical SetManifest can never verify, so it takes the
        // ordinary path before activation: its bad verdict is cached.
        auto const junk =
            envelope(env, makeManifest(master, ephemeral, 1), master.id(), [](STObject& obj) {
                obj.setFieldU32(sfSourceTag, 1);
            });
        BEAST_EXPECT(!isSetManifestBeforeActivation(*junk, env.current()->rules(), networkID));
        {
            auto const refusal =
                checkIngressValidity(env.app(), *tx, env.current()->rules()).refusal;
            BEAST_EXPECTS(
                refusal == IngressRefusal::BeforeActivation,
                std::to_string(std::to_underlying(refusal)));
        }
        {
            auto const refusal =
                checkIngressValidity(env.app(), *junk, env.current()->rules()).refusal;
            BEAST_EXPECTS(
                refusal == IngressRefusal::Invalid, std::to_string(std::to_underlying(refusal)));
        }
        {
            auto const junkValidity =
                checkValidity(router, *junk, env.current()->rules(), networkID).first;
            BEAST_EXPECTS(junkValidity == Validity::SigBad, validityText(junkValidity));
        }
        auto junkTransaction = std::make_shared<Transaction>(junk, reason, env.app());
        env.app().getOPs().processTransaction(
            junkTransaction, false, true, NetworkOPs::FailHard::No);
        BEAST_EXPECTS(
            junkTransaction->getStatus() == TransStatus::INVALID,
            statusText(junkTransaction->getStatus()));
        BEAST_EXPECT(any(router.getFlags(junk->getTransactionID()) & HashRouterFlags::BAD));
        BEAST_EXPECT(isSetManifestBeforeActivation(*tx, env.current()->rules(), networkID));

        env.enableFeature(featureOnChainManifests);
        env.close();

        // The same transaction ID verifies and applies once the amendment is
        // enabled.
        {
            auto const after = validity();
            BEAST_EXPECTS(after == Validity::Valid, validityText(after));
        }
        expectEngineResult(submit(env, tx), "tesSUCCESS");
        env.close();
        BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
    }

    // The index of each entry that account_objects lists for `account` in the
    // open ledger.
    static std::set<std::string>
    accountObjects(jtx::Env& env, jtx::Account const& account, bool deletionBlockersOnly)
    {
        json::Value params;
        params[jss::account] = account.human();
        if (deletionBlockersOnly)
            params[jss::deletion_blockers_only] = true;
        auto const result = env.rpc("json", "account_objects", to_string(params))[jss::result];
        std::set<std::string> indexes;
        for (auto const& object : result[jss::account_objects])
            indexes.insert(object[jss::index].asString());
        return indexes;
    }

    // Checks that `account` owns the Manifest entries at `keys` and nothing
    // else: its owner count, the owner directory page that each entry names,
    // and both forms of account_objects.
    void
    expectOwned(
        jtx::Env& env,
        jtx::Account const& account,
        std::vector<Keylet> const& keys,
        std::source_location const location = std::source_location::current())
    {
        auto const check = [&](bool condition, std::string const& reason) {
            expect(condition, reason, location.file_name(), location.line());
        };

        check(
            env.ownerCount(account) == keys.size(),
            "owner count " + std::to_string(env.ownerCount(account)));

        // Of the Manifest entries, only a revocation blocks the deletion of
        // its account.
        std::set<std::string> expected;
        std::set<std::string> revocations;
        for (auto const& key : keys)
        {
            expected.insert(to_string(key.key));
            auto const sle = env.le(key);
            if (!sle || !sle->isFieldPresent(sfOwnerNode))
            {
                check(false, "no entry with sfOwnerNode at " + to_string(key.key));
                continue;
            }
            if (sle->getFieldU32(sfSequence) == std::numeric_limits<std::uint32_t>::max())
                revocations.insert(to_string(key.key));
            auto const page =
                env.le(keylet::page(keylet::ownerDir(account.id()), sle->getFieldU64(sfOwnerNode)));
            check(
                page && std::ranges::contains(page->getFieldV256(sfIndexes), key.key),
                "not in the owner directory: " + to_string(key.key));
        }

        for (bool const deletionBlockersOnly : {false, true})
        {
            auto const listed = accountObjects(env, account, deletionBlockersOnly);
            std::string text{deletionBlockersOnly ? "deletion blockers:" : "account_objects:"};
            for (auto const& index : listed)
                text += ' ' + index;
            check(listed == (deletionBlockersOnly ? revocations : expected), text);
        }
    }

    void
    testOwnerAndReserve(FeatureBitset features)
    {
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        auto const revocationSequence = std::numeric_limits<std::uint32_t>::max();

        // The account reserve of the test network is 200 XRP and the owner
        // reserve is 50 XRP.
        {
            testcase("Owner: each copy is owned and counted");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(1000), master);
            env.close();
            expectOwned(env, master, {});

            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tesSUCCESS");
            env.close();
            expectOwned(env, master, {keylet::manifest(master.pk()), keylet::manifest(eph1.pk())});

            // A rotation erases two copies and writes two.
            expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "tesSUCCESS");
            env.close();
            expectOwned(env, master, {keylet::manifest(master.pk()), keylet::manifest(eph2.pk())});

            // A revocation erases two copies and writes one.
            expectEngineResult(
                submit(env, makeManifest(master, eph2, revocationSequence)), "tesSUCCESS");
            env.close();
            expectOwned(env, master, {keylet::manifest(master.pk())});
        }

        // A first manifest writes two copies, so the account needs the
        // reserve of two entries: 200 + 2 * 50 = 300 XRP.
        {
            testcase("Reserve: first manifest");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(300) - drops(1), master);
            env.close();

            // The refusal takes no fee and writes nothing.
            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "terINSUF_RESERVE");
            env.close();
            env.require(Balance(master, XRP(300) - drops(1)));
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
            expectOwned(env, master, {});

            // A balance equal to the reserve is sufficient. The submit RPC
            // made the transaction local, so the server applies it again to
            // each new open ledger, until the ledger sequence is more than
            // LocalTxs::kHoldLedgers above that of the submit. It is not a
            // held transaction.
            // The open ledger that follows the payment takes it. The fee is
            // 10 * (100 + 10 * 208) = 21'800 drops.
            env(pay(env.master, master, drops(1)));
            env.close();
            env.close();
            env.require(Balance(master, XRP(300) - drops(21'800)));
            expectOwned(env, master, {keylet::manifest(master.pk()), keylet::manifest(eph1.pk())});

            // A rotation adds no entry, so it needs no more reserve: the
            // balance is below the 300 XRP reserve of the account with its
            // two copies.
            expectEngineResult(submit(env, makeManifest(master, eph2, 2)), "tesSUCCESS");
            env.close();
            env.require(Balance(master, XRP(300) - drops(2 * 21'800)));
            expectOwned(env, master, {keylet::manifest(master.pk()), keylet::manifest(eph2.pk())});
        }

        // A first manifest that is a revocation writes one copy, so the
        // account needs the reserve of one entry: 200 + 50 = 250 XRP.
        {
            testcase("Reserve: revocation as the first manifest");
            Env env{*this, makeConfig(), features};
            env.fund(XRP(250) - drops(1), master);
            env.close();

            auto const revocation = makeManifest(master, eph1, revocationSequence);
            expectEngineResult(submit(env, revocation), "terINSUF_RESERVE");
            env.close();
            env.require(Balance(master, XRP(250) - drops(1)));
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            expectOwned(env, master, {});

            // The server applies the local transaction again to the open
            // ledger that follows the payment, which is fewer than
            // LocalTxs::kHoldLedgers ledgers after the submit.
            // The fee is 10 * (100 + 10 * 107) = 11'700 drops.
            env(pay(env.master, master, drops(1)));
            env.close();
            env.close();
            env.require(Balance(master, XRP(250) - drops(11'700)));
            expectOwned(env, master, {keylet::manifest(master.pk())});
        }

        // An owner directory with no room for a copy. The refusal is a tef:
        // it takes no fee and writes nothing. All of it is in one open
        // ledger, which is where bumpLastPage has its effect.
        {
            testcase("Owner: full owner directory");
            Env env{*this, makeConfig(), features};
            Account const eph3{"eph3", KeyType::Ed25519};
            env.fund(XRP(10'000), master);
            env.close();

            // 64 tickets fill two pages of 32 entries. The second page
            // becomes the last page that a directory can have.
            std::uint32_t const ticketSeq{env.seq(master) + 1};
            env(ticket::create(master, 64));
            env.close();
            BEAST_EXPECT(
                directory::bumpLastPage(
                    env,
                    directory::maximumPageIndex(env),
                    keylet::ownerDir(master.id()),
                    directory::adjustOwnerNode));

            auto const expectNothingWritten = [&](std::uint32_t tickets, std::int64_t feesPaid) {
                BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
                BEAST_EXPECTS(
                    env.ownerCount(master) == tickets, std::to_string(env.ownerCount(master)));
                env.require(Balance(master, XRP(10'000) - drops(feesPaid)));
                if (auto const sle = env.le(master); BEAST_EXPECT(sle))
                    BEAST_EXPECT(!sle->isFieldPresent(sfManifestID));
            };

            // No room for the master copy. The account paid 10 drops for its
            // tickets.
            expectEngineResult(submit(env, makeManifest(master, eph1, 1)), "tefINTERNAL");
            BEAST_EXPECT(!env.le(keylet::manifest(eph1.pk())));
            expectNothingWritten(64, 10);

            // A ticket of the last page goes: room for the master copy, and
            // none for the signing copy.
            env(noop(master), ticket::Use(ticketSeq + 40));
            expectEngineResult(submit(env, makeManifest(master, eph2, 1)), "tefINTERNAL");
            BEAST_EXPECT(!env.le(keylet::manifest(eph2.pk())));
            expectNothingWritten(63, 20);

            // One more ticket of the last page goes: room for both copies.
            env(noop(master), ticket::Use(ticketSeq + 41));
            expectEngineResult(submit(env, makeManifest(master, eph3, 1)), "tesSUCCESS");
            BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
            BEAST_EXPECT(env.le(keylet::manifest(eph3.pk())));
            BEAST_EXPECTS(env.ownerCount(master) == 64, std::to_string(env.ownerCount(master)));
        }
    }

    void
    testLedgerReadOfHeldKeys(FeatureBitset features)
    {
        testcase("Round start reads the ledger for each master key that the cache holds");
        using namespace jtx;

        Env env{*this, makeConfig(), features};
        env.close();

        Account const master{"master", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph2{"eph2", KeyType::Ed25519};
        Account const otherEph{"otherEph", KeyType::Ed25519};
        auto const revocationSequence = std::numeric_limits<std::uint32_t>::max();

        // A closed ledger that holds the master copy of `manifest`, which
        // names the key of `signing`.
        auto const ledgerWith = [&](std::string const& manifest,
                                    std::optional<PublicKey> const& signing) {
            return nextLedgerWith(
                env,
                manifestCopy(
                    keylet::manifest(master.pk()),
                    master,
                    manifest,
                    signing ? std::optional<UInt256>{keylet::manifest(*signing).key}
                            : std::nullopt));
        };
        auto const hold = [&](ManifestCache& cache,
                              std::string const& manifest,
                              ManifestRateLimitCapPolicy policy) {
            auto parsed = deserializeManifest(manifest);
            if (!parsed)
                Throw<std::runtime_error>("hold: the manifest does not parse");
            return cache.applyManifest(std::move(*parsed), policy);
        };

        // The cache holds a manifest of a key that the caller does not give,
        // and the ledger holds the revocation of the key.
        {
            ManifestCache cache;
            auto const held =
                hold(cache, makeManifest(master, eph1, 1), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));

            auto const ledger =
                ledgerWith(makeManifest(master, eph1, revocationSequence), std::nullopt);
            auto const found = applyLedgerManifests(cache, *ledger, {});
            BEAST_EXPECTS(found.accepted == 1, std::to_string(found.accepted));
            BEAST_EXPECT(cache.revoked(master.pk()));
        }

        // The cache holds a newer manifest than the ledger. The key is
        // reported only when the caller gives it.
        {
            ManifestCache cache;
            auto const held =
                hold(cache, makeManifest(master, eph2, 2), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));

            auto const ledger = ledgerWith(makeManifest(master, eph1, 1), eph1.pk());
            {
                auto const found = applyLedgerManifests(cache, *ledger, {});
                BEAST_EXPECTS(found.heldNewer.empty(), std::to_string(found.heldNewer.size()));
                BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            }
            {
                auto const found = applyLedgerManifests(cache, *ledger, {master.pk()});
                if (BEAST_EXPECTS(
                        found.heldNewer.size() == 1, std::to_string(found.heldNewer.size())))
                {
                    BEAST_EXPECTS(
                        found.heldNewer.front() == master.pk(), keyText(found.heldNewer.front()));
                }
                BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            }
            BEAST_EXPECTS(
                cache.getSequence(master.pk()) == 2u, sequenceText(cache.getSequence(master.pk())));
        }

        // The cache holds a manifest of one untrusted key. The ledger's newer
        // manifest of that key is applied, and the key stays in the untrusted
        // tiers.
        {
            ManifestCache cache;
            auto const held =
                hold(cache, makeManifest(master, eph1, 1), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));

            auto const ledger = ledgerWith(makeManifest(master, eph2, 2), eph2.pk());
            auto const found = applyLedgerManifests(cache, *ledger, {});
            BEAST_EXPECTS(found.accepted == 1, std::to_string(found.accepted));
            BEAST_EXPECTS(
                cache.getSequence(master.pk()) == 2u, sequenceText(cache.getSequence(master.pk())));
            BEAST_EXPECTS(
                cache.untrustedKeyCount() == 1, std::to_string(cache.untrustedKeyCount()));
        }

        // The cache holds a newer manifest than sfSequence of the entry, and
        // the fields of the entry make no manifest: the sequence 1 is not
        // that of a revocation, and the entry has no sfSigningPubKey. The key
        // is not reported when the caller gives it.
        {
            ManifestCache cache;
            auto const held =
                hold(cache, makeManifest(master, eph2, 2), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));

            auto const sle = manifestCopy(
                keylet::manifest(master.pk()),
                master,
                makeManifest(master, eph1, 1),
                keylet::manifest(eph1.pk()).key);
            sle->at(~sfSigningPubKey) = std::nullopt;
            auto const ledger = nextLedgerWith(env, sle);
            {
                auto const found = applyLedgerManifests(cache, *ledger, {});
                BEAST_EXPECTS(found.heldNewer.empty(), std::to_string(found.heldNewer.size()));
                BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            }
            {
                auto const found = applyLedgerManifests(cache, *ledger, {master.pk()});
                BEAST_EXPECTS(found.heldNewer.empty(), std::to_string(found.heldNewer.size()));
                BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            }
            BEAST_EXPECTS(
                cache.getSequence(master.pk()) == 2u, sequenceText(cache.getSequence(master.pk())));
        }

        // The signing key of the ledger's newer manifest of `master` is the
        // signing key of the manifest that the cache holds for `other`, so
        // the cache refuses the ledger's manifest. The caller does not give
        // the key of `master`. The cache verifies the refused manifest one
        // time.
        {
            test::StreamSink sink{beast::Severity::Warning};
            ManifestCache cache{beast::Journal{sink}};
            auto const held =
                hold(cache, makeManifest(master, eph1, 1), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));
            auto const heldOther =
                hold(cache, makeManifest(other, otherEph, 1), ManifestRateLimitCapPolicy::Capped);
            BEAST_EXPECTS(
                heldOther == ManifestDisposition::AcceptedProbation, to_string(heldOther));

            auto const ledger = ledgerWith(makeManifest(master, otherEph, 2), otherEph.pk());
            for (int round = 0; round < 2; ++round)
            {
                auto const found = applyLedgerManifests(cache, *ledger, {});
                BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            }

            auto const text = sink.messages().str();
            std::string const refusal{"Ephemeral key already used as ephemeral key"};
            std::size_t refusals = 0;
            for (auto at = text.find(refusal); at != std::string::npos;
                 at = text.find(refusal, at + refusal.size()))
                ++refusals;
            BEAST_EXPECTS(refusals == 1, text);
            BEAST_EXPECTS(
                cache.getSequence(master.pk()) == 1u, sequenceText(cache.getSequence(master.pk())));
        }
    }

    void
    testLedgerOutranksGossip(FeatureBitset features)
    {
        testcase("A manifest from a peer does not replace a ledger manifest that is not older");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const other{"other", KeyType::Ed25519};
        Account const eph1{"eph1", KeyType::Ed25519};
        Account const eph3{"eph3", KeyType::Ed25519};
        Account const eph5{"eph5", KeyType::Ed25519};
        Account const eph7{"eph7", KeyType::Ed25519};
        auto const revocationSequence = std::numeric_limits<std::uint32_t>::max();
        auto const revocation = makeManifest(master, eph1, revocationSequence);
        auto const gossip = makeManifest(master, eph5, 5);

        // The entry at the key of `master` that holds `manifest` of `owner`,
        // which names the key of `signing`.
        auto const entry = [&](Account const& owner,
                               std::string const& manifest,
                               std::optional<PublicKey> const& signing) {
            return manifestCopy(
                keylet::manifest(master.pk()),
                owner,
                manifest,
                signing ? std::optional<UInt256>{keylet::manifest(*signing).key} : std::nullopt);
        };
        auto const parse = [](std::string const& manifest) {
            auto parsed = deserializeManifest(manifest);
            if (!parsed)
                Throw<std::runtime_error>("parse: the manifest does not parse");
            return std::move(*parsed);
        };

        {
            Env env{*this, makeConfig(), features};
            env.close();

            // Gives `manifest` to a new cache as a manifest from a peer, over
            // a ledger that holds `sle`, or over the closed ledger of `env`
            // when there is no `sle`. `holds` is in the cache before that.
            // Returns the disposition, the number of ledger reads and the
            // cache.
            struct Outcome
            {
                ManifestDisposition disposition;
                std::size_t reads;
                std::unique_ptr<ManifestCache> cache;
            };
            auto const receive = [&](std::shared_ptr<SLE> const& sle,
                                     std::string const& manifest,
                                     ManifestRateLimitCapPolicy policy,
                                     std::optional<std::string> const& holds =
                                         std::nullopt) -> Outcome {
                std::shared_ptr<Ledger const> const ledger = sle
                    ? std::shared_ptr<Ledger const>{nextLedgerWith(env, sle)}
                    : env.app().getLedgerMaster().getClosedLedger();
                auto cache = std::make_unique<ManifestCache>();
                // A new `Capped` key goes to probation.
                auto const stored = policy == ManifestRateLimitCapPolicy::Uncapped
                    ? ManifestDisposition::Accepted
                    : ManifestDisposition::AcceptedProbation;
                if (holds && cache->applyManifest(parse(*holds), policy) != stored)
                    Throw<std::runtime_error>("receive: the cache does not hold the manifest");
                std::size_t reads = 0;
                auto const disposition = cache->applyGossip(
                    [&](Keylet const& k) {
                        ++reads;
                        return ledger->read(k);
                    },
                    parse(manifest),
                    policy);
                return {.disposition = disposition, .reads = reads, .cache = std::move(cache)};
            };
            auto const sequenceOf = [&](Outcome const& outcome) {
                return sequenceText(outcome.cache->getSequence(master.pk()));
            };
            auto const uncapped = ManifestRateLimitCapPolicy::Uncapped;

            // The ledger holds the revocation of the key.
            {
                auto const got = receive(entry(master, revocation, std::nullopt), gossip, uncapped);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Stale, to_string(got.disposition));
                BEAST_EXPECT(got.cache->revoked(master.pk()));
                BEAST_EXPECTS(got.reads == 1, std::to_string(got.reads));
            }

            // The ledger holds a newer manifest.
            {
                auto const got = receive(
                    entry(master, makeManifest(master, eph7, 7), eph7.pk()), gossip, uncapped);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Stale, to_string(got.disposition));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 7u, sequenceOf(got));
            }

            // The ledger holds an older manifest.
            {
                auto const got = receive(
                    entry(master, makeManifest(master, eph3, 3), eph3.pk()), gossip, uncapped);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Accepted, to_string(got.disposition));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 5u, sequenceOf(got));
            }

            // The ledger holds no entry of the key.
            {
                auto const got = receive(nullptr, gossip, uncapped);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Accepted, to_string(got.disposition));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 5u, sequenceOf(got));
            }

            // The entry at the key holds the manifest of another master key.
            {
                auto const got = receive(
                    entry(other, makeManifest(other, eph7, 7), eph7.pk()), gossip, uncapped);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Accepted, to_string(got.disposition));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 5u, sequenceOf(got));
                BEAST_EXPECT(!got.cache->getSequence(other.pk()));
            }

            // The fields of the entry make the bytes that the peer sent.
            {
                auto const got = receive(entry(master, gossip, eph5.pk()), gossip, uncapped);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Accepted, to_string(got.disposition));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 5u, sequenceOf(got));
            }

            // The cache holds the sequence that the peer sent: no ledger
            // read.
            {
                auto const got = receive(
                    entry(master, makeManifest(master, eph7, 7), eph7.pk()),
                    gossip,
                    uncapped,
                    gossip);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Stale, to_string(got.disposition));
                BEAST_EXPECTS(got.reads == 0, std::to_string(got.reads));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 5u, sequenceOf(got));
            }

            // A key that the cache does not hold and that is subject to the
            // untrusted cap: no ledger read. The key goes to probation.
            {
                auto const got = receive(
                    entry(master, makeManifest(master, eph7, 7), eph7.pk()),
                    gossip,
                    ManifestRateLimitCapPolicy::Capped);
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::AcceptedProbation,
                    to_string(got.disposition));
                BEAST_EXPECTS(got.reads == 0, std::to_string(got.reads));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 5u, sequenceOf(got));
            }

            // The cache holds an older manifest of the key than the peer
            // sent, and the ledger holds the revocation of the key. The
            // ledger is read for each cap policy.
            for (auto const policy : {uncapped, ManifestRateLimitCapPolicy::Capped})
            {
                auto const got = receive(
                    entry(master, revocation, std::nullopt),
                    gossip,
                    policy,
                    makeManifest(master, eph3, 3));
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Stale, to_string(got.disposition));
                BEAST_EXPECTS(got.reads == 1, std::to_string(got.reads));
                BEAST_EXPECT(got.cache->revoked(master.pk()));
            }

            // The cache holds an older manifest of the key in probation, and
            // the ledger holds a newer manifest than the peer sent. The cache
            // stores the ledger's manifest as an update that it does not
            // relay.
            {
                auto const got = receive(
                    entry(master, makeManifest(master, eph7, 7), eph7.pk()),
                    gossip,
                    ManifestRateLimitCapPolicy::Capped,
                    makeManifest(master, eph3, 3));
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Stale, to_string(got.disposition));
                BEAST_EXPECTS(got.reads == 1, std::to_string(got.reads));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 7u, sequenceOf(got));
            }

            // The signing key of the ledger's newer manifest is the signing
            // key of the manifest that the cache holds for `other`, so the
            // cache refuses the ledger's manifest. The manifest from the peer
            // is applied.
            {
                auto const got = receive(
                    entry(master, makeManifest(master, eph7, 7), eph7.pk()),
                    gossip,
                    uncapped,
                    makeManifest(other, eph7, 1));
                BEAST_EXPECTS(
                    got.disposition == ManifestDisposition::Accepted, to_string(got.disposition));
                BEAST_EXPECTS(got.reads == 1, std::to_string(got.reads));
                BEAST_EXPECTS(got.cache->getSequence(master.pk()) == 5u, sequenceOf(got));
            }
        }

        // The validated ledger of a server without OnChainManifests holds a
        // newer manifest, which no transaction wrote. It is not read.
        {
            Env env{*this, makeConfig(), features - featureOnChainManifests};
            env.close();

            auto const ledger =
                nextLedgerWith(env, entry(master, makeManifest(master, eph7, 7), eph7.pk()));
            auto& ledgerMaster = env.app().getLedgerMaster();
            ledgerMaster.checkAccept(ledger);
            BEAST_EXPECT(ledgerMaster.getValidatedLedger() == ledger);

            ManifestCache cache;
            auto const disposition = applyGossipManifest(
                cache, ledgerMaster, parse(gossip), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
            BEAST_EXPECTS(
                cache.getSequence(master.pk()) == 5u, sequenceText(cache.getSequence(master.pk())));
        }

        // The validated ledger of a server holds the revocation of a listed
        // key, and no round has started since. A peer sends an older manifest
        // of the key.
        {
            Env env{*this, makeConfig(), features};
            env.close();
            trust(env, master.pk());

            auto const ledger = nextLedgerWith(env, entry(master, revocation, std::nullopt));
            auto& ledgerMaster = env.app().getLedgerMaster();
            ledgerMaster.checkAccept(ledger);
            BEAST_EXPECT(ledgerMaster.getValidatedLedger() == ledger);

            auto const& manifests = env.app().getValidatorManifests();
            BEAST_EXPECT(!manifests.revoked(master.pk()));

            auto const message = std::make_shared<protocol::TMManifests>();
            message->add_list()->set_stobject(gossip);
            // The overlay drops a queued message when its peer is gone, so
            // the peer lives until the job has run.
            auto const peer = makeCapturePeer(env);
            peer->onMessage(message);
            env.app().getJobQueue().rendezvous();

            BEAST_EXPECT(manifests.revoked(master.pk()));
        }
    }

    void
    testGossipOverNoLedgerManifest(FeatureBitset)
    {
        testcase("A manifest from a peer is applied over a ledger entry that makes no manifest");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph5{"eph5", KeyType::Ed25519};
        Account const eph7{"eph7", KeyType::Ed25519};

        // Gives the manifest with sequence 5 to a new cache as a manifest
        // from a peer, over a ledger that gives `sle` for each key. The cache
        // reads the ledger one time, for the key of `master`.
        auto const expectApplied = [&](std::shared_ptr<SLE const> const& sle,
                                       std::string const& name) {
            ManifestCache cache;
            auto gossip = deserializeManifest(makeManifest(master, eph5, 5));
            if (!BEAST_EXPECTS(gossip.has_value(), name))
                return;
            std::vector<UInt256> reads;
            auto const disposition = cache.applyGossip(
                [&](Keylet const& k) {
                    reads.push_back(k.key);
                    return sle;
                },
                std::move(*gossip),
                ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(
                reads == std::vector<UInt256>{keylet::manifest(master.pk()).key},
                name + ": " + std::to_string(reads.size()) + " reads");
            BEAST_EXPECTS(
                disposition == ManifestDisposition::Accepted, name + ": " + to_string(disposition));
            BEAST_EXPECTS(
                cache.getSequence(master.pk()) == 5u,
                name + ": " + sequenceText(cache.getSequence(master.pk())));
        };

        // The entry at the keylet is of another type.
        expectApplied(std::make_shared<SLE>(keylet::account(master.id())), "account root");

        // A Manifest entry whose fields make no manifest: the sequence 7 is
        // not that of a revocation, and the entry has no sfSigningPubKey.
        auto const partial = manifestCopy(
            keylet::manifest(master.pk()),
            master,
            makeManifest(master, eph7, 7),
            keylet::manifest(eph7.pk()).key);
        partial->at(~sfSigningPubKey) = std::nullopt;
        expectApplied(partial, "entry without a manifest");
    }

    void
    testGossipCacheNewerAfterRead(FeatureBitset)
    {
        testcase("A manifest from a peer is stale when the cache holds a newer one after the read");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph5{"eph5", KeyType::Ed25519};
        Account const eph7{"eph7", KeyType::Ed25519};
        Account const eph9{"eph9", KeyType::Ed25519};

        ManifestCache cache;
        auto const sle = manifestCopy(
            keylet::manifest(master.pk()),
            master,
            makeManifest(master, eph7, 7),
            keylet::manifest(eph7.pk()).key);

        // applyGossip holds no lock during the ledger read, so another thread
        // can give the cache a manifest then. The reader does that here: the
        // cache takes the manifest with sequence 9 before the ledger's
        // manifest with sequence 7 is applied.
        ManifestLedgerReader const reader = [&](Keylet const&) {
            auto newer = deserializeManifest(makeManifest(master, eph9, 9));
            BEAST_EXPECT(
                newer &&
                cache.applyManifest(std::move(*newer), ManifestRateLimitCapPolicy::Uncapped) ==
                    ManifestDisposition::Accepted);
            return std::shared_ptr<SLE const>{sle};
        };

        auto gossip = deserializeManifest(makeManifest(master, eph5, 5));
        if (BEAST_EXPECT(gossip.has_value()); !gossip.has_value())
            return;
        auto const disposition =
            cache.applyGossip(reader, std::move(*gossip), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Stale, to_string(disposition));
        BEAST_EXPECTS(
            cache.getSequence(master.pk()) == 9u, sequenceText(cache.getSequence(master.pk())));
    }

    void
    testLedgerCacheNewerAfterSequenceTest(FeatureBitset)
    {
        testcase(
            "A ledger manifest is stale when the cache holds a newer one after the sequence test");
        using namespace jtx;

        Account const master{"master", KeyType::Ed25519};
        Account const eph7{"eph7", KeyType::Ed25519};
        Account const eph9{"eph9", KeyType::Ed25519};

        // A clock that calls `onNow` at its next reading.
        struct HookClock : Stopwatch
        {
            mutable std::function<void()> onNow;

            [[nodiscard]] time_point
            now() const override
            {
                if (auto const hook = std::exchange(onNow, nullptr))
                    hook();
                return stopwatch().now();
            }
        };
        HookClock clock;
        ManifestCache cache{
            beast::Journal{beast::Journal::getNullSink()}, kMaxUntrustedCount, clock};

        auto const sle = manifestCopy(
            keylet::manifest(master.pk()),
            master,
            makeManifest(master, eph7, 7),
            keylet::manifest(eph7.pk()).key);
        ManifestLedgerReader const reader = [&](Keylet const&) {
            return std::shared_ptr<SLE const>{sle};
        };
        HashSet<PublicKey> const masterKeys{master.pk()};

        // applyLedger holds no lock between its test of the held sequence and
        // applyManifest, so another thread can give the cache a manifest
        // then. applyManifest reads the clock before it takes a lock, and the
        // clock does that here: the cache takes the manifest with sequence 9
        // before the ledger's manifest with sequence 7 is applied.
        clock.onNow = [&] {
            auto newer = deserializeManifest(makeManifest(master, eph9, 9));
            BEAST_EXPECT(
                newer &&
                cache.applyManifest(std::move(*newer), ManifestRateLimitCapPolicy::Uncapped) ==
                    ManifestDisposition::Accepted);
        };
        {
            auto const found = cache.applyLedger(reader, masterKeys);
            BEAST_EXPECT(!clock.onNow);
            BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            BEAST_EXPECTS(found.heldNewer.empty(), std::to_string(found.heldNewer.size()));
        }
        BEAST_EXPECTS(
            cache.getSequence(master.pk()) == 9u, sequenceText(cache.getSequence(master.pk())));

        // The next read reports the key, because the cache holds a newer
        // manifest of it than the ledger.
        {
            auto const found = cache.applyLedger(reader, masterKeys);
            BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            if (BEAST_EXPECTS(found.heldNewer.size() == 1, std::to_string(found.heldNewer.size())))
            {
                BEAST_EXPECTS(
                    found.heldNewer.front() == master.pk(), keyText(found.heldNewer.front()));
            }
        }
    }

    void
    testUOVSubmission(FeatureBitset features)
    {
        testcase("uov keys stored by their references");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const& master = uovKey(0);
        auto const& signing = uovKey(1);
        auto const manifest = uovMasterManifest(master, signing, 1);

        // The account of the reference pays. Until a payment creates it, the
        // envelope cannot apply.
        jtx::Account const unfunded{"uov master", calcAccountID(master.reference)};
        auto const unfundedTer = applyDirect(env, envelope(env, manifest, unfunded.id()));
        BEAST_EXPECTS(unfundedTer == terNO_ACCOUNT, transToken(unfundedTer));

        auto const account = jtx::fundMasterAccount(env, master.reference, "uov master");
        auto const balance = [&] { return env.le(account)->getFieldAmount(sfBalance).xrp(); };
        auto const before = balance();

        // The fee follows the size of the manifest, which holds both key forms: with the
        // reference fee of 10 drops, 10 * (100 + 10 * 93,474) drops.
        BEAST_EXPECTS(manifest.size() == 93'474, std::to_string(manifest.size()));

        auto const result = submit(env, manifest);
        expectEngineResult(result, "tesSUCCESS");
        env.close();
        BEAST_EXPECTS(before - balance() == XRPAmount{9'348'400}, to_string(before - balance()));
        // The key forms are in no node of the metadata.
        expectMetadataWithMasterSignature(env, result, kUovMetadataBytes);

        // Both copies are keyed by the 33 byte references and name the keys
        // by them. sfMasterKeyForm and sfSigningKeyForm of each copy hold the
        // key forms, so either copy gives the manifest both keys signed.
        auto const byMaster = env.le(keylet::manifest(master.reference));
        auto const bySigning = env.le(keylet::manifest(signing.reference));
        if (!BEAST_EXPECT(byMaster && bySigning))
            return;
        for (auto const& copy : {byMaster, bySigning})
        {
            BEAST_EXPECT(makeSlice(copy->getFieldVL(sfPublicKey)) == master.reference.slice());
            BEAST_EXPECT(makeSlice(copy->getFieldVL(sfSigningPubKey)) == signing.reference.slice());
            BEAST_EXPECT(copy->at(~sfMasterKeyForm) == makeSlice(master.keyForm));
            BEAST_EXPECT(copy->at(~sfSigningKeyForm) == makeSlice(signing.keyForm));
        }
        BEAST_EXPECTS(
            byMaster->getFieldH256(sfManifestID) == keylet::manifest(signing.reference).key,
            to_string(byMaster->getFieldH256(sfManifestID)));
        BEAST_EXPECTS(
            bySigning->getFieldH256(sfManifestID) == keylet::manifest(master.reference).key,
            to_string(bySigning->getFieldH256(sfManifestID)));
        BEAST_EXPECTS(
            env.le(account)->getFieldH256(sfManifestID) == keylet::manifest(master.reference).key,
            to_string(env.le(account)->getFieldH256(sfManifestID)));

        ManifestLedgerReader const closedReader = [&](Keylet const& k) {
            return env.closed()->read(k);
        };

        // A cache that holds no manifest reads the master copy. The manifest
        // that the fields of the copy make has the submitted bytes, and the
        // cache accepts it only when its signatures verify.
        {
            ManifestCache cache;
            auto const accepted = cache.applyLedger(closedReader, {master.reference}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
            auto const held = cache.getRawManifest(master.reference);
            BEAST_EXPECT(held && held->second == manifest);
            BEAST_EXPECT(cache.getSigningKey(master.reference) == signing.reference);
        }

        // The signing copy gives the same manifest.
        {
            ManifestCache cache;
            auto const resolved =
                cache.applyLedgerSigningKey(closedReader, env.closed()->seq(), signing.reference);
            BEAST_EXPECT(resolved == master.reference);
            auto const held = cache.getRawManifest(master.reference);
            BEAST_EXPECT(held && held->second == manifest);
        }

        // The transition step: a classical master key over a uov signing key.
        // Only the signing key has a key form field.
        auto const classical = randomKeyPair(KeyType::Ed25519);
        auto const& next = uovKey(2);
        std::ignore = jtx::fundMasterAccount(env, classical.first, "classical master");
        auto const transition = uovValidatorManifest(classical, next, 1);
        expectEngineResult(submit(env, transition), "tesSUCCESS");
        env.close();
        auto const byClassical = env.le(keylet::manifest(classical.first));
        auto const byNext = env.le(keylet::manifest(next.reference));
        if (!BEAST_EXPECT(byClassical && byNext))
            return;
        for (auto const& copy : {byClassical, byNext})
        {
            BEAST_EXPECT(makeSlice(copy->getFieldVL(sfPublicKey)) == classical.first.slice());
            BEAST_EXPECT(makeSlice(copy->getFieldVL(sfSigningPubKey)) == next.reference.slice());
            BEAST_EXPECT(!copy->isFieldPresent(sfMasterKeyForm));
            BEAST_EXPECT(copy->at(~sfSigningKeyForm) == makeSlice(next.keyForm));
        }
        {
            ManifestCache cache;
            auto const accepted = cache.applyLedger(closedReader, {classical.first}).accepted;
            BEAST_EXPECTS(accepted == 1, std::to_string(accepted));
            auto const held = cache.getRawManifest(classical.first);
            BEAST_EXPECT(held && held->second == transition);
            BEAST_EXPECT(cache.getSigningKey(classical.first) == next.reference);
        }

        // A uov master key over a classical signing key protects nothing.
        auto const& other = uovKey(3);
        auto const otherAccount =
            jtx::fundMasterAccount(env, other.reference, "uov over classical");
        auto const overClassical = uovMasterManifest(other, randomKeyPair(KeyType::Secp256k1), 1);
        auto const [ter, logText] =
            applyDirectLog(env, envelope(env, overClassical, otherAccount.id()));
        BEAST_EXPECTS(ter == temMALFORMED, transToken(ter));
        BEAST_EXPECTS(logText.contains("manifest keys not accepted under these rules"), logText);
    }

    void
    testUOVRotation(FeatureBitset features)
    {
        testcase("uov rotation and revocation");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const& master = uovKey(0);
        auto const& first = uovKey(1);
        auto const& second = uovKey(2);
        auto const account = jtx::fundMasterAccount(env, master.reference, "uov master");

        expectEngineResult(submit(env, uovMasterManifest(master, first, 1)), "tesSUCCESS");
        env.close();

        // A rotation erases the copy at the old signing reference. Its
        // metadata names four key forms and holds none.
        auto const rotation = submit(env, uovMasterManifest(master, second, 2));
        expectEngineResult(rotation, "tesSUCCESS");
        env.close();
        expectMetadataWithMasterSignature(env, rotation, kUovMetadataBytes);
        BEAST_EXPECT(!env.le(keylet::manifest(first.reference)));
        BEAST_EXPECT(env.le(keylet::manifest(second.reference)));
        auto const byMaster = env.le(keylet::manifest(master.reference));
        if (!BEAST_EXPECT(byMaster))
            return;
        BEAST_EXPECTS(
            byMaster->getFieldU32(sfSequence) == 2,
            std::to_string(byMaster->getFieldU32(sfSequence)));

        // A revocation keeps only the master copy, with no signing key.
        auto const revocation = submit(env, uovMasterRevocation(master));
        expectEngineResult(revocation, "tesSUCCESS");
        env.close();
        expectMetadataWithMasterSignature(env, revocation, kUovMetadataBytes);
        BEAST_EXPECT(!env.le(keylet::manifest(second.reference)));
        auto const revoked = env.le(keylet::manifest(master.reference));
        if (!BEAST_EXPECT(revoked))
            return;
        BEAST_EXPECT(revoked->at(~sfMasterKeyForm) == makeSlice(master.keyForm));
        BEAST_EXPECT(!revoked->isFieldPresent(sfSigningKeyForm));
        BEAST_EXPECTS(
            revoked->getFieldU32(sfSequence) == std::numeric_limits<std::uint32_t>::max(),
            std::to_string(revoked->getFieldU32(sfSequence)));
        BEAST_EXPECT(!revoked->isFieldPresent(sfSigningPubKey));
        BEAST_EXPECT(!revoked->isFieldPresent(sfManifestID));

        // A manifest after the revocation is refused with no fee, and the revocation stays.
        auto const before = env.balance(account);
        expectEngineResult(submit(env, uovMasterManifest(master, first, 3)), "tefREVOKED_MANIFEST");
        env.close();
        env.require(Balance(account, before));
        auto const kept = env.le(keylet::manifest(master.reference));
        if (!BEAST_EXPECT(kept))
            return;
        BEAST_EXPECTS(
            kept->getFieldU32(sfSequence) == 0xFFFFFFFF,
            std::to_string(kept->getFieldU32(sfSequence)));
    }

    void
    testUOVKeyInUse(FeatureBitset features)
    {
        testcase("uov references already in use");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const& first = uovKey(0);
        auto const& second = uovKey(1);
        auto const& signing = uovKey(2);
        auto const firstAccount = jtx::fundMasterAccount(env, first.reference, "first");
        auto const secondAccount = jtx::fundMasterAccount(env, second.reference, "second");

        expectEngineResult(submit(env, uovMasterManifest(first, signing, 1)), "tesSUCCESS");
        env.close();

        // Another master key names the same signing reference: no fee and no entry.
        {
            auto const before = env.balance(secondAccount);
            expectEngineResult(
                submit(env, uovMasterManifest(second, signing, 1)), "tefMANIFEST_KEY_IN_USE");
            env.close();
            env.require(Balance(secondAccount, before));
            BEAST_EXPECT(!env.le(keylet::manifest(second.reference)));
        }

        // A newer manifest of the same master key keeps its signing reference: no fee, and
        // the master copy stays.
        {
            auto const before = env.balance(firstAccount);
            expectEngineResult(
                submit(env, uovMasterManifest(first, signing, 2)), "tefMANIFEST_KEY_IN_USE");
            env.close();
            env.require(Balance(firstAccount, before));
            auto const kept = env.le(keylet::manifest(first.reference));
            if (!BEAST_EXPECT(kept))
                return;
            BEAST_EXPECTS(
                kept->getFieldU32(sfSequence) == 1, std::to_string(kept->getFieldU32(sfSequence)));
        }

        // A master reference already held as another account's signing key.
        auto const classical = randomKeyPair(KeyType::Ed25519);
        auto const& claimed = uovKey(3);
        std::ignore = jtx::fundMasterAccount(env, classical.first, "classical");
        auto const claimedAccount = jtx::fundMasterAccount(env, claimed.reference, "claimed");
        expectEngineResult(submit(env, uovValidatorManifest(classical, claimed, 1)), "tesSUCCESS");
        env.close();
        auto const before = env.balance(claimedAccount);
        expectEngineResult(
            submit(env, uovMasterManifest(claimed, uovKey(4), 1)), "tefMANIFEST_KEY_IN_USE");
        env.close();
        env.require(Balance(claimedAccount, before));
        // The entry at the claimed reference is still the signing copy of the other master
        // key, and the refused signing key has no entry.
        auto const kept = env.le(keylet::manifest(claimed.reference));
        if (!BEAST_EXPECT(kept))
            return;
        BEAST_EXPECTS(
            makeSlice(kept->getFieldVL(sfPublicKey)) == classical.first.slice(),
            strHex(kept->getFieldVL(sfPublicKey)));
        BEAST_EXPECT(!env.le(keylet::manifest(uovKey(4).reference)));
    }

    void
    testUOVLedgerOutranksGossip(FeatureBitset features)
    {
        testcase("An older uov manifest from a peer does not replace the ledger's manifest");
        using namespace jtx;

        Env env{*this, makeConfig(), features};

        auto const& master = uovKey(0);
        auto const account = jtx::fundMasterAccount(env, master.reference, "uov master");
        expectEngineResult(submit(env, uovMasterManifest(master, uovKey(2), 2)), "tesSUCCESS");
        env.close();

        auto const receive = [](ManifestCache& cache,
                                ManifestLedgerReader const& reader,
                                std::string const& manifest) {
            auto parsed = deserializeManifest(manifest);
            if (!parsed)
                Throw<std::runtime_error>("receive: the manifest does not parse");
            return cache.applyGossip(
                reader, std::move(*parsed), ManifestRateLimitCapPolicy::Uncapped);
        };

        // The ledger holds sequence 2 and the peer sends sequence 1. The
        // cache takes the manifest that the fields and the key forms of the
        // entry make.
        {
            ManifestCache cache;
            auto const disposition = receive(
                cache,
                [&](Keylet const& k) { return env.closed()->read(k); },
                uovMasterManifest(master, uovKey(1), 1));
            BEAST_EXPECTS(disposition == ManifestDisposition::Stale, to_string(disposition));
            BEAST_EXPECTS(
                cache.getSequence(master.reference) == 2u,
                sequenceText(cache.getSequence(master.reference)));
            BEAST_EXPECT(cache.getSigningKey(master.reference) == uovKey(2).reference);
        }

        // An entry that no SetManifest writes: a uov master key over a
        // secp256k1 signing key, with a higher sequence than the peer sends.
        // The entry is not applied, and the manifest of the peer is.
        {
            std::shared_ptr<SLE const> const entry = manifestLedgerEntry(
                keylet::manifest(master.reference),
                account.id(),
                uovMasterManifest(master, randomKeyPair(KeyType::Secp256k1), 7));
            ManifestCache cache;
            auto const disposition = receive(
                cache,
                [&](Keylet const&) { return entry; },
                uovMasterManifest(master, uovKey(1), 5));
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
            BEAST_EXPECTS(
                cache.getSequence(master.reference) == 5u,
                sequenceText(cache.getSequence(master.reference)));
        }
    }

    void
    testUOVLedgerReadOfHeldKey(FeatureBitset features)
    {
        testcase("Round start reads the ledger for an untrusted uov master key in the cache");
        using namespace jtx;
        using namespace std::chrono_literals;

        Env env{*this, makeConfig(), features};

        auto const& master = uovKey(0);
        auto const account = jtx::fundMasterAccount(env, master.reference, "uov master");
        expectEngineResult(submit(env, uovMasterManifest(master, uovKey(2), 2)), "tesSUCCESS");
        env.close();

        auto const hold = [](ManifestCache& cache, std::string const& manifest) {
            auto parsed = deserializeManifest(manifest);
            if (!parsed)
                Throw<std::runtime_error>("hold: the manifest does not parse");
            return cache.applyManifest(std::move(*parsed), ManifestRateLimitCapPolicy::Capped);
        };
        auto const older = uovMasterManifest(master, uovKey(1), 1);

        // A cache whose probation tier has room for kProbationMultiplier
        // untrusted keys holds sequence 1 of the key, and the ledger holds
        // sequence 2. No caller gives the key.
        {
            TestStopwatch clock;
            ManifestCache cache{beast::Journal{beast::Journal::getNullSink()}, 1, clock};
            auto const held = hold(cache, older);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));
            clock.advance(10min);

            std::size_t reads = 0;
            ManifestLedgerReader const reader = [&](Keylet const& k) {
                ++reads;
                return env.closed()->read(k);
            };

            // The entry of the key is read one time, and its manifest is
            // applied.
            auto const found = cache.applyLedger(reader, {});
            BEAST_EXPECTS(found.accepted == 1, std::to_string(found.accepted));
            BEAST_EXPECTS(reads == 1, std::to_string(reads));
            BEAST_EXPECTS(
                cache.getSequence(master.reference) == 2u,
                sequenceText(cache.getSequence(master.reference)));

            // The next round reads the entry again and expands no key: the
            // cache holds the sequence of the entry.
            auto const before = uov::detail::expansionCount();
            auto const again = cache.applyLedger(reader, {});
            BEAST_EXPECTS(again.accepted == 0, std::to_string(again.accepted));
            BEAST_EXPECTS(reads == 2, std::to_string(reads));
            auto const expansions = uov::detail::expansionCount() - before;
            BEAST_EXPECTS(expansions == 0, std::to_string(expansions));

            // The key keeps its place in the probation tier: the tier takes
            // the manifests of kProbationMultiplier - 1 more untrusted keys,
            // and the manifest of the next key is refused.
            for (std::size_t n = 0; n < kProbationMultiplier; ++n)
            {
                auto const next = hold(
                    cache, uovValidatorManifest(randomKeyPair(KeyType::Ed25519), uovKey(3 + n), 1));
                auto const expected = n + 1 < kProbationMultiplier
                    ? ManifestDisposition::AcceptedProbation
                    : ManifestDisposition::UntrustedCapacity;
                BEAST_EXPECTS(next == expected, to_string(next) + ", key " + std::to_string(n));
            }
        }

        // The ledger holds an entry with sequence 3 whose master signature
        // does not verify. The cache verifies it in the first round only.
        {
            std::shared_ptr<SLE const> const forged = manifestLedgerEntry(
                keylet::manifest(master.reference),
                account.id(),
                forgeMasterSignature(uovMasterManifest(master, uovKey(2), 3)));
            ManifestLedgerReader const reader = [&](Keylet const&) { return forged; };

            TestStopwatch clock;
            test::StreamSink sink{beast::Severity::Warning};
            ManifestCache cache{beast::Journal{sink}, kMaxUntrustedCount, clock};
            auto const held = hold(cache, older);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));
            clock.advance(10min);

            for (int round = 0; round < 2; ++round)
            {
                auto const found = cache.applyLedger(reader, {});
                BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            }
            auto const text = sink.messages().str();
            BEAST_EXPECTS(occurrences(text, "Manifest: Invalid") == 1, text);
            BEAST_EXPECTS(
                cache.getSequence(master.reference) == 1u,
                sequenceText(cache.getSequence(master.reference)));
        }

        // An untrusted master key updates its uov manifest one time in 10
        // minutes. Before that time, the manifest of the ledger is refused
        // and not verified.
        {
            TestStopwatch clock;
            test::StreamSink sink{beast::Severity::Debug};
            ManifestCache cache{beast::Journal{sink}, kMaxUntrustedCount, clock};
            auto const held = hold(cache, older);
            BEAST_EXPECTS(held == ManifestDisposition::AcceptedProbation, to_string(held));

            auto const before = uov::detail::expansionCount();
            auto const found =
                cache.applyLedger([&](Keylet const& k) { return env.closed()->read(k); }, {});
            BEAST_EXPECTS(found.accepted == 0, std::to_string(found.accepted));
            auto const text = sink.messages().str();
            BEAST_EXPECTS(occurrences(text, "Manifest: UntrustedRate") == 1, text);
            auto const expansions = uov::detail::expansionCount() - before;
            BEAST_EXPECTS(expansions == 0, std::to_string(expansions));
            BEAST_EXPECTS(
                cache.getSequence(master.reference) == 1u,
                sequenceText(cache.getSequence(master.reference)));
        }
    }

    void
    testUOVAccountDelete(FeatureBitset features)
    {
        using namespace jtx;

        // A uov master key signs no transaction, so no AccountDelete of its
        // account applies. The account here is that of a classical master
        // key over a uov signing key, which the account also publishes for
        // its own transactions.
        Account const master{"master", KeyType::Ed25519};
        Account const dest{"dest"};
        auto const& signing = uovKey(1);
        auto const manifest = uovValidatorManifest({master.pk(), master.sk()}, signing, 1);
        auto const publish = [&](Env& env) {
            env.fund(XRP(10'000), master, dest);
            env.close();
            env(publicKeySet::set(master, signing.keyForm),
                publicKeySet::KeySig(signing),
                publicKeySet::setFee(env));
            env.close();
            expectEngineResult(submit(env, manifest), "tesSUCCESS");
            env.close();
            BEAST_EXPECTS(env.ownerCount(master) == 3, std::to_string(env.ownerCount(master)));
        };

        {
            testcase("Account delete: the entries of a uov key go with the account");
            Env env{*this, makeConfig(), features};
            publish(env);

            incLgrSeqForAccDel(env, master);
            env(acctdelete(master, dest), Fee(drops(env.current()->fees().increment)));
            auto const id = env.tx()->getTransactionID();
            env.close();

            BEAST_EXPECT(!env.le(keylet::account(master.id())));
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
            BEAST_EXPECT(!env.le(keylet::manifest(signing.reference)));
            BEAST_EXPECT(!env.le(keylet::publishedKey(signing.keyID)));

            // The metadata names the deleted entries and holds no key form.
            auto const meta = env.closed()->txRead(id).second;
            if (!BEAST_EXPECT(meta))
                return;
            auto const text = to_string(meta->getJson(JsonOptions::Values::None));
            BEAST_EXPECTS(occurrences(text, "\"LedgerEntryType\":\"Manifest\"") == 2, text);
            BEAST_EXPECTS(occurrences(text, "\"LedgerEntryType\":\"PublishedKey\"") == 1, text);
            for (std::string const name : {"SigningKeyForm", "PublicKeyData"})
                BEAST_EXPECTS(!text.contains('"' + name + '"'), name + " in metadata");
            Serializer bytes;
            meta->add(bytes);
            BEAST_EXPECTS(bytes.size() < 2'000, std::to_string(bytes.size()));
        }

        {
            testcase("Account delete: a revocation keeps the account and its published key");
            Env env{*this, makeConfig(), features};
            publish(env);

            expectEngineResult(
                submit(env, makeManifest(master, dest, std::numeric_limits<std::uint32_t>::max())),
                "tesSUCCESS");
            env.close();

            incLgrSeqForAccDel(env, master);
            env(acctdelete(master, dest),
                Fee(drops(env.current()->fees().increment)),
                Ter(tecHAS_OBLIGATIONS));
            env.close();

            BEAST_EXPECT(env.le(keylet::account(master.id())));
            BEAST_EXPECT(env.le(keylet::manifest(master.pk())));
            BEAST_EXPECT(!env.le(keylet::manifest(signing.reference)));
            BEAST_EXPECT(env.le(keylet::publishedKey(signing.keyID)));
            BEAST_EXPECTS(env.ownerCount(master) == 2, std::to_string(env.ownerCount(master)));
        }
    }

    void
    testUOVPublishCannotPay(FeatureBitset features)
    {
        testcase("A held uov manifest of a validator that cannot pay is not verified");
        using namespace jtx;

        // With a base fee of 200 drops, the Fee of a manifest with two uov key forms is more
        // than half of the reserve that creates the account.
        Env env{*this, makeConfig(200), features};

        auto const& master = uovKey(0);
        auto const first = uovMasterManifest(master, uovKey(1), 1);
        auto const firstTx = canonicalTx(env, first);
        if (!BEAST_EXPECT(firstTx))
            return;
        auto const fee = (*firstTx)[sfFee].xrp();

        // The account gets one drop less than two Fees, so it cannot pay for a second
        // manifest. Its key is a uov key, which signs no transaction that could spend more.
        Account const account{"uov master", calcAccountID(master.reference)};
        env(pay(env.master, account, drops(2 * fee.drops() - 1)));
        env.close();

        if (!env.app().getValidators().load(std::nullopt, {strHex(master.reference)}, {}))
        {
            fail("the validator key does not load");
            return;
        }
        expectEngineResult(submit(env, first), "tesSUCCESS");
        env.close();
        env.require(Balance(account, drops(fee.drops() - 1)));

        auto newer = deserializeManifest(uovMasterManifest(master, uovKey(2), 2));
        if (!BEAST_EXPECT(newer))
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*newer), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // Each round finds the held manifest and the balance that cannot pay for it.
        auto const before = uov::detail::expansionCount();
        for (int i = 0; i < 3; ++i)
        {
            env.close();
            env.app().getJobQueue().rendezvous();
        }
        auto const expansions = uov::detail::expansionCount() - before;
        BEAST_EXPECTS(expansions == 0, std::to_string(expansions));
        if (auto const sle = env.le(keylet::manifest(master.reference)); BEAST_EXPECT(sle))
        {
            BEAST_EXPECTS(
                sle->getFieldU32(sfSequence) == 1, std::to_string(sle->getFieldU32(sfSequence)));
        }
    }

    void
    testUOVAmendments(FeatureBitset features)
    {
        testcase("uov keys need QuantumUOV and OnChainManifests");
        using namespace jtx;

        auto const& master = uovKey(0);
        auto const& signing = uovKey(1);
        auto const manifest = uovMasterManifest(master, signing, 1);

        // OnChainManifests without QuantumUOV: a uov key form is a key of
        // unknown type. The verdict is not kept, so the same transaction ID
        // verifies once QuantumUOV is enabled.
        {
            Env env{*this, makeConfig(), features - featureQuantumUOV};
            auto const account = jtx::fundMasterAccount(env, master.reference, "uov master");
            auto const tx = envelope(env, manifest, account.id());
            auto& router = env.app().getHashRouter();
            auto const networkID = env.app().getNetworkIDService().getNetworkID();

            // The submit RPC refuses the manifest by its keys and expands none of them.
            {
                auto const before = uov::detail::expansionCount();
                auto const error = submit(env, manifest)[jss::error].asString();
                BEAST_EXPECTS(error == "invalidParams", error);
                auto const expansions = uov::detail::expansionCount() - before;
                BEAST_EXPECTS(expansions == 0, std::to_string(expansions));
            }

            BEAST_EXPECT(isSetManifestBeforeActivation(*tx, env.current()->rules(), networkID));
            auto const [offValidity, offReason] =
                checkValidity(router, *tx, env.current()->rules(), networkID);
            BEAST_EXPECTS(offValidity == Validity::SigBad, offReason);
            auto const disabledTer = applyDirect(env, tx);
            BEAST_EXPECTS(disabledTer == temDISABLED, transToken(disabledTer));

            // The amendment is tested before the envelope: a uov manifest in an envelope
            // that is not canonical gets the code of the amendment.
            {
                auto const ter =
                    applyDirect(env, envelope(env, manifest, account.id(), [](STObject& obj) {
                                    obj.setFieldU32(sfSourceTag, 1);
                                }));
                BEAST_EXPECTS(ter == temDISABLED, transToken(ter));
            }

            std::string reason;
            auto transaction = std::make_shared<Transaction>(tx, reason, env.app());
            env.app().getOPs().processTransaction(
                transaction, false, true, NetworkOPs::FailHard::No);
            BEAST_EXPECT(!any(router.getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));

            env.enableFeature(featureQuantumUOV);
            env.close();

            BEAST_EXPECT(!isSetManifestBeforeActivation(*tx, env.current()->rules(), networkID));
            auto const [onValidity, onReason] =
                checkValidity(router, *tx, env.current()->rules(), networkID);
            BEAST_EXPECTS(onValidity == Validity::Valid, onReason);
            expectEngineResult(submit(env, tx), "tesSUCCESS");
            env.close();
            BEAST_EXPECT(env.le(keylet::manifest(signing.reference)));
        }

        // QuantumUOV without OnChainManifests: no manifest is stored.
        {
            Env env{*this, makeConfig(), features - featureOnChainManifests};
            auto const account = jtx::fundMasterAccount(env, master.reference, "uov master");
            auto const error = submit(env, manifest)[jss::error].asString();
            BEAST_EXPECTS(error == "notEnabled", error);
            auto const ter = applyDirect(env, envelope(env, manifest, account.id()));
            BEAST_EXPECTS(ter == temDISABLED, transToken(ter));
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
                jtx::fundMasterAccount(env, uovSigned.first, "master of a uov key");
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
            BEAST_EXPECTS(
                transaction->getStatus() == TransStatus::INVALID,
                jtx::enumText(transaction->getStatus()));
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
        using namespace jtx;
        auto const all = testableAmendments();
        testSubmission(all);
        testUpdate(all);
        testRevocation(all);
        testRetrieval(all);
        testSigningKeyRetrieval(all);
        testNoAccount(all);
        testKeyInUse(all);
        testAccountDelete(all);
        testEnvelopeSequence(all);
        testRefusedFields(all);
        testBatchInner(all);
        testProposal(all);
        testEnvelopeRejections(all);
        testCanonicalFee(all);
        testFeeMismatch(all);
        testAmendmentBlocked(all);
        testNoValidatedLedger(all);
        testCorruptLedger(all);
        testRawRetrieval(all);
        testDisabled(all);
        testLegacyNetwork(all);
        testBatchInnerDisabled(all);
        testSubmitParameters(all);
        testIngressFeeMiss(all);
        testRoundStartLoad(all);
        testPublishNewer(all);
        testPublishNotOptedIn(all);
        testPublishCannotPay(all);
        testPublishOnce(all);
        testPublishAfterRetry(all);
        testValidationResolvesSigningKey(all);
        testValidationResolvesListedKey(all);
        testPeerRelayBeforeActivation(all);
        testPeerRelayBlocked(all);
        testPeerRelayFeeMiss(all);
        testDomain(all);
        testRevocationFirst(all);
        testSigningKeyProbeLimit(all);
        testSigningKeyAtFullProbation(all);
        testZeroBaseFee(all);
        testLedgerReaderEdges(all);
        testLedgerCopyUnderOtherMaster(all);
        testHeldNewerMasterCopyOnly(all);
        testValidationBeforeActivation(all);
        testValidationNoValidatedLedger(all);
        testPublishNoAccount(all);
        testPublishNoCanonicalFee(all);
        testTxFromBytes(all);
        testHeldManifestTx(all);
        testPublishSigningCopyOfOther(all);
        testAuthorityMarkers(all);
        testSecp256k1Keys(all);
        testReplayInOpenLedger(all);
        testOnePerLedger(all);
        testVerdictAcrossActivation(all);
        testAccountTxnID(all);
        testClosedLedgerFee(all);
        testOwnerAndReserve(all);
        testLedgerReadOfHeldKeys(all);
        testLedgerOutranksGossip(all);
        testGossipOverNoLedgerManifest(all);
        testGossipCacheNewerAfterRead(all);
        testLedgerCacheNewerAfterSequenceTest(all);
        testUOVSubmission(all);
        testUOVRotation(all);
        testUOVKeyInUse(all);
        testUOVLedgerOutranksGossip(all);
        testUOVLedgerReadOfHeldKey(all);
        testUOVAccountDelete(all);
        testUOVPublishCannotPay(all);
        testUOVAmendments(all);
    }
};

BEAST_DEFINE_TESTSUITE(SetManifest, app, xrpl);

}  // namespace xrpl::test
