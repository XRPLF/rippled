#include <test/app/invariants/InvariantsBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>

#include <cstdint>
#include <memory>
#include <numeric>
#include <stdexcept>

namespace xrpl::test {

class InvariantsPQPublicKey_test : public InvariantsBase
{
    /**
     * The key of the first seed of data/uov-vectors.json: the bytes 0 to 31.
     */
    static Blob
    vectorKeyForm()
    {
        Blob seed(32);
        std::ranges::iota(seed, std::uint8_t{0});
        return jtx::uovKeyForm(makeSlice(seed));
    }

    /**
     * The key id of vectorKeyForm(), from data/uov-vectors.json.
     */
    static AccountID
    vectorKeyID()
    {
        AccountID id;
        if (!id.parseHex("6CC356BC0F87F99450C66C29043BC4EC314B4CDD"))
            Throw<std::runtime_error>("vectorKeyID: not hex");
        return id;
    }

    Blob const keyForm_ = vectorKeyForm();
    AccountID const keyID_ = vectorKeyID();

    /**
     * A PQPublicKey entry for keyForm_, owned by `owner`, at `entryKeylet`.
     */
    SLE::pointer
    makeEntry(Keylet const& entryKeylet, AccountID const& owner) const
    {
        auto sle = std::make_shared<SLE>(entryKeylet);
        sle->at(sfPQPublicKeyType) = std::uint8_t{0x01};
        sle->at(sfPQPublicKeyData) = pq::rawKey(makeSlice(keyForm_));
        sle->at(sfOwner) = owner;
        return sle;
    }

    void
    testPQPublicKeyInvariants()
    {
        using namespace jtx;

        STTx const tx{ttPQ_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::pqPublicKey(keyID_);

        testcase("PQPublicKey well formed");
        doInvariantCheck(
            {},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                ac.view().insert(makeEntry(entryKeylet, a1.id()));
                return true;
            },
            XRPAmount{},
            tx,
            {tesSUCCESS, tesSUCCESS});

        testcase("PQPublicKey unknown key type");
        doInvariantCheck(
            {{"PQPublicKey has an unknown key type"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle = makeEntry(entryKeylet, a1.id());
                sle->at(sfPQPublicKeyType) = std::uint8_t{0x02};
                ac.view().insert(sle);
                return true;
            },
            XRPAmount{},
            tx);

        testcase("PQPublicKey key data of the wrong size");
        doInvariantCheck(
            {{"PQPublicKey has key data of the wrong size"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle = makeEntry(entryKeylet, a1.id());
                auto const data = pq::rawKey(makeSlice(keyForm_));
                sle->at(sfPQPublicKeyData) = Slice(data.data(), data.size() - 1);
                ac.view().insert(sle);
                return true;
            },
            XRPAmount{},
            tx);

        testcase("PQPublicKey at another key id");
        doInvariantCheck(
            {{"PQPublicKey is not at the keylet of its key id"}},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                ac.view().insert(makeEntry(keylet::pqPublicKey(a2.id()), a1.id()));
                return true;
            },
            XRPAmount{},
            tx);

        testcase("PQPublicKey with no Owner account");
        doInvariantCheck(
            {{"PQPublicKey has no Owner account"}},
            [&](Account const&, Account const&, ApplyContext& ac) {
                ac.view().insert(makeEntry(entryKeylet, Account{"nobody"}.id()));
                return true;
            },
            XRPAmount{},
            tx);

        {
            testcase("PQPublicKey changed without QuantumUOV");
            doInvariantCheck(
                makeEnv(testableAmendments() - featureQuantumUOV),
                {{"PQPublicKey changed while QuantumUOV is disabled"}},
                [&](Account const& a1, Account const&, ApplyContext& ac) {
                    ac.view().insert(makeEntry(entryKeylet, a1.id()));
                    return true;
                },
                XRPAmount{},
                tx);
        }
    }

public:
    void
    run() override
    {
        testPQPublicKeyInvariants();
    }
};

BEAST_DEFINE_TESTSUITE(InvariantsPQPublicKey, app, xrpl);

}  // namespace xrpl::test
