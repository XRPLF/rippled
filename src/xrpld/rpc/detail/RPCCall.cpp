#include <xrpld/rpc/RPCCall.h>

#include <xrpld/core/Config.h>
#include <xrpld/rpc/MethodNames.h>
#include <xrpld/rpc/ServerHandler.h>

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/core/LexicalCast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/net/HTTPClient.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/regex/v5/regex.hpp>
#include <boost/regex/v5/regex_match.hpp>
#include <boost/system/detail/error_code.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xrpl {

class RPCParser;

namespace {

/**
 * The member function a command dispatches to.
 *
 * of() takes the function as a template argument, and there is no default
 * constructor, so a table entry that omits its parser does not compile.
 *
 * The pointer is not also checked against null, because gcc under
 * -fsanitize=undefined does not fold a pointer to a member function in a
 * constant expression. A null check in commandsValid(), or a requires clause on
 * Fn, both fail to compile there.
 */
class Parse
{
public:
    using Function = json::Value (RPCParser::*)(json::Value const& jvParams);

    /**
     * Build a Parse that calls a given member function.
     *
     * @tparam Fn The member function to call.
     * @return The Parse.
     */
    template <Function Fn>
    static constexpr Parse
    of() noexcept
    {
        return Parse{Fn};
    }

    /**
     * Call the parser.
     *
     * Defined below RPCParser, because calling one of its members needs the
     * complete class.
     *
     * @param parser The parser to call the member function on.
     * @param jvParams The command line arguments, as an array.
     * @return The request, or an error.
     */
    json::Value
    operator()(RPCParser& parser, json::Value const& jvParams) const;

private:
    constexpr explicit Parse(Function fn) noexcept : fn_(fn)
    {
    }

    Function fn_;
};

// One command the command line accepts: the method it names, the parser that
// turns arguments into a request, and how many arguments that parser needs.
//
// Declared out here, rather than nested in RPCParser, so that the defaults
// below can be used: a default member initializer is not available while the
// enclosing class is still incomplete, which is when the table is built.
struct Command
{
    // For a command that accepts any number of parameters.
    static constexpr unsigned kUnlimitedParams = std::numeric_limits<unsigned>::max();

    std::string_view name;
    Parse parse;
    unsigned minParams = 0;
    unsigned maxParams = kUnlimitedParams;
};

}  // namespace

//
// HTTP protocol
//
// This ain't Apache.  We're just using HTTP header for the length field
// and to be compatible with other JSON-RPC implementations.
//

std::string
createHTTPPost(
    std::string const& strHost,
    std::string const& strPath,
    std::string const& strMsg,
    std::unordered_map<std::string, std::string> const& mapRequestHeaders)
{
    std::ostringstream s;

    // CHECKME this uses a different version than the replies below use. Is
    //         this by design or an accident or should it be using
    //         build_info::getFullVersionString () as well?

    s << "POST " << (strPath.empty() ? "/" : strPath) << " HTTP/1.0\r\n"
      << "User-Agent: " << systemName() << "-json-rpc/v1\r\n"
      << "Host: " << strHost << "\r\n"
      << "Content-Type: application/json\r\n"
      << "Content-Length: " << strMsg.size() << "\r\n"
      << "Accept: application/json\r\n";

    for (auto const& [k, v] : mapRequestHeaders)
        s << k << ": " << v << "\r\n";

    s << "\r\n" << strMsg;

    return s.str();
}

class RPCParser
{
private:
    unsigned const apiVersion_;
    beast::Journal const j_;

    // TODO New routine for parsing ledger parameters, other routines should
    // standardize on this.
    static bool
    jvParseLedger(json::Value& jvRequest, std::string const& strLedger)
    {
        if (strLedger == "current" || strLedger == "closed" || strLedger == "validated")
        {
            jvRequest[jss::ledger_index] = strLedger;
        }
        else if (strLedger.length() == 64)
        {
            // YYY Could confirm this is a UInt256.
            jvRequest[jss::ledger_hash] = strLedger;
        }
        else
        {
            jvRequest[jss::ledger_index] = beast::lexicalCast<std::uint32_t>(strLedger);
        }

        return true;
    }

    // Build a object { "currency" : "XYZ", "issuer" : "rXYX" }
    static json::Value
    jvParseCurrencyIssuer(std::string const& strCurrencyIssuer)
    {
        // Matches a sequence of 3 characters from
        // `xrpl::detail::isoCharSet` (the currency),
        // optionally followed by a forward slash and some other characters
        // (the issuer).
        // https://www.boost.org/doc/libs/1_82_0/libs/regex/doc/html/boost_regex/syntax/perl_syntax.html
        static boost::regex const kReCurIss("\\`([][:alnum:]<>(){}[|?!@#$%^&*]{3})(?:/(.+))?\\'");

        boost::smatch smMatch;

        if (boost::regex_match(strCurrencyIssuer, smMatch, kReCurIss))
        {
            json::Value jvResult(json::ValueType::Object);
            std::string const strCurrency = smMatch[1];
            std::string const strIssuer = smMatch[2];

            jvResult[jss::currency] = strCurrency;

            if (!strIssuer.empty())
            {
                // Could confirm issuer is a valid XRPL address.
                jvResult[jss::issuer] = strIssuer;
            }

            return jvResult;
        }

        return rpc::makeParamError(
            std::string("Invalid currency/issuer '") + strCurrencyIssuer + "'");
    }

    static bool
    validPublicKey(std::string const& strPk, TokenType type = TokenType::AccountPublic)
    {
        if (parseBase58<xrpl::PublicKey>(type, strPk))
            return true;

        auto pkHex = strUnHex(strPk);
        if (!pkHex)
            return false;

        if (!publicKeyType(makeSlice(*pkHex)))
            return false;

        return true;
    }

private:
    using ParseFuncPtr = json::Value (RPCParser::*)(json::Value const& jvParams);

    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseAsIs(json::Value const& jvParams)
    {
        json::Value v(json::ValueType::Object);

        if (jvParams.isArray() && (jvParams.size() > 0))
            v[jss::params] = jvParams;

        return v;
    }

    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseInternal(json::Value const& jvParams)
    {
        json::Value v(json::ValueType::Object);
        v[jss::internal_command] = jvParams[0u];

        json::Value params(json::ValueType::Array);

        for (unsigned i = 1; i < jvParams.size(); ++i)
            params.append(jvParams[i]);

        v[jss::params] = params;

        return v;
    }

    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseManifest(json::Value const& jvParams)
    {
        if (jvParams.size() == 1)
        {
            json::Value jvRequest(json::ValueType::Object);

            std::string const strPk = jvParams[0u].asString();
            if (!validPublicKey(strPk, TokenType::NodePublic))
                return rpcError(RpcPublicMalformed);

            jvRequest[jss::public_key] = strPk;

            return jvRequest;
        }

        return rpcError(RpcInvalidParams);
    }

    // fetch_info [clear]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseFetchInfo(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);
        unsigned int const iParams = jvParams.size();

        if (iParams != 0)
            jvRequest[jvParams[0u].asString()] = true;

