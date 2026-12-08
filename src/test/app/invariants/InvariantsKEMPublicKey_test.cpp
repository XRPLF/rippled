#include <test/app/invariants/InvariantsBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/crypto/MLKEM.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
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
#include <vector>

namespace xrpl::test {

class InvariantsKEMPublicKey_test : public InvariantsBase
{
    Buffer const key_ = MLKEMKeyPair::generate(MLKEMVariant::MLKEM1024).encapsulationKey();

    /**
     * A KEMPublicKey entry for key_, with Account `account`, at `entryKeylet`.
     */
    SLE::pointer
    makeEntry(Keylet const& entryKeylet, AccountID const& account) const
    {
        auto sle = std::make_shared<SLE>(entryKeylet);
        sle->at(sfAccount) = account;
        sle->at(sfKEMPublicKey) = Slice{key_};
        return sle;
    }

    void
    testKEMPublicKeyInvariants()
    {
        using namespace jtx;

        STTx const tx{ttKEM_KEY_SET, [](STObject&) {}};

        testcase("KEMPublicKey well formed");
        doInvariantCheck(
            {},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                ac.view().insert(makeEntry(keylet::kemPublicKey(a1.id()), a1.id()));
                return true;
            },
            XRPAmount{},
            tx,
            {tesSUCCESS, tesSUCCESS});

        testcase("KEMPublicKey refused by the import check");
        doInvariantCheck(
            {{"KEMPublicKey is not an ML-KEM-1024 encapsulation key"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle = makeEntry(keylet::kemPublicKey(a1.id()), a1.id());
                std::vector<std::uint8_t> const refused(1'568, 0xFF);
                sle->at(sfKEMPublicKey) = makeSlice(refused);
                ac.view().insert(sle);
                return true;
            },
            XRPAmount{},
            tx);

        testcase("KEMPublicKey of the wrong size");
        doInvariantCheck(
            {{"KEMPublicKey is not an ML-KEM-1024 encapsulation key"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle = makeEntry(keylet::kemPublicKey(a1.id()), a1.id());
                sle->at(sfKEMPublicKey) = Slice{key_.data(), key_.size() - 1};
                ac.view().insert(sle);
                return true;
            },
            XRPAmount{},
            tx);

        testcase("KEMPublicKey at another account's keylet");
        doInvariantCheck(
            {{"KEMPublicKey is not at the keylet of its Account"}},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                ac.view().insert(makeEntry(keylet::kemPublicKey(a2.id()), a1.id()));
                return true;
            },
            XRPAmount{},
            tx);

        testcase("KEMPublicKey with no Account");
        doInvariantCheck(
            {{"KEMPublicKey has no Account"}},
            [&](Account const&, Account const&, ApplyContext& ac) {
                auto const nobody = Account{"nobody"}.id();
                ac.view().insert(makeEntry(keylet::kemPublicKey(nobody), nobody));
                return true;
            },
            XRPAmount{},
            tx);

        testcase("KEMPublicKey changed without QuantumKEM");
        doInvariantCheck(
            makeEnv(testableAmendments() - featureQuantumKEM),
            {{"KEMPublicKey changed while QuantumKEM is disabled"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                ac.view().insert(makeEntry(keylet::kemPublicKey(a1.id()), a1.id()));
                return true;
            },
            XRPAmount{},
            tx);
    }

public:
    void
    run() override
    {
        testKEMPublicKeyInvariants();
    }
};

BEAST_DEFINE_TESTSUITE(InvariantsKEMPublicKey, app, xrpl);

}  // namespace xrpl::test
