// cspell:words votebehavior
#include <xrpl/ledger/AmendmentTable.h>

#include <xrpld/app/misc/AmendmentTableConfig.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/View.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Wallet.h>

#include <boost/algorithm/string/join.hpp>
#include <boost/optional/optional.hpp>  // IWYU pragma: keep
#include <boost/range/adaptor/transformed.hpp>
#include <boost/regex/v5/regbase.hpp>
#include <boost/regex/v5/regex.hpp>
#include <boost/regex/v5/regex_match.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

static std::vector<std::pair<UInt256, std::string>>
parseSection(Section const& section)
{
    static boost::regex const kRe1(
        "^"                        // start of line
        "(?:\\s*)"                 // whitespace (optional)
        "([abcdefABCDEF0-9]{64})"  // <hexadecimal amendment ID>
        "(?:\\s+)"                 // whitespace
        "(\\S+)"                   // <description>
        ,
        boost::regex_constants::optimize);

    std::vector<std::pair<UInt256, std::string>> names;

    for (auto const& line : section.lines())
    {
        boost::smatch match;

        if (!boost::regex_match(line, match, kRe1))
        {
            Throw<std::runtime_error>(
                std::format("Invalid entry '{}' in [{}]", line, section.name()));
        }

        UInt256 id;

        if (!id.parseHex(match[1]))
        {
            Throw<std::runtime_error>(
                std::format("Invalid amendment ID '{}' in [{}]", match[1].str(), section.name()));
        }

        names.emplace_back(id, match[2]);
    }

    return names;
}

void
validateAmendmentConfig(Section const& enabled, Section const& vetoed)
{
    parseSection(enabled);
    parseSection(vetoed);
}

/**
 * TrustedVotes records the most recent votes from trusted validators.
 * We keep a record in an effort to avoid "flapping" while amendment voting
 * is in process.
 *
 * If a trusted validator loses synchronization near a flag ledger their
 * amendment votes may be lost during that round.  If the validator is a
 * bit flaky, then this can cause an amendment to appear to repeatedly
 * gain and lose support.
 *
 * TrustedVotes addresses the problem by holding on to the last vote seen
 * from every trusted validator.  So if any given validator is off line near
 * a flag ledger we can assume that they did not change their vote.
 *
 * If we haven't seen any STValidations from a validator for several hours we
 * lose confidence that the validator hasn't changed their position.  So
 * there's a timeout.  We remove upVotes if they haven't been updated in
 * several hours.
 */
class TrustedVotes
{
private:
    // Associates each trusted validator's NodeID, which a signing key rotation
    // does not change, with the last votes we saw from them and an expiration
    // for that record.
    struct UpvotesAndTimeout
    {
        std::vector<UInt256> upVotes;
        /**
         * An unseated timeout indicates that either
         * 1. No validations have ever been received
         * 2. The validator has not been heard from in long enough that the
         *    timeout passed, and votes expired.
         */
        std::optional<NetClock::TimePoint> timeout;
    };
    HashMap<NodeID, UpvotesAndTimeout> recordedVotes_;

public:
    TrustedVotes() = default;
    TrustedVotes(TrustedVotes const& rhs) = delete;
    TrustedVotes&
    operator=(TrustedVotes const& rhs) = delete;

    // Called when the list of trusted validators changes.
    //
    // Call with AmendmentTable::mutex_ locked.
    void
    trustChanged(HashSet<NodeID> const& allTrusted, std::scoped_lock<std::mutex> const& lock)
    {
        decltype(recordedVotes_) newRecordedVotes;
        newRecordedVotes.reserve(allTrusted.size());

        // Make sure every NodeID in allTrusted is represented in
        // recordedVotes_.  Also make sure recordedVotes_ contains
        // no additional NodeIDs.
        for (auto& trusted : allTrusted)
        {
            if (recordedVotes_.contains(trusted))
            {
                // Preserve this validator's previously saved voting state.
                newRecordedVotes.insert(recordedVotes_.extract(trusted));
            }
            else
            {
                // New validators have a starting position of no on everything.
                // Add the entry with an empty vector and unseated timeout.
                newRecordedVotes[trusted];
            }
        }
        // The votes of any no-longer-trusted validators will be destroyed
        // when changedTrustedVotes goes out of scope.
        recordedVotes_.swap(newRecordedVotes);
    }

