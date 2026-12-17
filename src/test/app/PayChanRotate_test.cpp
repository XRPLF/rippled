#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>
#include <test/jtx/batch.h>
#include <test/jtx/delegate.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
#include <test/jtx/paychan.h>
#include <test/jtx/regkey.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/jtx/txflags.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

namespace xrpl::test {
using namespace jtx::paychan;

class PayChanRotate_test : public beast::unit_test::Suite
{
    using Keys = std::pair<PublicKey, SecretKey>;

    static Keys
    channelKeys(KeyType type, std::string const& passphrase)
    {
        return generateKeyPair(type, generateSeed(passphrase));
    }

    // The destination sends a claim for `amount` that `keys` signed.
    static void
    claimBy(
        jtx::Env& env,
        jtx::Account const& dst,
        uint256 const& chan,
        Keys const& keys,
        STAmount const& amount,
        TER const& expected = tesSUCCESS)
    {
        auto const sig = signClaimAuth(keys.first, keys.second, chan, amount);
        env(claim(dst, chan, amount, amount, Slice(sig), keys.first), jtx::Ter(expected));
    }

    static std::uint32_t
    parentCloseTime(jtx::Env& env)
    {
        return env.current()->header().parentCloseTime.time_since_epoch().count();
    }

    // Close one ledger so that the parent close time of the open ledger is `time`, which must be a
    // multiple of the close time resolution. Env::close adds the resolution less one second to
    // the time that it gets, and the ledger rounds the sum to the nearest multiple.
    static void
    closeAt(jtx::Env& env, std::uint32_t time)
    {
        env.close(
            NetClock::time_point{NetClock::duration{time}} -
            env.closed()->header().closeTimeResolution);
    }

    void
    testDisabled(FeatureBitset features)
    {
        testcase("Disabled without the amendment");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features - featurePaymentChannelRotate};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
        env.close();

        auto const newKeys = channelKeys(KeyType::Ed25519, "new channel key");
        env(rotate(alice, chan, newKeys.first), Ter(temDISABLED));
        env.close();

        auto const sle = env.le(Keylet(ltPAYCHAN, chan));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT((*sle)[sfPublicKey] == alice.pk().slice());
        BEAST_EXPECT(!sle->isFieldPresent(sfPreviousPublicKey));
        BEAST_EXPECT(!sle->isFieldPresent(sfPreviousKeyExpiration));
    }

    void
    testRotate(FeatureBitset features, KeyType type)
    {
        testcase << "Rotate to a key of type " << to_string(type);
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
        env.close();

        auto const newKeys = channelKeys(type, "new channel key");
        auto const owners = env.ownerCount(alice);
        auto const moveTime = parentCloseTime(env);
        env(rotate(alice, chan, newKeys.first));

        auto const sle = env.le(Keylet(ltPAYCHAN, chan));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT((*sle)[sfPublicKey] == newKeys.first.slice());
        BEAST_EXPECT((*sle)[sfPreviousPublicKey] == alice.pk().slice());
        BEAST_EXPECTS(
            (*sle)[sfPreviousKeyExpiration] == moveTime + 100,
            std::to_string((*sle)[sfPreviousKeyExpiration]));
        BEAST_EXPECT(channelAmount(*env.current(), chan) == XRP(1'000));
        BEAST_EXPECT(channelBalance(*env.current(), chan) == XRP(0));
        BEAST_EXPECTS(env.ownerCount(alice) == owners, std::to_string(env.ownerCount(alice)));

        auto const preBob = env.balance(bob);
        claimBy(env, bob, chan, newKeys, XRP(100));
        env.require(Balance(bob, preBob + XRP(100) - env.current()->fees().base));
        BEAST_EXPECT(channelBalance(*env.current(), chan) == XRP(100));
        BEAST_EXPECT(channelExists(*env.current(), chan));
    }

    void
    testOldClaimDuringPeriod(FeatureBitset features)
    {
        testcase("A claim by the previous key is paid in the period");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
        env.close();

        auto const newKeys = channelKeys(KeyType::MLDSA65, "new channel key");
        env(rotate(alice, chan, newKeys.first));
        env.close();

        auto const preBob = env.balance(bob);
        claimBy(env, bob, chan, {alice.pk(), alice.sk()}, XRP(100));
        env.require(Balance(bob, preBob + XRP(100) - env.current()->fees().base));

        // The source needs no signature, as before the change of key.
        env(claim(alice, chan, XRP(200), XRP(200)));
        BEAST_EXPECT(channelBalance(*env.current(), chan) == XRP(200));
        env.require(Balance(bob, preBob + XRP(200) - env.current()->fees().base));
    }

    void
    testOldClaimAfterPeriod(FeatureBitset features)
    {
        testcase("A claim by the previous key is refused after the period");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        // A ledger closes at a multiple of its close time resolution, which is 30, 20 or 10
        // seconds here. The SettleDelay puts sfPreviousKeyExpiration on a multiple of 60 seconds,
        // so that a ledger can close at that exact time.
        auto const moveTime = parentCloseTime(env);
        std::uint32_t const settleDelay = 120 - (moveTime % 60);
        auto const expiration = moveTime + settleDelay;
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), std::chrono::seconds{settleDelay}, alice.pk()));

