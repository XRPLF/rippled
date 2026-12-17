#include <test/app/ConfidentialMPTMigrateVectors.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/LatticeConfidential.h>
#include <test/jtx/deposit.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/ter.h>
#include <test/jtx/txflags.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ConfidentialTransfer.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LatticeConfidential.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl {

namespace {

namespace lt = test::jtx::lether;

constexpr std::uint32_t kIssuanceFlags =
    tfMPTCanTransfer | tfMPTCanLock | tfMPTCanClawback | tfMPTCanHoldConfidentialBalance;

// What bob holds when the setup ends: a Convert that he merged, and a second
// Convert that he did not merge. A Send does not fill the inbox here: the
// ledger adds its ciphertext with a factor that it takes from the first bytes
// of the Send proof, and that proof has random values, so the inbox would
// have other bytes in each run.
constexpr std::uint32_t kBobSpending = 300;
constexpr std::uint32_t kBobInbox = 200;

// The seeds of the encryptions of the two moves. A receipt holds for one
// encryption, so these are part of the stored vectors.
constexpr std::uint64_t kBobSeed = 201;
constexpr std::uint64_t kCarolSeed = 202;

std::string
hex(Buffer const& b)
{
    return strHex(Slice(b.data(), b.size()));
}

std::string
filled(std::size_t size, std::uint8_t byte = 0)
{
    return strHex(std::vector<std::uint8_t>(size, byte));
}

// A private key or a blinding factor that is the same in each run.
Buffer
fixed(std::size_t size, std::uint8_t byte)
{
    std::vector<std::uint8_t> const bytes(size, byte);
    return Buffer(bytes.data(), bytes.size());
}

Buffer
decode(std::string_view base64)
{
    auto const bytes = base64Decode(base64);
    return Buffer(bytes.data(), bytes.size());
}

bool
same(lattice::Ciphertext const& a, lattice::Ciphertext const& b)
{
    return a.u == b.u && a.v == b.v;
}

// What the setup makes.
struct Setup
{
    std::uint32_t flags = kIssuanceFlags;
    // Above the largest amount that the EC test helper decrypts, the setup
    // makes bob's Convert only.
    std::uint64_t bobConvert = kBobSpending;
    bool lattice = true;
    bool migration = true;
};

// An issuer, an auditor and three holders of one issuance. Each holder has an
// EC-ElGamal confidential balance that the transactions of ConfidentialTransfer
// made while ConfidentialTransferLattice was off. Each key, each blinding
// factor and the order of the transactions are fixed, so the MPToken of bob
// and the MPToken of carol hold the same bytes in each run. erin takes the
// Send of carol, and her inbox does not. Then the two amendments are enabled.
class Migration
{
public:
    test::jtx::Env& env;
    test::jtx::Account const alice{"alice"};
    test::jtx::Account const bob{"bob"};
    test::jtx::Account const carol{"carol"};
    test::jtx::Account const dave{"dave"};
    test::jtx::Account const erin{"erin"};
    test::jtx::MPTTester mpt;
    lt::Secret const issuerKey = lt::makeSecret(101);
    lt::Secret const bobKey = lt::makeSecret(102);
    lt::Secret const carolKey = lt::makeSecret(103);

