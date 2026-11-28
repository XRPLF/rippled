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

// Return values from parseJson <0 = invalid, >0 = valid
#define PFR_PJ_INVALID (-1)
#define PFR_PJ_NOCHANGE 0

class PathRequest final : public InfoSubRequest,
                          public std::enable_shared_from_this<PathRequest>,
                          public CountedObject<PathRequest>
{
public:
    using Wptr = std::weak_ptr<PathRequest>;
    using pointer = std::shared_ptr<PathRequest>;
    using Ref = pointer const&;
    using Wref = Wptr const&;

public:
    /**
     * Makes the request of a `path_find create` call, which sends each update
     * to its subscriber.
     *
     * @param app The application.
     * @param subscriber The connection that the updates go to.
     * @param id The number of the request, for its log lines.
     * @param owner The manager that holds the request.
     * @param journal Where the request writes its log lines.
     * @param apiVersion The API version of the `path_find create` call, which
     *        each update is shaped for.
     */
    PathRequest(
        Application& app,
        std::shared_ptr<InfoSub> const& subscriber,
        int id,
        PathRequestManager& owner,
        beast::Journal journal,
        unsigned int apiVersion);

    // ripple_path_find semantics
    // Completion function is called after path update is complete
    PathRequest(
        Application& app,
        std::function<void()> completion,
        resource::Consumer& consumer,
        int id,
        PathRequestManager&,
        beast::Journal journal);

    ~PathRequest() override;

    bool
    isNew();
    bool
    needsUpdate(bool newOnly, LedgerIndex index);

    // Called when the PathRequest update is complete.
    void
    updateComplete();

    std::pair<bool, json::Value>
    doCreate(std::shared_ptr<AssetCache> const&, json::Value const&);

    json::Value
    doClose() override;
    json::Value
    doStatus(json::Value const&) override;
    void
    doAborting() const;

    // update jvStatus
    json::Value
    doUpdate(
        std::shared_ptr<AssetCache> const&,
        bool fast,
        std::function<bool()> const& continueCallback = {});
    InfoSub::pointer
    getSubscriber() const;

    /**
     * Returns the API version of the `path_find create` request, which each
     * update of the request is shaped for.
     *
     * @return The version, or rpc::kApiInvalidVersion for a `ripple_path_find`
     *         request.
     */
    [[nodiscard]] unsigned int
    apiVersion() const noexcept
    {
        return apiVersion_;
    }
    bool
    hasCompletion();

private:
    bool
    isValid(std::shared_ptr<AssetCache> const& crCache);

    std::unique_ptr<Pathfinder> const&
    getPathFinder(
        std::shared_ptr<AssetCache> const&,
        HashMap<PathAsset, std::unique_ptr<Pathfinder>>&,
        PathAsset const&,
        STAmount const&,
        int const,
        std::function<bool()> const&);

    /**
     * Finds and sets a PathSet in the JSON argument.
     * Returns false if the source currencies are invalid.
     */
    bool
    findPaths(
        std::shared_ptr<AssetCache> const&,
        int const,
        json::Value&,
        std::function<bool()> const&);

    int
    parseJson(json::Value const&);

    Application& app_;
    beast::Journal journal_;

    std::recursive_mutex lock_;

    PathRequestManager& owner_;

    std::weak_ptr<InfoSub> wpSubscriber_;  // Who this request came from
    std::function<void()> fCompletion_;
    resource::Consumer& consumer_;  // Charge according to source currencies

    unsigned int const apiVersion_;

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
