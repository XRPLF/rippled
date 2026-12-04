#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/RpcRequests.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/rpc/MethodNames.h>
#include <xrpld/rpc/RPCCall.h>
#include <xrpld/rpc/detail/Handler.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/jss.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <memory>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::test {

/**
 * Sends a unique marker in every secret field through every command and
 * every transport, and searches every output for the marker.
 *
 * The suite takes the commands from the handler table and the field names from
 * kSecretFields, so a new command and a new name are covered with no edit.
 * A new request form is one entry in forms().
 *
 * The cover of a command is the echo of its request and each log line of
 * the transport. A handler that needs other valid parameters before it reads
 * a secret does not read the marker here.
 *
 * The search finds the marker as it was sent. It does not find a marker in
 * another encoding, for example base64, hex or another letter case. The
 * suite does not search the text that the server writes to std::cerr.
 */
class SecretCanary_test : public beast::unit_test::Suite
{
    /**
     * The start of each marker. The suite searches each output for this text.
     */
    static constexpr std::string_view kMarkerPrefix = "canary-";

    /**
     * The most markers that the suite reports one by one.
     */
    static constexpr std::size_t kMaxReported = 20;

    /**
     * The commands that also run through `[rpc_startup]` and through the
     * command line client.
     */
    static constexpr auto kFixedSet = std::to_array<std::string_view>({
        rpc::method::kPing,
        rpc::method::kSign,
        rpc::method::kSubmit,
        rpc::method::kSubscribe,
        rpc::method::kValidationCreate,
        rpc::method::kWalletPropose,
    });

    /**
     * The members of a `wallet_propose` or `validation_create` result that are
     * public. Each other member of such a result is a key that the server
     * generated.
     */
    static constexpr auto kPublicFields = std::to_array<std::string_view>({
        "account_id",
        "key_type",
        "public_key",
        "public_key_hex",
        "status",
        "validation_public_key",
        "warning",
    });

    /**
     * The value of a field whose name is not in kSecretFields. The server
     * masks a secret by the name of its field, so this value is in the log.
     */
    static constexpr std::string_view kUnlisted = "limit-unlisted-name";

    /**
     * The value of a secret field in JSON text that is inside a string. The
     * text is one string node, so the mark does not reach the field, and
     * this value is in the log.
     */
    static constexpr std::string_view kTextInString = "limit-json-text-in-a-string";

    /**
     * The parameters of one request, and the `id` that goes with them.
     */
    struct Marked
    {
        /**
         * The number in each marker of this request. It selects the label.
         */
        std::size_t serial = 0;

        /**
         * The parameters of the request.
         */
        json::Value params{json::ValueType::Object};

        json::Value id;  ///< The `id` of the request. Null when the request has none.
    };

    enum class Transport { Http, WebSocket };

    /**
     * One way to send a command to the server.
     */
    struct Form
    {
        std::string_view name;  ///< The name of the form in a label.
        Transport transport;    ///< The transport that carries the body.
        unsigned minVersion;    ///< The lowest API version that accepts the form.
        unsigned maxVersion;    ///< The highest API version that accepts the form.
        std::size_t entries;    ///< The number of requests in one body.

        /**
         * Builds the body from the method and one Marked for each entry.
         */
        json::Value (*build)(std::string const& method, std::span<Marked const> entries);
    };

    /**
     * The label of each marker set. The serial number in a marker is the index.
     */
    std::vector<std::string> labels_;
    std::size_t bodies_ = 0;  ///< The number of bodies sent, and of command line calls.
    /**
     * The number of HTTP requests that reach the dispatch line of the log.
     */
    std::size_t httpDispatched_ = 0;
    std::size_t wsFrames_ = 0;  ///< The number of WebSocket frames sent.
    std::size_t searched_ = 0;  ///< The number of texts searched for a marker.
    std::size_t found_ = 0;     ///< The number of markers found.

    /**
     * Clears the labels and the counters at the start of a test.
     */
    void
    reset()
    {
        labels_.clear();
        bodies_ = httpDispatched_ = wsFrames_ = searched_ = found_ = 0;
    }

    /**
     * Builds the marker of one field at one place of one request.
     *
     * @param serial The number of the request.
     * @param place Where the field is: `top`, `tx`, `array` or `id`.
     * @param field The name of the field.
     * @return A text that no server output holds by chance.
     */
    static std::string
    marker(std::size_t serial, std::string_view place, std::string_view field)
    {
        return std::format("{}{}-{}-{}", kMarkerPrefix, serial, place, field);
    }

