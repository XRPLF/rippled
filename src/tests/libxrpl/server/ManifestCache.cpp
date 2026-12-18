#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/server/Manifest.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

// A master key with a fresh ephemeral signing key pair per rotation.
struct Validator
{
    SecretKey masterSecret;
    PublicKey masterPublic;
    std::pair<PublicKey, SecretKey> signing;

    Validator()
        : masterSecret(randomSecretKey())
        , masterPublic(derivePublicKey(KeyType::Ed25519, masterSecret))
        , signing(randomKeyPair(KeyType::Secp256k1))
    {
    }

    [[nodiscard]] Manifest
    manifest(std::uint32_t seq) const
    {
        STObject st(sfGeneric);
        st[sfSequence] = seq;
        st[sfPublicKey] = masterPublic;
        if (seq != std::numeric_limits<std::uint32_t>::max())
        {
            st[sfSigningPubKey] = signing.first;
            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, signing.second);
        }
        sign(st, HashPrefix::Manifest, KeyType::Ed25519, masterSecret, sfMasterSignature);

        Serializer s;
        st.add(s);
        auto m = deserializeManifest(std::string(static_cast<char const*>(s.data()), s.size()));
        return std::move(*m);  // NOLINT(bugprone-unchecked-optional-access)
    }

    [[nodiscard]] Manifest
    revocation() const
    {
        return manifest(std::numeric_limits<std::uint32_t>::max());
    }

    // New signing key, as a validator does when it rotates.
    void
    rotate()
    {
        signing = randomKeyPair(KeyType::Secp256k1);
    }
};

constexpr auto kCapped = ManifestRateLimitCapPolicy::Capped;
constexpr auto kUncapped = ManifestRateLimitCapPolicy::Uncapped;

/**
 * Fixture with a capped manifest cache on a manual clock, for the untrusted tier tests.
 */
struct ManifestCacheTiers : public ::testing::Test
{
    static constexpr std::size_t kMax = 3;
    static constexpr std::size_t kProbation = kMax * kProbationMultiplier;
    static constexpr std::size_t kRecent = kMax * kRecentValidatorsMultiplier;

    TestStopwatch clock;
    ManifestCache cache{beast::Journal(beast::Journal::getNullSink()), kMax, clock};

    /**
     * Find the untrusted tier of a cached master key.
     *
     * A key that is not in the cache fails the test.
     *
     * @param masterKey The master public key to look up.
     * @return The tier of the key, or no value if the key is not in an untrusted tier.
     */
    std::optional<UntrustedTier>
    tierOf(PublicKey const& masterKey) const
    {
        std::optional<UntrustedTier> found;
        bool seen = false;
        cache.forEachManifest(
            [](std::size_t) {},
            [&](Manifest const& m, std::optional<UntrustedTier> tier) {
                if (m.masterKey == masterKey)
                {
                    seen = true;
                    found = tier;
                }
            });
        EXPECT_TRUE(seen) << "master key not cached";
        return found;
    }

    /**
     * Check if the cache holds a manifest for a master key.
     *
     * @param masterKey The master public key to look up.
     * @return True if the cache has a sequence for the key.
     */
    bool
    cached(PublicKey const& masterKey) const
    {
        return cache.getSequence(masterKey).has_value();
    }

    /**
     * Count the manifests in the cache.
     *
     * @return The number of cached manifests.
     */
    std::size_t
    size() const
    {
        std::size_t n = 0;
        cache.forEachManifest([&n](Manifest const&) { ++n; });
        return n;
    }

    /**
     * Promote a probation key by feeding a validation from its signing key.
     *
     * @param v The validator to admit to probation and then promote.
     */
    void
    promote(Validator const& v)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
        ASSERT_TRUE(cache.noteKeyUse(v.signing.first).has_value());
        ASSERT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);
    }

    /**
     * Admit a new key whose validation arrived first.
     *
     * The key passes a full probation tier. It is live if a slot is free, else it goes into
     * probation.
     *
     * @param v The validator whose validation arrives before its manifest.
     * @return The disposition of the manifest.
     */
    ManifestDisposition
    admitValidated(Validator const& v)
    {
        EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());
        return cache.applyManifest(v.manifest(0), kCapped);
    }

    /**
     * Fill the live tier directly, leaving probation untouched.
     *
     * @param vs The validators to make live.
     */
    void
    fillLive(std::vector<Validator> const& vs)
    {
        for (auto const& v : vs)
        {
            ASSERT_EQ(admitValidated(v), ManifestDisposition::Accepted);
            ASSERT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);
        }
    }
};

}  // namespace

TEST(ManifestDisposition, to_string_new_values)
{
    EXPECT_EQ(to_string(ManifestDisposition::AcceptedProbation), "acceptedProbation");
    EXPECT_EQ(to_string(ManifestDisposition::UntrustedThrottled), "untrustedThrottled");
}

