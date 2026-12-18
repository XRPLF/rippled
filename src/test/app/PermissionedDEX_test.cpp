#include <test/jtx/AMM.h>
#include <test/jtx/AMMTest.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>
#include <test/jtx/credentials.h>
#include <test/jtx/domain.h>
#include <test/jtx/fee.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/ledgerStateFix.h>
#include <test/jtx/offer.h>
#include <test/jtx/owners.h>  // IWYU pragma: keep
#include <test/jtx/paths.h>
#include <test/jtx/pay.h>
#include <test/jtx/permissioned_dex.h>
#include <test/jtx/permissioned_domains.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/jss.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

using namespace jtx;

class PermissionedDEX_test : public beast::unit_test::Suite
{
    [[nodiscard]] static bool
    offerExists(Env const& env, Account const& account, std::uint32_t offerSeq)
    {
        return static_cast<bool>(
            env.le(keylet::offer(account.id(), SeqProxy::rawSequence(offerSeq))));
    }

    [[nodiscard]] static bool
    checkOffer(
        Env const& env,
        Account const& account,
        std::uint32_t offerSeq,
        STAmount const& takerPays,
        STAmount const& takerGets,
        uint32_t const flags = 0,
        bool const domainOffer = false)
    {
        auto const offerInDir = [&](UInt256 const& directory,
                                    uint64_t const pageIndex,
                                    std::optional<UInt256> domain = std::nullopt) -> bool {
            auto const page = env.le(keylet::page(directory, pageIndex));
            if (!page)
                return false;

            if (domain != (*page)[~sfDomainID])
                return false;

            auto const& indexes = page->getFieldV256(sfIndexes);
            return std::ranges::any_of(indexes, [&](auto const& index) {
                return index == keylet::offer(account, SeqProxy::rawSequence(offerSeq)).key;
            });
        };

        auto const sle = env.le(keylet::offer(account.id(), SeqProxy::rawSequence(offerSeq)));
        if (!sle)
            return false;
        if (sle->getFieldAmount(sfTakerGets) != takerGets)
            return false;
        if (sle->getFieldAmount(sfTakerPays) != takerPays)
            return false;
        if (sle->getFlags() != flags)
            return false;
        if (domainOffer && !sle->isFieldPresent(sfDomainID))
            return false;
        if (!domainOffer && sle->isFieldPresent(sfDomainID))
            return false;
        if (!offerInDir(
                sle->getFieldH256(sfBookDirectory),
                sle->getFieldU64(sfBookNode),
                (*sle)[~sfDomainID]))
            return false;

        if (sle->isFlag(lsfHybrid))
        {
            if (!sle->isFieldPresent(sfDomainID))
                return false;
            if (!sle->isFieldPresent(sfAdditionalBooks))
                return false;
            if (sle->getFieldArray(sfAdditionalBooks).size() != 1)
                return false;

            auto const& additionalBookDirs = sle->getFieldArray(sfAdditionalBooks);

            for (auto const& bookDir : additionalBookDirs)
            {
                auto const& dirIndex = bookDir.getFieldH256(sfBookDirectory);
                auto const& dirNode = bookDir.getFieldU64(sfBookNode);

                // the directory is for the open order book, so the dir
                // doesn't have domainID
                if (!offerInDir(dirIndex, dirNode, std::nullopt))
                    return false;
            }
        }
        else
        {
            if (sle->isFieldPresent(sfAdditionalBooks))
                return false;
        }

        return true;
    }

    static UInt256
    getBookDirKey(Book const& book, STAmount const& takerPays, STAmount const& takerGets)
    {
        return keylet::quality(keylet::book(book), getRate(takerGets, takerPays)).key;
    }

    static std::optional<UInt256>
    getDefaultOfferDirKey(Env const& env, Account const& account, std::uint32_t offerSeq)
    {
        if (auto const sle = env.le(keylet::offer(account.id(), SeqProxy::rawSequence(offerSeq))))
            return Keylet(ltDIR_NODE, (*sle)[sfBookDirectory]).key;

        return {};
    }

    [[nodiscard]] static bool
    checkDirectorySize(Env const& env, UInt256 directory, std::uint32_t dirSize)
    {
        std::optional<std::uint64_t> pageIndex{0};
        std::uint32_t dirCnt = 0;

        do
        {
            auto const page = env.le(
                keylet::page(directory, *pageIndex));  // NOLINT(bugprone-unchecked-optional-access)
            if (!page)
                break;

            pageIndex = (*page)[~sfIndexNext];
            dirCnt += (*page)[sfIndexes].size();

        } while (pageIndex.value_or(0) != 0u);

        return dirCnt == dirSize;
    }

    void
    testOfferCreate(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_4_0];

        testcase << "OfferCreate"
                 << (fixEnabled ? " (Cleanup3_4_0 enabled)" : " (Cleanup3_4_0 disabled)");

        // test preflight
        {
            Env env(*this, features - featurePermissionedDEX);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(offer(bob, XRP(20), usd(20)), Domain(domainID), Ter(temDISABLED));
            env.close();

            env.enableFeature(featurePermissionedDEX);
            env.close();
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();
        }