    /**
     * Sets a marker in each secret field of @p target.
     *
     * @param target The object that receives the fields.
     * @param serial The number of the request.
     * @param place Where @p target is in the request.
     */
    static void
    addSecrets(json::Value& target, std::size_t serial, std::string_view place)
    {
        for (auto const field : json::kSecretFields)
            target[std::string{field}] = marker(serial, place, field);
    }

    /**
     * Builds the parameters of one request, with a marker in each secret
     * field at the top level, in `tx_json`, in an object of an array, and in
     * an object `id`.
     *
     * @param label Names the request in a failure message.
     * @param version The API version of the request.
     * @param only When not empty, the one secret field of the request. It
     *        is at the top level only, and `tx_json` is a transaction that
     *        the signing commands accept.
     * @param objectId Whether a request at API version 3 or above has the
     *        object `id` too. The server refuses such a request for its `id`.
     * @return The parameters and the `id`. The `id` is null when the request
     *         has none.
     */
    Marked
    marked(std::string label, unsigned version, std::string_view only = {}, bool objectId = false)
    {
        Marked result;
        result.serial = labels_.size();
        labels_.push_back(std::move(label));

        auto& params = result.params;
        params[jss::api_version] = version;
        auto& tx = params[jss::tx_json] = json::Value{json::ValueType::Object};
        tx[jss::TransactionType] = "AccountSet";

        if (only.empty())
        {
            addSecrets(params, result.serial, "top");
            addSecrets(tx, result.serial, "tx");

            json::Value entry{json::ValueType::Object};
            addSecrets(entry, result.serial, "array");
            params[jss::accounts] = json::Value{json::ValueType::Array};
            params[jss::accounts].append(entry);
        }
        else
        {
            params[std::string{only}] = marker(result.serial, "top", only);
            tx[jss::Account] = jtx::Account::kMaster.human();
        }

        if (!rpc::isSpecVersion(version) || objectId)
        {
            result.id = json::Value{json::ValueType::Object};
            addSecrets(result.id, result.serial, "id");
        }
        return result;
    }

    /**
     * Builds a JSON-RPC request that carries its parameters in `params`. An
     * `api_version` of rpc::kApiMinimumSpecVersion or above is beside the
     * method.
     *
     * @param method The command.
     * @param entry The parameters and the `id`.
     * @param inArray Whether `params` is an array that holds the object.
     * @return The request.
     */
    static json::Value
    nestedRequest(std::string const& method, Marked const& entry, bool inArray)
    {
        json::Value request{json::ValueType::Object};
        request[jss::method] = method;
        json::Value params = entry.params;
        if (rpc::namesSpecVersion(entry.params[jss::api_version]))
            request[jss::api_version] = params.removeMember(jss::api_version);
        if (inArray)
        {
            request[jss::params] = json::Value{json::ValueType::Array};
            request[jss::params].append(params);
        }
        else
        {
            request[jss::params] = params;
        }
        if (!entry.id.isNull())
            request[jss::id] = entry.id;
        return request;
    }

    /**
     * Builds a request that carries its parameters at its own top level.
     *
     * @param method The command.
     * @param entry The parameters and the `id`.
     * @param member The member that names the command: `command` or `method`.
     * @return The request.
     */
    static json::Value
    flatRequest(std::string const& method, Marked const& entry, json::StaticString const& member)
    {
        json::Value request{entry.params};
        request[member] = method;
        if (!entry.id.isNull())
            request[jss::id] = entry.id;
        return request;
    }

