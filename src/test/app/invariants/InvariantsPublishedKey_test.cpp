#include <test/app/invariants/InvariantsBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/publickeyset.h>
#include <test/jtx/ticket.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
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
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>

#include <cstdint>
#include <memory>
#include <numeric>
#include <stdexcept>

namespace xrpl::test {

class InvariantsPublishedKey_test : public InvariantsBase
{
    // The key of the first vector of UOVVectors.h.
    Blob const keyForm_ = jtx::uovVectorKey(0).keyForm;
    AccountID const keyID_ = jtx::uovVectorKey(0).keyID;

    // Add `delta` to the owner count of `owner`.
    static void
    addOwnerCount(ApplyView& view, AccountID const& owner, std::uint32_t delta)
    {
        auto const sle = view.peek(keylet::account(owner));
        if (!sle)
            Throw<std::runtime_error>("addOwnerCount: the account does not exist");
        sle->at(sfOwnerCount) = sle->at(sfOwnerCount) + delta;
        view.update(sle);
    }

    // Insert a PublishedKey entry for keyForm_, owned by `owner`, at `entryKeylet`, as PublicKeySet
    // does: in the owner directory of `owner` when `inDirectory`, and with one owner count when
    // `counted`. The caller can change the entry after the call.
    SLE::pointer
    insertEntry(
        ApplyView& view,
        Keylet const& entryKeylet,
        AccountID const& owner,
        bool inDirectory = true,
        bool counted = true) const
    {
        auto sle = std::make_shared<SLE>(entryKeylet);
        sle->at(sfPublicKeyType) = std::uint8_t{0x01};
        sle->at(sfPublicKeyData) = uov::rawKey(makeSlice(keyForm_));
        sle->at(sfOwner) = owner;
        sle->at(sfOwnerNode) = std::uint64_t{0};
        view.insert(sle);
        if (inDirectory)
        {
            auto const page =
                view.dirInsert(keylet::ownerDir(owner), entryKeylet, describeOwnerDir(owner));
            if (!page)
                Throw<std::runtime_error>("insertEntry: the owner directory is full");
            sle->at(sfOwnerNode) = *page;
        }
        if (counted)
            addOwnerCount(view, owner, 1);
        return sle;
    }

    // The first account publishes the key of keyForm_ before the checked transaction.
    Preclose const publish_ = [this](jtx::Account const& a1, jtx::Account const&, jtx::Env& env) {
        using namespace jtx;
        env(publicKeySet::set(a1, keyForm_),
            publicKeySet::KeySig(uovVectorKey(0)),
            publicKeySet::setFee(env));
        env.close();
        return BEAST_EXPECT(env.le(keylet::publishedKey(keyID_)));
    };