    // Called when we receive the latest votes.
    //
    // Call with AmendmentTable::mutex_ locked.
    void
    recordVotes(
        Rules const& rules,
        std::vector<std::shared_ptr<STValidation>> const& valSet,
        NetClock::TimePoint const closeTime,
        beast::Journal j,
        std::scoped_lock<std::mutex> const& lock)
    {
        // When we get an STValidation we save the upVotes it contains, but
        // we also set an expiration for those upVotes.  The following constant
        // controls the timeout.
        //
        // There really is no "best" timeout to choose for when we finally
        // lose confidence that we know how a validator is voting.  But part
        // of the point of recording validator votes is to avoid flapping of
        // amendment votes.  A 24h timeout says that we will change the local
        // record of a validator's vote to "no" 24h after the last vote seen
        // from that validator.  So flapping due to that validator being off
        // line will happen less frequently than every 24 hours.
        using namespace std::chrono_literals;
        static constexpr NetClock::Duration kExpiresAfter = 24h;

        auto const newTimeout = closeTime + kExpiresAfter;

        // Walk all validations and replace previous votes from trusted
        // validators with these newest votes.
        for (auto const& val : valSet)
        {
            auto const pkHuman = toBase58(TokenType::NodePublic, val->getSignerPublic());
            // If this validation comes from one of our trusted validators...
            if (auto const iter = recordedVotes_.find(val->getNodeID());
                iter != recordedVotes_.end())
            {
                iter->second.timeout = newTimeout;
                if (val->isFieldPresent(sfAmendments))
                {
                    auto const& choices = val->getFieldV256(sfAmendments);
                    iter->second.upVotes.assign(choices.begin(), choices.end());
                    JLOG(j.debug()) << "recordVotes: Validation from trusted " << pkHuman << " has "
                                    << choices.size() << " amendment votes: "
                                    << boost::algorithm::join(
                                           iter->second.upVotes |
                                               boost::adaptors::transformed(to_string<256, void>),
                                           ", ");
                    // TODO: Maybe transform using to_short_string once #5126 is
                    // merged
                    //
                    // iter->second.upVotes |
                    // boost::adaptors::transformed(to_short_string<256, void>)
                }
                else
                {
                    // This validator does not upVote any amendments right now.
                    iter->second.upVotes.clear();
                    JLOG(j.debug()) << "recordVotes: Validation from trusted " << pkHuman
                                    << " has no amendment votes.";
                }
            }
            else
            {
                JLOG(j.debug()) << "recordVotes: Ignoring validation from untrusted " << pkHuman;
            }
        }

        // Now remove any expired records from recordedVotes_.
        std::ranges::for_each(
            recordedVotes_,
            [&closeTime, newTimeout, &j](decltype(recordedVotes_)::value_type& votes) {
                auto const nodeHuman = to_string(votes.first);
                if (!votes.second.timeout)
                {
                    XRPL_ASSERT(
                        votes.second.upVotes.empty(),
                        "xrpl::TrustedVotes::recordVotes : received no "
                        "upvotes");
                    JLOG(j.debug()) << "recordVotes: Have not received any "
                                       "amendment votes from "
                                    << nodeHuman << " since last timeout or startup";
                }
                else if (closeTime > votes.second.timeout)
                {
                    JLOG(j.debug()) << "recordVotes: Timeout: Clearing votes from " << nodeHuman;
                    votes.second.timeout.reset();
                    votes.second.upVotes.clear();
                }
                else if (votes.second.timeout != newTimeout)
                {
                    XRPL_ASSERT(
                        votes.second.timeout < newTimeout,
                        "xrpl::TrustedVotes::recordVotes : votes not "
                        "expired");
                    using namespace std::chrono;
                    auto const age = duration_cast<minutes>(newTimeout - *votes.second.timeout);
                    JLOG(j.debug()) << "recordVotes: Using " << age.count()
                                    << "min old cached votes from " << nodeHuman;
                }
            });
    }

