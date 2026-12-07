
#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/consensus/LedgerTrie.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

class RCLValidations_test : public beast::unit_test::Suite
{
    void
    testChangeTrusted()
    {
        testcase("Change validation trusted status");
        auto const keys = randomKeyPair(KeyType::Secp256k1);
        auto const v = std::make_shared<STValidation>(
            xrpl::NetClock::time_point{},
            keys.first,
            keys.second,
            calcNodeID(keys.first),
            [&](STValidation& v) { v.setFieldU32(sfLedgerSequence, 123456); });

        BEAST_EXPECT(v->isTrusted());
        v->setUntrusted();
        BEAST_EXPECT(!v->isTrusted());

        RCLValidation rcv{v};
        BEAST_EXPECT(!rcv.trusted());
        rcv.setTrusted();
        BEAST_EXPECT(rcv.trusted());
        rcv.setUntrusted();
        BEAST_EXPECT(!rcv.trusted());
    }

    void
    testRCLValidatedLedger()
    {
        testcase("RCLValidatedLedger ancestry");

        using Seq = RCLValidatedLedger::Seq;
        using ID = RCLValidatedLedger::ID;

        // This tests RCLValidatedLedger properly implements the type
        // requirements of a LedgerTrie ledger, with its added behavior that
        // only the 256 prior ledger hashes are available to determine ancestry.
        Seq const maxAncestors = 256;

        //----------------------------------------------------------------------
        // Generate two ledger histories that agree on the first maxAncestors
        // ledgers, then diverge.

        std::vector<std::shared_ptr<Ledger const>> history;

        jtx::Env env(*this);
        Config const config;
        auto prev = std::make_shared<Ledger const>(
            kCreateGenesis,
            Rules{config.features},
            config.fees.toFees(),
            std::vector<UInt256>{},
            env.app().getNodeFamily());
        history.push_back(prev);
        for (auto i = 0; i < ((2 * maxAncestors) + 1); ++i)
        {
            auto const next =
                std::make_shared<Ledger>(*prev, env.app().getTimeKeeper().closeTime());
            next->updateSkipList();
            history.push_back(next);
            prev = next;
        }

        // altHistory agrees with first half of regular history
        Seq const diverge = history.size() / 2;
        std::vector<std::shared_ptr<Ledger const>> altHistory(
            history.begin(), history.begin() + diverge);
        // advance clock to get new ledgers
        using namespace std::chrono_literals;
        env.timeKeeper().set(env.timeKeeper().now() + 1200s);
        prev = altHistory.back();
        bool forceHash = true;
        while (altHistory.size() < history.size())
        {
            auto const next =
                std::make_shared<Ledger>(*prev, env.app().getTimeKeeper().closeTime());
            // Force a different hash on the first iteration
            next->updateSkipList();
            BEAST_EXPECT(next->read(keylet::feeSettings()));
            if (forceHash)
            {
                BEAST_EXPECT(next->setImmutable());
                forceHash = false;
            }

            altHistory.push_back(next);
            prev = next;
        }

        //----------------------------------------------------------------------

        // Empty ledger
        {
            RCLValidatedLedger const a{RCLValidatedLedger::MakeGenesis{}};
            BEAST_EXPECT(a.seq() == Seq{0});
            BEAST_EXPECT(a[Seq{0}] == ID{0});
            BEAST_EXPECT(a.minSeq() == Seq{0});
        }

        // Full history ledgers
        {
            std::shared_ptr<Ledger const> const ledger = history.back();
            RCLValidatedLedger const a{ledger, env.journal};
            BEAST_EXPECT(a.seq() == ledger->header().seq);
            BEAST_EXPECT(a.minSeq() == a.seq() - maxAncestors);
            // Ensure the ancestral 256 ledgers have proper ID
            for (Seq s = a.seq(); s > 0; s--)
            {
                if (s >= a.minSeq())
                {
                    BEAST_EXPECT(a[s] == history[s - 1]->header().hash);
                }
                else
                {
                    BEAST_EXPECT(a[s] == ID{0});
                }
            }
        }

        // Mismatch tests

        // Empty with non-empty
        {
            RCLValidatedLedger const a{RCLValidatedLedger::MakeGenesis{}};

            for (auto const& ledger : {history.back(), history[maxAncestors - 1]})
            {
                RCLValidatedLedger const b{ledger, env.journal};
                BEAST_EXPECT(mismatch(a, b) == 1);
                BEAST_EXPECT(mismatch(b, a) == 1);
            }
        }
        // Same chains, different seqs
        {
            RCLValidatedLedger const a{history.back(), env.journal};
            for (Seq s = a.seq(); s > 0; s--)
            {
                RCLValidatedLedger const b{history[s - 1], env.journal};
                if (s >= a.minSeq())
                {
                    BEAST_EXPECT(mismatch(a, b) == b.seq() + 1);
                    BEAST_EXPECT(mismatch(b, a) == b.seq() + 1);
                }
                else
                {
                    BEAST_EXPECT(mismatch(a, b) == Seq{1});
                    BEAST_EXPECT(mismatch(b, a) == Seq{1});
                }
            }
        }
        // Different chains, same seqs
        {
            // Alt history diverged at history.size()/2
            for (Seq s = 1; s < history.size(); ++s)
            {
                RCLValidatedLedger const a{history[s - 1], env.journal};
                RCLValidatedLedger const b{altHistory[s - 1], env.journal};

                BEAST_EXPECT(a.seq() == b.seq());
                if (s <= diverge)
                {
                    BEAST_EXPECT(a[a.seq()] == b[b.seq()]);
                    BEAST_EXPECT(mismatch(a, b) == a.seq() + 1);
                    BEAST_EXPECT(mismatch(b, a) == a.seq() + 1);
                }
                else
                {
                    BEAST_EXPECT(a[a.seq()] != b[b.seq()]);
                    BEAST_EXPECT(mismatch(a, b) == diverge + 1);
                    BEAST_EXPECT(mismatch(b, a) == diverge + 1);
                }
            }
        }
        // Different chains, different seqs
        {
            // Compare around the divergence point
            RCLValidatedLedger const a{history[diverge], env.journal};
            for (Seq offset = diverge / 2; offset < 3 * diverge / 2; ++offset)
            {
                RCLValidatedLedger const b{altHistory[offset - 1], env.journal};
                if (offset <= diverge)
                {
                    BEAST_EXPECT(mismatch(a, b) == b.seq() + 1);
                }
                else
                {
                    BEAST_EXPECT(mismatch(a, b) == diverge + 1);
                }
            }
        }
    }

