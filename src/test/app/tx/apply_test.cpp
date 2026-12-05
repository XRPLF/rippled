// Copyright (c) 2020 Dev Null Productions

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/memo.h>
#include <test/jtx/noop.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/tx/apply.h>

#include <functional>
#include <memory>
#include <string>

namespace xrpl {

class Apply_test : public beast::unit_test::Suite
{
public:
    void
    run() override
    {
        testcase("Require Fully Canonical Signature");
        testFullyCanonicalSigs();
        testRoleSignatureCacheIsEraSpecific();
        testForcedValidityIgnoresPrefixEra();
        testLocalChecksKept();
    }

    // A transaction with a good signature that fails the local checks keeps
    // that verdict in the HashRouter. The first check runs the local checks
    // and gives their reason. The second check of the same transaction reads
    // the kept verdict and does not run the local checks again.
    void
    testLocalChecksKept()
    {
        testcase("Local checks verdict is kept");

        using namespace test::jtx;

        Env env{*this, testableAmendments()};

        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // RFC 3986 does not allow a space in a URL, so this MemoType fails the
        // local checks. The signature of the transaction is good.
        auto const jt = env.jt(noop(alice), MemoType(" "));
        if (!BEAST_EXPECT(jt.stx))
            return;

        auto& router = env.app().getHashRouter();
        auto const rules = env.current()->rules();
        auto const networkID = env.app().getNetworkIDService().getNetworkID();

        auto const first = checkValidity(router, *jt.stx, rules, networkID);
        BEAST_EXPECTS(first.first == Validity::SigGoodOnly, first.second);
        BEAST_EXPECTS(
            first.second ==
                "The MemoType and MemoFormat fields may only contain characters that are "
                "allowed in URLs under RFC 3986.",
            first.second);

        auto const second = checkValidity(router, *jt.stx, rules, networkID);
        BEAST_EXPECTS(second.first == Validity::SigGoodOnly, second.second);
        BEAST_EXPECTS(second.second == "Local checks failed.", second.second);
    }

