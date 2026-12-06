#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/pqkey.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/GRPCHandlers.h>
#include <xrpld/rpc/Role.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/InfoSub.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapItem.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace xrpl::test {

// With WitnessSeparation, a closed ledger's leaves hold each transaction without its top-level
// signing fields, under the ID of the full transaction.
class WitnessSeparation_test : public beast::unit_test::Suite
{
    // The top-level fields that are not signed: each one a transaction can carry.
    static std::vector<SField const*>
    notSigningFields()
    {
        return {
            &sfTxnSignature,
            &sfSignature,
            &sfMasterSignature,
            &sfPQKeySignature,
            &sfCounterpartySignature,
            &sfSponsorSignature,
            &sfSigners,
            &sfBatchSigners,
        };
    }

    // Submit a single-signed Payment, a multi-signed AccountSet and an ML-DSA-44 Payment signed
    // by its account reference, all into one ledger, and close it. Returns the full transactions.
    static std::vector<std::shared_ptr<STTx const>>
    submitThree(jtx::Env& env)
    {
        using namespace jtx;

        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol"};
        Account const dave{"dave", KeyType::Dilithium};
        env.fund(XRP(10'000), alice, bob, carol, noripple(dave));
        env.close();
        env(signers(alice, 2, {{bob, 1}, {carol, 1}}));
        env(pqkey::set(dave, pqkey::keyForm(dave)), pqkey::Sig(dave), pqkey::setFee(env));
        env.close();

        auto const base = env.current()->fees().base;
        std::vector<std::shared_ptr<STTx const>> txs;
        env(pay(bob, carol, XRP(1)));
        txs.push_back(env.tx());
        env(noop(alice), Msig(bob, carol), Fee(drops(base * 3)));
        txs.push_back(env.tx());
        env(pay(dave, bob, XRP(1)), pqkey::Sig(dave));
        txs.push_back(env.tx());
        env.close();
        return txs;
    }

    // Check the leaves of the last closed ledger against the full transactions submitted to it.
    void
    checkLeaves(jtx::Env& env, std::vector<std::shared_ptr<STTx const>> const& txs, bool stripped)
    {
        auto const ledger = env.app().getLedgerMaster().getClosedLedger();
        if (!BEAST_EXPECT(ledger))
            return;

        std::size_t leafCount = 0;
        ledger->txMap().visitLeaves([&](auto const&) { ++leafCount; });
        BEAST_EXPECTS(leafCount == txs.size(), std::to_string(leafCount));

        // A tree built from the expected leaves: each transaction serialized with or without its
        // signing fields, beside the metadata the ledger holds, under the full transaction's ID.
        SHAMap expected(SHAMapType::TRANSACTION, env.app().getNodeFamily());
        for (auto const& tx : txs)
        {
            auto const id = tx->getTransactionID();
            auto const item = ledger->txMap().peekItem(id);
            if (!BEAST_EXPECT(item))
                return;

            SerialIter sit(item->slice());
            Blob const leafTx = sit.getVL();
            Blob const leafMeta = sit.getVL();

            Serializer txBytes;
            if (stripped)
            {
                tx->addWithoutSigningFields(txBytes);
            }
            else
            {
                tx->add(txBytes);
            }
            BEAST_EXPECT(leafTx == txBytes.peekData());

            STObject const leaf(SerialIter{makeSlice(leafTx)}, sfTransaction);
            for (auto const* field : notSigningFields())
            {
                BEAST_EXPECTS(
                    leaf.isFieldPresent(*field) == (!stripped && tx->isFieldPresent(*field)),
                    field->getName());
            }
            // SigningPubKey is signed, so it stays: the ML-DSA-44 reference is 21 bytes.
            BEAST_EXPECT(leaf.getFieldVL(sfSigningPubKey) == tx->getFieldVL(sfSigningPubKey));

            // A transaction read from the leaf has the ID of the full transaction.
            auto const [read, meta] = ledger->txRead(id);
            if (!BEAST_EXPECT(read && meta))
                return;
            BEAST_EXPECT(read->getTransactionID() == id);
            BEAST_EXPECT(signaturesOmitted(*read) == stripped);
            BEAST_EXPECT(!signaturesOmitted(*tx));

            Serializer s;
            s.addVL(txBytes.peekData());
            s.addVL(leafMeta);
            BEAST_EXPECT(expected.addGiveItem(
                SHAMapNodeType::TnTransactionMd, makeShamapitem(id, s.slice())));
        }
        BEAST_EXPECT(expected.getHash().asUInt256() == ledger->header().txHash);

        // The ledger's transaction iterator gives the same IDs.
        std::size_t found = 0;
        for (auto const& [tx, meta] : ledger->txs)
        {
            for (auto const& submitted : txs)
            {
                if (submitted->getTransactionID() == tx->getTransactionID())
                    ++found;
            }
        }
        BEAST_EXPECTS(found == txs.size(), std::to_string(found));
    }

    void
    testStripped()
    {
        testcase("Leaves without signing fields under the full transaction's ID");
        using namespace jtx;

        Env env{*this, testableAmendments()};
        auto const txs = submitThree(env);
        BEAST_EXPECT(txs[0]->isFieldPresent(sfTxnSignature));
        BEAST_EXPECT(txs[1]->isFieldPresent(sfSigners));
        BEAST_EXPECTS(
            txs[2]->getFieldVL(sfSigningPubKey).size() == 21,
            std::to_string(txs[2]->getFieldVL(sfSigningPubKey).size()));
        checkLeaves(env, txs, true);
    }

    void
    testAmendmentOff()
    {
        testcase("Leaves unchanged without WitnessSeparation");
        using namespace jtx;

        Env env{*this, testableAmendments() - featureWitnessSeparation};
        auto const txs = submitThree(env);
        checkLeaves(env, txs, false);
    }

    void
    testGrpcLedgerHash()
    {
        testcase("gRPC GetLedger gives each stripped transaction its ID");
        using namespace jtx;

        Env env{*this, testableAmendments()};
        auto const txs = submitThree(env);

        org::xrpl::rpc::v1::GetLedgerRequest request;
        request.mutable_ledger()->set_shortcut(
            org::xrpl::rpc::v1::LedgerSpecifier::SHORTCUT_CLOSED);
        request.set_transactions(true);
        request.set_expand(true);

        resource::Charge loadType = resource::kFeeReferenceRpc;
        resource::Consumer consumer;
        rpc::GRPCContext<org::xrpl::rpc::v1::GetLedgerRequest> context{
            {
                env.journal,
                env.app(),
                loadType,
                env.app().getOPs(),
                env.app().getLedgerMaster(),
                consumer,
                Role::USER,
                {},
                InfoSub::pointer(),
                1,
            },
            request,
        };
        auto const [response, status] = doLedgerGrpc(context);
        BEAST_EXPECTS(status.ok(), status.error_message());

        auto const& list = response.transactions_list().transactions();
        BEAST_EXPECTS(
            static_cast<std::size_t>(list.size()) == txs.size(), std::to_string(list.size()));
        std::size_t matched = 0;
        for (auto const& entry : list)
        {
            if (!BEAST_EXPECT(entry.hash().size() == uint256::kBytes))
                continue;
            auto const hash = uint256::fromVoid(entry.hash().data());
            for (auto const& tx : txs)
            {
                if (tx->getTransactionID() != hash)
                    continue;
                ++matched;
                // The blob leaves out the signing fields, so it does not hash
                // to the ID; the hash field carries it.
                Serializer stripped;
                tx->addWithoutSigningFields(stripped);
                BEAST_EXPECT(
                    entry.transaction_blob() ==
                    std::string(reinterpret_cast<char const*>(stripped.data()), stripped.size()));
            }
        }
        BEAST_EXPECTS(matched == txs.size(), std::to_string(matched));
    }

public:
    void
    run() override
    {
        testStripped();
        testAmendmentOff();
        testGrpcLedgerHash();
    }
};

BEAST_DEFINE_TESTSUITE(WitnessSeparation, app, xrpl);

}  // namespace xrpl::test