        Keys const oldKeys{alice.pk(), alice.sk()};
        auto const newKeys = channelKeys(KeyType::MLDSA65, "new channel key");
        env(rotate(alice, chan, newKeys.first));
        {
            auto const sle = env.le(Keylet(ltPAYCHAN, chan));
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECTS(
                (*sle)[sfPreviousKeyExpiration] == expiration,
                std::to_string((*sle)[sfPreviousKeyExpiration]));
        }

        // Before sfPreviousKeyExpiration the previous key is paid.
        claimBy(env, bob, chan, oldKeys, XRP(100));
        BEAST_EXPECT(channelBalance(*env.current(), chan) == XRP(100));

        // At a parent close time equal to sfPreviousKeyExpiration the previous key is paid with
        // fixCleanup3_2_0, and refused without it: isChannelExpired has the two forms.
        bool const withFix = features[fixCleanup3_2_0];
        TER const refused = withFix ? TER{tecNO_PERMISSION} : TER{temBAD_SIGNER};
        closeAt(env, expiration);
        BEAST_EXPECTS(parentCloseTime(env) == expiration, std::to_string(parentCloseTime(env)));
        claimBy(env, bob, chan, oldKeys, XRP(150), withFix ? TER{tesSUCCESS} : refused);
        auto const paid = withFix ? XRP(150) : XRP(100);
        BEAST_EXPECT(channelBalance(*env.current(), chan) == paid);

        // At the next close time it is refused.
        env.close();
        BEAST_EXPECT(parentCloseTime(env) > expiration);
        auto const preBob = env.balance(bob);
        claimBy(env, bob, chan, oldKeys, XRP(200), refused);
        BEAST_EXPECT(channelBalance(*env.current(), chan) == paid);
        // A tec result takes the fee. A tem result takes nothing.
        env.require(Balance(bob, withFix ? preBob - env.current()->fees().base : preBob));

