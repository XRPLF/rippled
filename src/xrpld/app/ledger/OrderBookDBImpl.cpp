#include <xrpld/app/ledger/OrderBookDBImpl.h>

#include <xrpld/app/ledger/LedgerMaster.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/AcceptedLedgerTx.h>
#include <xrpl/ledger/OrderBookDB.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/shamap/SHAMapMissingNode.h>

#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

OrderBookDBImpl::OrderBookDBImpl(ServiceRegistry& registry, OrderBookDBConfig const& config)
    : registry_(registry)
    , pathSearchMax_(config.pathSearchMax)
    , standalone_(config.standalone)
    , seq_(0)
    , j_(registry.getJournal("OrderBookDB"))
{
}

std::unique_ptr<OrderBookDB>
makeOrderBookDb(ServiceRegistry& registry, OrderBookDBConfig const& config)
{
    return std::make_unique<OrderBookDBImpl>(registry, config);
}

void
OrderBookDBImpl::setup(std::shared_ptr<ReadView const> const& ledger)
{
    if (!standalone_ && registry_.get().getOPs().isNeedNetworkLedger())
    {
        JLOG(j_.warn()) << "Eliding full order book update: no ledger";
        return;
    }

    auto const seq = seq_.load();

    if (seq != 0)
    {
        if ((ledger->seq() > seq) && ((ledger->seq() - seq) < 25600))
            return;

        if ((ledger->seq() <= seq) && ((seq - ledger->seq()) < 16))
            return;
    }

    if (seq_.exchange(ledger->seq()) != seq)
        return;

    JLOG(j_.debug()) << "Full order book update: " << seq << " to " << ledger->seq();

    if (pathSearchMax_ != 0)
    {
        if (standalone_)
        {
            update(ledger);
        }
        else
        {
            // Shorten job name to fit Linux 15-char thread name limit with "j:" prefix
            // "OB" + seq (max 9 digits) = 11 chars, + "j:" = 13 chars (fits in 15)
            registry_.get().getJobQueue().addJob(
                JtUpdatePf, "OB" + std::to_string(ledger->seq() % 1000000000), [this, ledger] {
                    update(ledger);
                });
        }
    }
}

void
OrderBookDBImpl::update(std::shared_ptr<ReadView const> const& ledger)
{
    if (pathSearchMax_ == 0)
        return;  // pathfinding has been disabled

    // A newer full update job is pending
    if (auto const seq = seq_.load(); seq > ledger->seq())
    {
        JLOG(j_.debug()) << "Eliding update for " << ledger->seq()
                         << " because of pending update to later " << seq;
        return;
    }

    decltype(allBooks_) allBooks;
    decltype(xrpBooks_) xrpBooks;
    decltype(domainBooks_) domainBooks;
    decltype(xrpDomainBooks_) xrpDomainBooks;

    allBooks.reserve(allBooks_.size());
    xrpBooks.reserve(xrpBooks_.size());

    JLOG(j_.debug()) << "Beginning update (" << ledger->seq() << ")";

    // walk through the entire ledger looking for orderbook/AMM entries
    int cnt = 0;
    bool skipped = false;

    try
    {
        // Evaluated once, as a range-for would: each end() call heap-allocates a new iterator.
        auto const end = ledger->sles.end();
        for (auto it = ledger->sles.begin(); it != end; ++it)
        {
            if (registry_.get().isStopping())
            {
                JLOG(j_.info()) << "Update halted because the process is stopping";
                seq_.store(0);
                return;
            }

            // An entry that can't be parsed is skipped rather than failing the update.
            std::shared_ptr<SLE const> sle;
            try
            {
                sle = *it;
            }
            catch (std::exception const& ex)
            {
                JLOG(j_.warn()) << "Skipping an unreadable entry in " << ledger->seq() << ": "
                                << ex.what();
                skipped = true;
                continue;
            }
            // LCOV_EXCL_START
            catch (...)
            {
                JLOG(j_.warn()) << "Skipping an unreadable entry in " << ledger->seq()
                                << ": unknown exception";
                skipped = true;
                continue;
            }
            // LCOV_EXCL_STOP

            if (sle->getType() == ltDIR_NODE && sle->isFieldPresent(sfExchangeRate) &&
                sle->getFieldH256(sfRootIndex) == sle->key())
            {
                Book book;

                if (sle->isFieldPresent(sfTakerPaysCurrency))
                {
                    Issue issue;
                    issue.currency = sle->getFieldH160(sfTakerPaysCurrency);
                    issue.account = sle->getFieldH160(sfTakerPaysIssuer);
                    book.in = issue;
                }
                else
                {
                    XRPL_ASSERT(
                        sle->isFieldPresent(sfTakerPaysMPT),
                        "xrpl::OrderBookDBImpl::update : must be TakerPaysMPT");
                    book.in = sle->getFieldH192(sfTakerPaysMPT);
                }
                if (sle->isFieldPresent(sfTakerGetsCurrency))
                {
                    Issue issue;
                    issue.currency = sle->getFieldH160(sfTakerGetsCurrency);
                    issue.account = sle->getFieldH160(sfTakerGetsIssuer);
                    book.out = issue;
                }
                else
                {
                    XRPL_ASSERT(
                        sle->isFieldPresent(sfTakerGetsMPT),
                        "xrpl::OrderBookDBImpl::update : must be TakerGetsMPT");
                    book.out = sle->getFieldH192(sfTakerGetsMPT);
                }
                book.domain = (*sle)[~sfDomainID];

                if (book.domain)
                {
                    domainBooks[{book.in, *book.domain}].insert(book.out);
                }
                else
                {
                    allBooks[book.in].insert(book.out);
                }

                if (book.domain && isXRP(book.out))
                {
                    xrpDomainBooks.insert({book.in, *book.domain});
                }
                else if (isXRP(book.out))
                {
                    xrpBooks.insert(book.in);
                }

                ++cnt;
            }
            else if (sle->getType() == ltAMM)
            {
                auto const asset1 = (*sle)[sfAsset];
                auto const asset2 = (*sle)[sfAsset2];
                auto const addBook = [&](Asset const& in, Asset const& out) {
                    allBooks[in].insert(out);

                    if (isXRP(out))
                        xrpBooks.insert(in);

                    ++cnt;
                };
                addBook(asset1, asset2);
                addBook(asset2, asset1);
            }
        }
    }
    catch (SHAMapMissingNode const& mn)
    {
        JLOG(j_.info()) << "Missing node in " << ledger->seq() << " during update: " << mn.what();
        seq_.store(0);
        return;
    }
    // An OpenView parses its base entries as it advances, so they can't be skipped one by one.
    catch (std::exception const& ex)
    {
        JLOG(j_.warn()) << "Unreadable entry in " << ledger->seq()
                        << " during update: " << ex.what();
        seq_.store(0);
        return;
    }
    // LCOV_EXCL_START
    catch (...)
    {
        JLOG(j_.warn()) << "Unreadable entry in " << ledger->seq()
                        << " during update: unknown exception";
        seq_.store(0);
        return;
    }
    // LCOV_EXCL_STOP

    JLOG(j_.debug()) << "Update completed (" << ledger->seq() << "): " << cnt << " books found";

    {
        std::scoped_lock const sl(lock_);
        allBooks_.swap(allBooks);
        xrpBooks_.swap(xrpBooks);
        domainBooks_.swap(domainBooks);
        xrpDomainBooks_.swap(xrpDomainBooks);
    }

    // A skipped entry may have been a book, so let the next setup() rebuild.
    if (skipped)
        seq_.store(0);

    registry_.get().getLedgerMaster().newOrderBookDB();
}

