#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>
#include <test/jtx/batch.h>
#include <test/jtx/delegate.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/regkey.h>
#include <test/jtx/rpc.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/tx/applySteps.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl::test {

// QuantumRecover moves the authority of a secp256k1 or an ed25519 key over Owner to the sending
// account, by a proof of the seed of that key.
//
// The proofs are the files of src/tests/libxrpl/protocol/data, made by `recover-prove`
// (crates/recover/prover). A proof is bound to the network ID, Owner, Account and the sequence
// of the transaction, so each case uses the accounts and the sequence its proof was made for:
// network ID 0 and sequence 10.
class QuantumRecover_test : public beast::unit_test::Suite
{
    // The sequence that each proof is bound to.
    static constexpr std::uint32_t kProofSeq = 10;

    // The text that the submit handler returns for a transaction QuantumSunset refuses.
    static constexpr char const* kRetired =
        "fails local checks: Key type retired by QuantumSunset.";

    struct Accounts
    {
        // rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh: the secp256k1 key of the seed of "masterpassphrase".
        jtx::Account master{jtx::Account::kMaster};
        // rGWrZyQqhTp9Xu7G5Pkayo7bXjH4k4QYpf: the ed25519 key of the same seed.
        jtx::Account edMaster{"masterpassphrase", KeyType::Ed25519};
        // rPMh7Pi9ct699iZUTWaytJUoHcJ7cgyziK
        jtx::Account bob{"bob"};
        jtx::Account carol{"carol"};
        // rhyKhUprSx9a4hNyaEkqnH6Si6Bz8rBt67
        jtx::Account nova{"nova", KeyType::Dilithium};
        // rshhxAoaNhfqzBupwXQZZ4AQ5FCcp9W1hx
        jtx::Account nova65{"nova65", KeyType::MLDSA65};
        jtx::Account kate{"kate", KeyType::Dilithium};
    };

    // Owner master, Account nova: the proof names master.
    static constexpr char const* kSecp256k1Seed = "seed-proof-secp256k1.bin";
    // Owner bob, Account nova: the proof names edMaster.
    static constexpr char const* kEd25519Seed = "seed-proof-ed25519.bin";
    // Owner edMaster, Account nova65: the proof names edMaster.
    static constexpr char const* kEd25519Secret = "seed-proof-ed25519-secret.bin";

