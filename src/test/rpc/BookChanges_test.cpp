#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/amount.h>
#include <test/jtx/domain.h>
#include <test/jtx/offer.h>
#include <test/jtx/paths.h>
#include <test/jtx/pay.h>
#include <test/jtx/permissioned_dex.h>
#include <test/jtx/sendmax.h>

#include <xrpld/rpc/BookChanges.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

class BookChanges_test : public beast::unit_test::Suite
{
public:
    void
    testConventionalLedgerInputStrings()
    {
        testcase("Specify well-known strings as ledger input");
        jtx::Env env(*this);
        json::Value params, resp;

        // As per convention in XRPL, ledgers can be specified with strings
        // "closed", "validated" or "current"
        params["ledger"] = "validated";
        resp = env.rpc("json", "book_changes", to_string(params));
        BEAST_EXPECT(!resp[jss::result].isMember(jss::error));
        BEAST_EXPECT(resp[jss::result][jss::status] == "success");
        BEAST_EXPECT(resp[jss::result][jss::validated] == true);

        params["ledger"] = "current";
        resp = env.rpc("json", "book_changes", to_string(params));
        BEAST_EXPECT(!resp[jss::result].isMember(jss::error));
        BEAST_EXPECT(resp[jss::result][jss::status] == "success");
        BEAST_EXPECT(resp[jss::result][jss::validated] == false);

        params["ledger"] = "closed";
        resp = env.rpc("json", "book_changes", to_string(params));
        BEAST_EXPECT(!resp[jss::result].isMember(jss::error));
        BEAST_EXPECT(resp[jss::result][jss::status] == "success");

        // In the unit-test framework, requesting for "closed" ledgers appears
        // to yield "validated" ledgers. This is not new behavior. It is also
        // observed in the unit tests for the LedgerHeader class.
        BEAST_EXPECT(resp[jss::result][jss::validated] == true);

        // non-conventional ledger input should throw an error
        params["ledger"] = "non_conventional_ledger_input";
        resp = env.rpc("json", "book_changes", to_string(params));
        BEAST_EXPECT(resp[jss::result][jss::status] == "error");
        BEAST_EXPECT(resp[jss::result][jss::error] == "invalidParams");
        BEAST_EXPECT(resp[jss::result][jss::error_code] == RpcInvalidParams);
        BEAST_EXPECT(
            resp[jss::result][jss::error_message] ==
            "Invalid field 'ledger', not string or number.");
    }

    void
    testLedgerInputDefaultBehavior()
    {
        testcase(
            "If ledger_hash or ledger_index is not specified, the behavior "
            "must default to the `current` ledger");
        jtx::Env env(*this);

        // As per convention in XRPL, ledgers can be specified with strings
        // "closed", "validated" or "current"
        json::Value const resp = env.rpc("json", "book_changes", to_string(json::Value{}));
        BEAST_EXPECT(!resp[jss::result].isMember(jss::error));
        BEAST_EXPECT(resp[jss::result][jss::status] == "success");

        // I dislike asserting the below statement, because its dependent on the
        // unit-test framework BEAST_EXPECT(resp[jss::result][jss::ledger_index]
        // == 3);
    }

    void
    testDomainOffer()
    {
        testcase("Domain Offer");
        using namespace jtx;

        FeatureBitset const all{
            jtx::testableAmendments() | featurePermissionedDomains | featureCredentials |
                featurePermissionedDEX,
        };

        Env env(*this, all);
        PermissionedDEX const permDex(env);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] = permDex;

        auto wsc = makeWSClient(env.app().config());

        env(offer(alice, XRP(10), usd(10)), Domain(domainID));
        env.close();

