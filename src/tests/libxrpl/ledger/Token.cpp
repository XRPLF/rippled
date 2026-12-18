#include <xrpl/ledger/entries/Token.h>

#include <xrpl/ledger/ApplyViewImpl.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>
#include <xrpl/protocol_autogen/transactions/MPTokenAuthorize.h>
#include <xrpl/protocol_autogen/transactions/MPTokenIssuanceCreate.h>
#include <xrpl/protocol_autogen/transactions/MPTokenIssuanceSet.h>
#include <xrpl/protocol_autogen/transactions/Payment.h>
#include <xrpl/protocol_autogen/transactions/TrustSet.h>

#include <gtest/gtest.h>
#include <helpers/Account.h>
#include <helpers/IOU.h>
#include <helpers/TxTest.h>

namespace xrpl::test {

namespace {

// A ledger with a gateway "gw" that issues USD and an MPT, and holders alice and bob. Each holder
// has 100 USD and 100 of the MPT. The USD transfer rate is 1.25 and the MPT transfer fee is 25%.
class TokenEnv
{
public:
    TxTest env;
    Account const gw{"gw"};
    Account const alice{"alice"};
    Account const bob{"bob"};
    Account const carol{"carol"};
    IOU const usd{"USD", gw};
    MPTID mptID;

