#include <xrpl/ledger/entries/SLEBase.h>

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ApplyViewImpl.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AMMBinEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/AMMBinHoldingEntry.h>  // IWYU pragma: keep
#include <xrpl/ledger/entries/AMMEntry.h>            // IWYU pragma: keep
#include <xrpl/ledger/entries/AMMPositionEntry.h>    // IWYU pragma: keep
#include <xrpl/ledger/entries/AMMTickBitmapEntry.h>  // IWYU pragma: keep
#include <xrpl/ledger/entries/AMMTickEntry.h>        // IWYU pragma: keep
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/entries/AmendmentsEntry.h>       // IWYU pragma: keep
#include <xrpl/ledger/entries/BallotEntry.h>           // IWYU pragma: keep
#include <xrpl/ledger/entries/BallotVoteEntry.h>       // IWYU pragma: keep
#include <xrpl/ledger/entries/BeneficiaryEntry.h>      // IWYU pragma: keep
#include <xrpl/ledger/entries/CheckEntry.h>            // IWYU pragma: keep
#include <xrpl/ledger/entries/ContractDataEntry.h>     // IWYU pragma: keep
#include <xrpl/ledger/entries/ContractEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/ContractSourceEntry.h>   // IWYU pragma: keep
#include <xrpl/ledger/entries/CouponScheduleEntry.h>   // IWYU pragma: keep
#include <xrpl/ledger/entries/CredentialEntry.h>       // IWYU pragma: keep
#include <xrpl/ledger/entries/DIDEntry.h>              // IWYU pragma: keep
#include <xrpl/ledger/entries/DelegateEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/DepositPreauthEntry.h>   // IWYU pragma: keep
#include <xrpl/ledger/entries/DirectoryNodeEntry.h>    // IWYU pragma: keep
#include <xrpl/ledger/entries/EscrowEntry.h>           // IWYU pragma: keep
#include <xrpl/ledger/entries/FeeSettingsEntry.h>      // IWYU pragma: keep
#include <xrpl/ledger/entries/FirewallEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/LedgerHashesEntry.h>     // IWYU pragma: keep
#include <xrpl/ledger/entries/LoanBrokerEntry.h>       // IWYU pragma: keep
#include <xrpl/ledger/entries/LoanEntry.h>             // IWYU pragma: keep
#include <xrpl/ledger/entries/MPTokenEntry.h>          // IWYU pragma: keep
#include <xrpl/ledger/entries/MPTokenIssuanceEntry.h>  // IWYU pragma: keep
#include <xrpl/ledger/entries/ManifestEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/MarginAccountEntry.h>    // IWYU pragma: keep
#include <xrpl/ledger/entries/MarginPositionEntry.h>   // IWYU pragma: keep
#include <xrpl/ledger/entries/NFTokenOfferEntry.h>     // IWYU pragma: keep
#include <xrpl/ledger/entries/NFTokenPageEntry.h>      // IWYU pragma: keep
#include <xrpl/ledger/entries/NegativeUNLEntry.h>      // IWYU pragma: keep
#include <xrpl/ledger/entries/OfferEntry.h>
#include <xrpl/ledger/entries/OptionEntry.h>              // IWYU pragma: keep
#include <xrpl/ledger/entries/OptionOfferEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/OptionPairEntry.h>          // IWYU pragma: keep
#include <xrpl/ledger/entries/OracleEntry.h>              // IWYU pragma: keep
#include <xrpl/ledger/entries/PQPublicKeyEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/PasskeyListEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/PayChannelEntry.h>          // IWYU pragma: keep
#include <xrpl/ledger/entries/PermissionedDomainEntry.h>  // IWYU pragma: keep
#include <xrpl/ledger/entries/RepoEntry.h>                // IWYU pragma: keep
#include <xrpl/ledger/entries/PerpExchangeEntry.h>        // IWYU pragma: keep
#include <xrpl/ledger/entries/PerpMarketEntry.h>          // IWYU pragma: keep
#include <xrpl/ledger/entries/PerpOrderEntry.h>           // IWYU pragma: keep
#include <xrpl/ledger/entries/RippleStateEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/SignerListEntry.h>          // IWYU pragma: keep
#include <xrpl/ledger/entries/SponsorshipEntry.h>         // IWYU pragma: keep
#include <xrpl/ledger/entries/SubscriptionEntry.h>        // IWYU pragma: keep
#include <xrpl/ledger/entries/TicketEntry.h>
#include <xrpl/ledger/entries/TokenIssuanceEntry.h>        // IWYU pragma: keep
#include <xrpl/ledger/entries/TransactionProposalEntry.h>  // IWYU pragma: keep
#include <xrpl/ledger/entries/VaultEntry.h>                // IWYU pragma: keep
#include <xrpl/ledger/entries/WithdrawPreauthEntry.h>      // IWYU pragma: keep
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>

