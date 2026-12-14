#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/overlay/CapturePeer.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/resource/Fees.h>

#include <xrpl.pb.h>

#include <memory>

namespace xrpl::test {

using namespace jtx;

class TMTransaction_test : public beast::unit_test::Suite
{
    void
    testFailureDeserializingTransactionIsCharged()
    {
        testcase("Undeserializable Transaction Is Charged");

        Env env{*this, envconfig()};

        auto const peer = makeCapturePeer(env);
        auto const tx = std::make_shared<protocol::TMTransaction>();
        tx->set_status(protocol::tsNEW);

        // Bytes that are not a serialized transaction, so deserialization fails.
        tx->set_rawtransaction("\x01\x02\x03", 3);

        peer->onMessage(tx);
        BEAST_EXPECT(peer->feeCharge() == resource::kFeeInvalidData);
    }

    void
    testInnerBatchIsRejectedBeforeInnerTransactionsAreBuilt()
    {
        testcase("Inner Batch Transaction Is Rejected Before Inner Transactions Are Built");

        Env env{*this, envconfig()};

        auto const peer = makeCapturePeer(env);

        // An outer Batch whose only inner transaction is itself a Batch.
        // Building the inner transactions throws on it, so a node that builds
        // them first charges kFeeInvalidData. A node that tests
        // tfInnerBatchTxn first charges kFeeModerateBurdenPeer.
        STObject inner(sfRawTransaction);
        inner.setFieldU16(sfTransactionType, ttBATCH);
        STArray raw(sfRawTransactions);
        raw.push_back(inner);

        STObject outer(sfTransaction);
        outer.setFieldU16(sfTransactionType, ttBATCH);
        outer.setFieldU32(sfFlags, tfInnerBatchTxn);
        outer.setAccountID(sfAccount, AccountID(1));
        outer.setFieldU32(sfSequence, 1);
        outer.setFieldArray(sfRawTransactions, raw);

        Serializer s;
        outer.add(s);

        auto const tx = std::make_shared<protocol::TMTransaction>();
        tx->set_status(protocol::tsNEW);
        tx->set_rawtransaction(s.data(), s.size());

        peer->onMessage(tx);
        BEAST_EXPECT(peer->feeCharge() == resource::kFeeModerateBurdenPeer);
    }

    void
    run() override
    {
        testFailureDeserializingTransactionIsCharged();
        testInnerBatchIsRejectedBeforeInnerTransactionsAreBuilt();
    }
};

BEAST_DEFINE_TESTSUITE(TMTransaction, overlay, xrpl);

}  // namespace xrpl::test