        return jvRequest;
    }

    // account_tx accountID [ledger_min [ledger_max [limit [offset]]]] [binary]
    // [count] [descending]
    json::Value
    // NOLINTNEXTLINE(readability-make-member-function-const)
    parseAccountTransactions(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);
        unsigned int iParams = jvParams.size();

        auto const account = parseBase58<AccountID>(jvParams[0u].asString());
        if (!account)
            return rpcError(RpcActMalformed);

        jvRequest[jss::account] = toBase58(*account);

        bool bDone = false;

        while (!bDone && iParams >= 2)
        {
            // VFALCO Why is json::StaticString appearing on the right side?
            if (jvParams[iParams - 1].asString() == jss::binary)
            {
                jvRequest[jss::binary] = true;
                --iParams;
            }
            else if (jvParams[iParams - 1].asString() == jss::count)
            {
                jvRequest[jss::count] = true;
                --iParams;
            }
            else if (jvParams[iParams - 1].asString() == jss::descending)
            {
                jvRequest[jss::descending] = true;
                --iParams;
            }
            else
            {
                bDone = true;
            }
        }

        if (1 == iParams)
        {
        }
        else if (2 == iParams)
        {
            if (!jvParseLedger(jvRequest, jvParams[1u].asString()))
                return jvRequest;
        }
        else
        {
            std::int64_t const uLedgerMin = jvParams[1u].asInt();
            std::int64_t const uLedgerMax = jvParams[2u].asInt();

            if (uLedgerMax != -1 && uLedgerMax < uLedgerMin)
            {
                if (apiVersion_ == 1)
                    return rpcError(RpcLgrIdxsInvalid);
                return rpcError(RpcNotSynced);
            }

            jvRequest[jss::ledger_index_min] = jvParams[1u].asInt();
            jvRequest[jss::ledger_index_max] = jvParams[2u].asInt();

            if (iParams >= 4)
                jvRequest[jss::limit] = jvParams[3u].asInt();

            if (iParams >= 5)
                jvRequest[jss::offset] = jvParams[4u].asInt();
        }

        return jvRequest;
    }

    // book_offers <taker_pays> <taker_gets> [<taker> [<ledger> [<limit>
    // [<proof> [<marker>]]]]] limit: 0 = no limit proof: 0 or 1
    //
    // Mnemonic: taker pays --> offer --> taker gets
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseBookOffers(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        json::Value jvTakerPays = jvParseCurrencyIssuer(jvParams[0u].asString());
        json::Value jvTakerGets = jvParseCurrencyIssuer(jvParams[1u].asString());

        if (isRpcError(jvTakerPays))
        {
            return jvTakerPays;
        }

        jvRequest[jss::taker_pays] = jvTakerPays;

        if (isRpcError(jvTakerGets))
        {
            return jvTakerGets;
        }

        jvRequest[jss::taker_gets] = jvTakerGets;

        if (jvParams.size() >= 3)
        {
            jvRequest[jss::issuer] = jvParams[2u].asString();
        }

        if (jvParams.size() >= 4 && !jvParseLedger(jvRequest, jvParams[3u].asString()))
            return jvRequest;

        if (jvParams.size() >= 5)
        {
            try
            {
                int const iLimit = jvParams[4u].asInt();

                if (iLimit > 0)
                    jvRequest[jss::limit] = iLimit;
            }
            catch (std::exception const&)
            {
                return rpc::invalidFieldError(jss::limit);
            }
        }

        if (jvParams.size() >= 6)
        {
            try
            {
                int const bProof = jvParams[5u].asInt();
                if (bProof != 0)
                    jvRequest[jss::proof] = true;
            }
            catch (std::exception const&)
            {
                return rpc::invalidFieldError(jss::proof);
            }
        }

        if (jvParams.size() == 7)
            jvRequest[jss::marker] = jvParams[6u];

        return jvRequest;
    }

    // can_delete [<ledgerid>|<ledgerhash>|now|always|never]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseCanDelete(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        if (jvParams.size() == 0u)
            return jvRequest;

        std::string const input = jvParams[0u].asString();
        if (input.find_first_not_of("0123456789") == std::string::npos)
        {
            jvRequest["can_delete"] = jvParams[0u].asUInt();
        }
        else
        {
            jvRequest["can_delete"] = input;
        }

        return jvRequest;
    }

    // connect <ip[:port]> [port]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseConnect(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);
        std::string ip = jvParams[0u].asString();
        if (jvParams.size() == 2)
        {
            jvRequest[jss::ip] = ip;
            jvRequest[jss::port] = jvParams[1u].asUInt();
            return jvRequest;
        }

        // handle case where there is one argument of the form ip:port
        if (std::count(ip.begin(), ip.end(), ':') == 1)
        {
            std::size_t const colon = ip.find_last_of(':');
            jvRequest[jss::ip] = std::string{ip, 0, colon};
            jvRequest[jss::port] = json::Value{std::string{ip, colon + 1}}.asUInt();
            return jvRequest;
        }

        // default case, no port
        jvRequest[jss::ip] = ip;
        return jvRequest;
    }

    // deposit_authorized <source_account> <destination_account>
    // [<ledger> [<credentials>, ...]]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseDepositAuthorized(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);
        jvRequest[jss::source_account] = jvParams[0u].asString();
        jvRequest[jss::destination_account] = jvParams[1u].asString();

        if (jvParams.size() >= 3)
            jvParseLedger(jvRequest, jvParams[2u].asString());

        // 8 credentials max
        if ((jvParams.size() >= 4) && (jvParams.size() <= 11))
        {
            jvRequest[jss::credentials] = json::Value(json::ValueType::Array);
            for (uint32_t i = 3; i < jvParams.size(); ++i)
                jvRequest[jss::credentials].append(jvParams[i].asString());
        }

        return jvRequest;
    }

    // Return an error for attempting to subscribe/unsubscribe via RPC.
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseEvented(json::Value const& jvParams)
    {
        return rpcError(RpcNoEvents);
    }

    // feature [<feature>] [accept|reject]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseFeature(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        if (jvParams.size() > 0)
            jvRequest[jss::feature] = jvParams[0u].asString();

        if (jvParams.size() > 1)
        {
            auto const action = jvParams[1u].asString();

            // This may look reversed, but it's intentional: jss::vetoed
            // determines whether an amendment is vetoed - so "reject" means
            // that jss::vetoed is true.
            if (boost::iequals(action, "reject"))
            {
                jvRequest[jss::vetoed] = json::Value(true);
            }
            else if (boost::iequals(action, "accept"))
            {
                jvRequest[jss::vetoed] = json::Value(false);
            }
            else
            {
                return rpcError(RpcInvalidParams);
            }
        }

        return jvRequest;
    }

    // get_counts [<min_count>]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseGetCounts(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        if (jvParams.size() != 0u)
            jvRequest[jss::min_count] = jvParams[0u].asUInt();

        return jvRequest;
    }

    // sign_for <account> <secret> <json> offline
    // sign_for <account> <secret> <json>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseSignFor(json::Value const& jvParams)
    {
        bool const bOffline = 4 == jvParams.size() && jvParams[3u].asString() == "offline";

        if (3 == jvParams.size() || bOffline)
        {
            json::Value txJSON;
            json::Reader reader;
            if (reader.parse(jvParams[2u].asString(), txJSON))
            {
                // sign_for txJSON.
                json::Value jvRequest{json::ValueType::Object};

                jvRequest[jss::account] = jvParams[0u].asString();
                jvRequest[jss::secret] = jvParams[1u].asString();
                jvRequest[jss::tx_json] = txJSON;

                if (bOffline)
                    jvRequest[jss::offline] = true;

                return jvRequest;
            }
        }
        return rpcError(RpcInvalidParams);
    }

    /**
     * Parses the `json <command> <json>` form. The second argument is parsed
     * as the request and the first becomes its `method`. The text of the
     * argument is not logged.
     *
     * @param jvParams The command name and the JSON text.
     * @return The request, or `invalidParams` when the text does not parse
     *         to an object or to `null`.
     */
    json::Value
    parseJson(json::Value const& jvParams)
    {
        json::Reader reader;
        json::Value jvRequest;

        JLOG(j_.trace()) << "RPC method: " << jvParams[0u];

        if (reader.parse(jvParams[1u].asString(), jvRequest))
        {
            if (!jvRequest.isObjectOrNull())
                return rpcError(RpcInvalidParams);

            jvRequest[jss::method] = jvParams[0u];

            return jvRequest;
        }

        return rpcError(RpcInvalidParams);
    }

    /**
     * Reports whether @p jv is a request this client accepts as JSON-RPC 2.0:
     * an object whose `jsonrpc` is rpc::kJsonRpcVersion and `ripplerpc` is
     * rpc::kRippleRpcVersion2, carrying an `id` and a `method`, with `params`
     * absent, null, an array or an object; or a non-empty array of such
     * objects. An object that names an `api_version` at its top level and a
     * different one in a `params` object is not accepted.
     *
     * @param jv The parsed argument.
     * @return True when the shape is accepted.
     */
    bool
    isValidJson2(json::Value const& jv)
    {
        if (jv.isArray())
        {
            if (jv.size() == 0)
                return false;
            // json::Value is not a std::ranges range, so the iterator form is used.
            // NOLINTNEXTLINE(modernize-use-ranges)
            return std::all_of(
                jv.begin(), jv.end(), [this](auto const& j) { return isValidJson2(j); });
        }
        if (jv.isObject())
        {
            if (jv.isMember(jss::jsonrpc) && jv[jss::jsonrpc] == rpc::kJsonRpcVersion &&
                jv.isMember(jss::ripplerpc) && jv[jss::ripplerpc] == rpc::kRippleRpcVersion2 &&
                jv.isMember(jss::id) && jv.isMember(jss::method))
            {
                // The const `operator[]` gives null for an absent member.
                auto const& params = jv[jss::params];
                if (jv.isMember(jss::api_version) && params.isObject() &&
                    params.isMember(jss::api_version) &&
                    params[jss::api_version] != jv[jss::api_version])
                {
                    return false;
                }
                return !jv.isMember(jss::params) ||
                    (jv[jss::params].isNull() || jv[jss::params].isArray() ||
                     jv[jss::params].isObject());
            }
        }
        return false;
    }

    /**
     * Parses the argument of the `json2` command: one JSON-RPC 2.0 request,
     * or an array of them.
     *
     * A request that the client builds has the members of `params`, and the
     * `jsonrpc`, `ripplerpc`, `id` and `method` of the request in the
     * argument. It also has the `api_version` that the request names at its
     * top level.
     *
     * @param jvParams The arguments of the command. The first is the JSON
     *        text.
     * @return The request, or an array of requests, or the `invalidParams`
     *         error for a text that isValidJson2() does not accept.
     */
    json::Value
    parseJson2(json::Value const& jvParams)
    {
        json::Reader reader;
        json::Value jv;
        bool const validParse = reader.parse(jvParams[0u].asString(), jv);
        if (validParse && isValidJson2(jv))
        {
            if (jv.isObject())
            {
                json::Value jv1{json::ValueType::Object};
                if (jv.isMember(jss::params))
                {
                    auto const& params = jv[jss::params];
                    for (auto i = params.begin(); i != params.end(); ++i)
                        jv1[i.key().asString()] = *i;
                }
                jv1[jss::jsonrpc] = jv[jss::jsonrpc];
                jv1[jss::ripplerpc] = jv[jss::ripplerpc];
                jv1[jss::id] = jv[jss::id];
                jv1[jss::method] = jv[jss::method];
                if (jv.isMember(jss::api_version))
                    jv1[jss::api_version] = jv[jss::api_version];
                return jv1;
            }
            // else jv.isArray()
            json::Value jv1{json::ValueType::Array};
            for (json::UInt j = 0; j < jv.size(); ++j)
            {
                if (jv[j].isMember(jss::params))
                {
                    auto const& params = jv[j][jss::params];
                    for (auto i = params.begin(); i != params.end(); ++i)
                        jv1[j][i.key().asString()] = *i;
                }
                jv1[j][jss::jsonrpc] = jv[j][jss::jsonrpc];
                jv1[j][jss::ripplerpc] = jv[j][jss::ripplerpc];
                jv1[j][jss::id] = jv[j][jss::id];
                jv1[j][jss::method] = jv[j][jss::method];
                if (jv[j].isMember(jss::api_version))
                    jv1[j][jss::api_version] = jv[j][jss::api_version];
            }
            return jv1;
        }
        auto jvError = rpcError(RpcInvalidParams);
        if (jv.isMember(jss::jsonrpc))
            jvError[jss::jsonrpc] = jv[jss::jsonrpc];
        if (jv.isMember(jss::ripplerpc))
            jvError[jss::ripplerpc] = jv[jss::ripplerpc];
        if (jv.isMember(jss::id))
            jvError[jss::id] = jv[jss::id];
        return jvError;
    }

    // ledger [id|index|current|closed|validated] [full|tx]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseLedger(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        if (jvParams.size() == 0u)
        {
            return jvRequest;
        }

        jvParseLedger(jvRequest, jvParams[0u].asString());

        if (2 == jvParams.size())
        {
            if (jvParams[1u].asString() == "full")
            {
                jvRequest[jss::full] = true;
            }
            else if (jvParams[1u].asString() == "tx")
            {
                jvRequest[jss::transactions] = true;
                jvRequest[jss::expand] = true;
            }
        }

        return jvRequest;
    }

    // ledger_header <id>|<index>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseLedgerId(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        std::string const strLedger = jvParams[0u].asString();

        if (strLedger.length() == 64)
        {
            jvRequest[jss::ledger_hash] = strLedger;
        }
        else
        {
            jvRequest[jss::ledger_index] = beast::lexicalCast<std::uint32_t>(strLedger);
        }

        return jvRequest;
    }

    // ledger_entry [id] [<index>]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseLedgerEntry(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        jvRequest[jss::index] = jvParams[0u].asString();

        if (jvParams.size() == 2 && !jvParseLedger(jvRequest, jvParams[1u].asString()))
            return rpcError(RpcLgrIdxMalformed);

        return jvRequest;
    }

    // log_level:                           Get log levels
    // log_level <severity>:                Set master log level to the
    // specified severity log_level <partition> <severity>:    Set specified
    // partition to specified severity
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseLogLevel(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        if (jvParams.size() == 1)
        {
            jvRequest[jss::severity] = jvParams[0u].asString();
        }
        else if (jvParams.size() == 2)
        {
            jvRequest[jss::partition] = jvParams[0u].asString();
            jvRequest[jss::severity] = jvParams[1u].asString();
        }

        return jvRequest;
    }

    // owner_info <account>
    // account_info <account> [<ledger>]
    // account_offers <account> [<ledger>]
    json::Value
    parseAccountItems(json::Value const& jvParams)
    {
        return parseAccountRaw1(jvParams);
    }

    json::Value
    parseAccountCurrencies(json::Value const& jvParams)
    {
        return parseAccountRaw1(jvParams);
    }

    // account_lines <account> <account>|"" [<ledger>]
    json::Value
    parseAccountLines(json::Value const& jvParams)
    {
        return parseAccountRaw2(jvParams, jss::peer);
    }

    // account_channels <account> <account>|"" [<ledger>]
    json::Value
    parseAccountChannels(json::Value const& jvParams)
    {
        return parseAccountRaw2(jvParams, jss::destination_account);
    }

    // channel_authorize: <private_key> [<key_type>] <channel_id> <drops>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseChannelAuthorize(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        unsigned int index = 0;

        if (jvParams.size() == 4)
        {
            jvRequest[jss::passphrase] = jvParams[index];
            index++;

            if (!keyTypeFromString(jvParams[index].asString()))
                return rpcError(RpcBadKeyType);
            jvRequest[jss::key_type] = jvParams[index];
            index++;
        }
        else
        {
            jvRequest[jss::secret] = jvParams[index];
            index++;
        }

        {
            // verify the channel id is a valid 256 bit number
            UInt256 channelId;
            if (!channelId.parseHex(jvParams[index].asString()))
                return rpcError(RpcChannelMalformed);
            jvRequest[jss::channel_id] = to_string(channelId);
            index++;
        }

        if (!jvParams[index].isString() || !toUInt64(jvParams[index].asString()))
            return rpcError(RpcChannelAmtMalformed);
        jvRequest[jss::amount] = jvParams[index];

        // If additional parameters are appended, be sure to increment index
        // here

        return jvRequest;
    }

    // channel_verify <public_key> <channel_id> <drops> <signature>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseChannelVerify(json::Value const& jvParams)
    {
        std::string const strPk = jvParams[0u].asString();

        if (!validPublicKey(strPk))
            return rpcError(RpcPublicMalformed);

        json::Value jvRequest(json::ValueType::Object);

        jvRequest[jss::public_key] = strPk;
        {
            // verify the channel id is a valid 256 bit number
            UInt256 channelId;
            if (!channelId.parseHex(jvParams[1u].asString()))
                return rpcError(RpcChannelMalformed);
        }
        jvRequest[jss::channel_id] = jvParams[1u].asString();

        if (!jvParams[2u].isString() || !toUInt64(jvParams[2u].asString()))
            return rpcError(RpcChannelAmtMalformed);
        jvRequest[jss::amount] = jvParams[2u];

        jvRequest[jss::signature] = jvParams[3u].asString();

        return jvRequest;
    }

    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseAccountRaw2(json::Value const& jvParams, char const* const acc2Field)
    {
        std::array<char const* const, 2> accFields{{jss::account, acc2Field}};
        auto const nParams = jvParams.size();
        json::Value jvRequest(json::ValueType::Object);
        for (auto i = 0; i < nParams; ++i)
        {
            // This was non-const. see comment below
            std::string const strParam = jvParams[i].asString();

            if (i == 1 && strParam.empty())
                continue;

            // Parameters 0 and 1 are accounts
            if (i < 2)
            {
                if (parseBase58<AccountID>(strParam))
                {
                    // TODO: this was std::move'd before but it does not work in practice.
                    // We would need a Value(std::string&&) for it to work.
                    // See https://github.com/XRPLF/rippled/issues/6677
                    jvRequest[accFields[i]] = strParam;
                }
                else
                {
                    return rpcError(RpcActMalformed);
                }
            }
            else
            {
                if (jvParseLedger(jvRequest, strParam))
                    return jvRequest;
                return rpcError(RpcLgrIdxMalformed);
            }
        }

        return jvRequest;
    }

    // TODO: Get index from an alternate syntax: rXYZ:<index>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseAccountRaw1(json::Value const& jvParams)
    {
        std::string const strIdent = jvParams[0u].asString();
        unsigned int const iCursor = jvParams.size();

        if (!parseBase58<AccountID>(strIdent))
            return rpcError(RpcActMalformed);

        // Get info on account.
        json::Value jvRequest(json::ValueType::Object);

        jvRequest[jss::account] = strIdent;

        if (iCursor == 2 && !jvParseLedger(jvRequest, jvParams[1u].asString()))
            return rpcError(RpcLgrIdxMalformed);

        return jvRequest;
    }

    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseVault(json::Value const& jvParams)
    {
        std::string const strVaultID = jvParams[0u].asString();
        UInt256 id = beast::kZero;
        if (!id.parseHex(strVaultID))
            return rpcError(RpcInvalidParams);

        json::Value jvRequest(json::ValueType::Object);
        jvRequest[jss::vault_id] = strVaultID;

        if (jvParams.size() > 1)
            jvParseLedger(jvRequest, jvParams[1u].asString());

        return jvRequest;
    }

    // peer_reservations_add <public_key> [<name>]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parsePeerReservationsAdd(json::Value const& jvParams)
    {
        json::Value jvRequest;
        jvRequest[jss::public_key] = jvParams[0u].asString();
        if (jvParams.size() > 1)
        {
            jvRequest[jss::description] = jvParams[1u].asString();
        }
        return jvRequest;
    }

    // peer_reservations_del <public_key>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parsePeerReservationsDel(json::Value const& jvParams)
    {
        json::Value jvRequest;
        jvRequest[jss::public_key] = jvParams[0u].asString();
        return jvRequest;
    }

    /**
     * Parses the `ripple_path_find <json> [<ledger>]` form. The first
     * argument is parsed as the request. The optional second argument names
     * the ledger.
     *
     * @param jvParams The JSON text and, optionally, the ledger.
     * @return The request, or `invalidParams` when the text does not parse.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseRipplePathFind(json::Value const& jvParams)
    {
        json::Reader reader;
        json::Value jvRequest{json::ValueType::Object};
        bool const bLedger = 2 == jvParams.size();

        if (reader.parse(jvParams[0u].asString(), jvRequest))
        {
            if (bLedger)
            {
                jvParseLedger(jvRequest, jvParams[1u].asString());
            }

            return jvRequest;
        }

        return rpcError(RpcInvalidParams);
    }

    // simulate any transaction on the network
    //
    // simulate <tx_blob> [binary]
    // simulate <tx_json> [binary]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseSimulate(json::Value const& jvParams)
    {
        json::Value txJSON;
        json::Reader reader;
        json::Value jvRequest{json::ValueType::Object};

        if (reader.parse(jvParams[0u].asString(), txJSON))
        {
            jvRequest[jss::tx_json] = txJSON;
        }
        else
        {
            jvRequest[jss::tx_blob] = jvParams[0u].asString();
        }

        if (jvParams.size() == 2)
        {
            if (!jvParams[1u].isString() || jvParams[1u].asString() != "binary")
                return rpcError(RpcInvalidParams);
            jvRequest[jss::binary] = true;
        }

        return jvRequest;
    }

    // sign/submit any transaction to the network
    //
    // sign <private_key> <json> offline
    // submit <private_key> <json>
    // submit <tx_blob>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseSignSubmit(json::Value const& jvParams)
    {
        json::Value txJSON;
        json::Reader reader;
        bool const bOffline = jvParams.size() >= 3 && jvParams[2u].asString() == "offline";
        std::optional<std::string> const field = [&jvParams,
                                                  bOffline] -> std::optional<std::string> {
            if (jvParams.size() < 3)
                return std::nullopt;
            if (jvParams.size() < 4 && bOffline)
                return std::nullopt;
            json::UInt const index = bOffline ? 3u : 2u;
            return jvParams[index].asString();
        }();

        if (1 == jvParams.size())
        {
            // Submitting tx_blob

            json::Value jvRequest{json::ValueType::Object};

            jvRequest[jss::tx_blob] = jvParams[0u].asString();

            return jvRequest;
        }
        if ((jvParams.size() >= 2 || bOffline) && reader.parse(jvParams[1u].asString(), txJSON))
        {
            // Signing or submitting tx_json.
            json::Value jvRequest{json::ValueType::Object};

            jvRequest[jss::secret] = jvParams[0u].asString();
            jvRequest[jss::tx_json] = txJSON;

            if (bOffline)
                jvRequest[jss::offline] = true;

            if (field)
                jvRequest[jss::signature_target] = *field;

            return jvRequest;
        }

        return rpcError(RpcInvalidParams);
    }

    // submit any multisigned transaction to the network
    //
    // submit_multisigned <json>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseSubmitMultiSigned(json::Value const& jvParams)
    {
        if (1 == jvParams.size())
        {
            json::Value txJSON;
            json::Reader reader;
            if (reader.parse(jvParams[0u].asString(), txJSON))
            {
                json::Value jvRequest{json::ValueType::Object};
                jvRequest[jss::tx_json] = txJSON;
                return jvRequest;
            }
        }

        return rpcError(RpcInvalidParams);
    }

    // transaction_entry <tx_hash> <ledger_hash/ledger_index>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseTransactionEntry(json::Value const& jvParams)
    {
        // Parameter count should have already been verified.
        XRPL_ASSERT(
            jvParams.size() == 2, "xrpl::RPCParser::parseTransactionEntry : valid parameter count");

        std::string const txHash = jvParams[0u].asString();
        if (txHash.length() != 64)
            return rpcError(RpcInvalidParams);

        json::Value jvRequest{json::ValueType::Object};
        jvRequest[jss::tx_hash] = txHash;

        jvParseLedger(jvRequest, jvParams[1u].asString());

        // jvParseLedger inserts a "ledger_index" of 0 if it doesn't
        // find a match.
        if (jvRequest.isMember(jss::ledger_index) && jvRequest[jss::ledger_index] == 0)
            return rpcError(RpcInvalidParams);

        return jvRequest;
    }

    // tx <transaction_id>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseTx(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        if (jvParams.size() == 2 || jvParams.size() == 4)
        {
            if (jvParams[1u].asString() == jss::binary)
                jvRequest[jss::binary] = true;
        }

        if (jvParams.size() >= 3)
        {
            auto const offset = jvParams.size() == 3 ? 0 : 1;

            jvRequest[jss::min_ledger] = jvParams[1u + offset].asString();
            jvRequest[jss::max_ledger] = jvParams[2u + offset].asString();
        }

        if (jvParams[0u].asString().length() == 16)
        {
            jvRequest[jss::ctid] = jvParams[0u].asString();
        }
        else
        {
            jvRequest[jss::transaction] = jvParams[0u].asString();
        }

        return jvRequest;
    }

    // tx_history <index>
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseTxHistory(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        jvRequest[jss::start] = jvParams[0u].asUInt();

        return jvRequest;
    }

    // validation_create [<pass_phrase>|<seed>|<seed_key>]
    //
    // NOTE: It is poor security to specify secret information on the command
    // line.  This information might be saved in the command shell history file
    // (e.g. .bash_history) and it may be leaked via the process status command
    // (i.e. ps).
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseValidationCreate(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        if (jvParams.size() != 0u)
            jvRequest[jss::secret] = jvParams[0u].asString();

        return jvRequest;
    }

    // wallet_propose [<passphrase>]
    // <passphrase> is only for testing. Master seeds should only be generated
    // randomly.
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseWalletPropose(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        if (jvParams.size() != 0u)
            jvRequest[jss::passphrase] = jvParams[0u].asString();

        return jvRequest;
    }

    // parse gateway balances
    // gateway_balances [<ledger>] <issuer_account> [ <hotwallet> [ <hotwallet>
    // ]]

    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseGatewayBalances(json::Value const& jvParams)
    {
        unsigned int index = 0;
        unsigned int const size = jvParams.size();

        json::Value jvRequest{json::ValueType::Object};

        std::string param = jvParams[index++].asString();
        if (param.empty())
            return rpc::makeParamError("Invalid first parameter");

        if (param[0] != 'r')
        {
            if (param.size() == 64)
            {
                jvRequest[jss::ledger_hash] = param;
            }
            else
            {
                jvRequest[jss::ledger_index] = param;
            }

            if (size <= index)
                return rpc::makeParamError("Invalid hotwallet");

            param = jvParams[index++].asString();
        }

        jvRequest[jss::account] = param;

        if (index < size)
        {
            json::Value& hotWallets = (jvRequest["hotwallet"] = json::ValueType::Array);
            while (index < size)
                hotWallets.append(jvParams[index++].asString());
        }

        return jvRequest;
    }

    // server_definitions [hash]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseServerDefinitions(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        if (jvParams.size() == 1)
        {
            jvRequest[jss::hash] = jvParams[0u].asString();
        }

        return jvRequest;
    }

    // server_info [counters]
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseServerInfo(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);
        if (jvParams.size() == 1 && jvParams[0u].asString() == "counters")
            jvRequest[jss::counters] = true;
        return jvRequest;
    }

    // An omitted minParams means the command takes no arguments; an omitted
    // maxParams means it takes any number. See Command.
    //
    // The commands. The order is free: parseCommand() searches kSortedCommands
    // below.
    static constexpr auto kCommandArray = std::to_array<Command>({
        // Request-response methods
        // - Returns an error, or the request.
        // - To modify the method, provide a new method in the request.
        {
            .name = rpc::method::kAccountCurrencies,
            .parse = Parse::of<&RPCParser::parseAccountCurrencies>(),
            .minParams = 1,
            .maxParams = 3,
        },
        {
            .name = rpc::method::kAccountInfo,
            .parse = Parse::of<&RPCParser::parseAccountItems>(),
            .minParams = 1,
            .maxParams = 3,
        },
        {
            .name = rpc::method::kAccountLines,
            .parse = Parse::of<&RPCParser::parseAccountLines>(),
            .minParams = 1,
            .maxParams = 5,
        },
        {
            .name = rpc::method::kAccountChannels,
            .parse = Parse::of<&RPCParser::parseAccountChannels>(),
            .minParams = 1,
            .maxParams = 3,
        },
        {
            .name = rpc::method::kAccountNfts,
            .parse = Parse::of<&RPCParser::parseAccountItems>(),
            .minParams = 1,
            .maxParams = 5,
        },
        {
            .name = rpc::method::kAccountObjects,
            .parse = Parse::of<&RPCParser::parseAccountItems>(),
            .minParams = 1,
            .maxParams = 5,
        },
        {
            .name = rpc::method::kAccountOffers,
            .parse = Parse::of<&RPCParser::parseAccountItems>(),
            .minParams = 1,
            .maxParams = 4,
        },
        {
            .name = rpc::method::kAccountTx,
            .parse = Parse::of<&RPCParser::parseAccountTransactions>(),
            .minParams = 1,
            .maxParams = 8,
        },
        {
            .name = rpc::method::kAmmInfo,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .minParams = 1,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kVaultInfo,
            .parse = Parse::of<&RPCParser::parseVault>(),
            .minParams = 1,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kBookChanges,
            .parse = Parse::of<&RPCParser::parseLedgerId>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kBookOffers,
            .parse = Parse::of<&RPCParser::parseBookOffers>(),
            .minParams = 2,
            .maxParams = 7,
        },
        {
            .name = rpc::method::kCanDelete,
            .parse = Parse::of<&RPCParser::parseCanDelete>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kChannelAuthorize,
            .parse = Parse::of<&RPCParser::parseChannelAuthorize>(),
            .minParams = 3,
            .maxParams = 4,
        },
        {
            .name = rpc::method::kChannelVerify,
            .parse = Parse::of<&RPCParser::parseChannelVerify>(),
            .minParams = 4,
            .maxParams = 4,
        },
        {
            .name = rpc::method::kConnect,
            .parse = Parse::of<&RPCParser::parseConnect>(),
            .minParams = 1,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kConsensusInfo,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kDepositAuthorized,
            .parse = Parse::of<&RPCParser::parseDepositAuthorized>(),
            .minParams = 2,
            .maxParams = 11,
        },
        {
            .name = rpc::method::kFeature,
            .parse = Parse::of<&RPCParser::parseFeature>(),
            .maxParams = 2,
        },
        {
            .name = rpc::method::kFetchInfo,
            .parse = Parse::of<&RPCParser::parseFetchInfo>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kGatewayBalances,
            .parse = Parse::of<&RPCParser::parseGatewayBalances>(),
            .minParams = 1,
        },
        {
            .name = rpc::method::kGetCounts,
            .parse = Parse::of<&RPCParser::parseGetCounts>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kJson,
            .parse = Parse::of<&RPCParser::parseJson>(),
            .minParams = 2,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kJson2,
            .parse = Parse::of<&RPCParser::parseJson2>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kLedger,
            .parse = Parse::of<&RPCParser::parseLedger>(),
            .maxParams = 2,
        },
        {
            .name = rpc::method::kLedgerAccept,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kLedgerClosed,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kLedgerCurrent,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kLedgerEntry,
            .parse = Parse::of<&RPCParser::parseLedgerEntry>(),
            .minParams = 1,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kLedgerHeader,
            .parse = Parse::of<&RPCParser::parseLedgerId>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kLedgerRequest,
            .parse = Parse::of<&RPCParser::parseLedgerId>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kLogLevel,
            .parse = Parse::of<&RPCParser::parseLogLevel>(),
            .maxParams = 2,
        },
        {
            .name = rpc::method::kLogrotate,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kManifest,
            .parse = Parse::of<&RPCParser::parseManifest>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kOwnerInfo,
            .parse = Parse::of<&RPCParser::parseAccountItems>(),
            .minParams = 1,
            .maxParams = 3,
        },
        {
            .name = rpc::method::kPeers,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kPing,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kPrint,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kRandom,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kPeerReservationsAdd,
            .parse = Parse::of<&RPCParser::parsePeerReservationsAdd>(),
            .minParams = 1,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kPeerReservationsDel,
            .parse = Parse::of<&RPCParser::parsePeerReservationsDel>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kPeerReservationsList,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kRipplePathFind,
            .parse = Parse::of<&RPCParser::parseRipplePathFind>(),
            .minParams = 1,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kServerDefinitions,
            .parse = Parse::of<&RPCParser::parseServerDefinitions>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kServerInfo,
            .parse = Parse::of<&RPCParser::parseServerInfo>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kServerState,
            .parse = Parse::of<&RPCParser::parseServerInfo>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kSign,
            .parse = Parse::of<&RPCParser::parseSignSubmit>(),
            .minParams = 2,
            .maxParams = 4,
        },
        {
            .name = rpc::method::kSignFor,
            .parse = Parse::of<&RPCParser::parseSignFor>(),
            .minParams = 3,
            .maxParams = 4,
        },
        {
            .name = rpc::method::kStop,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kSimulate,
            .parse = Parse::of<&RPCParser::parseSimulate>(),
            .minParams = 1,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kSubmit,
            .parse = Parse::of<&RPCParser::parseSignSubmit>(),
            .minParams = 1,
            .maxParams = 4,
        },
        {
            .name = rpc::method::kSubmitMultisigned,
            .parse = Parse::of<&RPCParser::parseSubmitMultiSigned>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kTransactionEntry,
            .parse = Parse::of<&RPCParser::parseTransactionEntry>(),
            .minParams = 2,
            .maxParams = 2,
        },
        {
            .name = rpc::method::kTx,
            .parse = Parse::of<&RPCParser::parseTx>(),
            .minParams = 1,
            .maxParams = 4,
        },
        {
            .name = rpc::method::kTxHistory,
            .parse = Parse::of<&RPCParser::parseTxHistory>(),
            .minParams = 1,
            .maxParams = 1,
        },
        {
            .name = rpc::method::kUnlList,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kValidationCreate,
            .parse = Parse::of<&RPCParser::parseValidationCreate>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kValidatorInfo,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kVersion,
            .parse = Parse::of<&RPCParser::parseAsIs>(),
            .maxParams = 0,
        },
        {
            .name = rpc::method::kWalletPropose,
            .parse = Parse::of<&RPCParser::parseWalletPropose>(),
            .maxParams = 1,
        },
        {
            .name = rpc::method::kInternal,
            .parse = Parse::of<&RPCParser::parseInternal>(),
            .minParams = 1,
        },

        // Event methods, rejected below, so the parameter range is unconstrained
        {
            .name = rpc::method::kPathFind,
            .parse = Parse::of<&RPCParser::parseEvented>(),
        },
        {
            .name = rpc::method::kSubscribe,
            .parse = Parse::of<&RPCParser::parseEvented>(),
        },
        {
            .name = rpc::method::kUnsubscribe,
            .parse = Parse::of<&RPCParser::parseEvented>(),
        },
    });

    // kCommandArray sorted by name, so a command can be found by binary search.
    static constexpr auto kSortedCommands = [] {
        auto commands = kCommandArray;
        std::ranges::sort(commands, {}, &Command::name);
        return commands;
    }();

    // parseCommand() relies on this being sorted to binary search it, and
    // kCommandNames below inherits the order.
    static_assert(
        std::ranges::is_sorted(kSortedCommands, {}, &Command::name),
        "xrpl::RPCParser : kSortedCommands must be sorted");

    // The command names, which are already distinct and sorted.
    static constexpr auto kCommandNames = [] {
        std::array<std::string_view, kSortedCommands.size()> names{};
        std::ranges::transform(kSortedCommands, names.begin(), &Command::name);
        return names;
    }();

public:
    /**
     * Names of every method the command line accepts.
     */
    static std::span<std::string_view const>
    methodNames()
    {
        return kCommandNames;
    }

    /**
     * Whether the command table is well formed.
     *
     * A name must select exactly one command, and must name a method the server
     * can dispatch, or the command line would accept a command it cannot
     * answer. RPCCall_test checks the second property, because it can see the
     * handler table. This checks the first, and the parameter range.
     *
     * The parser is not checked: Parse has no default constructor, so an entry
     * that omits it does not compile.
     *
     * This is a function the static_assert below the class calls, rather than
     * the assert itself, because the table names members of RPCParser, and that
     * is only a constant expression once RPCParser is complete.
     */
    static constexpr bool
    commandsValid()
    {
        for (std::size_t i = 0; i < kSortedCommands.size(); ++i)
        {
            auto const& command = kSortedCommands[i];
            if (command.name.empty() || command.minParams > command.maxParams)
                return false;
            if (i > 0 && kSortedCommands[i - 1].name == command.name)
                return false;
        }
        return true;
    }

    //--------------------------------------------------------------------------

    explicit RPCParser(unsigned apiVersion, beast::Journal j) : apiVersion_(apiVersion), j_(j)
    {
    }

    //--------------------------------------------------------------------------

    // Convert a rpc method and params to a request.
    // <-- { method: xyz, params: [... ] } or { error: ..., ... }
    json::Value
    parseCommand(std::string_view strMethod, json::Value const& jvParams, bool allowAnyCommand)
    {
        JLOG(j_.trace()) << "Method: '" << strMethod << "'";

        auto const found = std::ranges::lower_bound(kSortedCommands, strMethod, {}, &Command::name);

        if (found == kSortedCommands.end() || found->name != strMethod)
        {
            // The command could not be found
            if (!allowAnyCommand)
                return rpcError(RpcUnknownCommand);

            return parseAsIs(jvParams);
        }

        auto const count = jvParams.size();
        if (count < found->minParams || count > found->maxParams)
        {
            JLOG(j_.debug()) << "Wrong number of parameters for " << found->name
                             << " minimum=" << found->minParams << " maximum=" << found->maxParams
                             << " actual=" << count;

            return rpcError(RpcBadSyntax);
        }

        return found->parse(*this, jvParams);
    }
};

