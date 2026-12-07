#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/detail/RPCHelpers.h>
#include <xrpld/rpc/detail/RPCLedgerHelpers.h>
#include <xrpld/rpc/detail/SpecBridge.hpp>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/nftPageMask.h>
#include <xrpl/resource/Fees.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace xrpl {

/**
 * Gathers all objects for an account in a ledger.
 * @param ledger Ledger to search account objects.
 * @param account AccountID to find objects for.
 * @param typeFilter Gathers objects of these types. empty gathers all types.
 * @param dirIndex Begin gathering account objects from this directory.
 * @param entryIndex Begin gathering objects from this directory node.
 * @param limit Maximum number of objects to find.
 * @param sponsoredFilter If set, only return objects whose sponsored state matches the value.
 * @param deletionBlockersOnly If true, of the Manifest entries only a revocation is gathered.
 * @param jvResult A JSON result that holds the request objects.
 */
bool
getAccountObjects(
    ReadView const& ledger,
    AccountID const& account,
    std::optional<std::vector<LedgerEntryType>> const& typeFilter,
    UInt256 dirIndex,
    UInt256 entryIndex,
    std::uint32_t const limit,
    std::optional<bool> const sponsoredFilter,
    bool const deletionBlockersOnly,
    json::Value& jvResult)
{
    // check if dirIndex is valid
    if (!dirIndex.isZero() && !ledger.read({ltDIR_NODE, dirIndex}))
        return false;

    auto const typeMatchesFilter = [](std::vector<LedgerEntryType> const& typeFilter,
                                      LedgerEntryType ledgerType) {
        auto const it = std::ranges::find(typeFilter, ledgerType);
        return it != typeFilter.end();
    };

    auto const sponsoredMatchesFilter =
        [&sponsoredFilter](std::optional<AccountID> const& sponsor) {
            if (!sponsoredFilter.has_value())
                return true;
            return sponsor.has_value() == *sponsoredFilter;
        };

    // if dirIndex != 0, then all NFTs have already been returned.  only
    // iterate NFT pages if the filter says so AND dirIndex == 0
    bool iterateNFTPages =
        (!typeFilter.has_value() || typeMatchesFilter(typeFilter.value(), ltNFTOKEN_PAGE)) &&
        dirIndex.isZero();

    Keylet const firstNFTPage = keylet::nftokenPageMin(account);

    // we need to check the marker to see if it is an NFTTokenPage index.
    if (iterateNFTPages && entryIndex.isNonZero())
    {
        // if it is we will try to iterate the pages up to the limit
        // and then change over to the owner directory

        if (firstNFTPage.key != (entryIndex & ~nft::kPageMask))
            iterateNFTPages = false;
    }

    auto& jvObjects = (jvResult[jss::account_objects] = json::ValueType::Array);

    // this is a mutable version of limit, used to seamlessly switch
    // to iterating directory entries when nftokenpages are exhausted
    uint32_t limitLeft = limit;

    // iterate NFTokenPages preferentially
    if (iterateNFTPages)
    {
        Keylet const first =
            entryIndex.isZero() ? firstNFTPage : Keylet{ltNFTOKEN_PAGE, entryIndex};

        Keylet const last = keylet::nftokenPageMax(account);

        auto currentKey = ledger.succ(first.key, last.key.next()).value_or(last.key);

        auto currentPage = ledger.read(Keylet{ltNFTOKEN_PAGE, currentKey});

        while (currentPage)
        {
            std::optional<AccountID> const nftSponsor = currentPage->at(~sfSponsor);
            bool const canAppendNFT = sponsoredMatchesFilter(nftSponsor);
            if (canAppendNFT)
                jvObjects.append(currentPage->getJson());
            auto const npm = (*currentPage)[~sfNextPageMin];
            if (npm)
            {
                currentPage = ledger.read(Keylet(ltNFTOKEN_PAGE, *npm));
            }
            else
            {
                currentPage = nullptr;
            }

            if (--limitLeft == 0 && currentPage)
            {
                jvResult[jss::limit] = limit;
                jvResult[jss::marker] = std::string("0,") + to_string(currentKey);
                return true;
            }

            if (!npm)
                break;

            currentKey = *npm;
        }

        // if execution reaches here then we're about to transition
        // to iterating the root directory (and the conventional
        // behaviour of this RPC function.) Therefore we should
        // zero entryIndex so as not to terribly confuse things.
        entryIndex = beast::kZero;
    }

    auto const root = keylet::ownerDir(account);
    auto startEntryFound = false;

    if (dirIndex.isZero())
    {
        dirIndex = root.key;
        startEntryFound = true;
    }

    auto dir = ledger.read({ltDIR_NODE, dirIndex});
    if (!dir)
    {
        // it's possible the user had nftoken pages but no
        // directory entries. If there's no nftoken page, we will
        // give empty array for account_objects.
        if (limitLeft >= limit)
            jvResult[jss::account_objects] = json::ValueType::Array;

        // non-zero dirIndex validity was checked in the beginning of this
        // function; by this point, it should be zero. This function returns
        // true regardless of nftoken page presence; if absent, account_objects
        // is already set as an empty array. Notice we will only return false in
        // this function when entryIndex can not be found, indicating an invalid
        // marker error.
        return true;
    }

    std::uint32_t itemsAdded = 0;
    for (;;)
    {
        auto const& dirEntries = dir->getFieldV256(sfIndexes);
        auto entryIter = dirEntries.begin();

        if (!startEntryFound)
        {
            entryIter = std::find(entryIter, dirEntries.end(), entryIndex);
            if (entryIter == dirEntries.end())
                return false;

            startEntryFound = true;
        }

        // it's possible that the returned NFTPages exactly filled the
        // response.  Check for that condition.
        if (itemsAdded == limitLeft && limitLeft < limit && entryIter != dirEntries.end())
        {
            jvResult[jss::limit] = limit;
            jvResult[jss::marker] = to_string(dirIndex) + ',' + to_string(*entryIter);
            return true;
        }

        for (; entryIter != dirEntries.end(); ++entryIter)
        {
            auto const sleNode = ledger.read(keylet::child(*entryIter));
            if (!sleNode)
            {
                // LCOV_EXCL_START
                UNREACHABLE("xrpl::doAccountObjects : null SLE");
                continue;
                // LCOV_EXCL_STOP
            }

            bool canAppend = true;

            if (typeFilter.has_value() &&
                !typeMatchesFilter(typeFilter.value(), sleNode->getType()))
                canAppend = false;

            // An object counts as sponsored no matter which party's directory
            // it was found through; the sponsorship need not belong to
            // `account`'s side.
            std::optional<AccountID> sponsor;
            if (sleNode->getType() == ltRIPPLE_STATE)
            {
                sponsor = getLedgerEntryReserveSponsorID(sleNode, sfHighSponsor);
                if (!sponsor)
                    sponsor = getLedgerEntryReserveSponsorID(sleNode, sfLowSponsor);
            }
            else if (isLedgerEntrySupportedBySponsorship(*sleNode))
            {
                sponsor = getLedgerEntryReserveSponsorID(sleNode);
            }

            if (!sponsoredMatchesFilter(sponsor))
                canAppend = false;

            // AccountDelete deletes the Manifest entries of the account,
            // unless the manifest is a revocation.
            if (deletionBlockersOnly && sleNode->getType() == ltMANIFEST &&
                sleNode->at(sfSequence) != std::numeric_limits<std::uint32_t>::max())
                canAppend = false;

            if (canAppend)
                jvObjects.append(sleNode->getJson(JsonOptions::Values::None));

            if (++itemsAdded == limitLeft)
            {
                if (++entryIter != dirEntries.end())
                {
                    jvResult[jss::limit] = limit;
                    jvResult[jss::marker] = to_string(dirIndex) + ',' + to_string(*entryIter);
                    return true;
                }

                break;
            }
        }

        auto const nodeIndex = dir->getFieldU64(sfIndexNext);
        if (nodeIndex == 0)
            return true;

        dirIndex = keylet::page(root, nodeIndex).key;
        dir = ledger.read({ltDIR_NODE, dirIndex});
        if (!dir)
            return true;

        if (itemsAdded == limitLeft)
        {
            auto const& currentDirEntries = dir->getFieldV256(sfIndexes);
            if (!currentDirEntries.empty())
            {
                jvResult[jss::limit] = limit;
                jvResult[jss::marker] =
                    to_string(dirIndex) + ',' + to_string(*currentDirEntries.begin());
            }

            return true;
        }
    }
}

