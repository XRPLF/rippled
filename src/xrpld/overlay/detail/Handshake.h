#pragma once

#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/net/IPAddress.h>
#include <xrpl/beast/utility/Journal.h>

#include <boost/asio/ssl.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/dynamic_body.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace xrpl {

using SocketType = boost::beast::tcp_stream;
using StreamType = boost::beast::ssl_stream<SocketType>;
using RequestType = boost::beast::http::request<boost::beast::http::empty_body>;
using HttpRequestType = boost::beast::http::request<boost::beast::http::dynamic_body>;
using HttpResponseType = boost::beast::http::response<boost::beast::http::dynamic_body>;

/**
 * Computes a shared value based on the SSL connection state.
 *
 * When there is no man in the middle, both sides will compute the same
 * value. In the presence of an attacker, the computed values will be
 * different.
 *
 * @param ssl the SSL/TLS connection state.
 * @return A 256-bit value on success; an unseated optional otherwise.
 */
std::optional<UInt256>
makeSharedValue(StreamType& ssl, beast::Journal journal);

/**
 * The key exchange group the TLS handshake negotiated, as OpenSSL names it
 * (SecP384r1MLKEM1024, X25519MLKEM768, ...); empty before the handshake finished or when
 * OpenSSL names none.
 */
std::string
negotiatedGroup(StreamType& ssl);

/**
 * Insert fields headers necessary for upgrading the link to the peer protocol.
 */
void
buildHandshake(
    boost::beast::http::fields& h,
    UInt256 const& sharedValue,
    std::optional<std::uint32_t> networkID,
    beast::ip::Address publicIp,
    beast::ip::Address remoteIp,
    Application& app);

/**
 * Validate header fields necessary for upgrading the link to the peer
 * protocol.
 *
 * This performs critical security checks that ensure that prevent
 * MITM attacks on our peer-to-peer links and that the remote peer
 * has the private keys that correspond to the public identity it
 * claims.
 *
 * @return The public key of the remote peer.
 * @throws A class derived from std::exception.
 */
PublicKey
verifyHandshake(
    boost::beast::http::fields const& headers,
    UInt256 const& sharedValue,
    std::optional<std::uint32_t> networkID,
    beast::ip::Address publicIp,
    beast::ip::Address remote,
    Application& app);

/**
 * Make outbound http request
 *
 * @param crawlPublic if true then server's IP/Port are included in crawl
 * @param comprEnabled if true then compression feature is enabled
 * @param ledgerReplayEnabled if true then ledger-replay feature is enabled
 * @param txReduceRelayEnabled if true then transaction reduce-relay feature is
 * enabled
 * @param vpReduceRelayEnabled if true then validation/proposal reduce-relay
 * feature is enabled
 * @return http request with empty body
 */
RequestType
makeRequest(
    bool crawlPublic,
    bool comprEnabled,
    bool ledgerReplayEnabled,
    bool txReduceRelayEnabled,
    bool vpReduceRelayEnabled);

/**
 * Make http response
 *
 * @param crawlPublic if true then server's IP/Port are included in crawl
 * @param req incoming http request
 * @param publicIp server's public IP
 * @param remoteIp peer's IP
 * @param sharedValue shared value based on the SSL connection state
 * @param networkID specifies what network we intend to connect to
 * @param version supported protocol version
 * @param app Application's reference to access some common properties
 * @return http response
 */
HttpResponseType
makeResponse(
    bool crawlPublic,
    HttpRequestType const& req,
    beast::ip::Address publicIp,
    beast::ip::Address remoteIp,
    UInt256 const& sharedValue,
    std::optional<std::uint32_t> networkID,
    ProtocolVersion version,
    Application& app);

// Protocol features negotiated via HTTP handshake.
// The format is:
// X-Protocol-Ctl: feature1=value1[,value2]*[\s*;\s*feature2=value1[,value2]*]*
// value: \S+