    // Return the information needed by AmendmentSet to determine votes.
    //
    // Call with AmendmentTable::mutex_ locked.
    [[nodiscard]] std::pair<int, HashMap<UInt256, int>>
    getVotes(Rules const& rules, std::scoped_lock<std::mutex> const& lock) const
    {
        HashMap<UInt256, int> ret;
        int available = 0;
        for (auto& validatorVotes : recordedVotes_)
        {
            XRPL_ASSERT(
                validatorVotes.second.timeout || validatorVotes.second.upVotes.empty(),
                "xrpl::TrustedVotes::getVotes : valid votes");
            if (validatorVotes.second.timeout)
                ++available;
            for (UInt256 const& amendment : validatorVotes.second.upVotes)
            {
                ret[amendment] += 1;
            }
        }
        return {available, ret};
    }
};

/**
 * Current state of an amendment.
 * Tells if a amendment is supported, enabled or vetoed. A vetoed amendment
 * means the node will never announce its support.
 */
struct AmendmentState
{
    /**
     * If an amendment is down-voted, a server will not vote to enable it
     */
    AmendmentVote vote = AmendmentVote::Down;

    /**
     * Indicates that the amendment has been enabled.
     * This is a one-way switch: once an amendment is enabled
     * it can never be disabled, but it can be superseded by
     * a subsequent amendment.
     */
    bool enabled = false;

    /**
     * Indicates an amendment that this server has code support for.
     */
    bool supported = false;

    /**
     * The name of this amendment, possibly empty.
     */
    std::string name;

    explicit AmendmentState() = default;
};

/**
 * The status of all amendments requested in a given window.
 */
class AmendmentSet
{
private:
    // How many yes votes each amendment received
    HashMap<UInt256, int> votes_;
    // number of trusted validations
    int trustedValidations_ = 0;
    // number of votes needed
    int threshold_ = 0;

public:
    AmendmentSet(
        Rules const& rules,
        TrustedVotes const& trustedVotes,
        std::scoped_lock<std::mutex> const& lock)
    {
        // process validations for ledger before flag ledger.
        auto [trustedCount, newVotes] = trustedVotes.getVotes(rules, lock);

        trustedValidations_ = trustedCount;
        votes_.swap(newVotes);

        threshold_ = std::max(
            1L,
            static_cast<long>(
                (trustedValidations_ * kAmendmentMajorityCalcThreshold.num) /
                kAmendmentMajorityCalcThreshold.den));
    }

    [[nodiscard]] bool
    passes(UInt256 const& amendment) const
    {
        auto const& it = votes_.find(amendment);

        if (it == votes_.end())
            return false;

        // One validator is an exception, otherwise it is not possible
        // to gain majority.
        if (trustedValidations_ == 1)
            return it->second >= threshold_;

        return it->second > threshold_;
    }

    [[nodiscard]] int
    votes(UInt256 const& amendment) const
    {
        auto const& it = votes_.find(amendment);

        if (it == votes_.end())
            return 0;

        return it->second;
    }

    [[nodiscard]] int
    trustedValidations() const
    {
        return trustedValidations_;
    }

    [[nodiscard]] int
    threshold() const
    {
        return threshold_;
    }
};

//------------------------------------------------------------------------------

/**
 * Track the list of "amendments"
 *
 * An "amendment" is an option that can affect transaction processing rules.
 * Amendments are proposed and then adopted or rejected by the network. An
 * Amendment is uniquely identified by its AmendmentID, a 256-bit key.
 */