    /**
     * The forms that the suite sends each command in.
     *
     * @return One line for each form.
     */
    static std::span<Form const>
    forms()
    {
        using Entries = std::span<Marked const>;
        static auto const kForms = std::to_array<Form>({
            {
                .name = "HTTP params array",
                .transport = Transport::Http,
                .minVersion = rpc::kApiMinimumSupportedVersion,
                .maxVersion = rpc::kApiMaximumValidVersion,
                .entries = 1,
                .build = [](std::string const& method,
                            Entries e) { return nestedRequest(method, e[0], true); },
            },
            {
                .name = "HTTP params object",
                .transport = Transport::Http,
                .minVersion = rpc::kApiMinimumSupportedVersion,
                .maxVersion = rpc::kApiMaximumValidVersion,
                .entries = 1,
                .build = [](std::string const& method,
                            Entries e) { return nestedRequest(method, e[0], false); },
            },
            {
                .name = "WebSocket",
                .transport = Transport::WebSocket,
                .minVersion = rpc::kApiMinimumSupportedVersion,
                .maxVersion = rpc::kApiMaximumValidVersion,
                .entries = 1,
                .build = [](std::string const& method,
                            Entries e) { return flatRequest(method, e[0], jss::command); },
            },
            {
                .name = "HTTP method batch",
                .transport = Transport::Http,
                .minVersion = rpc::kApiMinimumSupportedVersion,
                .maxVersion = rpc::kApiMinimumSpecVersion - 1,
                .entries = 2,
                .build =
                    [](std::string const& method, Entries e) {
                        json::Value body{json::ValueType::Object};
                        body[jss::method] = "batch";
                        body[jss::params] = json::Value{json::ValueType::Array};
                        // Below API version 3 a batch entry is itself the argument object.
                        // The first entry has its fields in `params`, which no handler reads.
                        body[jss::params].append(nestedRequest(method, e[0], true));
                        body[jss::params].append(flatRequest(method, e[1], jss::method));
                        return body;
                    },
            },
            {
                .name = "HTTP array batch",
                .transport = Transport::Http,
                .minVersion = rpc::kApiMinimumSpecVersion,
                .maxVersion = rpc::kApiMaximumValidVersion,
                .entries = 2,
                .build =
                    [](std::string const& method, Entries e) {
                        json::Value body{json::ValueType::Array};
                        body.append(nestedRequest(method, e[0], true));
                        body.append(nestedRequest(method, e[1], false));
                        return body;
                    },
            },
        });
        return kForms;
    }

    /**
     * Returns the form with a name.
     *
     * @param name The name of the form.
     * @return The form. When no form has the name, the test fails and the
     *         first form is returned.
     */
    Form const&
    form(std::string_view name)
    {
        auto const all = forms();
        auto const found = std::ranges::find(all, name, &Form::name);
        if (!BEAST_EXPECTS(found != all.end(), std::string{name}))
            return all.front();
        return *found;
    }

    /**
     * Builds one Marked for each entry of a form, with a marker in each
     * secret field.
     *
     * @param label Names the request in a failure message.
     * @param version The API version of the request.
     * @param form The form of the body.
     * @param objectId The parameter of marked() with this name.
     * @return The entries.
     */
    std::vector<Marked>
    markedEntries(
        std::string const& label,
        unsigned version,
        Form const& form,
        bool objectId = false)
    {
        std::vector<Marked> entries;
        entries.reserve(form.entries);
        for (std::size_t i = 0; i < form.entries; ++i)
        {
            entries.push_back(marked(std::format("{} entry {}", label, i), version, {}, objectId));
        }
        return entries;
    }

    /**
     * Searches @p text for a marker and reports each one that it finds.
     *
     * A marker holds the serial number of its request and the name of its
     * field, so the message names the command, the version, the form and the
     * field, with 200 bytes of the line around the marker.
     *
     * @param text A reply, a log or another output of the server or client.
     * @param kind Names the output in the message.
     */
    void
    search(std::string_view text, std::string_view kind)
    {
        ++searched_;
        for (auto at = text.find(kMarkerPrefix); at != std::string_view::npos;
             at = text.find(kMarkerPrefix, at + 1))
        {
            if (++found_ > kMaxReported)
                continue;

            auto const lineStart = text.rfind('\n', at) + 1;
            auto const lineEnd = std::min(text.find('\n', at), text.size());
            auto const from = std::max(lineStart, at > 80 ? at - 80 : 0);
            auto const line = text.substr(from, std::min<std::size_t>(200, lineEnd - from));

            auto const markerEnd = std::min(text.find_first_of("\"\\', }]\n", at), lineEnd);
            auto const found = text.substr(at, markerEnd - at);

            std::size_t serial = labels_.size();
            auto const digits = found.substr(kMarkerPrefix.size());
            std::from_chars(digits.data(), digits.data() + digits.size(), serial);
            std::string_view const label =
                serial < labels_.size() ? std::string_view{labels_[serial]} : "unknown request";

            BEAST_EXPECTS(false, std::format("[{}] {} is in the {}: {}", label, found, kind, line));
        }
    }

    /**
     * Sends one command in one form and returns the reply as the server sent
     * it.
     *
     * @param http The HTTP connection for an HTTP form.
     * @param ws The WebSocket connection for a WebSocket form.
     * @param form The form of the body.
     * @param method The command.
     * @param entries One Marked for each entry of the form.
     * @return The reply, or an empty text when the server closed the
     *         connection.
     */
    std::string
    exchange(
        RawHttpConnection& http,
        RawWebSocket& ws,
        Form const& form,
        std::string const& method,
        std::span<Marked const> entries)
    {
        // The body holds no secret mark. The policy states that the text holds each marker.
        auto const body = to_string(form.build(method, entries), json::SecretPolicy::RevealAll);
        ++bodies_;

        if (form.transport == Transport::Http)
            return http.post(body).body;

        ++wsFrames_;
        return ws.exchange(body).value_or("");
    }