// A default-constructed cache enforces the production cap. Assert against the
// named constant, never a copied literal.
TEST(ManifestCache, default_cap_uses_production_constant)
{
    ManifestCache const cache;
    EXPECT_EQ(cache.maxUntrustedCount(), kMaxUntrustedCount);
}

// A1: a new capped key lands in probation, resolvable but not counted in seq_.
TEST_F(ManifestCacheTiers, first_sight_capped_enters_probation)
{
    Validator const v;
    auto const seq = cache.sequence();

    EXPECT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    EXPECT_EQ(cache.sequence(), seq);
    EXPECT_EQ(cache.getMasterKey(v.signing.first), v.masterPublic);
    EXPECT_EQ(cache.getSigningKey(v.masterPublic), v.signing.first);
    EXPECT_EQ(cache.getSequence(v.masterPublic), 0u);
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);
}

// A2: a validation seen before the manifest earns a live slot on arrival.
TEST_F(ManifestCacheTiers, first_sight_recently_validated_is_live)
{
    Validator const v;
    EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());

    auto const seq = cache.sequence();
    EXPECT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::Accepted);
    EXPECT_GT(cache.sequence(), seq);
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);
}

// A2 fallback: a validation older than the liveness window does not count.
TEST_F(ManifestCacheTiers, first_sight_expired_validation_enters_probation)
{
    Validator const v;
    EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());
    clock.advance(kLivenessWindow);

    EXPECT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);
}

// A1 at capacity, F3: with live and probation full, a flood of new keys that
// never validate is refused before the signature check and displaces nothing;
// a new key that has validated enters probation and displaces the oldest.
TEST_F(ManifestCacheTiers, probation_displaces_oldest)
{
    std::vector<Validator> const live(kMax);
    fillLive(live);
    std::vector<Validator> const vs(kProbation);
    for (auto const& v : vs)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }
    auto const seq = cache.sequence();

    std::vector<Validator> const flood(kProbation);
    for (auto const& v : flood)
    {
        EXPECT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::UntrustedCapacity);
        EXPECT_FALSE(cached(v.masterPublic));
    }
    EXPECT_EQ(cache.sequence(), seq);
    EXPECT_EQ(size(), kMax + kProbation);
    for (auto const& v : vs)
        EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);

    Validator const validated;
    EXPECT_EQ(admitValidated(validated), ManifestDisposition::AcceptedProbation);
    EXPECT_EQ(cache.sequence(), seq);
    EXPECT_EQ(size(), kMax + kProbation);
    EXPECT_FALSE(cached(vs[0].masterPublic));
    EXPECT_EQ(cache.getMasterKey(vs[0].signing.first), vs[0].signing.first);
    EXPECT_EQ(tierOf(validated.masterPublic), UntrustedTier::Probation);

    // The displaced key is refused until it validates again, then re-enters
    // as first sight.
    EXPECT_EQ(
        cache.applyManifest(vs[0].manifest(0), kCapped), ManifestDisposition::UntrustedCapacity);
    EXPECT_EQ(admitValidated(vs[0]), ManifestDisposition::AcceptedProbation);
    EXPECT_FALSE(cached(vs[1].masterPublic));
    EXPECT_EQ(cache.sequence(), seq);
}

// A3, A4: an update inside the interval is stored (resolvable, not counted in
// seq_); after the interval a probation key stays in probation.
TEST_F(ManifestCacheTiers, probation_update_throttled)
{
    Validator v;
    ASSERT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    auto const firstSigning = v.signing.first;
    v.rotate();

    auto const seq = cache.sequence();
    EXPECT_EQ(cache.applyManifest(v.manifest(1), kCapped), ManifestDisposition::UntrustedThrottled);
    EXPECT_EQ(cache.sequence(), seq);
    EXPECT_EQ(cache.getSequence(v.masterPublic), 1u);
    EXPECT_EQ(cache.getSigningKey(v.masterPublic), v.signing.first);
    EXPECT_EQ(cache.getMasterKey(firstSigning), firstSigning);
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);

    // The throttled store does not move the window: still inside it.
    clock.advance(kUntrustedUpdateMinInterval / 2);
    v.rotate();
    EXPECT_EQ(cache.applyManifest(v.manifest(2), kCapped), ManifestDisposition::UntrustedThrottled);

    clock.advance(kUntrustedUpdateMinInterval / 2);
    v.rotate();
    EXPECT_EQ(cache.applyManifest(v.manifest(3), kCapped), ManifestDisposition::AcceptedProbation);
    EXPECT_EQ(cache.sequence(), seq);
    EXPECT_EQ(cache.getSequence(v.masterPublic), 3u);
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);
}

