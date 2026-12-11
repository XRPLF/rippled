#pragma once

#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/detail/AssetCache.h>
#include <xrpld/rpc/detail/Pathfinder.h>

#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/PathAsset.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STPathSet.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/server/InfoSub.h>

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

namespace xrpl {

// A pathfinding request submitted by a client
// The request issuer must maintain a strong pointer

class AssetCache;
class PathRequestManager;

#define PFR_PJ_INVALID (-1)
#define PFR_PJ_NOCHANGE 0

class PathRequest final : public InfoSubRequest,
                          public std::enable_shared_from_this<PathRequest>,
                          public CountedObject<PathRequest>
{
public:
    using Wptr = std::weak_ptr<PathRequest>;
    using Pointer = std::shared_ptr<PathRequest>;
    using Ref = Pointer const&;
    using Wref = Wptr const&;

public:
    /**
     * Makes a request that has a subscriber, as `path_find` uses. The
     * subscriber gets the updates of the request, and the search is charged to
     * the resource consumer of the subscriber.
     *
     * @param app The application.
     * @param subscriber The subscriber. It must not be null. The request keeps
     *        a weak pointer to it.
     * @param id The number of the request, for its log lines.
     * @param owner The manager that holds the request.
     * @param journal Where the request writes its log lines.
     *
     * @note The request keeps a reference to the resource consumer of the
     *       subscriber. The reference is valid only while the subscriber is
     *       alive.
     */
    PathRequest(
        Application& app,
        std::shared_ptr<InfoSub> const& subscriber,
        int id,
        PathRequestManager&,
        beast::Journal journal);

    /**
     * Makes a request that has no subscriber, as `ripple_path_find` uses.
     *
     * @param app The application.
     * @param completion Called after the path update is complete.
     * @param consumer The resource consumer that the search is charged to.
     * @param id The number of the request, for its log lines.
     * @param owner The manager that holds the request.
     * @param journal Where the request writes its log lines.
     */
    PathRequest(
        Application& app,
        std::function<void()> completion,
        resource::Consumer& consumer,
        int id,
        PathRequestManager&,
        beast::Journal journal);

    /**
     * Logs the time to the first fast reply, the time to the first full reply
     * and the lifetime of the request, when the journal writes the `info`
     * severity.
     */
    ~PathRequest() override;

    /**
     * Tells if the last index of the request is 0.
     *
     * @return True when `lastIndex_` is 0.
     *
     * @note The constructors set `lastIndex_` to 0 and no function changes it,
     *       thus the result is always true.
     */
    bool
    isNew();

    /**
     * Claims the request for one update. After a true result the caller must
     * call updateComplete.
     *
     * @param newOnly True to refuse a request whose last index is not 0.
     * @param index The sequence of the ledger of the update.
     * @return False when an update is in progress, when `newOnly` refuses the
     *         request, or when the last index is at or above `index`. True
     *         otherwise, and the request is then in progress.
     *
     * @note No function changes the last index from 0. Thus `newOnly` refuses
     *       no request, and the comparison with `index` refuses only an `index`
     *       of 0.
     */
    bool
    needsUpdate(bool newOnly, LedgerIndex index, bool isOpenView);

    // Make the next needsUpdate call succeed even if the ledger has not
    // advanced, so the request is recomputed with the rebuilt order books.
    void
    forceUpdate();

    /**
     * Ends the update that needsUpdate claimed. Calls the completion function,
     * when the request has one, and then clears it.
     *
     * @note The function asserts that an update is in progress.
     *
     * @note The function calls the completion function while it holds the index
     *       lock.
     */
    void
    updateComplete();

    /**
     * Reads the parameters of the request and checks them against the ledger. A
     * valid request that has no completion function then does one fast update.
     *
     * @param cache The asset cache. It gives the ledger of the search.
     * @param value The parameters of the request.
     * @return True when the request is valid, and the status of the request.
     *         For a request that is not valid the status is the error.
     *
     * @note The function does not take the request lock when it calls parseJson
     *       and isValid, which write the status, and when it reads the status
     *       for the result.
     */
    std::pair<bool, json::Value>
    doCreate(std::shared_ptr<AssetCache> const&, json::Value const&);

    json::Value
    doClose() override;
    json::Value
    doStatus(json::Value const&) override;

    /**
     * Logs that the request stops early.
     */
    void
    doAborting() const;

    /**
     * Searches the paths again and stores the result as the status of the
     * request.
     *
     * The search level starts at the fast or the normal level of the
     * configuration and moves between the fast and the maximum level with the
     * local load and the success of the last search. The first fast update and
     * the first full update report their times to the manager.
     *
     * @param cache The asset cache. It gives the ledger of the search.
     * @param fast True for a fast search. The result has `full_reply` as false.
     * @param continueCallback When it is not empty and returns false, the
     *        search stops early.
     * @return The status: the accounts, the amount and the paths in
     *         `alternatives`. It is the stored error when the request is not
     *         valid for the ledger, and the error `internal` when findPaths
     *         fails.
     */
    json::Value
    doUpdate(
        std::shared_ptr<AssetCache> const&,
        bool fast,
        std::function<bool()> const& continueCallback = {});

    /**
     * Returns the subscriber of the request.
     *
     * @return The subscriber, or null when the request has no subscriber or the
     *         subscriber is destroyed.
     */
    InfoSub::Pointer
    getSubscriber() const;

    /**
     * Tells if the request has a completion function.
     *
     * @return True for a request that has a completion function that
     *         updateComplete did not call yet.
     *
     * @note The function reads the completion function with no lock, although
     *       updateComplete clears it while it holds the index lock.
     */
    bool
    hasCompletion();

private:
    /**
     * Checks the stored parameters against the ledger of the cache. Writes the
     * destination currencies, the destination tag flag and the ledger to the
     * status, or the error.
     *
     * @param crCache The asset cache. It gives the ledger.
     * @return False when an account is not set, the source account is not in
     *         the ledger, the amount is not valid, or the destination account
     *         is not in the ledger and the amount is not XRP or is below the
     *         reserve. True otherwise.
     *
     * @note When an account is not set, the result is false and the function
     *       writes no error to the status.
     */
    bool
    isValid(std::shared_ptr<AssetCache> const& crCache);

    /**
     * Returns the pathfinder of a source asset from the map. When the map has
     * no entry, makes a pathfinder, searches the paths and ranks them, and adds
     * the entry.
     *
     * @param cache The asset cache. It gives the ledger of the search.
     * @param currencyMap The pathfinders of this search, by source asset.
     * @param currency The source asset.
     * @param dstAmount The amount to deliver.
     * @param level The search level.
     * @param continueCallback When it is not empty and returns false, the
     *        search stops early.
     * @return The entry of the map. It is null when the search of the
     *         pathfinder failed.
     */
    std::unique_ptr<Pathfinder> const&
    getPathFinder(
        std::shared_ptr<AssetCache> const&,
        HashMap<PathAsset, std::unique_ptr<Pathfinder>>&,
        PathAsset const&,
        STAmount const&,
        int const,
        std::function<bool()> const&);

    /**
     * Finds the paths from each source asset, and appends one entry to the
     * JSON argument for each source asset whose payment calculation succeeds.
     * On a true result, charges the consumer of the request by the count of
     * the source assets.
     *
     * The source assets are those of the request. Without them the asset of
     * `send_max` is the source asset, and without `send_max` the source assets
     * are the assets that the source account can send.
     *
     * @param cache The asset cache. It gives the ledger of the search.
     * @param level The search level.
     * @param jvArray The JSON array that gets the entries.
     * @param continueCallback When it is not empty and returns false, the
     *        search stops early.
     * @return False when the source assets come from the source account and
     *         there are more than rpc::tuning::kMaxAutoSrcCur of them. True
     *         otherwise.
     *
     * @note When `continueCallback` stops the search, the result is true and
     *       the array has the entries of the source assets before the stop.
     */
    bool
    findPaths(
        std::shared_ptr<AssetCache> const&,
        int const,
        json::Value&,
        std::function<bool()> const&);

    /**
     * Reads the parameters of the request into the members. On an error the
     * status of the request becomes the error.
     *
     * @param jvParams The parameters: `source_account`, `destination_account`,
     *        `destination_amount`, and optionally `send_max`,
     *        `source_currencies`, `id` and `domain`.
     * @return PFR_PJ_INVALID when a parameter is absent or not valid,
     *         PFR_PJ_NOCHANGE otherwise.
     *
     * @note PFR_PJ_NOCHANGE is the result for each set of valid parameters,
     *       also when the function changes the members.
     */
    int
    parseJson(json::Value const&);

    Application& app_;
    beast::Journal journal_;

    std::recursive_mutex lock_;

    PathRequestManager& owner_;

    std::weak_ptr<InfoSub> wpSubscriber_;  // Who this request came from
    std::function<void()> fCompletion_;
    resource::Consumer consumer_;  // Charge according to source currencies

    json::Value jvId_;
    json::Value jvStatus_;  // Last result

    // Client request parameters
    std::optional<AccountID> raSrcAccount_;
    std::optional<AccountID> raDstAccount_;
    STAmount saDstAmount_;
    std::optional<STAmount> saSendMax_;

    std::set<Asset> sciSourceAssets_;
    std::map<Asset, STPathSet> context_;

    std::optional<UInt256> domain_;

    bool convertAll_{};

    std::recursive_mutex indexLock_;
    LedgerIndex lastIndex_;
    bool lastIndexWasOpen_ = false;
    bool forceUpdate_ = false;
    bool inProgress_;

    int iLevel_;
    bool bLastSuccess_;

    int const iIdentifier_;

    std::chrono::steady_clock::time_point const created_;
    std::chrono::steady_clock::time_point quickReply_;
    std::chrono::steady_clock::time_point fullReply_;

    static unsigned int const kMaxPaths = 4;
};

}  // namespace xrpl
