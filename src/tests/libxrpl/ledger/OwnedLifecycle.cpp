#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/entries/DepositPreauthEntry.h>
#include <xrpl/ledger/entries/EscrowEntry.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TxFormats.h>

#include <gtest/gtest.h>
#include <ledger/EntryTestHelpers.h>

#include <set>

namespace xrpl::test {

namespace {

std::set<UInt256>
ownerDirKeys(ReadView const& view, AccountID const& id)
{
    std::set<UInt256> keys;
    forEachItem(view, id, [&](SLE::ConstRef sle) { keys.insert(sle->key()); });
    return keys;
}

std::uint32_t
ownerCountOf(ReadView const& view, AccountID const& id)
{
    return view.read(keylet::account(id))->getFieldU32(sfOwnerCount);
}

// create()/destroy() exist for owned entry types only.
template <typename E>
concept CanCreate = requires(E e, ApplyViewContext ctx, SLE::Pointer p) { e.create(ctx, p); };

static_assert(CanCreate<EscrowEntryW>);
static_assert(CanCreate<DepositPreauthEntryW>);
static_assert(!CanCreate<AccountRootEntryW>);
static_assert(!CanCreate<EscrowEntryR>);

}  // namespace

TEST(OwnedLifecycle, deposit_preauth_round_trip)
{
    EntryTestEnv e;
    ApplyView& view = e.apply();
    auto const alice = e.alice.id();
    auto const bob = e.bob.id();
    STTx const tx(ttDEPOSIT_PREAUTH, [&](STObject& o) { o.setAccountID(sfAccount, alice); });
    ApplyViewContext const ctx{view, tx};

    auto const dirBefore = ownerDirKeys(view, alice);
    auto const countBefore = ownerCountOf(view, alice);
    auto const ownerSle = view.peek(keylet::account(alice));

    DepositPreauthEntryW entry(alice, bob, view);
    entry.newSle();
    entry->setAccountID(sfAccount, alice);
    entry->setAccountID(sfAuthorize, bob);
    ASSERT_EQ(entry.create(ctx, ownerSle), tesSUCCESS);

    EXPECT_TRUE(view.exists(keylet::depositPreauth(alice, bob)));
    EXPECT_EQ(ownerCountOf(view, alice), countBefore + 1);
    EXPECT_TRUE(entry->isFieldPresent(sfOwnerNode));
    EXPECT_EQ(ownerDirKeys(view, alice).count(entry.key()), 1u);

    ASSERT_EQ(entry.destroy(ownerSle), tesSUCCESS);
    EXPECT_FALSE(view.exists(keylet::depositPreauth(alice, bob)));
    EXPECT_EQ(ownerCountOf(view, alice), countBefore);
    EXPECT_EQ(ownerDirKeys(view, alice), dirBefore);
}

TEST(OwnedLifecycle, escrow_round_trip_links_owner_and_destination)
{
    EntryTestEnv e;
    ApplyView& view = e.apply();
    auto const alice = e.alice.id();
    auto const bob = e.bob.id();
    STTx const tx(ttESCROW_CREATE, [&](STObject& o) { o.setAccountID(sfAccount, alice); });
    ApplyViewContext const ctx{view, tx};

    auto const aliceDirBefore = ownerDirKeys(view, alice);
    auto const bobDirBefore = ownerDirKeys(view, bob);
    auto const countBefore = ownerCountOf(view, alice);
    auto const ownerSle = view.peek(keylet::account(alice));

    EscrowEntryW escrow(alice, SeqProxy::rawSequence(1), view);
    escrow.newSle();
    escrow->setAccountID(sfAccount, alice);
    escrow->setAccountID(sfDestination, bob);
    escrow->setFieldAmount(sfAmount, STAmount(XRPAmount(1'000'000)));
    ASSERT_EQ(escrow.create(ctx, ownerSle), tesSUCCESS);

    EXPECT_EQ(ownerCountOf(view, alice), countBefore + 1);
    EXPECT_TRUE(escrow->isFieldPresent(sfOwnerNode));
    EXPECT_TRUE(escrow->isFieldPresent(sfDestinationNode));
    EXPECT_FALSE(escrow->isFieldPresent(sfIssuerNode));
    EXPECT_EQ(ownerDirKeys(view, alice).count(escrow.key()), 1u);
    EXPECT_EQ(ownerDirKeys(view, bob).count(escrow.key()), 1u);

    // An XRP escrow has no late directory, so this changes nothing.
    ASSERT_EQ(escrow.unlinkFromDirs(DirOrder::Late), tesSUCCESS);
    EXPECT_EQ(ownerDirKeys(view, alice).count(escrow.key()), 1u);

    ASSERT_EQ(escrow.destroy(ownerSle), tesSUCCESS);
    EXPECT_EQ(ownerCountOf(view, alice), countBefore);
    EXPECT_EQ(ownerDirKeys(view, alice), aliceDirBefore);
    EXPECT_EQ(ownerDirKeys(view, bob), bobDirBefore);
}

TEST(OwnedLifecycle, self_escrow_is_linked_once)
{
    EntryTestEnv e;
    ApplyView& view = e.apply();
    auto const alice = e.alice.id();
    STTx const tx(ttESCROW_CREATE, [&](STObject& o) { o.setAccountID(sfAccount, alice); });
    ApplyViewContext const ctx{view, tx};
    auto const ownerSle = view.peek(keylet::account(alice));

    EscrowEntryW escrow(alice, SeqProxy::rawSequence(2), view);
    escrow.newSle();
    escrow->setAccountID(sfAccount, alice);
    escrow->setAccountID(sfDestination, alice);
    escrow->setFieldAmount(sfAmount, STAmount(XRPAmount(1'000'000)));
    ASSERT_EQ(escrow.create(ctx, ownerSle), tesSUCCESS);
    EXPECT_TRUE(escrow->isFieldPresent(sfOwnerNode));
    EXPECT_FALSE(escrow->isFieldPresent(sfDestinationNode));
}

}  // namespace xrpl::test
