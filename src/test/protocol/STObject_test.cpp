#include <test/jtx/Env.h>
#include <test/jtx/ReorderFields.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SOTemplate.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STVector256.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl {

class STObject_test : public beast::unit_test::Suite
{
public:
    void
    testSerialization()
    {
        testcase("serialization");

        unexpected(sfGeneric.isUseful(), "sfGeneric must not be useful");
        {
            // Try to put sfGeneric in an SOTemplate.
            except<std::runtime_error>(
                [&] { SOTemplate const elements{{sfGeneric, SoeRequired}}; });
        }

        unexpected(sfInvalid.isUseful(), "sfInvalid must not be useful");
        {
            // Test return of sfInvalid.
            auto const testInvalid = [this](SerializedTypeID tid, int fv) {
                SField const& shouldBeInvalid{SField::getField(tid, fv)};
                BEAST_EXPECT(shouldBeInvalid == sfInvalid);
            };
            testInvalid(STI_VL, 255);
            testInvalid(STI_UINT256, 255);
            testInvalid(STI_UINT32, 255);
            testInvalid(STI_VECTOR256, 255);
            testInvalid(STI_OBJECT, 255);
        }
        {
            // Try to put sfInvalid in an SOTemplate.
            except<std::runtime_error>(
                [&] { SOTemplate const elements{{sfInvalid, SoeRequired}}; });
        }
        {
            // Try to put the same SField into an SOTemplate twice.
            except<std::runtime_error>([&] {
                SOTemplate const elements{
                    {sfAccount, SoeRequired},
                    {sfAccount, SoeRequired},
                };
            });
        }

        // Put a variety of SFields of different types in an SOTemplate.
        SField const& sfTestVL = sfMasterSignature;
        SField const& sfTestH256 = sfCheckID;
        SField const& sfTestU32 = sfSettleDelay;
        SField const& sfTestV256 = sfAmendments;
        SField const& sfTestObject = sfMajority;

        SOTemplate const elements{
            {sfFlags, SoeRequired},
            {sfTestVL, SoeRequired},
            {sfTestH256, SoeOptional},
            {sfTestU32, SoeRequired},
            {sfTestV256, SoeOptional},
        };

        STObject object1(elements, sfTestObject);
        STObject const object2(object1);

        unexpected(object1.getSerializer() != object2.getSerializer(), "STObject error 1");

        unexpected(
            object1.isFieldPresent(sfTestH256) || !object1.isFieldPresent(sfTestVL),
            "STObject error");

        object1.makeFieldPresent(sfTestH256);

        unexpected(!object1.isFieldPresent(sfTestH256), "STObject Error 2");

        unexpected(object1.getFieldH256(sfTestH256) != UInt256(), "STObject error 3");

        if (object1.getSerializer() == object2.getSerializer())
        {
            log << "O1: " << object1.getJson(JsonOptions::Values::None) << '\n'
                << "O2: " << object2.getJson(JsonOptions::Values::None) << std::endl;
            fail("STObject error 4");
        }
        else
        {
            pass();
        }

        object1.makeFieldAbsent(sfTestH256);

        unexpected(object1.isFieldPresent(sfTestH256), "STObject error 5");

        unexpected(object1.getFlags() != 0, "STObject error 6");

        unexpected(object1.getSerializer() != object2.getSerializer(), "STObject error 7");

        STObject copy(object1);

        unexpected(object1.isFieldPresent(sfTestH256), "STObject error 8");

        unexpected(copy.isFieldPresent(sfTestH256), "STObject error 9");

        unexpected(object1.getSerializer() != copy.getSerializer(), "STObject error 10");

        copy.setFieldU32(sfTestU32, 1);

        unexpected(object1.getSerializer() == copy.getSerializer(), "STObject error 11");

        for (int i = 0; i < 1000; i++)
        {
            Blob const j(i, 2);

            object1.setFieldVL(sfTestVL, j);

            Serializer s;
            object1.add(s);
            SerialIter it(s.slice());

            STObject const object3(elements, it, sfTestObject);

            unexpected(object1.getFieldVL(sfTestVL) != j, "STObject error");

            unexpected(object3.getFieldVL(sfTestVL) != j, "STObject error");
        }

        {
            std::vector<UInt256> uints;
            uints.reserve(5);
            for (int i = 0; i < uints.capacity(); ++i)
            {
                uints.emplace_back(i);
            }
            object1.setFieldV256(sfTestV256, STVector256(uints));

            Serializer s;
            object1.add(s);
            SerialIter it(s.slice());

            STObject const object3(elements, it, sfTestObject);

            auto const& uints1 = object1.getFieldV256(sfTestV256);
            auto const& uints3 = object3.getFieldV256(sfTestV256);

            BEAST_EXPECT(uints1 == uints3);
        }
    }

