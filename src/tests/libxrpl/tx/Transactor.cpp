#include <xrpl/tx/Transactor.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>

#include <gtest/gtest.h>
#include <helpers/Account.h>
#include <helpers/TxTest.h>

#include <utility>

namespace xrpl::test {

TEST(TransactorTest, check_sign_refuses_single_key_of_no_algorithm)
{
    TxTest env;
    Account const alice("alice");
    env.createAccount(alice, XRP(10'000));
    env.close();

    STObject obj = *transactions::AccountSetBuilder{alice}
                        .setSequence(env.getAccountRoot(alice.id()).getSequence())
                        .setFee(XRPAmount{10})
                        .build(alice.pk(), alice.sk())
                        .getSTTx();
    // The key has the size of a key, with a first byte that no algorithm has.
    obj.setFieldVL(sfSigningPubKey, Blob(33, 0x09));

    STTx const tx{std::move(obj)};

    // A submitted transaction with such a key ends in preflight, so the
    // authorization check is called directly.
    PreclaimContext const ctx{
        env.getServiceRegistry(),
        env.getOpenLedger(),
        tesSUCCESS,
        tx,
        TapNone,
        env.getServiceRegistry().getJournal("Transactor")};
    EXPECT_EQ(Transactor::checkSign(ctx), tefBAD_AUTH);
}

}  // namespace xrpl::test