    explicit Migration(test::jtx::Env& e, Setup const& setup = {})
        : env(e), mpt(e, alice, {.holders = {bob, carol, erin}, .auditor = dave})
    {
        mpt.create({.ownerCount = 1, .flags = setup.flags});
        for (auto const& holder : {bob, carol, erin})
        {
            mpt.authorize({.account = holder});
            if ((setup.flags & tfMPTRequireAuth) != 0)
                mpt.authorize({.account = alice, .holder = holder});
        }
        mpt.pay(alice, bob, setup.bobConvert + 1'000);
        mpt.pay(alice, carol, 1'000);
        mpt.pay(alice, erin, 1'000);

        // The issuer and the auditor each rotate their key one time before a
        // holder converts, so the issuance holds each field of the EC key
        // rotation.
        for (std::uint8_t round = 0; round < 2; ++round)
        {
            mpt.setKeyPair(alice, fixed(kEcPrivKeyLength, static_cast<std::uint8_t>(0x11 + round)));
            mpt.setKeyPair(dave, fixed(kEcPrivKeyLength, static_cast<std::uint8_t>(0x41 + round)));
            mpt.set(
                {.account = alice,
                 .issuerPubKey = mpt.getPubKey(alice),
                 .auditorPubKey = mpt.getPubKey(dave)});
        }
        mpt.setKeyPair(bob, fixed(kEcPrivKeyLength, 0x21));
        mpt.setKeyPair(carol, fixed(kEcPrivKeyLength, 0x31));
        mpt.setKeyPair(erin, fixed(kEcPrivKeyLength, 0x61));

        if (setup.bobConvert > kBobSpending)
        {
            env(mpt.convertJV(
                {.account = bob,
                 .amt = setup.bobConvert,
                 .holderPubKey = mpt.getPubKey(bob),
                 .blindingFactor = fixed(kEcBlindingFactorLength, 0x51)},
                env.seq(bob)));
        }
        else
        {
            mpt.convert(
                {.account = bob,
                 .amt = kBobSpending,
                 .holderPubKey = mpt.getPubKey(bob),
                 .blindingFactor = fixed(kEcBlindingFactorLength, 0x51)});
            mpt.mergeInbox({.account = bob});
            mpt.convert(
                {.account = carol,
                 .amt = kBobInbox,
                 .holderPubKey = mpt.getPubKey(carol),
                 .blindingFactor = fixed(kEcBlindingFactorLength, 0x52)});
            mpt.mergeInbox({.account = carol});
            mpt.convert(
                {.account = erin,
                 .amt = 100,
                 .holderPubKey = mpt.getPubKey(erin),
                 .blindingFactor = fixed(kEcBlindingFactorLength, 0x55)});
            // carol sends all that she holds, so her balance is an amount 0
            // in a ciphertext that is not the canonical zero.
            mpt.send(
                {.account = carol,
                 .dest = erin,
                 .amt = kBobInbox,
                 .blindingFactor = fixed(kEcBlindingFactorLength, 0x53)});
            mpt.convert(
                {.account = bob,
                 .amt = kBobInbox,
                 .blindingFactor = fixed(kEcBlindingFactorLength, 0x54)});
        }
        env.close();

        if (setup.lattice)
            env.enableFeature(featureConfidentialTransferLattice);
        if (setup.migration)
            env.enableFeature(featureConfidentialMPTMigration);
        env.close();
    }

    [[nodiscard]] MPTID const&
    id() const
    {
        return mpt.issuanceID();
    }

    // The fee of a transaction with a lattice proof by default.
    [[nodiscard]] test::jtx::Fee
    proofFee(std::uint64_t bases = kLatticeFeeMultiplier + 1) const
    {
        return test::jtx::Fee(
            static_cast<std::uint64_t>(env.current()->fees().base.drops()) * bases);
    }

    [[nodiscard]] json::Value
    base(char const* type, test::jtx::Account const& account) const
    {
        json::Value jv;
        jv[jss::TransactionType] = type;
        jv[jss::Account] = account.human();
        jv[sfMPTokenIssuanceID.jsonName] = to_string(id());
        return jv;
    }

    [[nodiscard]] Buffer
    registerProof(TxType type, test::jtx::Account const& account, lt::Secret const& key) const
    {
        return lt::proveRegister(
            key, getRegisterContextHash(type, account.id(), id(), env.seq(account)));
    }

    // The issuer's step: a lattice key over the stored EC key.
    [[nodiscard]] json::Value
    issuerStep(lt::Secret const& key) const
    {
        auto jv = base(jss::MPTokenIssuanceSet, alice);
        jv[sfIssuerEncryptionKey.jsonName] = hex(key.keyBytes);
        jv[sfZKProof.jsonName] = hex(registerProof(ttMPTOKEN_ISSUANCE_SET, alice, key));
        return jv;
    }

    [[nodiscard]] std::shared_ptr<SLE const>
    issuance() const
    {
        auto const sle = env.le(keylet::mptokenIssuance(id()));
        if (!sle)
            Throw<std::runtime_error>("migrate test: no MPTokenIssuance");
        return sle;
    }

    [[nodiscard]] std::shared_ptr<SLE const>
    token(test::jtx::Account const& holder) const
    {
        auto const sle = env.le(keylet::mptoken(id(), holder.id()));
        if (!sle)
            Throw<std::runtime_error>("migrate test: no MPToken");
        return sle;
    }

    [[nodiscard]] lattice::Ciphertext
    read(test::jtx::Account const& holder, SF_VL const& field) const
    {
        auto const ciphertext = readLatticeCiphertext(*token(holder), field);
        if (!ciphertext)
            Throw<std::runtime_error>("migrate test: no lattice ciphertext");
        return *ciphertext;
    }

    [[nodiscard]] std::uint32_t
    version(test::jtx::Account const& holder) const
    {
        return (*token(holder))[~sfConfidentialBalanceVersion].value_or(0);
    }

    // A ConfidentialMPTMigrate of the holder: the new key, a fresh encryption
    // of the amount, the receipt and the register proof of the new key.
    [[nodiscard]] json::Value
    migrate(
        test::jtx::Account const& holder,
        lt::Secret const& key,
        std::uint32_t amount,
        std::uint64_t seed,
        Buffer const& receipt) const
    {
        auto const encryption = lt::encryptBalance(key.key, issuerKey.key, amount, seed);
        auto jv = base(jss::ConfidentialMPTMigrate, holder);
        jv[sfHolderEncryptionKey.jsonName] = hex(key.keyBytes);
        jv[sfHolderEncryptedAmount.jsonName] = hex(encryption.holder);
        jv[sfIssuerEncryptedAmount.jsonName] = hex(encryption.issuer);
        jv[sfZKProof.jsonName] =
            hex(receipt) + hex(registerProof(ttCONFIDENTIAL_MPT_MIGRATE, holder, key));
        return jv;
    }

    [[nodiscard]] json::Value
    migrateBob() const
    {
        return migrate(
            bob, bobKey, kBobSpending + kBobInbox, kBobSeed, decode(test::kMigrateReceiptBob));
    }

    [[nodiscard]] json::Value
    migrateCarol() const
    {
        return migrate(carol, carolKey, 0, kCarolSeed, decode(test::kMigrateReceiptCarol));
    }

    // The binding of a ConfidentialMPTMigrate at the holder's next sequence.
    [[nodiscard]] std::string
    binding(json::Value const& tx, test::jtx::Account const& holder)
    {
        return to_string(getMigrateBinding(*env.jt(tx).stx, *issuance(), *token(holder)));
    }

    // The input file of migrate-prove for a ConfidentialMPTMigrate at the
    // holder's next sequence: the bytes that the binding hashes, and the
    // secret values of the holder.
    [[nodiscard]] json::Value
    proverInput(
        char const* name,
        test::jtx::Account const& holder,
        lt::Secret const& key,
        std::uint32_t spendingAmount,
        std::uint32_t inboxAmount,
        std::uint64_t seed)
    {
        auto const encryption =
            lt::encryptBalance(key.key, issuerKey.key, spendingAmount + inboxAmount, seed);
        auto const tx = migrate(holder, key, spendingAmount + inboxAmount, seed, Buffer{});
        auto const mptoken = token(holder);

        Serializer s(54);
        s.add16(safeCast<std::uint16_t>(ttCONFIDENTIAL_MPT_MIGRATE));
        s.addBitString(holder.id());
        s.addBitString(id());
        s.add32(env.seq(holder));
        s.add32(version(holder));

        json::Value pub;
        pub["context"] = to_string(sha512Half(s.slice()));
        pub["old_holder_key"] = strHex(mptoken->getFieldVL(sfHolderEncryptionKey));
        pub["old_spending"] = strHex(mptoken->getFieldVL(sfConfidentialBalanceSpending));
        pub["old_inbox"] = strHex(mptoken->getFieldVL(sfConfidentialBalanceInbox));
        pub["new_holder_key"] = hex(key.keyBytes);
        pub["issuer_key"] = strHex(issuance()->getFieldVL(sfIssuerEncryptionKey));
        pub["holder_encrypted_amount"] = hex(encryption.holder);
        pub["issuer_encrypted_amount"] = hex(encryption.issuer);

        auto const privateKey = mpt.getPrivKey(holder);
        if (!privateKey)
            Throw<std::runtime_error>("migrate test: no ElGamal private key");
        json::Value secret;
        secret["x"] = hex(*privateKey);
        secret["m_s"] = spendingAmount;
        secret["m_i"] = inboxAmount;
        secret["r"] = hex(encryption.r);
        secret["e_u"] = hex(encryption.eu);
        secret["y"] = hex(encryption.y);

        json::Value file;
        file["name"] = name;
        file["expect"] = "accept";
        file["binding"] = binding(tx, holder);
        file["public"] = pub;
        file["secret"] = secret;
        return file;
    }
};

}  // namespace

class ConfidentialMPTMigrate_test : public beast::unit_test::Suite
{
    FeatureBitset const all_{test::jtx::testableAmendments()};
    // The setup runs with the transactions of ConfidentialTransfer.
    FeatureBitset const ec_{
        all_ - featureConfidentialTransferLattice - featureConfidentialMPTMigration};

    // The stored receipt holds for this transaction only when the setup gives
    // the bytes that it gave when the receipt was made.
    void
    expectStoredBinding(
        Migration& s,
        json::Value const& tx,
        test::jtx::Account const& holder,
        std::string_view stored)
    {
        BEAST_EXPECTS(
            s.binding(tx, holder) == stored,
            "the setup or the transaction changed: write the inputs with the manual suite "
            "ConfidentialMPTMigrateInputs and make the receipts again with migrate-prove; got " +
                s.binding(tx, holder));
    }

    // A transaction with a tec result takes its fee and nothing else from the sender.
    void
    expectFeeOnly(
        Migration& s,
        json::Value const& tx,
        test::jtx::Account const& sender,
        TER expected)
    {
        using namespace test::jtx;
        auto const before = s.env.balance(sender);
        auto const fee = s.env.current()->fees().base * (kLatticeFeeMultiplier + 1);
        s.env(tx, s.proofFee(), Ter(expected));
        BEAST_EXPECT(s.env.balance(sender) == before - fee);
    }

    // Each transaction of the lattice path on a holder whose EC balance did
    // not move is refused.
    static void
    expectLatticeRefused(Migration& s)
    {
        using namespace test::jtx;
        auto& env = s.env;

        auto convert = s.base(jss::ConfidentialMPTConvert, s.bob);
        convert[sfMPTAmount.jsonName] = "10";
        env(convert, Ter(tecNO_PERMISSION));
        // A Convert with a key does not reach the check of the stored key
        // (tecDUPLICATE). Before the issuer's step the issuance holds an
        // auditor key, and a lattice Convert has no auditor amount. After it,
        // the mirror of the MPToken is not at the key epoch of the issuance,
        // which ConfidentialMPTKeyRotation checks.
        convert[sfHolderEncryptionKey.jsonName] = hex(s.bobKey.keyBytes);
        convert[sfZKProof.jsonName] =
            hex(s.registerProof(ttCONFIDENTIAL_MPT_CONVERT, s.bob, s.bobKey));
        env(convert, s.proofFee(), Ter(tecNO_PERMISSION));

        env(s.base(jss::ConfidentialMPTMergeInbox, s.bob), Ter(tecNO_PERMISSION));

        auto send = s.base(jss::ConfidentialMPTSend, s.bob);
        send[jss::Destination] = s.carol.human();
        send[sfSenderEncryptedAmount.jsonName] = filled(lattice::kCiphertextBytes);
        send[sfDestinationEncryptedAmount.jsonName] = filled(kLatticePartLength);
        send[sfIssuerEncryptedAmount.jsonName] = filled(kLatticePartLength);
        send[sfZKProof.jsonName] = filled(100);
        env(send, s.proofFee(), Ter(tecNO_PERMISSION));

        auto convertBack = s.base(jss::ConfidentialMPTConvertBack, s.bob);
        convertBack[sfMPTAmount.jsonName] = "10";
        convertBack[sfZKProof.jsonName] = filled(100);
        env(convertBack, s.proofFee(), Ter(tecNO_PERMISSION));

        // The message of a Clawback of 10: coefficient k is bit k of the
        // amount plus t.
        std::vector<std::uint8_t> message(
            kLatticeMessageLength, static_cast<std::uint8_t>(lattice::kMaxAdds));
        for (std::size_t k = 0; k < lattice::kAmountBits; ++k)
        {
            if (((10u >> k) & 1u) != 0)
                ++message[k];
        }
        auto clawback = s.base(jss::ConfidentialMPTClawback, s.alice);
        clawback[sfHolder.jsonName] = s.bob.human();
        clawback[sfMPTAmount.jsonName] = "10";
        clawback[sfZKProof.jsonName] = filled(100) + strHex(message);
        env(clawback, s.proofFee(), Ter(tecNO_PERMISSION));
    }

    // Tests 1 and 7. Red for the move: drop the issuer key check.
    void
    testBeforeMove()
    {
        testcase("before the move: no transaction reads the EC balance");
        using namespace test::jtx;
        Env env{*this, ec_};
        Migration s{env};

        // Before the issuer's step.
        expectLatticeRefused(s);
        // The move needs the issuer's lattice key.
        expectFeeOnly(s, s.migrateBob(), s.bob, tecNO_PERMISSION);

        // After the issuer's step and before the move.
        env(s.issuerStep(s.issuerKey));
        env.close();
        expectLatticeRefused(s);
    }

    // Test 2. Red: drop each amendment check; leave the doApply guard as it
    // is; drop the cap check.
    void
    testIssuerKey()
    {
        testcase("the issuer sets a lattice key over the EC key");
        using namespace test::jtx;

        {
            Env env{*this, ec_};
            Migration const s{env, {.migration = false}};
            env(s.issuerStep(s.issuerKey), Ter(tecNO_PERMISSION));
        }
        {
            Env env{*this, ec_};
            Migration const s{env};
            BEAST_EXPECT((*s.issuance())[~sfConfidentialOutstandingAmount].value_or(0) > 0);
            for (auto const* field : std::initializer_list<SField const*>{
                     &sfAuditorEncryptionKey,
                     &sfIssuerKeyEpoch,
                     &sfAuditorKeyEpoch,
                     &sfInitialIssuerEncryptionKey})
                BEAST_EXPECTS(s.issuance()->isFieldPresent(*field), field->getName());

            auto noProof = s.issuerStep(s.issuerKey);
            noProof.removeMember(sfZKProof.jsonName.cStr());
            env(noProof, Ter(temMALFORMED));

            auto const outstanding = (*s.issuance())[sfConfidentialOutstandingAmount];
            env(s.issuerStep(s.issuerKey));
            env.close();

            auto const issuance = s.issuance();
            BEAST_EXPECT(
                issuance->getFieldVL(sfIssuerEncryptionKey).size() == lattice::kPublicKeyBytes);
            BEAST_EXPECT(readLatticeKey(*issuance, sfIssuerEncryptionKey).has_value());
            BEAST_EXPECT((*issuance)[sfConfidentialOutstandingAmount] == outstanding);
            for (auto const* field : std::initializer_list<SField const*>{
                     &sfAuditorEncryptionKey,
                     &sfIssuerKeyEpoch,
                     &sfAuditorKeyEpoch,
                     &sfInitialIssuerEncryptionKey})
                BEAST_EXPECTS(!issuance->isFieldPresent(*field), field->getName());

            // A lattice key is never replaced.
            env(s.issuerStep(lt::makeSecret(199)), Ter(tecNO_PERMISSION));
        }
        {
            // Without ConfidentialTransferLattice the issuer's step does not
            // exist: an EC key rotation keeps the auditor key and the epochs.
            Env env{*this, ec_};
            Migration s{env, {.lattice = false}};
            auto const epoch = (*s.issuance())[sfIssuerKeyEpoch];
            s.mpt.setKeyPair(s.alice, fixed(kEcPrivKeyLength, 0x13));
            s.mpt.set({.account = s.alice, .issuerPubKey = s.mpt.getPubKey(s.alice)});
            auto const issuance = s.issuance();
            BEAST_EXPECT(issuance->isFieldPresent(sfAuditorEncryptionKey));
            BEAST_EXPECT(issuance->isFieldPresent(sfInitialIssuerEncryptionKey));
            BEAST_EXPECTS(
                (*issuance)[~sfIssuerKeyEpoch] == epoch + 1,
                std::to_string((*issuance)[~sfIssuerKeyEpoch].value_or(0)));
        }
        {
            // A confidential amount above what a lattice ciphertext holds.
            Env env{*this, ec_};
            Migration const s{env, {.bobConvert = kLatticeMaxAmount + 1}};
            BEAST_EXPECT((*s.issuance())[sfConfidentialOutstandingAmount] == kLatticeMaxAmount + 1);
            env(s.issuerStep(s.issuerKey), Ter(tecLIMIT_EXCEEDED));
        }
    }

    // The checks of a move that took place: the new balance and the mirror
    // hold the amount, and no public amount changed.
    void
    expectMoved(
        Migration& s,
        test::jtx::Account const& holder,
        lt::Secret const& key,
        std::int64_t amount,
        SLE const& tokenBefore,
        SLE const& issuanceBefore)
    {
        auto const token = s.token(holder);
        BEAST_EXPECT(makeSlice(token->getFieldVL(sfHolderEncryptionKey)) == key.keyBytes);
        BEAST_EXPECTS(
            lt::balanceValue(key, s.read(holder, sfConfidentialBalanceSpending)) == amount,
            std::to_string(lt::balanceValue(key, s.read(holder, sfConfidentialBalanceSpending))));
        BEAST_EXPECTS(
            lt::balanceValue(s.issuerKey, s.read(holder, sfIssuerEncryptedBalance)) == amount,
            std::to_string(
                lt::balanceValue(s.issuerKey, s.read(holder, sfIssuerEncryptedBalance))));
        BEAST_EXPECT(same(s.read(holder, sfConfidentialBalanceInbox), lattice::zeroTransfer()));
        BEAST_EXPECT((*token)[~sfConfidentialAdds] == 1);
        BEAST_EXPECT(
            (*token)[sfConfidentialBalanceVersion] ==
            tokenBefore[~sfConfidentialBalanceVersion].value_or(0) + 1);
        for (auto const* field : std::initializer_list<SField const*>{
                 &sfAuditorEncryptedBalance,
                 &sfIssuerKeyMirrorEpoch,
                 &sfAuditorKeyMirrorEpoch,
                 &sfIssuerMirrorEncryptionKey,
                 &sfRecoveryKey})
            BEAST_EXPECTS(!token->isFieldPresent(*field), field->getName());

        BEAST_EXPECT((*token)[sfMPTAmount] == tokenBefore[sfMPTAmount]);
        auto const issuance = s.issuance();
        BEAST_EXPECT(
            (*issuance)[sfConfidentialOutstandingAmount] ==
            issuanceBefore[sfConfidentialOutstandingAmount]);
        BEAST_EXPECT((*issuance)[sfOutstandingAmount] == issuanceBefore[sfOutstandingAmount]);
    }

    // Tests 3 and 6. Red: mirror := part 0; drop the EC-form check.
    void
    testMove()
    {
        testcase("the move: spending and inbox become one lattice balance");
        using namespace test::jtx;
        Env env{*this, ec_};
        Migration s{env};
        env(s.issuerStep(s.issuerKey));
        env.close();

        // The setup left each EC-era field that it can on the MPToken.
        auto const tokenBefore = s.token(s.bob);
        auto const issuanceBefore = s.issuance();
        for (auto const* field : std::initializer_list<SField const*>{
                 &sfAuditorEncryptedBalance, &sfIssuerKeyMirrorEpoch, &sfAuditorKeyMirrorEpoch})
            BEAST_EXPECTS(tokenBefore->isFieldPresent(*field), field->getName());
        BEAST_EXPECT(
            s.mpt.getDecryptedBalance(s.bob, MPTTester::holderEncryptedSpending) == kBobSpending);
        BEAST_EXPECT(
            s.mpt.getDecryptedBalance(s.bob, MPTTester::holderEncryptedInbox) == kBobInbox);

        auto const tx = s.migrateBob();
        expectStoredBinding(s, tx, s.bob, test::kMigrateBindingBob);
        env(tx, s.proofFee());
        env.close();
        expectMoved(s, s.bob, s.bobKey, kBobSpending + kBobInbox, *tokenBefore, *issuanceBefore);

        // The balance moved already.
        expectFeeOnly(s, s.migrateBob(), s.bob, tecNO_PERMISSION);
    }

    // Test 8.
    void
    testMoveZero()
    {
        testcase("the move of an amount 0");
        using namespace test::jtx;
        Env env{*this, ec_};
        Migration s{env};
        env(s.issuerStep(s.issuerKey));
        env.close();

        auto const tokenBefore = s.token(s.carol);
        auto const issuanceBefore = s.issuance();
        BEAST_EXPECT(s.mpt.getDecryptedBalance(s.carol, MPTTester::holderEncryptedSpending) == 0);
        BEAST_EXPECT(s.mpt.getDecryptedBalance(s.carol, MPTTester::holderEncryptedInbox) == 0);
        auto const tx = s.migrateCarol();
        expectStoredBinding(s, tx, s.carol, test::kMigrateBindingCarol);
        env(tx, s.proofFee());
        env.close();
        expectMoved(s, s.carol, s.carolKey, 0, *tokenBefore, *issuanceBefore);
    }

    // Test 4. Red: sfConfidentialAdds not written.
    void
    testSpendAfterMove()
    {
        testcase("after the move: a lattice Send and a ConvertBack");
        using namespace test::jtx;
        Env env{*this, ec_};
        Migration s{env};
        env(s.issuerStep(s.issuerKey));
        env.close();
        env(s.migrateBob(), s.proofFee());
        env(s.migrateCarol(), s.proofFee());
        env(fset(s.carol, asfDepositAuth));
        env.close();
        env(deposit::auth(s.carol, s.bob));
        env.close();

        auto const spending = [&s](Account const& holder) {
            return s.read(holder, sfConfidentialBalanceSpending);
        };

        auto const sent = lt::proveSend(
            s.bobKey,
            spending(s.bob),
            s.carolKey.key,
            s.issuerKey.key,
            120,
            getSendContextHash(s.bob.id(), s.id(), env.seq(s.bob), s.carol.id(), s.version(s.bob)),
            301);
        auto send = s.base(jss::ConfidentialMPTSend, s.bob);
        send[jss::Destination] = s.carol.human();
        send[sfSenderEncryptedAmount.jsonName] = hex(sent.sender);
        send[sfDestinationEncryptedAmount.jsonName] = hex(sent.destination);
        send[sfIssuerEncryptedAmount.jsonName] = hex(sent.issuer);
        send[sfZKProof.jsonName] = hex(sent.proof);
        env(send, s.proofFee());
        env.close();

        BEAST_EXPECT(lt::balanceValue(s.bobKey, spending(s.bob)) == 380);
        BEAST_EXPECT(
            lt::transferValue(s.carolKey, s.read(s.carol, sfConfidentialBalanceInbox)) == 120);
        BEAST_EXPECT(lt::balanceValue(s.issuerKey, s.read(s.bob, sfIssuerEncryptedBalance)) == 380);
        BEAST_EXPECT(
            lt::balanceValue(s.issuerKey, s.read(s.carol, sfIssuerEncryptedBalance)) == 120);

        auto const publicBefore = (*s.token(s.bob))[sfMPTAmount];
        auto const outstandingBefore = (*s.issuance())[sfConfidentialOutstandingAmount];
        auto convertBack = s.base(jss::ConfidentialMPTConvertBack, s.bob);
        convertBack[sfMPTAmount.jsonName] = "80";
        convertBack[sfZKProof.jsonName] =
            hex(lt::proveConvertBack(
                s.bobKey,
                spending(s.bob),
                80,
                getConvertBackContextHash(s.bob.id(), s.id(), env.seq(s.bob), s.version(s.bob)),
                302));
        env(convertBack, s.proofFee());
        env.close();

        BEAST_EXPECT(lt::balanceValue(s.bobKey, spending(s.bob)) == 300);
        BEAST_EXPECT((*s.token(s.bob))[sfMPTAmount] == publicBefore + 80);
        BEAST_EXPECT((*s.issuance())[sfConfidentialOutstandingAmount] == outstandingBefore - 80);
    }

    // Test 5. Red: verify returns true; verifyRegister not called.
    void
    testBadProof()
    {
        testcase("a wrong receipt or register proof gives tecBAD_PROOF");
        using namespace test::jtx;

        {
            Env env{*this, ec_};
            Migration s{env};
            env(s.issuerStep(s.issuerKey));
            env.close();

            // One flipped byte in the receipt.
            auto receipt = decode(test::kMigrateReceiptBob);
            receipt.data()[receipt.size() / 2] ^= 0x01;
            expectFeeOnly(
                s,
                s.migrate(s.bob, s.bobKey, kBobSpending + kBobInbox, kBobSeed, receipt),
                s.bob,
                tecBAD_PROOF);

            // The right receipt at a later sequence, with a register proof for
            // that sequence.
            expectFeeOnly(s, s.migrateBob(), s.bob, tecBAD_PROOF);

            // The receipt of another holder.
            expectFeeOnly(
                s,
                s.migrate(s.carol, s.carolKey, 0, kCarolSeed, decode(test::kMigrateReceiptBob)),
                s.carol,
                tecBAD_PROOF);
        }
        {
            // The right receipt, and the issuer's part of another encryption
            // of the same amount.
            Env env{*this, ec_};
            Migration s{env};
            env(s.issuerStep(s.issuerKey));
            env.close();

            auto tx = s.migrateBob();
            tx[sfIssuerEncryptedAmount.jsonName] =
                hex(lt::encryptBalance(
                        s.bobKey.key, s.issuerKey.key, kBobSpending + kBobInbox, kBobSeed + 1)
                        .issuer);
            expectFeeOnly(s, tx, s.bob, tecBAD_PROOF);
        }
        {
            // The right receipt, and the register proof of another key.
            Env env{*this, ec_};
            Migration s{env};
            env(s.issuerStep(s.issuerKey));
            env.close();

            auto tx = s.migrateBob();
            expectStoredBinding(s, tx, s.bob, test::kMigrateBindingBob);
            tx[sfZKProof.jsonName] = hex(decode(test::kMigrateReceiptBob)) +
                hex(s.registerProof(ttCONFIDENTIAL_MPT_MIGRATE, s.bob, s.carolKey));
            expectFeeOnly(s, tx, s.bob, tecBAD_PROOF);
        }
    }

    // Test 9. Red: `<=` for `==` in a length check.
    void
    testFields()
    {
        testcase("each field has its exact length, and each amendment is needed");
        using namespace test::jtx;

        for (auto const& off :
             {featureConfidentialTransferLattice, featureConfidentialMPTMigration})
        {
            Env env{*this, ec_};
            Migration const s{
                env,
                {.lattice = off != featureConfidentialTransferLattice,
                 .migration = off != featureConfidentialMPTMigration}};
            env(s.migrateBob(), s.proofFee(), Ter(temDISABLED));
        }

        Env env{*this, ec_};
        Migration const s{env};
        env(s.issuerStep(s.issuerKey));
        env.close();

        auto const tx = s.migrateBob();
        auto const with = [&tx](SField const& field, std::string const& value) {
            auto jv = tx;
            jv[field.jsonName] = value;
            return jv;
        };

        // The issuer holds no confidential balance.
        {
            auto jv = tx;
            jv[jss::Account] = s.alice.human();
            env(jv, s.proofFee(), Ter(temMALFORMED));
        }

        // The key: one byte less, one byte more, a coefficient that is not
        // below q.
        for (auto const& key :
             {filled(lattice::kPublicKeyBytes - 1),
              filled(lattice::kPublicKeyBytes + 1),
              filled(lattice::kPublicKeyBytes, 0xFF)})
            env(with(sfHolderEncryptionKey, key), s.proofFee(), Ter(temMALFORMED));

        for (auto const size : {lattice::kCiphertextBytes - 1, lattice::kCiphertextBytes + 1})
            env(with(sfHolderEncryptedAmount, filled(size)), s.proofFee(), Ter(temBAD_CIPHERTEXT));
        env(with(sfHolderEncryptedAmount, filled(lattice::kCiphertextBytes, 0xFF)),
            s.proofFee(),
            Ter(temBAD_CIPHERTEXT));
        for (auto const size : {kLatticePartLength - 1, kLatticePartLength + 1})
            env(with(sfIssuerEncryptedAmount, filled(size)), s.proofFee(), Ter(temBAD_CIPHERTEXT));

        // The right total length with one byte moved from the issuer's part
        // to the holder's.
        {
            auto jv = with(sfHolderEncryptedAmount, filled(lattice::kCiphertextBytes + 1));
            jv[sfIssuerEncryptedAmount.jsonName] = filled(kLatticePartLength - 1);
            env(jv, s.proofFee(), Ter(temBAD_CIPHERTEXT));
        }

        // sfZKProof: the receipt with no register proof, and a register proof
        // of one byte more than the largest.
        env(with(sfZKProof, filled(kMigrateReceiptLength)), s.proofFee(), Ter(temMALFORMED));
        env(with(sfZKProof, filled(kMigrateReceiptLength + kLatticeMaxProofLength + 1)),
            s.proofFee(),
            Ter(temMALFORMED));
        // The shortest and the longest sfZKProof reach the proof checks.
        env(with(sfZKProof, filled(kMigrateReceiptLength + 1)), s.proofFee(), Ter(tecBAD_PROOF));
        env(with(sfZKProof, filled(kMigrateReceiptLength + kLatticeMaxProofLength)),
            s.proofFee(),
            Ter(tecBAD_PROOF));
    }

    // Test 10. Red: drop checkFrozen; drop requireAuth.
    void
    testFrozenAndAuth()
    {
        testcase("a locked holder and a holder without authorisation do not move");
        using namespace test::jtx;

        {
            Env env{*this, ec_};
            Migration s{env};
            env(s.issuerStep(s.issuerKey));
            env(MPTTester::setJV({.account = s.alice, .holder = s.bob, .id = s.id()}),
                Txflags(tfMPTLock));
            env.close();
            expectFeeOnly(s, s.migrateBob(), s.bob, tecLOCKED);
        }
        {
            Env env{*this, ec_};
            Migration s{env, {.flags = kIssuanceFlags | tfMPTRequireAuth}};
            env(s.issuerStep(s.issuerKey));
            env(MPTTester::authorizeJV({.account = s.alice, .holder = s.bob, .id = s.id()}),
                Txflags(tfMPTUnauthorize));
            env.close();
            expectFeeOnly(s, s.migrateBob(), s.bob, tecNO_AUTH);
        }
    }

    // Test 11. Red: the EC multiplier.
    void
    testFee()
    {
        testcase("the fee of a lattice proof, and simulate for admins only");
        using namespace test::jtx;

        {
            Env env{*this, ec_};
            Migration const s{env};
            env(s.issuerStep(s.issuerKey));
            env.close();

            auto tx = s.migrateBob();
            env(tx, s.proofFee(kLatticeFeeMultiplier), Ter(telINSUF_FEE_P));

            // An admin simulates the move.
            tx[jss::Sequence] = env.seq(s.bob);
            tx[jss::Fee] = to_string(env.current()->fees().base * (kLatticeFeeMultiplier + 1));
            json::Value params;
            params[jss::tx_json] = tx;
            auto const result = env.rpc("json", "simulate", to_string(params))[jss::result];
            BEAST_EXPECTS(
                result[jss::engine_result] == "tesSUCCESS", result[jss::engine_result].asString());

            env(s.migrateBob(), s.proofFee());
        }
        {
            // A user does not: the server refuses a transaction with sfZKProof
            // before it reads the ledger.
            Env env{*this, envconfig(noAdmin), all_};
            Account const alice{"alice"};
            Account const bob{"bob"};
            json::Value tx;
            tx[jss::TransactionType] = jss::ConfidentialMPTMigrate;
            tx[jss::Account] = bob.human();
            tx[sfMPTokenIssuanceID.jsonName] = to_string(makeMptID(1, alice.id()));
            tx[sfHolderEncryptionKey.jsonName] = filled(lattice::kPublicKeyBytes);
            tx[sfHolderEncryptedAmount.jsonName] = filled(lattice::kCiphertextBytes);
            tx[sfIssuerEncryptedAmount.jsonName] = filled(kLatticePartLength);
            tx[sfZKProof.jsonName] = filled(kMigrateReceiptLength + 1);
            tx[jss::Sequence] = 1;
            tx[jss::Fee] = to_string(env.current()->fees().base * (kLatticeFeeMultiplier + 1));
            json::Value params;
            params[jss::tx_json] = tx;
            auto const result = env.rpc("json", "simulate", to_string(params))[jss::result];
            BEAST_EXPECTS(result[jss::error] == "noPermission", to_string(result[jss::error]));
        }
    }

public:
    void
    run() override
    {
        testBeforeMove();
        testIssuerKey();
        testMove();
        testMoveZero();
        testSpendAfterMove();
        testBadProof();
        testFields();
        testFrozenAndAuth();
        testFee();
    }
};

// Writes the input of migrate-prove for each stored receipt to the directory
// that --unittest-arg names: bob.json and carol.json. The files hold the test
// keys of the setup.
class ConfidentialMPTMigrateInputs_test : public beast::unit_test::Suite
{
public:
    void
    run() override
    {
        testcase("write the inputs of the receipts");
        using namespace test::jtx;
        if (!BEAST_EXPECTS(!arg().empty(), "give the output directory with --unittest-arg"))
            return;

        auto const all = testableAmendments();
        Env env{*this, all - featureConfidentialTransferLattice - featureConfidentialMPTMigration};
        Migration s{env};
        env(s.issuerStep(s.issuerKey));
        env.close();

        auto const write = [this](std::string const& name, json::Value const& file) {
            std::ofstream out(arg() + "/" + name + ".json");
            out << to_string(file) << '\n';
            BEAST_EXPECTS(out.good(), name);
        };
        write("bob", s.proverInput("bob", s.bob, s.bobKey, kBobSpending, kBobInbox, kBobSeed));
        write("carol", s.proverInput("carol", s.carol, s.carolKey, 0, 0, kCarolSeed));
    }
};

BEAST_DEFINE_TESTSUITE(ConfidentialMPTMigrate, app, xrpl);
BEAST_DEFINE_TESTSUITE_MANUAL(ConfidentialMPTMigrateInputs, app, xrpl);

}  // namespace xrpl