        env(pay(bob, carol, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
        env.close();

        std::string const txHash{
            env.tx()->getJson(JsonOptions::Values::None)[jss::hash].asString(),
        };

        json::Value const txResult = env.rpc("tx", txHash)[jss::result];
        auto const ledgerIndex = txResult[jss::ledger_index].asInt();

        json::Value jvParams;
        jvParams[jss::ledger_index] = ledgerIndex;

        auto jv = wsc->invoke("book_changes", jvParams);
        auto jrr = jv[jss::result];

        BEAST_EXPECT(jrr[jss::changes].size() == 1);
        BEAST_EXPECT(jrr[jss::changes][0u][jss::domain].asString() == to_string(domainID));
    }

    void
    testSkipsOverflowingRate()
    {
        testcase("book_changes skips overflowing rate");
        using namespace jtx;

        Env env(*this);
        Account const gw{"gw"};
        Account const iouGw{"iouGw"};

        auto const big = MPT{gw.id(), 1};
        auto const usd = iouGw["USD"];

        // Metadata for a partial MPT/IOU offer fill. The rate is
        // divide(deltaGets, deltaPays): 1.8e18 MPT over `pays` IOU.
        auto const test = [&](std::unordered_set<uint256, beast::Uhash<>> const& features,
                              STAmount const& pays,
                              std::size_t expectedChanges) {
            STObject finalFields = STObject::makeInnerObject(sfFinalFields);
            finalFields.setFieldU32(sfSequence, 1);
            finalFields.setFieldAmount(sfTakerGets, big(1'800'000'000'000'000'000ull));
            finalFields.setFieldAmount(sfTakerPays, pays);

            STObject previousFields = STObject::makeInnerObject(sfPreviousFields);
            previousFields.setFieldU32(sfSequence, 1);
            previousFields.setFieldAmount(sfTakerGets, big(3'600'000'000'000'000'000ull));
            previousFields.setFieldAmount(sfTakerPays, pays + pays);

            STObject modifiedOffer{sfModifiedNode};
            modifiedOffer.setFieldU16(sfLedgerEntryType, ltOFFER);
            modifiedOffer.setFieldObject(sfFinalFields, finalFields);
            modifiedOffer.setFieldObject(sfPreviousFields, previousFields);

            STArray affectedNodes{sfAffectedNodes};
            affectedNodes.pushBack(std::move(modifiedOffer));

            auto const metadata = std::make_shared<STObject>(sfTransactionMetaData);
            metadata->setFieldArray(sfAffectedNodes, affectedNodes);

            auto const tx = std::make_shared<STTx const>(ttOFFER_CREATE, [](STObject&) {});

            auto const ledger = std::make_shared<Ledger>(
                2,
                NetClock::time_point{},
                Rules{features},
                env.current()->fees(),
                env.app().getNodeFamily());

            auto const txSerializer = std::make_shared<Serializer>();
            tx->add(*txSerializer);

            auto const metaSerializer = std::make_shared<Serializer>();
            metadata->add(*metaSerializer);

            ledger->rawTxInsert(UInt256{1}, txSerializer, metaSerializer);
            BEAST_EXPECT(ledger->setImmutable());
            ledger->setValidated();

            try
            {
                auto const result =
                    xrpl::rpc::computeBookChanges(std::static_pointer_cast<Ledger const>(ledger));
                BEAST_EXPECT(result[jss::type] == "bookChanges");
                BEAST_EXPECT(result[jss::changes].size() == expectedChanges);
            }
            catch (std::overflow_error const&)
            {
                fail("Overflowing book-change rate shouldn't throw");
            }
        };

        // Over the smallest IOU the rate is beyond the IOU exponent range:
        // the change is skipped.
        STAmount const tiny{usd.issue(), STAmount::kMinValue, STAmount::kMinOffset};
        // Over 9 USD the rate is 2e17. divide() used to overflow here; with
        // Number arithmetic for MPT operands it is reported.
        STAmount const nine = usd(9);

        for (auto const& features : {
                 std::unordered_set<uint256, beast::Uhash<>>{},
                 std::unordered_set<uint256, beast::Uhash<>>{featureMPTokensV2},
             })
        {
            test(features, tiny, 0);
            test(features, nine, 1);
        }
    }

    // Build a ledger whose transactions are OfferCreates carrying the supplied
    // consumed-offer deltas, then run computeBookChanges over it. Each pair is
    // (TakerGets, TakerPays) fully consumed off a resting offer. `order`, if
    // set, holds one {SHAMap key, TransactionIndex} per crossing; otherwise the
    // key is UInt256{seq} and no TransactionIndex is set.
    static json::Value
    bookChangesFor(
        jtx::Env& env,
        std::vector<std::pair<STAmount, STAmount>> const& crossings,
        std::optional<std::vector<std::pair<UInt256, std::uint32_t>>> const& order = std::nullopt)
    {
        if (order && order->size() != crossings.size())
            Throw<std::runtime_error>("bookChangesFor: order needs one entry per crossing");

        auto const ledger = std::make_shared<Ledger>(
            2,
            NetClock::time_point{},
            Rules{std::unordered_set<UInt256, beast::Uhash<>>{featureMPTokensV2}},
            env.current()->fees(),
            env.app().getNodeFamily());

        std::uint32_t seq = 0;
        for (auto const& [gets, pays] : crossings)
        {
            ++seq;

            STObject finalFields = STObject::makeInnerObject(sfFinalFields);
            finalFields.setFieldU32(sfSequence, seq);
            finalFields.setFieldAmount(sfTakerGets, STAmount{gets.asset()});
            finalFields.setFieldAmount(sfTakerPays, STAmount{pays.asset()});

            STObject previousFields = STObject::makeInnerObject(sfPreviousFields);
            previousFields.setFieldU32(sfSequence, seq);
            previousFields.setFieldAmount(sfTakerGets, gets);
            previousFields.setFieldAmount(sfTakerPays, pays);

            STObject modifiedOffer{sfModifiedNode};
            modifiedOffer.setFieldU16(sfLedgerEntryType, ltOFFER);
            modifiedOffer.setFieldObject(sfFinalFields, finalFields);
            modifiedOffer.setFieldObject(sfPreviousFields, previousFields);

            STArray affectedNodes{sfAffectedNodes};
            affectedNodes.pushBack(std::move(modifiedOffer));

            auto const metadata = std::make_shared<STObject>(sfTransactionMetaData);
            metadata->setFieldArray(sfAffectedNodes, affectedNodes);

            // Pin the SHAMap key and record the apply order in the metadata.
            UInt256 key{seq};
            if (order)
            {
                key = (*order)[seq - 1].first;
                metadata->setFieldU32(sfTransactionIndex, (*order)[seq - 1].second);
            }

            STTx const tx{ttOFFER_CREATE, [](STObject&) {}};

            auto const txSerializer = std::make_shared<Serializer>();
            tx.add(*txSerializer);

            auto const metaSerializer = std::make_shared<Serializer>();
            metadata->add(*metaSerializer);

            ledger->rawTxInsert(key, txSerializer, metaSerializer);
        }

        // Thrown rather than asserted because a refusal leaves the ledger unusable, and this
        // helper is static, so BEAST_EXPECT is out of reach.
        if (!ledger->setImmutable())
        {
            Throw<std::runtime_error>("bookChangesFor: ledger could not be made immutable");
        }
        ledger->setValidated();

        return xrpl::rpc::computeBookChanges(std::static_pointer_cast<Ledger const>(ledger));
    }

    void
    testSkipsOverflowingVolume()
    {
        testcase("book_changes skips overflowing volume");
        using namespace jtx;

        Env env(*this);

        // Two crossings in one book, accumulated by the `+=` in the tally's
        // else branch. The rate is 1 either way, so the divide() guard is not
        // what is under test here.
        //
        // MPT: kMaxMpTokenAmount is INT64_MAX, so two halves sum past it. The
        // add is a raw int64 add, which wraps to a negative amount rather than
        // throwing, and canonicalize() only bounds the magnitude -- so before
        // the fix this reported a negative volume.
        {
            auto const mptA = MPT{Account{"gw"}.id(), 1};
            auto const mptB = MPT{Account{"gw"}.id(), 2};
            auto const half = 5'000'000'000'000'000'000ull;  // 2 * half > INT64_MAX

            auto const result =
                bookChangesFor(env, {{mptA(half), mptB(half)}, {mptA(half), mptB(half)}});

            BEAST_EXPECT(result[jss::type] == "bookChanges");
            if (BEAST_EXPECT(result[jss::changes].size() == 1))
            {
                auto const& change = result[jss::changes][0u];
                // The second crossing is dropped, so the first one's volume
                // stands. Above all it must not be negative.
                BEAST_EXPECT(change[jss::volume_a].asString() == std::to_string(half));
                BEAST_EXPECT(change[jss::volume_b].asString() == std::to_string(half));
            }
        }

        // IOU: the addition throws std::overflow_error once the summed
        // exponent passes IOUAmount::kMaxExponent. Before the fix that
        // escaped computeBookChanges entirely.
        {
            Account const gwA{"gwA"};
            Account const gwB{"gwB"};
            // Mantissa in range, exponent at the maximum: two of these sum to
            // one exponent past it.
            STAmount const bigA{gwA["USD"].issue(), UINT64_C(9'000'000'000'000'000), 80};
            STAmount const bigB{gwB["EUR"].issue(), UINT64_C(9'000'000'000'000'000), 80};

            try
            {
                auto const result = bookChangesFor(env, {{bigA, bigB}, {bigA, bigB}});
                BEAST_EXPECT(result[jss::type] == "bookChanges");
                BEAST_EXPECT(result[jss::changes].size() == 1);
            }
            catch (std::overflow_error const&)
            {
                fail("Overflowing book-change volume shouldn't throw");
            }
        }
    }

    // Two crossings in one book whose SHAMap (transaction id) order is the
    // reverse of their apply order (TransactionIndex): open and close must
    // follow apply order.
    void
    testOpenCloseFollowApplyOrder()
    {
        testcase("book_changes open/close follow apply order");
        using namespace jtx;

        Env env(*this);

        Account const gw{"bc_gw"};
        auto const usd = gw["USD"];
        auto const eur = gw["EUR"];

        // One crossing per transaction, at two distinct rates. tradeFirst is
        // applied before tradeLast.
        std::pair<STAmount, STAmount> const tradeFirst{usd(2), eur(1)};
        std::pair<STAmount, STAmount> const tradeLast{usd(1), eur(2)};

        // Each trade's rate string, read from a ledger holding only that trade,
        // so the test does not depend on how the book orients the ratio.
        auto const soloFirst = bookChangesFor(env, {tradeFirst});
        auto const soloLast = bookChangesFor(env, {tradeLast});
        if (!BEAST_EXPECT(
                soloFirst[jss::changes].size() == 1 && soloLast[jss::changes].size() == 1))
            return;
        auto const rateFirst = soloFirst[jss::changes][0u][jss::open].asString();
        auto const rateLast = soloLast[jss::changes][0u][jss::open].asString();
        if (!BEAST_EXPECT(rateFirst != rateLast))
            return;

        // tradeFirst has the higher key but TransactionIndex 0, so iterating by
        // key alone visits tradeLast first.
        std::vector<std::pair<UInt256, std::uint32_t>> const order{
            {UInt256{2}, 0u},
            {UInt256{1}, 1u},
        };

        auto const result = bookChangesFor(env, {tradeFirst, tradeLast}, order);

        BEAST_EXPECT(result[jss::type] == "bookChanges");
        if (BEAST_EXPECT(result[jss::changes].size() == 1))
        {
            auto const& change = result[jss::changes][0u];
            BEAST_EXPECT(change[jss::open].asString() == rateFirst);
            BEAST_EXPECT(change[jss::close].asString() == rateLast);

            // high, low and the volumes do not depend on order for these two
            // trades, so they match the same trades tallied in key order.
            auto const plain = bookChangesFor(env, {tradeFirst, tradeLast});
            if (BEAST_EXPECT(plain[jss::changes].size() == 1))
            {
                auto const& plainChange = plain[jss::changes][0u];
                BEAST_EXPECT(change[jss::high] == plainChange[jss::high]);
                BEAST_EXPECT(change[jss::low] == plainChange[jss::low]);
                BEAST_EXPECT(change[jss::volume_a] == plainChange[jss::volume_a]);
                BEAST_EXPECT(change[jss::volume_b] == plainChange[jss::volume_b]);
            }
        }
    }

    void
    run() override
    {
        testConventionalLedgerInputStrings();
        testLedgerInputDefaultBehavior();

        testDomainOffer();
        testSkipsOverflowingRate();
        testSkipsOverflowingVolume();
        testOpenCloseFollowApplyOrder();
        // Note: Other aspects of the book_changes rpc are fertile grounds
        // for unit-testing purposes. It can be included in future work
    }
};

BEAST_DEFINE_TESTSUITE(BookChanges, rpc, xrpl);

}  // namespace xrpl::test
