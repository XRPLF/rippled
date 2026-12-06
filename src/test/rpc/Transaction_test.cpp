#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/ter.h>

#include <xrpld/app/ledger/TransactionMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/rdb/backend/SQLiteDatabase.h>
#include <xrpld/rpc/CTID.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STBase.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/serialize.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace xrpl {

class Transaction_test : public beast::unit_test::Suite
{
    static std::unique_ptr<Config>
    makeNetworkConfig(uint32_t networkID)
    {
        using namespace test::jtx;
        return envconfig([&](std::unique_ptr<Config> cfg) {
            cfg->networkId = networkID;
            return cfg;
        });
    }

    void
    testRangeRequest(FeatureBitset features)
    {
        testcase("Test Range Request");

        using namespace test::jtx;
        using std::to_string;

        char const* command = jss::tx.cStr();
        char const* binary = jss::binary.cStr();
        char const* notFound = rpc::getErrorInfo(RpcTxnNotFound).token;
        char const* invalid = rpc::getErrorInfo(RpcInvalidLgrRange).token;
        char const* excessive = rpc::getErrorInfo(RpcExcessiveLgrRange).token;

        Env env{*this, features};
        auto const alice = Account("alice");
        env.fund(XRP(1000), alice);
        env.close();

        std::vector<std::shared_ptr<STTx const>> txns;
        std::vector<std::shared_ptr<STObject const>> metas;
        auto const startLegSeq = env.current()->header().seq;
        for (int i = 0; i < 750; ++i)
        {
            env(noop(alice));
            txns.emplace_back(env.tx());
            env.close();
            metas.emplace_back(env.closed()->txRead(env.tx()->getTransactionID()).second);
        }
        auto const endLegSeq = env.closed()->header().seq;

        // Find the existing transactions
        for (size_t i = 0; i < txns.size(); ++i)
        {
            auto const& tx = txns[i];
            auto const& meta = metas[i];
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                binary,
                to_string(startLegSeq),
                to_string(endLegSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::success);
            BEAST_EXPECT(result[jss::result][jss::tx] == strHex(tx->getSerializer().getData()));
            BEAST_EXPECT(result[jss::result][jss::meta] == strHex(meta->getSerializer().getData()));
        }

        auto const tx = env.jt(noop(alice), Seq(env.seq(alice))).stx;
        for (int deltaEndSeq = 0; deltaEndSeq < 2; ++deltaEndSeq)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                binary,
                to_string(startLegSeq),
                to_string(endLegSeq + deltaEndSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");

            if (deltaEndSeq != 0)
            {
                BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
            }
            else
            {
                BEAST_EXPECT(result[jss::result][jss::searched_all].asBool());
            }
        }

        // Find transactions outside of provided range.
        for (auto&& tx : txns)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                binary,
                to_string(endLegSeq + 1),
                to_string(endLegSeq + 100));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::success);
            BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
        }

        auto const deletedLedger = (startLegSeq + endLegSeq) / 2;
        {
            // Remove one of the ledgers from the database directly
            env.app().getRelationalDatabase().deleteTransactionByLedgerSeq(deletedLedger);
        }

        for (int deltaEndSeq = 0; deltaEndSeq < 2; ++deltaEndSeq)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                binary,
                to_string(startLegSeq),
                to_string(endLegSeq + deltaEndSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");
            BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
        }

        // Provide range without providing the `binary`
        // field. (Tests parameter parsing)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                to_string(startLegSeq),
                to_string(endLegSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");

            BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
        }

        // Provide range without providing the `binary`
        // field. (Tests parameter parsing)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                to_string(startLegSeq),
                to_string(deletedLedger - 1));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");

            BEAST_EXPECT(result[jss::result][jss::searched_all].asBool());
        }

        // Provide range without providing the `binary`
        // field. (Tests parameter parsing)
        {
            auto const result = env.rpc(
                command,
                to_string(txns[0]->getTransactionID()),
                to_string(startLegSeq),
                to_string(deletedLedger - 1));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::success);
            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (min > max)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                binary,
                to_string(deletedLedger - 1),
                to_string(startLegSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (min < 0)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                binary,
                to_string(-1),
                to_string(deletedLedger - 1));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (min < 0, max < 0)
        {
            auto const result = env.rpc(
                command, to_string(tx->getTransactionID()), binary, to_string(-20), to_string(-10));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (only one value)
        {
            auto const result =
                env.rpc(command, to_string(tx->getTransactionID()), binary, to_string(20));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (only one value)
        {
            auto const result = env.rpc(command, to_string(tx->getTransactionID()), to_string(20));

            // Since we only provided one value for the range,
            // the interface parses it as a false binary flag,
            // as single-value ranges are not accepted. Since
            // the error this causes differs depending on the platform
            // we don't call out a specific error here.
            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (max - min > 1000)
        {
            auto const result = env.rpc(
                command,
                to_string(tx->getTransactionID()),
                binary,
                to_string(startLegSeq),
                to_string(startLegSeq + 1001));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == excessive);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcExcessiveLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range exceeds 1000.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }
    }

    void
    testRangeCTIDRequest(FeatureBitset features)
    {
        testcase("CTID Range Request");

        using namespace test::jtx;
        using std::to_string;

        char const* command = jss::tx.cStr();
        char const* binary = jss::binary.cStr();
        char const* notFound = rpc::getErrorInfo(RpcTxnNotFound).token;
        char const* invalid = rpc::getErrorInfo(RpcInvalidLgrRange).token;
        char const* excessive = rpc::getErrorInfo(RpcExcessiveLgrRange).token;

        Env env{*this, makeNetworkConfig(11111)};
        uint32_t const netID = env.app().getNetworkIDService().getNetworkID();

        auto const alice = Account("alice");
        env.fund(XRP(1000), alice);
        env.close();

        std::vector<std::shared_ptr<STTx const>> txns;
        std::vector<std::shared_ptr<STObject const>> metas;
        auto const startLegSeq = env.current()->header().seq;
        for (int i = 0; i < 750; ++i)
        {
            env(noop(alice));
            txns.emplace_back(env.tx());
            env.close();
            metas.emplace_back(env.closed()->txRead(env.tx()->getTransactionID()).second);
        }
        auto const endLegSeq = env.closed()->header().seq;

        // Find the existing transactions
        for (size_t i = 0; i < txns.size(); ++i)
        {
            auto const& tx = txns[i];
            auto const& meta = metas[i];
            uint32_t const txnIdx = meta->getFieldU32(sfTransactionIndex);
            auto const result = env.rpc(
                command,
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                *rpc::encodeCTID(startLegSeq + i, txnIdx, netID),
                binary,
                to_string(startLegSeq),
                to_string(endLegSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::success);
            BEAST_EXPECT(result[jss::result][jss::tx] == strHex(tx->getSerializer().getData()));
            BEAST_EXPECT(result[jss::result][jss::meta] == strHex(meta->getSerializer().getData()));
        }

        auto const tx = env.jt(noop(alice), Seq(env.seq(alice))).stx;
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        auto const ctid = *rpc::encodeCTID(endLegSeq, tx->getSeqProxy().value(), netID);
        for (int deltaEndSeq = 0; deltaEndSeq < 2; ++deltaEndSeq)
        {
            auto const result = env.rpc(
                command, ctid, binary, to_string(startLegSeq), to_string(endLegSeq + deltaEndSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");

            if (deltaEndSeq != 0)
            {
                BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
            }
            else
            {
                BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
            }
        }

        // Find transactions outside of provided range.
        for (size_t i = 0; i < txns.size(); ++i)
        {
            // auto const& tx = txns[i];
            auto const& meta = metas[i];
            uint32_t const txnIdx = meta->getFieldU32(sfTransactionIndex);
            auto const result = env.rpc(
                command,
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                *rpc::encodeCTID(startLegSeq + i, txnIdx, netID),
                binary,
                to_string(endLegSeq + 1),
                to_string(endLegSeq + 100));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::success);
            BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
        }

        auto const deletedLedger = (startLegSeq + endLegSeq) / 2;
        {
            // Remove one of the ledgers from the database directly
            env.app().getRelationalDatabase().deleteTransactionByLedgerSeq(deletedLedger);
        }

        for (int deltaEndSeq = 0; deltaEndSeq < 2; ++deltaEndSeq)
        {
            auto const result = env.rpc(
                command, ctid, binary, to_string(startLegSeq), to_string(endLegSeq + deltaEndSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");
            BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
        }

        // Provide range without providing the `binary`
        // field. (Tests parameter parsing)
        {
            auto const result =
                env.rpc(command, ctid, to_string(startLegSeq), to_string(endLegSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");

            BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
        }

        // Provide range without providing the `binary`
        // field. (Tests parameter parsing)
        {
            auto const result =
                env.rpc(command, ctid, to_string(startLegSeq), to_string(deletedLedger - 1));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == notFound);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcTxnNotFound);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Transaction not found.");

            BEAST_EXPECT(!result[jss::result][jss::searched_all].asBool());
        }

        // Provide range without providing the `binary`
        // field. (Tests parameter parsing)
        {
            auto const& meta = metas[0];
            uint32_t const txnIdx = meta->getFieldU32(sfTransactionIndex);
            auto const result = env.rpc(
                command,
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                *rpc::encodeCTID(endLegSeq, txnIdx, netID),
                to_string(startLegSeq),
                to_string(deletedLedger - 1));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::success);
            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (min > max)
        {
            auto const result = env.rpc(
                command, ctid, binary, to_string(deletedLedger - 1), to_string(startLegSeq));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (min < 0)
        {
            auto const result =
                env.rpc(command, ctid, binary, to_string(-1), to_string(deletedLedger - 1));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (min < 0, max < 0)
        {
            auto const result = env.rpc(command, ctid, binary, to_string(-20), to_string(-10));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (only one value)
        {
            auto const result = env.rpc(command, ctid, binary, to_string(20));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == invalid);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcInvalidLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range is invalid.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (only one value)
        {
            auto const result = env.rpc(command, ctid, to_string(20));

            // Since we only provided one value for the range,
            // the interface parses it as a false binary flag,
            // as single-value ranges are not accepted. Since
            // the error this causes differs depending on the platform
            // we don't call out a specific error here.
            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }

        // Provide an invalid range: (max - min > 1000)
        {
            auto const result = env.rpc(
                command, ctid, binary, to_string(startLegSeq), to_string(startLegSeq + 1001));

            BEAST_EXPECT(result[jss::result][jss::status] == jss::error);
            BEAST_EXPECT(result[jss::result][jss::error] == excessive);
            BEAST_EXPECT(result[jss::result][jss::error_code] == RpcExcessiveLgrRange);
            BEAST_EXPECT(result[jss::result][jss::error_message] == "Ledger range exceeds 1000.");

            BEAST_EXPECT(!result[jss::result].isMember(jss::searched_all));
        }
    }

    void
    testCTIDValidation(FeatureBitset features)
    {
        testcase("CTID Validation");

        using namespace test::jtx;
        using std::to_string;

        Env const env{*this, makeNetworkConfig(11111)};

        // Test case 1: Valid input values
        auto const expected11 = std::optional<std::string>("CFFFFFFFFFFFFFFF");
        BEAST_EXPECT(rpc::encodeCTID(0x0FFF'FFFFUL, 0xFFFFU, 0xFFFFU) == expected11);
        auto const expected12 = std::optional<std::string>("C000000000000000");
        BEAST_EXPECT(rpc::encodeCTID(0, 0, 0) == expected12);
        auto const expected13 = std::optional<std::string>("C000000100020003");
        BEAST_EXPECT(rpc::encodeCTID(1U, 2U, 3U) == expected13);
        auto const expected14 = std::optional<std::string>("C0CA2AA7326FFFFF");
        BEAST_EXPECT(rpc::encodeCTID(13249191UL, 12911U, 65535U) == expected14);

        // Test case 2: ledger_seq greater than 0xFFFFFFF
        BEAST_EXPECT(!rpc::encodeCTID(0x1000'0000UL, 0xFFFFU, 0xFFFFU));

        // Test case 3: txn_index greater than 0xFFFF
        BEAST_EXPECT(!rpc::encodeCTID(0x0FFF'FFFF, 0x1'0000, 0xFFFF));

        // Test case 4: network_id greater than 0xFFFF
        BEAST_EXPECT(!rpc::encodeCTID(0x0FFF'FFFFUL, 0xFFFFU, 0x1'0000U));

        // Test case 5: Valid input values
        auto const expected51 =
            std::optional<std::tuple<int32_t, uint16_t, uint16_t>>(std::make_tuple(0, 0, 0));
        BEAST_EXPECT(rpc::decodeCTID("C000000000000000") == expected51);
        auto const expected52 =
            std::optional<std::tuple<int32_t, uint16_t, uint16_t>>(std::make_tuple(1U, 2U, 3U));
        BEAST_EXPECT(rpc::decodeCTID("C000000100020003") == expected52);
        auto const expected53 = std::optional<std::tuple<int32_t, uint16_t, uint16_t>>(
            std::make_tuple(13249191UL, 12911U, 49221U));
        BEAST_EXPECT(rpc::decodeCTID("C0CA2AA7326FC045") == expected53);

        // Test case 6: ctid not a string or big int
        BEAST_EXPECT(!rpc::decodeCTID(0xCFF));

        // Test case 7: ctid not a hexadecimal string
        BEAST_EXPECT(!rpc::decodeCTID("C003FFFFFFFFFFFG"));

        // Test case 8: ctid not exactly 16 nibbles
        BEAST_EXPECT(!rpc::decodeCTID("C003FFFFFFFFFFF"));

        // Test case 9: ctid too large to be a valid CTID value
        BEAST_EXPECT(!rpc::decodeCTID("CFFFFFFFFFFFFFFFF"));

        // Test case 10: ctid doesn't start with a C nibble
        BEAST_EXPECT(!rpc::decodeCTID("FFFFFFFFFFFFFFFF"));

        // Test case 11: Valid input values
        BEAST_EXPECT(
            (rpc::decodeCTID(0xCFFF'FFFF'FFFF'FFFFULL) ==
             std::optional<std::tuple<int32_t, uint16_t, uint16_t>>(
                 std::make_tuple(0x0FFF'FFFFUL, 0xFFFFU, 0xFFFFU))));
        BEAST_EXPECT(
            (rpc::decodeCTID(0xC000'0000'0000'0000ULL) ==
             std::optional<std::tuple<int32_t, uint16_t, uint16_t>>(std::make_tuple(0, 0, 0))));
        BEAST_EXPECT(
            (rpc::decodeCTID(0xC000'0001'0002'0003ULL) ==
             std::optional<std::tuple<int32_t, uint16_t, uint16_t>>(std::make_tuple(1U, 2U, 3U))));
        BEAST_EXPECT(
            (rpc::decodeCTID(0xC0CA'2AA7'326F'C045ULL) ==
             std::optional<std::tuple<int32_t, uint16_t, uint16_t>>(
                 std::make_tuple(1324'9191UL, 12911U, 49221U))));

        // Test case 12: ctid not exactly 16 nibbles
        BEAST_EXPECT(!rpc::decodeCTID(0xC003'FFFF'FFFF'FFF));

        // Test case 13: ctid too large to be a valid CTID value
        // this test case is not possible in c++ because it would overflow the
        // type, left in for completeness
        // BEAST_EXPECT(!rpc::decodeCTID(0xCFFFFFFFFFFFFFFFFULL));

        // Test case 14: ctid doesn't start with a C nibble
        BEAST_EXPECT(!rpc::decodeCTID(0xFFFF'FFFF'FFFF'FFFFULL));
    }

    void
    testRPCsForCTID(FeatureBitset features)
    {
        testcase("CTID RPC");

        using namespace test::jtx;

        // Use a Concise Transaction Identifier to request a transaction.
        for (uint32_t const netID : {11111, 65535, 65536})
        {
            Env env{*this, makeNetworkConfig(netID)};
            BEAST_EXPECT(netID == env.app().getNetworkIDService().getNetworkID());

            auto const alice = Account("alice");
            auto const bob = Account("bob");

            auto const startLegSeq = env.current()->header().seq;
            env.fund(XRP(10000), alice, bob);
            env(pay(alice, bob, XRP(10)));
            env.close();

            auto const ctid = rpc::encodeCTID(startLegSeq, 0, netID);
            if (netID > 0xFFFF)
            {
                // Concise transaction IDs do not support a network ID > 0xFFFF.
                BEAST_EXPECT(ctid == std::nullopt);
                continue;
            }

            json::Value jsonTx;
            jsonTx[jss::binary] = false;
            jsonTx[jss::ctid] = *ctid;  // NOLINT(bugprone-unchecked-optional-access)
            jsonTx[jss::id] = 1;
            auto const jrr = env.rpc("json", "tx", to_string(jsonTx))[jss::result];
            BEAST_EXPECT(jrr[jss::ctid] == ctid);
            BEAST_EXPECT(jrr.isMember(jss::hash));
        }

        // test querying with mixed case ctid
        {
            Env env{*this, makeNetworkConfig(11111)};
            std::uint32_t const netID = env.app().getNetworkIDService().getNetworkID();

            Account const alice = Account("alice");
            Account const bob = Account("bob");

            std::uint32_t const startLegSeq = env.current()->header().seq;
            env.fund(XRP(10000), alice, bob);
            env(pay(alice, bob, XRP(10)));
            env.close();

            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            std::string const ctid = *rpc::encodeCTID(startLegSeq, 0, netID);
            auto const isUpper = [](char c) { return std::isupper(c) != 0; };

            // Verify that there are at least two upper case letters in ctid and
            // test a mixed case
            if (BEAST_EXPECT(std::count_if(ctid.begin(), ctid.end(), isUpper) > 1))
            {
                // Change the first upper case letter to lower case.
                std::string mixedCase = ctid;
                {
                    auto const iter = std::ranges::find_if(mixedCase, isUpper);
                    *iter = std::tolower(*iter);
                }
                BEAST_EXPECT(ctid != mixedCase);

                json::Value jsonTx;
                jsonTx[jss::binary] = false;
                jsonTx[jss::ctid] = mixedCase;
                jsonTx[jss::id] = 1;
                json::Value const jrr = env.rpc("json", "tx", to_string(jsonTx))[jss::result];
                BEAST_EXPECT(jrr[jss::ctid] == ctid);
                BEAST_EXPECT(jrr[jss::hash]);
            }
        }

        // test that if the network is 65535 the ctid is not in the response
        // Using a hash to request the transaction, test the network ID
        // boundary where the CTID is (not) in the response.
        for (uint32_t const netID : {2, 1024, 65535, 65536})
        {
            Env env{*this, makeNetworkConfig(netID)};
            BEAST_EXPECT(netID == env.app().getNetworkIDService().getNetworkID());

            auto const alice = Account("alice");
            auto const bob = Account("bob");

            env.fund(XRP(10000), alice, bob);
            env(pay(alice, bob, XRP(10)));
            env.close();

            auto const ledgerSeq = env.current()->header().seq;

            env(noop(alice), Ter(tesSUCCESS));
            env.close();

            json::Value params;
            params[jss::id] = 1;
            auto const hash = env.tx()->getJson(JsonOptions::Values::None)[jss::hash];
            params[jss::transaction] = hash;
            auto const jrr = env.rpc("json", "tx", to_string(params))[jss::result];
            BEAST_EXPECT(jrr[jss::hash] == hash);

            BEAST_EXPECT(jrr.isMember(jss::ctid) == (netID <= 0xFFFF));
            if (jrr.isMember(jss::ctid))
            {
                auto const ctid = rpc::encodeCTID(ledgerSeq, 0, netID);
                BEAST_EXPECT(
                    jrr[jss::ctid] == *ctid);  // NOLINT(bugprone-unchecked-optional-access)
            }
        }

        // test the wrong network ID was submitted
        {
            Env env{*this, makeNetworkConfig(21337)};
            uint32_t const netID = env.app().getNetworkIDService().getNetworkID();

            auto const alice = Account("alice");
            auto const bob = Account("bob");

            auto const startLegSeq = env.current()->header().seq;
            env.fund(XRP(10000), alice, bob);
            env(pay(alice, bob, XRP(10)));
            env.close();

            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            auto const ctid = *rpc::encodeCTID(startLegSeq, 0, netID + 1);
            json::Value jsonTx;
            jsonTx[jss::binary] = false;
            jsonTx[jss::ctid] = ctid;
            jsonTx[jss::id] = 1;
            auto const jrr = env.rpc("json", "tx", to_string(jsonTx))[jss::result];
            BEAST_EXPECT(jrr[jss::error] == "wrongNetwork");
            BEAST_EXPECT(jrr[jss::error_code] == RpcWrongNetwork);
            BEAST_EXPECT(
                jrr[jss::error_message] ==
                "Wrong network. You should submit this request to a node "
                "running on NetworkID: 21338");
        }
    }

    void
    testRequest(FeatureBitset features, unsigned apiVersion)
    {
        testcase("Test Request API version " + std::to_string(apiVersion));

        using namespace test::jtx;
        using std::to_string;

        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->fees.referenceFee = 10;
                    return cfg;
                })};
        Account const alice{"alice"};
        Account const alie{"alie"};
        Account const gw{"gw"};
        auto const usd{gw["USD"]};

        env.fund(XRP(1000000), alice, gw);
        env.close();

        // AccountSet
        env(noop(alice));

        // Payment
        env(pay(alice, gw, XRP(100)));

        std::shared_ptr<STTx const> const txn = env.tx();
        env.close();
        std::shared_ptr<STObject const> const meta =
            env.closed()->txRead(env.tx()->getTransactionID()).second;

        json::Value expected = txn->getJson(JsonOptions::Values::None);
        expected[jss::DeliverMax] = expected[jss::Amount];
        if (apiVersion > 1)
        {
            expected.removeMember(jss::hash);
            expected.removeMember(jss::Amount);
        }

        json::Value const result = {
            [&env, txn, apiVersion] {
                json::Value params{json::ValueType::Object};
                params[jss::transaction] = to_string(txn->getTransactionID());
                params[jss::binary] = false;
                params[jss::api_version] = apiVersion;
                return env.client().invoke("tx", params);
            }(),
        };

        BEAST_EXPECT(result[jss::result][jss::status] == jss::success);
        if (apiVersion > 1)
        {
            BEAST_EXPECT(result[jss::result][jss::close_time_iso] == "2000-01-01T00:00:20Z");
            BEAST_EXPECT(result[jss::result][jss::hash] == to_string(txn->getTransactionID()));
            BEAST_EXPECT(result[jss::result][jss::validated] == true);
            BEAST_EXPECT(result[jss::result][jss::ledger_index] == 4);
            BEAST_EXPECT(
                result[jss::result][jss::ledger_hash] ==
                "7583F2BB6E9AB2993CE2B7A37854ACC49DCE0B1A3C0065695011FDF73439B2D5");
        }

        for (auto memberIt = expected.begin(); memberIt != expected.end(); memberIt++)
        {
            std::string const name = memberIt.memberName();
            auto const& resultTransaction =
                (apiVersion > 1 ? result[jss::result][jss::tx_json] : result[jss::result]);
            if (BEAST_EXPECT(resultTransaction.isMember(name)))
            {
                auto const received = resultTransaction[name];
                BEAST_EXPECTS(
                    received == *memberIt,
                    "Transaction contains \n\"" + name + "\": "  //
                        + to_string(received)                    //
                        + " but expected "                       //
                        + to_string(expected));
            }
        }
    }

    void
    testBinaryRequest(unsigned apiVersion)
    {
        testcase("Test binary request API version " + std::to_string(apiVersion));

        using namespace test::jtx;
        using std::to_string;

        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->fees.referenceFee = 10;
                    return cfg;
                })};
        Account const alice{"alice"};
        Account const gw{"gw"};
        auto const usd{gw["USD"]};

        env.fund(XRP(1000000), alice, gw);
        std::shared_ptr<STTx const> const txn = env.tx();
        BEAST_EXPECT(
            to_string(txn->getTransactionID()) ==
            "3F8BDE5A5F82C4F4708E5E9255B713E303E6E1A371FD5C7A704AFD1387C23981");
        env.close();
        std::shared_ptr<STObject const> const meta =
            env.closed()->txRead(txn->getTransactionID()).second;

        std::string const expectedTxBlob = serializeHex(*txn);
        std::string const expectedMetaBlob = serializeHex(*meta);

        json::Value const result = [&env, txn, apiVersion] {
            json::Value params{json::ValueType::Object};
            params[jss::transaction] = to_string(txn->getTransactionID());
            params[jss::binary] = true;
            params[jss::api_version] = apiVersion;
            return env.client().invoke("tx", params);
        }();

        if (BEAST_EXPECT(result[jss::status] == "success"))
        {
            BEAST_EXPECT(result[jss::result][jss::status] == "success");
            BEAST_EXPECT(result[jss::result][jss::validated] == true);
            BEAST_EXPECT(result[jss::result][jss::hash] == to_string(txn->getTransactionID()));
            BEAST_EXPECT(result[jss::result][jss::ledger_index] == 3);
            BEAST_EXPECT(result[jss::result][jss::ctid] == "C000000300030000");

            if (apiVersion > 1)
            {
                BEAST_EXPECT(result[jss::result][jss::tx_blob] == expectedTxBlob);
                BEAST_EXPECT(result[jss::result][jss::meta_blob] == expectedMetaBlob);
                BEAST_EXPECT(
                    result[jss::result][jss::ledger_hash] ==
                    "27549D6B56F6769F3D1C77C8C197EA734260D6AF124F58D29E987581D8973228");
                BEAST_EXPECT(result[jss::result][jss::close_time_iso] == "2000-01-01T00:00:10Z");
            }
            else
            {
                BEAST_EXPECT(result[jss::result][jss::tx] == expectedTxBlob);
                BEAST_EXPECT(result[jss::result][jss::meta] == expectedMetaBlob);
                BEAST_EXPECT(result[jss::result][jss::date] == 10);
            }
        }
    }

    void
    testSignaturesOmitted(unsigned apiVersion)
    {
        testcase("signatures_omitted API version " + std::to_string(apiVersion));

        using namespace test::jtx;
        using std::to_string;

        for (bool const witnessSeparation : {true, false})
        {
            auto const all = testableAmendments();
            Env env{*this, witnessSeparation ? all : all - featureWitnessSeparation};
            Account const alice{"alice"};
            Account const bob{"bob"};
            Account const carol{"carol"};
            env.fund(XRP(10'000), alice, bob, carol);
            env.close();
            env(signers(alice, 2, {{bob, 1}, {carol, 1}}));
            env.close();

            auto const base = env.current()->fees().base;
            env(pay(bob, carol, XRP(1)));
            auto const single = env.tx();
            env(noop(alice), Msig(bob, carol), Fee(drops(base * 3)));
            auto const multi = env.tx();
            env.close();

            // Read the transactions back from transaction.db, which holds the ledger's leaves.
            env.app().getMasterTransaction().getCache().clear();

            for (auto const& txn : {single, multi})
            {
                auto const id = to_string(txn->getTransactionID());
                auto const request = [&](bool binary) {
                    json::Value params{json::ValueType::Object};
                    params[jss::transaction] = id;
                    params[jss::binary] = binary;
                    params[jss::api_version] = apiVersion;
                    return env.client().invoke("tx", params)[jss::result];
                };

                auto const result = request(false);
                BEAST_EXPECT(result[jss::status] == jss::success);
                BEAST_EXPECT(result.isMember(jss::signatures_omitted) == witnessSeparation);
                if (witnessSeparation)
                    BEAST_EXPECT(result[jss::signatures_omitted] == true);
                auto const& txJson = apiVersion > 1 ? result[jss::tx_json] : result;
                BEAST_EXPECT(
                    txJson.isMember(sfTxnSignature.jsonName) ==
                    (!witnessSeparation && txn->isFieldPresent(sfTxnSignature)));
                BEAST_EXPECT(
                    txJson.isMember(sfSigners.jsonName) ==
                    (!witnessSeparation && txn->isFieldPresent(sfSigners)));
                BEAST_EXPECT((apiVersion > 1 ? result[jss::hash] : txJson[jss::hash]) == id);

                // The blob of a stripped leaf does not hash to the ID, so the response names it.
                auto const binary = request(true);
                BEAST_EXPECT(binary[jss::hash] == id);
                BEAST_EXPECT(!binary.isMember(jss::signatures_omitted));
                Serializer expected;
                if (witnessSeparation)
                {
                    txn->addWithoutSigningFields(expected);
                }
                else
                {
                    txn->add(expected);
                }
                auto const blob = apiVersion > 1 ? binary[jss::tx_blob] : binary[jss::tx];
                BEAST_EXPECT(blob == strHex(expected.peekData()));
            }
        }
    }

    void
    testSignForNetworkIDValidation()
    {
        testcase("SignFor NetworkID validation");
        using namespace test::jtx;

        Account const owner{"owner"};
        Account const signer{"signer"};

        auto const makeConfig = [](std::uint32_t networkID) {
            return envconfig([networkID](std::unique_ptr<Config> cfg) {
                cfg->networkId = networkID;
                return cfg;
            });
        };

        auto const setupEnv = [&](Env& env) {
            env.fund(XRP(10'000), owner, signer);
            env.close();
            env(signers(owner, 1, {{signer, 1}}));
            env.close();
        };

        auto const makeTx = [&](Env& env) {
            json::Value tx;
            tx[jss::TransactionType] = jss::AccountSet;
            tx[jss::Account] = owner.human();
            tx[jss::Sequence] = env.seq(owner);
            tx[jss::Fee] = "100";
            tx[jss::SigningPubKey] = "";
            return tx;
        };

        auto const signFor = [&](Env& env, json::Value const& tx) {
            json::Value signReq;
            signReq[jss::tx_json] = tx;
            signReq[jss::account] = signer.human();
            signReq[jss::secret] = signer.name();
            return env.rpc("json", "sign_for", to_string(signReq))[jss::result];
        };

        // Test case: NetworkID < 1024 - field is not required
        {
            Env env{*this, makeConfig(500)};
            setupEnv(env);

            auto const tx = makeTx(env);
            auto result = signFor(env, tx);

            BEAST_EXPECT(result[jss::status] == "success");
            BEAST_EXPECT(!result[jss::tx_json].isMember(jss::NetworkID));
        }

        // Test case: NetworkID > 1024 - missing NetworkID field
        {
            Env env{*this, makeConfig(2040)};
            setupEnv(env);

            auto const tx = makeTx(env);
            auto result = signFor(env, tx);

            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Missing field 'tx_json.NetworkID'.");
        }

        // Test case: NetworkID > 1024 - NetworkID field is not a number
        {
            Env env{*this, makeConfig(2040)};
            setupEnv(env);

            auto tx = makeTx(env);
            tx[jss::NetworkID] = "not_a_number";
            auto result = signFor(env, tx);

            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Invalid field 'tx_json.NetworkID'.");
        }

        // Test case: NetworkID > 1024 - NetworkID field is not integral
        {
            Env env{*this, makeConfig(2040)};
            setupEnv(env);

            auto tx = makeTx(env);
            tx[jss::NetworkID] = 2040.1;
            auto result = signFor(env, tx);

            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Invalid field 'tx_json.NetworkID'.");
        }

        // Test case: NetworkID > 1024 - NetworkID field is different from
        // actual NetworkID
        {
            Env env{*this, makeConfig(2040)};
            setupEnv(env);

            auto tx = makeTx(env);
            tx[jss::NetworkID] = 9999;
            auto result = signFor(env, tx);

            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Invalid field 'tx_json.NetworkID'.");
        }

        // Test case: NetworkID > 1024 - NetworkID field is correct
        {
            Env env{*this, makeConfig(2040)};
            setupEnv(env);

            auto tx = makeTx(env);
            tx[jss::NetworkID] = 2040;
            auto result = signFor(env, tx);

            BEAST_EXPECT(result[jss::status] == "success");
            BEAST_EXPECT(result[jss::tx_json][jss::NetworkID].asUInt() == 2040);
        }
    }

public:
    void
    run() override
    {
        using namespace test::jtx;
        forAllApiVersions([this](unsigned apiVersion) { testBinaryRequest(apiVersion); });
        forAllApiVersions([this](unsigned apiVersion) { testSignaturesOmitted(apiVersion); });

        FeatureBitset const all{testableAmendments()};
        testWithFeats(all);

        testSignForNetworkIDValidation();
    }

    void
    testWithFeats(FeatureBitset features)
    {
        testRangeRequest(features);
        testRangeCTIDRequest(features);
        testCTIDValidation(features);
        testRPCsForCTID(features);
        forAllApiVersions(
            [this, features](unsigned apiVersion) { testRequest(features, apiVersion); });
    }
};

BEAST_DEFINE_TESTSUITE(Transaction, rpc, xrpl);

}  // namespace xrpl