class AmendmentTableImpl final : public AmendmentTable
{
private:
    mutable std::mutex mutex_;

    HashMap<UInt256, AmendmentState> amendmentMap_;
    std::uint32_t lastUpdateSeq_{0};

    // Record of the last votes seen from trusted validators.
    TrustedVotes previousTrustedVotes_;

    // Time that an amendment must hold a majority for
    std::chrono::seconds const majorityTime_;

    // The results of the last voting round - may be empty if
    // we haven't participated in one yet.
    std::unique_ptr<AmendmentSet> lastVote_;

    // True if an unsupported amendment is enabled
    bool unsupportedEnabled_{false};

    // Unset if no unsupported amendments reach majority,
    // else set to the earliest time an unsupported amendment
    // will be enabled.
    std::optional<NetClock::TimePoint> firstUnsupportedExpected_;

    beast::Journal const j_;

    // Database which persists veto/unveto vote
    DatabaseCon& db_;

    // Finds or creates state.  Must be called with mutex_ locked.
    AmendmentState&
    add(UInt256 const& amendment, std::scoped_lock<std::mutex> const& lock);

    // Finds existing state.  Must be called with mutex_ locked.
    AmendmentState*
    get(UInt256 const& amendment, std::scoped_lock<std::mutex> const& lock);

    AmendmentState const*
    get(UInt256 const& amendment, std::scoped_lock<std::mutex> const& lock) const;

    // Injects amendment json into v.  Must be called with mutex_ locked.
    void
    injectJson(
        json::Value& v,
        UInt256 const& amendment,
        AmendmentState const& state,
        bool isAdmin,
        std::scoped_lock<std::mutex> const& lock) const;

    void
    persistVote(UInt256 const& amendment, std::string const& name, AmendmentVote vote) const;

public:
    AmendmentTableImpl(
        ServiceRegistry& registry,
        std::chrono::seconds majorityTime,
        std::vector<FeatureInfo> const& supported,
        Section const& enabled,
        Section const& vetoed,
        beast::Journal journal);

    UInt256
    find(std::string const& name) const override;

    bool
    veto(UInt256 const& amendment) override;
    bool
    unVeto(UInt256 const& amendment) override;

    bool
    enable(UInt256 const& amendment) override;

    bool
    isEnabled(UInt256 const& amendment) const override;
    bool
    isSupported(UInt256 const& amendment) const override;

    bool
    hasUnsupportedEnabled() const override;

    std::optional<NetClock::TimePoint>
    firstUnsupportedExpected() const override;

    json::Value
    getJson(bool isAdmin) const override;
    json::Value
    getJson(UInt256 const&, bool isAdmin) const override;

    bool
    needValidatedLedger(LedgerIndex seq) const override;

    void
    doValidatedLedger(
        LedgerIndex seq,
        std::set<UInt256> const& enabled,
        MajorityAmendmentsT const& majority) override;

    void
    trustChanged(HashSet<NodeID> const& allTrusted) override;

    std::vector<UInt256>
    doValidation(std::set<UInt256> const& enabledAmendments) const override;

    std::vector<UInt256>
    getDesired() const override;

    std::map<UInt256, std::uint32_t>
    doVoting(
        Rules const& rules,
        NetClock::TimePoint closeTime,
        std::set<UInt256> const& enabledAmendments,
        MajorityAmendmentsT const& majorityAmendments,
        std::vector<std::shared_ptr<STValidation>> const& validations) override;
};

//------------------------------------------------------------------------------