// A4: an update does not refresh a probation key's place in the order, so
// the oldest unvalidated key is still the one displaced.
TEST_F(ManifestCacheTiers, probation_update_keeps_order)
{
    std::vector<Validator> const live(kMax);
    fillLive(live);
    std::vector<Validator> vs(kProbation);
    for (auto const& v : vs)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    clock.advance(kUntrustedUpdateMinInterval);
    vs[0].rotate();
    ASSERT_EQ(
        cache.applyManifest(vs[0].manifest(1), kCapped), ManifestDisposition::AcceptedProbation);

    Validator const fresh;
    ASSERT_EQ(admitValidated(fresh), ManifestDisposition::AcceptedProbation);
    EXPECT_FALSE(cached(vs[0].masterPublic));
    for (std::size_t i = 1; i < vs.size(); ++i)
        EXPECT_EQ(tierOf(vs[i].masterPublic), UntrustedTier::Probation);
    EXPECT_EQ(tierOf(fresh.masterPublic), UntrustedTier::Probation);
}

// A3, B2: a throttled update to a live key is stored and served (seq_ bumps)
// but relayed only by the first validation after the interval, once.
TEST_F(ManifestCacheTiers, live_update_throttled_relays_on_validation)
{
    Validator v;
    promote(v);
    v.rotate();
    auto m = v.manifest(1);
    auto const serialized = m.serialized;

    auto const seq = cache.sequence();
    EXPECT_EQ(cache.applyManifest(std::move(m), kCapped), ManifestDisposition::UntrustedThrottled);
    EXPECT_GT(cache.sequence(), seq);
    EXPECT_EQ(cache.getSequence(v.masterPublic), 1u);
    EXPECT_EQ(cache.getSigningKey(v.masterPublic), v.signing.first);
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);

    // Inside the interval: liveness refreshed, nothing relayed.
    clock.advance(kUntrustedUpdateMinInterval / 2);
    EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());

    clock.advance(kUntrustedUpdateMinInterval / 2);
    auto const relay = cache.noteKeyUse(v.signing.first);
    ASSERT_TRUE(relay.has_value());
    EXPECT_EQ(*relay, serialized);  // NOLINT(bugprone-unchecked-optional-access)
    EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);

    // The release restarts the window.
    v.rotate();
    EXPECT_EQ(cache.applyManifest(v.manifest(2), kCapped), ManifestDisposition::UntrustedThrottled);
    clock.advance(kUntrustedUpdateMinInterval);
    v.rotate();
    EXPECT_EQ(cache.applyManifest(v.manifest(3), kCapped), ManifestDisposition::Accepted);
}

// A3, A5: an accepted update supersedes a pending relay, and a probation
// key's pending relay is covered by its promotion.
TEST_F(ManifestCacheTiers, deferred_relay_superseded_by_update)
{
    Validator live;
    promote(live);
    live.rotate();
    EXPECT_EQ(
        cache.applyManifest(live.manifest(1), kCapped), ManifestDisposition::UntrustedThrottled);

    clock.advance(kUntrustedUpdateMinInterval);
    live.rotate();
    EXPECT_EQ(cache.applyManifest(live.manifest(2), kCapped), ManifestDisposition::Accepted);
    EXPECT_FALSE(cache.noteKeyUse(live.signing.first).has_value());

    Validator probation;
    ASSERT_EQ(
        cache.applyManifest(probation.manifest(0), kCapped),
        ManifestDisposition::AcceptedProbation);
    probation.rotate();
    EXPECT_EQ(
        cache.applyManifest(probation.manifest(1), kCapped),
        ManifestDisposition::UntrustedThrottled);
    EXPECT_TRUE(cache.noteKeyUse(probation.signing.first).has_value());
    EXPECT_EQ(tierOf(probation.masterPublic), UntrustedTier::Live);
    clock.advance(kUntrustedUpdateMinInterval);
    EXPECT_FALSE(cache.noteKeyUse(probation.signing.first).has_value());
}

// B3, A3: the promotion relay starts the interval, so an update just short
// of it is held and released by the first validation after it.
TEST_F(ManifestCacheTiers, promotion_starts_relay_interval)
{
    Validator v;
    ASSERT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    clock.advance(kUntrustedUpdateMinInterval / 2);
    ASSERT_TRUE(cache.noteKeyUse(v.signing.first).has_value());

    clock.advance(kUntrustedUpdateMinInterval - std::chrono::seconds{1});
    v.rotate();
    auto m = v.manifest(1);
    auto const serialized = m.serialized;
    EXPECT_EQ(cache.applyManifest(std::move(m), kCapped), ManifestDisposition::UntrustedThrottled);
    EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());

    clock.advance(std::chrono::seconds{1});
    auto const relay = cache.noteKeyUse(v.signing.first);
    ASSERT_TRUE(relay.has_value());
    EXPECT_EQ(*relay, serialized);  // NOLINT(bugprone-unchecked-optional-access)
}

