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
#include <functional>
#include <iostream>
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
    /**
     * Makes a Parse that calls a member function. The constructor is private,
     * thus of() is the only source of a Parse.
     *
     * @param fn The member function to call.
     */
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

/**
 * Builds an HTTP 1.0 POST request with a JSON body.
 *
 * @param strHost The value of the `Host` header.
 * @param strPath The path. An empty path becomes `/`.
 * @param strMsg The body.
 * @param mapRequestHeaders More headers. They follow the fixed headers.
 * @return The text of the request.
 */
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
    /**
     * Adds a ledger selector to a request. `current`, `closed` and `validated`
     * become `ledger_index`. A text of 64 characters becomes `ledger_hash`.
     * Each other text becomes `ledger_index` as a number.
     *
     * @param jvRequest The request to change.
     * @param strLedger The text of the selector.
     * @return True when the text is one of the words above, has 64 characters
     *         or is a number that fits an unsigned integer of 32 bits. False
     *         otherwise, and the request is then unchanged.
     */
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
            std::uint32_t index = 0;
            if (!beast::lexicalCastChecked(index, strLedger))
                return false;
            jvRequest[jss::ledger_index] = index;
        }

        return true;
    }

    /**
     * Builds the object `{"currency": "XYZ", "issuer": "rXYX"}` from the text
     * `XYZ` or `XYZ/rXYX`. The currency is three characters of the ISO currency
     * character set. The function does not check the issuer.
     *
     * @param strCurrencyIssuer The text.
     * @return The object, with `issuer` only when the text has an issuer, or
     *         the error object of rpc::makeParamError when the text does not
     *         match.
     */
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

    /**
     * Tells if a text is a public key.
     *
     * @param strPk The text.
     * @param type The token type of the base58 form.
     * @return True when the text parses as base58 of `type`, or is the hex form
     *         of a key whose type publicKeyType finds. False otherwise.
     */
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

    /**
     * Passes the arguments on with no change.
     *
     * @param jvParams The arguments of the command, by position.
     * @return An object with the arguments as the array `params`, or an empty
     *         object when there are no arguments.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseAsIs(json::Value const& jvParams)
    {
        json::Value v(json::ValueType::Object);

        if (jvParams.isArray() && (jvParams.size() > 0))
            v[jss::params] = jvParams;

        return v;
    }

    /**
     * Builds the request of `internal <command> [<argument> ...]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return An object with the first argument as `internal_command` and the
     *         other arguments as the array `params`.
     */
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

    /**
     * Builds the request of `manifest <public_key>`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `public_key`. The error is RpcPublicMalformed
     *         when the key is not a node public key in base58 or a public key
     *         in hex, and RpcInvalidParams when the count of the arguments is
     *         not 1.
     */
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

    /**
     * Builds the request of `fetch_info [clear]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request. The first argument, when present, becomes the name
     *         of a member with the value true.
     *
     * @note The function does not check that the argument is `clear`. Any
     *       word becomes a member of the request.
     */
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

    /**
     * Builds the request of `account_tx accountID [ledger_min [ledger_max
     * [limit [offset]]]] [binary] [count] [descending]`. The three words at the
     * end can be in any sequence. When exactly one argument follows the
     * account, it is a ledger selector (see jvParseLedger).
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object. The error is RpcActMalformed
     *         when the account does not parse, or RpcLgrIdxMalformed when the
     *         ledger selector does not parse. When `ledger_max` is not -1 and
     *         is less than `ledger_min`, the error is RpcLgrIdxsInvalid for API
     *         version 1 and RpcNotSynced for each other version.
     * @throws beast::BadLexicalCast if `ledger_min`, `ledger_max`, the limit or
     *         the offset is not an integer.
     *
     * @note A ledger range that is not valid gives RpcNotSynced when the API
     *       version is not 1, although the cause is the parameters.
     */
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
                return rpcError(RpcLgrIdxMalformed);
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

    /**
     * Builds the request of `book_offers <taker_pays> <taker_gets> [<taker>
     * [<ledger> [<limit> [<proof> [<marker>]]]]]`. Each of the two assets is
     * `currency` or `currency/issuer`. The taker pays the first asset to the
     * offer and gets the second asset from it. A limit of 0 means no limit, and
     * the proof is 0 or 1.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object when an asset does not match,
     *         when the ledger selector does not parse (RpcLgrIdxMalformed), or
     *         when the limit or the proof is not an integer.
     *
     * @note The usage names the third argument `<taker>`, but the request
     *       stores it as `issuer`. The `book_offers` handler reads `taker`.
     */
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
            return rpcError(RpcLgrIdxMalformed);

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

    /**
     * Builds the request of `can_delete
     * [<ledgerid>|<ledgerhash>|now|always|never]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request. `can_delete` is a number when the argument has only
     *         digits, and the text of the argument otherwise. Without an
     *         argument the request is empty.
     * @throws beast::BadLexicalCast if the argument is empty, or has only
     *         digits and does not fit an unsigned integer of 32 bits.
     */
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

    /**
     * Builds the request of `connect <ip[:port]> [port]`. When the command has
     * one argument with exactly one colon, the text after the colon is the
     * port.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `ip`, and with `port` when the command gives
     *         one.
     * @throws beast::BadLexicalCast if the port is not an unsigned integer.
     */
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

    /**
     * Builds the request of `deposit_authorized <source_account>
     * <destination_account> [<ledger> [<credentials>, ...]]`. The request gets
     * `credentials` only when the command has 4 to 11 arguments, which is 1 to
     * 8 credentials.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or the error RpcLgrIdxMalformed when the ledger
     *         selector does not parse.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseDepositAuthorized(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);
        jvRequest[jss::source_account] = jvParams[0u].asString();
        jvRequest[jss::destination_account] = jvParams[1u].asString();

        if (jvParams.size() >= 3 && !jvParseLedger(jvRequest, jvParams[2u].asString()))
            return rpcError(RpcLgrIdxMalformed);

        // 8 credentials max
        if ((jvParams.size() >= 4) && (jvParams.size() <= 11))
        {
            jvRequest[jss::credentials] = json::Value(json::ValueType::Array);
            for (uint32_t i = 3; i < jvParams.size(); ++i)
                jvRequest[jss::credentials].append(jvParams[i].asString());
        }

        return jvRequest;
    }

    /**
     * Refuses a command that subscribes to events or cancels a subscription,
     * because the command line has no connection for the events: `path_find`,
     * `subscribe` and `unsubscribe`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The error RpcNoEvents.
     *
     * @note The function does not read @p jvParams.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseEvented(json::Value const& jvParams)
    {
        return rpcError(RpcNoEvents);
    }

    /**
     * Builds the request of `feature [<feature>] [accept|reject]`. `reject`
     * sets `vetoed` to true and `accept` sets it to false, in upper case or
     * lower case.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or the error RpcInvalidParams when the second
     *         argument is a different word.
     */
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

    /**
     * Builds the request of `get_counts [<min_count>]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, with `min_count` as a number when the command gives
     *         one.
     * @throws beast::BadLexicalCast if the count is not an unsigned integer.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseGetCounts(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        if (jvParams.size() != 0u)
            jvRequest[jss::min_count] = jvParams[0u].asUInt();

        return jvRequest;
    }

    /**
     * Builds the request of `sign_for <account> <secret> <json> [offline]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `account`, `secret` and `tx_json`, and with
     *         `offline` as true when the command has the word. The error is
     *         RpcInvalidParams when the JSON does not parse or the fourth
     *         argument is a different word.
     */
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
     * Builds the request of `json <command> <json>`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The object that the JSON gives, with the command as `method`. The
     *         error is RpcInvalidParams when the JSON does not parse, or when
     *         it is not an object and not null.
     */
    json::Value
    parseJson(json::Value const& jvParams)
    {
        json::Reader reader;
        json::Value jvRequest;

        JLOG(j_.trace()) << "RPC method: " << jvParams[0u];
        JLOG(j_.trace()) << "RPC json: " << jvParams[1u];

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
     * objects.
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
                return !jv.isMember(jss::params) ||
                    (jv[jss::params].isNull() || jv[jss::params].isArray() ||
                     jv[jss::params].isObject());
            }
        }
        return false;
    }

    /**
     * Builds the request of `json2 <json>`. The JSON is one JSON-RPC request
     * object or an array of them, and each must pass isValidJson2.
     *
     * @param jvParams The arguments of the command, by position.
     * @return For an object: an object with the members of its `params` and its
     *         `jsonrpc`, `ripplerpc`, `id` and `method`. For an array: an array
     *         of such objects. Otherwise the error RpcInvalidParams, with the
     *         `jsonrpc`, `ripplerpc` and `id` of the input when it has them.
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

    /**
     * Builds the request of `ledger [id|index|current|closed|validated]
     * [full|tx]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with the ledger selector (see jvParseLedger). `full`
     *         sets `full` to true, and `tx` sets `transactions` and `expand` to
     *         true. Without an argument the request is empty. The error is
     *         RpcLgrIdxMalformed when the ledger selector does not parse.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseLedger(json::Value const& jvParams)
    {
        json::Value jvRequest(json::ValueType::Object);

        if (jvParams.size() == 0u)
        {
            return jvRequest;
        }

        if (!jvParseLedger(jvRequest, jvParams[0u].asString()))
            return rpcError(RpcLgrIdxMalformed);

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

    /**
     * Builds the request of a command that takes one ledger, `ledger_header
     * <id>|<index>`. `ledger_request` and `book_changes` also use this parser.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request. A text of 64 characters becomes `ledger_hash`, and
     *         each other text becomes `ledger_index` as a number.
     *
     * @note The parser does not know `current`, `closed` and `validated`. A
     *       text that is not a number, these words included, becomes the
     *       `ledger_index` 0.
     */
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

    /**
     * Builds the request of `ledger_entry <index> [<ledger>]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `index`, and with the ledger selector (see
     *         jvParseLedger) when the command has two arguments. The error is
     *         RpcLgrIdxMalformed when the ledger selector does not parse.
     */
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

    /**
     * Builds the request of `log_level`, which gets the log levels, of
     * `log_level <severity>`, which sets the base severity, and of `log_level
     * <partition> <severity>`, which sets the severity of one partition.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `severity`, and with `partition` when the
     *         command has two arguments. Without an argument the request is
     *         empty.
     */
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

    /**
     * Builds the request of a command that takes `<account> [<ledger>]`:
     * `account_info`, `account_nfts`, `account_objects`, `account_offers` and
     * `owner_info`. See parseAccountRaw1.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object.
     */
    json::Value
    parseAccountItems(json::Value const& jvParams)
    {
        return parseAccountRaw1(jvParams);
    }

    /**
     * Builds the request of `account_currencies <account> [<ledger>]`. See
     * parseAccountRaw1.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object.
     */
    json::Value
    parseAccountCurrencies(json::Value const& jvParams)
    {
        return parseAccountRaw1(jvParams);
    }

    /**
     * Builds the request of `account_lines <account> [<account>|""
     * [<ledger>]]`. The second account becomes `peer`. See parseAccountRaw2.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object.
     */
    json::Value
    parseAccountLines(json::Value const& jvParams)
    {
        return parseAccountRaw2(jvParams, jss::peer);
    }

    /**
     * Builds the request of `account_channels <account> [<account>|""
     * [<ledger>]]`. The second account becomes `destination_account`. See
     * parseAccountRaw2.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object.
     */
    json::Value
    parseAccountChannels(json::Value const& jvParams)
    {
        return parseAccountRaw2(jvParams, jss::destination_account);
    }

    /**
     * Builds the request of `channel_authorize <private_key> [<key_type>]
     * <channel_id> <drops>`. With four arguments the key becomes `passphrase`
     * and the second argument becomes `key_type`. With three arguments the key
     * becomes `secret`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object. The error is RpcBadKeyType,
     *         RpcChannelMalformed when the channel is not the hex of 256 bits,
     *         or RpcChannelAmtMalformed when the amount is not an unsigned
     *         integer.
     */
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

    /**
     * Builds the request of `channel_verify <public_key> <channel_id> <drops>
     * <signature>`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or an error object. The error is RpcPublicMalformed,
     *         RpcChannelMalformed when the channel is not the hex of 256 bits,
     *         or RpcChannelAmtMalformed when the amount is not an unsigned
     *         integer.
     */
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

    /**
     * Builds a request from `<account> [<account>|"" [<ledger>]]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @param acc2Field The name of the member that gets the second account.
     * @return The request with `account`, with the second account when it is
     *         not empty, and with the ledger selector (see jvParseLedger). The
     *         error is RpcActMalformed when an account does not parse, or
     *         RpcLgrIdxMalformed when the ledger selector does not parse.
     *
     * @note The function does not read the arguments after the ledger.
     */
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
                if (!jvParseLedger(jvRequest, strParam))
                    return rpcError(RpcLgrIdxMalformed);
                return jvRequest;
            }
        }

        return jvRequest;
    }

    // TODO: Get index from an alternate syntax: rXYZ:<index>
    /**
     * Builds a request from `<account> [<ledger>]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `account`, and with the ledger selector (see
     *         jvParseLedger) when the command has exactly two arguments. The
     *         error is RpcActMalformed when the account does not parse, or
     *         RpcLgrIdxMalformed when the ledger selector does not parse.
     *
     * @note With more than two arguments, which the command table permits for
     *       each command that uses this parser, the function reads only the
     *       account. The request then has no ledger selector.
     */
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

    /**
     * Builds the request of `vault_info <vault_id> [<ledger>]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `vault_id`, and with the ledger selector (see
     *         jvParseLedger) when the command has two arguments. The error is
     *         RpcInvalidParams when the ID is not the hex of 256 bits, or
     *         RpcLgrIdxMalformed when the ledger selector does not parse.
     */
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

        if (jvParams.size() > 1 && !jvParseLedger(jvRequest, jvParams[1u].asString()))
            return rpcError(RpcLgrIdxMalformed);

        return jvRequest;
    }

    /**
     * Builds the request of `peer_reservations_add <public_key> [<name>]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `public_key`, and with the name as `description`
     *         when the command gives one.
     */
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

    /**
     * Builds the request of `peer_reservations_del <public_key>`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `public_key`.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parsePeerReservationsDel(json::Value const& jvParams)
    {
        json::Value jvRequest;
        jvRequest[jss::public_key] = jvParams[0u].asString();
        return jvRequest;
    }

    /**
     * Builds the request of `ripple_path_find <json> [<ledger>]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The value that the JSON gives, with the ledger selector (see
     *         jvParseLedger) when the command has two arguments. The error is
     *         RpcInvalidParams when the JSON does not parse, or
     *         RpcLgrIdxMalformed when the ledger selector does not parse.
     *
     * @note The function does not check that the JSON is an object.
     */
    json::Value
    parseRipplePathFind(json::Value const& jvParams)
    {
        json::Reader reader;
        json::Value jvRequest{json::ValueType::Object};
        bool const bLedger = 2 == jvParams.size();

        JLOG(j_.trace()) << "RPC json: " << jvParams[0u];

        if (reader.parse(jvParams[0u].asString(), jvRequest))
        {
            if (bLedger && !jvParseLedger(jvRequest, jvParams[1u].asString()))
                return rpcError(RpcLgrIdxMalformed);

            return jvRequest;
        }

        return rpcError(RpcInvalidParams);
    }

    /**
     * Builds the request of `simulate <tx_blob> [binary]` and of `simulate
     * <tx_json> [binary]`, which simulate a transaction. A first argument that
     * parses as JSON becomes `tx_json`. Each other first argument becomes
     * `tx_blob`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or the error RpcInvalidParams when the second
     *         argument is not the word `binary`.
     */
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

    /**
     * Builds the request of `sign <private_key> <json> [offline]`, of `submit
     * <private_key> <json>` and of `submit <tx_blob>`, which sign a transaction
     * or submit it to the network. One more argument after these becomes
     * `signature_target`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return With one argument, the request with `tx_blob`. Otherwise the
     *         request with `secret` and `tx_json`, and with `offline` as true
     *         when the third argument is that word. The error is
     *         RpcInvalidParams when the JSON does not parse.
     */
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

    /**
     * Builds the request of `submit_multisigned <json>`, which submits a
     * multi-signed transaction to the network.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `tx_json`, or the error RpcInvalidParams when
     *         the JSON does not parse or the count of the arguments is not 1.
     */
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

    /**
     * Builds the request of `transaction_entry <tx_hash>
     * <ledger_hash/ledger_index>`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with `tx_hash` and the ledger selector (see
     *         jvParseLedger), or the error RpcInvalidParams when the hash does
     *         not have 64 characters, the ledger selector does not parse or
     *         the ledger index is 0.
     *
     * @note The function asserts that the command has two arguments.
     */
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

        if (!jvParseLedger(jvRequest, jvParams[1u].asString()))
            return rpcError(RpcInvalidParams);

        // A ledger index of 0 is not valid for this command.
        if (jvRequest.isMember(jss::ledger_index) && jvRequest[jss::ledger_index] == 0)
            return rpcError(RpcInvalidParams);

        return jvRequest;
    }

    /**
     * Builds the request of `tx <transaction_id> [binary] [<min_ledger>
     * <max_ledger>]`. An ID of 16 characters becomes `ctid`, and each other ID
     * becomes `transaction`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request. With two or four arguments, the word `binary` as the
     *         second argument sets `binary` to true. With three or four
     *         arguments, the last two become `min_ledger` and `max_ledger`.
     */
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

    /**
     * Builds the request of `tx_history <index>`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request with the index as the number `start`.
     * @throws beast::BadLexicalCast if the index is not an unsigned integer.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseTxHistory(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        jvRequest[jss::start] = jvParams[0u].asUInt();

        return jvRequest;
    }

    /**
     * Builds the request of `validation_create
     * [<pass_phrase>|<seed>|<seed_key>]`. A secret on the command line is poor
     * security: the history file of the command shell can keep it, and the
     * process status command (`ps`) can show it.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, with the argument as `secret` when the command gives
     *         one.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseValidationCreate(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        if (jvParams.size() != 0u)
            jvRequest[jss::secret] = jvParams[0u].asString();

        return jvRequest;
    }

    /**
     * Builds the request of `wallet_propose [<passphrase>]`. The passphrase is
     * only for tests: make a master seed only randomly.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, with the argument as `passphrase` when the command
     *         gives one.
     */
    json::Value
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    parseWalletPropose(json::Value const& jvParams)
    {
        json::Value jvRequest{json::ValueType::Object};

        if (jvParams.size() != 0u)
            jvRequest[jss::passphrase] = jvParams[0u].asString();

        return jvRequest;
    }

    /**
     * Builds the request of `gateway_balances [<ledger>] <issuer_account>
     * [<hotwallet> ...]`. A first argument that does not start with
     * `r` is the ledger: a text of 64 characters becomes `ledger_hash`, and
     * each other text becomes `ledger_index` as text. Each argument after the
     * account goes into the array `hotwallet`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, or the error object of rpc::makeParamError when the
     *         first argument is empty or no account follows the ledger.
     */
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

    /**
     * Builds the request of `server_definitions [hash]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, with `hash` when the command has one argument.
     */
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

    /**
     * Builds the request of `server_info [counters]` and of `server_state
     * [counters]`.
     *
     * @param jvParams The arguments of the command, by position.
     * @return The request, with `counters` as true when the one argument is
     *         that word.
     */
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
     *
     * @return The names. They are sorted and each name occurs one time.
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

    /**
     * Makes a parser.
     *
     * @param apiVersion The API version. It selects an error code of
     *        parseAccountTransactions.
     * @param j The journal for the trace lines and the debug line of the
     *        parser.
     */
    explicit RPCParser(unsigned apiVersion, beast::Journal j) : apiVersion_(apiVersion), j_(j)
    {
    }

    //--------------------------------------------------------------------------

    /**
     * Converts a command and its arguments to a request.
     *
     * @param strMethod The name of the command.
     * @param jvParams The arguments of the command, by position.
     * @param allowAnyCommand Whether a command that the table does not have is
     *        sent with its arguments as they are.
     * @return The request, or an error object when the command is unknown or
     *         its arguments are not valid.
     */
    json::Value
    parseCommand(std::string_view strMethod, json::Value const& jvParams, bool allowAnyCommand)
    {
        if (auto const stream = j_.trace())
        {
            stream << "Method: '" << strMethod << "'";
            stream << "Params: " << jvParams;
        }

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

/**
 * Builds the text of a JSON-RPC request.
 *
 * @param strMethod The method.
 * @param params The value of `params`.
 * @param id The value of `id`.
 * @return The JSON of an object with `method`, `params` and `id`, and a newline
 *         at the end.
 */
std::string
jsonrpcRequest(std::string const& strMethod, json::Value const& params, json::Value const& id)
{
    json::Value request;
    request[jss::method] = strMethod;
    request[jss::params] = params;
    request[jss::id] = id;
    return to_string(request) + "\n";
}

namespace {
// Special local exception type thrown when request can't be parsed.
class RequestNotParsable : public std::runtime_error
{
    using std::runtime_error::runtime_error;  // Inherit constructors
};
};  // namespace

struct RPCCallImp
{
    /**
     * Makes the object. The struct has only static functions.
     */
    explicit RPCCallImp() = default;

    /**
     * Copies the result of an asynchronous call to the object that the caller
     * gives.
     *
     * @param jvOutput The object that gets the result. It must not be null.
     * @param jvInput The result.
     */
    static void
    callRPCHandler(json::Value* jvOutput, json::Value const& jvInput)
    {
        (*jvOutput) = jvInput;
    }

    /**
     * Parses the reply of the server and gives it to the callback.
     *
     * Throws std::runtime_error when the reply is empty, is not JSON, or is
     * null, an empty object or an empty array. Throws RequestNotParsable when
     * the reply starts with `Unable to parse request` or with the text of
     * jss::invalid_API_version.
     *
     * @param callbackFuncP The function that gets an object with the reply as
     *        `result`. When it is empty, the function does not read the reply.
     * @param ecResult The error code of the HTTP call.
     * @param iStatus The HTTP status of the reply.
     * @param strData The body of the reply.
     * @param j The journal for the debug line.
     * @return False.
     *
     * @note The function does not read @p ecResult and @p iStatus.
     *
     * @note The result is always false. HTTPClient requires a bool from its
     *       completion function and tries the next site when it is true. This
     *       function never asks for another site.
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

            // Parse reply
            JLOG(j.debug()) << "RPC reply: " << strData << std::endl;
            if (strData.starts_with("Unable to parse request") ||
                strData.starts_with(jss::invalid_API_version.cStr()))
                Throw<RequestNotParsable>(strData);
            json::Reader reader;
            json::Value jvReply;
            if (!reader.parse(strData, jvReply))
                Throw<std::runtime_error>("couldn't parse reply from server");

            if (!jvReply)
                Throw<std::runtime_error>("expected reply to have result, error and id properties");

            json::Value jvResult(json::ValueType::Object);

            jvResult["result"] = jvReply;

            callbackFuncP(jvResult);
        }

        return false;
    }

    /**
     * Writes the HTTP POST of a JSON-RPC request to a buffer. The `id` of the
     * request is 1. See createHTTPPost and jsonrpcRequest.
     *
     * @param strMethod The method.
     * @param jvParams The value of `params`.
     * @param headers More HTTP headers.
     * @param strPath The path of the HTTP request.
     * @param sb The buffer that gets the request.
     * @param strHost The value of the `Host` header.
     * @param j The journal for the debug line.
     */
    static void
    onRequest(
        std::string const& strMethod,
        json::Value const& jvParams,
        std::unordered_map<std::string, std::string> const& headers,
        std::string const& strPath,
        boost::asio::streambuf& sb,
        std::string const& strHost,
        beast::Journal j)
    {
        JLOG(j.debug()) << "requestRPC: strPath='" << strPath << "'";

        std::ostream osRequest(&sb);
        osRequest << createHTTPPost(
            strHost, strPath, jsonrpcRequest(strMethod, jvParams, json::Value(1)), headers);
    }
};

//------------------------------------------------------------------------------

std::span<std::string_view const>
commandLineMethodNames()
{
    return RPCParser::methodNames();
}

// Used internally by rpcClient.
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

    JLOG(j.trace()) << "RPC Request: " << jvRequest << std::endl;
    return jvRequest;
}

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

            json::Value jvParams(json::ValueType::Array);

            if (!setup.client.adminUser.empty())
                jvRequest["admin_user"] = setup.client.adminUser;

            if (!setup.client.adminPassword.empty())
                jvRequest["admin_password"] = setup.client.adminPassword;

            if (jvRequest.isObject())
            {
                jvParams.append(jvRequest);
            }
            else if (jvRequest.isArray())
            {
                for (json::UInt i = 0; i < jvRequest.size(); ++i)
                    jvParams.append(jvRequest[i]);
            }

            {
                boost::asio::io_context isService;
                rpc_call::fromNetwork(
                    isService,
                    setup.client.ip,
                    setup.client.port,
                    setup.client.user,
                    setup.client.password,
                    "",
                    // Allow parser to rewrite method.
                    [&] -> std::string {
                        if (jvRequest.isMember(jss::method))
                            return jvRequest[jss::method].asString();
                        return jvRequest.isArray() ? "batch" : args[0];
                    }(),
                    jvParams,                                    // Parsed, execute.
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
                jvOutput["rpc"] = jvRpc;  // How the command was seen as method + params.
                jvOutput["request_sent"] = jvRequest;  // How the command was translated.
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

    std::cout << result.second.toStyledString();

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
        [strMethod, jvParams, headers, strPath, j](
            boost::asio::streambuf& sb, std::string const& strHost) {
            RPCCallImp::onRequest(strMethod, jvParams, headers, strPath, sb, strHost, j);
        },
        kRpcReplyMaxBytes,
        kRpcWebhookTimeout,
        [callbackFuncP, j](
            boost::system::error_code const& ecResult, int iStatus, std::string const& strData) {
            return RPCCallImp::onResponse(callbackFuncP, ecResult, iStatus, strData, j);
        },
        j);
}

}  // namespace rpc_call

}  // namespace xrpl
