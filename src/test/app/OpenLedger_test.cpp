#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/noop.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/main/Application.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/ApplyView.h>

#include <string>

namespace xrpl::test {

class OpenLedger_test : public beast::unit_test::Suite
{
    void
    testRetriesFirst()
    {
        testcase("Accept applies the retries first");
        using namespace jtx;

        Env env{*this};
        Account const bob{"bob"};
        env.fund(XRP(10'000), bob);
        env.close();

        // A valid transaction that the open ledger has not seen.
        auto const tx = env.jt(noop(bob)).stx;
        auto const txID = tx->getTransactionID();
        BEAST_EXPECT(!env.current()->txExists(txID));

        OrderedTxs retries{uint256{}};
        retries.insert(tx);
        BEAST_EXPECTS(retries.size() == 1, std::to_string(retries.size()));

        auto const closed = env.app().getLedgerMaster().getClosedLedger();
        if (!BEAST_EXPECT(closed))
            return;
        env.app().getOpenLedger().accept(
            env.app(),
            env.current()->rules(),
            closed,
            OrderedTxs{uint256{}},
            true,
            retries,
            TapNone,
            "test");

        // The retry is in the new open ledger, and is no longer a retry.
        BEAST_EXPECT(env.current()->txExists(txID));
        BEAST_EXPECTS(retries.empty(), std::to_string(retries.size()));
    }

public:
    void
    run() override
    {
        testRetriesFirst();
    }
};

BEAST_DEFINE_TESTSUITE(OpenLedger, app, xrpl);

}  // namespace xrpl::test