namespace {

// Out of line because RPCParser is incomplete where Parse is declared.
json::Value
Parse::operator()(RPCParser& parser, json::Value const& jvParams) const
{
    return (parser.*fn_)(jvParams);
}

}  // namespace

// See the comment on commandsValid() for why this is out here.
static_assert(
    RPCParser::commandsValid(),
    "xrpl::RPCParser : every command needs a unique name and a valid parameter "
    "count range");

//------------------------------------------------------------------------------

//
// JSON-RPC protocol.  Bitcoin speaks version 1.0 for maximum compatibility,
// but uses JSON-RPC 1.1/2.0 standards for parts of the 1.0 standard that were
// unspecified (HTTP errors and contents of 'error').
//
// 1.0 spec: http://json-rpc.org/wiki/specification
// 1.2 spec: http://groups.google.com/group/json-rpc/web/json-rpc-over-http
//

namespace {

/**
 * Builds the body of a JSON-RPC request.
 *
 * @param strMethod The method to call.
 * @param params The parameters of the call.
 * @param id The id of the request.
 * @param policy Selects which secrets of @p params the body reveals.
 * @param apiVersion The API version that the body names at its top level, if
 *        any.
 * @return The serialized request, with a line end.
 */
std::string
jsonrpcRequest(
    std::string const& strMethod,
    json::Value const& params,
    json::Value const& id,
    json::SecretPolicy policy,
    std::optional<unsigned> apiVersion)
{
    json::Value request;
    request[jss::method] = strMethod;
    request[jss::params] = params;
    request[jss::id] = id;
    if (apiVersion)
        request[jss::api_version] = *apiVersion;
    return std::format("{}\n", to_string(request, policy));
}

/**
 * Gives the origin Request to each secret of each request that a reply
 * echoes.
 *
 * A server returns the request in a member `request` of an error. The member
 * is searched for by name at every depth, so each entry of a batch reply is
 * covered.
 *
 * @param value The parsed reply, or a part of it.
 */
void
markEchoedRequests(json::Value& value)
{
    if (!value.isObject() && !value.isArray())
        return;

    for (auto it = value.begin(); it != value.end(); ++it)
    {
        if (std::string_view{it.memberName()} == jss::request.cStr())
        {
            json::markSecretMembers(*it, json::SecretOrigin::Request);
        }
        else
        {
            markEchoedRequests(*it);
        }
    }
}

// Special local exception type thrown when request can't be parsed.
class RequestNotParsable : public std::runtime_error
{
    using std::runtime_error::runtime_error;  // Inherit constructors
};
};  // namespace

