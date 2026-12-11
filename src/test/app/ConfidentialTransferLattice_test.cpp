#include <test/app/ConfidentialTransferLatticeVectors.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/LatticeConfidential.h>
#include <test/jtx/amount.h>
#include <test/jtx/deposit.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/ter.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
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
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl {

namespace {

namespace lt = test::jtx::lether;

using Fields = std::initializer_list<SField const*>;

constexpr std::uint32_t kLatticeIssuanceFlags =
    tfMPTCanTransfer | tfMPTCanLock | tfMPTCanClawback | tfMPTCanHoldConfidentialBalance;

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

bool
same(lattice::Ciphertext const& a, lattice::Ciphertext const& b)
{
    return a.u == b.u && a.v == b.v;
}

// Flip one byte in the middle of the proof of a transaction.
void
flipProof(json::Value& jv)
{
    auto proof = strUnHex(jv[sfZKProof.jsonName].asString());
    if (!proof)
        Throw<std::runtime_error>("lattice test: proof is not hex");
    (*proof)[proof->size() / 2] ^= 0x01;
    jv[sfZKProof.jsonName] = strHex(*proof);
}

// An issuer and two holders of one issuance, with their lattice secrets,
// and the JSON of each lattice transaction.
class Lattice
{
public:
    test::jtx::Env& env;
    test::jtx::Account const alice{"alice"};
    test::jtx::Account const bob{"bob"};
    test::jtx::Account const carol{"carol"};
    test::jtx::MPTTester mpt;
    lt::Secret const issuer = lt::makeSecret(1);
    lt::Secret const bobKey = lt::makeSecret(2);
    lt::Secret const carolKey = lt::makeSecret(3);

    // closes is false for an Env with no admin port, which cannot close
    // a ledger.
    Lattice(test::jtx::Env& e, bool setIssuerKey = true, bool closes = true)
        : env(e), mpt(e, alice, {.holders = {bob, carol}, .close = closes}), closes_(closes)
    {
        mpt.create({.flags = kLatticeIssuanceFlags});
        mpt.authorize({.account = bob});
        mpt.authorize({.account = carol});
        mpt.pay(alice, bob, 1'000);
        mpt.pay(alice, carol, 1'000);
        if (setIssuerKey)
            env(issuerKey(issuer));
        close();
    }

    void
    close()
    {
        if (closes_)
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

    [[nodiscard]] uint256
    registerContext(TxType type, test::jtx::Account const& account) const
    {
        return getRegisterContextHash(type, account.id(), id(), env.seq(account));
    }

    [[nodiscard]] json::Value
    issuerKey(lt::Secret const& key) const
    {
        auto jv = base(jss::MPTokenIssuanceSet, alice);
        jv[sfIssuerEncryptionKey.jsonName] = hex(key.keyBytes);
        jv[sfZKProof.jsonName] =
            hex(lt::proveRegister(key, registerContext(ttMPTOKEN_ISSUANCE_SET, alice)));
        return jv;
    }

    [[nodiscard]] json::Value
    convert(test::jtx::Account const& holder, std::uint64_t amount, lt::Secret const* key = nullptr)
        const
    {
        auto jv = base(jss::ConfidentialMPTConvert, holder);
        jv[sfMPTAmount.jsonName] = std::to_string(amount);
        if (key != nullptr)
        {
            jv[sfHolderEncryptionKey.jsonName] = hex(key->keyBytes);
            jv[sfZKProof.jsonName] =
                hex(lt::proveRegister(*key, registerContext(ttCONFIDENTIAL_MPT_CONVERT, holder)));
        }
        return jv;
    }

    [[nodiscard]] json::Value
    merge(test::jtx::Account const& holder) const
    {
        return base(jss::ConfidentialMPTMergeInbox, holder);
    }

    [[nodiscard]] std::shared_ptr<SLE const>
    token(test::jtx::Account const& holder) const
    {
        auto const sle = env.le(keylet::mptoken(id(), holder.id()));
        if (!sle)
            Throw<std::runtime_error>("lattice test: no MPToken");
        return sle;
    }

    [[nodiscard]] lattice::Ciphertext
    read(test::jtx::Account const& holder, SF_VL const& field) const
    {
        auto const sle = token(holder);
        if (!sle->isFieldPresent(field))
            Throw<std::runtime_error>("lattice test: no ciphertext");
        auto const ciphertext = lattice::decodeCiphertext(makeSlice(sle->getFieldVL(field)));
        if (!ciphertext)
            Throw<std::runtime_error>("lattice test: ciphertext does not decode");
        return *ciphertext;
    }

    [[nodiscard]] lattice::Ciphertext
    spending(test::jtx::Account const& holder) const
    {
        return read(holder, sfConfidentialBalanceSpending);
    }

    [[nodiscard]] lattice::Ciphertext
    inbox(test::jtx::Account const& holder) const
    {
        return read(holder, sfConfidentialBalanceInbox);
    }

    [[nodiscard]] lattice::Ciphertext
    mirror(test::jtx::Account const& holder) const
    {
        return read(holder, sfIssuerEncryptedBalance);
    }

    [[nodiscard]] std::uint32_t
    adds(test::jtx::Account const& holder) const
    {
        return (*token(holder))[~sfConfidentialAdds].value_or(0);
    }

    [[nodiscard]] std::uint32_t
    version(test::jtx::Account const& holder) const
    {
        return (*token(holder))[~sfConfidentialBalanceVersion].value_or(0);
    }

    [[nodiscard]] std::uint64_t
    outstanding() const
    {
        auto const sle = env.le(keylet::mptokenIssuance(id()));
        return (*sle)[~sfConfidentialOutstandingAmount].value_or(0);
    }

    // The holder's confidential value: spending plus inbox.
    [[nodiscard]] std::int64_t
    value(test::jtx::Account const& holder, lt::Secret const& key) const
    {
        return lt::balanceValue(key, spending(holder)) + lt::transferValue(key, inbox(holder));
    }

    [[nodiscard]] std::int64_t
    mirrorValue(test::jtx::Account const& holder) const
    {
        return lt::balanceValue(issuer, mirror(holder));
    }

    // A first Convert with the key, Converts of 1 until the count is count,
    // then a merge.
    void
    fund(
        test::jtx::Account const& holder,
        lt::Secret const& key,
        std::uint64_t amount,
        std::uint32_t count = 1)
    {
        env(convert(holder, amount, &key));
        for (std::uint32_t i = 1; i < count; ++i)
            env(convert(holder, 1));
        env(merge(holder));
        close();
    }

    [[nodiscard]] json::Value
    send(
        test::jtx::Account const& from,
        lt::Secret const& fromKey,
        test::jtx::Account const& to,
        lt::Secret const& toKey,
        std::uint32_t amount,
        std::uint64_t seed,
        std::optional<uint256> context = std::nullopt,
        std::optional<lattice::Ciphertext> proveFrom = std::nullopt) const
    {
        auto const ctx = context.value_or(
            getSendContextHash(from.id(), id(), env.seq(from), to.id(), version(from)));
        auto const fields = lt::proveSend(
            fromKey, proveFrom.value_or(spending(from)), toKey.key, issuer.key, amount, ctx, seed);
        auto jv = base(jss::ConfidentialMPTSend, from);
        jv[jss::Destination] = to.human();
        jv[sfSenderEncryptedAmount.jsonName] = hex(fields.sender);
        jv[sfDestinationEncryptedAmount.jsonName] = hex(fields.destination);
        jv[sfIssuerEncryptedAmount.jsonName] = hex(fields.issuer);
        jv[sfZKProof.jsonName] = hex(fields.proof);
        return jv;
    }

    [[nodiscard]] json::Value
    refresh(test::jtx::Account const& holder, lt::Secret const& key, std::uint64_t seed) const
    {
        auto const ctx = getRefreshContextHash(holder.id(), id(), env.seq(holder), version(holder));
        auto const fields = lt::proveRefresh(
            key, lattice::add(spending(holder), inbox(holder)), issuer.key, ctx, seed);
        auto jv = merge(holder);
        jv[sfHolderEncryptedAmount.jsonName] = hex(fields.holder);
        jv[sfIssuerEncryptedAmount.jsonName] = hex(fields.issuer);
        jv[sfZKProof.jsonName] = hex(fields.proof);
        return jv;
    }

    [[nodiscard]] json::Value
    convertBack(
        test::jtx::Account const& holder,
        lt::Secret const& key,
        std::uint32_t amount,
        std::uint64_t seed) const
    {
        auto const ctx =
            getConvertBackContextHash(holder.id(), id(), env.seq(holder), version(holder));
        auto jv = base(jss::ConfidentialMPTConvertBack, holder);
        jv[sfMPTAmount.jsonName] = std::to_string(amount);
        jv[sfZKProof.jsonName] =
            hex(lt::proveConvertBack(key, spending(holder), amount, ctx, seed));
        return jv;
    }

    // A Clawback by the issuer; field is its sfZKProof, the proof and then
    // the 64 message bytes.
    [[nodiscard]] json::Value
    clawback(test::jtx::Account const& holder, Buffer const& field, std::int64_t amount) const
    {
        auto jv = base(jss::ConfidentialMPTClawback, alice);
        jv[sfHolder.jsonName] = holder.human();
        jv[sfMPTAmount.jsonName] = std::to_string(amount);
        jv[sfZKProof.jsonName] = hex(field);
        return jv;
    }

    [[nodiscard]] Buffer
    clawbackField(test::jtx::Account const& holder, std::uint64_t seed) const
    {
        auto const ctx = getClawbackContextHash(alice.id(), id(), env.seq(alice), holder.id());
        return lt::proveClawback(issuer, mirror(holder), ctx, seed);
    }

private:
    bool const closes_;
};

}  // namespace

class ConfidentialTransferLattice_test : public beast::unit_test::Suite
{
    FeatureBitset const all_{test::jtx::testableAmendments()};

    // Test 2. Red: move the presence check after the first read.
    void
    testEcFieldsRequiredWithoutLattice()
    {
        testcase("amendment off: each optional EC field is required");
        using namespace test::jtx;
        Env env{*this, all_ - featureConfidentialTransferLattice};
        Lattice s{env, false};

        auto const ec = filled(kEcGamalEncryptedTotalLength);
        auto const blinding = filled(kEcBlindingFactorLength);
        auto const commitment = filled(kEcPedersenCommitmentLength);

        auto convert = [&] {
            auto jv = s.base(jss::ConfidentialMPTConvert, s.bob);
            jv[sfMPTAmount.jsonName] = "10";
            jv[sfHolderEncryptedAmount.jsonName] = ec;
            jv[sfIssuerEncryptedAmount.jsonName] = ec;
            jv[sfBlindingFactor.jsonName] = blinding;
            return jv;
        };
        auto convertBack = [&] {
            auto jv = s.base(jss::ConfidentialMPTConvertBack, s.bob);
            jv[sfMPTAmount.jsonName] = "10";
            jv[sfHolderEncryptedAmount.jsonName] = ec;
            jv[sfIssuerEncryptedAmount.jsonName] = ec;
            jv[sfBlindingFactor.jsonName] = blinding;
            jv[sfBalanceCommitment.jsonName] = commitment;
            jv[sfZKProof.jsonName] = filled(100);
            return jv;
        };
        auto send = [&] {
            auto jv = s.base(jss::ConfidentialMPTSend, s.bob);
            jv[jss::Destination] = s.carol.human();
            jv[sfSenderEncryptedAmount.jsonName] = ec;
            jv[sfDestinationEncryptedAmount.jsonName] = ec;
            jv[sfIssuerEncryptedAmount.jsonName] = ec;
            jv[sfAmountCommitment.jsonName] = commitment;
            jv[sfBalanceCommitment.jsonName] = commitment;
            jv[sfZKProof.jsonName] = filled(100);
            return jv;
        };

        for (auto const* field :
             Fields{&sfHolderEncryptedAmount, &sfIssuerEncryptedAmount, &sfBlindingFactor})
        {
            auto jv = convert();
            jv.removeMember(field->jsonName.cStr());
            env(jv, Ter(temMALFORMED));
        }
        for (auto const* field : Fields{
                 &sfHolderEncryptedAmount,
                 &sfIssuerEncryptedAmount,
                 &sfBlindingFactor,
                 &sfBalanceCommitment})
        {
            auto jv = convertBack();
            jv.removeMember(field->jsonName.cStr());
            env(jv, Ter(temMALFORMED));
        }
        for (auto const* field : Fields{&sfAmountCommitment, &sfBalanceCommitment})
        {
            auto jv = send();
            jv.removeMember(field->jsonName.cStr());
            env(jv, Ter(temMALFORMED));
        }
    }

    // Test 3. Red: drop the refusal.
    void
    testMergeFieldsRefusedWithoutLattice()
    {
        testcase("amendment off: MergeInbox refuses the refresh fields");
        using namespace test::jtx;
        Env env{*this, all_ - featureConfidentialTransferLattice};
        Lattice s{env, false};

        for (auto const* field :
             Fields{&sfHolderEncryptedAmount, &sfIssuerEncryptedAmount, &sfZKProof})
        {
            auto jv = s.merge(s.bob);
            jv[field->jsonName] = filled(kEcGamalEncryptedTotalLength);
            env(jv, Ter(temMALFORMED));
        }

        // sfZKProof on MPTokenIssuanceSet. Red: drop that refusal.
        auto lock = s.base(jss::MPTokenIssuanceSet, s.alice);
        lock[jss::Flags] = tfMPTLock;
        auto withProof = lock;
        withProof[sfZKProof.jsonName] = filled(100);
        env(withProof, Ter(temMALFORMED));
        env(lock);
    }

    // Test 4. Red: drop one entry of the refusal.
    void
    testEcFieldsRefused()
    {
        testcase("amendment on: each EC-only field is refused");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};

        auto const ec = filled(kEcGamalEncryptedTotalLength);
        auto const blinding = filled(kEcBlindingFactorLength);
        auto const commitment = filled(kEcPedersenCommitmentLength);
        auto const proof = filled(100);

        for (auto const* field : Fields{
                 &sfHolderEncryptedAmount,
                 &sfIssuerEncryptedAmount,
                 &sfAuditorEncryptedAmount,
                 &sfBlindingFactor,
                 &sfZKProof})
        {
            auto jv = s.convert(s.bob, 10);
            jv[field->jsonName] = field == &sfBlindingFactor ? blinding : ec;
            env(jv, Ter(temMALFORMED));
        }
        for (auto const* field : Fields{
                 &sfHolderEncryptedAmount,
                 &sfIssuerEncryptedAmount,
                 &sfAuditorEncryptedAmount,
                 &sfBlindingFactor,
                 &sfBalanceCommitment})
        {
            auto jv = s.base(jss::ConfidentialMPTConvertBack, s.bob);
            jv[sfMPTAmount.jsonName] = "10";
            jv[sfZKProof.jsonName] = proof;
            if (field == &sfBlindingFactor)
            {
                jv[field->jsonName] = blinding;
            }
            else if (field == &sfBalanceCommitment)
            {
                jv[field->jsonName] = commitment;
            }
            else
            {
                jv[field->jsonName] = ec;
            }
            env(jv, s.proofFee(), Ter(temMALFORMED));
        }
        for (auto const* field :
             Fields{&sfAuditorEncryptedAmount, &sfAmountCommitment, &sfBalanceCommitment})
        {
            auto jv = s.base(jss::ConfidentialMPTSend, s.bob);
            jv[jss::Destination] = s.carol.human();
            jv[sfSenderEncryptedAmount.jsonName] = filled(lattice::kCiphertextBytes);
            jv[sfDestinationEncryptedAmount.jsonName] = filled(kLatticePartLength);
            jv[sfIssuerEncryptedAmount.jsonName] = filled(kLatticePartLength);
            jv[sfZKProof.jsonName] = proof;
            jv[field->jsonName] = field == &sfAuditorEncryptedAmount ? ec : commitment;
            env(jv, s.proofFee(), Ter(temMALFORMED));
        }
    }

    // Test 5. Red: `<=` for `==` in a length check.
    void
    testExactLengths()
    {
        testcase("amendment on: each field has its exact length");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};

        auto send = [&](std::size_t sender, std::size_t destination, std::size_t issuer) {
            auto jv = s.base(jss::ConfidentialMPTSend, s.bob);
            jv[jss::Destination] = s.carol.human();
            jv[sfSenderEncryptedAmount.jsonName] = filled(sender);
            jv[sfDestinationEncryptedAmount.jsonName] = filled(destination);
            jv[sfIssuerEncryptedAmount.jsonName] = filled(issuer);
            jv[sfZKProof.jsonName] = filled(100);
            return jv;
        };
        auto refresh = [&](std::size_t holder, std::size_t issuer) {
            auto jv = s.merge(s.bob);
            jv[sfHolderEncryptedAmount.jsonName] = filled(holder);
            jv[sfIssuerEncryptedAmount.jsonName] = filled(issuer);
            jv[sfZKProof.jsonName] = filled(100);
            return jv;
        };
        auto constexpr c = lattice::kCiphertextBytes;
        auto constexpr p = kLatticePartLength;

        // The last two have the right total, so only the length of each
        // field refuses them.
        for (auto const& [a, b, d] : std::vector<std::array<std::size_t, 3>>{
                 {c - 1, p, p},
                 {c + 1, p, p},
                 {c, p - 1, p},
                 {c, p + 1, p},
                 {c, p, p - 1},
                 {c, p, p + 1},
                 {c - 1, p + 1, p},
                 {c, p - 1, p + 1}})
        {
            env(send(a, b, d), s.proofFee(), Ter(temBAD_CIPHERTEXT));
        }
        for (auto const& [a, b] : std::vector<std::array<std::size_t, 2>>{
                 {c - 1, p}, {c + 1, p}, {c, p - 1}, {c, p + 1}, {c - 1, p + 1}})
        {
            env(refresh(a, b), s.proofFee(), Ter(temBAD_CIPHERTEXT));
        }

        // An issuer key with its proof, of key and proof sizes.
        auto issuerKey = [&](std::size_t key, std::size_t proof) {
            auto jv = s.base(jss::MPTokenIssuanceSet, s.alice);
            jv[sfIssuerEncryptionKey.jsonName] = filled(key);
            jv[sfZKProof.jsonName] = filled(proof);
            return jv;
        };

        // A key is 8,800 bytes exactly.
        for (auto const size : {lattice::kPublicKeyBytes - 1, lattice::kPublicKeyBytes + 1})
        {
            auto jv = s.convert(s.bob, 10, &s.bobKey);
            jv[sfHolderEncryptionKey.jsonName] = filled(size);
            env(jv, Ter(temMALFORMED));
            env(issuerKey(size, 100), s.proofFee(), Ter(temMALFORMED));
        }

        // A proof is 1 to kLatticeMaxProofLength bytes, in each type.
        for (auto const size : {std::size_t{0}, kLatticeMaxProofLength + 1})
        {
            auto jv = s.convert(s.bob, 10, &s.bobKey);
            jv[sfZKProof.jsonName] = filled(size);
            env(jv, Ter(temMALFORMED));
            jv = send(c, p, p);
            jv[sfZKProof.jsonName] = filled(size);
            env(jv, s.proofFee(), Ter(temMALFORMED));
            jv = refresh(c, p);
            jv[sfZKProof.jsonName] = filled(size);
            env(jv, s.proofFee(), Ter(temMALFORMED));
            jv = s.base(jss::ConfidentialMPTConvertBack, s.bob);
            jv[sfMPTAmount.jsonName] = "1";
            jv[sfZKProof.jsonName] = filled(size);
            env(jv, s.proofFee(), Ter(temMALFORMED));
            env(issuerKey(lattice::kPublicKeyBytes, size), s.proofFee(), Ter(temMALFORMED));
        }

        // A Clawback field of 64 bytes or less has no proof before its
        // message; one of kLatticeMaxProofLength + 65 bytes has too long a
        // proof.
        for (auto const size :
             {std::size_t{0},
              std::size_t{1},
              kLatticeMessageLength,
              kLatticeMaxProofLength + kLatticeMessageLength + 1})
        {
            auto jv = s.base(jss::ConfidentialMPTClawback, s.alice);
            jv[sfHolder.jsonName] = s.bob.human();
            jv[sfMPTAmount.jsonName] = "1";
            jv[sfZKProof.jsonName] = filled(size);
            env(jv, s.proofFee(), Ter(temMALFORMED));
        }
    }

    // Tests 6 and 7. Red: mirror := trivial(m); count unchanged.
    void
    testConvert()
    {
        testcase("Convert: trivial ciphertexts and the count");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};

        env(s.convert(s.bob, 100, &s.bobKey));
        env.close();
        auto const m = lattice::trivial(lattice::amountMessage(100));
        BEAST_EXPECT(same(s.spending(s.bob), lattice::zeroBalance()));
        BEAST_EXPECT(same(s.inbox(s.bob), m));
        BEAST_EXPECT(same(s.mirror(s.bob), lattice::add(lattice::zeroBalance(), m)));
        BEAST_EXPECT(s.adds(s.bob) == 1);
        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 100);
        BEAST_EXPECT(s.mirrorValue(s.bob) == 100);
        BEAST_EXPECT(s.outstanding() == 100);

        env(s.convert(s.bob, 25));
        env.close();
        auto const m2 = lattice::trivial(lattice::amountMessage(25));
        BEAST_EXPECT(same(s.inbox(s.bob), lattice::add(m, m2)));
        BEAST_EXPECT(
            same(s.mirror(s.bob), lattice::add(lattice::add(lattice::zeroBalance(), m), m2)));
        BEAST_EXPECT(s.adds(s.bob) == 2);
        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 125);
        BEAST_EXPECT(s.mirrorValue(s.bob) == 125);
    }

    // Test 8. Red: remove the cap.
    void
    testConvertCap()
    {
        testcase("Convert: the 32-bit cap on the confidential supply");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};

        std::uint64_t const max = kLatticeMaxAmount;
        s.mpt.pay(s.alice, s.bob, static_cast<std::int64_t>(max));
        env(s.convert(s.bob, max, &s.bobKey));
        env.close();
        BEAST_EXPECT(s.outstanding() == max);
        BEAST_EXPECT(s.mirrorValue(s.bob) == static_cast<std::int64_t>(max));
        env(s.convert(s.bob, 1), Ter(tecLIMIT_EXCEEDED));
    }

    // Test 9. Red: sender spending := subtract(spending, part0).
    // Test 12. Red: drop the lsfDepositAuth condition.
    // Test 19. Red: kLatticeFeeMultiplier 9.
    void
    testSend()
    {
        testcase("Send: values, mirrors, the deposit rule and the fee");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};
        s.fund(s.bob, s.bobKey, 100);
        s.fund(s.carol, s.carolKey, 50);

        // Each step closes its ledger: the close applies the open ledger's
        // transactions again in canonical order, and a refused Send placed
        // after the change that allows it would then succeed.

        // A destination without lsfDepositAuth.
        env(s.send(s.bob, s.bobKey, s.carol, s.carolKey, 30, 11),
            s.proofFee(),
            Ter(tecNO_PERMISSION));
        env.close();
        // With lsfDepositAuth and no preauthorisation: the 3.5.0 result.
        env(fset(s.carol, asfDepositAuth));
        env.close();
        env(s.send(s.bob, s.bobKey, s.carol, s.carolKey, 30, 12),
            s.proofFee(),
            Ter(tecNO_PERMISSION));
        env.close();
        env(deposit::auth(s.carol, s.bob));
        env.close();

        // 10 bases, the EC fee, is too little.
        env(s.send(s.bob, s.bobKey, s.carol, s.carolKey, 30, 13),
            s.proofFee(kConfidentialFeeMultiplier + 1),
            Ter(telINSUF_FEE_P));

        auto const bobAdds = s.adds(s.bob);
        auto const carolAdds = s.adds(s.carol);
        auto const bobVersion = s.version(s.bob);
        env(s.send(s.bob, s.bobKey, s.carol, s.carolKey, 30, 14), s.proofFee());
        env.close();

        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 70);
        BEAST_EXPECT(s.value(s.carol, s.carolKey) == 80);
        BEAST_EXPECT(s.mirrorValue(s.bob) == 70);
        BEAST_EXPECT(s.mirrorValue(s.carol) == 80);
        BEAST_EXPECT(s.adds(s.bob) == bobAdds + 1);
        BEAST_EXPECT(s.adds(s.carol) == carolAdds + 1);
        BEAST_EXPECT(s.version(s.bob) == bobVersion + 1);
        BEAST_EXPECT(s.outstanding() == 150);
    }

    // Test 10. Red: verifySend returns true.
    void
    testSendBadProof()
    {
        testcase("Send: a wrong proof gives tecBAD_PROOF and the fee is charged");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};
        s.fund(s.bob, s.bobKey, 100);
        s.fund(s.carol, s.carolKey, 50);
        env(fset(s.carol, asfDepositAuth));
        env(deposit::auth(s.carol, s.bob));
        env.close();

        auto const fee = env.current()->fees().base * (kLatticeFeeMultiplier + 1);
        auto expectBadProof = [&](json::Value const& jv) {
            auto const before = env.balance(s.bob).value().xrp();
            env(jv, s.proofFee(), Ter(tecBAD_PROOF));
            env.close();
            BEAST_EXPECT(env.balance(s.bob).value().xrp() == before - fee);
            BEAST_EXPECT(s.value(s.bob, s.bobKey) == 100);
        };

        // Another context: that of the next sequence.
        expectBadProof(s.send(
            s.bob,
            s.bobKey,
            s.carol,
            s.carolKey,
            30,
            21,
            getSendContextHash(
                s.bob.id(), s.id(), env.seq(s.bob) + 1, s.carol.id(), s.version(s.bob))));
        // Another spending: one unit more than the ledger holds.
        expectBadProof(s.send(
            s.bob,
            s.bobKey,
            s.carol,
            s.carolKey,
            30,
            22,
            std::nullopt,
            lattice::add(s.spending(s.bob), lattice::trivial(lattice::amountMessage(1)))));
        // A flipped byte.
        auto jv = s.send(s.bob, s.bobKey, s.carol, s.carolKey, 30, 23);
        flipProof(jv);
        expectBadProof(jv);
    }

    // Test 11. Red: `>` for `>=` in a count check.
    void
    testCountLimit()
    {
        testcase("a count at t gives tecLIMIT_EXCEEDED");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};
        s.fund(s.bob, s.bobKey, 100, kLatticeMaxAdds);
        s.fund(s.carol, s.carolKey, 50);
        BEAST_EXPECT(s.adds(s.bob) == kLatticeMaxAdds);
        env(fset(s.bob, asfDepositAuth));
        env(fset(s.carol, asfDepositAuth));
        env(deposit::auth(s.bob, s.carol));
        env(deposit::auth(s.carol, s.bob));
        env.close();

        env(s.convert(s.bob, 1), Ter(tecLIMIT_EXCEEDED));
        env(s.convertBack(s.bob, s.bobKey, 10, 31), s.proofFee(), Ter(tecLIMIT_EXCEEDED));
        // The sender at t.
        env(s.send(s.bob, s.bobKey, s.carol, s.carolKey, 10, 32),
            s.proofFee(),
            Ter(tecLIMIT_EXCEEDED));
        // The destination at t.
        env(s.send(s.carol, s.carolKey, s.bob, s.bobKey, 10, 33),
            s.proofFee(),
            Ter(tecLIMIT_EXCEEDED));
        env.close();
        BEAST_EXPECT(s.adds(s.bob) == kLatticeMaxAdds);
        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 100 + kLatticeMaxAdds - 1);
    }

    // Test 13. Red: count + 1 on a merge.
    void
    testMerge()
    {
        testcase("MergeInbox without a proof");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};
        env(s.convert(s.bob, 100, &s.bobKey));
        env(s.convert(s.bob, 20));
        env.close();

        auto const spending = s.spending(s.bob);
        auto const inbox = s.inbox(s.bob);
        auto const version = s.version(s.bob);
        env(s.merge(s.bob));
        env.close();
        BEAST_EXPECT(same(s.spending(s.bob), lattice::add(spending, inbox)));
        BEAST_EXPECT(same(s.inbox(s.bob), lattice::zeroTransfer()));
        BEAST_EXPECT(s.adds(s.bob) == 2);
        BEAST_EXPECT(s.version(s.bob) == version + 1);
        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 120);

        env(s.merge(s.bob));
        env(s.merge(s.bob));
        env.close();
        BEAST_EXPECT(s.adds(s.bob) == 2);
        BEAST_EXPECT(s.version(s.bob) == version + 3);
    }

    // Test 14. Red: count not reset.
    void
    testRefresh()
    {
        testcase("MergeInbox with a refresh");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};
        env(s.convert(s.bob, 100, &s.bobKey));
        env(s.convert(s.bob, 20));
        env(s.merge(s.bob));
        env(s.convert(s.bob, 7));
        env.close();
        BEAST_EXPECT(s.adds(s.bob) == 3);

        // Two of the three fields.
        for (auto const* drop :
             Fields{&sfHolderEncryptedAmount, &sfIssuerEncryptedAmount, &sfZKProof})
        {
            auto jv = s.refresh(s.bob, s.bobKey, 41);
            jv.removeMember(drop->jsonName.cStr());
            env(jv, s.proofFee(), Ter(temMALFORMED));
        }

        // A flipped byte.
        {
            auto jv = s.refresh(s.bob, s.bobKey, 42);
            flipProof(jv);
            env(jv, s.proofFee(), Ter(tecBAD_PROOF));
            env.close();
        }

        auto const version = s.version(s.bob);
        env(s.refresh(s.bob, s.bobKey, 43), s.proofFee());
        env.close();
        BEAST_EXPECT(s.adds(s.bob) == 1);
        BEAST_EXPECT(s.version(s.bob) == version + 1);
        BEAST_EXPECT(same(s.inbox(s.bob), lattice::zeroTransfer()));
        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 127);
        BEAST_EXPECT(s.mirrorValue(s.bob) == 127);
    }

    // Test 15. Red: add in place of subtract.
    void
    testConvertBack()
    {
        testcase("ConvertBack");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};
        s.fund(s.bob, s.bobKey, 100);

        auto const adds = s.adds(s.bob);
        auto const version = s.version(s.bob);
        env(s.convertBack(s.bob, s.bobKey, 40, 51), s.proofFee());
        env.close();
        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 60);
        BEAST_EXPECT(s.mirrorValue(s.bob) == 60);
        BEAST_EXPECT(s.outstanding() == 60);
        BEAST_EXPECT(s.adds(s.bob) == adds + 1);
        BEAST_EXPECT(s.version(s.bob) == version + 1);
        BEAST_EXPECT(s.mpt.checkMPTokenAmount(s.bob, 1'000 - 100 + 40));

        // The proof is for 40, not 50.
        auto jv = s.convertBack(s.bob, s.bobKey, 40, 52);
        jv[sfMPTAmount.jsonName] = "50";
        env(jv, s.proofFee(), Ter(tecBAD_PROOF));
    }

    // Test 16. Red: drop the [0, 2t] check of decodeMessage.
    void
    testClawback()
    {
        testcase("Clawback at count t");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};
        s.fund(s.bob, s.bobKey, 100, kLatticeMaxAdds);
        std::int64_t const amount = 100 + kLatticeMaxAdds - 1;
        BEAST_EXPECT(s.mirrorValue(s.bob) == amount);
        BEAST_EXPECT(s.outstanding() == static_cast<std::uint64_t>(amount));

        auto const field = s.clawbackField(s.bob, 61);
        auto const message = field.size() - kLatticeMessageLength;

        // A coefficient of 2t + 1 outside the 32 that hold the amount, so the
        // sum still matches.
        {
            Buffer bad(field.data(), field.size());
            bad.data()[message + 40] = 2 * kLatticeMaxAdds + 1;
            env(s.clawback(s.bob, bad, amount), s.proofFee(), Ter(temMALFORMED));
        }
        // m_0 + 2t + 2 with its matching sum: the same plaintext modulo
        // 2t + 2, and a larger amount.
        {
            Buffer bad(field.data(), field.size());
            bad.data()[message] += 2 * kLatticeMaxAdds + 2;
            env(s.clawback(s.bob, bad, amount + (2 * kLatticeMaxAdds) + 2),
                s.proofFee(),
                Ter(temMALFORMED));
        }
        // A wrong sum.
        env(s.clawback(s.bob, field, amount + 1), s.proofFee(), Ter(temBAD_AMOUNT));

        env(s.clawback(s.bob, field, amount), s.proofFee());
        env.close();
        BEAST_EXPECT(same(s.spending(s.bob), lattice::zeroBalance()));
        BEAST_EXPECT(same(s.inbox(s.bob), lattice::zeroTransfer()));
        BEAST_EXPECT(same(s.mirror(s.bob), lattice::zeroBalance()));
        BEAST_EXPECT(s.adds(s.bob) == 0);
        BEAST_EXPECT(s.outstanding() == 0);
    }

    // Test 17. Red: drop the proof requirement.
    void
    testIssuerKey()
    {
        testcase("issuer key: registered with its proof");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env, false};

        auto const other = lt::makeSecret(9);
        // Without sfZKProof.
        {
            auto jv = s.issuerKey(s.issuer);
            jv.removeMember(sfZKProof.jsonName.cStr());
            env(jv, Ter(temMALFORMED));
        }
        // A proof for another key.
        {
            auto jv = s.issuerKey(s.issuer);
            jv[sfZKProof.jsonName] = s.issuerKey(other)[sfZKProof.jsonName];
            env(jv, Ter(tecBAD_PROOF));
            env.close();
        }
        // A proof for another account.
        {
            auto jv = s.issuerKey(s.issuer);
            jv[sfZKProof.jsonName] =
                hex(lt::proveRegister(
                    s.issuer,
                    getRegisterContextHash(
                        ttMPTOKEN_ISSUANCE_SET, s.bob.id(), s.id(), env.seq(s.alice))));
            env(jv, Ter(tecBAD_PROOF));
            env.close();
        }
        // 8,799 bytes, and an unreduced coefficient.
        {
            auto jv = s.issuerKey(s.issuer);
            jv[sfIssuerEncryptionKey.jsonName] = filled(lattice::kPublicKeyBytes - 1);
            env(jv, Ter(temMALFORMED));
            jv[sfIssuerEncryptionKey.jsonName] = filled(lattice::kPublicKeyBytes, 0xFF);
            env(jv, Ter(temMALFORMED));
        }
        // An auditor key.
        {
            auto jv = s.issuerKey(s.issuer);
            jv[sfAuditorEncryptionKey.jsonName] = hex(other.keyBytes);
            env(jv, Ter(temMALFORMED));
        }

        // The register proof costs kConfidentialFeeMultiplier more bases.
        // Red: no calculateBaseFee in MPTokenIssuanceSet.
        env(s.issuerKey(s.issuer), s.proofFee(kConfidentialFeeMultiplier), Ter(telINSUF_FEE_P));
        env(s.issuerKey(s.issuer), s.proofFee(kConfidentialFeeMultiplier + 1));
        env.close();
        auto const sle = env.le(keylet::mptokenIssuance(s.id()));
        BEAST_EXPECT(
            sle &&
            makeSlice(sle->getFieldVL(sfIssuerEncryptionKey)) ==
                Slice(s.issuer.keyBytes.data(), s.issuer.keyBytes.size()));

        // A second key.
        env(s.issuerKey(other), Ter(tecNO_PERMISSION));
    }

    // Test 17a. Red: drop the verifyRegister call.
    void
    testHolderKey()
    {
        testcase("holder key: registered with its proof");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env};

        // A key without a proof, and a proof without a key.
        {
            auto jv = s.convert(s.bob, 10, &s.bobKey);
            jv.removeMember(sfZKProof.jsonName.cStr());
            env(jv, Ter(temMALFORMED));
            jv = s.convert(s.bob, 10, &s.bobKey);
            jv.removeMember(sfHolderEncryptionKey.jsonName.cStr());
            env(jv, Ter(temMALFORMED));
        }
        // A proof made for another account.
        {
            auto jv = s.convert(s.bob, 10, &s.bobKey);
            jv[sfZKProof.jsonName] =
                hex(lt::proveRegister(
                    s.bobKey,
                    getRegisterContextHash(
                        ttCONFIDENTIAL_MPT_CONVERT, s.carol.id(), s.id(), env.seq(s.bob))));
            env(jv, Ter(tecBAD_PROOF));
            env.close();
        }

        env(s.convert(s.bob, 10, &s.bobKey));
        env.close();
        BEAST_EXPECT(s.value(s.bob, s.bobKey) == 10);
    }

    // Test 17b. Red: verifyRegister accepts every proof. gen17b checks each
    // proof with the verifier of the register relation before C2.4.
    void
    testKeyErrorRefused()
    {
        testcase("a key with a large error is refused");
        using namespace test::jtx;
        Env env{*this, all_};
        Lattice s{env, false};

        // Submit the key and proof of a vector; its context must be the
        // context of the transaction.
        auto const submit = [&](std::string_view vector, TxType type, Account const& account) {
            auto const bytes = base64Decode(vector);
            if (bytes.size() <= uint256::size() + lattice::kPublicKeyBytes)
                Throw<std::runtime_error>("lattice test: short key-error vector");
            auto const context = s.registerContext(type, account);
            BEAST_EXPECTS(uint256::fromVoid(bytes.data()) == context, to_string(context));
            auto const key = strHex(bytes.substr(uint256::size(), lattice::kPublicKeyBytes));
            auto const proof = strHex(bytes.substr(uint256::size() + lattice::kPublicKeyBytes));
            json::Value jv;
            if (type == ttMPTOKEN_ISSUANCE_SET)
            {
                jv = s.base(jss::MPTokenIssuanceSet, account);
                jv[sfIssuerEncryptionKey.jsonName] = key;
            }
            else
            {
                jv = s.base(jss::ConfidentialMPTConvert, account);
                jv[sfMPTAmount.jsonName] = "10";
                jv[sfHolderEncryptionKey.jsonName] = key;
            }
            jv[sfZKProof.jsonName] = proof;
            env(jv, Ter(tecBAD_PROOF));
            env.close();
        };

        submit(test::kIssuerSmallKeyErrorVector, ttMPTOKEN_ISSUANCE_SET, s.alice);
        submit(test::kIssuerLargeKeyErrorVector, ttMPTOKEN_ISSUANCE_SET, s.alice);
        auto const issuance = env.le(keylet::mptokenIssuance(s.id()));
        BEAST_EXPECT(issuance && !issuance->isFieldPresent(sfIssuerEncryptionKey));

        env(s.issuerKey(s.issuer));
        env.close();
        submit(test::kHolderSmallKeyErrorVector, ttCONFIDENTIAL_MPT_CONVERT, s.bob);
        submit(test::kHolderLargeKeyErrorVector, ttCONFIDENTIAL_MPT_CONVERT, s.bob);
        BEAST_EXPECT(!s.token(s.bob)->isFieldPresent(sfHolderEncryptionKey));
    }

    // Test 18. Red: drop the refusal.
    void
    testKeyRotationRefused()
    {
        testcase("MirrorUpdate and HolderKeyUpdate are disabled");
        using namespace test::jtx;
        Env env{*this, all_ | featureConfidentialMPTKeyRotation};
        Lattice s{env};

        auto mirror = s.base(jss::ConfidentialMPTMirrorUpdate, s.alice);
        mirror[sfZKProof.jsonName] = filled(100);
        env(mirror, Ter(temDISABLED));

        env(s.base(jss::ConfidentialMPTHolderKeyUpdate, s.bob), Ter(temDISABLED));
    }

    // Test 20. Red: refuse only the Send, ConvertBack, Clawback and
    // MergeInbox types.
    void
    testSimulate()
    {
        testcase("simulate of a lattice proof is for admins only");
        using namespace test::jtx;

        for (bool const admin : {false, true})
        {
            Env env{*this, admin ? envconfig() : envconfig(noAdmin), all_};
            Lattice s{env, false, admin};

            // Simulate tx: an admin runs it, a user gets noPermission.
            auto const simulate = [&](json::Value const& tx) {
                json::Value params;
                params[jss::tx_json] = tx;
                auto const result = env.rpc("json", "simulate", to_string(params))[jss::result];
                if (admin)
                {
                    BEAST_EXPECTS(result[jss::engine_result] == "tesSUCCESS", to_string(result));
                }
                else
                {
                    BEAST_EXPECTS(result[jss::error] == "noPermission", to_string(result));
                }
            };

            simulate(s.issuerKey(s.issuer));
            env(s.issuerKey(s.issuer));
            s.close();
            simulate(s.convert(s.bob, 100, &s.bobKey));
            s.fund(s.bob, s.bobKey, 100);
            s.fund(s.carol, s.carolKey, 50);
            env(fset(s.carol, asfDepositAuth));
            env(deposit::auth(s.carol, s.bob));
            s.close();

            auto tx = s.send(s.bob, s.bobKey, s.carol, s.carolKey, 30, 71);
            tx[jss::Sequence] = env.seq(s.bob);
            tx[jss::Fee] = to_string(env.current()->fees().base * (kLatticeFeeMultiplier + 1));
            simulate(tx);
        }
    }

public:
    void
    run() override
    {
        testEcFieldsRequiredWithoutLattice();
        testMergeFieldsRefusedWithoutLattice();
        testEcFieldsRefused();
        testExactLengths();
        testConvert();
        testConvertCap();
        testSend();
        testSendBadProof();
        testCountLimit();
        testMerge();
        testRefresh();
        testConvertBack();
        testClawback();
        testIssuerKey();
        testHolderKey();
        testKeyErrorRefused();
        testKeyRotationRefused();
        testSimulate();
    }
};

BEAST_DEFINE_TESTSUITE(ConfidentialTransferLattice, app, xrpl);

}  // namespace xrpl
