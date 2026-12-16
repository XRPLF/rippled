#include <xrpld/app/ledger/TransactionMaster.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/Transaction.h>

#include <xrpl/basics/RangeSet.h>
#include <xrpl/basics/TaggedCache.h>
#include <xrpl/basics/TaggedCache.ipp>  // IWYU pragma: keep
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxMeta.h>
#include <xrpl/protocol/TxSearched.h>
#include <xrpl/shamap/SHAMapItem.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <boost/smart_ptr/intrusive_ptr.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

namespace xrpl {

namespace {

// Replaces `txn` with the cached transaction of `id`, or caches `txn` when there is none. A copy
// without its signing fields is never cached, so it cannot stand in for the full transaction;
// a cached full transaction stands in for it.
void
canonicalizeLoaded(
    TaggedCache<UInt256, Transaction>& cache,
    UInt256 const& id,
    std::shared_ptr<Transaction>& txn)
{
    if (!signaturesOmitted(*txn->getSTransaction()))
    {
        cache.canonicalizeReplaceClient(id, txn);
    }
    else if (auto cached = cache.fetch(id))
    {
        txn = std::move(cached);
    }
}

}  // namespace

TransactionMaster::TransactionMaster(Application& app)
    : app_(app)
    , cache_(
          "TransactionCache",
          65536,
          std::chrono::minutes{30},
          stopwatch(),
          app_.getJournal("TaggedCache"))
{
}

bool
TransactionMaster::inLedger(
    UInt256 const& hash,
    std::uint32_t ledger,
    std::optional<uint32_t> tseq,
    std::optional<uint32_t> netID)
{
    auto const txn = cache_.fetch(hash);

    if (!txn)
        return false;

    txn->setStatus(TransStatus::COMMITTED, ledger, tseq, netID);
    return true;
}

std::shared_ptr<Transaction>
TransactionMaster::fetchFromCache(UInt256 const& txnID)
{
    return cache_.fetch(txnID);
}

std::variant<std::pair<std::shared_ptr<Transaction>, std::shared_ptr<TxMeta>>, TxSearched>
TransactionMaster::fetch(UInt256 const& txnID, ErrorCodeI& ec)
{
    using TxPair = std::pair<std::shared_ptr<Transaction>, std::shared_ptr<TxMeta>>;

    if (auto txn = fetchFromCache(txnID); txn && !txn->isValidated())
        return std::pair{std::move(txn), nullptr};

    auto v = Transaction::load(txnID, app_, ec);

    if (std::holds_alternative<TxSearched>(v))
        return v;

    auto [txn, txnMeta] = std::get<TxPair>(v);

    if (txn)
        canonicalizeLoaded(cache_, txnID, txn);

    return std::pair{std::move(txn), std::move(txnMeta)};
}

std::variant<std::pair<std::shared_ptr<Transaction>, std::shared_ptr<TxMeta>>, TxSearched>
TransactionMaster::fetch(
    UInt256 const& txnID,
    ClosedInterval<uint32_t> const& range,
    ErrorCodeI& ec)
{
    using TxPair = std::pair<std::shared_ptr<Transaction>, std::shared_ptr<TxMeta>>;

    if (auto txn = fetchFromCache(txnID); txn && !txn->isValidated())
        return std::pair{std::move(txn), nullptr};

    auto v = Transaction::load(txnID, app_, range, ec);

    if (std::holds_alternative<TxSearched>(v))
        return v;

    auto [txn, txnMeta] = std::get<TxPair>(v);

    if (txn)
        canonicalizeLoaded(cache_, txnID, txn);

    return std::pair{std::move(txn), std::move(txnMeta)};
}

std::shared_ptr<STTx const>
TransactionMaster::fetch(
    boost::intrusive_ptr<SHAMapItem> const& item,
    SHAMapNodeType type,
    std::uint32_t uCommitLedger)
{
    std::shared_ptr<STTx const> txn;
    auto const iTx = fetchFromCache(item->key());

    if (!iTx)
    {
        if (type == SHAMapNodeType::TnTransactionNm)
        {
            SerialIter sit(item->slice());
            txn = std::make_shared<STTx const>(std::ref(sit));
        }
        else if (type == SHAMapNodeType::TnTransactionMd)
        {
            // The key is the ID: a leaf of a WitnessSeparation ledger has no signing fields.
            auto blob = SerialIter{item->slice()}.getVL();
            SerialIter sit{blob.data(), blob.size()};
            txn = std::make_shared<STTx const>(sit, item->key());
        }
    }
    else
    {
        if (uCommitLedger != 0u)
            iTx->setStatus(TransStatus::COMMITTED, uCommitLedger);

        txn = iTx->getSTransaction();
    }

    return txn;
}

void
TransactionMaster::canonicalize(std::shared_ptr<Transaction>* pTransaction)
{
    UInt256 const tid = (*pTransaction)->getID();
    if (tid != beast::kZero)
    {
        auto txn = *pTransaction;
        // VFALCO NOTE canonicalize can change the value of txn!
        canonicalizeLoaded(cache_, tid, txn);
        *pTransaction = txn;
    }
}

void
TransactionMaster::sweep()
{
    cache_.sweep();
}

TaggedCache<UInt256, Transaction>&
TransactionMaster::getCache()
{
    return cache_;
}

}  // namespace xrpl
