#pragma once

#include <chrono>
#include <cstddef>

/**
 * Tuned constants.
 */
/** @{ */
namespace xrpl::rpc::tuning {

/**
 * Represents RPC limit parameter values that have a min, default and max.
 */
struct LimitRange
{
    unsigned int rmin, rDefault, rmax;
};

/**
 * Limits for the account_lines command.
 */
static constexpr LimitRange kAccountLines = {.rmin = 10, .rDefault = 200, .rmax = 400};

/**
 * Limits for the account_channels command.
 */
static constexpr LimitRange kAccountChannels = {.rmin = 10, .rDefault = 200, .rmax = 400};

/**
 * Limits for the account_currencies command. The default and maximum let most accounts get every
 * entry in one response; the walk is charged by kOwnerDirWalkMediumEntries.
 */
static constexpr LimitRange kAccountCurrencies = {.rmin = 10, .rDefault = 10'000, .rmax = 10'000};

/**
 * Limits for the account_objects command.
 */
static constexpr LimitRange kAccountObjects = {.rmin = 10, .rDefault = 200, .rmax = 400};

/**
 * Limits for the account_offers command.
 */
static constexpr LimitRange kAccountOffers = {.rmin = 10, .rDefault = 200, .rmax = 400};

/**
 * Limits for the account_tx command.
 */
static constexpr LimitRange kAccountTx = {.rmin = 10, .rDefault = 200, .rmax = 400};

/**
 * Limits for the book_offers command.
 */
static constexpr LimitRange kBookOffers = {.rmin = 1, .rDefault = 60, .rmax = 100};

/**
 * Maximum number of order book snapshots one subscribe request may render.
 *
 * Each `books` entry with `snapshot` renders one page of up to
 * kBookOffers.rDefault offers, or two pages with `both`. Bounding the page
 * count bounds the ledger reads and the response size one request can cause,
 * independently of how many entries fit in the request.
 */
static constexpr std::size_t kMaxSubscribeBookSnapshots = 100;

/**
 * Limits for the noripple_check command.
 */
static constexpr LimitRange kNoRippleCheck = {.rmin = 10, .rDefault = 300, .rmax = 400};

/**
 * The maximum number of owner directory entries the noripple_check command
 * will inspect in one request, independent of the `limit` on problems
 * reported. A response that stops early carries a `marker` to resume from.
 */
static constexpr std::size_t kNoRippleCheckMaxEntries = 10'000;

/**
 * An owner directory walk by account_currencies or noripple_check that inspects at most this many
 * entries is charged medium, as account_lines is for a full page, and one that inspects more is
 * charged heavy.
 */
static constexpr std::size_t kOwnerDirWalkMediumEntries = 400;

/**
 * Limits for the account_nftokens command, in pages.
 */
static constexpr LimitRange kAccountNfTokens = {.rmin = 20, .rDefault = 100, .rmax = 400};

/**
 * Limits for the nft_buy_offers & nft_sell_offers commands.
 */
static constexpr LimitRange kNftOffers = {.rmin = 50, .rDefault = 250, .rmax = 500};

/**
 * Default `fee_mult_max` for auto-filling a transaction's fee.
 *
 * The server refuses to auto-fill a fee above
 * `base * fee_mult_max / fee_div_max`.
 */
static constexpr int kDefaultAutoFillFeeMultiplier = 10;

/**
 * Default `fee_div_max` for auto-filling a transaction's fee.
 *
 * See kDefaultAutoFillFeeMultiplier.
 */
static constexpr int kDefaultAutoFillFeeDivisor = 1;

/**
 * Maximum number of legacy path finding requests running at once.
 *
 * Once this many are running, further requests fail with RpcTooBusy. Clients with
 * unlimited access are always admitted, and count towards the number in progress.
 */
static constexpr int kMaxPathfindsInProgress = 2;

/**
 * Maximum number of queued jobs at which legacy path finding is accepted.
 *
 * Counts jobs at JtClient priority or higher. Above this, requests from clients
 * without unlimited access fail with RpcTooBusy. This is lower than
 * kMaxJobQueueClients, so path finding is refused before other commands are.
 */
static constexpr int kMaxPathfindJobCount = 50;

/**
 * Maximum number of queued jobs at which RPC commands are accepted.
 *
 * Counts jobs at JtClient priority or higher. Above this, commands from clients
 * without unlimited access fail with RpcTooBusy.
 */
static constexpr int kMaxJobQueueClients = 500;

/**
 * Oldest age of the latest validated ledger at which RPC treats the server as
 * in sync.
 *
 * Above this, requests that need a current ledger are refused. The error depends
 * on the API version.
 */
constexpr auto kMaxValidatedLedgerAge = std::chrono::minutes{2};

/**
 * Largest accepted RPC request, in bytes.
 *
 * Caps both the HTTP JSON-RPC body and the WebSocket message. ServerHandler
 * hands it to the WebSocket transport as the largest message to read.
 */
static constexpr std::size_t kMaxRequestSize = 1'000'000;

/**
 * Longest prefix of a rejected request echoed back to the sender, in bytes.
 *
 * A rejected request is echoed only so the sender can tell which of its messages
 * was refused, and a short prefix is enough for that. Escaping expands a control
 * byte to six characters, so the echoed field holds at most 1536 characters
 * however the prefix is filled. The value is chosen rather than derived from
 * another limit.
 */
static constexpr std::size_t kMaxEchoedRequestSize = 256;

/**
 * Largest number of entries accepted in one `method: "batch"` request.
 */
static constexpr unsigned kMaxBatchEntries = 100;

/**
 * Entries covered by one reference RPC fee in subscribe and unsubscribe, where
 * an entry is an account or an MPT issuance named by the request.
 *
 * Charge: a request naming n entries is charged kFeeReferenceRpc (20) *
 * (1 + n / kSubscriptionsPerReferenceFee (20)), about 1 per entry. For
 * example, 25'000 entries cost kFeeReferenceRpc * (1 + 25'000 /
 * kSubscriptionsPerReferenceFee) = 25'020.
 *
 * Filling the default per-connection cap of 100'000 subscriptions, say in four
 * requests of 25'000, costs 4 * 25'020 = 100'080 in total. That stays under
 * the warning threshold (5'000) because the value checked against the
 * thresholds is the balance divided by 32, the decay window in seconds:
 * 100'080 / 32 = 3'127.
 *
 * Smallest allowed value: a client filling the cap should not get a load
 * warning. The warning comes at a checked value of 5'000, which is a charge
 * total of 5'000 * 32 = 160'000. Over 100'000 entries that allows at most
 * 1.6 per entry, so kSubscriptionsPerReferenceFee must be at least
 * kFeeReferenceRpc / 1.6 = 12.5, that is 13.
 *
 * Checking both sides of 12.5 with the real formula, for the same four
 * requests of 25'000 (n / kSubscriptionsPerReferenceFee rounds down):
 * - At 12: each request costs kFeeReferenceRpc * (1 + 25'000 / 12)
 *   = 20 * (1 + 2'083) = 41'680. Four cost 166'720, above 160'000, and read
 *   166'720 / 32 = 5'210, so filling the cap triggers the warning.
 * - At 13: each request costs kFeeReferenceRpc * (1 + 25'000 / 13)
 *   = 20 * (1 + 1'923) = 38'480. Four cost 153'920, under 160'000, and read
 *   153'920 / 32 = 4'810, just under the warning.
 *
 * Why 20 and not 13: at 13, filling the cap reads 4'810, so almost any
 * other request from that client would trigger the warning. At 20 it reads
 * 3'127, and the charge is exactly 1 per entry.
 */
static constexpr std::size_t kSubscriptionsPerReferenceFee = 20;

/**
 * Maximum number of pages in one response from a binary LedgerData request.
 */
static constexpr int kBinaryPageLength = 2048;

/**
 * Maximum number of pages in one response from a Json LedgerData request.
 */
static constexpr int kJsonPageLength = 256;

/**
 * Maximum number of pages in a LedgerData response.
 */
constexpr int
pageLength(bool isBinary)
{
    return isBinary ? kBinaryPageLength : kJsonPageLength;
}

/**
 * Maximum number of source currencies allowed in a path find request.
 */
static constexpr int kMaxSrcCur = 18;

/**
 * Maximum number of auto source currencies in a path find request.
 */
static constexpr int kMaxAutoSrcCur = 88;

}  // namespace xrpl::rpc::tuning
/** @} */