struct RPCCallImp
{
    explicit RPCCallImp() = default;

    // VFALCO NOTE Is this a to-do comment or a doc comment?
    // Place the async result somewhere useful.
    static void
    callRPCHandler(json::Value* jvOutput, json::Value const& jvInput)
    {
        (*jvOutput) = jvInput;
    }

    /**
     * Parses the reply of the server and gives it to the callback.
     *
     * The reply is logged at debug: a parsed reply masked, a plain-text
     * rejection capped, and a body that does not parse by its size. In a
     * parsed reply, a secret inside an echoed `request` gets the origin
     * Request, and each other secret gets the origin Reply.
     *
     * @param callbackFuncP Receives the parsed reply. Empty when the reply is
     *        not needed.
     * @param ecResult The outcome of the HTTP request.
     * @param iStatus The HTTP status of the reply.
     * @param strData The body of the reply.
     * @param j The journal the reply is logged to.
     * @return false, because the request is complete.
     */
    static bool
    onResponse(
        std::function<void(json::Value const& jvInput)> callbackFuncP,
        boost::system::error_code const& ecResult,
        int iStatus,
        std::string const& strData,
        beast::Journal j)
    {
        if (callbackFuncP)
        {
            // Only care about the result, if we care to deliver it
            // callbackFuncP.

            // Receive reply
            if (strData.empty())
            {
                Throw<std::runtime_error>(
                    "no response from server. Please "
                    "ensure that the xrpld server is running in another "
                    "process.");
            }

            // A reply with the HTTP status 400 and a body that is not JSON is a plain-text
            // rejection of the server. It is logged as it is, capped. JSON text can start with
            // white space, so the first other character decides.
            auto const first = strData.find_first_not_of(" \t\r\n");
            bool const isJson =
                first != std::string::npos && (strData[first] == '{' || strData[first] == '[');
            if (iStatus == 400 && !isJson)
            {
                JLOG(j.debug()) << "RPC reply: " << Logs::capped(strData);
                Throw<RequestNotParsable>(strData);
            }
            json::Reader reader;
            json::Value jvReply;
            if (!reader.parse(strData, jvReply))
            {
                // A body that does not parse has no field to mask, so the log has its size.
                JLOG(j.debug()) << "RPC reply: unparsable, " << strData.size() << " bytes";
                Throw<std::runtime_error>("couldn't parse reply from server");
            }
            // A parsed reply has no marks, so each secret in it is marked by name. A mark by name
            // also masks a public `master_key` and the `username` of `ping`.
            json::markSecretMembers(jvReply, json::SecretOrigin::Reply);
            // A secret inside an echoed request is a secret of the request, also when the
            // server did not mask it.
            markEchoedRequests(jvReply);
            JLOG(j.debug()) << "RPC reply: " << jvReply;

            if (!jvReply)
                Throw<std::runtime_error>("expected reply to have result, error and id properties");

            json::Value jvResult(json::ValueType::Object);

            jvResult["result"] = jvReply;

            callbackFuncP(jvResult);
        }

        return false;
    }