void
OrderBookDBImpl::addOrderBook(Book const& book)
{
    bool const toXRP = isXRP(book.out);

    std::scoped_lock const sl(lock_);

    if (book.domain)
    {
        domainBooks_[{book.in, *book.domain}].insert(book.out);
    }
    else
    {
        allBooks_[book.in].insert(book.out);
    }

    if (book.domain && toXRP)
    {
        xrpDomainBooks_.insert({book.in, *book.domain});
    }
    else if (toXRP)
    {
        xrpBooks_.insert(book.in);
    }
}

// return list of all order books that want this issuerID and currencyID
std::vector<Book>
OrderBookDBImpl::getBooksByTakerPays(Asset const& asset, std::optional<UInt256> const& domain)
{
    std::vector<Book> ret;

    {
        std::scoped_lock const sl(lock_);

        auto const getBooks = [&](auto const& container, auto const& key) {
            if (auto const it = container.find(key); it != container.end())
            {
                auto const& books = it->second;
                ret.reserve(books.size());

                for (auto const& gets : books)
                    ret.emplace_back(asset, gets, domain);
            }
        };

        if (!domain)
        {
            getBooks(allBooks_, asset);
        }
        else
        {
            getBooks(domainBooks_, std::make_pair(asset, *domain));
        }
    }

    return ret;
}

int
OrderBookDBImpl::getBookSize(Asset const& asset, std::optional<UInt256> const& domain)
{
    std::scoped_lock const sl(lock_);

    if (!domain)
    {
        if (auto const it = allBooks_.find(asset); it != allBooks_.end())
            return static_cast<int>(it->second.size());
    }
    else
    {
        if (auto const it = domainBooks_.find({asset, *domain}); it != domainBooks_.end())
            return static_cast<int>(it->second.size());
    }

    return 0;
}

bool
OrderBookDBImpl::isBookToXRP(Asset const& asset, std::optional<Domain> const& domain)
{
    std::scoped_lock const sl(lock_);
    if (domain)
        return xrpDomainBooks_.contains({asset, *domain});
    return xrpBooks_.contains(asset);
}

HashSet<Book>
affectedBooks(AcceptedLedgerTx const& alTx, beast::Journal const& j)
{
    HashSet<Book> result;

    for (auto const& node : alTx.getMeta().getNodes())
    {
        try
        {
            if (node.getFieldU16(sfLedgerEntryType) == ltOFFER)
            {
                auto const extract = [&](SField const& field) {
                    if (auto data = dynamic_cast<STObject const*>(node.peekAtPField(field)); data &&
                        data->isFieldPresent(sfTakerPays) && data->isFieldPresent(sfTakerGets))
                    {
                        result.emplace(
                            data->getFieldAmount(sfTakerGets).asset(),
                            data->getFieldAmount(sfTakerPays).asset(),
                            (*data)[~sfDomainID]);
                    }
                };

                if (node.getFName() == sfModifiedNode)
                {
                    extract(sfPreviousFields);
                }
                else if (node.getFName() == sfCreatedNode)
                {
                    extract(sfNewFields);
                }
                else if (node.getFName() == sfDeletedNode)
                {
                    extract(sfFinalFields);
                }
            }
        }
        catch (std::exception const& ex)
        {
            // The bad node is skipped; other affected books in the same
            // transaction are still returned. Logged at warn so a malformed
            // offer node is visible to operators.
            JLOG(j.warn()) << "affectedBooks: skipping malformed node (" << ex.what() << ")";
        }
    }

    return result;
}

}  // namespace xrpl