    /**
     * Sends one command in one form and searches the reply.
     *
     * @param http The HTTP connection for an HTTP form.
     * @param ws The WebSocket connection for a WebSocket form.
     * @param form The form of the body.
     * @param method The command.
     * @param entries One Marked for each entry of the form.
     * @param label Names the request in a failure message.
     * @return The reply, as the server sent it.
     */
    std::string
    send(
        RawHttpConnection& http,
        RawWebSocket& ws,
        Form const& form,
        std::string const& method,
        std::span<Marked const> entries,
        std::string const& label)
    {
        auto const reply = exchange(http, ws, form, method, entries);
        BEAST_EXPECTS(!reply.empty(), label);
        search(reply, "reply");
        return reply;
    }

    /**
     * Sends each command of @p methods in each form at each API version, with
     * a marker in each secret field, and searches each reply.
     *
     * @param http The HTTP connection for the HTTP forms.
     * @param ws The WebSocket connection for the WebSocket forms.
     * @param methods The commands to send.
     */
    void
    sweep(RawHttpConnection& http, RawWebSocket& ws, std::span<std::string_view const> methods)
    {
        for (auto const name : methods)
        {
            std::string const method{name};
            for (unsigned version = rpc::kApiMinimumSupportedVersion;
                 version <= rpc::kApiBetaVersion;
                 ++version)
            {
                for (auto const& form : forms())
                {
                    if (version < form.minVersion || version > form.maxVersion)
                        continue;

                    auto const label = std::format("{} v{} {}", method, version, form.name);
                    send(http, ws, form, method, markedEntries(label, version, form), label);

                    // The server refuses a command that the version does not serve before the
                    // dispatch line of the log.
                    if (form.transport == Transport::Http &&
                        rpc::getHandler(version, true, method) != nullptr)
                    {
                        httpDispatched_ += form.entries;
                    }
                }
            }
        }
    }

    /**
     * Sends each command of kFixedSet through the command line client, with a
     * marker in each secret field, and searches what the client prints.
     *
     * The client prints `rpc` with the mask in place of each secret argument.
     *
     * @param env The environment that runs the server and holds the client
     *        configuration.
     */
    void
    commandLine(jtx::Env& env)
    {
        for (unsigned version = rpc::kApiMinimumSupportedVersion; version <= rpc::kApiBetaVersion;
             ++version)
        {
            std::vector<std::pair<std::string, std::vector<std::string>>> calls;
            calls.reserve(kFixedSet.size() + 2);
            for (auto const method : kFixedSet)
            {
                auto label = std::format("{} v{} command line json", method, version);
                auto const entry = marked(label, version);
                calls.emplace_back(
                    std::move(label),
                    std::vector<std::string>{
                        "json",
                        std::string{method},
                        to_string(entry.params, json::SecretPolicy::RevealAll),
                    });
            }
            // Two commands that take the secret as an argument by position.
            for (auto const method : {rpc::method::kWalletPropose, rpc::method::kValidationCreate})
            {
                auto label = std::format("{} v{} command line argument", method, version);
                auto const serial = labels_.size();
                labels_.push_back(label);
                calls.push_back(
                    {std::move(label), {std::string{method}, marker(serial, "top", "argument")}});
            }

            for (auto const& [label, args] : calls)
            {
                auto const output =
                    rpcClient(args, env.app().config(), env.app().getLogs(), version).second;
                ++bodies_;
                ++httpDispatched_;

                // The text that fromCommandLine prints.
                search(
                    json::pretty(output, json::SecretPolicy::RevealReply),
                    "output of the command line client");
            }
        }

        // The parser of the client refuses a transaction that is not JSON, so the client builds
        // no request. The output has the mask in place of each argument.
        {
            auto const label = std::string{"sign command line refused"};
            auto const serial = labels_.size();
            labels_.push_back(label);
            auto const output = rpcClient(
                                    {"sign", marker(serial, "top", "argument"), "not JSON"},
                                    env.app().config(),
                                    env.app().getLogs(),
                                    rpc::kApiMaximumSupportedVersion)
                                    .second;
            ++bodies_;

            search(
                json::pretty(output, json::SecretPolicy::RevealReply),
                "output of the command line client");
        }
    }