    /**
     * Writes the HTTP request into a buffer.
     *
     * @param body The body of the request.
     * @param headers Extra HTTP headers to send.
     * @param strPath The path of the request.
     * @param sb Receives the request.
     * @param strHost The host name for the `Host` header.
     * @param j The journal the path is logged to.
     */
    static void
    onRequest(
        std::string const& body,
        std::unordered_map<std::string, std::string> const& headers,
        std::string const& strPath,
        boost::asio::streambuf& sb,
        std::string const& strHost,
        beast::Journal j)
    {
        JLOG(j.debug()) << "requestRPC: strPath='" << strPath << "'";

        std::ostream osRequest(&sb);
        osRequest << createHTTPPost(strHost, strPath, body, headers);
    }
};

//------------------------------------------------------------------------------

std::span<std::string_view const>
commandLineMethodNames()
{
    return RPCParser::methodNames();
}

json::Value
rpcCmdToJson(
    std::vector<std::string> const& args,
    json::Value& retParams,
    unsigned int apiVersion,
    beast::Journal j)
{
    json::Value jvRequest(json::ValueType::Object);

    RPCParser rpParser(apiVersion, j);
    json::Value jvRpcParams(json::ValueType::Array);

    for (int i = 1; i != args.size(); i++)
        jvRpcParams.append(args[i]);

    retParams = json::Value(json::ValueType::Object);

    retParams[jss::method] = args[0];
    retParams[jss::params] = jvRpcParams;

    jvRequest = rpParser.parseCommand(args[0], jvRpcParams, true);

    auto const insertApiVersion = [apiVersion](json::Value& jr) {
        if (jr.isObject() && !jr.isMember(jss::error) && !jr.isMember(jss::api_version))
        {
            jr[jss::api_version] = apiVersion;
        }
    };

    if (jvRequest.isObject())
    {
        insertApiVersion(jvRequest);
    }
    else if (jvRequest.isArray())
    {
        // NOLINTNEXTLINE(modernize-use-ranges)
        std::for_each(jvRequest.begin(), jvRequest.end(), insertApiVersion);
    }

    json::markSecretMembers(jvRequest, json::SecretOrigin::Request);
    JLOG(j.trace()) << "RPC Request: " << jvRequest << std::endl;
    return jvRequest;
}

