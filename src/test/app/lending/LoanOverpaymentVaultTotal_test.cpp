#include <test/app/lending/LoanFixedPrecisionBase.h>
#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TxFlags.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <utility>

namespace xrpl {

// Overpayment interest is not bounded by a vault's Open limit, so it can take a FixedPrecision IOU
// vault past 2^63 - 1 base units, where a Number mantissa must end in 0 and AssetsAvailable +
// AssetsDeployed is no longer exact. The vault total used to price a withdrawal must then round
// down, so a holder is never paid more than the shares are worth. About 2,100 LoanPay transactions
// per case, so manual. The VaultBalance withdrawal_total tests cover the helper quickly.
class LoanOverpaymentVaultTotal_test : public LoanFixedPrecisionBase
{
    // A portable 128-bit integer: MSVC has no __int128.
    using Int = boost::multiprecision::int128_t;

    static Int
    toInt(Number const& n)
    {
        Int v = n.mantissa();
        for (int e = n.exponent(); e > 0; --e)
            v *= 10;
        for (int e = n.exponent(); e < 0; ++e)
            v /= 10;
        return v;
    }

    static std::string
    str(Int v)
    {
        if (v == 0)
            return "0";
        bool const neg = v < 0;
        if (neg)
            v = -v;
        std::string s;
        while (v > 0)
        {
            s.insert(s.begin(), static_cast<char>('0' + static_cast<int>(v % 10)));
            v /= 10;
        }
        return neg ? "-" + s : s;
    }

    static Int
    pow10(int e)
    {
        Int v = 1;
        for (int i = 0; i < e; ++i)
            v *= 10;
        return v;
    }

    static int
    digits(Int v)
    {
        int d = 0;
        for (; v > 0; v /= 10)
            ++d;
        return d;
    }

    static inline Int const kMaxRep{9'223'372'036'854'775'807LL};

    // The spacing of Numbers around v (Large330): v / step must not exceed 2^63 - 1.
    static Int
    numberStep(Int v)
    {
        Int step = 1;
        while (v / step > kMaxRep)
            step *= 10;
        return step;
    }

    // The withdrawal total before fixLendingProtocolV1_2 at Scale 0: AA + AD rounded down to a
    // Number, minus LU rounded to the nearest Number, ties to even.
    static Int
    nearestNav(Int aa, Int ad, Int lu)
    {
        Int const sum = aa + ad;
        Int const floored = sum - (sum % numberStep(sum));
        Int const d = floored - lu;
        Int const step = numberStep(d);
        Int q = d / step;
        Int const r = d % step;
        if (2 * r > step || (2 * r == step && (q % 2) == 1))
            ++q;
        return q * step;
    }

    // The payout for redeeming holder 0's shares, and the vault figures it was priced from.
    struct Outcome
    {
        Int total = 0;
        Int exactNav = 0;
        Int nearestNav = 0;
        Int shares = 0;
        Int sharesTotal = 0;
        Int paid = 0;
    };