    /**
     * Collects each generated key of a reply to a key command.
     *
     * @param reply The parsed reply: one object with a `result`, or an array
     *        of such objects.
     * @param keys Receives the name and the value of each member of each
     *        result whose name is not in kPublicFields.
     */
    static void
    collectKeys(json::Value const& reply, std::vector<std::pair<std::string, json::Value>>& keys)
    {
        if (reply.isArray())
        {
            for (auto const& entry : reply)
                collectKeys(entry, keys);
            return;
        }

        auto const& result = reply[jss::result];
        if (!result.isObject())
            return;
        for (auto const& name : result.getMemberNames())
        {
            if (!std::ranges::contains(kPublicFields, name))
                keys.emplace_back(name, result[name]);
        }
    }

    /**
     * Sends each command of @p methods with one secret field at a time, so
     * that a command that refuses two seeds reads the secret.
     *
     * @param http The HTTP connection for the HTTP forms.
     * @param ws The WebSocket connection for the WebSocket forms.
     * @param methods The commands to send.
     */
    void
    sweepOneSecretAtATime(
        RawHttpConnection& http,
        RawWebSocket& ws,
        std::span<std::string_view const> methods)
    {
        for (auto const name : methods)
        {
            std::string const method{name};
            unsigned const version = rpc::kApiMaximumSupportedVersion;
            for (auto const field : json::kSecretFields)
            {
                for (auto const& form : forms())
                {
                    if (form.entries != 1)
                        continue;
                    auto const label =
                        std::format("{} v{} {} only {}", method, version, form.name, field);
                    auto const entry = marked(label, version, field);
                    send(http, ws, form, method, {&entry, 1}, label);
                    if (form.transport == Transport::Http &&
                        rpc::getHandler(version, true, method) != nullptr)
                    {
                        ++httpDispatched_;
                    }
                }
            }
        }
    }

    /**
     * Sends the two requests of the known limits: kUnlisted in a field whose
     * name is not in kSecretFields, and kTextInString in a secret field of
     * JSON text that is inside a string. No reply holds either value.
     *
     * @param http The HTTP connection.
     */
    void
    sendKnownLimits(RawHttpConnection& http)
    {
        {
            json::Value request{json::ValueType::Object};
            request[jss::method] = "ping";
            request[jss::params][0u]["my_token"] = std::string{kUnlisted};
            BEAST_EXPECT(!http.post(to_string(request)).body.contains(kUnlisted));
            ++httpDispatched_;
        }
        {
            json::Value request{json::ValueType::Object};
            request[jss::method] = "ping";
            request[jss::params][0u][jss::tx_json] =
                std::format(R"({{"secret":"{}"}})", kTextInString);
            BEAST_EXPECT(!http.post(to_string(request)).body.contains(kTextInString));
            ++httpDispatched_;
        }
    }

    /**
     * Subscribes a webhook with a marker as its user and as its password, and
     * closes a ledger, so that the server posts to the webhook.
     *
     * @param env The environment that runs the server.
     * @param http The HTTP connection.
     * @param ws The WebSocket connection, which the form does not use.
     * @param webhook The stand-in server that receives the posts.
     * @return The `Authorization` header that the webhook must receive.
     */
    std::string
    subscribeAWebhook(
        jtx::Env& env,
        RawHttpConnection& http,
        RawWebSocket& ws,
        StandInHttpServer const& webhook)
    {
        auto const& paramsArray = form("HTTP params array");
        unsigned const version = rpc::kApiMaximumSupportedVersion;
        auto const label = std::format("subscribe v{} {} url", version, paramsArray.name);
        Marked entry;
        entry.serial = labels_.size();
        labels_.push_back(label);
        auto const user = marker(entry.serial, "top", "url_username");
        auto const password = marker(entry.serial, "top", "url_password");

        entry.params[jss::api_version] = version;
        entry.params[jss::url] = webhook.url();
        entry.params[jss::url_username] = user;
        entry.params[jss::url_password] = password;
        entry.params[jss::streams] = json::Value{json::ValueType::Array};
        entry.params[jss::streams].append("ledger");

        auto const reply = send(http, ws, paramsArray, "subscribe", {&entry, 1}, label);
        ++httpDispatched_;
        BEAST_EXPECTS(reply.contains(R"("status":"success")"), reply);

        // The closed ledger is a message of the `ledger` stream.
        env.close();
        return basicAuthorization(std::format("{}:{}", user, password));
    }