namespace {

/**
 * Collects the text of each secret of a request that is a string.
 *
 * @param value The request, or a part of it, with its secrets marked.
 * @return The text of each such secret, at every depth.
 */
[[nodiscard]] std::vector<std::string>
collectSecrets(json::Value const& value)
{
    if (value.isSecret())
    {
        if (value.isString())
            return {value.asString()};
        return {};
    }

    std::vector<std::string> secrets;
    if (value.isObject() || value.isArray())
    {
        for (auto const& child : value)
            std::ranges::move(collectSecrets(child), std::back_inserter(secrets));
    }
    return secrets;
}

/**
 * Masks each secret in the echo of a command line invocation.
 *
 * The echo has the arguments by position, so an argument has no field name.
 * An argument that is equal to a secret of the request that the client built
 * becomes the secret mask. An argument that is the JSON text of an object or
 * an array, and that has a secret field, becomes that text on one line with
 * each secret field masked.
 *
 * @param invocation The `method` and the `params` of the command line.
 * @param request The request that the client built, with its secrets marked.
 * @return The invocation with each such argument replaced.
 */
json::Value
maskedInvocation(json::Value invocation, json::Value const& request)
{
    auto const secrets = collectSecrets(request);

    for (auto& argument : invocation[jss::params])
    {
        auto const text = argument.asString();
        if (std::ranges::contains(secrets, text))
        {
            argument = std::string{json::kSecretMask};
            continue;
        }

        json::Value parsed;
        if (!json::Reader{}.parse(text, parsed) || (!parsed.isObject() && !parsed.isArray()))
            continue;
        json::markSecretMembers(parsed, json::SecretOrigin::Request);
        auto const masked = to_string(parsed);
        if (masked != to_string(parsed, json::SecretPolicy::RevealAll))
            argument = masked;
    }
    return invocation;
}

/**
 * Posts a JSON-RPC body to a server and gives the reply to a callback.
 *
 * @param ioContext The context that runs the request.
 * @param strIp The address of the server.
 * @param iPort The port of the server.
 * @param strUsername The user name of the HTTP basic authentication.
 * @param strPassword The password of the HTTP basic authentication.
 * @param strPath The path of the request.
 * @param body The body of the request.
 * @param bSSL Whether the connection is secure.
 * @param quiet Whether the connection is not logged.
 * @param logs The log manager.
 * @param callbackFuncP Receives the parsed reply. Empty when the reply is not
 *        needed.
 * @param headers Extra HTTP headers to send.
 */
void
postBody(
    boost::asio::io_context& ioContext,
    std::string const& strIp,
    std::uint16_t const iPort,
    std::string const& strUsername,
    std::string const& strPassword,
    std::string const& strPath,
    std::string const& body,
    bool const bSSL,
    bool const quiet,
    Logs& logs,
    std::function<void(json::Value const& jvInput)> callbackFuncP,
    std::unordered_map<std::string, std::string> headers)
{
    auto const j = logs.journal("HTTPClient");

    // Connect to localhost
    if (!quiet)
    {
        JLOG(j.info()) << (bSSL ? "Securely connecting to " : "Connecting to ") << strIp << ":"
                       << iPort << std::endl;
    }

    // HTTP basic authentication
    headers["Authorization"] =
        std::string("Basic ") + base64Encode(strUsername + ":" + strPassword);

    // Send request

    // Number of bytes to try to receive if no
    // Content-Length header received
    constexpr auto kRpcReplyMaxBytes = megabytes(256);

    using namespace std::chrono_literals;
    static constexpr auto kRpcWebhookTimeout = 30s;

    HTTPClient::request(
        bSSL,
        ioContext,
        strIp,
        iPort,
        [body, headers, strPath, j](boost::asio::streambuf& sb, std::string const& strHost) {
            RPCCallImp::onRequest(body, headers, strPath, sb, strHost, j);
        },
        kRpcReplyMaxBytes,
        kRpcWebhookTimeout,
        [callbackFuncP, j](
            boost::system::error_code const& ecResult, int iStatus, std::string const& strData) {
            return RPCCallImp::onResponse(callbackFuncP, ecResult, iStatus, strData, j);
        },
        j);
}

/**
 * Returns whether a `json2` batch goes out as an array, which is the batch of
 * JSON-RPC 2.0 and the only batch of rpc::kApiMinimumSpecVersion and above.
 *
 * @param requests The requests that the client built, an array with one
 *        element or more.
 * @return True when each request names an API version of
 *         rpc::kApiMinimumSpecVersion or above.
 */
[[nodiscard]] bool
goesOutAsArray(json::Value const& requests)
{
    return std::ranges::all_of(requests, [](json::Value const& request) {
        return request.isObject() && rpc::namesSpecVersion(request[jss::api_version]);
    });
}

/**
 * Builds the entry of an array body from one request of a `json2` batch.
 *
 * @param request The request that the client built: the parameter object,
 *        which also has the `jsonrpc`, `ripplerpc`, `id`, `method` and
 *        `api_version` of the request.
 * @return An object with those five members at its top level and each other
 *         member in `params`.
 */
[[nodiscard]] json::Value
arrayEntry(json::Value request)
{
    json::Value entry{json::ValueType::Object};
    for (auto const& name : {jss::jsonrpc, jss::ripplerpc, jss::id, jss::method, jss::api_version})
    {
        if (request.isMember(name))
            entry[name] = request.removeMember(name);
    }
    entry[jss::params] = std::move(request);
    return entry;
}

}  // namespace