    TokenEnv()
    {
        for (auto const* a : {&gw, &alice, &bob, &carol})
            env.createAccount(*a, XRP(10'000));
        env.close();

        ok(env.submit(transactions::AccountSetBuilder{gw}.setTransferRate(1'250'000'000), gw));
        for (auto const* a : {&alice, &bob})
            ok(env.submit(
                transactions::TrustSetBuilder{a->id()}.setLimitAmount(usd.amount(1'000)), *a));
        env.close();
        for (auto const* a : {&alice, &bob})
            ok(env.submit(transactions::PaymentBuilder{gw, a->id(), usd.amount(100)}, gw));

        auto const seq = env.getAccountRoot(gw.id()).getSequence();
        mptID = makeMptID(seq, gw.id());
        ok(env.submit(
            transactions::MPTokenIssuanceCreateBuilder{gw}.setTransferFee(25'000).setFlags(
                tfMPTCanTransfer | tfMPTCanLock),
            gw));
        env.close();
        for (auto const* a : {&alice, &bob})
        {
            ok(env.submit(transactions::MPTokenAuthorizeBuilder{a->id(), mptID}, *a));
            env.close();
            ok(env.submit(
                transactions::PaymentBuilder{gw, a->id(), STAmount{MPTAmount{100}, mptIssue()}},
                gw));
        }
        env.close();
    }

    [[nodiscard]] MPTIssue
    mptIssue() const
    {
        return MPTIssue{mptID};
    }

    [[nodiscard]] ReadView const&
    view() const
    {
        return env.getClosedLedger();
    }

    static void
    ok(TxResult const& r)
    {
        ASSERT_EQ(r.ter, tesSUCCESS);
    }
};

}  // namespace

TEST(Token, factory_picks_alternative)
{
    TokenEnv e;
    EXPECT_TRUE(std::holds_alternative<XRPToken>(Token{e.view(), xrpIssue()}.variant()));
    EXPECT_TRUE(std::holds_alternative<IOUToken>(Token{e.view(), e.usd.asset()}.variant()));
    EXPECT_TRUE(std::holds_alternative<MPTToken>(Token{e.view(), Asset{e.mptIssue()}}.variant()));
    EXPECT_EQ(Token(e.view(), e.usd.asset()).asset(), e.usd.asset());
}

TEST(Token, xrp)
{
    TokenEnv e;
    XRPToken const xrp{e.view()};
    EXPECT_FALSE(xrp.isGlobalFrozen());
    EXPECT_FALSE(xrp.isFrozen(e.alice.id()));
    EXPECT_FALSE(xrp.isDeepFrozen(e.alice.id()));
    EXPECT_EQ(xrp.requireAuth(e.alice.id()), tesSUCCESS);
    EXPECT_EQ(xrp.canTransfer(e.alice.id(), e.bob.id()), tesSUCCESS);
    EXPECT_EQ(xrp.transferRate(), kParityRate);
    EXPECT_TRUE(xrp.holdingExists(e.alice.id()));
    EXPECT_EQ(
        xrp.holds(e.alice.id()),
        toAmount<XRPAmount>(accountHolds(
            e.view(),
            e.alice.id(),
            xrpIssue(),
            FreezeHandling::ZeroIfFrozen,
            beast::Journal{beast::Journal::getNullSink()})));
}

TEST(Token, iou_matches_free_functions)
{
    TokenEnv e;
    auto const& v = e.view();
    Issue const issue = e.usd.issue();
    IOUToken const t{v, issue};

    EXPECT_EQ(t.isGlobalFrozen(), isGlobalFrozen(v, issue.account));
    EXPECT_EQ(t.isFrozen(e.alice.id()), isFrozen(v, e.alice.id(), issue));
    EXPECT_EQ(t.isDeepFrozen(e.alice.id()), isDeepFrozen(v, e.alice.id(), issue));
    EXPECT_EQ(t.requireAuth(e.alice.id()), requireAuth(v, issue, e.alice.id()));
    EXPECT_EQ(
        t.canTransfer(e.alice.id(), e.bob.id()), canTransfer(v, issue, e.alice.id(), e.bob.id()));
    EXPECT_EQ(t.transferRate(), transferRate(v, Asset{issue}));
    EXPECT_EQ(t.transferRate(), Rate{1'250'000'000});
    EXPECT_EQ(t.holds(e.alice.id()), IOUAmount(100));
    EXPECT_EQ(t.holds(e.carol.id()), IOUAmount(0));
    EXPECT_TRUE(t.holdingExists(e.alice.id()));
    EXPECT_FALSE(t.holdingExists(e.carol.id()));
}

TEST(Token, mpt_matches_free_functions)
{
    TokenEnv e;
    auto const& v = e.view();
    MPTIssue const issue = e.mptIssue();
    MPTToken const t{v, issue};

    EXPECT_EQ(t.isGlobalFrozen(), isGlobalFrozen(v, issue));
    EXPECT_EQ(t.isFrozen(e.alice.id()), isFrozen(v, e.alice.id(), issue));
    EXPECT_EQ(t.isDeepFrozen(e.alice.id()), isDeepFrozen(v, e.alice.id(), issue));
    EXPECT_EQ(t.requireAuth(e.alice.id()), requireAuth(v, issue, e.alice.id()));
    EXPECT_EQ(
        t.canTransfer(e.alice.id(), e.bob.id()), canTransfer(v, issue, e.alice.id(), e.bob.id()));
    EXPECT_EQ(t.transferRate(), transferRate(v, issue.getMptID()));
    EXPECT_EQ(t.holds(e.alice.id()), MPTAmount(100));
    EXPECT_EQ(t.holds(e.carol.id()), MPTAmount(0));
    EXPECT_TRUE(t.holdingExists(e.alice.id()));
    EXPECT_FALSE(t.holdingExists(e.carol.id()));
}

TEST(Token, variant_forwards_and_holds_is_stamount)
{
    TokenEnv e;
    Token const usd{e.view(), e.usd.asset()};
    Token const mpt{e.view(), Asset{e.mptIssue()}};
    EXPECT_EQ(usd.holds(e.alice.id()), e.usd.amount(100));
    EXPECT_EQ(mpt.holds(e.alice.id()), STAmount(e.mptIssue(), 100));
    EXPECT_EQ(usd.transferRate(), Rate{1'250'000'000});
    EXPECT_EQ(mpt.transferRate(), transferRate(e.view(), e.mptIssue().getMptID()));
}

TEST(Token, freeze_and_lock)
{
    TokenEnv e;
    // Freeze alice's USD line and lock alice's MPToken.
    ASSERT_EQ(
        e.env
            .submit(
                transactions::TrustSetBuilder{e.gw.id()}
                    .setLimitAmount(STAmount{Issue{e.usd.issue().currency, e.alice.id()}, 0})
                    .setFlags(tfSetFreeze),
                e.gw)
            .ter,
        tesSUCCESS);
    ASSERT_EQ(
        e.env
            .submit(
                transactions::MPTokenIssuanceSetBuilder{e.gw.id(), e.mptID}
                    .setHolder(e.alice.id())
                    .setFlags(tfMPTLock),
                e.gw)
            .ter,
        tesSUCCESS);
    e.env.close();

    auto const& v = e.view();
    Token const usd{v, e.usd.asset()};
    Token const mpt{v, Asset{e.mptIssue()}};
    for (auto const* t : {&usd, &mpt})
    {
        EXPECT_FALSE(t->isGlobalFrozen());
        EXPECT_TRUE(t->isFrozen(e.alice.id()));
        EXPECT_FALSE(t->isFrozen(e.bob.id()));
    }
    // A regular IOU freeze is not a deep freeze; an MPT lock counts as one.
    EXPECT_FALSE(usd.isDeepFrozen(e.alice.id()));
    EXPECT_TRUE(mpt.isDeepFrozen(e.alice.id()));
    // Frozen holders report zero when asked to.
    EXPECT_EQ(usd.holds(e.alice.id(), FreezeHandling::ZeroIfFrozen), e.usd.amount(0));
    EXPECT_EQ(usd.holds(e.alice.id(), FreezeHandling::IgnoreFreeze), e.usd.amount(100));
}

TEST(Token, require_auth)
{
    TokenEnv e;
    // A second MPT that requires the issuer to authorize each holder.
    auto const seq = e.env.getAccountRoot(e.gw.id()).getSequence();
    MPTID const id = makeMptID(seq, e.gw.id());
    ASSERT_EQ(
        e.env
            .submit(
                transactions::MPTokenIssuanceCreateBuilder{e.gw}.setFlags(
                    tfMPTRequireAuth | tfMPTCanTransfer),
                e.gw)
            .ter,
        tesSUCCESS);
    e.env.close();
    ASSERT_EQ(
        e.env.submit(transactions::MPTokenAuthorizeBuilder{e.alice.id(), id}, e.alice).ter,
        tesSUCCESS);
    e.env.close();

    MPTToken const before{e.view(), MPTIssue{id}};
    EXPECT_EQ(before.requireAuth(e.alice.id()), requireAuth(e.view(), MPTIssue{id}, e.alice.id()));
    EXPECT_EQ(before.requireAuth(e.alice.id()), tecNO_AUTH);

    ASSERT_EQ(
        e.env
            .submit(
                transactions::MPTokenAuthorizeBuilder{e.gw.id(), id}.setHolder(e.alice.id()), e.gw)
            .ter,
        tesSUCCESS);
    e.env.close();
    MPTToken const after{e.view(), MPTIssue{id}};
    EXPECT_EQ(after.requireAuth(e.alice.id()), tesSUCCESS);

    // IOU and MPT without RequireAuth authorize any account.
    EXPECT_EQ(Token(e.view(), e.usd.asset()).requireAuth(e.carol.id()), tesSUCCESS);
    EXPECT_EQ(Token(e.view(), Asset{e.mptIssue()}).requireAuth(e.alice.id()), tesSUCCESS);
}

TEST(Token, transfer_matches_account_send)
{
    TokenEnv e;
    beast::Journal const j{beast::Journal::getNullSink()};
    ApplyViewImpl viaToken(&e.view(), TapNone);
    ApplyViewImpl viaFree(&e.view(), TapNone);

    // IOU, with the transfer fee.
    IOUToken const usd{e.view(), e.usd.issue()};
    STAmount const tenUsd = e.usd.amount(10);
    EXPECT_EQ(usd.transfer(viaToken, e.alice.id(), e.bob.id(), IOUAmount(10), j), tesSUCCESS);
    EXPECT_EQ(accountSend(viaFree, e.alice.id(), e.bob.id(), tenUsd, j), tesSUCCESS);
    EXPECT_EQ(
        accountHolds(viaToken, e.alice.id(), e.usd.issue(), FreezeHandling::IgnoreFreeze, j),
        accountHolds(viaFree, e.alice.id(), e.usd.issue(), FreezeHandling::IgnoreFreeze, j));
    EXPECT_EQ(
        accountHolds(viaToken, e.bob.id(), e.usd.issue(), FreezeHandling::IgnoreFreeze, j),
        e.usd.amount(110));

    // Waiving the fee makes the sender pay exactly the amount sent.
    TransferOptions waive;
    waive.waiveFee = WaiveTransferFee::Yes;
    EXPECT_EQ(
        usd.transfer(viaToken, e.bob.id(), e.alice.id(), IOUAmount(10), j, waive), tesSUCCESS);
    EXPECT_EQ(
        accountHolds(viaToken, e.bob.id(), e.usd.issue(), FreezeHandling::IgnoreFreeze, j),
        e.usd.amount(100));

    // MPT, through the run-time Token.
    Token const mpt{e.view(), Asset{e.mptIssue()}};
    STAmount const fiveMpt{e.mptIssue(), 5};
    EXPECT_EQ(mpt.transfer(viaToken, e.alice.id(), e.bob.id(), fiveMpt, j), tesSUCCESS);
    EXPECT_EQ(accountSend(viaFree, e.alice.id(), e.bob.id(), fiveMpt, j), tesSUCCESS);
    EXPECT_EQ(
        accountHolds(
            viaToken,
            e.alice.id(),
            e.mptIssue(),
            FreezeHandling::IgnoreFreeze,
            AuthHandling::IgnoreAuth,
            j),
        accountHolds(
            viaFree,
            e.alice.id(),
            e.mptIssue(),
            FreezeHandling::IgnoreFreeze,
            AuthHandling::IgnoreAuth,
            j));
}

}  // namespace xrpl::test