#include <gtest/gtest.h>
#include <helpers/Account.h>
#include <helpers/TxTest.h>

#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace xrpl {

// An un-instantiated class template is barely type-checked. Name every entry
// class in a static_assert below so its class definition is instantiated and
// type-checked; the per-type suites check the member bodies. Keep this block
// even once real call sites exist: it is what catches a new ledger entry type
// being added without its wrapper class.
//
// Driving this off ledger_entries.macro keeps it exhaustive by construction:
// adding a ledger entry type without adding its entry class stops compiling
// here, and the static_assert pins each one to the right LedgerEntryType.
//
// Keep this loop in one file rather than splitting it across the per-entry
// *Entry_test.cpp suites. Those are hand-written, so a new ledger entry type
// would simply have no file there and nothing would complain; this is the only
// thing making the coverage exhaustive rather than merely extensive.

template class SLEBase<ReadView>;
template class SLEBase<ApplyView>;

#pragma push_macro("LEDGER_ENTRY")
#undef LEDGER_ENTRY

// A static_assert naming each class instantiates its definition (see #8357).
#define LEDGER_ENTRY(tag, value, name, ...)                                                    \
    static_assert(                                                                             \
        name##Entry<ReadView>::kEntryType == tag && name##Entry<ApplyView>::kEntryType == tag, \
        #name "Entry must be bound to " #tag);                                                 \
    static_assert(                                                                             \
        std::is_constructible_v<name##Entry<ReadView>, Keylet const&, ReadView const&> &&      \
            std::is_constructible_v<name##Entry<ApplyView>, Keylet const&, ApplyView&>,        \
        #name "Entry must be constructible from a Keylet and a view");

#include <xrpl/protocol/detail/ledger_entries.macro>

#undef LEDGER_ENTRY
#pragma pop_macro("LEDGER_ENTRY")

// --- Entry-type safety, checked at compile time. ---
//
// The writable -> read-only converting constructor is inherited into every
// per-type entry, so without the entry-type constraint it will bind any
// writable entry that slices to SLEBase. These assertions pin down which
// conversions are legal.

// An entry class for one entry type must never be constructible from another.
static_assert(
    !std::is_convertible_v<OfferEntryW, AccountRootEntryR>,
    "cross-entry-type conversion must not compile");
static_assert(
    !std::is_constructible_v<AccountRootEntryR, OfferEntryW>,
    "cross-entry-type construction must not compile, even explicitly");
static_assert(
    !std::is_convertible_v<OfferEntryR, AccountRootEntryR>,
    "read-only cross-entry-type conversion must not compile");

// Nor from a type-erased writable entry, which carries no static type.
static_assert(
    !std::is_convertible_v<WritableSLE, AccountRootEntryR>,
    "generic -> typed conversion must not compile");

// The intended conversions must keep working: same type writable -> read-only,
// and typed -> generic widening.
static_assert(
    std::is_convertible_v<AccountRootEntryW, AccountRootEntryR>,
    "same-type writable -> read-only conversion must keep working");
static_assert(
    std::is_convertible_v<AccountRootEntryW, ReadOnlySLE>,
    "typed -> generic widening must keep working");

// Read-only entries are copyable and assignable; writable entries are
// move-only.
static_assert(
    std::is_copy_assignable_v<ReadOnlySLE> && std::is_move_assignable_v<ReadOnlySLE>,
    "read-only entries must be copy and move assignable");
static_assert(
    std::is_copy_assignable_v<AccountRootEntryR>,
    "typed read-only entries must be copy assignable");
static_assert(
    !std::is_copy_constructible_v<WritableSLE>,
    "writable entries must not be copy constructible");
static_assert(
    !std::is_copy_assignable_v<WritableSLE>,
    "writable entries must not be copy assignable");
static_assert(std::is_move_assignable_v<WritableSLE>, "writable entries must be move assignable");
static_assert(
    !std::is_copy_assignable_v<AccountRootEntryW>,
    "typed writable entries must not be copy assignable");
static_assert(
    std::is_move_assignable_v<AccountRootEntryW>,
    "typed writable entries must be move assignable");

// Detection idioms for the writable interface. These have to go through a
// template parameter: a requires-expression over a concrete type is checked
// eagerly, so spelling the calls out inline would be a hard error rather than
// the `false` the assertions below want.
template <typename T>
concept HasMutableRawSle = requires(T& t) { t.mutableRawSle(); };

template <typename T>
concept HasApplyView = requires(T& t) { t.applyView(); };

namespace test {

/**
 * Scaffolding shared by the test cases below: a funded alice, an unfunded bob
 * (for the entries that need to resolve to nothing), and the TxTest ledger
 * they live in.
 */
class SLEBaseTests : public ::testing::Test
{
protected:
    TxTest env_;
    Account const alice_{"alice"};
    Account const bob_{"bob"};

    SLEBaseTests()
    {
        env_.createAccount(alice_, XRP(10'000));
    }
};

TEST_F(SLEBaseTests, read_only)
{
    AccountRootEntryR const absent(bob_.id(), env_.getClosedLedger());
    EXPECT_FALSE(absent.exists());
    EXPECT_FALSE(static_cast<bool>(absent));
    // A typed entry knows its entry type even with nothing to read.
    EXPECT_EQ(absent.type(), ltACCOUNT_ROOT);

    AccountRootEntryR const present(alice_.id(), env_.getClosedLedger());
    EXPECT_TRUE(present.exists());
    EXPECT_TRUE(static_cast<bool>(present));
    EXPECT_EQ(present.key(), keylet::account(alice_.id()).key);
    EXPECT_EQ(present.type(), ltACCOUNT_ROOT);
    EXPECT_EQ(present.keylet().type, ltACCOUNT_ROOT);
    EXPECT_EQ(present->getType(), ltACCOUNT_ROOT);
    EXPECT_EQ((*present).getType(), ltACCOUNT_ROOT);
    EXPECT_EQ(&present.readView(), &env_.getClosedLedger());
}

TEST_F(SLEBaseTests, adopt_sle)
{
    auto const sle = env_.getClosedLedger().read(keylet::account(alice_.id()));
    ASSERT_NE(sle, nullptr);

    AccountRootEntryR const adopted(sle, env_.getClosedLedger());
    EXPECT_TRUE(adopted.exists());
    EXPECT_EQ(adopted.rawSle(), sle);
    EXPECT_EQ(adopted.key(), keylet::account(alice_.id()).key);
    EXPECT_EQ(adopted.type(), ltACCOUNT_ROOT);
    // keylet() reports the SLE's own type, not the entry's static binding, so
    // it stays truthful in a Release build where the constructor's
    // entry-type assert is compiled out.
    EXPECT_EQ(adopted.keylet().type, ltACCOUNT_ROOT);

    // Adopting a null SLE is allowed: the assert only fires on a
    // type mismatch, and a null pointer has no type to mismatch.
    AccountRootEntryR const empty(SLE::const_pointer{}, env_.getClosedLedger());
    EXPECT_FALSE(empty.exists());
    EXPECT_EQ(empty.type(), ltACCOUNT_ROOT);

    // A generic entry adopting the same SLE has to read the type back.
    ReadOnlySLE const generic(sle, env_.getClosedLedger());
    EXPECT_TRUE(generic.exists());
    EXPECT_EQ(generic.type(), ltACCOUNT_ROOT);
    EXPECT_EQ(generic.keylet().type, ltACCOUNT_ROOT);

    // There is deliberately no writable equivalent.
    static_assert(
        !std::is_constructible_v<AccountRootEntryW, SLE::pointer, ApplyView&>,
        "writable entries must not be constructible from a bare SLE");
}

TEST_F(SLEBaseTests, writable_accessors)
{
    ApplyViewImpl av(&env_.getClosedLedger(), TapNone);
    beast::Journal const j{beast::Journal::getNullSink()};

    AccountRootEntryW account(alice_.id(), av, j);
    EXPECT_TRUE(account.exists());
    EXPECT_EQ(account.mutableRawSle(), account.rawSle());
    EXPECT_EQ(&account.applyView(), &av);
    EXPECT_EQ(&account.readView(), static_cast<ReadView const*>(&av));
    EXPECT_EQ(&account.journal().sink(), &j.sink());

    // The mutable dereference operators reach the same entry.
    EXPECT_EQ(account.operator->(), account.rawSle().get());
    EXPECT_EQ(&*account, account.rawSle().get());

    // Everything handing out mutable access is non-const, so a const
    // writable entry is as inert as a read-only one.
    static_assert(HasMutableRawSle<AccountRootEntryW>);
    static_assert(HasApplyView<AccountRootEntryW>);
    static_assert(
        !HasMutableRawSle<AccountRootEntryW const>,
        "mutableRawSle() must not be callable on a const writable entry");
    static_assert(
        !HasApplyView<AccountRootEntryW const>,
        "applyView() must not be callable on a const writable entry");

    // Read-only entries do not have the writable interface at all.
    static_assert(
        !HasMutableRawSle<AccountRootEntryR>,
        "mutableRawSle() must not exist on a read-only entry");
    static_assert(
        !HasApplyView<AccountRootEntryR>, "applyView() must not exist on a read-only entry");
}

TEST_F(SLEBaseTests, apply_view_context_ctor)
{
    ApplyViewImpl av(&env_.getClosedLedger(), TapNone);
    beast::Journal const j{beast::Journal::getNullSink()};

    transactions::AccountSetBuilder builder{alice_.id()};
    builder.setSequence(env_.getAccountRoot(alice_.id()).getSequence());
    builder.setFee(XRPAmount(10));
    auto const tx = builder.build(alice_.pk(), alice_.sk()).getSTTx();
    ASSERT_NE(tx, nullptr);
    ApplyViewContext const ctx{.view = av, .tx = *tx};

    // Delegates to the (Keylet, ApplyView&) constructor; ctx.tx is not
    // retained, so this must be indistinguishable from building from
    // ctx.view directly.
    AccountRootEntryW fromCtx(keylet::account(alice_.id()), ctx, j);
    EXPECT_TRUE(fromCtx.exists());
    EXPECT_EQ(&fromCtx.applyView(), &av);
    EXPECT_EQ(fromCtx.key(), keylet::account(alice_.id()).key);

    AccountRootEntryW const fromView(keylet::account(alice_.id()), av, j);
    EXPECT_EQ(fromCtx.rawSle(), fromView.rawSle());
}

TEST_F(SLEBaseTests, writable_lifecycle)
{
    // A view we never apply, so nothing here reaches the ledger.
    ApplyViewImpl av(&env_.getClosedLedger(), TapNone);

    // Entry that does not exist yet: newSle() -> insertIntoView().
    {
        TicketEntryW ticket(keylet::ticket(alice_.id(), SeqProxy::rawTicket(1)), av);
        EXPECT_FALSE(ticket.exists());
        EXPECT_EQ(ticket.key(), keylet::ticket(alice_.id(), SeqProxy::rawTicket(1)).key);
        EXPECT_EQ(ticket.type(), ltTICKET);
        EXPECT_EQ(ticket.keylet().type, ltTICKET);

        ticket.newSle();
        EXPECT_TRUE(ticket.exists());
        ticket.insertIntoView();
        ticket.updateInView();

        // Erasing an entry inserted in this same view drops it outright.
        ticket.eraseFromView();
        EXPECT_FALSE(ticket.exists());
    }

    // Entry that already exists: updateInView() is what promotes it from a bare
    // peek to a real change. ApplyViewImpl::size() counts Insert, Modify and
    // Erase but not Cache, so it shows the difference: building the entry
    // only peeks, and the write is invisible to the view until updateInView().
    {
        ApplyViewImpl fresh(&env_.getClosedLedger(), TapNone);

        AccountRootEntryW account(alice_.id(), fresh);
        EXPECT_TRUE(account.exists());
        EXPECT_EQ(fresh.size(), 0);

        account->setFieldU32(sfSequence, account->getFieldU32(sfSequence) + 1);
        EXPECT_EQ(fresh.size(), 0);

        account.updateInView();
        EXPECT_EQ(fresh.size(), 1);

        // updateInView() is idempotent: the entry is already a Modify.
        account.updateInView();
        EXPECT_EQ(fresh.size(), 1);
    }

    // Entry that already exists. ApplyStateTable::erase() keeps holding
    // this exact SLE and builds the DeletedNode's FinalFields from it, so
    // the entry must drop its pointer or a later write would silently
    // land in transaction metadata.
    {
        AccountRootEntryW account(alice_.id(), av);
        EXPECT_TRUE(account.exists());

        account.eraseFromView();
        EXPECT_FALSE(account.exists());
    }
}

TEST_F(SLEBaseTests, assignment)
{
    Account const carol{"carol"};
    env_.createAccount(carol, XRP(10'000));
    ApplyViewImpl first(&env_.getClosedLedger(), TapNone);
    ApplyViewImpl second(&env_.getClosedLedger(), TapNone);

    // Read-only: assigning an entry built over another view changes both the
    // view and the SLE.
    AccountRootEntryR readOnly(alice_.id(), first);
    AccountRootEntryR const other(carol.id(), second);
    ASSERT_TRUE(readOnly.exists());
    ASSERT_TRUE(other.exists());
    EXPECT_EQ(&readOnly.readView(), static_cast<ReadView const*>(&first));

    readOnly = other;
    EXPECT_EQ(&readOnly.readView(), static_cast<ReadView const*>(&second));
    EXPECT_EQ(readOnly.rawSle(), other.rawSle());
    EXPECT_EQ(readOnly.key(), keylet::account(carol.id()).key);

    // Writable: move-assigning changes the apply view, so updateInView()
    // reaches the new view and not the old one.
    AccountRootEntryW writable(alice_.id(), first);
    AccountRootEntryW donor(carol.id(), second);
    ASSERT_TRUE(writable.exists());
    ASSERT_TRUE(donor.exists());

    writable = std::move(donor);
    EXPECT_EQ(&writable.applyView(), &second);
    EXPECT_EQ(writable.key(), keylet::account(carol.id()).key);

    writable->setFieldU32(sfSequence, writable->getFieldU32(sfSequence) + 1);
    writable.updateInView();
    EXPECT_EQ(first.size(), 0);
    EXPECT_EQ(second.size(), 1);
}

TEST_F(SLEBaseTests, conversion)
{
    ApplyViewImpl av(&env_.getClosedLedger(), TapNone);

    AccountRootEntryW const writable(alice_.id(), av);
    EXPECT_TRUE(writable.exists());

    AccountRootEntryR const readOnly = writable;
    EXPECT_TRUE(readOnly.exists());
    EXPECT_EQ(readOnly.rawSle(), writable.rawSle());

    ReadOnlySLE const generic = writable;
    EXPECT_TRUE(generic.exists());
    EXPECT_EQ(generic.rawSle(), writable.rawSle());
    // A generic entry has to read the type back out of the SLE.
    EXPECT_EQ(generic.type(), ltACCOUNT_ROOT);
}

TEST_F(SLEBaseTests, resolve_entry_peeks)
{
    // getOpenLedger() is an OpenView, which derives from ReadView but not
    // from ApplyView, so resolveEntry's dynamic_cast fails and this takes
    // the plain ReadView::read() path.
    OpenView const& ledger = env_.getOpenLedger();
    AccountRootEntryR const overLedger(alice_.id(), ledger);
    EXPECT_TRUE(overLedger.exists());

    ApplyViewImpl av(&ledger, TapNone);

    // ReadView const& binds an ApplyViewImpl just as happily, and there the
    // dynamic_cast succeeds, so this one resolves through ApplyView::peek().
    AccountRootEntryR const readOnly(alice_.id(), av);
    EXPECT_TRUE(readOnly.exists());

    AccountRootEntryW writable(alice_.id(), av);
    EXPECT_TRUE(writable.exists());

    // The invariant resolveEntry() exists to hold: one SLE per key per
    // view. read() would have handed back the base ledger's entry instead,
    // which is a different object.
    EXPECT_EQ(readOnly.rawSle(), writable.rawSle());
    EXPECT_NE(readOnly.rawSle(), overLedger.rawSle());

    // Which is what keeps a read-only entry from going stale: a write
    // through any other entry over the same view is visible through it.
    auto const bumped = writable->getFieldU32(sfSequence) + 1;
    writable->setFieldU32(sfSequence, bumped);
    EXPECT_EQ(readOnly->getFieldU32(sfSequence), bumped);
}

TEST_F(SLEBaseTests, throws_on_missing_entry)
{
    // A generic read-only entry has no static type to fall back on, so
    // type() must read it off the (absent) SLE and throw.
    ReadOnlySLE const absent(keylet::account(bob_.id()), env_.getClosedLedger());
    EXPECT_FALSE(absent.exists());
    EXPECT_THROW(std::ignore = absent.type(), std::logic_error);

    // A per-type read-only entry always knows its type, but keylet() and
    // key() still have to derive the ledger key from the SLE.
    AccountRootEntryR const missing(bob_.id(), env_.getClosedLedger());
    EXPECT_FALSE(missing.exists());
    EXPECT_THROW(std::ignore = missing.key(), std::logic_error);
    EXPECT_THROW(std::ignore = missing.keylet(), std::logic_error);

    // Dereferencing an absent entry throws rather than handing back a null
    // pointer for the caller to walk into.
    EXPECT_THROW(std::ignore = missing.operator->(), std::logic_error);
    EXPECT_THROW(std::ignore = (*missing).getType(), std::logic_error);
}

TEST_F(SLEBaseTests, throws_on_missing_writable_entry)
{
    // A view we never apply, so nothing here reaches the ledger.
    ApplyViewImpl av(&env_.getClosedLedger(), TapNone);

    // bob is unfunded, so this resolves to nothing and every operation that
    // needs an SLE has to throw instead of dereferencing null. These are the
    // cases a Release build used to walk straight past, back when they were
    // XRPL_ASSERTs.
    AccountRootEntryW missing(bob_.id(), av);
    EXPECT_FALSE(missing.exists());

    EXPECT_THROW(std::ignore = missing.operator->(), std::logic_error);
    EXPECT_THROW(std::ignore = (*missing).getType(), std::logic_error);
    EXPECT_THROW(missing.insertIntoView(), std::logic_error);
    EXPECT_THROW(missing.updateInView(), std::logic_error);
    EXPECT_THROW(missing.eraseFromView(), std::logic_error);

    // keylet() and key() are the exception: a writable entry keeps the keylet
    // it was built from, so they stay valid before newSle().
    EXPECT_EQ(missing.key(), keylet::account(bob_.id()).key);

    // newSle() is the inverse -- it throws when the entry *does* exist,
    // rather than silently dropping the SLE already held.
    missing.newSle();
    EXPECT_TRUE(missing.exists());
    EXPECT_THROW(missing.newSle(), std::logic_error);

    // And once erased, the entry is empty again and throws as before.
    missing.insertIntoView();
    missing.eraseFromView();
    EXPECT_FALSE(missing.exists());
    EXPECT_THROW(missing.updateInView(), std::logic_error);
}

}  // namespace test
}  // namespace xrpl