    // Exercise field accessors
    void
    testFields()
    {
        testcase("fields");

        auto const& sf1Outer = sfSequence;
        auto const& sf2Outer = sfExpiration;
        auto const& sf3Outer = sfQualityIn;
        auto const& sf4Outer = sfAmount;
        auto const& sf4 = sfSignature;
        auto const& sf5 = sfPublicKey;

        // read free object

        {
            auto const st = [&] {
                STObject s(sfGeneric);
                s.setFieldU32(sf1Outer, 1);
                s.setFieldU32(sf2Outer, 2);
                return s;
            }();

            BEAST_EXPECT(st[sf1Outer] == 1);
            BEAST_EXPECT(st[sf2Outer] == 2);
            except<STObject::FieldErr>([&] { st[sf3Outer]; });
            BEAST_EXPECT(*st[~sf1Outer] == 1);  // NOLINT(bugprone-unchecked-optional-access)
            BEAST_EXPECT(*st[~sf2Outer] == 2);  // NOLINT(bugprone-unchecked-optional-access)
            BEAST_EXPECT(st[~sf3Outer] == std::nullopt);
            BEAST_EXPECT(!!st[~sf1Outer]);
            BEAST_EXPECT(!!st[~sf2Outer]);
            BEAST_EXPECT(!st[~sf3Outer]);
            BEAST_EXPECT(st[sf1Outer] != st[sf2Outer]);
            BEAST_EXPECT(st[~sf1Outer] != st[~sf2Outer]);
        }

        // read templated object
        SOTemplate const sotOuter{
            {sf1Outer, SoeRequired},
            {sf2Outer, SoeOptional},
            {sf3Outer, SoeDefault},
            {sf4Outer, SoeOptional},
            {sf4, SoeOptional},
            {sf5, SoeDefault},
        };

        {
            auto const st = [&] {
                STObject s(sotOuter, sfGeneric);
                s.setFieldU32(sf1Outer, 1);
                s.setFieldU32(sf2Outer, 2);
                return s;
            }();

            BEAST_EXPECT(st[sf1Outer] == 1);
            BEAST_EXPECT(st[sf2Outer] == 2);
            BEAST_EXPECT(st[sf3Outer] == 0);
            BEAST_EXPECT(*st[~sf1Outer] == 1);  // NOLINT(bugprone-unchecked-optional-access)
            BEAST_EXPECT(*st[~sf2Outer] == 2);  // NOLINT(bugprone-unchecked-optional-access)
            BEAST_EXPECT(*st[~sf3Outer] == 0);  // NOLINT(bugprone-unchecked-optional-access)
            BEAST_EXPECT(!!st[~sf1Outer]);
            BEAST_EXPECT(!!st[~sf2Outer]);
            BEAST_EXPECT(!!st[~sf3Outer]);
        }

        // write free object

        {
            STObject st(sfGeneric);
            unexcept([&] { st[sf1Outer]; });
            except([&] { return st[sf1Outer] == 0; });
            BEAST_EXPECT(st[~sf1Outer] == std::nullopt);
            BEAST_EXPECT(st[~sf1Outer] == std::optional<std::uint32_t>{});
            BEAST_EXPECT(st[~sf1Outer] != std::optional<std::uint32_t>(1));
            BEAST_EXPECT(!st[~sf1Outer]);
            st[sf1Outer] = 2;
            BEAST_EXPECT(st[sf1Outer] == 2);
            BEAST_EXPECT(st[~sf1Outer] != std::nullopt);
            BEAST_EXPECT(st[~sf1Outer] == std::optional<std::uint32_t>(2));
            BEAST_EXPECT(!!st[~sf1Outer]);
            st[sf1Outer] = 1;
            BEAST_EXPECT(st[sf1Outer] == 1);
            BEAST_EXPECT(!!st[sf1Outer]);
            BEAST_EXPECT(!!st[~sf1Outer]);
            st[sf1Outer] = 0;
            BEAST_EXPECT(!st[sf1Outer]);
            BEAST_EXPECT(!!st[~sf1Outer]);
            st[~sf1Outer] = std::nullopt;
            BEAST_EXPECT(!st[~sf1Outer]);
            BEAST_EXPECT(st[~sf1Outer] == std::nullopt);
            BEAST_EXPECT(st[~sf1Outer] == std::optional<std::uint32_t>{});
            st[~sf1Outer] = std::nullopt;
            BEAST_EXPECT(!st[~sf1Outer]);
            except([&] { return st[sf1Outer] == 0; });
            except([&] { return *st[~sf1Outer]; });
            st[sf1Outer] = 1;
            BEAST_EXPECT(st[sf1Outer] == 1);
            BEAST_EXPECT(!!st[sf1Outer]);
            BEAST_EXPECT(!!st[~sf1Outer]);
            st[sf1Outer] = 3;
            st[sf2Outer] = st[sf1Outer];
            BEAST_EXPECT(st[sf1Outer] == 3);
            BEAST_EXPECT(st[sf2Outer] == 3);
            BEAST_EXPECT(st[sf2Outer] == st[sf1Outer]);
            st[sf1Outer] = 4;
            st[sf2Outer] = st[sf1Outer];
            BEAST_EXPECT(st[sf1Outer] == 4);
            BEAST_EXPECT(st[sf2Outer] == 4);
            BEAST_EXPECT(st[sf2Outer] == st[sf1Outer]);
            st[sf1Outer] += 1;
            BEAST_EXPECT(st[sf1Outer] == 5);
            st[sf4Outer] = STAmount{1};
            BEAST_EXPECT(st[sf4Outer] == STAmount{1});
            st[sf4Outer] += STAmount{1};
            BEAST_EXPECT(st[sf4Outer] == STAmount{2});
            st[sf1Outer] -= 1;
            BEAST_EXPECT(st[sf1Outer] == 4);
            st[sf4Outer] -= STAmount{1};
            BEAST_EXPECT(st[sf4Outer] == STAmount{1});
        }

        // Write templated object

        {
            STObject st(sotOuter, sfGeneric);
            BEAST_EXPECT(!!st[~sf1Outer]);
            BEAST_EXPECT(st[~sf1Outer] != std::nullopt);
            BEAST_EXPECT(st[sf1Outer] == 0);
            BEAST_EXPECT(*st[~sf1Outer] == 0);
            BEAST_EXPECT(!st[~sf2Outer]);
            BEAST_EXPECT(st[~sf2Outer] == std::nullopt);
            except([&] { return st[sf2Outer] == 0; });
            BEAST_EXPECT(!!st[~sf3Outer]);
            BEAST_EXPECT(st[~sf3Outer] != std::nullopt);
            BEAST_EXPECT(st[sf3Outer] == 0);
            except([&] { st[~sf1Outer] = std::nullopt; });
            st[sf1Outer] = 1;
            BEAST_EXPECT(st[sf1Outer] == 1);
            BEAST_EXPECT(*st[~sf1Outer] == 1);
            BEAST_EXPECT(!!st[~sf1Outer]);
            st[sf1Outer] = 0;
            BEAST_EXPECT(st[sf1Outer] == 0);
            BEAST_EXPECT(*st[~sf1Outer] == 0);
            BEAST_EXPECT(!!st[~sf1Outer]);
            st[sf2Outer] = 2;
            BEAST_EXPECT(st[sf2Outer] == 2);
            BEAST_EXPECT(*st[~sf2Outer] == 2);
            BEAST_EXPECT(!!st[~sf2Outer]);
            st[~sf2Outer] = std::nullopt;
            except([&] { return *st[~sf2Outer]; });
            BEAST_EXPECT(!st[~sf2Outer]);
            st[sf3Outer] = 3;
            BEAST_EXPECT(st[sf3Outer] == 3);
            BEAST_EXPECT(*st[~sf3Outer] == 3);
            BEAST_EXPECT(!!st[~sf3Outer]);
            st[sf3Outer] = 2;
            BEAST_EXPECT(st[sf3Outer] == 2);
            BEAST_EXPECT(*st[~sf3Outer] == 2);
            BEAST_EXPECT(!!st[~sf3Outer]);
            st[sf3Outer] = 0;
            BEAST_EXPECT(st[sf3Outer] == 0);
            BEAST_EXPECT(*st[~sf3Outer] == 0);
            BEAST_EXPECT(!!st[~sf3Outer]);
            except([&] { st[~sf3Outer] = std::nullopt; });
            BEAST_EXPECT(st[sf3Outer] == 0);
            BEAST_EXPECT(*st[~sf3Outer] == 0);
            BEAST_EXPECT(!!st[~sf3Outer]);
            st[sf1Outer] += 1;
            BEAST_EXPECT(st[sf1Outer] == 1);
            st[sf4Outer] = STAmount{1};
            BEAST_EXPECT(st[sf4Outer] == STAmount{1});
            st[sf4Outer] += STAmount{1};
            BEAST_EXPECT(st[sf4Outer] == STAmount{2});
            st[sf1Outer] -= 1;
            BEAST_EXPECT(st[sf1Outer] == 0);
            st[sf4Outer] -= STAmount{1};
            BEAST_EXPECT(st[sf4Outer] == STAmount{1});
        }

        // coercion operator to std::optional

        {
            STObject st(sfGeneric);
            auto const v = ~st[~sf1Outer];
            static_assert(std::is_same_v<std::decay_t<decltype(v)>, std::optional<std::uint32_t>>);
        }

        // UDT scalar fields

        {
            STObject st(sfGeneric);
            st[sfAmount] = STAmount{};
            st[sfAccount] = AccountID{};
            st[sfDigest] = UInt256{};
            [&](STAmount) {}(st[sfAmount]);
            [&](AccountID) {}(st[sfAccount]);
            [&](UInt256) {}(st[sfDigest]);
        }

        // STBlob and slice

        {
            {
                STObject st(sfGeneric);
                Buffer b(1);
                BEAST_EXPECT(!b.empty());
                st[sf4] = std::move(b);
                BEAST_EXPECT(b.empty());  // NOLINT(bugprone-use-after-move)
                BEAST_EXPECT(Slice(st[sf4]).size() == 1);
                st[~sf4] = std::nullopt;
                BEAST_EXPECT(!~st[~sf4]);
                b = Buffer{2};
                st[sf4] = Slice(b);
                BEAST_EXPECT(b.size() == 2);
                BEAST_EXPECT(Slice(st[sf4]).size() == 2);
                st[sf5] = st[sf4];
                BEAST_EXPECT(Slice(st[sf4]).size() == 2);
                BEAST_EXPECT(Slice(st[sf5]).size() == 2);
            }
            {
                STObject st(sotOuter, sfGeneric);
                BEAST_EXPECT(st[sf5] == Slice{});
                BEAST_EXPECT(!!st[~sf5]);
                BEAST_EXPECT(!!~st[~sf5]);
                Buffer b(1);
                st[sf5] = std::move(b);
                BEAST_EXPECT(b.empty());  // NOLINT(bugprone-use-after-move)
                BEAST_EXPECT(Slice(st[sf5]).size() == 1);
                st[~sf4] = std::nullopt;
                BEAST_EXPECT(!~st[~sf4]);
            }
        }

        // UDT blobs

        {
            STObject st(sfGeneric);
            BEAST_EXPECT(!st[~sf5]);
            auto const kp = generateKeyPair(KeyType::Secp256k1, generateSeed("masterpassphrase"));
            st[sf5] = kp.first;
            st[~sf5] = std::nullopt;
        }

        // By reference fields

        {
            auto const& sf = sfIndexes;
            STObject st(sfGeneric);
            std::vector<UInt256> v;
            v.emplace_back(1);
            v.emplace_back(2);
            st[sf] = v;
            st[sf] = std::move(v);
            auto const& cst = st;
            BEAST_EXPECT(cst[sf].size() == 2);
            BEAST_EXPECT(cst[~sf]->size() == 2);  // NOLINT(bugprone-unchecked-optional-access)
            BEAST_EXPECT(cst[sf][0] == 1);
            BEAST_EXPECT(cst[sf][1] == 2);
            static_assert(std::is_same_v<decltype(cst[sfIndexes]), std::vector<UInt256> const&>);
        }

        // Default by reference field

        {
            auto const& sf1 = sfIndexes;
            auto const& sf2 = sfHashes;
            auto const& sf3 = sfAmendments;
            SOTemplate const sot{
                {sf1, SoeRequired},
                {sf2, SoeOptional},
                {sf3, SoeDefault},
            };

            STObject st(sot, sfGeneric);
            auto const& cst(st);
            BEAST_EXPECT(cst[sf1].empty());
            BEAST_EXPECT(!cst[~sf2]);
            BEAST_EXPECT(cst[sf3].empty());
            std::vector<UInt256> v;
            v.emplace_back(1);
            st[sf1] = v;
            BEAST_EXPECT(cst[sf1].size() == 1);
            BEAST_EXPECT(cst[sf1][0] == UInt256{1});
            st[sf2] = v;
            BEAST_EXPECT(cst[sf2].size() == 1);
            BEAST_EXPECT(cst[sf2][0] == UInt256{1});
            st[~sf2] = std::nullopt;
            BEAST_EXPECT(!st[~sf2]);
            st[sf3] = v;
            BEAST_EXPECT(cst[sf3].size() == 1);
            BEAST_EXPECT(cst[sf3][0] == UInt256{1});
            st[sf3] = std::vector<UInt256>{};
            BEAST_EXPECT(cst[sf3].empty());
        }
    }  // namespace xrpl