    // forceValidity means the caller verified nothing and wants the result
    // trusted, so it has to hold in both prefix eras. If it marked only the
    // ordinary slot, a role-signature transaction would still be verified
    // under pre-fix rules, defeating the cluster path and the configurations
    // that turn signature checks off.
    void
    testForcedValidityIgnoresPrefixEra()
    {
        testcase("Forced validity ignores the prefix era");

        using namespace test::jtx;

        Env preFix{*this, testableAmendments() - fixCleanup3_4_0};
        Env postFix{*this, testableAmendments()};
        auto const preFixRules = preFix.current()->rules();

        Account const alice{"alice"};
        Account const sponsor{"sponsor"};
        postFix.fund(XRP(10'000), alice, sponsor);
        postFix.close();

        // Signed under the post-fix rules, so this signature does not verify
        // under the pre-fix prefix. Only the forced verdict can make the check
        // below pass.
        auto const jt = postFix.jt(
            noop(alice),
            Fee(XRP(1)),
            sponsor::As(sponsor, spfSponsorFee),
            Sig(sfSponsorSignature, sponsor));
        if (!BEAST_EXPECT(jt.stx))
            return;

        // A router that has never seen this transaction, so the only cached
        // state is what forceValidity writes.
        auto& router = preFix.app().getHashRouter();
        forceValidity(router, jt.stx->getTransactionID(), Validity::SigGoodOnly);
        BEAST_EXPECT(
            checkValidity(
                router, *jt.stx, preFixRules, preFix.app().getNetworkIDService().getNetworkID())
                .first != Validity::SigBad);
    }

    // A signature verdict reached under one prefix era must not be honored in
    // the other, because the two eras require the sponsor signature to cover
    // different bytes. Each direction below uses one HashRouter and differs
    // only in the rules, which is what the flag ledger looks like in practice:
    // relay and submit verify against the validated rules, which lag the open
    // ledger rules that preflight2 verifies against, so one transaction gets
    // checked under both prefixes at the same time.
    void
    testRoleSignatureCacheIsEraSpecific()
    {
        testcase("Role signature cache is era specific");

        using namespace test::jtx;

        Env preFix{*this, testableAmendments() - fixCleanup3_4_0};
        Env postFix{*this, testableAmendments()};
        auto const preFixRules = preFix.current()->rules();
        auto const postFixRules = postFix.current()->rules();

        Account const alice{"alice"};
        Account const sponsor{"sponsor"};
        Account const counterparty{"counterparty"};
        for (auto* env : {&preFix, &postFix})
        {
            env->fund(XRP(10'000), alice, sponsor, counterparty);
            env->close();
        }

        // Both directions for a transaction whose role signature sits in the
        // field that makeTx signs. makeTx builds the transaction in the Env it
        // is given, so the role signature carries that era's prefix.
        auto const checkBothDirections = [&](std::function<JTx(test::jtx::Env&)> const& makeTx) {
            // Direction 1: a good verdict under the old prefix must not let a
            // signature moved between roles survive the amendment.
            {
                auto const jt = makeTx(preFix);
                if (!BEAST_EXPECT(jt.stx))
                    return;

                auto& router = preFix.app().getHashRouter();
                BEAST_EXPECT(
                    checkValidity(
                        router,
                        *jt.stx,
                        preFixRules,
                        preFix.app().getNetworkIDService().getNetworkID())
                        .first == Validity::Valid);

                // Same router, asked again under the post-fix rules. The Valid
                // verdict above was reached under the old prefix and must not
                // be reused, or a signature moved between roles would survive
                // the amendment.
                BEAST_EXPECT(
                    checkValidity(
                        router,
                        *jt.stx,
                        postFixRules,
                        postFix.app().getNetworkIDService().getNetworkID())
                        .first == Validity::SigBad);
            }

            // Direction 2: a bad verdict under the old prefix must not condemn
            // a transaction that the new prefixes accept. A node whose
            // validated rules still lag the open ledger will run this check
            // pre-fix first and reject a correctly new-prefix-signed
            // transaction; the post-fix check must then verify it afresh
            // instead of reusing the pre-fix verdict.
            {
                auto const jt = makeTx(postFix);
                if (!BEAST_EXPECT(jt.stx))
                    return;

                auto& router = postFix.app().getHashRouter();
                BEAST_EXPECT(
                    checkValidity(
                        router,
                        *jt.stx,
                        preFixRules,
                        preFix.app().getNetworkIDService().getNetworkID())
                        .first == Validity::SigBad);
                BEAST_EXPECT(
                    checkValidity(
                        router,
                        *jt.stx,
                        postFixRules,
                        postFix.app().getNetworkIDService().getNetworkID())
                        .first == Validity::Valid);
            }
        };

        // sfSponsorSignature, which uses the SPN and SPM prefixes.
        checkBothDirections([&](Env& env) {
            return env.jt(
                noop(alice),
                Fee(XRP(1)),
                sponsor::As(sponsor, spfSponsorFee),
                Sig(sfSponsorSignature, sponsor));
        });

        // sfCounterpartySignature, which uses its own prefixes, CPT and CPM,
        // and only appears on a LoanSet. The transaction does not have to be
        // applicable: checkValidity verifies signatures without consulting the
        // ledger, so a placeholder LoanBrokerID is enough.
        checkBothDirections([&](Env& env) {
            return env.jt(
                loan::set(alice, UInt256{1}, Number{1}),
                loan::kCounterparty(counterparty),
                Fee(XRP(1)),
                Sig(sfCounterpartySignature, counterparty));
        });
    }

    void
    testFullyCanonicalSigs()
    {
        // Construct a payments w/out a fully-canonical tx
        std::string const nonFullyCanonicalTx =
            "12000022000000002400000001201B00497D9C6140000000000F6950684000000"
            "00000000C732103767C7B2C13AD90050A4263745E4BAB2B975417FA22E87780E1"
            "506DDAF21139BE74483046022100E95670988A34C4DB0FA73A8BFD6383872AF43"
            "8C147A62BC8387406298C3EADC1022100A7DC80508ED5A4750705C702A81CBF9D"
            "2C2DC3AFEDBED37BBCCD97BC8C40E08F8114E25A26437D923EEF4D6D815DF9336"
            "8B62E6440848314BB85996936E4F595287774684DC2AC6266024BEF";

        auto ret = strUnHex(nonFullyCanonicalTx);
        SerialIter sitTrans(makeSlice(*ret));  // NOLINT(bugprone-unchecked-optional-access)
        STTx const tx = *std::make_shared<STTx const>(std::ref(sitTrans));

        {
            test::jtx::Env fullyCanonical(*this, test::jtx::testableAmendments());

            Validity const valid = checkValidity(
                                       fullyCanonical.app().getHashRouter(),
                                       tx,
                                       fullyCanonical.current()->rules(),
                                       fullyCanonical.app().getNetworkIDService().getNetworkID())
                                       .first;
            if (valid == Validity::Valid)
                fail("Non-Fully canonical signature was permitted");
        }

        pass();
    }
};

BEAST_DEFINE_TESTSUITE(Apply, tx, xrpl);

}  // namespace xrpl