AmendmentTableImpl::AmendmentTableImpl(
    ServiceRegistry& registry,
    std::chrono::seconds majorityTime,
    std::vector<FeatureInfo> const& supported,
    Section const& enabled,
    Section const& vetoed,
    beast::Journal journal)
    : majorityTime_(majorityTime), j_(journal), db_(registry.getWalletDB())
{
    std::scoped_lock lock(mutex_);

    // Find out if the FeatureVotes table exists in WalletDB
    bool const featureVotesExist = [this] {
        auto db = db_.checkoutDb();
        return createFeatureVotes(*db);
    }();

    // Parse supported amendments
    for (auto const& [name, amendment, votebehavior] : supported)
    {
        AmendmentState& s = add(amendment, lock);

        s.name = name;
        s.supported = true;
        switch (votebehavior)
        {
            case VoteBehavior::DefaultYes:
                s.vote = AmendmentVote::Up;
                break;

            case VoteBehavior::DefaultNo:
                s.vote = AmendmentVote::Down;
                break;

            case VoteBehavior::Obsolete:
                s.vote = AmendmentVote::Obsolete;
                break;
        }

        JLOG(j_.debug()) << "Amendment " << amendment << " (" << s.name
                         << ") is supported and will be "
                         << (s.vote == AmendmentVote::Up ? "up" : "down")
                         << " voted by default if not enabled on the ledger.";
    }

    HashSet<UInt256> detectConflict;
    // Parse enabled amendments from config
    for (std::pair<UInt256, std::string> const& a : parseSection(enabled))
    {
        if (featureVotesExist)
        {  // If the table existed, warn about duplicate config info
            JLOG(j_.warn()) << "[amendments] section in config file ignored"
                               " in favor of data in db/wallet.db.";
            break;
        }

        // Otherwise transfer config data into the table
        detectConflict.insert(a.first);
        persistVote(a.first, a.second, AmendmentVote::Up);
    }

    // Parse vetoed amendments from config
    for (auto const& a : parseSection(vetoed))
    {
        if (featureVotesExist)
        {  // If the table existed, warn about duplicate config info
            JLOG(j_.warn()) << "[veto_amendments] section in config file ignored"
                               " in favor of data in db/wallet.db.";
            break;
        }

        // Otherwise transfer config data into the table
        if (!detectConflict.contains(a.first))
        {
            persistVote(a.first, a.second, AmendmentVote::Down);
        }
        else
        {
            JLOG(j_.warn()) << "[veto_amendments] section in config has amendment " << '('
                            << a.first << ", " << a.second
                            << ") both [veto_amendments] and [amendments].";
        }
    }

    // Read amendment votes from wallet.db
    auto db = db_.checkoutDb();
    readAmendments(
        *db,
        [&](boost::optional<std::string> amendmentHash,
            boost::optional<std::string> amendmentName,
            boost::optional<AmendmentVote> vote) {
            UInt256 amendHash;
            if (!amendmentHash || !amendmentName || !vote)
            {
                // These fields should never have nulls, but check
                Throw<std::runtime_error>("Invalid FeatureVotes row in wallet.db");
            }
            if (!amendHash.parseHex(*amendmentHash))
            {
                Throw<std::runtime_error>(
                    std::format("Invalid amendment ID '{}' in wallet.db", *amendmentHash));
            }
            if (*vote == AmendmentVote::Down)
            {
                // Unknown amendments are effectively vetoed already
                if (auto s = get(amendHash, lock))
                {
                    JLOG(j_.info()) << "Amendment {" << *amendmentName << ", " << amendHash
                                    << "} is downvoted.";
                    if (!amendmentName->empty())
                        s->name = *amendmentName;
                    // An obsolete amendment's vote can never be changed
                    if (s->vote != AmendmentVote::Obsolete)
                        s->vote = *vote;
                }
            }
            else  // up-vote
            {
                AmendmentState& s = add(amendHash, lock);

                JLOG(j_.debug()) << "Amendment {" << *amendmentName << ", " << amendHash
                                 << "} is upvoted.";
                if (!amendmentName->empty())
                    s.name = *amendmentName;
                // An obsolete amendment's vote can never be changed
                if (s.vote != AmendmentVote::Obsolete)
                    s.vote = *vote;
            }
        });
}