        claimBy(env, bob, chan, newKeys, XRP(200));
        BEAST_EXPECT(channelBalance(*env.current(), chan) == XRP(200));
        BEAST_EXPECT(channelAmount(*env.current(), chan) == XRP(1'000));
        BEAST_EXPECT(channelExists(*env.current(), chan));
    }

    void
    testRefused(FeatureBitset features)
    {
        testcase("Refused");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol"};
        auto const newKeys = channelKeys(KeyType::MLDSA65, "new channel key");

        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, carol);
            auto const chan = channel(alice, bob, env.seq(alice));
            env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
            env.close();

            env(rotate(alice, uint256{}, newKeys.first), Ter(temMALFORMED));

            // Each UOV key form, and bytes that are no key.
            Blob const seed(pq::kSeedBytes, 0x5A);
            auto const keyForm = jtx::uovKeyForm(makeSlice(seed));
            auto const badKeys = {
                pq::makeReference(pq::calcAccountID(makeSlice(keyForm))),
                pq::makeValidatorReference(makeSlice(keyForm)),
                keyForm,
                Blob(33, 0x00),
            };
            auto jv = rotate(alice, chan, newKeys.first);
            for (auto const& bad : badKeys)
            {
                jv[sfPublicKey.jsonName] = strHex(bad);
                env(jv, Ter(temMALFORMED));
            }

            // The channel does not exist.
            env(rotate(alice, channel(alice, bob, env.seq(alice)), newKeys.first),
                Ter(tecNO_ENTRY));

            // Only the source changes the key.
            env(rotate(bob, chan, newKeys.first), Ter(tecNO_PERMISSION));
            env(rotate(carol, chan, newKeys.first), Ter(tecNO_PERMISSION));

            // A type that is not delegable.
            env(rotate(alice, chan, newKeys.first), delegate::As(carol), Ter(temINVALID));

            env(rotate(alice, chan, alice.pk()), Ter(tecDUPLICATE));

            auto const sle = env.le(Keylet(ltPAYCHAN, chan));
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECT((*sle)[sfPublicKey] == alice.pk().slice());
            BEAST_EXPECT(!sle->isFieldPresent(sfPreviousPublicKey));

            // A second change in the period of the first.
            env(rotate(alice, chan, newKeys.first));
            env.close();
            auto const otherKeys = channelKeys(KeyType::Falcon, "other channel key");
            env(rotate(alice, chan, otherKeys.first), Ter(tecTOO_SOON));
            auto const after = env.le(Keylet(ltPAYCHAN, chan));
            if (!BEAST_EXPECT(after))
                return;
            BEAST_EXPECT((*after)[sfPublicKey] == newKeys.first.slice());
            BEAST_EXPECT((*after)[sfPreviousPublicKey] == alice.pk().slice());
        }