    void
    testEveryCommand()
    {
        testcase("No marker of a secret field is in a reply or in the trace log");

        using namespace jtx;

        // `stop` ends the server, so no later request gets a reply. Each other command returns
        // on a stand-alone server.
        static constexpr auto kExcluded = std::to_array<std::string_view>({rpc::method::kStop});

        std::vector<std::string_view> methods;
        for (auto const& name : rpc::getHandlerNames())
        {
            if (!std::ranges::contains(kExcluded, name.view()))
                methods.push_back(name.view());
        }
        // An empty table must not pass.
        BEAST_EXPECT(methods.size() >= 50);

        reset();
        std::size_t startupCommands = 0;

        // Receives each post of the webhook subscription.
        StandInHttpServer webhook;
        std::vector<StandInHttpServer::Request> posts;
        std::string login;

        std::string logs;
        {
            auto env = capturingEnv(
                *this, logs, beast::Severity::Trace, envconfig([&](std::unique_ptr<Config> cfg) {
                    // The test config is quiet, and a quiet server does not log a startup
                    // command.
                    cfg->setupControl(false, false, true);
                    for (auto const method : kFixedSet)
                    {
                        auto const entry = marked(
                            std::format("{} [rpc_startup]", method),
                            rpc::kApiMaximumSupportedVersion);
                        cfg->section(Sections::kRpcStartup)
                            .append(to_string(
                                flatRequest(std::string{method}, entry, jss::command),
                                json::SecretPolicy::RevealAll));
                        ++startupCommands;
                    }
                    return cfg;
                }));

            RawHttpConnection http{env};
            RawWebSocket ws{env};
            sweep(http, ws, methods);

            // A request at API version 3 with an object `id`, which the JSON-RPC 2.0 envelope
            // does not allow.
            for (auto const& form : forms())
            {
                unsigned const version = rpc::kApiMinimumSpecVersion;
                if (version < form.minVersion || version > form.maxVersion)
                    continue;
                auto const label = std::format("ping v{} {} object id", version, form.name);
                send(http, ws, form, "ping", markedEntries(label, version, form, true), label);
            }

            sweepOneSecretAtATime(http, ws, methods);

            commandLine(env);
            sendKnownLimits(http);

            // A webhook receives its login in the `Authorization` header and no secret in
            // a body.
            login = subscribeAWebhook(env, http, ws, webhook);
            posts = webhook.requests();
        }

        // The webhook received the message, with the login in the header only.
        BEAST_EXPECT(!posts.empty());
        for (auto const& received : posts)
        {
            BEAST_EXPECTS(received.authorization == login, received.authorization);
            search(received.body, "body of a webhook post");
        }

        search(logs, "trace log");

        // The capture holds a line for each request, so the search above was not of an
        // empty log.
        BEAST_EXPECT(occurrences(logs, "Startup RPC: ") == startupCommands);
        BEAST_EXPECT(startupCommands == kFixedSet.size());
        BEAST_EXPECT(occurrences(logs, "doRpcCommand:") >= httpDispatched_);
        BEAST_EXPECT(occurrences(logs, "Websocket received '") >= wsFrames_);
        BEAST_EXPECT(logs.contains(json::kSecretMask));

        // The two known limits. A change of either one shows here.
        BEAST_EXPECT(logs.contains(kUnlisted));
        BEAST_EXPECT(logs.contains(kTextInString));

        // The sweep ran: each command at each version in two forms or more.
        auto const versions = rpc::kApiBetaVersion - rpc::kApiMinimumSupportedVersion + 1;
        BEAST_EXPECT(bodies_ >= methods.size() * versions * 2);
        BEAST_EXPECT(httpDispatched_ >= methods.size() * versions);
        BEAST_EXPECT(wsFrames_ >= methods.size() * versions);
        BEAST_EXPECT(searched_ > bodies_);
        BEAST_EXPECTS(found_ == 0, std::format("{} markers found", found_));

        log << "SecretCanary: " << methods.size() << " commands, " << bodies_ << " bodies, "
            << labels_.size() << " marker sets, " << searched_ << " outputs searched, "
            << logs.size() << " bytes of log" << std::endl;
    }

    void
    testGeneratedKeys()
    {
        testcase("The client receives each generated key and the log holds none");

        using namespace jtx;

        struct Case
        {
            std::string_view method;
            std::string_view passphrase;
        };
        static constexpr auto kCases = std::to_array<Case>({
            {.method = rpc::method::kWalletPropose, .passphrase = ""},
            {.method = rpc::method::kWalletPropose, .passphrase = "a passphrase of the canary"},
            {.method = rpc::method::kValidationCreate, .passphrase = ""},
        });

        // The text of each key that a client received, with the label of its case and its name.
        std::vector<std::pair<std::string, std::string>> received;

        reset();

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Trace);
            RawHttpConnection http{env};
            RawWebSocket ws{env};