    static Blob
    readProof(char const* name)
    {
        auto const path =
            std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "tests" /
            "libxrpl" / "protocol" / "data" / name;
        std::ifstream in(path, std::ios::binary);
        if (!in)
            throw std::runtime_error("cannot read " + path.string());
        return Blob(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    static json::Value
    recover(jtx::Account const& account, jtx::Account const& owner, Blob const& proof)
    {
        json::Value jv;
        jv[jss::TransactionType] = "QuantumRecover";
        jv[jss::Account] = account.human();
        jv[sfOwner.jsonName] = owner.human();
        jv[sfZKProof.jsonName] = strHex(proof);
        return jv;
    }

    // The fee of a QuantumRecover: one owner reserve.
    static jtx::Fee
    recoverFee(jtx::Env const& env)
    {
        return jtx::Fee(jtx::drops(env.current()->fees().increment));
    }

    // An Env without QuantumSunset and with each account funded. The amendment retires the key
    // of the master account, so no case funds an account after it enables the amendment.
    Accounts
    fund(jtx::Env& env)
    {
        using namespace jtx;
        Accounts a;
        BEAST_EXPECTS(a.master.human() == "rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh", a.master.human());
        BEAST_EXPECTS(
            a.edMaster.human() == "rGWrZyQqhTp9Xu7G5Pkayo7bXjH4k4QYpf", a.edMaster.human());
        BEAST_EXPECTS(a.bob.human() == "rPMh7Pi9ct699iZUTWaytJUoHcJ7cgyziK", a.bob.human());
        BEAST_EXPECTS(a.nova.human() == "rhyKhUprSx9a4hNyaEkqnH6Si6Bz8rBt67", a.nova.human());
        BEAST_EXPECTS(a.nova65.human() == "rshhxAoaNhfqzBupwXQZZ4AQ5FCcp9W1hx", a.nova65.human());
        env.fund(
            XRP(10'000),
            a.edMaster,
            a.bob,
            a.carol,
            noripple(a.nova),
            noripple(a.nova65),
            noripple(a.kate));
        env.close();
        return a;
    }

    static void
    enableSunset(jtx::Env& env)
    {
        env.enableFeature(featureQuantumSunset);
        env.close();
    }

    // Send transactions of `account` until its next sequence is `seq`.
    bool
    advanceTo(jtx::Env& env, jtx::Account const& account, std::uint32_t seq)
    {
        using namespace jtx;
        while (env.seq(account) < seq)
            env(noop(account));
        return BEAST_EXPECTS(env.seq(account) == seq, std::to_string(env.seq(account)));
    }

    void
    testMasterRecovery()
    {
        using namespace jtx;
        testcase("the master key of Owner");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        env(signers(a.master, 1, {{a.kate, 1}}));
        env.close();
        auto const signerList = env.le(keylet::signerList(a.master.id()));
        if (!BEAST_EXPECT(signerList))
            return;

        enableSunset(env);
        env(pay(a.master, a.bob, XRP(1)), Rpc("invalidTransaction", kRetired));
        if (!advanceTo(env, a.nova, kProofSeq))
            return;

        auto const before = env.balance(a.nova);
        env(recover(a.nova, a.master, readProof(kSecp256k1Seed)), recoverFee(env));
        env.close();

        // The fee is one owner reserve.
        env.require(Balance(a.nova, before - drops(env.current()->fees().increment)));

        auto const sle = env.le(a.master);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(~sfRegularKey) == a.nova.id());
        BEAST_EXPECT(sle->isFlag(lsfDisableMaster));

        // The SignerList of Owner does not change.
        auto const signerListAfter = env.le(keylet::signerList(a.master.id()));
        if (!BEAST_EXPECT(signerListAfter))
            return;
        BEAST_EXPECT(*signerListAfter == *signerList);

        // The key of the new account signs for Owner, and the retired key does not.
        auto const bobBefore = env.balance(a.bob);
        env(pay(a.master, a.bob, XRP(1)), Sig(a.nova));
        env.close();
        env.require(Balance(a.bob, bobBefore + XRP(1)));
        env(pay(a.master, a.bob, XRP(1)), Sig(a.master), Rpc("invalidTransaction", kRetired));

        // The same proof in a later transaction of the same account: the master key is disabled.
        env(recover(a.nova, a.master, readProof(kSecp256k1Seed)),
            recoverFee(env),
            Ter(tefMASTER_DISABLED));
    }

    void
    testRegularKeyRecovery()
    {
        using namespace jtx;
        testcase("the regular key of Owner");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        env(regkey(a.bob, a.edMaster));
        env.close();

        enableSunset(env);
        if (!advanceTo(env, a.nova, kProofSeq))
            return;

        env(recover(a.nova, a.bob, readProof(kEd25519Seed)), recoverFee(env));
        env.close();

        auto const sle = env.le(a.bob);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(~sfRegularKey) == a.nova.id());
        // The proof gave no authority over the master key of Owner.
        BEAST_EXPECT(!sle->isFlag(lsfDisableMaster));

        auto const before = env.balance(a.carol);
        env(pay(a.bob, a.carol, XRP(1)), Sig(a.nova));
        env.close();
        env.require(Balance(a.carol, before + XRP(1)));

        // The same proof in a later transaction: its account is no longer the regular key.
        env(recover(a.nova, a.bob, readProof(kEd25519Seed)), recoverFee(env), Ter(tefBAD_AUTH));
    }

    void
    testEd25519SecretAndMLDSA65()
    {
        using namespace jtx;
        testcase("an ed25519 secret, and an ML-DSA-65 master key of Account");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        enableSunset(env);
        if (!advanceTo(env, a.nova65, kProofSeq))
            return;

        env(recover(a.nova65, a.edMaster, readProof(kEd25519Secret)), recoverFee(env));
        env.close();

        auto const sle = env.le(a.edMaster);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(~sfRegularKey) == a.nova65.id());
        BEAST_EXPECT(sle->isFlag(lsfDisableMaster));

        auto const before = env.balance(a.bob);
        env(pay(a.edMaster, a.bob, XRP(1)), Sig(a.nova65));
        env.close();
        env.require(Balance(a.bob, before + XRP(1)));
    }