AmendmentState&
AmendmentTableImpl::add(UInt256 const& amendmentHash, std::scoped_lock<std::mutex> const&)
{
    // call with the mutex held
    return amendmentMap_[amendmentHash];
}

AmendmentState*
AmendmentTableImpl::get(UInt256 const& amendmentHash, std::scoped_lock<std::mutex> const& lock)
{
    // Forward to the const version of get.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    return const_cast<AmendmentState*>(std::as_const(*this).get(amendmentHash, lock));
}

AmendmentState const*
AmendmentTableImpl::get(UInt256 const& amendmentHash, std::scoped_lock<std::mutex> const&) const
{
    // call with the mutex held
    auto const ret = amendmentMap_.find(amendmentHash);

    if (ret == amendmentMap_.end())
        return nullptr;

    return &ret->second;
}

UInt256
AmendmentTableImpl::find(std::string const& name) const
{
    std::scoped_lock const lock(mutex_);

    for (auto const& e : amendmentMap_)
    {
        if (name == e.second.name)
            return e.first;
    }

    return {};
}

void
AmendmentTableImpl::persistVote(
    UInt256 const& amendment,
    std::string const& name,
    AmendmentVote vote) const
{
    XRPL_ASSERT(
        vote != AmendmentVote::Obsolete,
        "xrpl::AmendmentTableImpl::persistVote : valid vote input");
    auto db = db_.checkoutDb();
    voteAmendment(*db, amendment, name, vote);
}

bool
AmendmentTableImpl::veto(UInt256 const& amendment)
{
    std::scoped_lock const lock(mutex_);
    AmendmentState& s = add(amendment, lock);

    if (s.vote != AmendmentVote::Up)
        return false;
    s.vote = AmendmentVote::Down;
    persistVote(amendment, s.name, s.vote);
    return true;
}

bool
AmendmentTableImpl::unVeto(UInt256 const& amendment)
{
    std::scoped_lock const lock(mutex_);
    AmendmentState* const s = get(amendment, lock);

    if ((s == nullptr) || s->vote != AmendmentVote::Down)
        return false;
    s->vote = AmendmentVote::Up;
    persistVote(amendment, s->name, s->vote);
    return true;
}

bool
AmendmentTableImpl::enable(UInt256 const& amendment)
{
    std::scoped_lock const lock(mutex_);
    AmendmentState& s = add(amendment, lock);

    if (s.enabled)
        return false;

    s.enabled = true;

    if (!s.supported)
    {
        JLOG(j_.error()) << "Unsupported amendment " << amendment << " activated.";
        unsupportedEnabled_ = true;
    }

    return true;
}

bool
AmendmentTableImpl::isEnabled(UInt256 const& amendment) const
{
    std::scoped_lock const lock(mutex_);
    AmendmentState const* s = get(amendment, lock);
    return (s != nullptr) && s->enabled;
}

bool
AmendmentTableImpl::isSupported(UInt256 const& amendment) const
{
    std::scoped_lock const lock(mutex_);
    AmendmentState const* s = get(amendment, lock);
    return (s != nullptr) && s->supported;
}

bool
AmendmentTableImpl::hasUnsupportedEnabled() const
{
    std::scoped_lock const lock(mutex_);
    return unsupportedEnabled_;
}

std::optional<NetClock::TimePoint>
AmendmentTableImpl::firstUnsupportedExpected() const
{
    std::scoped_lock const lock(mutex_);
    return firstUnsupportedExpected_;
}

std::vector<UInt256>
AmendmentTableImpl::doValidation(std::set<UInt256> const& enabled) const
{
    // Get the list of amendments we support and do not
    // veto, but that are not already enabled
    std::vector<UInt256> amendments;

    {
        std::scoped_lock const lock(mutex_);
        amendments.reserve(amendmentMap_.size());
        for (auto const& e : amendmentMap_)
        {
            if (e.second.supported && e.second.vote == AmendmentVote::Up &&
                (!enabled.contains(e.first)))
            {
                amendments.push_back(e.first);
                JLOG(j_.info()) << "Voting for amendment " << e.second.name;
            }
        }
    }

    if (!amendments.empty())
        std::ranges::sort(amendments);

    return amendments;
}