//------------------------------------------------------------------------------

std::pair<int, json::Value>
rpcClient(
    std::vector<std::string> const& args,
    Config const& config,
    Logs& logs,
    unsigned int apiVersion,
    std::unordered_map<std::string, std::string> const& headers)
{
    static_assert(RpcBadSyntax == 1 && RpcSuccess == 0, "Expect specific rpc enum values.");
    if (args.empty())
        return {RpcBadSyntax, {}};  // rpcBAD_SYNTAX = print usage

    int nRet = RpcSuccess;
    json::Value jvOutput;
    json::Value jvRequest(json::ValueType::Object);

    try
    {
        json::Value jvRpc = json::Value(json::ValueType::Object);
        jvRequest = rpcCmdToJson(args, jvRpc, apiVersion, logs.journal("RPCParser"));

        if (jvRequest.isMember(jss::error))
        {
            // The parser refused the command line, so no request names the arguments that
            // are secrets. Each argument is masked.
            for (auto& argument : jvRpc[jss::params])
                argument = std::string{json::kSecretMask};

            jvOutput = jvRequest;
            jvOutput["rpc"] = jvRpc;
        }
        else
        {
            xrpl::ServerHandler::Setup setup;
            try
            {
                beast::LogStream rpcCallLog{logs.journal("HTTPClient").warn()};
                setup = setupServerHandler(config, rpcCallLog);
            }
            catch (std::exception const&)  // NOLINT(bugprone-empty-catch)
            {
                // ignore any exceptions, so the command
                // line client works without a config file
            }

            if (config.rpcIp)
            {
                setup.client.ip = config.rpcIp->address().to_string();
                setup.client.port = config.rpcIp->port();
            }

            // A `json2` batch is an array, so each request in it gets the credentials.
            auto const withCredentials = [&client = setup.client](json::Value request) {
                if (!client.adminUser.empty())
                    request[jss::admin_user] = client.adminUser;
                if (!client.adminPassword.empty())
                    request[jss::admin_password] = client.adminPassword;
                return request;
            };
            if (jvRequest.isArray())
            {
                for (auto& request : jvRequest)
                    request = withCredentials(std::move(request));
            }
            else
            {
                jvRequest = withCredentials(std::move(jvRequest));
            }

            // The credentials of the config are marked as the rest of the request is.
            json::markSecretMembers(jvRequest, json::SecretOrigin::Request);

            // The server must receive the secrets of the request, so the body reveals them.
            std::string body;
            if (jvRequest.isArray() && goesOutAsArray(jvRequest))
            {
                json::Value entries{json::ValueType::Array};
                for (auto const& request : jvRequest)
                    entries.append(arrayEntry(request));
                body = std::format("{}\n", to_string(entries, json::SecretPolicy::RevealAll));
            }
            else
            {
                // A lone request names a version of rpc::kApiMinimumSpecVersion or above at the
                // top level of the body, and not in `params`. Each request of a
                // `method: "batch"` body is an element of `params`.
                json::Value jvParams(json::ValueType::Array);
                std::optional<unsigned> topLevelVersion;
                if (jvRequest.isObject())
                {
                    json::Value& sent = jvParams.append(jvRequest);
                    // The const `operator[]` gives null for an absent member.
                    if (rpc::namesSpecVersion(std::as_const(sent)[jss::api_version]))
                        topLevelVersion = sent.removeMember(jss::api_version).asUInt();
                }
                else
                {
                    for (auto const& request : jvRequest)
                        jvParams.append(request);
                }

                // Allow parser to rewrite method.
                auto const method = [&] -> std::string {
                    if (jvRequest.isMember(jss::method))
                        return jvRequest[jss::method].asString();
                    return jvRequest.isArray() ? "batch" : args[0];
                }();
                body = jsonrpcRequest(
                    method,
                    jvParams,
                    json::Value(1),
                    json::SecretPolicy::RevealAll,
                    topLevelVersion);
            }

            {
                boost::asio::io_context isService;
                postBody(
                    isService,
                    setup.client.ip,
                    setup.client.port,
                    setup.client.user,
                    setup.client.password,
                    "",
                    body,
                    static_cast<int>(setup.client.secure) != 0,  // Use SSL
                    config.quiet(),
                    logs,
                    [&jvOutput](json::Value const& jvInput) {
                        RPCCallImp::callRPCHandler(&jvOutput, jvInput);
                    },
                    headers);
                isService.run();  // This blocks until there are no more
                                  // outstanding async calls.
            }
            if (jvOutput.isMember("result"))
            {
                // Had a successful JSON-RPC 2.0 call.
                jvOutput = jvOutput["result"];

                // jvOutput may report a server side error.
                // It should report "status".
            }
            else
            {
                // Transport error.
                json::Value const jvRpcError = jvOutput;

                jvOutput = rpcError(RpcJsonRpc);
                jvOutput["result"] = jvRpcError;
            }

            // If had an error, supply invocation in result.
            if (jvOutput.isMember(jss::error))
            {
                // `rpc` has the command as `method` and `params`. The arguments are by position,
                // so a mark by name does not apply to them.
                jvOutput["rpc"] = maskedInvocation(jvRpc, jvRequest);
                // `request_sent` can hold the `admin_password` of the config, marked.
                jvOutput["request_sent"] = jvRequest;
            }
        }

        if (jvOutput.isMember(jss::error))
        {
            jvOutput[jss::status] = "error";
            if (jvOutput.isMember(jss::error_code))
            {
                nRet = std::stoi(jvOutput[jss::error_code].asString());
            }
            else if (jvOutput[jss::error].isMember(jss::error_code))
            {
                nRet = std::stoi(jvOutput[jss::error][jss::error_code].asString());
            }
            else if (
                jvOutput[jss::error].isMember(jss::data) &&
                jvOutput[jss::error][jss::data].isMember(jss::error_code))
            {
                // From API version 3 the XRPL code is in `data`.
                nRet = std::stoi(jvOutput[jss::error][jss::data][jss::error_code].asString());
            }
            else
            {
                nRet = RpcBadSyntax;
            }
        }

        // YYY We could have a command line flag for single line output for
        // scripts. YYY We would intercept output here and simplify it.
    }
    catch (RequestNotParsable const& e)
    {
        jvOutput = rpcError(RpcInvalidParams);
        jvOutput["error_what"] = e.what();
        nRet = RpcInvalidParams;
    }
    catch (std::exception& e)
    {
        jvOutput = rpcError(RpcInternal);
        jvOutput["error_what"] = e.what();
        nRet = RpcInternal;
    }

    return {nRet, std::move(jvOutput)};
}