            for (auto const& c : kCases)
            {
                for (unsigned version = rpc::kApiMinimumSupportedVersion;
                     version <= rpc::kApiBetaVersion;
                     ++version)
                {
                    for (auto const& form : forms())
                    {
                        if (version < form.minVersion || version > form.maxVersion)
                            continue;

                        auto const label = std::format(
                            "{} v{} {}{}",
                            c.method,
                            version,
                            form.name,
                            c.passphrase.empty() ? "" : " with a passphrase");

                        Marked entry;
                        entry.params[jss::api_version] = version;
                        if (!c.passphrase.empty())
                            entry.params[jss::passphrase] = std::string{c.passphrase};
                        std::vector<Marked> const entries(form.entries, entry);

                        auto const reply = exchange(http, ws, form, std::string{c.method}, entries);

                        json::Value parsed;
                        if (!BEAST_EXPECTS(json::Reader{}.parse(reply, parsed), label))
                            continue;

                        // Each member of a result that is not public is a key. A member that
                        // the server adds to a result must join one of the two groups.
                        std::vector<std::pair<std::string, json::Value>> keys;
                        collectKeys(parsed, keys);

                        // Each command returns three keys for each entry.
                        BEAST_EXPECTS(
                            keys.size() == 3 * form.entries, std::format("{}: {}", label, reply));
                        for (auto const& [name, value] : keys)
                        {
                            auto const what = std::format("{} {}", label, name);
                            if (!BEAST_EXPECTS(value.isString(), what))
                                continue;
                            auto const text = value.asString();
                            BEAST_EXPECTS(text != json::kSecretMask && text.size() >= 16, what);
                            if (name == "master_seed" || name == "validation_seed")
                                BEAST_EXPECTS(text.starts_with('s'), what);
                            received.emplace_back(what, text);
                        }
                    }
                }
            }
        }

        // Each reply was logged, with its keys masked.
        BEAST_EXPECT(received.size() >= kCases.size() * 3 * 2);
        BEAST_EXPECT(logs.contains("HTTP Reply "));
        BEAST_EXPECT(logs.contains(json::kSecretMask));
        BEAST_EXPECT(!logs.contains("a passphrase of the canary"));
        for (auto const& [what, text] : received)
            BEAST_EXPECTS(!logs.contains(text), what);
    }

    void
    testCommandsReadARealSecret()
    {
        testcase("Each command that reads a secret works with a real one");

        using namespace jtx;

        // The seed of the master account as hex. kPassphrase and kSensitiveSeed are its other
        // two forms.
        static constexpr std::string_view kSeedHex = "DEDCE9CE67B451D852FD4E846FCDE31C";

        // The account of a transaction that the master account signs for.
        Account const alice{"alice"};
        auto const master = Account::kMaster.human();

        struct Case
        {
            std::string_view method;
            std::string_view field;
            std::string_view value;
            // Whether the request names the key type, which `seed` and `seed_hex` need to sign.
            bool keyType = false;
            // A member of the reply, and the start of its text, when the server read the secret.
            std::string_view member;
            std::string_view text;
            // The other members of the request, as the JSON text of an object. A member
            // `tx_json` replaces the transaction of the master account.
            std::string more = "{}";
        };
        auto const cases = std::to_array<Case>({
            {
                .method = rpc::method::kWalletPropose,
                .field = "passphrase",
                .value = kPassphrase,
                .member = "master_seed",
                .text = kSensitiveSeed,
            },
            {
                .method = rpc::method::kWalletPropose,
                .field = "seed",
                .value = kSensitiveSeed,
                .member = "master_seed_hex",
                .text = kSeedHex,
            },
            {
                .method = rpc::method::kWalletPropose,
                .field = "seed_hex",
                .value = kSeedHex,
                .member = "master_seed",
                .text = kSensitiveSeed,
            },
            {
                .method = rpc::method::kValidationCreate,
                .field = "secret",
                .value = kPassphrase,
                .member = "validation_seed",
                .text = kSensitiveSeed,
            },
            {
                .method = rpc::method::kSign,
                .field = "secret",
                .value = kPassphrase,
                .member = "tx_blob",
                .text = "",
            },
            {
                .method = rpc::method::kSubmit,
                .field = "secret",
                .value = kPassphrase,
                .member = "tx_blob",
                .text = "",
            },
            {
                .method = rpc::method::kSignFor,
                .field = "secret",
                .value = kPassphrase,
                .member = "tx_blob",
                .text = "",
                .more = std::format(
                    R"({{"account":"{}","tx_json":{{"TransactionType":"AccountSet","Account":"{}",)"
                    R"("Sequence":1,"Fee":"100","SigningPubKey":""}}}})",
                    master,
                    alice.human()),
            },
            {
                .method = rpc::method::kChannelAuthorize,
                .field = "secret",
                .value = kPassphrase,
                .member = "signature",
                .text = "",
                .more = std::format(R"({{"channel_id":"{:064}","amount":"1000"}})", 1),
            },
            {
                .method = rpc::method::kSign,
                .field = "passphrase",
                .value = kPassphrase,
                .keyType = true,
                .member = "tx_blob",
                .text = "",
            },
            {
                .method = rpc::method::kSign,
                .field = "seed",
                .value = kSensitiveSeed,
                .keyType = true,
                .member = "tx_blob",
                .text = "",
            },
            {
                .method = rpc::method::kSign,
                .field = "seed_hex",
                .value = kSeedHex,
                .keyType = true,
                .member = "tx_blob",
                .text = "",
            },
        });

        reset();
        {
            Env env{*this};
            env.fund(XRP(10000), alice);
            env.close();
            RawHttpConnection http{env};
            RawWebSocket ws{env};

            for (auto const& c : cases)
            {
                for (auto const& form : forms())
                {
                    // The request of a form with one entry has the secret where the
                    // handler reads it.
                    if (form.entries != 1)
                        continue;
                    auto const label = std::format("{} {} {}", c.method, form.name, c.field);

                    Marked entry;
                    entry.params[std::string{c.field}] = std::string{c.value};
                    if (c.keyType)
                        entry.params[jss::key_type] = "secp256k1";
                    auto& tx = entry.params[jss::tx_json] = json::Value{json::ValueType::Object};
                    tx[jss::TransactionType] = "AccountSet";
                    tx[jss::Account] = master;

                    json::Value more;
                    if (!BEAST_EXPECTS(
                            json::Reader{}.parse(c.more, more) && more.isObject(), label))
                        continue;
                    for (auto const& name : more.getMemberNames())
                        entry.params[name] = more[name];

                    auto const reply = exchange(http, ws, form, std::string{c.method}, {&entry, 1});

                    auto const what = std::format("{}: {}", label, reply);
                    BEAST_EXPECTS(
                        reply.contains(std::format(R"("{}":"{})", c.member, c.text)), what);
                    BEAST_EXPECTS(!reply.contains(R"("error")"), what);
                }
            }
        }
    }

    void
    testSubscribeReadsBothLoginPairs()
    {
        testcase("subscribe reads the login of a webhook from each pair of fields");

        using namespace jtx;

        reset();

        // One stand-in for each pair of login fields.
        StandInHttpServer current;
        StandInHttpServer deprecated;

        struct Login
        {
            std::string_view name;
            StandInHttpServer& server;
            json::StaticString const& user;
            json::StaticString const& password;
            Form const& form;
        };
        auto const logins = std::to_array<Login>({
            {
                .name = "url_username and url_password",
                .server = current,
                .user = jss::url_username,
                .password = jss::url_password,
                .form = form("HTTP params array"),
            },
            {
                .name = "username and password",
                .server = deprecated,
                .user = jss::username,
                .password = jss::password,
                .form = form("WebSocket"),
            },
        });

        {
            Env env{*this};
            RawHttpConnection http{env};
            RawWebSocket ws{env};

            for (auto const& login : logins)
            {
                Marked entry;
                entry.params[jss::url] = login.server.url();
                entry.params[login.user] = "canary-user";
                entry.params[login.password] = "canary-password";
                entry.params[jss::streams] = json::Value{json::ValueType::Array};
                entry.params[jss::streams].append("ledger");

                auto const reply = exchange(http, ws, login.form, "subscribe", {&entry, 1});
                BEAST_EXPECTS(
                    reply.contains(R"("status":"success")"),
                    std::format("{}: {}", login.name, reply));
            }

            // The closed ledger is a message of the `ledger` stream for each subscriber.
            env.close();
            for (auto const& login : logins)
            {
                auto const posts = login.server.requests();
                if (BEAST_EXPECTS(!posts.empty(), std::string{login.name}))
                {
                    BEAST_EXPECTS(
                        posts.front().authorization ==
                            basicAuthorization("canary-user:canary-password"),
                        std::format("{}: {}", login.name, posts.front().authorization));
                }
            }
        }
    }

public:
    void
    run() override
    {
        testEveryCommand();
        testGeneratedKeys();
        testCommandsReadARealSecret();
        testSubscribeReadsBothLoginPairs();
    }
};

BEAST_DEFINE_TESTSUITE(SecretCanary, rpc, xrpl);

}  // namespace xrpl::test