// A11: a stale replay inside the interval is reported as Stale, not
// throttled, so callers keep today's diagnostics.
TEST_F(ManifestCacheTiers, stale_replay_not_throttled)
{
    Validator const v;
    ASSERT_EQ(cache.applyManifest(v.manifest(1), kCapped), ManifestDisposition::AcceptedProbation);

    EXPECT_EQ(cache.applyManifest(v.manifest(1), kCapped), ManifestDisposition::Stale);
    EXPECT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::Stale);
}

// A6, A7: revocations bypass the throttle in both tiers.
TEST_F(ManifestCacheTiers, revocation_not_throttled)
{
    Validator const probation;
    ASSERT_EQ(
        cache.applyManifest(probation.manifest(0), kCapped),
        ManifestDisposition::AcceptedProbation);
    EXPECT_EQ(
        cache.applyManifest(probation.revocation(), kCapped),
        ManifestDisposition::AcceptedProbation);
    EXPECT_TRUE(cache.revoked(probation.masterPublic));
    EXPECT_EQ(tierOf(probation.masterPublic), UntrustedTier::Probation);

    Validator const live;
    promote(live);
    auto const seq = cache.sequence();
    EXPECT_EQ(cache.applyManifest(live.revocation(), kCapped), ManifestDisposition::Accepted);
    EXPECT_GT(cache.sequence(), seq);
    EXPECT_TRUE(cache.revoked(live.masterPublic));
    EXPECT_EQ(tierOf(live.masterPublic), UntrustedTier::Live);
}

// A9: uncapped arrivals have no tier and are never throttled.
TEST_F(ManifestCacheTiers, uncapped_never_throttled)
{
    Validator v;
    for (std::uint32_t seq = 0; seq < 3; ++seq)
    {
        EXPECT_EQ(cache.applyManifest(v.manifest(seq), kUncapped), ManifestDisposition::Accepted);
        v.rotate();
    }
    EXPECT_EQ(tierOf(v.masterPublic), std::nullopt);
}

// A9, A8: an uncapped update to a tiered key drops the tier; the key is then
// a formerly-listed key and later capped updates run today's path.
TEST_F(ManifestCacheTiers, uncapped_update_clears_tier)
{
    Validator v;
    ASSERT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    v.rotate();

    EXPECT_EQ(cache.applyManifest(v.manifest(1), kUncapped), ManifestDisposition::Accepted);
    EXPECT_EQ(tierOf(v.masterPublic), std::nullopt);

    v.rotate();
    EXPECT_EQ(cache.applyManifest(v.manifest(2), kCapped), ManifestDisposition::Accepted);
    EXPECT_EQ(tierOf(v.masterPublic), std::nullopt);
}

// A9 on a live key frees its slot: a fourth key promotes with no sweep.
TEST_F(ManifestCacheTiers, uncapped_update_frees_live_slot)
{
    std::vector<Validator> vs(kMax);
    for (auto const& v : vs)
        promote(v);

    Validator const d;
    ASSERT_EQ(cache.applyManifest(d.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    EXPECT_FALSE(cache.noteKeyUse(d.signing.first).has_value());
    EXPECT_EQ(tierOf(d.masterPublic), UntrustedTier::Probation);

    vs[0].rotate();
    EXPECT_EQ(cache.applyManifest(vs[0].manifest(1), kUncapped), ManifestDisposition::Accepted);
    EXPECT_EQ(tierOf(vs[0].masterPublic), std::nullopt);

    EXPECT_TRUE(cache.noteKeyUse(d.signing.first).has_value());
    EXPECT_EQ(tierOf(d.masterPublic), UntrustedTier::Live);
}

// A10: listing a key drops its tier in either tier and bumps seq_, since a
// withheld probation manifest now goes out as trusted.
TEST_F(ManifestCacheTiers, promote_to_trusted_clears_tier)
{
    Validator probation;
    ASSERT_EQ(
        cache.applyManifest(probation.manifest(0), kCapped),
        ManifestDisposition::AcceptedProbation);
    auto seq = cache.sequence();
    cache.promoteToTrusted(probation.masterPublic);
    EXPECT_EQ(cache.sequence(), seq + 1);
    EXPECT_EQ(tierOf(probation.masterPublic), std::nullopt);
    probation.rotate();
    EXPECT_EQ(cache.applyManifest(probation.manifest(1), kCapped), ManifestDisposition::Accepted);

    Validator const live;
    promote(live);
    seq = cache.sequence();
    cache.promoteToTrusted(live.masterPublic);
    EXPECT_EQ(cache.sequence(), seq + 1);
    EXPECT_EQ(tierOf(live.masterPublic), std::nullopt);
    cache.promoteToTrusted(live.masterPublic);  // idempotent
    EXPECT_EQ(cache.sequence(), seq + 1);
    EXPECT_TRUE(cached(live.masterPublic));

    Validator const untracked;
    cache.promoteToTrusted(untracked.masterPublic);
    EXPECT_EQ(cache.sequence(), seq + 1);
}

// B2, B3, B5: noteKeyUse promotes only a probation key with a free slot and
// hands back its manifest for relay.
TEST_F(ManifestCacheTiers, note_key_use_promotes_probation_key)
{
    Validator const v;
    auto m = v.manifest(0);
    auto const serialized = m.serialized;
    ASSERT_EQ(cache.applyManifest(std::move(m), kCapped), ManifestDisposition::AcceptedProbation);

    auto const seq = cache.sequence();
    auto const relay = cache.noteKeyUse(v.signing.first);
    ASSERT_TRUE(relay.has_value());
    EXPECT_EQ(*relay, serialized);  // NOLINT(bugprone-unchecked-optional-access)
    EXPECT_GT(cache.sequence(), seq);
    EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);

    // Already live: nothing to relay.
    EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());
    EXPECT_EQ(cache.sequence(), seq + 1);

    Validator const listed;
    ASSERT_EQ(cache.applyManifest(listed.manifest(0), kUncapped), ManifestDisposition::Accepted);
    EXPECT_FALSE(cache.noteKeyUse(listed.signing.first).has_value());
    EXPECT_EQ(tierOf(listed.masterPublic), std::nullopt);
}

