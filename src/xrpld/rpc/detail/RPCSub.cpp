#include <xrpld/rpc/RPCSub.h>

#include <xrpld/rpc/RPCCall.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>  // IWYU pragma: keep
#include <xrpl/server/InfoSub.h>

#include <boost/asio/io_context.hpp>

#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl {

// Subscription object for JSON-RPC
class RPCSubImp : public RPCSub
{
public:
    /**
     * Parses the url and stores its host, port and path. Without a port in the
     * url, the port is 443 for `https` and 80 for `http`. Throws
     * std::runtime_error when the url does not parse or when its scheme is not
     * `http` or `https`.
     *
     * @param source The subscription source.
     * @param ioContext The I/O context for the HTTP calls.
     * @param jobQueue The job queue that runs the sending job.
     * @param strUrl The url that gets the messages.
     * @param strUsername The user name for the HTTP calls.
     * @param strPassword The password for the HTTP calls.
     * @param registry The service registry. It gives the journal and the logs.
     *
     * @note The constructor stores the url in `url_`, but no function reads
     *       that member.
     */
    RPCSubImp(
        InfoSub::Source& source,
        boost::asio::io_context& ioContext,
        JobQueue& jobQueue,
        std::string const& strUrl,
        std::string strUsername,
        std::string strPassword,
        ServiceRegistry& registry)
        : RPCSub(source)
        , ioContext_(ioContext)
        , jobQueue_(jobQueue)
        , url_(strUrl)
        , username_(std::move(strUsername))
        , password_(std::move(strPassword))
        , j_(registry.getJournal("RPCSub"))
        , logs_(registry.getLogs())
    {
        ParsedUrl pUrl;

        if (!parseUrl(pUrl, strUrl))
        {
            Throw<std::runtime_error>("Failed to parse url.");
        }
        if (pUrl.scheme == "https")
        {
            ssl_ = true;
        }
        else if (pUrl.scheme != "http")
        {
            Throw<std::runtime_error>("Only http and https is supported.");
        }

        seq_ = 1;

        ip_ = pUrl.domain;
        if (!pUrl.port)
        {
            port_ = ssl_ ? 443 : 80;
        }
        else
        {
            port_ = *pUrl.port;
        }
        path_ = pUrl.path;

        JLOG(j_.info()) << "rpc_call::fromNetwork sub: ip=" << ip_ << " port=" << port_
                        << " ssl= " << (ssl_ ? "yes" : "no") << " path='" << path_ << "'";
    }

    ~RPCSubImp() override = default;

    /**
     * Queues @p jvObj for the sending job, which posts it to the url as the
     * parameters of an `event` call.
     *
     * @param jvObj The message.
     * @param broadcast False for a `path_find` update, true for each other
     *        message. It selects the level of the log line.
     */
    void
    send(json::Value const& jvObj, bool broadcast) override
    {
        std::scoped_lock const sl(lock_);

        auto const jm = broadcast ? j_.debug() : j_.info();
        JLOG(jm) << "rpc_call::fromNetwork push: " << jvObj;

        deque_.emplace_back(seq_++, jvObj);

        if (!sending_)
        {
            // Start a sending thread.
            JLOG(j_.info()) << "rpc_call::fromNetwork start";

            sending_ =
                jobQueue_.addJob(JtClientSubscribe, "RPCSubSendThr", [this] { sendThread(); });
        }
    }

    /**
     * Sets the user name for the HTTP calls that start after this call. Takes
     * the lock of the subscriber.
     *
     * @param strUsername The user name.
     */
    void
    setUsername(std::string const& strUsername) override
    {
        std::scoped_lock const sl(lock_);

        username_ = strUsername;
    }

    /**
     * Sets the password for the HTTP calls that start after this call. Takes
     * the lock of the subscriber.
     *
     * @param strPassword The password.
     */
    void
    setPassword(std::string const& strPassword) override
    {
        std::scoped_lock const sl(lock_);

        password_ = strPassword;
    }

private:
    // XXX Could probably create a bunch of send jobs in a single get of the
    // lock.
    /**
     * Starts an HTTP call to the url for each queued message, one at a time,
     * until the queue is empty. Runs as a job. Adds the sequence number of each
     * message as `seq` and posts the message as the parameters of an `event`
     * call, outside the lock. Logs an exception of the call and continues with
     * the next message.
     *
     * @note A message whose call throws is lost. The function removes each
     *       message from the queue before the call and does not send it again.
     *
     * @note The function reads the user name and the password with no lock,
     *       although setUsername and setPassword write them under the lock.
     */
    void
    sendThread()
    {
        json::Value jvEvent;
        bool bSend = false;

        do
        {
            {
                // Obtain the lock to manipulate the queue and change sending.
                std::scoped_lock const sl(lock_);

                if (deque_.empty())
                {
                    sending_ = false;
                    bSend = false;
                }
                else
                {
                    auto const [seq, env] = deque_.front();

                    deque_.pop_front();

                    jvEvent = env;
                    jvEvent["seq"] = seq;

                    bSend = true;
                }
            }

            // Send outside of the lock.
            if (bSend)
            {
                // XXX Might not need this in a try.
                try
                {
                    JLOG(j_.info()) << "rpc_call::fromNetwork: " << ip_;

                    rpc_call::fromNetwork(
                        ioContext_,
                        ip_,
                        port_,
                        username_,
                        password_,
                        path_,
                        "event",
                        jvEvent,
                        ssl_,
                        true,
                        logs_);
                }
                catch (std::exception const& e)
                {
                    JLOG(j_.info()) << "rpc_call::fromNetwork exception: " << e.what();
                }
            }
        } while (bSend);
    }

private:
    boost::asio::io_context& ioContext_;
    JobQueue& jobQueue_;

    std::string url_;
    std::string ip_;
    std::uint16_t port_;
    bool ssl_{false};
    std::string username_;
    std::string password_;
    std::string path_;

    int seq_;  // Next id to allocate.

    bool sending_{false};  // Sending thread is active.

    std::deque<std::pair<int, json::Value>> deque_;

    beast::Journal const j_;
    Logs& logs_;
};

//------------------------------------------------------------------------------

RPCSub::RPCSub(InfoSub::Source& source) : InfoSub(source, Consumer())
{
}

std::shared_ptr<RPCSub>
makeRPCSub(
    InfoSub::Source& source,
    boost::asio::io_context& ioContext,
    JobQueue& jobQueue,
    std::string const& strUrl,
    std::string const& strUsername,
    std::string const& strPassword,
    ServiceRegistry& registry)
{
    return std::make_shared<RPCSubImp>(
        std::ref(source),
        std::ref(ioContext),
        std::ref(jobQueue),
        strUrl,
        strUsername,
        strPassword,
        registry);
}

}  // namespace xrpl