std::vector<UInt256>
AmendmentTableImpl::getDesired() const
{
    // Get the list of amendments we support and do not veto
    return doValidation({});
}

std::map<UInt256, std::uint32_t>
AmendmentTableImpl::doVoting(
    Rules const& rules,
    NetClock::TimePoint closeTime,
    std::set<UInt256> const& enabledAmendments,
    MajorityAmendmentsT const& majorityAmendments,
    std::vector<std::shared_ptr<STValidation>> const& valSet)
{
    JLOG(j_.trace()) << "voting at " << closeTime.time_since_epoch().count() << ": "
                     << enabledAmendments.size() << ", " << majorityAmendments.size() << ", "
                     << valSet.size();

    std::scoped_lock const lock(mutex_);

    // Keep a record of the votes we received.
    previousTrustedVotes_.recordVotes(rules, valSet, closeTime, j_, lock);

    // Tally the most recent votes.
    auto vote = std::make_unique<AmendmentSet>(rules, previousTrustedVotes_, lock);
    JLOG(j_.debug()) << "Counted votes from " << vote->trustedValidations()
                     << " valid trusted validations, threshold is: " << vote->threshold();

    // Map of amendments to the action to be taken for each one. The action is
    // the value of the flags in the pseudo-transaction
    std::map<UInt256, std::uint32_t> actions;

    // process all amendments we know of
    for (auto const& entry : amendmentMap_)
    {
        if (enabledAmendments.contains(entry.first))
        {
            JLOG(j_.trace()) << entry.first << ": amendment already enabled";

            continue;
        }

        bool const hasValMajority = vote->passes(entry.first);

        auto const majorityTime = [&] -> std::optional<NetClock::TimePoint> {
            auto const it = majorityAmendments.find(entry.first);
            if (it != majorityAmendments.end())
                return it->second;
            return std::nullopt;
        }();

        bool const hasLedgerMajority = majorityTime.has_value();

        auto const logStr = [&entry, &vote] {
            std::stringstream ss;
            ss << entry.first << " (" << entry.second.name << ") has " << vote->votes(entry.first)
               << " votes";
            return ss.str();
        }();

        if (hasValMajority && !hasLedgerMajority && entry.second.vote == AmendmentVote::Up)
        {
            // Ledger says no majority, validators say yes, and voting yes
            // locally
            JLOG(j_.debug()) << logStr << ": amendment got majority";
            actions[entry.first] = tfGotMajority;
        }
        else if (!hasValMajority && hasLedgerMajority)
        {
            // Ledger says majority, validators say no
            JLOG(j_.debug()) << logStr << ": amendment lost majority";
            actions[entry.first] = tfLostMajority;
        }
        else if (
            hasLedgerMajority && ((*majorityTime + majorityTime_) <= closeTime) &&
            entry.second.vote == AmendmentVote::Up)
        {
            // Ledger says majority held
            JLOG(j_.debug()) << logStr << ": amendment majority held";
            actions[entry.first] = 0;
        }
        // Logging only below this point
        else if (hasValMajority && hasLedgerMajority)
        {
            JLOG(j_.debug()) << logStr << ": amendment holding majority, waiting to be enabled";
        }
        else if (!hasValMajority)
        {
            JLOG(j_.debug()) << logStr << ": amendment does not have majority";
        }
    }

    // Stash for reporting
    lastVote_ = std::move(vote);
    return actions;
}

bool
AmendmentTableImpl::needValidatedLedger(LedgerIndex ledgerSeq) const
{
    std::scoped_lock const lock(mutex_);

    // Is there a ledger in which an amendment could have been enabled
    // between these two ledger sequences?

    return ((ledgerSeq - 1) / 256) != ((lastUpdateSeq_ - 1) / 256);
}