        // test preflight - malformed DomainID being zero
        // Only test this with fixCleanup3_2_0 enabled. Without the fix,
        // an assert-enabled build can crash when Ledger::read() receives
        // a zero-key PermissionedDomain keylet.
        if (features[fixCleanup3_2_0])
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(offer(bob, XRP(10), usd(10)), Domain(UInt256{}), Ter(temMALFORMED));
            env.close();
        }

        // preclaim - someone outside of the domain cannot create domain offer
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            // create devin account who is not part of the domain
            Account const devin("devin");
            env.fund(XRP(1000), devin);
            env.close();
            env.trust(usd(1000), devin);
            env.close();
            env(pay(gw, devin, usd(100)));
            env.close();

            env(offer(devin, XRP(10), usd(10)), Domain(domainID), Ter(tecNO_PERMISSION));
            env.close();

            // domain owner also issues a credential for devin
            env(credentials::create(devin, domainOwner, credType));
            env.close();

            // devin still cannot create offer since he didn't accept credential
            env(offer(devin, XRP(10), usd(10)), Domain(domainID), Ter(tecNO_PERMISSION));
            env.close();

            env(credentials::accept(devin, domainOwner, credType));
            env.close();

            env(offer(devin, XRP(10), usd(10)), Domain(domainID));
            env.close();
        }

        // preclaim - someone with expired cred cannot create domain offer
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            // create devin account who is not part of the domain
            Account const devin("devin");
            env.fund(XRP(1000), devin);
            env.close();
            env.trust(usd(1000), devin);
            env.close();
            env(pay(gw, devin, usd(100)));
            env.close();

            auto jv = credentials::create(devin, domainOwner, credType);
            uint32_t const t = env.current()->header().parentCloseTime.time_since_epoch().count();
            jv[sfExpiration.jsonName] = t + 20;
            env(jv);

            env(credentials::accept(devin, domainOwner, credType));
            env.close();

            // devin can still create offer while his cred is not expired
            env(offer(devin, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // time advance
            env.close(std::chrono::seconds(20));

            // Devin cannot create offer with expired cred. After fixCleanup3_4_0,
            // doApply deletes the expired credential SLE and returns tecEXPIRED.
            TER const expectedExpiredCredTer = fixEnabled ? tecEXPIRED : tecNO_PERMISSION;
            env(offer(devin, XRP(10), usd(10)), Domain(domainID), Ter(expectedExpiredCredTer));
            env.close();
        }

        // preclaim - cannot create an offer in a non existent domain
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);
            UInt256 const badDomain{
                "F10D0CC9A0F9A3CBF585B80BE09A186483668FDBDD39AA7E3370F3649CE134"
                "E5"};

            env(offer(bob, XRP(10), usd(10)), Domain(badDomain), Ter(tecNO_PERMISSION));
            env.close();
        }

        // apply - offer can be created even if takergets issuer is not in
        // domain
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(credentials::deleteCred(domainOwner, gw, domainOwner, credType));
            env.close();

            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));
        }

        // apply - offer can be created even if takerpays issuer is not in
        // domain
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(credentials::deleteCred(domainOwner, gw, domainOwner, credType));
            env.close();

            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, usd(10), XRP(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, usd(10), XRP(10), 0, true));
        }

        // apply - two domain offers cross with each other
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));
            BEAST_EXPECT(ownerCount(env, bob) == 3);

            // a non domain offer cannot cross with domain offer
            env(offer(carol, usd(10), XRP(10)));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));

            auto const aliceOfferSeq{env.seq(alice)};
            env(offer(alice, usd(10), XRP(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(!offerExists(env, alice, aliceOfferSeq));
            BEAST_EXPECT(!offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(ownerCount(env, alice) == 2);
        }

        // apply - create lots of domain offers
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            std::vector<std::uint32_t> offerSeqs;
            offerSeqs.reserve(100);

            for (size_t i = 0; i <= 100; i++)
            {
                auto const bobOfferSeq{env.seq(bob)};
                offerSeqs.emplace_back(bobOfferSeq);

                env(offer(bob, XRP(10), usd(10)), Domain(domainID));
                env.close();
                BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));
            }

            for (auto const offerSeq : offerSeqs)
            {
                env(offerCancel(bob, offerSeq));
                env.close();
                BEAST_EXPECT(!offerExists(env, bob, offerSeq));
            }
        }
    }

    void
    testPayment(FeatureBitset features)
    {
        testcase("Payment");

        // test preflight - without enabling featurePermissionedDEX amendment
        {
            Env env(*this, features - featurePermissionedDEX);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(pay(bob, alice, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(temDISABLED));
            env.close();

            env.enableFeature(featurePermissionedDEX);
            env.close();

            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            env(pay(bob, alice, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            env.close();
        }

        // test preflight - malformed DomainID being zero
        // Only test this with fixCleanup3_2_0 enabled. Without the fix,
        // an assert-enabled build can crash when Ledger::read() receives
        // a zero-key PermissionedDomain keylet.
        if (features[fixCleanup3_2_0])
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(pay(bob, alice, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(UInt256{}),
                Ter(temMALFORMED));
            env.close();
        }

        // preclaim - cannot send payment with non existent domain
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);
            UInt256 const badDomain{
                "F10D0CC9A0F9A3CBF585B80BE09A186483668FDBDD39AA7E3370F3649CE134"
                "E5"};

            env(pay(bob, alice, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(badDomain),
                Ter(tecNO_PERMISSION));
            env.close();
        }

        // preclaim - payment with non-domain destination fails
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // create devin account who is not part of the domain
            Account const devin("devin");
            env.fund(XRP(1000), devin);
            env.close();
            env.trust(usd(1000), devin);
            env.close();
            env(pay(gw, devin, usd(100)));
            env.close();

            // devin is not part of domain
            env(pay(alice, devin, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecNO_PERMISSION));
            env.close();

            // domain owner also issues a credential for devin
            env(credentials::create(devin, domainOwner, credType));
            env.close();

            // devin has not yet accepted cred
            env(pay(alice, devin, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecNO_PERMISSION));
            env.close();

            env(credentials::accept(devin, domainOwner, credType));
            env.close();

            // devin can now receive payment after he is in domain
            env(pay(alice, devin, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            env.close();
        }

        // preclaim - non-domain sender cannot send payment
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // create devin account who is not part of the domain
            Account const devin("devin");
            env.fund(XRP(1000), devin);
            env.close();
            env.trust(usd(1000), devin);
            env.close();
            env(pay(gw, devin, usd(100)));
            env.close();

            // devin tries to send domain payment
            env(pay(devin, alice, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecNO_PERMISSION));
            env.close();

            // domain owner also issues a credential for devin
            env(credentials::create(devin, domainOwner, credType));
            env.close();

            // devin has not yet accepted cred
            env(pay(devin, alice, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecNO_PERMISSION));
            env.close();

            env(credentials::accept(devin, domainOwner, credType));
            env.close();

            // devin can now send payment after he is in domain
            env(pay(devin, alice, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            env.close();
        }

        // apply - domain owner can always send and receive domain payment
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // domain owner can always be destination
            env(pay(alice, domainOwner, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            env.close();

            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // domain owner can send
            env(pay(domainOwner, alice, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            env.close();
        }
    }

    void
    testBookStep(FeatureBitset features)
    {
        testcase("Book step");

        // test domain cross currency payment consuming one offer
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            // create a regular offer without domain
            auto const regularOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, XRP(10), usd(10)));

            auto const regularDirKey = getDefaultOfferDirKey(env, bob, regularOfferSeq);
            BEAST_EXPECT(regularDirKey);
            BEAST_EXPECT(checkDirectorySize(
                env, *regularDirKey, 1));  // NOLINT(bugprone-unchecked-optional-access)

            // a domain payment cannot consume regular offers
            env(pay(alice, carol, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            env.close();

            // create a domain offer
            auto const domainOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, domainOfferSeq, XRP(10), usd(10), 0, true));

            auto const domainDirKey = getDefaultOfferDirKey(env, bob, domainOfferSeq);
            BEAST_EXPECT(domainDirKey);
            BEAST_EXPECT(checkDirectorySize(
                env, *domainDirKey, 1));  // NOLINT(bugprone-unchecked-optional-access)

            // cross-currency permissioned payment consumed
            // domain offer instead of regular offer
            env(pay(alice, carol, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            env.close();
            BEAST_EXPECT(!offerExists(env, bob, domainOfferSeq));
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, XRP(10), usd(10)));

            // domain directory is empty
            BEAST_EXPECT(checkDirectorySize(
                env, *domainDirKey, 0));  // NOLINT(bugprone-unchecked-optional-access)
            BEAST_EXPECT(checkDirectorySize(
                env, *regularDirKey, 1));  // NOLINT(bugprone-unchecked-optional-access)
        }

        // test domain payment consuming two offers in the path
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const eur = gw["EUR"];
            env.trust(eur(1000), alice);
            env.close();
            env.trust(eur(1000), bob);
            env.close();
            env.trust(eur(1000), carol);
            env.close();
            env(pay(gw, bob, eur(100)));
            env.close();

            // create XRP/USD domain offer
            auto const usdOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(10), usd(10), 0, true));

            // payment fail because there isn't eur offer
            env(pay(alice, carol, eur(10)),
                Path(~usd, ~eur),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(10), usd(10), 0, true));

            // bob creates a regular USD/EUR offer
            auto const regularOfferSeq{env.seq(bob)};
            env(offer(bob, usd(10), eur(10)));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, usd(10), eur(10)));

            // alice tries to pay again, but still fails because the regular
            // offer cannot be consumed
            env(pay(alice, carol, eur(10)),
                Path(~usd, ~eur),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            env.close();

            // bob creates a domain USD/EUR offer
            auto const eurOfferSeq{env.seq(bob)};
            env(offer(bob, usd(10), eur(10)), Domain(domainID));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, eurOfferSeq, usd(10), eur(10), 0, true));

            // alice successfully consume two domain offers: xrp/usd and usd/eur
            env(pay(alice, carol, eur(5)), Sendmax(XRP(5)), Domain(domainID), Path(~usd, ~eur));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(5), usd(5), 0, true));
            BEAST_EXPECT(checkOffer(env, bob, eurOfferSeq, usd(5), eur(5), 0, true));

            // alice successfully consume two domain offers and deletes them
            // we compute path this time using `paths`
            env(pay(alice, carol, eur(5)), Sendmax(XRP(5)), Domain(domainID), Paths(XRP));
            env.close();

            BEAST_EXPECT(!offerExists(env, bob, usdOfferSeq));
            BEAST_EXPECT(!offerExists(env, bob, eurOfferSeq));

            // regular offer is not consumed
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, usd(10), eur(10)));
        }

        // domain payment cannot consume offer from another domain
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            // Fund devin and create USD trustline
            Account const badDomainOwner("badDomainOwner");
            Account const devin("devin");
            env.fund(XRP(1000), badDomainOwner, devin);
            env.close();
            env.trust(usd(1000), devin);
            env.close();
            env(pay(gw, devin, usd(100)));
            env.close();

            auto const badCredType = "badCred";
            pdomain::Credentials const credentials{
                {.issuer = badDomainOwner, .credType = badCredType},
            };
            env(pdomain::setTx(badDomainOwner, credentials));

            auto objects = pdomain::getObjects(badDomainOwner, env);
            auto const badDomainID = objects.begin()->first;

            env(credentials::create(devin, badDomainOwner, badCredType));
            env.close();
            env(credentials::accept(devin, badDomainOwner, badCredType));

            // devin creates a domain offer in another domain
            env(offer(devin, XRP(10), usd(10)), Domain(badDomainID));
            env.close();

            // domain payment can't consume an offer from another domain
            env(pay(alice, carol, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            env.close();

            // bob creates an offer under the right domain
            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));

            // domain payment now consumes from the right domain
            env(pay(alice, carol, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(!offerExists(env, bob, bobOfferSeq));
        }

        // sanity check: devin, who is part of the domain but doesn't have a
        // trustline with USD issuer, can successfully make a payment using
        // offer
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // fund devin but don't create a USD trustline with gateway
            Account const devin("devin");
            env.fund(XRP(1000), devin);
            env.close();

            // domain owner also issues a credential for devin
            env(credentials::create(devin, domainOwner, credType));
            env.close();

            env(credentials::accept(devin, domainOwner, credType));
            env.close();

            // successful payment because offer is consumed
            env(pay(devin, alice, usd(10)), Sendmax(XRP(10)), Domain(domainID));
            env.close();
        }

        // offer becomes unfunded when offer owner's cred expires
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            // create devin account who is not part of the domain
            Account const devin("devin");
            env.fund(XRP(1000), devin);
            env.close();
            env.trust(usd(1000), devin);
            env.close();
            env(pay(gw, devin, usd(100)));
            env.close();

            auto jv = credentials::create(devin, domainOwner, credType);
            uint32_t const t = env.current()->header().parentCloseTime.time_since_epoch().count();
            jv[sfExpiration.jsonName] = t + 20;
            env(jv);

            env(credentials::accept(devin, domainOwner, credType));
            env.close();

            // devin can still create offer while his cred is not expired
            auto const offerSeq{env.seq(devin)};
            env(offer(devin, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // devin's offer can still be consumed while his cred isn't expired
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)), Domain(domainID));
            env.close();
            BEAST_EXPECT(checkOffer(env, devin, offerSeq, XRP(5), usd(5), 0, true));

            // advance time
            env.close(std::chrono::seconds(20));

            // devin's offer is unfunded now due to expired cred
            env(pay(alice, carol, usd(5)),
                Path(~usd),
                Sendmax(XRP(5)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(checkOffer(env, devin, offerSeq, XRP(5), usd(5), 0, true));
        }

        // offer becomes unfunded when offer owner's cred is removed
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const offerSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            // bob's offer can still be consumed while his cred exists
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)), Domain(domainID));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, offerSeq, XRP(5), usd(5), 0, true));

            // remove bob's cred
            env(credentials::deleteCred(domainOwner, bob, domainOwner, credType));
            env.close();

            env(pay(alice, carol, usd(5)),
                Path(~usd),
                Sendmax(XRP(5)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, offerSeq, XRP(5), usd(5), 0, true));
        }
    }

    void
    testRippling(FeatureBitset features)
    {
        testcase("Rippling");

        // test a non-domain account can still be part of rippling in a domain
        // payment. If the domain wishes to control who is allowed to ripple
        // through, they should set the rippling individually
        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        auto const eura = alice["EUR"];
        auto const eurb = bob["EUR"];

        env.trust(eura(100), bob);
        env.trust(eurb(100), carol);
        env.close();

        // remove bob from domain
        env(credentials::deleteCred(domainOwner, bob, domainOwner, credType));
        env.close();

        // alice can still ripple through bob even though he's not part
        // of the domain, this is intentional
        env(pay(alice, carol, eurb(10)), Paths(eura), Domain(domainID));
        env.close();
        env.require(Balance(bob, eura(10)), Balance(carol, eurb(10)));

        // carol sets no ripple on bob
        env(trust(carol, bob["EUR"](0), bob, tfSetNoRipple));
        env.close();

        // payment no longer works because carol has no ripple on bob
        env(pay(alice, carol, eurb(5)), Paths(eura), Domain(domainID), Ter(tecPATH_DRY));
        env.close();
        env.require(Balance(bob, eura(10)), Balance(carol, eurb(10)));
    }

    void
    testOfferTokenIssuerInDomain(FeatureBitset features)
    {
        testcase("Offer token issuer in domain");

        // whether the issuer is in the domain should NOT affect whether an
        // offer can be consumed in domain payment
        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        // create an xrp/usd offer with usd as takergets
        auto const bobOffer1Seq{env.seq(bob)};
        env(offer(bob, XRP(10), usd(10)), Domain(domainID));
        env.close();

        // create an usd/xrp offer with usd as takerpays
        auto const bobOffer2Seq{env.seq(bob)};
        env(offer(bob, usd(10), XRP(10)), Domain(domainID), Txflags(tfPassive));
        env.close();

        BEAST_EXPECT(checkOffer(env, bob, bobOffer1Seq, XRP(10), usd(10), 0, true));
        BEAST_EXPECT(checkOffer(env, bob, bobOffer2Seq, usd(10), XRP(10), lsfPassive, true));

        // remove gateway from domain
        env(credentials::deleteCred(domainOwner, gw, domainOwner, credType));
        env.close();

        // payment succeeds even if issuer is not in domain
        // xrp/usd offer is consumed
        env(pay(alice, carol, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
        env.close();
        BEAST_EXPECT(!offerExists(env, bob, bobOffer1Seq));

        // payment succeeds even if issuer is not in domain
        // usd/xrp offer is consumed
        env(pay(alice, carol, XRP(10)), Path(~XRP), Sendmax(usd(10)), Domain(domainID));
        env.close();
        BEAST_EXPECT(!offerExists(env, bob, bobOffer2Seq));
    }

    void
    testRemoveUnfundedOffer(FeatureBitset features)
    {
        testcase("Remove unfunded offer");

        // checking that an unfunded offer will be implicitly removed by a
        // successful payment tx
        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        auto const aliceOfferSeq{env.seq(alice)};
        env(offer(alice, XRP(100), usd(100)), Domain(domainID));
        env.close();

        auto const bobOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(20), usd(20)), Domain(domainID));
        env.close();

        BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(20), usd(20), 0, true));
        BEAST_EXPECT(checkOffer(env, alice, aliceOfferSeq, XRP(100), usd(100), 0, true));

        auto const domainDirKey = getDefaultOfferDirKey(env, bob, bobOfferSeq);
        BEAST_EXPECT(domainDirKey);
        BEAST_EXPECT(checkDirectorySize(
            env, *domainDirKey, 2));  // NOLINT(bugprone-unchecked-optional-access)

        // remove alice from domain and thus alice's offer becomes unfunded
        env(credentials::deleteCred(domainOwner, alice, domainOwner, credType));
        env.close();

        env(pay(gw, carol, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
        env.close();

        BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));

        // alice's unfunded offer is removed implicitly
        BEAST_EXPECT(!offerExists(env, alice, aliceOfferSeq));
        BEAST_EXPECT(checkDirectorySize(
            env, *domainDirKey, 1));  // NOLINT(bugprone-unchecked-optional-access)
    }

    void
    testAmmNotUsed(FeatureBitset features)
    {
        testcase("AMM not used");

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);
        AMM const amm(env, alice, XRP(10), usd(50));

        // a domain payment isn't able to consume AMM
        env(pay(bob, carol, usd(5)),
            Path(~usd),
            Sendmax(XRP(5)),
            Domain(domainID),
            Ter(tecPATH_PARTIAL));
        env.close();

        // a non domain payment can use AMM
        env(pay(bob, carol, usd(5)), Path(~usd), Sendmax(XRP(5)));
        env.close();

        // USD amount in AMM is changed
        auto [xrp, usdBalance, lpt] = amm.balances(XRP, usd);
        BEAST_EXPECT(usdBalance == usd(45));
    }

    void
    testAmmQualityNotLeaked(FeatureBitset features)
    {
        bool const excludesAmmFromDomainQuality = features[fixCleanup3_3_0];

        testcase << "AMM quality not leaked into domain BookStep"
                 << (excludesAmmFromDomainQuality ? " (Cleanup3_3_0 enabled)"
                                                  : " (Cleanup3_3_0 disabled)");

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);
        auto const eur = gw["EUR"];

        env.trust(eur(1000), bob, domainOwner);
        env.close();
        env(pay(gw, bob, eur(100)));
        env.close();

        env(pay(gw, alice, usd(500)));
        env.close();

        // The AMM makes the direct XRP->USD book look much better than it
        // really is for domain payments. The domain LOB direct path is 1:1,
        // while the competing XRP->EUR->USD path is 2:1.
        AMM const amm(env, alice, XRP(10), usd(500));

        auto const directOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(10), usd(10)), Domain(domainID));
        env.close();

        auto const xrpEurOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(10), eur(20)), Domain(domainID));
        env.close();

        auto const eurUsdOfferSeq{env.seq(domainOwner)};
        env(offer(domainOwner, eur(20), usd(20)), Domain(domainID));
        env.close();

        auto const carolBalBefore = env.balance(carol, usd);

        // Both paths compete for the same XRP(10) sendmax. If AMM quality leaks
        // into the direct domain book, the engine ranks direct XRP->USD first
        // but crossing can only consume the 1:1 LOB offer. With the fix, the
        // direct book is ranked by its domain LOB quality, so the 2:1
        // XRP->EUR->USD path executes first.
        env(pay(alice, carol, usd(100)),
            Path(~usd),
            Path(~eur, ~usd),
            Sendmax(XRP(10)),
            Txflags(tfPartialPayment | tfNoRippleDirect),
            Domain(domainID));
        env.close();

        auto const delivered = env.balance(carol, usd) - carolBalBefore;
        if (excludesAmmFromDomainQuality)
        {
            BEAST_EXPECT(delivered == usd(20));

            BEAST_EXPECT(checkOffer(env, bob, directOfferSeq, XRP(10), usd(10), 0, true));
            BEAST_EXPECT(!offerExists(env, bob, xrpEurOfferSeq));
            BEAST_EXPECT(!offerExists(env, domainOwner, eurUsdOfferSeq));
        }
        else
        {
            BEAST_EXPECT(delivered == usd(10));

            BEAST_EXPECT(!offerExists(env, bob, directOfferSeq));
            BEAST_EXPECT(checkOffer(env, bob, xrpEurOfferSeq, XRP(10), eur(20), 0, true));
            BEAST_EXPECT(checkOffer(env, domainOwner, eurUsdOfferSeq, eur(20), usd(20), 0, true));
        }

        auto [xrp, usdBalance, lpt] = amm.balances(XRP, usd);
        BEAST_EXPECT(xrp == XRP(10));
        BEAST_EXPECT(usdBalance == usd(500));
    }

    void
    testHybridOfferCreate(FeatureBitset features)
    {
        testcase("Hybrid offer create");

        // test preflight - invalid hybrid flag
        {
            Env env(*this, features - featurePermissionedDEX);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            env(offer(bob, XRP(20), usd(20)),
                Domain(domainID),
                Txflags(tfHybrid),
                Ter(temDISABLED));
            env.close();

            env(offer(bob, XRP(20), usd(20)), Txflags(tfHybrid), Ter(temINVALID_FLAG));
            env.close();

            env.enableFeature(featurePermissionedDEX);
            env.close();

            // hybrid offer must have domainID
            env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Ter(temINVALID_FLAG));
            env.close();

            // hybrid offer must have domainID
            auto const offerSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, offerSeq, XRP(10), usd(10), lsfHybrid, true));
        }

        // apply - domain offer can cross with hybrid
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), lsfHybrid, true));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(ownerCount(env, bob) == 3);

            auto const aliceOfferSeq{env.seq(alice)};
            env(offer(alice, usd(10), XRP(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(!offerExists(env, alice, aliceOfferSeq));
            BEAST_EXPECT(!offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(ownerCount(env, alice) == 2);
        }

        // apply - open offer can cross with hybrid
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
            env.close();

            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(ownerCount(env, bob) == 3);
            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), lsfHybrid, true));

            auto const aliceOfferSeq{env.seq(alice)};
            env(offer(alice, usd(10), XRP(10)));
            env.close();

            BEAST_EXPECT(!offerExists(env, alice, aliceOfferSeq));
            BEAST_EXPECT(!offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(ownerCount(env, alice) == 2);
        }

        // apply - by default, hybrid offer tries to cross with offers in the
        // domain book
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));
            BEAST_EXPECT(ownerCount(env, bob) == 3);

            // hybrid offer auto crosses with domain offer
            auto const aliceOfferSeq{env.seq(alice)};
            env(offer(alice, usd(10), XRP(10)), Domain(domainID), Txflags(tfHybrid));
            env.close();

            BEAST_EXPECT(!offerExists(env, alice, aliceOfferSeq));
            BEAST_EXPECT(!offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(ownerCount(env, alice) == 2);
        }

        // apply - hybrid offer does not automatically cross with open offers
        // because by default, it only tries to cross domain offers
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const bobOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, false));
            BEAST_EXPECT(ownerCount(env, bob) == 3);

            // hybrid offer auto crosses with domain offer
            auto const aliceOfferSeq{env.seq(alice)};
            env(offer(alice, usd(10), XRP(10)), Domain(domainID), Txflags(tfHybrid));
            env.close();

            BEAST_EXPECT(offerExists(env, alice, aliceOfferSeq));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, false));
            BEAST_EXPECT(checkOffer(env, alice, aliceOfferSeq, usd(10), XRP(10), lsfHybrid, true));
            BEAST_EXPECT(ownerCount(env, alice) == 3);
        }
    }

    void
    testHybridInvalidOffer(FeatureBitset features)
    {
        testcase("Hybrid invalid offer");

        // bob has a hybrid offer and then he is removed from the domain.
        // Domain payments must not consume the offer; regular open-book
        // payments follow the fixCleanup3_3_0 behavior checked below.
        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        auto const hybridOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(50), usd(50)), Txflags(tfHybrid), Domain(domainID));
        env.close();

        // remove bob from domain
        env(credentials::deleteCred(domainOwner, bob, domainOwner, credType));
        env.close();

        // bob's hybrid offer is unfunded and can not be consumed in a domain
        // payment
        env(pay(alice, carol, usd(5)),
            Path(~usd),
            Sendmax(XRP(5)),
            Domain(domainID),
            Ter(tecPATH_PARTIAL));
        env.close();
        BEAST_EXPECT(checkOffer(env, bob, hybridOfferSeq, XRP(50), usd(50), lsfHybrid, true));

        if (features[fixCleanup3_3_0])
        {
            // Post-fixCleanup3_3_0: hybrid offer can still be consumed via a regular
            // open-book payment even though the domain credential was revoked.
            auto const carolBalBefore = env.balance(carol, usd);
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)));
            env.close();
            BEAST_EXPECT(env.balance(carol, usd) - carolBalBefore == usd(5));
            BEAST_EXPECT(checkOffer(env, bob, hybridOfferSeq, XRP(45), usd(45), lsfHybrid, true));

            // create a regular offer alongside the hybrid one
            auto const regularOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, XRP(10), usd(10)));

            auto const sleHybridOffer =
                env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(hybridOfferSeq)));
            if (!BEAST_EXPECT(sleHybridOffer))
                return;
            auto const openDir =
                sleHybridOffer->getFieldArray(sfAdditionalBooks)[0].getFieldH256(sfBookDirectory);
            // both offers are in the open book directory
            BEAST_EXPECT(checkDirectorySize(env, openDir, 2));

            // A regular payment crosses the hybrid offer first (FIFO, older
            // offer), then stops; the regular offer is untouched.
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, hybridOfferSeq, XRP(40), usd(40), lsfHybrid, true));
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, XRP(10), usd(10)));
            BEAST_EXPECT(checkDirectorySize(env, openDir, 2));
        }
        else
        {
            // Pre-fixCleanup3_3_0: the open-book traversal
            // also runs the offerInDomain eviction check, so the hybrid offer
            // is treated as unfunded and the regular payment fails.
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)), Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, hybridOfferSeq, XRP(50), usd(50), lsfHybrid, true));

            // create a regular offer
            auto const regularOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)));
            env.close();
            BEAST_EXPECT(offerExists(env, bob, regularOfferSeq));
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, XRP(10), usd(10)));

            auto const sleHybridOffer =
                env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(hybridOfferSeq)));
            if (!BEAST_EXPECT(sleHybridOffer))
                return;
            auto const openDir =
                sleHybridOffer->getFieldArray(sfAdditionalBooks)[0].getFieldH256(sfBookDirectory);
            BEAST_EXPECT(checkDirectorySize(env, openDir, 2));

            // This payment crosses the regular offer and permanently evicts the
            // hybrid offer from the open book (since the payment succeeds, the
            // sandbox, including the hybrid eviction, is committed).
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)));
            env.close();

            BEAST_EXPECT(!offerExists(env, bob, hybridOfferSeq));
            BEAST_EXPECT(checkOffer(env, bob, regularOfferSeq, XRP(5), usd(5)));
            BEAST_EXPECT(checkDirectorySize(env, openDir, 1));
        }
    }

    void
    testHybridBookStep(FeatureBitset features)
    {
        testcase("Hybrid book step");

        // both non domain and domain payments can consume hybrid offer
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const hybridOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
            env.close();

            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)), Domain(domainID));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, hybridOfferSeq, XRP(5), usd(5), lsfHybrid, true));

            // a regular payment consumes the rest of the hybrid offer in the open book
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)));
            env.close();

            BEAST_EXPECT(!offerExists(env, bob, hybridOfferSeq));
        }

        // someone from another domain can't cross hybrid if they specified
        // wrong domainID
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            // Fund accounts
            Account const badDomainOwner("badDomainOwner");
            Account const devin("devin");
            env.fund(XRP(1000), badDomainOwner, devin);
            env.close();

            auto const badCredType = "badCred";
            pdomain::Credentials const credentials{
                {.issuer = badDomainOwner, .credType = badCredType},
            };
            env(pdomain::setTx(badDomainOwner, credentials));

            auto objects = pdomain::getObjects(badDomainOwner, env);
            auto const badDomainID = objects.begin()->first;

            env(credentials::create(devin, badDomainOwner, badCredType));
            env.close();
            env(credentials::accept(devin, badDomainOwner, badCredType));
            env.close();

            auto const hybridOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
            env.close();

            // other domains can't consume the offer
            env(pay(devin, badDomainOwner, usd(5)),
                Path(~usd),
                Sendmax(XRP(5)),
                Domain(badDomainID),
                Ter(tecPATH_DRY));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, hybridOfferSeq, XRP(10), usd(10), lsfHybrid, true));

            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)), Domain(domainID));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, hybridOfferSeq, XRP(5), usd(5), lsfHybrid, true));

            // a regular payment consumes the rest of the hybrid offer in the open book
            env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)));
            env.close();

            BEAST_EXPECT(!offerExists(env, bob, hybridOfferSeq));
        }

        // test domain payment consuming two offers w/ hybrid offer
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const eur = gw["EUR"];
            env.trust(eur(1000), alice);
            env.close();
            env.trust(eur(1000), bob);
            env.close();
            env.trust(eur(1000), carol);
            env.close();
            env(pay(gw, bob, eur(100)));
            env.close();

            auto const usdOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(10), usd(10), 0, true));

            // payment fail because there isn't eur offer
            env(pay(alice, carol, eur(5)),
                Path(~usd, ~eur),
                Sendmax(XRP(5)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(10), usd(10), 0, true));

            // bob creates a hybrid eur offer
            auto const eurOfferSeq{env.seq(bob)};
            env(offer(bob, usd(10), eur(10)), Domain(domainID), Txflags(tfHybrid));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, eurOfferSeq, usd(10), eur(10), lsfHybrid, true));

            // alice successfully consume two domain offers: xrp/usd and usd/eur
            env(pay(alice, carol, eur(5)), Path(~usd, ~eur), Sendmax(XRP(5)), Domain(domainID));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(5), usd(5), 0, true));
            BEAST_EXPECT(checkOffer(env, bob, eurOfferSeq, usd(5), eur(5), lsfHybrid, true));
        }

        // test regular payment using a regular offer and a hybrid offer
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            auto const eur = gw["EUR"];
            env.trust(eur(1000), alice);
            env.close();
            env.trust(eur(1000), bob);
            env.close();
            env.trust(eur(1000), carol);
            env.close();
            env(pay(gw, bob, eur(100)));
            env.close();

            // bob creates a regular usd offer
            auto const usdOfferSeq{env.seq(bob)};
            env(offer(bob, XRP(10), usd(10)));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(10), usd(10), 0, false));

            // bob creates a hybrid eur offer
            auto const eurOfferSeq{env.seq(bob)};
            env(offer(bob, usd(10), eur(10)), Domain(domainID), Txflags(tfHybrid));
            env.close();
            BEAST_EXPECT(checkOffer(env, bob, eurOfferSeq, usd(10), eur(10), lsfHybrid, true));

            // alice successfully consume two offers: xrp/usd and usd/eur
            env(pay(alice, carol, eur(5)), Path(~usd, ~eur), Sendmax(XRP(5)));
            env.close();

            BEAST_EXPECT(checkOffer(env, bob, usdOfferSeq, XRP(5), usd(5), 0, false));
            BEAST_EXPECT(checkOffer(env, bob, eurOfferSeq, usd(5), eur(5), lsfHybrid, true));
        }
    }

    // Test that a hybrid offer remains crossable in the open book after the
    // owner's domain credential expires. A domain payment after expiry should
    // fail (domain book evicts the offer in its sandbox), but the open book
    // remains usable.
    void
    testHybridOpenBookAfterCredentialExpiry(FeatureBitset features)
    {
        testcase("Hybrid open book after credential expiry");

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        Account const devin("devin");
        env.fund(XRP(100000), devin);
        env.close();
        env.trust(usd(1000), devin);
        env.close();
        env(pay(gw, devin, usd(100)));
        env.close();

        // Give devin a credential that expires far enough in the future to
        // survive the setup env.close() calls.
        auto jv = credentials::create(devin, domainOwner, credType);
        uint32_t const t = env.current()->header().parentCloseTime.time_since_epoch().count();
        jv[sfExpiration.jsonName] = t + 100;
        env(jv);
        env.close();
        env(credentials::accept(devin, domainOwner, credType));
        env.close();

        // Devin creates a hybrid offer: sell USD(10) for XRP(10).
        // The offer is placed in both the domain book and the open book.
        auto const hybridOfferSeq{env.seq(devin)};
        env(offer(devin, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
        env.close();

        BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(10), usd(10), lsfHybrid, true));

        // A non-domain open-book payment partially crosses the offer while
        // devin's credential is still valid.
        auto carolBalance = env.balance(carol, usd);
        env(pay(alice, carol, usd(5)), Path(~usd), Sendmax(XRP(5)));
        env.close();
        BEAST_EXPECT(env.balance(carol, usd) - carolBalance == usd(5));
        BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(5), usd(5), lsfHybrid, true));

        // Advance time so that devin's credential expires.
        env.close(std::chrono::seconds(100));

        // Confirm devin can no longer create domain offers.
        // After fixCleanup3_4_0, OfferCreate deletes the expired credential and
        // returns tecEXPIRED (covered in depth by testExpiredCredentialCleanup).
        env(offer(devin, XRP(1), usd(1)), Domain(domainID), Ter(tecEXPIRED));
        env.close();

        // The hybrid offer must still exist in the open book after expiry.
        BEAST_EXPECT(offerExists(env, devin, hybridOfferSeq));

        // A non-domain open-book payment must cross (not evict) the
        // remaining portion of devin's hybrid offer.
        carolBalance = env.balance(carol, usd);
        env(pay(alice, carol, usd(2)), Path(~usd), Sendmax(XRP(2)));
        env.close();

        // Carol received USD; the offer was crossed, not evicted.
        BEAST_EXPECT(env.balance(carol, usd) - carolBalance == usd(2));
        // Offer still exists with 3 USD / 3 XRP remaining.
        BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(3), usd(3), lsfHybrid, true));

        // A domain payment now fails because the domain book can't use devin's
        // offer (the credential has expired). Whatever the domain book walk did
        // to the offer is discarded with the failed payment.
        env(pay(alice, carol, usd(1)),
            Path(~usd),
            Sendmax(XRP(1)),
            Domain(domainID),
            Ter(tecPATH_PARTIAL));
        env.close();

        // Offer still intact in the open book; domain payment did not
        // permanently delete it.
        BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(3), usd(3), lsfHybrid, true));

        // The open book can still fully consume the remaining portion.
        carolBalance = env.balance(carol, usd);
        env(pay(alice, carol, usd(3)), Path(~usd), Sendmax(XRP(3)));
        env.close();
        BEAST_EXPECT(env.balance(carol, usd) - carolBalance == usd(3));
        BEAST_EXPECT(!offerExists(env, devin, hybridOfferSeq));
    }

    // devin joins the domain, places a hybrid offer selling usd(10) for XRP(10)
    // and then loses the credential, so the offer rests in both books while its
    // owner is outside the domain. bob, still a member, places a domain offer
    // behind it at a worse quality: usd(10) for XRP(20).
    // Returns the sequence of devin's hybrid offer.
    static std::uint32_t
    placeExMemberHybridOffer(Env& env, PermissionedDEX const& dex, Account const& devin)
    {
        env.fund(XRP(100000), devin);
        env.close();
        env.trust(dex.usd(1000), devin);
        env.close();
        env(pay(dex.gw, devin, dex.usd(100)));
        env(credentials::create(devin, dex.domainOwner, dex.credType));
        env.close();
        env(credentials::accept(devin, dex.domainOwner, dex.credType));
        env.close();

        auto const hybridOfferSeq{env.seq(devin)};
        env(offer(devin, XRP(10), dex.usd(10)), Txflags(tfHybrid), Domain(dex.domainID));
        env.close();

        env(credentials::deleteCred(dex.domainOwner, devin, dex.domainOwner, dex.credType));
        env.close();

        env(offer(dex.bob, XRP(20), dex.usd(10)), Domain(dex.domainID));
        env.close();

        return hybridOfferSeq;
    }

    // A domain OfferCreate that crosses nothing walks past the hybrid offer of
    // an owner who left the domain and fails.
    // Pre-fixCleanup3_6_0: the offer is deleted from both books.
    // Post-fixCleanup3_6_0: the offer becomes a regular offer in the open book.
    void
    testExMemberHybridOfferKilledDomainOfferCreate(FeatureBitset features)
    {
        testcase("Ex-member hybrid offer, killed domain OfferCreate");

        Env env(*this, features);
        PermissionedDEX const dex(env);
        Account const devin("devin");
        auto const hybridOfferSeq = placeExMemberHybridOffer(env, dex, devin);

        // alice pays less than bob asks, and devin's offer can't be used.
        env(offer(dex.alice, dex.usd(1), XRP(1)),
            Txflags(tfImmediateOrCancel),
            Domain(dex.domainID),
            Ter(tecKILLED));
        env.close();

        if (features[fixCleanup3_6_0])
        {
            BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(10), dex.usd(10)));
        }
        else
        {
            BEAST_EXPECT(!offerExists(env, devin, hybridOfferSeq));
        }
    }

    // A domain OfferCreate that crosses nothing walks past the hybrid offer of
    // an owner who left the domain, and the new offer is placed.
    // Pre-fixCleanup3_6_0: the offer is deleted from both books.
    // Post-fixCleanup3_6_0: the offer becomes a regular offer in the open book.
    void
    testExMemberHybridOfferPlacedDomainOfferCreate(FeatureBitset features)
    {
        testcase("Ex-member hybrid offer, placed domain OfferCreate");

        Env env(*this, features);
        PermissionedDEX const dex(env);
        Account const devin("devin");
        auto const hybridOfferSeq = placeExMemberHybridOffer(env, dex, devin);

        // alice pays less than bob asks, and devin's offer can't be used.
        auto const aliceOfferSeq{env.seq(dex.alice)};
        env(offer(dex.alice, dex.usd(1), XRP(1)), Domain(dex.domainID));
        env.close();
        BEAST_EXPECT(checkOffer(env, dex.alice, aliceOfferSeq, dex.usd(1), XRP(1), 0, true));

        if (features[fixCleanup3_6_0])
        {
            BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(10), dex.usd(10)));
        }
        else
        {
            BEAST_EXPECT(!offerExists(env, devin, hybridOfferSeq));
        }
    }

    // A domain OfferCreate walks past the hybrid offer of an owner who left the
    // domain and crosses bob's offer behind it.
    // Pre-fixCleanup3_6_0: the offer is deleted from both books.
    // Post-fixCleanup3_6_0: the offer becomes a regular offer in the open book.
    void
    testExMemberHybridOfferDomainOfferCreate(FeatureBitset features)
    {
        testcase("Ex-member hybrid offer, domain OfferCreate");

        Env env(*this, features);
        PermissionedDEX const dex(env);
        Account const devin("devin");
        auto const hybridOfferSeq = placeExMemberHybridOffer(env, dex, devin);

        auto const aliceBalance = env.balance(dex.alice, dex.usd);
        env(offer(dex.alice, dex.usd(10), XRP(20)), Domain(dex.domainID));
        env.close();
        BEAST_EXPECT(env.balance(dex.alice, dex.usd) - aliceBalance == dex.usd(10));

        if (!features[fixCleanup3_6_0])
        {
            BEAST_EXPECT(!offerExists(env, devin, hybridOfferSeq));
            return;
        }

        BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(10), dex.usd(10)));

        // The open book still crosses the whole offer.
        auto const carolBalance = env.balance(dex.carol, dex.usd);
        env(pay(dex.alice, dex.carol, dex.usd(10)), Path(~dex.usd), Sendmax(XRP(10)));
        env.close();
        BEAST_EXPECT(env.balance(dex.carol, dex.usd) - carolBalance == dex.usd(10));
        BEAST_EXPECT(!offerExists(env, devin, hybridOfferSeq));
    }

    // A domain payment walks past the hybrid offer of an owner who left the
    // domain and crosses bob's offer behind it.
    // Pre-fixCleanup3_6_0: the offer is deleted from both books.
    // Post-fixCleanup3_6_0: the offer becomes a regular offer in the open book.
    void
    testExMemberHybridOfferDomainPayment(FeatureBitset features)
    {
        testcase("Ex-member hybrid offer, domain payment");

        Env env(*this, features);
        PermissionedDEX const dex(env);
        Account const devin("devin");
        auto const hybridOfferSeq = placeExMemberHybridOffer(env, dex, devin);

        auto const carolBalance = env.balance(dex.carol, dex.usd);
        env(pay(dex.alice, dex.carol, dex.usd(10)),
            Path(~dex.usd),
            Sendmax(XRP(20)),
            Domain(dex.domainID));
        env.close();
        BEAST_EXPECT(env.balance(dex.carol, dex.usd) - carolBalance == dex.usd(10));

        if (features[fixCleanup3_6_0])
        {
            BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(10), dex.usd(10)));
        }
        else
        {
            BEAST_EXPECT(!offerExists(env, devin, hybridOfferSeq));
        }
    }

    // A domain payment has two paths: the domain book with devin's hybrid
    // offer at 1 XRP per USD ahead of bob's at 2, and XRP -> EUR -> USD at
    // 1.5. devin left the domain, so the payment fills through the EUR path.
    // Pre-fixCleanup3_6_0: devin's offer is deleted from both books.
    // Post-fixCleanup3_6_0: devin's offer becomes a regular offer in the open
    // book.
    void
    testExMemberHybridOfferCompetingPath(FeatureBitset features)
    {
        testcase("Ex-member hybrid offer, competing path");

        Env env(*this, features);
        PermissionedDEX const dex(env);
        Account const devin("devin");
        auto const hybridOfferSeq = placeExMemberHybridOffer(env, dex, devin);

        auto const eur = dex.gw["EUR"];
        env.trust(eur(1000), dex.bob);
        env.close();
        env(pay(dex.gw, dex.bob, eur(100)));
        env.close();
        env(offer(dex.bob, XRP(15), eur(10)), Domain(dex.domainID));
        env(offer(dex.bob, eur(10), dex.usd(10)), Domain(dex.domainID));
        env.close();

        auto const aliceXRP = env.balance(dex.alice, XRP);
        auto const carolBalance = env.balance(dex.carol, dex.usd);
        env(pay(dex.alice, dex.carol, dex.usd(10)),
            Path(~dex.usd),
            Path(~eur, ~dex.usd),
            Sendmax(XRP(20)),
            Domain(dex.domainID));
        env.close();
        BEAST_EXPECT(env.balance(dex.carol, dex.usd) - carolBalance == dex.usd(10));
        BEAST_EXPECT(
            aliceXRP - env.balance(dex.alice, XRP) == XRP(15) + env.current()->fees().base);

        if (features[fixCleanup3_6_0])
        {
            BEAST_EXPECT(checkOffer(env, devin, hybridOfferSeq, XRP(10), dex.usd(10)));
        }
        else
        {
            BEAST_EXPECT(!offerExists(env, devin, hybridOfferSeq));
        }
    }

    // devin places as many hybrid offers at the domain book tip as a book step
    // looks at in one pass, and leaves the domain. A domain payment can't get
    // past them to bob's offer. A domain OfferCreate that crosses nothing
    // takes them out of the domain book, and the next domain payment reaches
    // bob's offer.
    // Pre-fixCleanup3_6_0: devin's offers are deleted from both books.
    // Post-fixCleanup3_6_0: devin's offers become regular offers in the open
    // book.
    void
    testExMemberHybridOffersAtDomainTip(FeatureBitset features)
    {
        testcase("Ex-member hybrid offers at the domain book tip");

        constexpr std::uint32_t kOffersAtTip = kMaxOffersToConsume;

        Env env(*this, features);
        PermissionedDEX const dex(env);
        Account const devin("devin");

        env.fund(XRP(100000), devin);
        env.close();
        env.trust(dex.usd(1000), devin);
        env.close();
        env(pay(dex.gw, devin, dex.usd(100)));
        env(credentials::create(devin, dex.domainOwner, dex.credType));
        env.close();
        env(credentials::accept(devin, dex.domainOwner, dex.credType));
        env.close();

        auto const firstOfferSeq{env.seq(devin)};
        for (std::uint32_t i = 0; i < kOffersAtTip; ++i)
        {
            env(offer(devin, XRP(1), dex.usd(1)), Txflags(tfHybrid), Domain(dex.domainID));
            if (i % 100 == 99)
                env.close();
        }
        env.close();
        auto const lastOfferSeq = firstOfferSeq + kOffersAtTip - 1;

        env(credentials::deleteCred(dex.domainOwner, devin, dex.domainOwner, dex.credType));
        env.close();

        env(offer(dex.bob, XRP(20), dex.usd(10)), Domain(dex.domainID));
        env.close();

        // The payment fails, and devin's offers stay as they are.
        env(pay(dex.alice, dex.carol, dex.usd(10)),
            Path(~dex.usd),
            Sendmax(XRP(20)),
            Domain(dex.domainID),
            Ter(tecPATH_PARTIAL));
        env.close();
        for (auto const seq : {firstOfferSeq, lastOfferSeq})
            BEAST_EXPECT(checkOffer(env, devin, seq, XRP(1), dex.usd(1), lsfHybrid, true));

        // alice pays less than bob asks, and devin's offers can't be used.
        env(offer(dex.alice, dex.usd(1), XRP(1)),
            Txflags(tfImmediateOrCancel),
            Domain(dex.domainID),
            Ter(tecKILLED));
        env.close();
        std::size_t regularOffers = 0;
        std::size_t hybridOffers = 0;
        for (auto seq = firstOfferSeq; seq <= lastOfferSeq; ++seq)
        {
            if (checkOffer(env, devin, seq, XRP(1), dex.usd(1)))
            {
                ++regularOffers;
            }
            else if (checkOffer(env, devin, seq, XRP(1), dex.usd(1), lsfHybrid, true))
            {
                ++hybridOffers;
            }
        }
        if (features[fixCleanup3_6_0])
        {
            // The killed transaction keeps at most kMaxPersistentDeletes moves.
            BEAST_EXPECT(regularOffers == kMaxPersistentDeletes);
            BEAST_EXPECT(hybridOffers == kOffersAtTip - kMaxPersistentDeletes);
        }
        else
        {
            BEAST_EXPECT(regularOffers == 0);
            BEAST_EXPECT(hybridOffers == 0);
        }

        auto const carolBalance = env.balance(dex.carol, dex.usd);
        env(pay(dex.alice, dex.carol, dex.usd(10)),
            Path(~dex.usd),
            Sendmax(XRP(20)),
            Domain(dex.domainID));
        env.close();
        BEAST_EXPECT(env.balance(dex.carol, dex.usd) - carolBalance == dex.usd(10));
    }

    // A domain OfferCreate that crosses nothing walks past expired offers and
    // past hybrid offers of an owner who left the domain, and fails. The
    // expired offers are fewer than kMaxPersistentDeletes, and together with
    // the hybrid offers they are more.
    // Pre-fixCleanup3_6_0: all of them are deleted.
    // Post-fixCleanup3_6_0: the expired offers are deleted first, and the
    // hybrid offers become regular offers in the open book until the
    // deletions and moves together reach kMaxPersistentDeletes.
    void
    testExMemberHybridOffersAndDeletesAtDomainTip(FeatureBitset features)
    {
        testcase("Ex-member hybrid offers and expired offers at the domain book tip");

        constexpr std::uint32_t kExpiredOffers = kMaxPersistentDeletes / 2;
        constexpr std::uint32_t kHybridOffers = kMaxOffersToConsume - kExpiredOffers;
        static_assert(kExpiredOffers < kMaxPersistentDeletes);
        static_assert(kExpiredOffers + kHybridOffers > kMaxPersistentDeletes);

        Env env(*this, features);
        PermissionedDEX const dex(env);
        Account const devin("devin");
        Account const erin("erin");

        env.fund(XRP(100000), devin, erin);
        env.close();
        env.trust(dex.usd(1000), devin, erin);
        env.close();
        env(pay(dex.gw, devin, dex.usd(1000)));
        env(pay(dex.gw, erin, dex.usd(1000)));
        for (auto const& account : {devin, erin})
            env(credentials::create(account, dex.domainOwner, dex.credType));
        env.close();
        for (auto const& account : {devin, erin})
            env(credentials::accept(account, dex.domainOwner, dex.credType));
        env.close();

        auto const firstHybridSeq{env.seq(devin)};
        for (std::uint32_t i = 0; i < kHybridOffers; ++i)
        {
            env(offer(devin, XRP(1), dex.usd(1)), Txflags(tfHybrid), Domain(dex.domainID));
            if (i % 100 == 99)
                env.close();
        }
        env.close();
        auto const lastHybridSeq = firstHybridSeq + kHybridOffers - 1;

        env(credentials::deleteCred(dex.domainOwner, devin, dex.domainOwner, dex.credType));
        env.close();

        std::uint32_t const expiration =
            env.current()->header().parentCloseTime.time_since_epoch().count() + 100;
        auto const firstExpiredSeq{env.seq(erin)};
        for (std::uint32_t i = 0; i < kExpiredOffers; ++i)
        {
            auto jv = offer(erin, XRP(1), dex.usd(1));
            jv[sfExpiration.jsonName] = expiration;
            env(jv, Domain(dex.domainID));
            if (i % 100 == 99)
                env.close();
        }
        env.close();
        auto const lastExpiredSeq = firstExpiredSeq + kExpiredOffers - 1;
        env.close(std::chrono::seconds(100));

        // alice can use none of the offers.
        env(offer(dex.alice, dex.usd(1), XRP(1)),
            Txflags(tfImmediateOrCancel),
            Domain(dex.domainID),
            Ter(tecKILLED));
        env.close();

        std::size_t expiredOffers = 0;
        for (auto seq = firstExpiredSeq; seq <= lastExpiredSeq; ++seq)
        {
            if (offerExists(env, erin, seq))
                ++expiredOffers;
        }
        std::size_t regularOffers = 0;
        std::size_t hybridOffers = 0;
        for (auto seq = firstHybridSeq; seq <= lastHybridSeq; ++seq)
        {
            if (checkOffer(env, devin, seq, XRP(1), dex.usd(1)))
            {
                ++regularOffers;
            }
            else if (checkOffer(env, devin, seq, XRP(1), dex.usd(1), lsfHybrid, true))
            {
                ++hybridOffers;
            }
        }

        BEAST_EXPECT(expiredOffers == 0);
        if (features[fixCleanup3_6_0])
        {
            // Deletions and moves share the kMaxPersistentDeletes limit.
            BEAST_EXPECT(regularOffers == kMaxPersistentDeletes - kExpiredOffers);
            BEAST_EXPECT(hybridOffers == kHybridOffers - regularOffers);
        }
        else
        {
            BEAST_EXPECT(regularOffers == 0);
            BEAST_EXPECT(hybridOffers == 0);
        }
    }

    void
    testHybridOfferDirectories(FeatureBitset features)
    {
        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        std::vector<std::uint32_t> offerSeqs;
        offerSeqs.reserve(100);

        Book const domainBook{Issue(XRP), Issue(usd), domainID};
        Book const openBook{Issue(XRP), Issue(usd), std::nullopt};

        auto const domainDir = getBookDirKey(domainBook, XRP(10), usd(10));
        auto const openDir = getBookDirKey(openBook, XRP(10), usd(10));

        size_t dirCnt = 100;

        for (size_t i = 1; i <= dirCnt; i++)
        {
            auto const bobOfferSeq{env.seq(bob)};
            offerSeqs.emplace_back(bobOfferSeq);
            env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
            env.close();

            auto const sleOffer =
                env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobOfferSeq)));
            BEAST_EXPECT(sleOffer);
            BEAST_EXPECT(sleOffer->getFieldH256(sfBookDirectory) == domainDir);
            BEAST_EXPECT(sleOffer->getFieldArray(sfAdditionalBooks).size() == 1);
            BEAST_EXPECT(
                sleOffer->getFieldArray(sfAdditionalBooks)[0].getFieldH256(sfBookDirectory) ==
                openDir);

            BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), lsfHybrid, true));
            BEAST_EXPECT(checkDirectorySize(env, domainDir, i));
            BEAST_EXPECT(checkDirectorySize(env, openDir, i));
        }

        for (auto const offerSeq : offerSeqs)
        {
            env(offerCancel(bob, offerSeq));
            env.close();
            dirCnt--;
            BEAST_EXPECT(!offerExists(env, bob, offerSeq));
            BEAST_EXPECT(checkDirectorySize(env, domainDir, dirCnt));
            BEAST_EXPECT(checkDirectorySize(env, openDir, dirCnt));
        }
    }

    void
    testAutoBridge(FeatureBitset features)
    {
        testcase("Auto bridge");

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);
        auto const eur = gw["EUR"];

        for (auto const& account : {alice, bob, carol})
        {
            env(trust(account, eur(10000)));
            env.close();
        }

        env(pay(gw, carol, eur(1)));
        env.close();

        auto const aliceOfferSeq{env.seq(alice)};
        auto const bobOfferSeq{env.seq(bob)};
        env(offer(alice, XRP(100), usd(1)), Domain(domainID));
        env(offer(bob, eur(1), XRP(100)), Domain(domainID));
        env.close();

        // carol's offer should cross bob and alice's offers due to auto
        // bridging
        auto const carolOfferSeq{env.seq(carol)};
        env(offer(carol, usd(1), eur(1)), Domain(domainID));
        env.close();

        BEAST_EXPECT(!offerExists(env, bob, aliceOfferSeq));
        BEAST_EXPECT(!offerExists(env, bob, bobOfferSeq));
        BEAST_EXPECT(!offerExists(env, bob, carolOfferSeq));
    }

    void
    testExpiredCredentialCleanup(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_4_0];

        testcase << "Expired credential cleanup"
                 << (fixEnabled ? " (Cleanup3_4_0 enabled)" : " (Cleanup3_4_0 disabled)");

        TER const expectedExpiredCredTer = fixEnabled ? tecEXPIRED : tecNO_PERMISSION;

        auto const fundAccount =
            [](Env& env, Account const& account, Account const& gw, IOU const& usd) {
                env.fund(XRP(1000), account);
                env.close();
                env.trust(usd(1000), account);
                env.close();
                env(pay(gw, account, usd(100)));
                env.close();
            };

        auto const fundDevin = [&](Env& env, Account const& gw, IOU const& usd) {
            Account const devin("devin");
            fundAccount(env, devin, gw, usd);
            return devin;
        };

        auto const createExpiringCredential = [](Env& env,
                                                 Account const& subject,
                                                 Account const& issuer,
                                                 std::string const& credType) {
            auto jv = credentials::create(subject, issuer, credType);
            uint32_t const t = env.current()->header().parentCloseTime.time_since_epoch().count();
            jv[sfExpiration.jsonName] = t + 20;
            env(jv);
            env(credentials::accept(subject, issuer, credType));
            env.close();

            return keylet::credential(subject.id(), issuer.id(), makeSlice(credType));
        };

        auto const expectExpiredCredentialState = [&](Env const& env, Keylet const& credKey) {
            if (fixEnabled)
            {
                BEAST_EXPECT(!env.le(credKey));
            }
            else
            {
                BEAST_EXPECT(env.le(credKey));
            }
        };

        // A payment referencing a non-existent domain is rejected in preclaim.
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            UInt256 const badDomain{
                "F10D0CC9A0F9A3CBF585B80BE09A186483668FDBDD39AA7E3370F3649CE134"
                "E5"};

            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            env(pay(alice, bob, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(badDomain),
                Ter(tecNO_PERMISSION));
            env.close();
        }

        // OfferCreate with an expired credential.
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            Account const devin = fundDevin(env, gw, usd);
            auto const credKey = createExpiringCredential(env, devin, domainOwner, credType);
            BEAST_EXPECT(env.le(credKey));  // credential exists before expiry

            env.close(std::chrono::seconds(20));

            env(offer(devin, XRP(10), usd(10)), Domain(domainID), Ter(expectedExpiredCredTer));
            env.close();

            expectExpiredCredentialState(env, credKey);
        }

        // Payment where the sender's credential is expired.
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            Account const devin = fundDevin(env, gw, usd);
            auto const credKey = createExpiringCredential(env, devin, domainOwner, credType);

            auto const bobOfferSeq{env.seq(bob)};
            auto const bobCredKey =
                keylet::credential(bob.id(), domainOwner.id(), makeSlice(credType));
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(env.le(credKey));
            BEAST_EXPECT(env.le(bobCredKey));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));

            env.close(std::chrono::seconds(20));

            env(pay(devin, alice, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(expectedExpiredCredTer));
            env.close();

            expectExpiredCredentialState(env, credKey);
            BEAST_EXPECT(env.le(bobCredKey));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
        }

        // Payment where the destination's credential is expired.
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            Account const devin = fundDevin(env, gw, usd);
            auto const credKey = createExpiringCredential(env, devin, domainOwner, credType);

            auto const bobOfferSeq{env.seq(bob)};
            auto const bobCredKey =
                keylet::credential(bob.id(), domainOwner.id(), makeSlice(credType));
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(env.le(credKey));
            BEAST_EXPECT(env.le(bobCredKey));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));

            env.close(std::chrono::seconds(20));

            env(pay(alice, devin, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(expectedExpiredCredTer));
            env.close();

            expectExpiredCredentialState(env, credKey);
            BEAST_EXPECT(env.le(bobCredKey));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
        }

        // Payment where both sender and destination credentials are expired.
        {
            Env env(*this, features);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            Account const devin = fundDevin(env, gw, usd);
            Account const erin("erin");
            fundAccount(env, erin, gw, usd);

            auto const devinCredKey = createExpiringCredential(env, devin, domainOwner, credType);
            auto const erinCredKey = createExpiringCredential(env, erin, domainOwner, credType);

            auto const bobOfferSeq{env.seq(bob)};
            auto const bobCredKey =
                keylet::credential(bob.id(), domainOwner.id(), makeSlice(credType));
            env(offer(bob, XRP(10), usd(10)), Domain(domainID));
            env.close();

            BEAST_EXPECT(env.le(devinCredKey));
            BEAST_EXPECT(env.le(erinCredKey));
            BEAST_EXPECT(env.le(bobCredKey));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));

            env.close(std::chrono::seconds(20));

            env(pay(devin, erin, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(expectedExpiredCredTer));
            env.close();

            expectExpiredCredentialState(env, devinCredKey);
            expectExpiredCredentialState(env, erinCredKey);
            BEAST_EXPECT(env.le(bobCredKey));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
        }
    }

    void
    testExpiredCredentialAfterPathDry(FeatureBitset features)
    {
        // A payment that passes the domain check with one credential, while a
        // second credential has expired, and then fails on the path. With
        // fixCleanup3_6_0, the expired credential is deleted. Before it, only
        // tecEXPIRED keeps credential deletions.
        testcase << "Expired credential after a path failure"
                 << (features[fixCleanup3_6_0] ? " (fixCleanup3_6_0 enabled)"
                                               : " (fixCleanup3_6_0 disabled)");

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        Account const issuer("issuer2");
        Account const devin("devin");
        env.fund(XRP(1000), issuer, devin);
        env.close();

        std::string const validType = "valid";
        std::string const expiringType = "expiring";
        env(pdomain::setTx(
            issuer,
            {
                {.issuer = issuer, .credType = validType},
                {.issuer = issuer, .credType = expiringType},
            }));
        env.close();
        auto const domains = pdomain::getObjects(issuer, env);
        if (!BEAST_EXPECT(!domains.empty()))
            return;
        auto const domain2 = domains.begin()->first;

        for (auto const& account : {alice, devin})
        {
            env(credentials::create(account, issuer, validType));
            env(credentials::accept(account, issuer, validType));
        }
        auto jv = credentials::create(devin, issuer, expiringType);
        jv[sfExpiration.jsonName] =
            env.current()->header().parentCloseTime.time_since_epoch().count() + 20;
        env(jv);
        env(credentials::accept(devin, issuer, expiringType));
        env.close();
        auto const expiredKey =
            keylet::credential(devin.id(), issuer.id(), makeSlice(expiringType));
        BEAST_EXPECT(env.le(expiredKey));

        env.close(std::chrono::seconds(20));

        // The credential is expired in the ledger that the payment applies to.
        auto const sleCred = env.le(expiredKey);
        if (!BEAST_EXPECT(sleCred))
            return;
        BEAST_EXPECT(
            (*sleCred)[sfExpiration] <=
            env.current()->parentCloseTime().time_since_epoch().count());

        // The domain has no offers, so the payment fails on the path.
        env(pay(devin, alice, usd(10)),
            Path(~usd),
            Sendmax(XRP(10)),
            Domain(domain2),
            Ter(tecPATH_PARTIAL));
        env.close();

        BEAST_EXPECT(static_cast<bool>(env.le(expiredKey)) != features[fixCleanup3_6_0]);
    }

    void
    testHybridMalformedOffer(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_1_3];

        testcase << "Hybrid offer with empty AdditionalBooks"
                 << (fixEnabled ? " (fixCleanup3_1_3 enabled)" : " (fixCleanup3_1_3 disabled)");

        // offerInDomain has two code paths gated by fixCleanup3_1_3:
        //
        // pre-fix:  only rejects a hybrid offer when sfAdditionalBooks is
        //           entirely absent — an empty array (size 0) passes through.
        // post-fix: also rejects a hybrid offer whose sfAdditionalBooks array
        //           has size != 1 (i.e. 0 or >1 entries).
        //
        // We create a valid hybrid offer, then directly manipulate its SLE to
        // produce the size==0 case that cannot occur via normal transactions,
        // and verify that the two code paths produce the expected outcomes.
        //
        // Note: the PermissionedDEX invariant checker (ValidPermissionedDEX)
        // does not flag this malformation for ttPAYMENT — only for
        // ttOFFER_CREATE — so the without-fix payment completes as tesSUCCESS.

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        // Create a valid hybrid offer (sfAdditionalBooks has exactly 1 entry)
        auto const bobOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(10), usd(10)), Txflags(tfHybrid), Domain(domainID));
        env.close();
        BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));

        // Directly manipulate the offer SLE in the open ledger so that
        // sfAdditionalBooks is present but empty (size 0). This is the
        // malformed state that fixCleanup3_1_3 is designed to catch.
        auto const offerKey = keylet::offer(bob.id(), SeqProxy::rawSequence(bobOfferSeq));
        env.app().getOpenLedger().modify([&offerKey](OpenView& view, beast::Journal) {
            auto const sle = view.read(offerKey);
            if (!sle)
                return false;
            auto const replacement = std::make_shared<SLE>(*sle, sle->key());
            replacement->setFieldArray(sfAdditionalBooks, STArray{});
            view.rawReplace(replacement);
            return true;
        });

        if (fixEnabled)
        {
            // post-fixCleanup3_1_3: offerInDomain rejects the malformed
            // offer (size == 0), so no valid domain offer is found.
            env(pay(alice, carol, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
        }
        else
        {
            // pre-fixCleanup3_1_3: offerInDomain only checks for a missing
            // sfAdditionalBooks field; size == 0 passes through, so the
            // malformed offer is crossed and the payment succeeds.
            env(pay(alice, carol, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
        }
    }

    void
    testHybridOfferCrossingQuality(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_2_0];
        testcase << "Hybrid offer crossing quality"
                 << (fixEnabled ? " (fixCleanup3_2_0)" : " (pre-fix)");

        // Partially-crossed hybrid offer should have consistent quality
        // across both book directories.
        //
        // Steps:
        //   - Bob places a hybrid offer.
        //   - Alice places an opposing hybrid offer that partially crosses.
        //
        // Verify:
        //   - Domain-book key quality == its sfExchangeRate.
        //   - Post-fix: open-book key quality == domain-book key quality.
        //   - Pre-fix: open-book key quality != domain-book key quality
        //     (key used post-crossing rate, sfExchangeRate used pre-crossing).

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        // Bob places a hybrid offer: TakerPays = XRP(100), TakerGets = USD(40)
        auto const bobOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(100), usd(40)), Txflags(tfHybrid), Domain(domainID));
        env.close();
        BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));

        // Alice places a hybrid offer in the opposite direction that
        // partially crosses Bob's offer.
        // Alice: TakerPays = USD(100), TakerGets = XRP(300) (rate = 3 XRP/USD)
        // Bob's offer is at a better rate (2.5 XRP/USD) so crossing occurs.
        auto const aliceOfferSeq{env.seq(alice)};
        env(offer(alice, usd(100), XRP(300)), Txflags(tfHybrid), Domain(domainID));
        env.close();

        // After crossing, Alice's remaining offer should be placed.
        auto const sle = env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq)));
        BEAST_EXPECT(sle);
        BEAST_EXPECT(sle->isFieldPresent(sfAdditionalBooks));
        BEAST_EXPECT(sle->getFieldArray(sfAdditionalBooks).size() == 1);

        auto const domainDirKey = sle->getFieldH256(sfBookDirectory);
        auto const openDirKey =
            sle->getFieldArray(sfAdditionalBooks)[0].getFieldH256(sfBookDirectory);

        auto const domainQuality = getQuality(domainDirKey);
        auto const openQuality = getQuality(openDirKey);

        // Read the directory SLEs and check sfExchangeRate vs key quality.
        auto const domainDirSle = env.le(Keylet(ltDIR_NODE, domainDirKey));
        auto const openDirSle = env.le(Keylet(ltDIR_NODE, openDirKey));
        BEAST_EXPECT(domainDirSle);
        BEAST_EXPECT(openDirSle);

        auto const domainExRate = domainDirSle->getFieldU64(sfExchangeRate);
        auto const openExRate = openDirSle->getFieldU64(sfExchangeRate);
        auto const preCrossingQuality = std::uint64_t{5623825668291712342ULL};
        auto const postCrossingQuality = std::uint64_t{5623825668291712341ULL};

        // Domain directory: sfExchangeRate should always match key quality
        // (both use the pre-crossing rate). Correct behavior.
        BEAST_EXPECT(domainQuality == preCrossingQuality);
        BEAST_EXPECT(domainExRate == preCrossingQuality);
        BEAST_EXPECT(domainExRate == domainQuality);

        if (fixEnabled)
        {
            // Correct behavior: both directory keys use the pre-crossing rate.
            BEAST_EXPECT(openQuality == preCrossingQuality);
            BEAST_EXPECT(domainQuality == openQuality);

            // sfExchangeRate matches key quality on both directories.
            BEAST_EXPECT(openExRate == preCrossingQuality);
            BEAST_EXPECT(openExRate == openQuality);
        }
        else
        {
            // Wrong legacy behavior: the open-book directory key uses the
            // post-crossing rate instead of the domain-book rate.
            BEAST_EXPECT(openQuality == postCrossingQuality);
            BEAST_EXPECT(domainQuality != openQuality);

            // The open-book sfExchangeRate still uses the pre-crossing rate,
            // so it no longer matches the actual quality encoded in the
            // open-book directory key.
            BEAST_EXPECT(openExRate == preCrossingQuality);
            BEAST_EXPECT(openExRate != openQuality);
            BEAST_EXPECT(openExRate == domainQuality);
        }
    }

    void
    testBookExchangeRateFix(FeatureBitset features)
    {
        testcase("LedgerStateFix BookExchangeRate");

        // Use the pre-fix path to create a hybrid offer with a mismatched
        // sfExchangeRate, then apply LedgerStateFix to correct it.
        //
        // Steps:
        //   - Create a partially-crossed hybrid offer (pre-fixCleanup3_2_0)
        //     so the open-book directory has wrong sfExchangeRate.
        //   - Re-enable fixCleanup3_2_0 and submit a LedgerStateFix to
        //     repair the open-book directory's sfExchangeRate.
        //
        // Verify:
        //   - Before fix: sfExchangeRate != getQuality(key).
        //   - After fix: sfExchangeRate == getQuality(key).

        {
            // Amendment gate: BookExchangeRate fixes require fixCleanup3_2_0.
            Env env(*this, features - fixCleanup3_2_0);
            Account const carol{"carol"};

            env.fund(XRP(1000), carol);
            env.close();

            env(ledger_state_fix::bookExchangeRate(carol, UInt256{1}), Ter(temDISABLED));
        }

        {
            // Preflight check: BookExchangeRate fixes only accept their
            // required fix-specific field.
            Env env(*this, features);
            Account const carol{"carol"};

            env.fund(XRP(1000), carol);
            env.close();

            // BookExchangeRate fixes require sfBookDirectory.
            auto missingBookDirectory = ledger_state_fix::bookExchangeRate(carol, UInt256{1});
            missingBookDirectory.removeMember(sfBookDirectory.jsonName);
            env(missingBookDirectory, Ter(temINVALID));

            // BookExchangeRate fixes reject fields that belong to other
            // LedgerStateFix types.
            auto extraOwner = ledger_state_fix::bookExchangeRate(carol, UInt256{1});
            extraOwner[sfOwner.jsonName] = carol.human();
            env(extraOwner, Ter(temINVALID));

            // Post-fixCleanup3_5_0, a zero BookDirectory is malformed. The
            // pre-fix path is not testable: preclaim would read a zero key,
            // which trips a contract in Ledger::read.
            if (features[fixCleanup3_5_0])
            {
                UInt256 const zeroBookDir{};
                env(ledger_state_fix::bookExchangeRate(carol, zeroBookDir), Ter(temINVALID));
            }
        }

        {
            Env env(*this, features);
            auto const setup = PermissionedDEX(env);
            auto const fixFee = drops(env.current()->fees().increment);

            {
                // Preclaim check: the target directory must exist.
                env(ledger_state_fix::bookExchangeRate(setup.carol, UInt256{1}),
                    Fee(fixFee),
                    Ter(tecOBJECT_NOT_FOUND));
            }

            {
                // Preclaim check: the target directory must be a book root
                // page. Owner directories are ltDIR_NODE entries, but they do
                // not carry sfExchangeRate.
                auto const ownerDir = keylet::ownerDir(setup.bob.id());
                auto const ownerDirSle = env.le(ownerDir);
                BEAST_EXPECT(ownerDirSle);
                BEAST_EXPECT(!ownerDirSle->isFieldPresent(sfExchangeRate));

                env(ledger_state_fix::bookExchangeRate(setup.carol, ownerDir.key),
                    Fee(fixFee),
                    Ter(tecNO_PERMISSION));
            }

            {
                // Preclaim check: a correct sfExchangeRate leaves nothing to
                // repair.
                auto const bobOfferSeq{env.seq(setup.bob)};
                env(offer(setup.bob, XRP(100), setup.usd(40)));
                env.close();

                auto const sle =
                    env.le(keylet::offer(setup.bob.id(), SeqProxy::rawSequence(bobOfferSeq)));
                BEAST_EXPECT(sle);

                auto const dirKey = sle->getFieldH256(sfBookDirectory);
                {
                    auto const dirSle = env.le(Keylet(ltDIR_NODE, dirKey));
                    BEAST_EXPECT(dirSle);
                    auto const exchangeRate = dirSle->getFieldU64(sfExchangeRate);
                    auto const quality = getQuality(dirKey);
                    BEAST_EXPECT(exchangeRate == quality);
                }

                env(ledger_state_fix::bookExchangeRate(setup.carol, dirKey),
                    Fee(fixFee),
                    Ter(tecNO_PERMISSION));
            }
        }

        {
            // Repair path: start without fixCleanup3_2_0 to produce the
            // mismatch, then enable the amendment and fix it.
            Env env(*this, features - fixCleanup3_2_0);
            auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
                PermissionedDEX(env);

            // Bob places a hybrid offer.
            env(offer(bob, XRP(100), usd(40)), Txflags(tfHybrid), Domain(domainID));
            env.close();

            // Alice partially crosses Bob.
            auto const aliceOfferSeq{env.seq(alice)};
            env(offer(alice, usd(100), XRP(300)), Txflags(tfHybrid), Domain(domainID));
            env.close();

            auto const sle =
                env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq)));
            BEAST_EXPECT(sle);

            auto const openDirKey =
                sle->getFieldArray(sfAdditionalBooks)[0].getFieldH256(sfBookDirectory);

            auto const preCrossingQuality = std::uint64_t{5623825668291712342ULL};
            auto const postCrossingQuality = std::uint64_t{5623825668291712341ULL};

            // Confirm mismatch exists.
            {
                auto const dirSle = env.le(Keylet(ltDIR_NODE, openDirKey));
                BEAST_EXPECT(dirSle);
                auto const exchangeRate = dirSle->getFieldU64(sfExchangeRate);
                auto const quality = getQuality(openDirKey);
                BEAST_EXPECT(exchangeRate == preCrossingQuality);
                BEAST_EXPECT(quality == postCrossingQuality);
                BEAST_EXPECT(exchangeRate != quality);
            }

            // Enable fixCleanup3_2_0 and apply the LedgerStateFix.
            env.enableFeature(fixCleanup3_2_0);
            env.close();

            auto const fixFee = drops(env.current()->fees().increment);
            env(ledger_state_fix::bookExchangeRate(carol, openDirKey), Fee(fixFee));
            env.close();

            // Confirm sfExchangeRate now matches the key quality.
            {
                auto const dirSle = env.le(Keylet(ltDIR_NODE, openDirKey));
                BEAST_EXPECT(dirSle);
                auto const exchangeRate = dirSle->getFieldU64(sfExchangeRate);
                auto const quality = getQuality(openDirKey);
                BEAST_EXPECT(exchangeRate == postCrossingQuality);
                BEAST_EXPECT(quality == postCrossingQuality);
                BEAST_EXPECT(exchangeRate == quality);
            }

            // Submitting again should fail — nothing to fix.
            env(ledger_state_fix::bookExchangeRate(carol, openDirKey),
                Fee(fixFee),
                Ter(tecNO_PERMISSION));
        }
    }

    void
    testCancelRegularOfferWithDomainCreate(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_2_0];

        testcase << "Cancel regular offer via domain OfferCreate"
                 << (fixEnabled ? " (fixCleanup3_2_0 enabled)" : " (fixCleanup3_2_0 disabled)");

        // An OfferCreate with sfDomainID and sfOfferSequence pointing to
        // the user's own non-domain offer should atomically cancel the
        // regular offer and place the new domain offer.
        //
        // Pre-fixCleanup3_2_0: ValidPermissionedDEX flagged the deleted
        // regular offer, so the transaction failed with tecINVARIANT_FAILED.
        // Post-fixCleanup3_2_0: the invariant ignores deletions and the
        // transaction succeeds.

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        auto const regularSeq = env.seq(bob);
        env(offer(bob, XRP(10), usd(10)));
        env.close();
        BEAST_EXPECT(checkOffer(env, bob, regularSeq, XRP(10), usd(10), 0, false));

        auto const domainSeq = env.seq(bob);
        if (fixEnabled)
        {
            env(offer(bob, XRP(20), usd(20)),
                Domain(domainID),
                Json(jss::OfferSequence, regularSeq));
            env.close();
            BEAST_EXPECT(!offerExists(env, bob, regularSeq));
            BEAST_EXPECT(checkOffer(env, bob, domainSeq, XRP(20), usd(20), 0, true));
        }
        else
        {
            env(offer(bob, XRP(20), usd(20)),
                Domain(domainID),
                Json(jss::OfferSequence, regularSeq),
                Ter(tecINVARIANT_FAILED));
            env.close();
            BEAST_EXPECT(offerExists(env, bob, regularSeq));
            BEAST_EXPECT(!offerExists(env, bob, domainSeq));
        }
    }

    void
    testDomainOfferInWrongBook(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_4_0];

        testcase << "Domain offer indexed in the wrong domain book"
                 << (fixEnabled ? " (fixCleanup3_4_0 enabled)" : " (fixCleanup3_4_0 disabled)");

        // Bob (a member of domains A and B) places an offer in domain A's
        // book, which we then corrupt to claim domain B while it stays in
        // domain A's book. A payment routed through domain A meets this offer.
        //
        // - With fixCleanup3_4_0: OfferStream sees the offer's domain (B)
        //   mismatch the book (A) and errors out -> tecPATH_PARTIAL.
        // - Without it: OfferStream only checks the offer's own domain (B,
        //   which Bob is in), so it is used; the invariant then catches the
        //   mismatch -> tecINVARIANT_FAILED.
        //
        // Either way the payment fails and the offer is left untouched.

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        // A second domain that Bob also belongs to.
        Account const bobAcct = bob;
        auto const domainID2 =
            setupDomain(env, {bobAcct}, Account("permdex-domainOwner2"), "permdex-cred2");

        // Bob places a domain offer in domain A's book.
        auto const bobOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(10), usd(10)), Domain(domainID));
        env.close();
        BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));

        // Corrupt the offer: point its sfDomainID at domain B while it stays
        // indexed in domain A's book directory.
        auto const offerKey = keylet::offer(bob.id(), SeqProxy::rawSequence(bobOfferSeq));
        env.app().getOpenLedger().modify([&offerKey, &domainID2](OpenView& view, beast::Journal) {
            auto const sle = view.read(offerKey);
            if (!sle)
                return false;
            auto const replacement = std::make_shared<SLE>(*sle, sle->key());
            replacement->setFieldH256(sfDomainID, domainID2);
            view.rawReplace(replacement);
            return true;
        });

        if (fixEnabled)
        {
            // With the fix: OfferStream rejects the mismatched offer.
            env(pay(alice, carol, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
        }
        else
        {
            // Without the fix: the offer is used, then the invariant
            // rejects the whole transaction.
            env(pay(alice, carol, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecINVARIANT_FAILED));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
        }
    }

    void
    testDomainBookOfferMissingDomain(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_4_0];

        testcase << "Offer without a domain indexed in a domain book"
                 << (fixEnabled ? " (fixCleanup3_4_0 enabled)" : " (fixCleanup3_4_0 disabled)");

        // Same corruption as testDomainOfferInWrongBook, except the offer
        // loses sfDomainID entirely instead of pointing at another domain
        // while it stays indexed in domain A's book.
        //
        // - With fixCleanup3_4_0: OfferStream sees an offer that claims no
        //   domain in a domain book and errors out -> tecPATH_PARTIAL.
        // - Without it: neither the domain mismatch check nor the domain
        //   membership check fires (both are gated on sfDomainID being
        //   present), and the invariant does not catch it either because the
        //   offer is fully consumed and deleted. The payment succeeds using an
        //   offer that was never credential checked.

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainID, credType] =
            PermissionedDEX(env);

        // Bob places a domain offer in domain A's book.
        auto const bobOfferSeq{env.seq(bob)};
        env(offer(bob, XRP(10), usd(10)), Domain(domainID));
        env.close();
        BEAST_EXPECT(checkOffer(env, bob, bobOfferSeq, XRP(10), usd(10), 0, true));

        // Corrupt the offer: drop sfDomainID while it stays indexed in domain
        // A's book directory.
        auto const offerKey = keylet::offer(bob.id(), SeqProxy::rawSequence(bobOfferSeq));
        env.app().getOpenLedger().modify([&offerKey](OpenView& view, beast::Journal) {
            auto const sle = view.read(offerKey);
            if (!sle)
                return false;
            auto const replacement = std::make_shared<SLE>(*sle, sle->key());
            replacement->makeFieldAbsent(sfDomainID);
            view.rawReplace(replacement);
            return true;
        });

        auto const carolBefore = env.balance(carol, usd);

        if (fixEnabled)
        {
            // With the fix: OfferStream rejects the domainless offer.
            env(pay(alice, carol, usd(10)),
                Path(~usd),
                Sendmax(XRP(10)),
                Domain(domainID),
                Ter(tecPATH_PARTIAL));
            BEAST_EXPECT(offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(env.balance(carol, usd) - carolBefore == usd(0));
        }
        else
        {
            // Without the fix: the offer is silently usable in the domain
            // book, and the payment goes through.
            env(pay(alice, carol, usd(10)), Path(~usd), Sendmax(XRP(10)), Domain(domainID));
            BEAST_EXPECT(!offerExists(env, bob, bobOfferSeq));
            BEAST_EXPECT(env.balance(carol, usd) - carolBefore == usd(10));
        }
    }

    void
    testReplaceDomainOfferWithOtherDomainOffer(FeatureBitset features)
    {
        bool const fixEnabled = features[fixCleanup3_4_0];

        testcase << "Replace domain offer via OfferCreate"
                 << (fixEnabled ? " (fixCleanup3_4_0 enabled)" : " (fixCleanup3_4_0 disabled)");

        Env env(*this, features);
        auto const& [gw, domainOwner, alice, bob, carol, usd, domainA, credType] =
            PermissionedDEX(env);

        Account const domainOwnerB("permdex-domainOwnerB");
        auto const domainB =
            setupDomain(env, {alice, bob, carol, gw}, domainOwnerB, "permdex-other-domain");
        BEAST_EXPECT(domainA != domainB);

        auto const oldSeq = env.seq(alice);
        env(offer(alice, usd(100), XRP(1)), Domain(domainA));
        env.close();

        BEAST_EXPECT(checkOffer(env, alice, oldSeq, usd(100), XRP(1), 0, true));
        auto const oldOffer = env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(oldSeq)));
        if (!BEAST_EXPECT(oldOffer))
            return;
        BEAST_EXPECT(oldOffer->getFieldH256(sfDomainID) == domainA);

        auto const newSeq = env.seq(alice);
        // The invariant should reject mixing active Permissioned DEX domains,
        // not a domain that is only touched because its offer is being deleted.
        if (fixEnabled)
        {
            env(offer(alice, usd(100), XRP(2)), Domain(domainB), Json(jss::OfferSequence, oldSeq));
            env.close();

            BEAST_EXPECT(!offerExists(env, alice, oldSeq));
            BEAST_EXPECT(checkOffer(env, alice, newSeq, usd(100), XRP(2), 0, true));
            auto const newOffer = env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(newSeq)));
            if (!BEAST_EXPECT(newOffer))
                return;
            BEAST_EXPECT(newOffer->getFieldH256(sfDomainID) == domainB);
        }
        else
        {
            env(offer(alice, usd(100), XRP(2)),
                Domain(domainB),
                Json(jss::OfferSequence, oldSeq),
                Ter(tecINVARIANT_FAILED));
            env.close();

            BEAST_EXPECT(checkOffer(env, alice, oldSeq, usd(100), XRP(1), 0, true));
            BEAST_EXPECT(!offerExists(env, alice, newSeq));
        }
    }