// B6: validations from unknown signers are remembered, bounded by
// kRecentValidatorsMultiplier * N.
TEST_F(ManifestCacheTiers, unknown_signers_bounded)
{
    std::vector<Validator> const vs(kRecent + 1);
    for (auto const& v : vs)
        EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());

    // Oldest was displaced; newest is still remembered.
    EXPECT_EQ(
        cache.applyManifest(vs[0].manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    EXPECT_EQ(cache.applyManifest(vs[kRecent].manifest(0), kCapped), ManifestDisposition::Accepted);
}

// B4, C1, C2: with the live tier full of active keys, promotion waits; once
// they go stale the sweep demotes them (still resolvable) and the slot opens.
TEST_F(ManifestCacheTiers, live_full_promotion_waits_for_stale_keys)
{
    std::vector<Validator> const vs(kMax);
    for (auto const& v : vs)
        promote(v);

    Validator const d;
    ASSERT_EQ(cache.applyManifest(d.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    EXPECT_FALSE(cache.noteKeyUse(d.signing.first).has_value());
    EXPECT_EQ(tierOf(d.masterPublic), UntrustedTier::Probation);
    for (auto const& v : vs)
        EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);

    clock.advance(kLivenessWindow);
    auto const seq = cache.sequence();
    EXPECT_TRUE(cache.noteKeyUse(d.signing.first).has_value());
    EXPECT_GT(cache.sequence(), seq);
    EXPECT_EQ(tierOf(d.masterPublic), UntrustedTier::Live);
    for (auto const& v : vs)
    {
        EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);
        EXPECT_EQ(cache.getMasterKey(v.signing.first), v.masterPublic);
    }
}

// C1: a live key that validated inside the window survives the sweep.
TEST_F(ManifestCacheTiers, sweep_keeps_active_live_keys)
{
    std::vector<Validator> const vs(kMax);
    for (auto const& v : vs)
        promote(v);
    Validator const d;
    ASSERT_EQ(cache.applyManifest(d.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);

    clock.advance(kLivenessWindow);
    EXPECT_FALSE(cache.noteKeyUse(vs[0].signing.first).has_value());  // refresh lastUse

    EXPECT_TRUE(cache.noteKeyUse(d.signing.first).has_value());
    EXPECT_EQ(tierOf(vs[0].masterPublic), UntrustedTier::Live);
    EXPECT_EQ(tierOf(vs[1].masterPublic), UntrustedTier::Probation);
    EXPECT_EQ(tierOf(vs[2].masterPublic), UntrustedTier::Probation);
    EXPECT_EQ(tierOf(d.masterPublic), UntrustedTier::Live);
}

// C rate limit: a second full-tier request inside the sweep interval leaves
// every tier unchanged.
TEST_F(ManifestCacheTiers, sweep_deferred_within_interval)
{
    std::vector<Validator> const vs(kMax);
    for (auto const& v : vs)
        promote(v);
    Validator const d;
    Validator const e;
    ASSERT_EQ(cache.applyManifest(d.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    ASSERT_EQ(cache.applyManifest(e.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);

    // Live full, inside the interval: both requests defer the sweep.
    EXPECT_FALSE(cache.noteKeyUse(d.signing.first).has_value());
    clock.advance(kUntrustedSweepMinInterval / 2);
    auto const seq = cache.sequence();
    EXPECT_FALSE(cache.noteKeyUse(e.signing.first).has_value());
    EXPECT_EQ(cache.sequence(), seq);
    for (auto const& v : vs)
        EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Live);
    EXPECT_EQ(tierOf(d.masterPublic), UntrustedTier::Probation);
    EXPECT_EQ(tierOf(e.masterPublic), UntrustedTier::Probation);
}

// C1: the sweep runs on the interval, not only when live is full; a stale
// live key is demoted by the next promotion even with slots free.
TEST_F(ManifestCacheTiers, sweep_demotes_stale_key_before_tier_full)
{
    Validator const a;
    promote(a);
    Validator const b;
    ASSERT_EQ(cache.applyManifest(b.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);

    clock.advance(kLivenessWindow);
    EXPECT_TRUE(cache.noteKeyUse(b.signing.first).has_value());

    EXPECT_EQ(tierOf(a.masterPublic), UntrustedTier::Probation);
    EXPECT_EQ(cache.getMasterKey(a.signing.first), a.masterPublic);
    EXPECT_EQ(tierOf(b.masterPublic), UntrustedTier::Live);
}

// C2: demoting into a full probation tier displaces its oldest entries, but
// never the key being promoted, even when it is the oldest.
TEST_F(ManifestCacheTiers, demotion_into_full_probation_displaces_front)
{
    std::vector<Validator> const live(kMax);
    for (auto const& v : live)
        promote(v);
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    clock.advance(kLivenessWindow);
    EXPECT_TRUE(cache.noteKeyUse(probation[0].signing.first).has_value());

    EXPECT_EQ(tierOf(probation[0].masterPublic), UntrustedTier::Live);
    for (auto const& v : live)
        EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);
    EXPECT_FALSE(cached(probation[1].masterPublic));
    EXPECT_FALSE(cached(probation[2].masterPublic));
    EXPECT_EQ(size(), kProbation + 1);
}

// C2: a demoted key enters probation at its lastUse position, so it is
// displaced ahead of probation keys validated more recently than it.
TEST_F(ManifestCacheTiers, demotion_orders_by_last_use)
{
    std::vector<Validator> const live(kMax);
    for (auto const& v : live)
        promote(v);
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    // Validate every probation key while live is still fresh and full.
    clock.advance(kLivenessWindow / 2);
    for (auto const& v : probation)
        EXPECT_FALSE(cache.noteKeyUse(v.signing.first).has_value());

    clock.advance(kLivenessWindow / 2);
    EXPECT_TRUE(cache.noteKeyUse(probation[0].signing.first).has_value());

    EXPECT_EQ(tierOf(probation[0].masterPublic), UntrustedTier::Live);
    for (std::size_t i = 1; i < probation.size(); ++i)
        EXPECT_EQ(tierOf(probation[i].masterPublic), UntrustedTier::Probation);

    // Only one stale live key fits; the other two are displaced instead.
    std::size_t kept = 0;
    for (auto const& v : live)
    {
        if (cached(v.masterPublic))
        {
            ++kept;
            EXPECT_EQ(tierOf(v.masterPublic), UntrustedTier::Probation);
        }
    }
    EXPECT_EQ(kept, 1u);
    EXPECT_EQ(size(), kProbation + 1);
}

// C2: several stale keys demoted in one sweep each land at their lastUse
// position among probation keys validated at interleaved times. The order is
// observed through the eviction sequence as new probation keys arrive.
TEST_F(ManifestCacheTiers, demotion_of_many_keys_interleaves_by_last_use)
{
    using namespace std::chrono_literals;
    std::vector<Validator> const live(kMax);
    for (auto const& v : live)
        promote(v);
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    // lastUse timeline: live[0]=0; probation[0..3]=5m; live[1]=10m;
    // probation[4..7]=15m; live[2]=20m; probation[8..11]=25m.
    auto const validateProbation = [&](std::size_t from, std::size_t to) {
        for (std::size_t i = from; i < to; ++i)
            EXPECT_FALSE(cache.noteKeyUse(probation[i].signing.first).has_value());
    };
    clock.advance(5min);
    validateProbation(0, 4);
    clock.advance(5min);
    EXPECT_FALSE(cache.noteKeyUse(live[1].signing.first).has_value());
    clock.advance(5min);
    validateProbation(4, 8);
    clock.advance(5min);
    EXPECT_FALSE(cache.noteKeyUse(live[2].signing.first).has_value());
    clock.advance(5min);
    validateProbation(8, 12);

    // All three live keys are stale; a recently validated newcomer triggers
    // the sweep and takes a freed slot.
    clock.advance(kLivenessWindow);
    Validator const newcomer;
    EXPECT_FALSE(cache.noteKeyUse(newcomer.signing.first).has_value());
    ASSERT_EQ(cache.applyManifest(newcomer.manifest(0), kCapped), ManifestDisposition::Accepted);
    EXPECT_EQ(tierOf(newcomer.masterPublic), UntrustedTier::Live);

    // Merged order before trimming: live[0], p0..p3, live[1], p4..p7, live[2],
    // p8..p11. Trimming to kProbation evicts the first three.
    EXPECT_FALSE(cached(live[0].masterPublic));
    EXPECT_FALSE(cached(probation[0].masterPublic));
    EXPECT_FALSE(cached(probation[1].masterPublic));
    EXPECT_EQ(size(), kProbation + 1);

    // Refill the live tier so further validated keys land in probation.
    std::vector<Validator> const refill(kMax - 1);
    fillLive(refill);

    // Each new probation key evicts the current front; the sequence exposes
    // the remaining order.
    std::vector<PublicKey> const expected{
        probation[2].masterPublic,
        probation[3].masterPublic,
        live[1].masterPublic,
        probation[4].masterPublic,
        probation[5].masterPublic,
        probation[6].masterPublic,
        probation[7].masterPublic,
        live[2].masterPublic,
        probation[8].masterPublic,
    };
    for (auto const& victim : expected)
    {
        ASSERT_TRUE(cached(victim));
        Validator const filler;
        ASSERT_EQ(admitValidated(filler), ManifestDisposition::AcceptedProbation);
        EXPECT_FALSE(cached(victim));
    }
    EXPECT_TRUE(cached(probation[9].masterPublic));
}

// While the live tier is full and no sweep is due, a probation key's position
// in the eviction order is refreshed at most once per sweep interval; the
// repeated validation inside the interval records lastUse but does not move
// the key.
TEST_F(ManifestCacheTiers, probation_position_refreshes_once_per_interval)
{
    std::vector<Validator> const live(kMax);
    for (auto const& v : live)
        promote(v);
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    // Make the sweep not due, then let the probation keys' lastUse age past
    // the interval so the first validation of each is a refresh.
    clock.advance(kUntrustedSweepMinInterval);
    EXPECT_FALSE(cache.noteKeyUse(probation[0].signing.first).has_value());  // sweeps, moves p0

    clock.advance(kUntrustedSweepMinInterval / 2);
    EXPECT_FALSE(cache.noteKeyUse(probation[1].signing.first).has_value());  // refresh, moves p1
    EXPECT_FALSE(cache.noteKeyUse(probation[0].signing.first).has_value());  // gated, stays

    // Order now: p2.., p0, p1. Each new probation key evicts the front.
    for (std::size_t i = 2; i < kProbation; ++i)
    {
        Validator const filler;
        ASSERT_EQ(admitValidated(filler), ManifestDisposition::AcceptedProbation);
        EXPECT_FALSE(cached(probation[i].masterPublic));
    }
    ASSERT_TRUE(cached(probation[0].masterPublic));
    ASSERT_TRUE(cached(probation[1].masterPublic));

    Validator const filler;
    ASSERT_EQ(admitValidated(filler), ManifestDisposition::AcceptedProbation);
    EXPECT_FALSE(cached(probation[0].masterPublic));
    EXPECT_TRUE(cached(probation[1].masterPublic));
}

// A probation key that validates more often than the sweep interval still has
// its position refreshed once per interval. The refresh is timed from when the
// key was last placed in the order, not from its previous validation, which
// for an active validator is always more recent than the interval.
TEST_F(ManifestCacheTiers, probation_position_refreshes_for_frequent_validator)
{
    std::vector<Validator> const live(kMax);
    for (auto const& v : live)
        promote(v);
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    // p0 and p1 both validate five times per interval. p0 goes first each
    // time, so it takes the sweep when one comes due and p1 never does: p1
    // can only move through its own refresh.
    for (int i = 0; i < 5; ++i)
    {
        clock.advance(kUntrustedSweepMinInterval / 5);
        EXPECT_FALSE(cache.noteKeyUse(probation[0].signing.first).has_value());
        EXPECT_FALSE(cache.noteKeyUse(probation[1].signing.first).has_value());
    }

    // Order now: p2.., p0, p1. The next new probation key evicts p2, not p1.
    Validator const filler;
    ASSERT_EQ(admitValidated(filler), ManifestDisposition::AcceptedProbation);
    EXPECT_TRUE(cached(probation[0].masterPublic));
    EXPECT_TRUE(cached(probation[1].masterPublic));
    EXPECT_FALSE(cached(probation[2].masterPublic));
}

// G3: a displaced honest key whose validation arrives before its manifest
// is re-learned straight into the live tier.
TEST_F(ManifestCacheTiers, displaced_key_returns_live_after_validation)
{
    std::vector<Validator> const live(kMax);
    fillLive(live);
    std::vector<Validator> const vs(kProbation);
    for (auto const& v : vs)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }
    Validator const newcomer;
    ASSERT_EQ(admitValidated(newcomer), ManifestDisposition::AcceptedProbation);
    ASSERT_FALSE(cached(vs[0].masterPublic));

    // The live tier goes stale; vs[0]'s validation arrives before its manifest.
    clock.advance(kLivenessWindow);
    EXPECT_EQ(admitValidated(vs[0]), ManifestDisposition::Accepted);
    EXPECT_EQ(tierOf(vs[0].masterPublic), UntrustedTier::Live);
}

// Once probation is full, a new key whose signing key has not validated is
// refused before the signature check and displaces nothing.
TEST_F(ManifestCacheTiers, probation_full_refuses_unvalidated_new_key)
{
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }
    auto const seq = cache.sequence();

    Validator const flood;
    EXPECT_EQ(
        cache.applyManifest(flood.manifest(0), kCapped), ManifestDisposition::UntrustedCapacity);
    EXPECT_FALSE(cached(flood.masterPublic));
    EXPECT_EQ(cache.sequence(), seq);
    for (auto const& v : probation)
        EXPECT_TRUE(cached(v.masterPublic));
    EXPECT_EQ(size(), kProbation);
}

// Below the cap, an unvalidated new key still enters probation.
TEST_F(ManifestCacheTiers, probation_not_full_admits_unvalidated_new_key)
{
    std::vector<Validator> const probation(kProbation - 1);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    Validator const v;
    EXPECT_EQ(cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    EXPECT_EQ(size(), kProbation);
}

// A revocation has no signing key, so one for an unknown key is refused at
// the cap like any other new key; a revocation of a cached key still applies.
TEST_F(ManifestCacheTiers, probation_full_refuses_unknown_revocation)
{
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    Validator const unknown;
    EXPECT_EQ(
        cache.applyManifest(unknown.revocation(), kCapped), ManifestDisposition::UntrustedCapacity);
    EXPECT_FALSE(cached(unknown.masterPublic));
    EXPECT_EQ(size(), kProbation);

    EXPECT_EQ(
        cache.applyManifest(probation[0].revocation(), kCapped),
        ManifestDisposition::AcceptedProbation);
    EXPECT_TRUE(cache.revoked(probation[0].masterPublic));
}

// The admission check reads the signing key before the signature is
// verified: a forged manifest naming a validated signing key gets past it and
// then fails verification.
TEST_F(ManifestCacheTiers, probation_full_forged_signing_key_fails_verification)
{
    std::vector<Validator> const probation(kProbation);
    for (auto const& v : probation)
    {
        ASSERT_EQ(
            cache.applyManifest(v.manifest(0), kCapped), ManifestDisposition::AcceptedProbation);
    }

    Validator const honest;
    EXPECT_FALSE(cache.noteKeyUse(honest.signing.first).has_value());

    Validator forger;
    forger.signing.first = honest.signing.first;  // claims the honest signing key
    EXPECT_EQ(cache.applyManifest(forger.manifest(0), kCapped), ManifestDisposition::Invalid);
    EXPECT_FALSE(cached(forger.masterPublic));
    EXPECT_EQ(size(), kProbation);
}

// D1, D6: the tier-aware overload reports each tier; the single-argument
// overload still visits every manifest.
TEST_F(ManifestCacheTiers, for_each_manifest_reports_tiers)
{
    Validator const listed;
    Validator const probation;
    Validator const live;
    ASSERT_EQ(cache.applyManifest(listed.manifest(0), kUncapped), ManifestDisposition::Accepted);
    ASSERT_EQ(
        cache.applyManifest(probation.manifest(0), kCapped),
        ManifestDisposition::AcceptedProbation);
    promote(live);

    EXPECT_EQ(tierOf(listed.masterPublic), std::nullopt);
    EXPECT_EQ(tierOf(probation.masterPublic), UntrustedTier::Probation);
    EXPECT_EQ(tierOf(live.masterPublic), UntrustedTier::Live);
    EXPECT_EQ(size(), 3u);

    std::size_t reserved = 0;
    cache.forEachManifest(
        [&reserved](std::size_t n) { reserved = n; },
        [](Manifest const&, std::optional<UntrustedTier>) {});
    EXPECT_EQ(reserved, 3u);
}
