#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/crypto/MLKEM.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::test {

class KEMKeySet_test : public beast::unit_test::Suite
{
    /**
     * A KEMKeySet from `account`; with no key, it deletes the account's entry.
     */
    static json::Value
    kemKeySet(jtx::Account const& account, std::optional<Slice> key)
    {
        json::Value jv;
        jv[jss::TransactionType] = jss::KEMKeySet;
        jv[jss::Account] = account.human();
        if (key)
            jv[sfKEMPublicKey.jsonName] = strHex(*key);
        return jv;
    }

    static Buffer
    newKey()
    {
        return MLKEMKeyPair::generate(MLKEMVariant::MLKEM1024).encapsulationKey();
    }

    void
    testDisabled()
    {
        testcase("Disabled without QuantumKEM");
        using namespace jtx;

        Env env{*this, testableAmendments() - featureQuantumKEM};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = newKey();
        env(kemKeySet(alice, Slice{key}), Ter(temDISABLED));
        env(kemKeySet(alice, std::nullopt), Ter(temDISABLED));
        env.close();
        BEAST_EXPECT(!env.le(keylet::kemPublicKey(alice.id())));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));
    }

    void
    testSetReplaceDelete()
    {
        testcase("Set, replace and delete");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const first = newKey();
        env(kemKeySet(alice, Slice{first}));
        env.close();
        auto sle = env.le(keylet::kemPublicKey(alice.id()));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(sfKEMPublicKey) == Slice{first});
        BEAST_EXPECT(sle->at(sfAccount) == alice.id());
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));

        // A second set replaces the key and takes no second reserve.
        auto const second = newKey();
        env(kemKeySet(alice, Slice{second}));
        env.close();
        sle = env.le(keylet::kemPublicKey(alice.id()));
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(sfKEMPublicKey) == Slice{second});
        BEAST_EXPECTS(env.ownerCount(alice) == 1, std::to_string(env.ownerCount(alice)));

        env(kemKeySet(alice, std::nullopt));
        env.close();
        BEAST_EXPECT(!env.le(keylet::kemPublicKey(alice.id())));
        BEAST_EXPECTS(env.ownerCount(alice) == 0, std::to_string(env.ownerCount(alice)));

        env(kemKeySet(alice, std::nullopt), Ter(tecNO_ENTRY));
        env.close();
    }

    void
    testMalformed()
    {
        testcase("Malformed keys");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const key = newKey();
        env(kemKeySet(alice, Slice{key.data(), 1'567}), Ter(temMALFORMED));
        env(kemKeySet(alice, Slice{}), Ter(temMALFORMED));
        // 1,568 bytes of 0xFF: the right size, but every coefficient is above the
        // modulus, so the FIPS 203 import check refuses it.
        std::vector<std::uint8_t> const refused(1'568, 0xFF);
        env(kemKeySet(alice, makeSlice(refused)), Ter(temMALFORMED));
        env.close();
        BEAST_EXPECT(!env.le(keylet::kemPublicKey(alice.id())));
    }

    void
    testReserve()
    {
        testcase("Owner reserve");
        using namespace jtx;

        Env env{*this};
        Account const carol{"carol"};
        auto const fees = env.current()->fees();
        // After the fee, carol holds the account reserve and nothing for an owned entry.
        env.fund(drops(fees.accountReserve(0, 1) + fees.base), noripple(carol));
        env.close();

        auto const key = newKey();
        env(kemKeySet(carol, Slice{key}), Ter(tecINSUFFICIENT_RESERVE));
        env.close();
        BEAST_EXPECT(!env.le(keylet::kemPublicKey(carol.id())));
        BEAST_EXPECTS(env.ownerCount(carol) == 0, std::to_string(env.ownerCount(carol)));

        env(pay(env.master, carol, drops(fees.increment + fees.base)));
        env.close();
        env(kemKeySet(carol, Slice{key}));
        env.close();
        BEAST_EXPECT(env.le(keylet::kemPublicKey(carol.id())));
        BEAST_EXPECTS(env.ownerCount(carol) == 1, std::to_string(env.ownerCount(carol)));
    }

    void
    testAccountDelete()
    {
        testcase("AccountDelete removes the entry");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const key = newKey();
        env(kemKeySet(alice, Slice{key}));
        env.close();

        incLgrSeqForAccDel(env, alice);
        env(acctdelete(alice, bob), Fee{drops(env.current()->fees().increment)});
        env.close();

        BEAST_EXPECT(!env.le(keylet::account(alice.id())));
        BEAST_EXPECT(!env.le(keylet::kemPublicKey(alice.id())));
    }

    void
    testRPC()
    {
        testcase("ledger_entry and account_objects");
        using namespace jtx;

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        auto const key = newKey();
        env(kemKeySet(alice, Slice{key}));
        env.close();

        {
            json::Value params;
            params[jss::kem_public_key] = alice.human();
            params[jss::ledger_index] = jss::validated;
            auto const result =
                env.rpc("json", "ledger_entry", json::to_string(params))[jss::result];
            BEAST_EXPECTS(
                result[jss::node][sfKEMPublicKey.jsonName] == strHex(key), result.toStyledString());
            BEAST_EXPECTS(
                result[jss::node][sfAccount.jsonName] == alice.human(), result.toStyledString());
        }
        {
            json::Value params;
            params[jss::kem_public_key] = bob.human();
            params[jss::ledger_index] = jss::validated;
            auto const result =
                env.rpc("json", "ledger_entry", json::to_string(params))[jss::result];
            BEAST_EXPECTS(result[jss::error] == "entryNotFound", result.toStyledString());
        }
        {
            json::Value params;
            params[jss::account] = alice.human();
            params[jss::type] = jss::kem_public_key;
            auto const result =
                env.rpc("json", "account_objects", json::to_string(params))[jss::result];
            auto const& objects = result[jss::account_objects];
            BEAST_EXPECTS(objects.size() == 1, result.toStyledString());
            BEAST_EXPECTS(
                objects[0u][sfLedgerEntryType.jsonName] == jss::KEMPublicKey,
                result.toStyledString());
        }
    }

    /**
     * A Payment from alice with one memo: MemoType "ml-kem-1024/aes-256-gcm" (23 bytes) and
     * MemoData of `dataBytes` bytes. The serialized Memos array is dataBytes + 30 bytes:
     * the Memo header (1), MemoType's header and length (2) and its 23 bytes, MemoData's
     * header and 2-byte length (3), and the object end (1).
     */
    static json::Value
    paymentWithMemo(jtx::Account const& alice, jtx::Account const& bob, std::size_t dataBytes)
    {
        json::Value jv = jtx::pay(alice, bob, jtx::XRP(1));
        json::Value memo;
        memo[sfMemo.jsonName][sfMemoType.jsonName] = strHex(std::string{"ml-kem-1024/aes-256-gcm"});
        memo[sfMemo.jsonName][sfMemoData.jsonName] = strHex(std::string(dataBytes, 'A'));
        jv[sfMemos.jsonName].append(memo);
        return jv;
    }

    void
    testMemoLimit()
    {
        using namespace jtx;
        Account const alice{"alice"};
        Account const bob{"bob"};

        // Decision 11's memo: ciphertext 1,568, nonce 12, tag 16 and 2,048 bytes of text.
        std::size_t const encryptedMemo = 1'568 + 12 + 16 + 2'048;

        for (bool const withKEM : {true, false})
        {
            testcase << "Memo limit " << (withKEM ? "with" : "without") << " QuantumKEM";
            Env env{
                *this, withKEM ? testableAmendments() : testableAmendments() - featureQuantumKEM};
            env.fund(XRP(10'000), alice, bob);
            env.close();
            auto const rules = env.current()->rules();

            auto const check = [&](std::size_t dataBytes) {
                auto const jt = env.jt(paymentWithMemo(alice, bob, dataBytes));
                std::string reason;
                return passesLocalChecks(*jt.stx, reason, rules);
            };

            // Memos arrays of 1,024, 1,025, 3,674, 4,096 and 4,097 bytes.
            BEAST_EXPECT(check(1'024 - 30));
            BEAST_EXPECT(check(1'025 - 30) == withKEM);
            BEAST_EXPECT(check(encryptedMemo) == withKEM);
            BEAST_EXPECT(check(4'096 - 30) == withKEM);
            BEAST_EXPECT(!check(4'097 - 30));

            if (withKEM)
            {
                env(paymentWithMemo(alice, bob, encryptedMemo));
                env.close();
                BEAST_EXPECTS(env.balance(bob) == XRP(10'001), env.balance(bob).value().getText());
            }
        }
    }

public:
    void
    run() override
    {
        testDisabled();
        testSetReplaceDelete();
        testMalformed();
        testReserve();
        testAccountDelete();
        testRPC();
        testMemoLimit();
    }
};

BEAST_DEFINE_TESTSUITE(KEMKeySet, app, xrpl);

}  // namespace xrpl::test