// compression feature
static constexpr char kFeatureCompr[] = "compr";
// validation/proposal reduce-relay base squelch feature
static constexpr char kFeatureVprr[] = "vprr";
// transaction reduce-relay feature
static constexpr char kFeatureTxrr[] = "txrr";
// ledger replay
static constexpr char kFeatureLedgerReplay[] = "ledgerreplay";
// ML-KEM-768 key ratchet and AES-256-GCM record layer under TLS
static constexpr char kFeaturePQRatchet[] = "pqratchet";
static constexpr char kDelimFeature[] = ";";
static constexpr char kDelimValue[] = ",";

/**
 * Get feature's header value
 * @param headers request/response header
 * @param feature name
 * @return seated optional with feature's value if the feature
 *    is found in the header, unseated optional otherwise
 */
std::optional<std::string>
getFeatureValue(boost::beast::http::fields const& headers, std::string const& feature);

/**
 * Check if a feature's value is equal to the specified value
 * @param headers request/response header
 * @param feature to check
 * @param value of the feature to check, must be a single value; i.e. not
 *      value1,value2...
 * @return true if the feature's value matches the specified value, false if
 * doesn't match or the feature is not found in the header
 */
bool
isFeatureValue(
    boost::beast::http::fields const& headers,
    std::string const& feature,
    std::string const& value);

/**
 * Check if a feature is enabled
 * @param headers request/response header
 * @param feature to check
 * @return true if enabled
 */
bool
featureEnabled(boost::beast::http::fields const& headers, std::string const& feature);

/**
 * Check if a feature should be enabled for a peer. The feature
 *  is enabled if its configured value is true and the http header
 *  has the specified feature value.
 * @tparam Headers request (inbound) or response (outbound) header
 * @param request http headers
 * @param feature to check
 * @param value feature's value to check in the headers
 * @param config feature's configuration value
 * @return true if the feature is enabled
 */
template <typename Headers>
bool
peerFeatureEnabled(
    Headers const& request,
    std::string const& feature,
    std::string value,
    bool config)
{
    return config && isFeatureValue(request, feature, value);
}

/**
 * Wrapper for enable(1)/disable type(0) of feature
 */
template <typename Headers>
bool
peerFeatureEnabled(Headers const& request, std::string const& feature, bool config)
{
    return config && peerFeatureEnabled(request, feature, "1", config);
}

/**
 * Make request header X-Protocol-Ctl value with supported features
 * @param comprEnabled if true then compression feature is enabled
 * @param ledgerReplayEnabled if true then ledger-replay feature is enabled
 * @param txReduceRelayEnabled if true then transaction reduce-relay feature is
 * enabled
 * @param vpReduceRelayEnabled if true then validation/proposal reduce-relay
 * base squelch feature is enabled
 * @return X-Protocol-Ctl header value; it always offers the PQ ratchet
 */
std::string
makeFeaturesRequestHeader(
    bool comprEnabled,
    bool ledgerReplayEnabled,
    bool txReduceRelayEnabled,
    bool vpReduceRelayEnabled);

/**
 * Make response header X-Protocol-Ctl value with supported features.
 *  If the request has a feature that we support enabled
 *  and the feature's configuration is enabled then enable this feature in
 *  the response header.
 * @param header request's header
 * @param comprEnabled if true then compression feature is enabled
 * @param ledgerReplayEnabled if true then ledger-replay feature is enabled
 * @param txReduceRelayEnabled if true then transaction reduce-relay feature is
 * enabled
 * @param vpReduceRelayEnabled if true then validation/proposal reduce-relay
 * base squelch feature is enabled
 * @return X-Protocol-Ctl header value; it accepts the PQ ratchet whenever the request offers it
 */
std::string
makeFeaturesResponseHeader(
    HttpRequestType const& headers,
    bool comprEnabled,
    bool ledgerReplayEnabled,
    bool txReduceRelayEnabled,
    bool vpReduceRelayEnabled);

}  // namespace xrpl