    void
    testLedgerTrieRCLValidatedLedger()
    {
        testcase("RCLValidatedLedger LedgerTrie");

        // This test exposes an issue with the limited 256
        // ancestor hash design of RCLValidatedLedger.
        // There is only a single chain of validated ledgers
        // but the 256 gap causes a "split" in the LedgerTrie
        // due to the lack of ancestry information for a later ledger.
        // This exposes a bug in which we are unable to remove
        // support for a ledger hash which is already in the trie.

        using Seq = RCLValidatedLedger::Seq;

        // Max known ancestors for each ledger
        Seq const maxAncestors = 256;
        std::vector<std::shared_ptr<Ledger const>> history;

        // Generate a chain of 256 + 10 ledgers
        jtx::Env env(*this);
        auto& j = env.journal;
        Config const config;
        auto prev = std::make_shared<Ledger const>(
            kCreateGenesis,
            Rules{config.features},
            config.fees.toFees(),
            std::vector<UInt256>{},
            env.app().getNodeFamily());
        history.push_back(prev);
        for (auto i = 0; i < (maxAncestors + 10); ++i)
        {
            auto const next =
                std::make_shared<Ledger>(*prev, env.app().getTimeKeeper().closeTime());
            next->updateSkipList();
            history.push_back(next);
            prev = next;
        }

        LedgerTrie<RCLValidatedLedger> trie;

        // First, create the single branch trie, with ledgers
        // separated by exactly 256 ledgers
        auto const ledg002 = RCLValidatedLedger{history[1], j};
        auto const ledg258 = RCLValidatedLedger{history[257], j};
        auto const ledg259 = RCLValidatedLedger{history[258], j};

        trie.insert(ledg002);
        trie.insert(ledg258, 4);
        // trie.dump(std::cout);
        // 000000[0,1)(T:0,B:5)
        //                     |-AB868A..36C8[1,3)(T:1,B:5)
        //                                                 |-AB868A..37C8[3,259)(T:4,B:4)
        BEAST_EXPECT(trie.tipSupport(ledg002) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg002) == 5);
        BEAST_EXPECT(trie.tipSupport(ledg258) == 4);
        BEAST_EXPECT(trie.branchSupport(ledg258) == 4);

