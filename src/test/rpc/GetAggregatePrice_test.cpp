#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/Oracle.h>
#include <test/jtx/amount.h>

#include <xrpld/app/ledger/OpenLedger.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/random.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test::jtx::oracle {

class GetAggregatePrice_test : public beast::unit_test::Suite
{
public:
    void
    testErrors()
    {
        testcase("Errors");
        using namespace jtx;
        Account const owner{"owner"};
        Account const some{"some"};
        static OraclesData kOracles = {{owner, 1}};

        {
            Env env(*this);
            auto const baseFee = env.current()->fees().base;
            // missing base_asset
            auto ret = Oracle::aggregatePrice(env, std::nullopt, "USD", kOracles);
            BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
            BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(ret[jss::error_message].asString() == "Missing field 'base_asset'.");

            // missing quote_asset
            ret = Oracle::aggregatePrice(env, "XRP", std::nullopt, kOracles);
            BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
            BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(ret[jss::error_message].asString() == "Missing field 'quote_asset'.");

            // invalid base_asset, quote_asset
            std::vector<AnyValue> const invalidAsset = {
                kNoneTag,
                1,
                -1,
                1.2,
                "",
                "invalid",
                "a",
                "ab",
                "A",
                "AB",
                "ABCD",
                "010101",
                "012345678901234567890123456789012345678",
                "012345678901234567890123456789012345678G",
            };
            for (auto const& v : invalidAsset)
            {
                ret = Oracle::aggregatePrice(env, "USD", v, kOracles);
                BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
                BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(ret[jss::error_message].asString() == "Invalid parameters.");
                ret = Oracle::aggregatePrice(env, v, "USD", kOracles);
                BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
                BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(ret[jss::error_message].asString() == "Invalid parameters.");
                ret = Oracle::aggregatePrice(env, v, v, kOracles);
                BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
                BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(ret[jss::error_message].asString() == "Invalid parameters.");
            }

            // missing oracles array
            ret = Oracle::aggregatePrice(env, "XRP", "USD");
            BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
            BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(ret[jss::error_message].asString() == "Missing field 'oracles'.");

            // empty oracles array
            ret = Oracle::aggregatePrice(env, "XRP", "USD", OraclesData{});
            BEAST_EXPECT(ret[jss::error].asString() == "oracleMalformed");
            BEAST_EXPECT(ret[jss::error_code] == RpcOracleMalformed);
            BEAST_EXPECT(ret[jss::error_message].asString() == "Oracle request is malformed.");

            // no token pairs found
            ret = Oracle::aggregatePrice(env, "YAN", "USD", kOracles);
            BEAST_EXPECT(ret[jss::error].asString() == "objectNotFound");
            BEAST_EXPECT(ret[jss::error_code] == RpcObjectNotFound);
            BEAST_EXPECT(
                ret[jss::error_message].asString() == "The requested object was not found.");

            // invalid oracle document id
            // id doesn't exist
            ret = Oracle::aggregatePrice(env, "XRP", "USD", {{{owner, 2}}});
            BEAST_EXPECT(ret[jss::error].asString() == "objectNotFound");
            BEAST_EXPECT(ret[jss::error_code] == RpcObjectNotFound);
            BEAST_EXPECT(
                ret[jss::error_message].asString() == "The requested object was not found.");
            // invalid values
            std::vector<AnyValue> const invalidDocument = {kNoneTag, 1.2, -1, "", "none", "1.2"};
            for (auto const& v : invalidDocument)
            {
                ret = Oracle::aggregatePrice(env, "XRP", "USD", {{{owner, v}}});
                json::Value jv;
                toJson(jv, v);
                BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
                BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(ret[jss::error_message].asString() == "Invalid parameters.");
            }
            // missing document id
            ret = Oracle::aggregatePrice(env, "XRP", "USD", {{{owner, std::nullopt}}});
            BEAST_EXPECT(ret[jss::error].asString() == "oracleMalformed");
            BEAST_EXPECT(ret[jss::error_code] == RpcOracleMalformed);
            BEAST_EXPECT(ret[jss::error_message].asString() == "Oracle request is malformed.");

            // invalid owner
            ret = Oracle::aggregatePrice(env, "XRP", "USD", {{{some, 1}}});
            BEAST_EXPECT(ret[jss::error].asString() == "objectNotFound");
            BEAST_EXPECT(ret[jss::error_code] == RpcObjectNotFound);
            BEAST_EXPECT(
                ret[jss::error_message].asString() == "The requested object was not found.");
            // missing account
            ret = Oracle::aggregatePrice(env, "XRP", "USD", {{{std::nullopt, 1}}});
            BEAST_EXPECT(ret[jss::error].asString() == "oracleMalformed");
            BEAST_EXPECT(ret[jss::error_code] == RpcOracleMalformed);
            BEAST_EXPECT(ret[jss::error_message].asString() == "Oracle request is malformed.");

            // oracles have wrong asset pair
            env.fund(XRP(1'000), owner);
            Oracle const oracle(
                env,
                {
                    .owner = owner,
                    .series = {{"XRP", "EUR", 740, 1}},
                    .fee = static_cast<int>(baseFee.drops()),
                });
            ret = Oracle::aggregatePrice(env, "XRP", "USD", {{{owner, oracle.documentID()}}});
            BEAST_EXPECT(ret[jss::error].asString() == "objectNotFound");
            BEAST_EXPECT(ret[jss::error_code] == RpcObjectNotFound);
            BEAST_EXPECT(
                ret[jss::error_message].asString() == "The requested object was not found.");

            // invalid trim value
            std::vector<AnyValue> const invalidTrim = {kNoneTag, 0, 26, -1, 1.2, "", "none", "1.2"};
            for (auto const& v : invalidTrim)
            {
                ret =
                    Oracle::aggregatePrice(env, "XRP", "USD", {{{owner, oracle.documentID()}}}, v);
                BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
                BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(ret[jss::error_message].asString() == "Invalid parameters.");
            }

            // invalid time threshold value
            std::vector<AnyValue> const invalidTime = {kNoneTag, -1, 1.2, "", "none", "1.2"};
            for (auto const& v : invalidTime)
            {
                ret = Oracle::aggregatePrice(
                    env, "XRP", "USD", {{{owner, oracle.documentID()}}}, std::nullopt, v);
                BEAST_EXPECT(ret[jss::error].asString() == "invalidParams");
                BEAST_EXPECT(ret[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(ret[jss::error_message].asString() == "Invalid parameters.");
            }
        }

        // too many oracles
        {
            Env env(*this);
            auto const baseFee = static_cast<int>(env.current()->fees().base.drops());

            OraclesData oracles;
            for (int i = 0; i < 201; ++i)
            {
                Account const owner(std::to_string(i));
                env.fund(XRP(1'000), owner);
                Oracle const oracle(env, {.owner = owner, .documentID = i, .fee = baseFee});
                oracles.emplace_back(owner, oracle.documentID());
            }
            auto const ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles);
            BEAST_EXPECT(ret[jss::error].asString() == "oracleMalformed");
            BEAST_EXPECT(ret[jss::error_code] == RpcOracleMalformed);
            BEAST_EXPECT(ret[jss::error_message].asString() == "Oracle request is malformed.");
        }
    }

    void
    testRpc()
    {
        testcase("RPC");
        using namespace jtx;

        auto const prep = [&](Env& env, auto& oracles) {
            oracles.reserve(10);
            for (int i = 0; i < 10; ++i)
            {
                auto const baseFee = static_cast<int>(env.current()->fees().base.drops());

                Account const owner{std::to_string(i)};
                env.fund(XRP(1'000), owner);
                Oracle const oracle(
                    env,
                    {
                        .owner = owner,
                        .documentID = randInt<std::uint32_t>(),
                        .series = {{"XRP", "USD", 740 + i, 1}, {"XRP", "EUR", 740, 1}},
                        .fee = baseFee,
                    });
                oracles.emplace_back(owner, oracle.documentID());
            }
        };

        // Aggregate data set includes all price oracle instances, no trimming
        // or time threshold
        {
            auto const all = testableAmendments();
            for (auto const& feats : {all - featureSingleAssetVault - featureLendingProtocol, all})
            {
                for (auto const mantissaSize : MantissaRange::getAllScales())
                {
                    // Regardless of the features enabled, RPC is controlled by
                    // the global mantissa size. And since it's a thread-local,
                    // overriding it locally won't make a difference either.
                    // This will mean all RPC will use the default of "large".
                    NumberMantissaScaleGuard const mg(mantissaSize);

                    Env env(*this, feats);
                    OraclesData oracles;
                    prep(env, oracles);
                    // entire and trimmed stats
                    auto ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles);
                    BEAST_EXPECT(ret[jss::entire_set][jss::mean] == "74.45");
                    BEAST_EXPECT(ret[jss::entire_set][jss::size].asUInt() == 10);
                    // Short: 0.3027650354097492
                    BEAST_EXPECTS(
                        ret[jss::entire_set][jss::standard_deviation] == "0.3027650354097491666",
                        ret[jss::entire_set][jss::standard_deviation].asString());
                    BEAST_EXPECT(ret[jss::median] == "74.45");
                    BEAST_EXPECT(ret[jss::time] == 946694900);
                }
            }
        }

        // Aggregate data set includes all price oracle instances
        {
            Env env(*this);
            OraclesData oracles;
            prep(env, oracles);
            // entire and trimmed stats
            auto ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles, 20, 100);
            BEAST_EXPECT(ret[jss::entire_set][jss::mean] == "74.45");
            BEAST_EXPECT(ret[jss::entire_set][jss::size].asUInt() == 10);
            // Short: "0.3027650354097492",
            BEAST_EXPECTS(
                ret[jss::entire_set][jss::standard_deviation] == "0.3027650354097491666",
                ret[jss::entire_set][jss::standard_deviation].asString());
            BEAST_EXPECT(ret[jss::median] == "74.45");
            BEAST_EXPECT(ret[jss::trimmed_set][jss::mean] == "74.45");
            BEAST_EXPECT(ret[jss::trimmed_set][jss::size].asUInt() == 6);
            // Short: "0.187082869338697",
            BEAST_EXPECTS(
                ret[jss::trimmed_set][jss::standard_deviation] == "0.1870828693386970693",
                ret[jss::trimmed_set][jss::standard_deviation].asString());
            BEAST_EXPECT(ret[jss::time] == 946694900);
        }

        // A reduced dataset, as some price oracles have data beyond three
        // updated ledgers
        {
            Env env(*this);
            auto const baseFee = static_cast<int>(env.current()->fees().base.drops());

            OraclesData oracles;
            prep(env, oracles);
            for (int i = 0; i < 3; ++i)
            {
                Oracle oracle(
                    env,
                    {
                        .owner = oracles[i].first,
                        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                        .documentID = asUInt(*oracles[i].second),
                        .fee = baseFee,
                    },
                    false);
                // push XRP/USD by more than three ledgers, so this price
                // oracle is not included in the dataset
                oracle.set(UpdateArg{.series = {{"XRP", "EUR", 740, 1}}, .fee = baseFee});
                oracle.set(UpdateArg{.series = {{"XRP", "EUR", 740, 1}}, .fee = baseFee});
                oracle.set(UpdateArg{.series = {{"XRP", "EUR", 740, 1}}, .fee = baseFee});
            }
            for (int i = 3; i < 6; ++i)
            {
                Oracle oracle(
                    env,
                    {
                        .owner = oracles[i].first,
                        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                        .documentID = asUInt(*oracles[i].second),
                        .fee = baseFee,
                    },
                    false);
                // push XRP/USD by two ledgers, so this price
                // is included in the dataset
                oracle.set(UpdateArg{.series = {{"XRP", "EUR", 740, 1}}, .fee = baseFee});
                oracle.set(UpdateArg{.series = {{"XRP", "EUR", 740, 1}}, .fee = baseFee});
            }

            // entire and trimmed stats
            auto ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles, 20, "200");
            BEAST_EXPECT(ret[jss::entire_set][jss::mean] == "74.6");
            BEAST_EXPECT(ret[jss::entire_set][jss::size].asUInt() == 7);
            // Short: 0.2160246899469287
            BEAST_EXPECTS(
                ret[jss::entire_set][jss::standard_deviation] == "0.2160246899469286744",
                ret[jss::entire_set][jss::standard_deviation].asString());
            BEAST_EXPECT(ret[jss::median] == "74.6");
            BEAST_EXPECT(ret[jss::trimmed_set][jss::mean] == "74.6");
            BEAST_EXPECT(ret[jss::trimmed_set][jss::size].asUInt() == 5);
            // Short: 0.158113883008419
            BEAST_EXPECTS(
                ret[jss::trimmed_set][jss::standard_deviation] == "0.1581138830084189666",
                ret[jss::trimmed_set][jss::standard_deviation].asString());
            BEAST_EXPECT(ret[jss::time] == 946694900);
        }

        // Reduced data set because of the time threshold
        {
            Env env(*this);
            auto const baseFee = static_cast<int>(env.current()->fees().base.drops());

            OraclesData oracles;
            prep(env, oracles);
            for (auto& oracleData : oracles)
            {
                Oracle oracle(
                    env,
                    {
                        .owner = oracleData.first,
                        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                        .documentID = asUInt(*oracleData.second),
                        .fee = baseFee,
                    },
                    false);
                // push XRP/USD by two ledgers, so this price
                // is included in the dataset
                oracle.set(UpdateArg{.series = {{"XRP", "USD", 740, 1}}, .fee = baseFee});
            }

            // entire stats only, limit lastUpdateTime to {200, 125}
            auto ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles, std::nullopt, 75);
            BEAST_EXPECT(ret[jss::entire_set][jss::mean] == "74");
            BEAST_EXPECT(ret[jss::entire_set][jss::size].asUInt() == 8);
            BEAST_EXPECT(ret[jss::entire_set][jss::standard_deviation] == "0");
            BEAST_EXPECT(ret[jss::median] == "74");
            BEAST_EXPECT(ret[jss::time] == 946695000);
        }

        // Duplicate oracle entries should be deduplicated.
        // Two separate oracles with different prices give size=2.
        // Listing the first oracle twice in the query must not
        // inflate the size to 3.
        {
            Env env(*this);
            auto const baseFee = static_cast<int>(env.current()->fees().base.drops());

            Account const owner1{"owner1"};
            Account const owner2{"owner2"};
            env.fund(XRP(1'000), owner1);
            env.fund(XRP(1'000), owner2);
            Oracle const oracle1(
                env, {.owner = owner1, .series = {{"XRP", "USD", 740, 1}}, .fee = baseFee});
            Oracle const oracle2(
                env, {.owner = owner2, .series = {{"XRP", "USD", 840, 1}}, .fee = baseFee});

            // Query with both oracles listed once
            OraclesData const single = {
                {owner1, oracle1.documentID()},
                {owner2, oracle2.documentID()},
            };
            auto const retSingle = Oracle::aggregatePrice(env, "XRP", "USD", single);

            // Query with oracle1 listed twice
            OraclesData const duplicated = {
                {owner1, oracle1.documentID()},
                {owner1, oracle1.documentID()},
                {owner2, oracle2.documentID()},
            };
            auto const retDup = Oracle::aggregatePrice(env, "XRP", "USD", duplicated);

            // Results should be identical - duplicates must not be
            // double-counted
            BEAST_EXPECT(
                retSingle[jss::entire_set][jss::size] == retDup[jss::entire_set][jss::size]);
            BEAST_EXPECT(retDup[jss::entire_set][jss::size].asUInt() == 2);
            BEAST_EXPECT(
                retSingle[jss::entire_set][jss::mean] == retDup[jss::entire_set][jss::mean]);
            BEAST_EXPECT(
                retSingle[jss::entire_set][jss::standard_deviation] ==
                retDup[jss::entire_set][jss::standard_deviation]);
            BEAST_EXPECT(retSingle[jss::median] == retDup[jss::median]);
        }
    }

    void
    testNullTxReadMeta()
    {
        testcase("Null txRead metadata");
        using namespace jtx;

        // Verify that iteratePriceData handles a null txRead result
        // gracefully (returns early) rather than crashing with a
        // nullptr dereference. This simulates local data corruption
        // where a transaction referenced by sfPreviousTxnID is missing
        // from the ledger's transaction map.
        Env env(*this);
        auto const baseFee = static_cast<int>(env.current()->fees().base.drops());

        Account const owner{"owner"};
        env.fund(XRP(1'000), owner);

        // Create oracle with XRP/USD and XRP/EUR
        Oracle oracle(
            env,
            {
                .owner = owner,
                .series = {{"XRP", "USD", 740, 1}, {"XRP", "EUR", 840, 1}},
                .fee = baseFee,
            });

        // Update oracle to only have XRP/EUR, pushing XRP/USD into
        // history. iteratePriceData will need to read historical tx
        // metadata to find the XRP/USD price.
        oracle.set(UpdateArg{.series = {{"XRP", "EUR", 850, 1}}, .fee = baseFee});

        OraclesData const oracles{{owner, oracle.documentID()}};

        // Precondition: with an uncorrupted oracle, the historical
        // traversal must succeed and produce a price for XRP/USD.
        // This proves the test reaches iteratePriceData's history
        // path; without it, a future change that breaks the setup
        // could turn the post-corruption assertion into a vacuous
        // pass (objectNotFound is reachable from many unrelated
        // code paths).
        {
            auto const ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles);
            BEAST_EXPECT(!ret.isMember(jss::error));
            BEAST_EXPECT(ret.isMember(jss::median));
        }

        // Simulate data corruption: modify the oracle SLE in the open
        // ledger to have a bogus sfPreviousTxnID that doesn't exist in
        // any ledger. sfPreviousTxnLgrSeq still points to a valid closed
        // ledger, so getLedgerBySeq succeeds but txRead returns null.
        auto const oracleKeylet = keylet::oracle(owner, oracle.documentID());
        UInt256 const bogusTxnID{0xABCABCAB};
        bool const modified = env.app().getOpenLedger().modify(
            [&oracleKeylet, &bogusTxnID](OpenView& view, beast::Journal) -> bool {
                auto const sle = view.read(oracleKeylet);
                if (!sle)
                    return false;
                auto const replacement = std::make_shared<SLE>(*sle, sle->key());
                replacement->setFieldH256(sfPreviousTxnID, bogusTxnID);
                view.rawReplace(replacement);
                return true;
            });

        // Confirm the injection actually took effect: modify must
        // report success, and re-reading the SLE must show the
        // bogus hash. Otherwise the failure-mode assertion below
        // would not be exercising the null-txRead path at all.
        BEAST_EXPECT(modified);
        if (auto const sle = env.current()->read(oracleKeylet); BEAST_EXPECT(sle))
            BEAST_EXPECT(sle->getFieldH256(sfPreviousTxnID) == bogusTxnID);

        // Query for XRP/USD using the "current" (open) ledger.
        // The oracle SLE now has a bogus sfPreviousTxnID. The current
        // oracle only has EUR, so iteratePriceData will try to read
        // history. txRead returns null for the bogus hash, and the
        // null check should cause a graceful early return instead of
        // a nullptr dereference.
        auto const ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles);
        BEAST_EXPECT(ret[jss::error].asString() == "objectNotFound");
        BEAST_EXPECT(ret[jss::error_code] == RpcObjectNotFound);
        BEAST_EXPECT(ret[jss::error_message].asString() == "The requested object was not found.");
    }

    void
    testDeferredErrors()
    {
        testcase("Element errors carry the ledger fields");
        using namespace jtx;

        Env env(*this);
        Account const owner{"owner"};
        env.fund(XRP(1'000), owner);
        Oracle const oracle(
            env,
            {
                .owner = owner,
                .fee = static_cast<int>(env.current()->fees().base.drops()),
            });
        env.close();

        auto const request = [&](json::Value const& oracles,
                                 std::string const& base = "XRP",
                                 std::string const& quote = "USD") {
            json::Value params;
            params[jss::base_asset] = base;
            params[jss::quote_asset] = quote;
            params[jss::oracles] = oracles;
            return params;
        };
        auto const element = [&](json::Value const& documentID, json::Value const& account) {
            json::Value oracles{json::ValueType::Array};
            json::Value& entry = oracles.append(json::Value{json::ValueType::Object});
            if (!documentID.isNull())
                entry[jss::oracle_document_id] = documentID;
            if (!account.isNull())
                entry[jss::account] = account;
            return oracles;
        };
        auto const call = [&](json::Value const& params) {
            return env.rpc("json", "get_aggregate_price", to_string(params))[jss::result];
        };
        auto const expectError = [&](json::Value const& params, std::string const& error) {
            static std::map<std::string, std::string> const kMessages = {
                {"oracleMalformed", "Oracle request is malformed."},
                {"invalidParams", "Invalid parameters."},
                {"objectNotFound", "The requested object was not found."},
            };
            auto const jv = call(params);
            BEAST_EXPECT(jv[jss::error] == error);
            BEAST_EXPECT(jv[jss::error_message] == kMessages.at(error));
            BEAST_EXPECT(jv.isMember(jss::ledger_current_index));
            BEAST_EXPECT(jv.isMember(jss::validated));
        };
        auto const expectPrice = [&](json::Value const& params) {
            auto const jv = call(params);
            BEAST_EXPECT(!jv.isMember(jss::error));
            BEAST_EXPECT(jv[jss::median] == "74");
        };

        json::Value const documentID = oracle.documentID();
        json::Value const account = owner.human();

        expectError(request(element(json::Value{}, account)), "oracleMalformed");
        expectError(request(element(documentID, json::Value{})), "oracleMalformed");
        expectError(request(element("a", account)), "invalidParams");
        expectError(request(element("-0", account)), "invalidParams");
        expectError(request(element(documentID, json::ValueType::Array)), "invalidParams");
        expectError(request(element(documentID, toBase58(xrpAccount()))), "invalidParams");
        expectError(request(element(documentID, 5)), "invalidParams");

        json::Value nonObject{json::ValueType::Array};
        nonObject.append("x");
        expectError(request(nonObject), "oracleMalformed");

        auto const twoBad = [&](json::Value const& first, json::Value const& second) {
            json::Value oracles{json::ValueType::Array};
            oracles.append(element(documentID, account)[0u]);
            oracles.append(first[0u]);
            oracles.append(second[0u]);
            return request(oracles);
        };
        expectError(
            twoBad(element("a", account), element(documentID, json::Value{})), "invalidParams");
        expectError(
            twoBad(element(documentID, json::Value{}), element("a", account)), "oracleMalformed");
        expectError(
            request(element(json::Value{oracle.documentID() + 1}, account)), "objectNotFound");

        auto const empty = call(request(json::ValueType::Array));
        BEAST_EXPECT(empty[jss::error] == "oracleMalformed");
        BEAST_EXPECT(!empty.isMember(jss::ledger_current_index));

        expectPrice(request(element(documentID, account)));
        expectPrice(request(element(std::format("+{}", oracle.documentID()), account)));

        auto withTrim = request(element(documentID, account));
        withTrim[jss::trim] = "+5";
        withTrim[jss::time_threshold] = "100";
        expectPrice(withTrim);

        expectError(
            request(element(documentID, account), "0000000000000000000000000000000000000000"),
            "objectNotFound");
        expectError(
            request(
                element(documentID, account), "XRP", "0000000000000000000000005553440000000000"),
            "objectNotFound");

        for (auto const* special : {
                 "0000000000000000000000000000000000000001",
                 "0000000000000000000000005852500000000000",
             })
        {
            auto const jv = call(request(element(documentID, account), special));
            BEAST_EXPECT(jv[jss::error] == "invalidParams");
            BEAST_EXPECT(!jv.isMember(jss::ledger_current_index));
        }
    }

    void
    testLargePrice()
    {
        testcase("AssetPrice above the int64 range");
        using namespace jtx;

        Env env(*this);
        auto const drops = env.current()->fees().base.drops();
        if (!BEAST_EXPECT(std::in_range<int>(drops)))
            return;
        auto const baseFee = unsafeCast<int>(drops);
        std::uint32_t documentID = 0;
        auto const create = [&](std::uint64_t price, std::uint8_t scale) {
            Account const owner{std::to_string(++documentID)};
            env.fund(XRP(1'000), owner);
            Oracle const oracle(
                env,
                {
                    .owner = owner,
                    .documentID = documentID,
                    // a Scale of 0 is the default and may not be set
                    .series =
                        {{"XRP", "USD", price, scale == 0 ? std::nullopt : std::optional{scale}}},
                    .fee = baseFee,
                });
            // the ledger has the price as it was set
            if (auto const sle = env.le(keylet::oracle(owner, documentID)); BEAST_EXPECT(sle))
            {
                BEAST_EXPECT(
                    sle->getFieldArray(sfPriceDataSeries)[0].getFieldU64(sfAssetPrice) == price);
            }
            return std::pair<Account, std::uint32_t>{owner, documentID};
        };

        // A price is reported with the 16 digits of an IOU amount, rounded
        // to nearest, a tie to even.
        struct Case
        {
            std::uint64_t price;
            std::uint8_t scale;
            std::string expected;
        };
        Case const cases[] = {
            // int64 max and the values around 2^63
            {.price = 0x7fff'ffff'ffff'ffff, .scale = 0, .expected = "9223372036854776e3"},
            {.price = 0x8000'0000'0000'0000, .scale = 0, .expected = "9223372036854776e3"},
            {.price = 0x8000'0000'0000'0000, .scale = 3, .expected = "9223372036854776"},
            {.price = 9'223'372'036'854'775'810ULL, .scale = 0, .expected = "9223372036854776e3"},
            // largest 19 digits and smallest 20 digits
            {.price = 9'999'999'999'999'999'999ULL, .scale = 0, .expected = "1000000000000000e4"},
            {.price = 10'000'000'000'000'000'000ULL, .scale = 0, .expected = "1000000000000000e4"},
            // just under, at and just over a tie, with an even and an odd
            // last digit kept
            {.price = 10'000'000'000'000'004'999ULL, .scale = 0, .expected = "1000000000000000e4"},
            {.price = 10'000'000'000'000'005'000ULL, .scale = 0, .expected = "1000000000000000e4"},
            {.price = 10'000'000'000'000'005'001ULL, .scale = 0, .expected = "1000000000000001e4"},
            {.price = 10'000'000'000'000'014'995ULL, .scale = 0, .expected = "1000000000000001e4"},
            {.price = 10'000'000'000'000'015'000ULL, .scale = 0, .expected = "1000000000000002e4"},
            {.price = 10'000'000'000'000'015'001ULL, .scale = 0, .expected = "1000000000000002e4"},
            {.price = 9'300'000'000'000'000'149ULL, .scale = 0, .expected = "9300000000000000e3"},
            {.price = 9'300'000'000'000'000'501ULL, .scale = 0, .expected = "9300000000000001e3"},
            // the same ties below 2^63
            {.price = 1'000'000'000'000'000'500ULL, .scale = 0, .expected = "1000000000000000e3"},
            {.price = 1'000'000'000'000'001'500ULL, .scale = 0, .expected = "1000000000000002e3"},
            // uint64 max
            {.price = 0xffff'ffff'ffff'ffff, .scale = 0, .expected = "1844674407370955e4"},
            {.price = 0xffff'ffff'ffff'ffff, .scale = 10, .expected = "1844674407.370955"},
        };
        for (auto const& priceCase : cases)
        {
            auto const [owner, id] = create(priceCase.price, priceCase.scale);
            auto const ret = Oracle::aggregatePrice(env, "XRP", "USD", {{{owner, id}}});
            auto const what = std::format("{} scale {}", priceCase.price, priceCase.scale);
            BEAST_EXPECTS(ret[jss::entire_set][jss::mean] == priceCase.expected, what);
            BEAST_EXPECTS(ret[jss::median] == priceCase.expected, what);
            BEAST_EXPECTS(ret[jss::entire_set][jss::standard_deviation] == "0", what);
        }

        // A large price is the largest of the set, not the smallest.
        OraclesData oracles;
        for (std::uint64_t const price : {0xffff'ffff'ffff'ffffULL, 100ULL, 200ULL, 300ULL})
        {
            auto const [owner, id] = create(price, 0);
            oracles.emplace_back(owner, id);
        }
        auto const ret = Oracle::aggregatePrice(env, "XRP", "USD", oracles, 25);
        BEAST_EXPECT(ret[jss::entire_set][jss::size].asUInt() == 4);
        BEAST_EXPECTS(
            ret[jss::entire_set][jss::mean] == "4611686018427388e3",
            ret[jss::entire_set][jss::mean].asString());
        BEAST_EXPECTS(
            ret[jss::entire_set][jss::standard_deviation] == "9223372036854774000",
            ret[jss::entire_set][jss::standard_deviation].asString());
        BEAST_EXPECTS(ret[jss::median] == "250", ret[jss::median].asString());
        // 100 and the large price are trimmed
        BEAST_EXPECT(ret[jss::trimmed_set][jss::size].asUInt() == 2);
        BEAST_EXPECTS(
            ret[jss::trimmed_set][jss::mean] == "250", ret[jss::trimmed_set][jss::mean].asString());
    }

    void
    run() override
    {
        testErrors();
        testRpc();
        testLargePrice();
        testNullTxReadMeta();
        testDeferredErrors();
    }
};

BEAST_DEFINE_TESTSUITE(GetAggregatePrice, rpc, xrpl);

}  // namespace xrpl::test::jtx::oracle