        {
            // The key type of the new key is not enabled.
            Env env{*this, features - featureQuantumMLDSA65};
            env.fund(XRP(10'000), alice, bob);
            auto const chan = channel(alice, bob, env.seq(alice));
            env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
            env.close();
            env(rotate(alice, chan, newKeys.first), Ter(temMALFORMED));
        }
    }

    void
    testSecondRotate(FeatureBitset features)
    {
        testcase("A second change after the period");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
        env.close();

        Keys const firstKeys{alice.pk(), alice.sk()};
        auto const secondKeys = channelKeys(KeyType::MLDSA65, "second channel key");
        auto const thirdKeys = channelKeys(KeyType::Falcon, "third channel key");

        auto const expiration = parentCloseTime(env) + 100;
        env(rotate(alice, chan, secondKeys.first));
        env.close(NetClock::time_point{NetClock::duration{expiration}});
        env.close();

        env(rotate(alice, chan, thirdKeys.first));
        auto const sle = env.le(Keylet(ltPAYCHAN, chan));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT((*sle)[sfPublicKey] == thirdKeys.first.slice());
        BEAST_EXPECT((*sle)[sfPreviousPublicKey] == secondKeys.first.slice());

        claimBy(env, bob, chan, firstKeys, XRP(100), tecNO_PERMISSION);
        claimBy(env, bob, chan, secondKeys, XRP(100));
        claimBy(env, bob, chan, thirdKeys, XRP(200));
        BEAST_EXPECT(channelBalance(*env.current(), chan) == XRP(200));
    }

    void
    testExpired(FeatureBitset features)
    {
        testcase("An expired channel closes");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Account const alice{"alice"};
        Account const bob{"bob"};
        auto const newKeys = channelKeys(KeyType::MLDSA65, "new channel key");

        {
            // Past sfCancelAfter.
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob);
            NetClock::time_point const cancelAfter =
                env.current()->header().parentCloseTime + 3600s;
            auto const chan = channel(alice, bob, env.seq(alice));
            env(create(alice, bob, XRP(1'000), 100s, alice.pk(), cancelAfter));
            env.close(cancelAfter);
            env.close();

            auto const preAlice = env.balance(alice);
            env(rotate(alice, chan, newKeys.first));
            BEAST_EXPECT(!channelExists(*env.current(), chan));
            env.require(Balance(alice, preAlice + XRP(1'000) - env.current()->fees().base));
        }

        {
            // Past the sfExpiration that the source's tfClose set.
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob);
            auto const chan = channel(alice, bob, env.seq(alice));
            env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
            env.close();

            auto const expiration = parentCloseTime(env) + 100;
            env(claim(alice, chan), Txflags(tfClose));
            BEAST_EXPECT(channelExists(*env.current(), chan));
            env.close(NetClock::time_point{NetClock::duration{expiration}});
            env.close();

            auto const preAlice = env.balance(alice);
            env(rotate(alice, chan, newKeys.first));
            BEAST_EXPECT(!channelExists(*env.current(), chan));
            env.require(Balance(alice, preAlice + XRP(1'000) - env.current()->fees().base));
        }
    }

    void
    testAccountAuthority(FeatureBitset features)
    {
        testcase("The source account's current authority signs");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol"};
        env.fund(XRP(10'000), alice, bob);
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
        env.close();

        env(regkey(alice, carol));
        env(fset(alice, asfDisableMaster), Sig(alice));
        env.close();

        auto const newKeys = channelKeys(KeyType::MLDSA65, "new channel key");
        env(rotate(alice, chan, newKeys.first), Sig(alice), Ter(tefMASTER_DISABLED));
        env(rotate(alice, chan, newKeys.first), Sig(carol));

        auto const sle = env.le(Keylet(ltPAYCHAN, chan));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT((*sle)[sfPublicKey] == newKeys.first.slice());
    }

    void
    testBatch(FeatureBitset features)
    {
        testcase("Batch inner transaction");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
        env.close();

        auto const newKeys = channelKeys(KeyType::MLDSA65, "new channel key");
        auto const preBob = env.balance(bob);
        auto const seq = env.seq(alice);
        auto const batchFee = batch::calcBatchFee(env, 0, 2);
        env(batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(rotate(alice, chan, newKeys.first), seq + 1),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 2));
        env.close();

        auto const sle = env.le(Keylet(ltPAYCHAN, chan));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT((*sle)[sfPublicKey] == newKeys.first.slice());
        BEAST_EXPECT((*sle)[sfPreviousPublicKey] == alice.pk().slice());
        env.require(Balance(bob, preBob + XRP(1)));
    }

    void
    testOrderInOneLedger(FeatureBitset features)
    {
        testcase("Claims and the change of key in one ledger");
        using namespace jtx;
        using namespace std::literals::chrono_literals;

        Env env{*this, features};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        auto const chan = channel(alice, bob, env.seq(alice));
        env(create(alice, bob, XRP(1'000), 100s, alice.pk()));
        env.close();

        Keys const oldKeys{alice.pk(), alice.sk()};
        auto const newKeys = channelKeys(KeyType::MLDSA65, "new channel key");
        auto const preBob = env.balance(bob);
        auto const fee = env.current()->fees().base;

        claimBy(env, bob, chan, oldKeys, XRP(100));
        env(rotate(alice, chan, newKeys.first));
        claimBy(env, bob, chan, oldKeys, XRP(200));
        claimBy(env, bob, chan, newKeys, XRP(300));
        // A claim that was paid pays nothing more.
        claimBy(env, bob, chan, oldKeys, XRP(200), tecUNFUNDED_PAYMENT);
        env.close();

        BEAST_EXPECT(channelBalance(*env.current(), chan) == XRP(300));
        env.require(Balance(bob, preBob + XRP(300) - fee - fee - fee - fee));
    }

public:
    void
    run() override
    {
        using namespace jtx;
        auto const all = testableAmendments();
        testDisabled(all);
        testRotate(all, KeyType::MLDSA65);
        testRotate(all, KeyType::Falcon);
        testOldClaimDuringPeriod(all);
        testOldClaimAfterPeriod(all);
        testOldClaimAfterPeriod(all - fixCleanup3_2_0);
        testRefused(all);
        testSecondRotate(all);
        testExpired(all);
        testAccountAuthority(all);
        testBatch(all);
        testOrderInOneLedger(all);
    }
};

BEAST_DEFINE_TESTSUITE(PayChanRotate, app, xrpl);

}  // namespace xrpl::test