    void
    testTicket()
    {
        using namespace jtx;
        testcase("a TicketSequence in the binding");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        enableSunset(env);
        // The TicketCreate has the sequence 9, so its ticket has the sequence 10.
        if (!advanceTo(env, a.nova, kProofSeq - 1))
            return;
        env(ticket::create(a.nova, 1));
        env.close();
        BEAST_EXPECTS(env.seq(a.nova) == kProofSeq + 1, std::to_string(env.seq(a.nova)));

        env(recover(a.nova, a.master, readProof(kSecp256k1Seed)),
            ticket::Use(kProofSeq),
            recoverFee(env));
        env.close();

        auto const sle = env.le(a.master);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(~sfRegularKey) == a.nova.id());
    }

    void
    testMasterDisabled()
    {
        using namespace jtx;
        testcase("the master key of Owner is disabled");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        env(regkey(a.master, a.kate));
        env(fset(a.master, asfDisableMaster), Sig(a.master));
        env.close();

        enableSunset(env);
        if (!advanceTo(env, a.nova, kProofSeq))
            return;

        env(recover(a.nova, a.master, readProof(kSecp256k1Seed)),
            recoverFee(env),
            Ter(tefMASTER_DISABLED));
        env.close();

        auto const sle = env.le(a.master);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(~sfRegularKey) == a.kate.id());
    }

    // The authority is read when the transaction is applied. A SetRegularKey of Owner that is
    // applied before it in the same ledger takes the authority from the proven account.
    void
    testAuthorityChangedInTheSameLedger()
    {
        using namespace jtx;
        testcase("a SetRegularKey of Owner earlier in the same ledger");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        env(regkey(a.bob, a.edMaster));
        env(signers(a.bob, 1, {{a.kate, 1}}));
        env.close();

        enableSunset(env);
        if (!advanceTo(env, a.nova, kProofSeq))
            return;
        env.close();

        // preclaim reads the authority and accepts. The regular key of Owner then changes in
        // the view, and doApply reads the authority again and refuses.
        {
            OpenView overlay(&*env.closed());
            auto const jt =
                env.jt(recover(a.nova, a.bob, readProof(kEd25519Seed)), recoverFee(env));
            if (!BEAST_EXPECT(jt.stx))
                return;
            auto const pf = preflight(env.app(), overlay.rules(), *jt.stx, TapNone, env.journal);
            BEAST_EXPECTS(isTesSuccess(pf.ter), transToken(pf.ter));
            auto const pc = preclaim(pf, env.app(), overlay);
            BEAST_EXPECTS(isTesSuccess(pc.ter), transToken(pc.ter));

            auto const original = overlay.read(keylet::account(a.bob.id()));
            if (!BEAST_EXPECT(original))
                return;
            auto const changed = std::make_shared<SLE>(*original);
            changed->at(sfRegularKey) = a.kate.id();
            overlay.rawReplace(changed);

            auto const result = doApply(pc, env.app(), overlay);
            BEAST_EXPECTS(result.ter == tefBAD_AUTH, transToken(result.ter));
            BEAST_EXPECT(!result.applied);
            auto const after = overlay.read(keylet::account(a.bob.id()));
            if (!BEAST_EXPECT(after))
                return;
            BEAST_EXPECT(after->at(~sfRegularKey) == a.kate.id());
        }

        env(regkey(a.bob, a.kate), Msig(a.kate), Fee(2 * env.current()->fees().base));
        env(recover(a.nova, a.bob, readProof(kEd25519Seed)), recoverFee(env), Ter(tefBAD_AUTH));
        env.close();

        auto const sle = env.le(a.bob);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(~sfRegularKey) == a.kate.id());
    }

    void
    testRefusals()
    {
        using namespace jtx;
        testcase("refusals");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        Account const ghost{"ghost"};
        env(regkey(a.carol, a.kate));
        env(signers(a.nova, 1, {{a.kate, 1}}));
        env.close();

        enableSunset(env);
        if (!advanceTo(env, a.nova, kProofSeq))
            return;
        env.close();

        auto const proof = readProof(kSecp256k1Seed);
        auto const fee = recoverFee(env);

        // The form of the transaction.
        env(recover(a.nova, a.nova, proof), fee, Ter(temMALFORMED));
        env(recover(a.nova, a.master, Blob{}), fee, Ter(temMALFORMED));
        env(recover(a.nova, a.master, Blob(kMaxRecoveryProofBytes + 1, 0)), fee, Ter(temMALFORMED));
        env(recover(a.nova, a.master, proof), delegate::As(a.kate), fee, Ter(temINVALID));

        // The fee is one owner reserve.
        env(recover(a.nova, a.master, proof), Ter(telINSUF_FEE_P));

        // The key that signs is one full post-quantum key, and it is the master key of Account.
        // A multi-signed transaction has an empty SigningPubKey.
        env(recover(a.nova, a.master, proof), Msig(a.kate), fee, Ter(temBAD_SIGNATURE));
        {
            // An account reference in the place of the key.
            auto const jt = env.jt(recover(a.nova, a.master, proof), fee);
            if (BEAST_EXPECT(jt.stx))
            {
                // Account::id returns a copy, so the two ends of the range are of one object.
                auto const id = a.nova.id();
                Blob reference(1 + id.size(), 0xF1);
                std::copy(id.begin(), id.end(), reference.begin() + 1);
                STObject obj{*jt.stx};
                obj.setFieldVL(sfSigningPubKey, reference);
                STTx const tx{std::move(obj)};
                auto const result =
                    preflight(env.app(), env.current()->rules(), tx, TapNone, env.journal).ter;
                BEAST_EXPECTS(result == temBAD_SIGNATURE, transToken(result));
            }
        }
        {
            // A secp256k1 key: preflight1 refuses it before the transaction's own check.
            auto const jt = env.jt(recover(a.carol, a.master, proof), Sig(a.carol), fee);
            if (BEAST_EXPECT(jt.stx))
            {
                auto const result =
                    preflight(env.app(), env.current()->rules(), *jt.stx, TapNone, env.journal).ter;
                BEAST_EXPECTS(result == tefKEY_RETIRED, transToken(result));
            }
        }
        // carol has a secp256k1 master key and a post-quantum regular key. With the regular key
        // as the signer, the authority would go to the secp256k1 master key.
        env(recover(a.carol, a.master, proof), Sig(a.kate), fee, Ter(tefBAD_AUTH));

        // A batch inner transaction has no signing key.
        {
            auto const seq = env.seq(a.nova);
            env(batch::outer(a.nova, seq, batch::calcBatchFee(env, 0, 2), tfAllOrNothing),
                batch::Inner(recover(a.nova, a.master, proof), seq + 1),
                batch::Inner(pay(a.nova, a.kate, XRP(1)), seq + 2),
                Ter(temINVALID_INNER_BATCH));
        }

        // Owner does not exist.
        env(recover(a.kate, ghost, proof), fee, Ter(tecNO_TARGET));

        // Bytes that are not a proof.
        env(recover(a.kate, a.master, Blob(1'000, 0x5A)), fee, Ter(tecBAD_PROOF));

        // A composite receipt with no segment and one assumption receipt, which is such a
        // receipt again, as deep as the size limit allows: 20 bytes for each level.
        {
            Blob const level{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
            Blob nested;
            nested.reserve(kMaxRecoveryProofBytes);
            while (nested.size() + level.size() <= kMaxRecoveryProofBytes)
                nested.insert(nested.end(), level.begin(), level.end());
            env(recover(a.kate, a.master, nested), fee, Ter(tecBAD_PROOF));
        }

        // A proof whose account has no authority over Owner: bob has no regular key.
        env(recover(a.kate, a.bob, readProof(kEd25519Seed)), fee, Ter(tefBAD_AUTH));

        // The owner's proof, copied into the transaction of another sender, pays the fee and
        // changes nothing.
        {
            auto const before = env.balance(a.kate);
            env(recover(a.kate, a.master, proof), fee, Ter(tecBAD_PROOF));
            env.close();
            env.require(Balance(a.kate, before - drops(env.current()->fees().increment)));
        }

        // The proof in a transaction of its account with a later sequence.
        BEAST_EXPECTS(env.seq(a.nova) == kProofSeq, std::to_string(env.seq(a.nova)));
        env(noop(a.nova));
        env(recover(a.nova, a.master, proof), fee, Ter(tecBAD_PROOF));
        env.close();

        auto const masterAfter = env.le(a.master);
        if (!BEAST_EXPECT(masterAfter))
            return;
        BEAST_EXPECT(!masterAfter->isFieldPresent(sfRegularKey));
        BEAST_EXPECT(!masterAfter->isFlag(lsfDisableMaster));
    }

    void
    testNetworkID()
    {
        using namespace jtx;
        testcase("another network ID");

        // The proof is bound to the network ID 0.
        Env env{
            *this,
            envconfig([](std::unique_ptr<Config> cfg) {
                cfg->networkId = 1025;
                return cfg;
            }),
            testableAmendments()};
        auto const a = fund(env);
        enableSunset(env);
        if (!advanceTo(env, a.nova, kProofSeq))
            return;

        env(recover(a.nova, a.master, readProof(kSecp256k1Seed)),
            recoverFee(env),
            Ter(tecBAD_PROOF));
        env.close();

        auto const sle = env.le(a.master);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(!sle->isFieldPresent(sfRegularKey));
    }

    void
    testDisabled()
    {
        using namespace jtx;
        testcase("disabled without QuantumSunset");

        Env env{*this, testableAmendments()};
        auto const a = fund(env);
        if (!advanceTo(env, a.nova, kProofSeq))
            return;

        env(recover(a.nova, a.master, readProof(kSecp256k1Seed)),
            recoverFee(env),
            Ter(temDISABLED));
        env.close();

        auto const sle = env.le(a.master);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(!sle->isFieldPresent(sfRegularKey));
        BEAST_EXPECT(!sle->isFlag(lsfDisableMaster));
    }

public:
    void
    run() override
    {
        testMasterRecovery();
        testRegularKeyRecovery();
        testEd25519SecretAndMLDSA65();
        testTicket();
        testMasterDisabled();
        testAuthorityChangedInTheSameLedger();
        testRefusals();
        testNetworkID();
        testDisabled();
    }
};

BEAST_DEFINE_TESTSUITE(QuantumRecover, app, xrpl);

}  // namespace xrpl::test