json::Value
doAccountObjects(rpc::JsonContext& context)
{
    auto const& params = context.params;
    if (!params.isMember(jss::account))
        return rpc::missingFieldError(jss::account);

    if (!params[jss::account].isString())
        return rpc::invalidFieldError(jss::account);

    std::shared_ptr<ReadView const> ledger;
    auto result = rpc::lookupLedger(ledger, context);
    if (ledger == nullptr)
        return result;

    auto const id = parseBase58<AccountID>(params[jss::account].asString());
    if (!id)
    {
        rpc::injectError(RpcActMalformed, result);
        return result;
    }
    auto const accountID{id.value()};

    if (!ledger->exists(keylet::account(accountID)))
        return rpcError(RpcActNotFound);

    std::optional<std::vector<LedgerEntryType>> typeFilter;

    bool const deletionBlockersOnly = params.isMember(jss::deletion_blockers_only) &&
        params[jss::deletion_blockers_only].asBool();
    if (deletionBlockersOnly)
    {
        struct
        {
            json::StaticString name;
            LedgerEntryType type;
        } static constexpr kDeletionBlockers[] = {
            {.name = jss::check, .type = ltCHECK},
            {.name = jss::escrow, .type = ltESCROW},
            {.name = jss::nft_page, .type = ltNFTOKEN_PAGE},
            {.name = jss::payment_channel, .type = ltPAYCHAN},
            {.name = jss::state, .type = ltRIPPLE_STATE},
            {.name = jss::mpt_issuance, .type = ltMPTOKEN_ISSUANCE},
            {.name = jss::mptoken, .type = ltMPTOKEN},
            {.name = jss::permissioned_domain, .type = ltPERMISSIONED_DOMAIN},
            {.name = jss::vault, .type = ltVAULT},
            {.name = jss::sponsorship, .type = ltSPONSORSHIP},
            {.name = jss::transaction_proposal, .type = ltTRANSACTION_PROPOSAL},
            {.name = jss::manifest_entry, .type = ltMANIFEST},
        };

        typeFilter.emplace();
        typeFilter->reserve(std::size(kDeletionBlockers));

        for (auto [name, type] : kDeletionBlockers)
        {
            // LCOV_EXCL_START the arcs not taken are the exceptions of the JSON reads
            if (params.isMember(jss::type) && name != params[jss::type])
            // LCOV_EXCL_STOP
            {
                continue;
            }

            typeFilter->push_back(type);
        }
    }
    else
    {
        auto [rpcStatus, type] = rpc::chooseLedgerEntryType(params);

        if (!rpc::isAccountObjectsValidType(type))
            return rpc::invalidFieldError(jss::type);

        if (rpcStatus)
        {
            result.clear();
            rpc::injectSpecError(result, rpcStatus);
            return result;
        }
        if (type != ltANY)
        {
            typeFilter = std::vector<LedgerEntryType>({type});
        }
    }

    unsigned int limit = 0;
    if (auto err = readLimitField(limit, rpc::tuning::kAccountObjects, context))
        return *err;

    UInt256 dirIndex;
    UInt256 entryIndex;
    if (params.isMember(jss::marker))
    {
        auto const& marker = params[jss::marker];
        if (!marker.isString())
            return rpc::expectedFieldError(jss::marker, "string");

        auto const& markerStr = marker.asString();
        auto const& idx = markerStr.find(',');
        if (idx == std::string::npos)
            return rpc::invalidFieldError(jss::marker);

        if (!dirIndex.parseHex(markerStr.substr(0, idx)))
            return rpc::invalidFieldError(jss::marker);

        if (!entryIndex.parseHex(markerStr.substr(idx + 1)))
            return rpc::invalidFieldError(jss::marker);
    }

    std::optional<bool> sponsoredFilter;
    if (params.isMember(jss::sponsored))
    {
        auto const& sponsoredJv = params[jss::sponsored];
        if (!sponsoredJv.isBool())
            return rpc::expectedFieldError(jss::sponsored, "boolean");

        sponsoredFilter = sponsoredJv.asBool();
    }

    if (!getAccountObjects(
            *ledger,
            accountID,
            typeFilter,
            dirIndex,
            entryIndex,
            limit,
            sponsoredFilter,
            deletionBlockersOnly,
            result))
        return rpc::invalidFieldError(jss::marker);

    result[jss::account] = toBase58(accountID);
    context.loadType = resource::kFeeMediumBurdenRpc;
    return result;
}

}  // namespace xrpl