        // Move three of the s258 ledgers to s259, which splits the trie
        // due to the 256 ancestry limit
        BEAST_EXPECT(trie.remove(ledg258, 3));
        trie.insert(ledg259, 3);
        [[maybe_unused]] auto const unused1 = trie.getPreferred(1);
        // trie.dump(std::cout);
        // 000000[0,1)(T:0,B:5)
        //                     |-AB868A..37C9[1,260)(T:3,B:3)
        //                     |-AB868A..36C8[1,3)(T:1,B:2)
        //                                                 |-AB868A..37C8[3,259)(T:1,B:1)
        BEAST_EXPECT(trie.tipSupport(ledg002) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg002) == 2);
        BEAST_EXPECT(trie.tipSupport(ledg258) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg258) == 1);
        BEAST_EXPECT(trie.tipSupport(ledg259) == 3);
        BEAST_EXPECT(trie.branchSupport(ledg259) == 3);

        // The last call to trie.getPreferred cycled the children of the root
        // node to make the new branch the first child (since it has support 3)
        // then verify the remove call works
        // past bug: remove had assumed the first child of a node in the trie
        //      which matches is the *only* child in the trie which matches.
        //      This is **NOT** true with the limited 256 ledger ancestry
        //      quirk of RCLValidation and prevents deleting the old support
        //      for ledger 257

        BEAST_EXPECT(trie.remove(RCLValidatedLedger{history[257], env.journal}, 1));
        trie.insert(RCLValidatedLedger{history[258], env.journal}, 1);
        [[maybe_unused]] auto const unused2 = trie.getPreferred(1);
        // trie.dump(std::cout);
        // 000000[0,1)(T:0,B:5)
        //                      |-AB868A..37C9[1,260)(T:4,B:4)
        //                      |-AB868A..36C8[1,3)(T:1,B:1)
        BEAST_EXPECT(trie.tipSupport(ledg002) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg002) == 1);
        BEAST_EXPECT(trie.tipSupport(ledg258) == 0);
        // 258 no longer lives on a tip in the tree, BUT it is an ancestor
        // of 259 which is a tip and therefore gets it's branchSupport value
        // implicitly
        BEAST_EXPECT(trie.branchSupport(ledg258) == 4);
        BEAST_EXPECT(trie.tipSupport(ledg259) == 4);
        BEAST_EXPECT(trie.branchSupport(ledg259) == 4);
    }

    // A full validation of ledger `hash` with sequence `seq`, signed by
    // `signer` at `signTime`, as a peer sends it. `cookie` is the cookie of
    // the server that signed it.
    static std::shared_ptr<STValidation>
    peerValidation(
        jtx::Account const& signer,
        NetClock::time_point signTime,
        UInt256 const& hash,
        std::uint32_t seq,
        std::optional<std::uint64_t> cookie = std::nullopt)
    {
        auto val = std::make_shared<STValidation>(
            signTime, signer.pk(), signer.sk(), calcNodeID(signer.pk()), [&](STValidation& v) {
                v.setFieldH256(sfLedgerHash, hash);
                v.setFieldU32(sfLedgerSequence, seq);
                if (cookie)
                    v.setFieldU64(sfCookie, *cookie);
                v.setFlag(kVfFullValidation);
            });
        // The constructor trusts the validation, and a validation from a
        // peer is not trusted until the handler finds its key trusted.
        val->setUntrusted();
        return val;
    }

    // The number of times that `text` is in `logs`.
    static std::size_t
    count(std::string const& logs, std::string const& text)
    {
        std::size_t found = 0;
        for (auto at = logs.find(text); at != std::string::npos;
             at = logs.find(text, at + text.size()))
            ++found;
        return found;
    }

    void
    testHandleNewValidationTrusted()
    {
        testcase("handleNewValidation reports the faults of a trusted validator");
        using namespace jtx;
        using namespace std::chrono_literals;

        // A validation is signed with a secp256k1 key only.
        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};
        Account const plain{"plain", KeyType::Secp256k1};
        Account const stranger{"stranger", KeyType::Secp256k1};
        auto const keyText = [](Account const& account) {
            return toBase58(TokenType::NodePublic, account.pk());
        };

        std::string logs;
        std::string seqText;
        std::string hashText;
        {
            // The log is captured at error severity, which is the severity of
            // a report about a trusted validator.
            Env env{
                *this,
                envconfig(),
                testableAmendments(),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Error};

            // The server trusts `master`, which signs with `ephemeral`, and
            // `plain`, which signs with its master key. The keys are in the
            // trusted set after the round of the close.
            BEAST_EXPECT(env.app().getValidators().load(
                std::nullopt, {keyText(master), keyText(plain)}, {}));
            auto manifest = deserializeManifest(makeManifest(master, ephemeral, 1));
            if (!BEAST_EXPECT(manifest))
                return;
            auto const disposition = env.app().getValidatorManifests().applyManifest(
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access) BEAST_EXPECT checked it
                std::move(*manifest),
                ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
            env.close();

            auto const now = env.timeKeeper().now();
            auto const hash = env.closed()->header().hash;
            auto const seq = env.closed()->header().seq;
            UInt256 const otherHash{1};
            seqText = std::to_string(seq);
            hashText = to_string(hash);
            auto& validations = env.app().getValidations();

            // A current validation of a trusted validator is kept. With
            // BypassAccept::Yes the handler logs that it does not check the
            // ledger for acceptance.
            {
                test::StreamSink sink{beast::Severity::Trace};
                handleNewValidation(
                    env.app(),
                    peerValidation(ephemeral, now, hash, seq),
                    "test",
                    BypassAccept::Yes,
                    beast::Journal{sink});
                auto const trusted = validations.numTrustedForLedger(hash);
                BEAST_EXPECTS(trusted == 1, std::to_string(trusted));
                auto const text = sink.messages().str();
                BEAST_EXPECTS(
                    text == "Bypassing checkAccept for validation " + hashText + "\n", text);
            }

            // Another ledger with the same sequence.
            handleNewValidation(env.app(), peerValidation(ephemeral, now, otherHash, seq), "test");

            // The same ledger from a server with another cookie.
            handleNewValidation(env.app(), peerValidation(ephemeral, now, hash, seq, 7), "test");

            // A validation that was signed one hour ago is stale, and the
            // handler reports no fault for it.
            handleNewValidation(
                env.app(), peerValidation(ephemeral, now - 1h, otherHash, seq + 1), "test");

            // A trusted validator that signs with its master key.
            handleNewValidation(env.app(), peerValidation(plain, now, hash, seq), "test");
            handleNewValidation(env.app(), peerValidation(plain, now, otherHash, seq), "test");
            {
                auto const trusted = validations.numTrustedForLedger(hash);
                BEAST_EXPECTS(trusted == 2, std::to_string(trusted));
            }

            // A report about a validator that is not trusted has info
            // severity, so this server writes none.
            handleNewValidation(env.app(), peerValidation(stranger, now, hash, seq), "test");
            handleNewValidation(env.app(), peerValidation(stranger, now, otherHash, seq), "test");
        }

        std::string const detector{"Byzantine Behavior Detector: "};
        auto const signedByEphemeral =
            detector + "trusted " + keyText(ephemeral) + ":" + keyText(master) + ": ";
        BEAST_EXPECTS(
            count(logs, signedByEphemeral + "Conflicting validation for " + seqText + "!") == 1,
            logs);
        BEAST_EXPECTS(
            count(
                logs,
                signedByEphemeral + "Multiple validations for " + seqText + "/" + hashText + "!") ==
                1,
            logs);
        BEAST_EXPECTS(
            count(
                logs,
                detector + "trusted " + keyText(plain) + ": Conflicting validation for " + seqText +
                    "!") == 1,
            logs);
        BEAST_EXPECTS(count(logs, detector) == 3, logs);
    }

    void
    testHandleNewValidationUntrusted()
    {
        testcase("handleNewValidation reports the faults of a validator that is not trusted");
        using namespace jtx;

        Account const stranger{"stranger", KeyType::Secp256k1};
        auto const key = toBase58(TokenType::NodePublic, stranger.pk());

        std::string logs;
        std::string seqText;
        std::string hashText;
        {
            // The log is captured at info severity, which is the severity of
            // a report about a validator that is not trusted.
            Env env{
                *this,
                envconfig(),
                testableAmendments(),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Info};
            env.close();

            auto const now = env.timeKeeper().now();
            auto const hash = env.closed()->header().hash;
            auto const seq = env.closed()->header().seq;
            seqText = std::to_string(seq);
            hashText = to_string(hash);

            handleNewValidation(env.app(), peerValidation(stranger, now, hash, seq), "test");
            auto const trusted = env.app().getValidations().numTrustedForLedger(hash);
            BEAST_EXPECTS(trusted == 0, std::to_string(trusted));

            // Another ledger with the same sequence.
            handleNewValidation(env.app(), peerValidation(stranger, now, UInt256{1}, seq), "test");

            // The same ledger from a server with another cookie.
            handleNewValidation(env.app(), peerValidation(stranger, now, hash, seq, 7), "test");
        }

        std::string const detector{"Byzantine Behavior Detector: "};
        BEAST_EXPECTS(
            count(
                logs,
                detector + "untrusted " + key + ": Conflicting validation for " + seqText + "!") ==
                1,
            logs);
        BEAST_EXPECTS(
            count(
                logs,
                detector + "untrusted " + key + ": Multiple validations for " + seqText + "/" +
                    hashText + "!") == 1,
            logs);
        BEAST_EXPECTS(count(logs, detector) == 2, logs);
    }

public:
    void
    run() override
    {
        testChangeTrusted();
        testRCLValidatedLedger();
        testLedgerTrieRCLValidatedLedger();
        testHandleNewValidationTrusted();
        testHandleNewValidationUntrusted();
    }
};

BEAST_DEFINE_TESTSUITE(RCLValidations, app, xrpl);

}  // namespace xrpl::test