    void
    testMalformed()
    {
        testcase("Malformed serialized forms");

        try
        {
            std::array<std::uint8_t, 8> const payload{
                {0xe9, 0x12, 0xab, 0xcd, 0x12, 0xfe, 0xdc, 0xe1},
            };
            SerialIter sit{makeSlice(payload)};
            auto const obj = std::make_shared<STArray>(sit, sfMetadata);
            BEAST_EXPECT(!obj);
        }
        catch (std::exception const& e)
        {
            BEAST_EXPECT(strcmp(e.what(), "Duplicate field detected") == 0);
        }

        try
        {
            std::array<std::uint8_t, 4> const payload{{0xe2, 0xe1, 0xe2, 0xe1}};
            SerialIter sit{makeSlice(payload)};
            auto const obj = std::make_shared<STObject>(sit, sfMetadata);
            BEAST_EXPECT(!obj);
        }
        catch (std::exception const& e)
        {
            BEAST_EXPECT(strcmp(e.what(), "Duplicate field detected") == 0);
        }
    }

    void
    testCanonicalOrder()
    {
        testcase("canonical field order");

        // A template with several fields whose canonical serialization order
        // (ascending field code) is well defined.
        auto const& sf1 = sfSequence;
        auto const& sf2 = sfExpiration;
        auto const& sf3 = sfQualityIn;
        SOTemplate const sot{
            {sf1, SoeRequired},
            {sf2, SoeRequired},
            {sf3, SoeRequired},
        };

        // A populated object; add() always emits fields in canonical order.
        STObject obj(sot, sfGeneric);
        obj.setFieldU32(sf1, 1);
        obj.setFieldU32(sf2, 2);
        obj.setFieldU32(sf3, 3);

        Serializer cs;
        obj.add(cs);
        Blob const canonical = cs.peekData();

        // The same fields emitted in reverse (i.e. non-canonical) order.
        Blob const reordered = test::jtx::reverseFieldOrder(obj);

        // Sanity: the two encodings are genuinely different bytes.
        BEAST_EXPECT(canonical != reordered);

        auto const parse = [&sot](Blob const& data, bool requireCanonicalOrder) {
            SerialIter sit(makeSlice(data));
            STObject parsed{sfGeneric};
            parsed.set(sit, 0, requireCanonicalOrder);
            parsed.applyTemplate(sot);
            return parsed;
        };

        // A canonically ordered encoding is accepted whether or not the caller
        // requires canonical order.
        for (bool const requireCanonicalOrder : {false, true})
        {
            STObject const parsed = parse(canonical, requireCanonicalOrder);
            BEAST_EXPECT(parsed.getFieldU32(sf1) == 1);
            BEAST_EXPECT(parsed.getFieldU32(sf2) == 2);
            BEAST_EXPECT(parsed.getFieldU32(sf3) == 3);
        }

        // A non-canonical encoding is accepted when canonical order is not
        // required (the default, permissive behavior).
        {
            STObject const parsed = parse(reordered, false);
            BEAST_EXPECT(parsed.getFieldU32(sf1) == 1);
            BEAST_EXPECT(parsed.getFieldU32(sf2) == 2);
            BEAST_EXPECT(parsed.getFieldU32(sf3) == 3);
        }

        // The same non-canonical encoding is rejected when canonical order is
        // required.
        {
            bool threw = false;
            try
            {
                parse(reordered, true);
            }
            catch (std::runtime_error const& e)
            {
                threw = true;
                BEAST_EXPECT(strcmp(e.what(), "Fields in object are not in canonical order") == 0);
            }
            BEAST_EXPECT(threw);
        }

        // Nested objects and arrays keep their end markers when reordered, so
        // a scalar written after them stays outside them. In reverse order
        // sfSequence comes after the array and the object.
        {
            STObject memo{sfMemo};
            memo.setFieldVL(sfMemoData, Blob{1, 2, 3});
            STArray memos{sfMemos};
            memos.push_back(memo);

            STObject nested{sfGeneric};
            nested.setFieldU32(sfSequence, 7);
            nested.setFieldObject(sfMemo, memo);
            nested.setFieldArray(sfMemos, memos);

            Blob const nestedReordered = test::jtx::reverseFieldOrder(nested);
            SerialIter sit(makeSlice(nestedReordered));
            STObject const parsed{sit, sfGeneric};
            BEAST_EXPECT(sit.empty());
            BEAST_EXPECT(parsed.getCount() == 3);
            BEAST_EXPECT(parsed.getFieldU32(sfSequence) == 7);
            BEAST_EXPECT(parsed.getFieldObject(sfMemo).getFieldVL(sfMemoData) == Blob({1, 2, 3}));
            BEAST_EXPECT(parsed.getFieldArray(sfMemos).size() == 1);
        }
    }

    void
    run() override
    {
        // Instantiate a jtx::Env so debugLog writes are exercised.
        test::jtx::Env const env(*this);

        testFields();
        testSerialization();
        testMalformed();
        testCanonicalOrder();
    }
};

BEAST_DEFINE_TESTSUITE(STObject, protocol, xrpl);

}  // namespace xrpl