    void
    testWellFormed()
    {
        testcase("PublishedKey well formed");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), entryKeylet, a1.id());
                return true;
            },
            XRPAmount{},
            tx,
            {tesSUCCESS, tesSUCCESS});
    }

    void
    testUnknownKeyType()
    {
        testcase("PublishedKey unknown key type");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey has an unknown key type"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle = insertEntry(ac.view(), entryKeylet, a1.id());
                sle->at(sfPublicKeyType) = std::uint8_t{0x02};
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testKeyDataSize()
    {
        testcase("PublishedKey key data of the wrong size");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey has key data of the wrong size"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                auto const sle = insertEntry(ac.view(), entryKeylet, a1.id());
                auto const data = uov::rawKey(makeSlice(keyForm_));
                sle->at(sfPublicKeyData) = Slice(data.data(), data.size() - 1);
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testAnotherKeyID()
    {
        testcase("PublishedKey at another key id");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};

        doInvariantCheck(
            {{"PublishedKey is not at the keylet of its key id"}},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                insertEntry(ac.view(), keylet::publishedKey(a2.id()), a1.id());
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testNoOwnerAccount()
    {
        testcase("PublishedKey with no Owner account");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey has no Owner account"}},
            [&](Account const&, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), entryKeylet, Account{"nobody"}.id(), true, false);
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testChangedWithoutQuantumUOV()
    {
        testcase("PublishedKey changed without QuantumUOV");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            makeEnv(testableAmendments() - featureQuantumUOV),
            {{"PublishedKey changed while QuantumUOV is disabled"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), entryKeylet, a1.id());
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testCreatedByAnotherType()
    {
        testcase("PublishedKey created by another transaction type");
        using namespace jtx;

        STTx const payment{ttPAYMENT, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey created or deleted by another transaction type"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), entryKeylet, a1.id());
                return true;
            },
            XRPAmount{},
            payment);
    }

    void
    testNotInOwnerDirectory()
    {
        testcase("PublishedKey not in its Owner's directory");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey is not in its Owner's directory"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), entryKeylet, a1.id(), false, true);
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testNotOnOwnerDirectoryPage()
    {
        testcase("PublishedKey not on the page of its Owner's directory");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        // A ticket of the owner gives its directory the page that OwnerNode names.
        doInvariantCheck(
            {{"PublishedKey is not in its Owner's directory"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), entryKeylet, a1.id(), false, true);
                return true;
            },
            XRPAmount{},
            tx,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            [](Account const& a1, Account const&, Env& env) {
                env(ticket::create(a1, 1));
                env.close();
                return true;
            });
    }

    void
    testFirstOfTwoFaults()
    {
        testcase("PublishedKey first of two faults");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        // The entries are visited in the order of their keys.
        auto const own = keylet::publishedKey(keyID_);
        auto const other = keylet::publishedKey(AccountID{1});
        auto const& first = own.key < other.key ? own : other;
        auto const& second = own.key < other.key ? other : own;

        doInvariantCheck(
            {{"PublishedKey has an unknown key type"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), first, a1.id())->at(sfPublicKeyType) = std::uint8_t{0x02};
                auto const sle = insertEntry(ac.view(), second, a1.id());
                auto const data = uov::rawKey(makeSlice(keyForm_));
                sle->at(sfPublicKeyData) = Slice(data.data(), data.size() - 1);
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testWithoutOwnerCount()
    {
        testcase("PublishedKey without its owner count");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey changed without its owner count"}},
            [&](Account const& a1, Account const&, ApplyContext& ac) {
                insertEntry(ac.view(), entryKeylet, a1.id(), true, false);
                return true;
            },
            XRPAmount{},
            tx);
    }

    void
    testOwnerChanged()
    {
        testcase("PublishedKey Owner changed");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey changed a field that never changes"}},
            [&](Account const&, Account const& a2, ApplyContext& ac) {
                auto const sle = ac.view().peek(entryKeylet);
                if (!sle)
                    return false;
                sle->at(sfOwner) = a2.id();
                ac.view().update(sle);
                return true;
            },
            XRPAmount{},
            tx,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            publish_);
    }

    void
    testOwnerNodeChanged()
    {
        testcase("PublishedKey OwnerNode changed");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey changed a field that never changes"}},
            [&](Account const&, Account const&, ApplyContext& ac) {
                auto const sle = ac.view().peek(entryKeylet);
                if (!sle)
                    return false;
                sle->at(sfOwnerNode) = std::uint64_t{1};
                ac.view().update(sle);
                return true;
            },
            XRPAmount{},
            tx,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            publish_);
    }

    void
    testKeyTypeChanged()
    {
        testcase("PublishedKey key type changed");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey changed a field that never changes"}},
            [&](Account const&, Account const&, ApplyContext& ac) {
                auto const sle = ac.view().peek(entryKeylet);
                if (!sle)
                    return false;
                sle->at(sfPublicKeyType) = std::uint8_t{0x02};
                ac.view().update(sle);
                return true;
            },
            XRPAmount{},
            tx,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            publish_);
    }

    void
    testKeyDataChanged()
    {
        testcase("PublishedKey key data changed");
        using namespace jtx;

        STTx const tx{ttPUBLIC_KEY_SET, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey changed a field that never changes"}},
            [&](Account const&, Account const&, ApplyContext& ac) {
                auto const sle = ac.view().peek(entryKeylet);
                if (!sle)
                    return false;
                Blob data = sle->getFieldVL(sfPublicKeyData);
                data[0] ^= 0x01;
                sle->at(sfPublicKeyData) = makeSlice(data);
                ac.view().update(sle);
                return true;
            },
            XRPAmount{},
            tx,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            publish_);
    }

    void
    testDeletedByAnotherType()
    {
        testcase("PublishedKey deleted by another transaction type");
        using namespace jtx;

        STTx const payment{ttPAYMENT, [](STObject&) {}};
        auto const entryKeylet = keylet::publishedKey(keyID_);

        doInvariantCheck(
            {{"PublishedKey created or deleted by another transaction type"}},
            [&](Account const&, Account const&, ApplyContext& ac) {
                auto const sle = ac.view().peek(entryKeylet);
                if (!sle)
                    return false;
                ac.view().erase(sle);
                return true;
            },
            XRPAmount{},
            payment,
            {tecINVARIANT_FAILED, tefINVARIANT_FAILED},
            publish_);
    }

    void
    testSponsorChanged()
    {
        testcase("PublishedKey Sponsor changed");
        using namespace jtx;

        auto const entryKeylet = keylet::publishedKey(keyID_);

        // A sponsor takes the reserve of the entry: Sponsor is the one field that can change.
        doInvariantCheck(
            {},
            [&](Account const& a1, Account const& a2, ApplyContext& ac) {
                auto const sle = ac.view().peek(entryKeylet);
                auto const sleOwner = ac.view().peek(keylet::account(a1.id()));
                auto const sleSponsor = ac.view().peek(keylet::account(a2.id()));
                if (!sle || !sleOwner || !sleSponsor)
                    return false;
                sle->at(sfSponsor) = a2.id();
                sleOwner->at(sfSponsoredOwnerCount) = 1;
                sleSponsor->at(sfSponsoringOwnerCount) = 1;
                ac.view().update(sle);
                ac.view().update(sleOwner);
                ac.view().update(sleSponsor);
                return true;
            },
            XRPAmount{},
            STTx{ttSPONSORSHIP_TRANSFER, [](STObject&) {}},
            {tesSUCCESS, tesSUCCESS},
            publish_);
    }

public:
    void
    run() override
    {
        testWellFormed();
        testUnknownKeyType();
        testKeyDataSize();
        testAnotherKeyID();
        testNoOwnerAccount();
        testChangedWithoutQuantumUOV();
        testCreatedByAnotherType();
        testNotInOwnerDirectory();
        testNotOnOwnerDirectoryPage();
        testFirstOfTwoFaults();
        testWithoutOwnerCount();
        testOwnerChanged();
        testOwnerNodeChanged();
        testKeyTypeChanged();
        testKeyDataChanged();
        testDeletedByAnotherType();
        testSponsorChanged();
    }
};

BEAST_DEFINE_TESTSUITE(InvariantsPublishedKey, app, xrpl);

}  // namespace xrpl::test