//------------------------------------------------------------------------------

namespace rpc_call {

int
fromCommandLine(Config const& config, std::vector<std::string> const& vCmd, Logs& logs)
{
    auto const result = rpcClient(vCmd, config, logs, rpc::kApiCommandLineVersion);

    // The user receives a key that the server generated. A secret of the request stays
    // masked.
    std::cout << json::pretty(result.second, json::SecretPolicy::RevealReply);

    return result.first;
}

//------------------------------------------------------------------------------

void
fromNetwork(
    boost::asio::io_context& ioContext,
    std::string const& strIp,
    std::uint16_t const iPort,
    std::string const& strUsername,
    std::string const& strPassword,
    std::string const& strPath,
    std::string const& strMethod,
    json::Value const& jvParams,
    bool const bSSL,
    bool const quiet,
    Logs& logs,
    std::function<void(json::Value const& jvInput)> callbackFuncP,
    std::unordered_map<std::string, std::string> headers,
    json::SecretPolicy policy,
    std::optional<unsigned> apiVersion)
{
    postBody(
        ioContext,
        strIp,
        iPort,
        strUsername,
        strPassword,
        strPath,
        jsonrpcRequest(strMethod, jvParams, json::Value(1), policy, apiVersion),
        bSSL,
        quiet,
        logs,
        std::move(callbackFuncP),
        std::move(headers));
}

}  // namespace rpc_call

}  // namespace xrpl