    std::optional<Outcome>
    runScenario(FeatureBitset features)
    {
        using namespace test::jtx;

        Env env{*this, features};
        Number const trustLimit{1, 31};
        Account const holder0{"holder0"};
        Account const holder1{"holder1"};
        Account const borrower{"borrower"};
        auto const accounts = setupIou(
            env, {.ownerOnly = true, .ownerTrust = trustLimit, .depositorFunds = Number{1'000}});
        fundIouHolder(env, holder0, accounts, trustLimit, Number{4'000'000'000'000'000LL});
        fundIouHolder(env, holder1, accounts, trustLimit, Number{4'990'000'000'000'000LL});
        fundIouHolder(env, borrower, accounts, trustLimit, Number{1'000});

        // A closed-ended IOU vault at Scale 0 with 8.99 * 10^15 deposited; the Open limit is
        // 9 * 10^15.
        auto const sub = env.now().time_since_epoch().count() + 60;
        auto const redemption = sub + 946'000'000;
        Vault const vault{env};
        auto [create, vaultKeylet] = vault.create({
            .owner = accounts.owner,
            .asset = accounts.asset,
            .vaultKind = std::to_underlying(VaultKind::ClosedEnded),
            .subscriptionDate = sub,
            .redemptionDate = redemption,
        });
        create[sfScale] = 0;
        env(create);
        env.close();
        env(vault.deposit({
            .depositor = holder0,
            .id = vaultKeylet.key,
            .amount = accounts.asset(Number{4'000'000'000'000'000LL}),
        }));
        env(vault.deposit({
            .depositor = holder1,
            .id = vaultKeylet.key,
            .amount = accounts.asset(Number{4'990'000'000'000'000LL}),
        }));
        env.close();

        // Investment phase. Loan A: 8.9 * 10^15 at 0%, overpayments at 99.999% interest with no
        // fee, and a service fee of 5 * 10^15 so one installment is about half of the largest
        // payment. Loan B: 10,000,000,000,003 at 0%, impaired later. Neither adds yield, so both
        // pass the Open limit. Close after the broker so the loans cannot be ordered before it.
        env.close(Tp{D{1'001}});
        Keylet const broker =
            keylet::loanBroker(accounts.owner.id(), SeqProxy::rawSequence(env.seq(accounts.owner)));
        env(loan_broker::set(accounts.owner, vaultKeylet.key));
        env.close();
        env(loan::set(borrower, broker.key, Number{8'900'000'000'000'000LL}, tfLoanOverpayment),
            loan::kOverpaymentInterestRate(TenthBips32{99'999}),
            loan::kLoanServiceFee(Number{5'000'000'000'000'000LL}),
            loan::kGracePeriod(60),
            loan::kPaymentInterval(60),
            loan::kPaymentTotal(1'000'000),
            Sig(sfCounterpartySignature, accounts.owner),
            Fee(env.current()->fees().base * 2));
        env(loan::set(borrower, broker.key, Number{10'000'000'000'003LL}),
            loan::kGracePeriod(60),
            loan::kPaymentInterval(60),
            loan::kPaymentTotal(30),
            Sig(sfCounterpartySignature, accounts.owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        Keylet const loanA = keylet::loan(broker.key, SeqProxy::rawSequence(1));
        Keylet const loanB = keylet::loan(broker.key, SeqProxy::rawSequence(2));
        if (!BEAST_EXPECT(env.le(loanA) && env.le(loanB)))
            return std::nullopt;

        // Return the proceeds to the issuer so the borrower's balance stays small.
        env(pay(borrower, accounts.issuer, accounts.asset(Number{8'910'000'000'000'003LL})));
        env.close();

        // Each LoanPay of 10^16 - 1 covers one installment; the rest, about 5 * 10^15, is an
        // overpayment of which 99.999% is interest credited to the vault.
        auto const overpay = [&](Number const& amount) {
            env(pay(accounts.issuer, borrower, accounts.asset(amount)));
            env(loan::pay(borrower, loanA.key, accounts.asset(amount), tfLoanOverpayment),
                Fee(env.current()->fees().base * 20));
        };
        Number const payAmount{9'999'999'999'999'999LL};
        for (int step = 0; step < 2'100; ++step)
        {
            overpay(payAmount);
            if (step % 100 == 99)
                env.close();
        }
        env.close();

        // Steer the last digits of AssetsDeployed until the old withdrawal total rounds up.
        Int const loss = 10'000'000'000'003LL;
        auto const roundsUp = [&] {
            auto const v = env.le(vaultKeylet);
            Int const aa = toInt(v->at(sfAssetsAvailable));
            Int const ad = toInt(v->at(sfAssetsDeployed));
            return nearestNav(aa, ad, loss) > aa + ad - loss;
        };
        for (int extra = 1; extra <= 60 && !roundsUp(); ++extra)
        {
            overpay(Number{9'999'999'999'999'999LL - (extra * 7)});
            env.close();
        }
        BEAST_EXPECT(roundsUp());

        // Redemption phase: impair loan B, which is late, then redeem.
        env.close(Tp{D{redemption + 10}});
        env(loan::manage(accounts.owner, loanB.key, tfLoanImpair));
        env.close();

        auto const before = env.le(vaultKeylet);
        if (!BEAST_EXPECT(before))
            return std::nullopt;
        Outcome out;
        Int const aa = toInt(before->at(sfAssetsAvailable));
        Int const ad = toInt(before->at(sfAssetsDeployed));
        Int const lu = toInt(before->at(sfLossUnrealized));
        BEAST_EXPECT(lu == loss);
        out.total = aa + ad;
        out.exactNav = aa + ad - lu;
        out.nearestNav = nearestNav(aa, ad, lu);
        MPTIssue const share{before->at(sfShareMPTID)};
        env.memoize(Account{"vault", before->at(sfAccount)});
        out.sharesTotal =
            toInt(env.balance(holder0, share).value()) + toInt(env.balance(holder1, share).value());

        // The fewest shares above 3,999,999,997,000,000 whose payout from the old total lands on
        // the 16-digit grid above their exact worth.
        auto const gridFor = [&](Int paid) {
            int const d = digits(aa - paid);
            return d > 16 ? pow10(d - 16) : Int{1};
        };
        auto const overpaid = [&](Int shares) {
            Int const p = out.nearestNav * shares / out.sharesTotal;
            return p % gridFor(p) == 0 && p * out.sharesTotal > out.exactNav * shares;
        };
        out.shares = 3'999'999'997'000'000LL;
        while (out.shares < 4'000'000'000'000'000LL && !overpaid(out.shares))
            ++out.shares;
        BEAST_EXPECT(overpaid(out.shares));

        env(Vault::withdraw({
            .depositor = holder0,
            .id = vaultKeylet.key,
            .amount = STAmount{share, Number{static_cast<std::int64_t>(out.shares)}},
        }));
        env.close();
        out.paid = toInt(env.balance(holder0, accounts.asset).value());

        log << "AA+AD=" << str(out.total) << " exactNAV=" << str(out.exactNav)
            << " nearestNAV=" << str(out.nearestNav) << " sharesTotal=" << str(out.sharesTotal)
            << "; redeemed " << str(out.shares) << " shares for " << str(out.paid)
            << ", exact worth floor " << str(out.exactNav * out.shares / out.sharesTotal)
            << std::endl;
        return out;
    }

    // Under fixLendingProtocolV1_2 the payout is never above the shares' exact worth. Without it
    // the payout is unchanged: above the exact worth. The figures are in the log.
    void
    testPayout(FeatureBitset features, bool fixEnabled)
    {
        testcase(
            std::string{"vault total past 2^63, "} + (fixEnabled ? "with" : "without") +
            " fixLendingProtocolV1_2");
        auto const out = runScenario(features);
        if (!out)
            return;
        BEAST_EXPECT(out->total > kMaxRep);
        bool const notAboveWorth = out->paid * out->sharesTotal <= out->exactNav * out->shares;
        BEAST_EXPECT(notAboveWorth == fixEnabled);
    }

public:
    void
    run() override
    {
        auto const all = test::jtx::testableAmendments();
        testPayout(all, true);
        testPayout(fixedPrecisionAsIn350(all), false);
    }
};

BEAST_DEFINE_TESTSUITE_MANUAL(LoanOverpaymentVaultTotal, app, xrpl);

}  // namespace xrpl