void
AmendmentTableImpl::doValidatedLedger(
    LedgerIndex ledgerSeq,
    std::set<UInt256> const& enabled,
    MajorityAmendmentsT const& majority)
{
    for (auto& e : enabled)
        enable(e);

    std::scoped_lock const lock(mutex_);

    // Remember the ledger sequence of this update.
    lastUpdateSeq_ = ledgerSeq;

    // Since we have the whole list in `majority`, reset the time flag, even
    // if it's currently set. If it's not set when the loop is done, then any
    // prior unknown amendments have lost majority.
    firstUnsupportedExpected_.reset();
    for (auto const& [hash, time] : majority)
    {
        AmendmentState const& s = add(hash, lock);

        if (s.enabled)
            continue;

        if (!s.supported)
        {
            JLOG(j_.info()) << "Unsupported amendment " << hash << " reached majority at "
                            << to_string(time);
            if (!firstUnsupportedExpected_ || firstUnsupportedExpected_ > time)
                firstUnsupportedExpected_ = time;
        }
    }
    if (firstUnsupportedExpected_)
        firstUnsupportedExpected_ = *firstUnsupportedExpected_ + majorityTime_;
}

void
AmendmentTableImpl::trustChanged(HashSet<NodeID> const& allTrusted)
{
    std::scoped_lock const lock(mutex_);
    previousTrustedVotes_.trustChanged(allTrusted, lock);
}

void
AmendmentTableImpl::injectJson(
    json::Value& v,
    UInt256 const& id,
    AmendmentState const& fs,
    bool isAdmin,
    std::scoped_lock<std::mutex> const&) const
{
    if (!fs.name.empty())
        v[jss::name] = fs.name;

    v[jss::supported] = fs.supported;
    if (!fs.enabled && isAdmin)
    {
        if (fs.vote == AmendmentVote::Obsolete)
        {
            v[jss::vetoed] = "Obsolete";
        }
        else
        {
            v[jss::vetoed] = fs.vote == AmendmentVote::Down;
        }
    }
    v[jss::enabled] = fs.enabled;

    if (!fs.enabled && lastVote_ && isAdmin)
    {
        auto const votesTotal = lastVote_->trustedValidations();
        auto const votesNeeded = lastVote_->threshold();
        auto const votesFor = lastVote_->votes(id);

        v[jss::count] = votesFor;
        v[jss::validations] = votesTotal;

        if (votesNeeded != 0)
            v[jss::threshold] = votesNeeded;
    }
}

json::Value
AmendmentTableImpl::getJson(bool isAdmin) const
{
    json::Value ret(json::ValueType::Object);
    {
        std::scoped_lock const lock(mutex_);
        for (auto const& e : amendmentMap_)
        {
            injectJson(
                ret[to_string(e.first)] = json::ValueType::Object,
                e.first,
                e.second,
                isAdmin,
                lock);
        }
    }
    return ret;
}

json::Value
AmendmentTableImpl::getJson(UInt256 const& amendmentID, bool isAdmin) const
{
    json::Value ret = json::ValueType::Object;

    {
        std::scoped_lock const lock(mutex_);
        AmendmentState const* a = get(amendmentID, lock);
        if (a != nullptr)
        {
            json::Value& jAmendment = (ret[to_string(amendmentID)] = json::ValueType::Object);
            injectJson(jAmendment, amendmentID, *a, isAdmin, lock);
        }
    }

    return ret;
}

std::unique_ptr<AmendmentTable>
makeAmendmentTable(
    ServiceRegistry& registry,
    std::chrono::seconds majorityTime,
    std::vector<AmendmentTable::FeatureInfo> const& supported,
    Section const& enabled,
    Section const& vetoed,
    beast::Journal journal)
{
    return std::make_unique<AmendmentTableImpl>(
        registry, majorityTime, supported, enabled, vetoed, journal);
}

}  // namespace xrpl