public:
    void
    run() override
    {
        FeatureBitset const all{jtx::testableAmendments()};

        // Test domain offer (w/o hybrid)
        testOfferCreate(all);
        testOfferCreate(all - fixCleanup3_2_0);
        testOfferCreate(all - fixCleanup3_4_0);
        testPayment(all);
        testPayment(all - fixCleanup3_2_0);
        testBookStep(all);
        testRippling(all);
        testOfferTokenIssuerInDomain(all);
        testRemoveUnfundedOffer(all);
        testAmmNotUsed(all);
        testAmmQualityNotLeaked(all);
        testAmmQualityNotLeaked(all - fixCleanup3_3_0);
        testAutoBridge(all);
        testExpiredCredentialCleanup(all);
        testExpiredCredentialCleanup(all - fixCleanup3_4_0);
        testExpiredCredentialCleanup(all - fixCleanup3_6_0);
        testExpiredCredentialAfterPathDry(all);
        testExpiredCredentialAfterPathDry(all - fixCleanup3_6_0);

        // Test hybrid offers
        testHybridOfferCreate(all);
        testHybridBookStep(all);
        testHybridInvalidOffer(all - fixCleanup3_3_0);
        testHybridInvalidOffer(all);
        testHybridOpenBookAfterCredentialExpiry(all);
        testExMemberHybridOfferKilledDomainOfferCreate(all);
        testExMemberHybridOfferKilledDomainOfferCreate(all - fixCleanup3_6_0);
        testExMemberHybridOfferDomainOfferCreate(all);
        testExMemberHybridOfferDomainOfferCreate(all - fixCleanup3_6_0);
        testExMemberHybridOfferDomainPayment(all);
        testExMemberHybridOfferDomainPayment(all - fixCleanup3_6_0);
        testExMemberHybridOfferPlacedDomainOfferCreate(all);
        testExMemberHybridOfferPlacedDomainOfferCreate(all - fixCleanup3_6_0);
        testExMemberHybridOfferCompetingPath(all);
        testExMemberHybridOfferCompetingPath(all - fixCleanup3_6_0);
        testExMemberHybridOffersAtDomainTip(all);
        testExMemberHybridOffersAtDomainTip(all - fixCleanup3_6_0);
        testExMemberHybridOffersAndDeletesAtDomainTip(all);
        testExMemberHybridOffersAndDeletesAtDomainTip(all - fixCleanup3_6_0);
        testHybridOfferDirectories(all);
        testHybridMalformedOffer(all);
        testHybridMalformedOffer(all - fixCleanup3_1_3);
        testHybridOfferCrossingQuality(all);
        testHybridOfferCrossingQuality(all - fixCleanup3_2_0);
        testBookExchangeRateFix(all);

        // Cancelling a regular offer in a domain OfferCreate is allowed
        // only after fixCleanup3_2_0.
        testCancelRegularOfferWithDomainCreate(all);
        testCancelRegularOfferWithDomainCreate(all - fixCleanup3_2_0);

        // A domain offer indexed in the wrong domain book is caught only
        // after fixCleanup3_4_0. (Not an existing bug, but defensive testing)
        testDomainOfferInWrongBook(all);
        testDomainOfferInWrongBook(all - fixCleanup3_4_0);
        testDomainBookOfferMissingDomain(all);
        testDomainBookOfferMissingDomain(all - fixCleanup3_4_0);

        testReplaceDomainOfferWithOtherDomainOffer(all);
        testReplaceDomainOfferWithOtherDomainOffer(all - fixCleanup3_4_0);
    }
};

BEAST_DEFINE_TESTSUITE(PermissionedDEX, app, xrpl);

}  // namespace xrpl::test
