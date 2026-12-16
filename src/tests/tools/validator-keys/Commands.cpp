#include <tools/validator-keys/Commands.h>

#include <tools/validator-keys/Error.h>
#include <tools/validator-keys/Files.h>
#include <tools/validator-keys/ListSigning.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/scope.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <Fixtures.h>
#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/wait.h>

#ifdef __APPLE__
#include <crt_externs.h>
#endif
#include <sys/types.h>

#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <ios>
#include <istream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

namespace {

constexpr std::string_view kArgError = "Syntax error: Wrong number of arguments";
constexpr std::string_view kClockRange = "The system clock is outside the range of network time";
constexpr std::string_view kRevokedOperation =
    "Operation error: The specified master key has been revoked!";
constexpr std::string_view kForPublishers =
    "This token's signing key is ed25519: it is for sign_list --token-file; "
    "xrpld loads only secp256k1 validator tokens";
constexpr std::string_view kUpdateConfig = "Update xrpld.cfg";
constexpr std::string_view kAlsoUpdateConfig = "You also need to update the xrpld.cfg file";
constexpr std::string_view kSignListSource =
    "Syntax error: sign_list needs --token-file or --manifest-file, and not both";
constexpr std::string_view kAskSigning =
    "Sign the bytes above with the signing key and enter the signature, as hex or base64:\n";
constexpr std::string_view kWrongMasterKey = "the master key is not the expected key";

// The seconds from now to the expiration of the lists the tests sign.
constexpr std::uint32_t kOneHour = 3600;
// The most characters of one label of a DNS name.
constexpr std::size_t kMaxDnsLabel = 63;
// The longest domain block_line_wrapping tries.
constexpr std::size_t kLongestDomain = 128;
// The length of a file name the file system holds, while the name of the
// temporary file beside it is too long.
constexpr std::size_t kLongFileNameLength = 250;
// The number of keys that makes a list which fits the read limit, while its
// base64 blob does not.
constexpr std::size_t kLargeListKeys = 40'000;
// The hex characters of a signature one byte longer than the longest field a
// Serializer writes.
constexpr std::size_t kOversizedSignatureHex =
    2 * (std::size_t{Serializer::kMaxValueOfLengthFor3ByteHeader} + 1);

// What one command run produced.
struct Run
{
    int exitCode;
    std::string out;
    std::string err;
};

// What a test enters when a command asks for a signature: given the bytes the
// command printed, as hex, it returns the line for the command's stdin.
using Answer = std::function<std::string(std::string const& bytesHex)>;

// Signs hex-encoded bytes with the master key of @p holder, as a hardware
// signer does with the bytes a command prints. Returns the signature as hex.
[[nodiscard]] std::string
signHex(SigningKeys const& holder, std::string_view hex)
{
    auto const bytes = required(strUnHex(hex));
    return required(holder.sign(std::string(bytes.begin(), bytes.end())));
}

// The answer of whoever holds the master key of @p holder: its signature of
// the bytes, as hex. @p holder must outlive the answer.
[[nodiscard]] Answer
signedBy(SigningKeys const& holder)
{
    return [&holder](std::string const& bytesHex) { return signHex(holder, bytesHex); };
}

// A stdin that makes each line when it is asked for one, so a test can sign
// bytes the command has only just printed.
class LineSource final : public std::streambuf
{
private:
    std::function<std::string()> next_;
    std::string line_;

public:
    explicit LineSource(std::function<std::string()> next) : next_(std::move(next))
    {
    }

private:
    int_type
    underflow() override
    {
        line_ = std::format("{}\n", next_());
        setg(line_.data(), line_.data(), line_.data() + line_.size());
        return traits_type::to_int_type(line_.front());
    }
};

// Runs a command in this process. @p answers holds one for each signature the
// command asks for, in order; a command that asks for more gets an empty line.
[[nodiscard]] Expected<Run>
tryRun(
    std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::vector<Answer> const& answers)
{
    std::ostringstream out;
    std::ostringstream err;
    std::size_t asked = 0;
    // The bytes are the first line the command printed.
    LineSource source([&] {
        if (asked >= answers.size())
            return std::string();
        auto const printed = out.str();
        return answers[asked++](printed.substr(0, printed.find('\n')));
    });
    std::istream in(&source);
    auto const exitCode = runCommand(command, args, options, in, out, err);
    if (!exitCode)
        return std::unexpected(exitCode.error());
    return Run{.exitCode = *exitCode, .out = out.str(), .err = err.str()};
}

// Runs a command as tryRun does. An error of the command fails the test.
[[nodiscard]] Run
run(std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::vector<Answer> const& answers = {})
{
    return required(tryRun(command, args, options, answers));
}

[[nodiscard]] ToolOptions
optionsFor(std::filesystem::path const& keyFile)
{
    ToolOptions options;
    options.keyFile = keyFile;
    return options;
}

[[nodiscard]] bool
isOwnerOnly(std::filesystem::path const& file)
{
    namespace fs = std::filesystem;
    return (fs::status(file).permissions() & (fs::perms::group_all | fs::perms::others_all)) ==
        fs::perms::none;
}

[[nodiscard]] std::ptrdiff_t
entryCount(std::filesystem::path const& folder)
{
    namespace fs = std::filesystem;
    return std::distance(fs::directory_iterator(folder), fs::directory_iterator());
}

struct CommandsTest : ::testing::Test
{
    TempDir dir;
    ToolOptions options = optionsFor(dir.file("validator_keys.json"));

    [[nodiscard]] std::filesystem::path
    file(std::string const& name) const
    {
        return dir.file(name);
    }

    [[nodiscard]] static std::string
    commandError(
        std::string const& command,
        std::vector<std::string> const& args,
        ToolOptions const& toolOptions,
        std::vector<Answer> const& answers = {})
    {
        return errorOf([&] { return tryRun(command, args, toolOptions, answers); });
    }

    // Runs a command that the test needs to succeed and whose output it does
    // not read.
    static void
    mustRun(
        std::string const& command,
        std::vector<std::string> const& args,
        ToolOptions const& toolOptions,
        std::vector<Answer> const& answers = {})
    {
        ASSERT_EQ(run(command, args, toolOptions, answers).exitCode, EXIT_SUCCESS) << command;
    }

    [[nodiscard]] static SigningKeys
    loadKeys(ToolOptions const& toolOptions)
    {
        return required(loadKeyFile(toolOptions.keyFile));
    }

    // The base64 inside a [validator_token] or [validator_key_revocation] block.
    [[nodiscard]] static std::string
    blockBody(std::string_view text, std::string_view section);
};

std::string
CommandsTest::blockBody(std::string_view text, std::string_view section)
{
    auto const header = std::format("[{}]\n", section);
    auto const blockStart = text.find(header);
    if (blockStart == std::string_view::npos)
    {
        ADD_FAILURE() << std::format("no [{}] block in: {}", section, text);
        return {};
    }
    std::string body;
    for (auto rest = text.substr(blockStart + header.size()); !rest.empty();)
    {
        auto const lineEnd = rest.find('\n');
        auto const line = rest.substr(0, lineEnd);
        if (line.empty())
            break;
        body += line;
        rest = lineEnd == std::string_view::npos ? std::string_view() : rest.substr(lineEnd + 1);
    }
    return body;
}

// A key file made with create_keys before each test.
struct CommandsWithKeysTest : CommandsTest
{
    // In SetUp() and not in the constructor, because mustRun asserts.
    void
    SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, options));
    }
};

// A publisher's key file and a token of it that carries an ed25519 signing
// key, both made before each test.
struct CommandsWithPublisherTokenTest : CommandsTest
{
    ToolOptions const publisher = optionsFor(file("publisher.json"));
    std::filesystem::path const tokenFile = file("publisher-token.txt");
    // The options that write the token to its file.
    ToolOptions tokenOut = publisher;
    // The options that sign a list with the token.
    ToolOptions listSigner = publisher;

    CommandsWithPublisherTokenTest()
    {
        tokenOut.tokenKeyType = KeyType::Ed25519;
        tokenOut.outFile = tokenFile;
        listSigner.tokenFile = tokenFile;
    }

    // In SetUp() and not in the constructor, because mustRun asserts.
    void
    SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, publisher));
        ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, tokenOut));
    }
};

// The environment the spawned tool inherits.
[[nodiscard]] char**
inheritedEnvironment()
{
#ifdef __APPLE__
    return *_NSGetEnviron();
#else
    return environ;
#endif
}

// Runs the built validator-keys binary with @p args, its stdout and stderr
// written to files in @p dir, in @p environment when given, else in this
// process's environment. With @p answers the binary's stdin and stdout are
// pipes: the first line it prints is the bytes to sign, and each answer is
// one line of its stdin. Without them its stdin is empty.
[[nodiscard]] Run
runBinary(
    TempDir const& dir,
    std::vector<std::string> const& args,
    std::optional<std::vector<std::string>> const& environment = std::nullopt,
    std::vector<Answer> const& answers = {})
{
    std::filesystem::path const outFile = dir.file("cli-stdout.txt");
    std::filesystem::path const errFile = dir.file("cli-stderr.txt");
    std::string const binary = VALIDATOR_KEYS_BINARY;
    std::vector<std::string> arguments{binary};
    arguments.append_range(args);
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    std::ranges::transform(
        arguments, std::back_inserter(argv), [](std::string& argument) { return argument.data(); });
    argv.push_back(nullptr);
    std::vector<std::string> variables = environment.value_or(std::vector<std::string>());
    std::vector<char*> envp;
    envp.reserve(variables.size() + 1);
    std::ranges::transform(
        variables, std::back_inserter(envp), [](std::string& variable) { return variable.data(); });
    envp.push_back(nullptr);

    auto toTool = std::to_array<int>({-1, -1});
    auto fromTool = std::to_array<int>({-1, -1});
    auto const closeEnd = [](int& descriptor) {
        if (descriptor == -1)
            return;
        ::close(descriptor);
        descriptor = -1;
    };
    // Closes each end of the pipes that is still open.
    ScopeExit const closePipes{[&] {
        for (int* const end : {&toTool[0], &toTool[1], &fromTool[0], &fromTool[1]})
            closeEnd(*end);
    }};
    pid_t pid = 0;
    {
        posix_spawn_file_actions_t actions{};
        if (::posix_spawn_file_actions_init(&actions) != 0)
            Throw<std::runtime_error>("posix_spawn_file_actions_init failed");
        ScopeExit const destroyActions{[&] { ::posix_spawn_file_actions_destroy(&actions); }};
        if (answers.empty())
        {
            ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
            ::posix_spawn_file_actions_addopen(
                &actions, STDOUT_FILENO, outFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        }
        else
        {
            if (::pipe(toTool.data()) != 0 || ::pipe(fromTool.data()) != 0)
                Throw<std::runtime_error>("pipe failed");
            ::posix_spawn_file_actions_adddup2(&actions, toTool[0], STDIN_FILENO);
            ::posix_spawn_file_actions_adddup2(&actions, fromTool[1], STDOUT_FILENO);
            for (int const descriptor : {toTool[0], toTool[1], fromTool[0], fromTool[1]})
                ::posix_spawn_file_actions_addclose(&actions, descriptor);
        }
        ::posix_spawn_file_actions_addopen(
            &actions, STDERR_FILENO, errFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int const spawned = ::posix_spawn(
            &pid,
            binary.c_str(),
            &actions,
            nullptr,
            argv.data(),
            environment ? envp.data() : inheritedEnvironment());
        if (spawned != 0)
            Throw<std::runtime_error>(std::format("cannot spawn {}", binary));
    }

    std::string piped;
    if (!answers.empty())
    {
        closeEnd(toTool[0]);
        closeEnd(fromTool[1]);
        // Reads the tool's stdout up to a line end, or to its end.
        auto const readLine = [&] {
            char character = 0;
            while (::read(fromTool[0], &character, 1) == 1)
            {
                piped += character;
                if (character == '\n')
                    return;
            }
        };
        readLine();
        // A tool that printed no bytes line reads no signature: it has
        // refused, and a write to it could find the pipe closed.
        auto const bytes = piped.substr(0, piped.find('\n'));
        for (auto const& answer : answers)
        {
            if (bytes.empty())
                break;
            auto const line = std::format("{}\n", answer(bytes));
            std::ignore = ::write(toTool[1], line.data(), line.size());
        }
        closeEnd(toTool[1]);
        while (!piped.empty() && piped.size() < kMaxFileBytes)
        {
            auto const before = piped.size();
            readLine();
            if (piped.size() == before)
                break;
        }
        closeEnd(fromTool[0]);
    }

    int status = 0;
    if (::waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        Throw<std::runtime_error>(std::format("{} did not exit normally", binary));
    return {
        .exitCode = WEXITSTATUS(status),
        .out = answers.empty() ? required(readFile(outFile)) : piped,
        .err = required(readFile(errFile)),
    };
}

}  // namespace

TEST_F(CommandsTest, dispatch)
{
    EXPECT_EQ(commandError("unknown", {}, options), "Unknown command: unknown");
    EXPECT_EQ(commandError("create_keys", {"x"}, options), kArgError);
    EXPECT_EQ(commandError("sign_list", {}, options), kArgError);
    EXPECT_EQ(commandError("sign_list", {"a", "b"}, options), kArgError);
}

TEST_F(CommandsTest, parse_public_key)
{
    SigningKeys const external(KeyType::Ed25519);
    auto const& key = external.publicKey();
    EXPECT_EQ(parsePublicKey(toBase58(TokenType::NodePublic, key)), key);
    EXPECT_EQ(parsePublicKey(strHex(key)), key);
    EXPECT_EQ(parsePublicKey(base64Encode(key.data(), key.size())), key);
    EXPECT_EQ(errorOf([] { return parsePublicKey("abcd"); }), "Unable to parse public key: abcd");

    // A small-order Ed25519 key is refused in each encoding.
    PublicKey const weak(makeSlice(kEd25519SmallOrderPoints[0]));
    for (auto const& text : {
             toBase58(TokenType::NodePublic, weak),
             strHex(weak),
             base64Encode(weak.data(), weak.size()),
         })
    {
        EXPECT_EQ(
            errorOf([&] { return parsePublicKey(text); }),
            std::format("Unable to parse public key: {}", text));
    }
}

TEST_F(CommandsTest, create_keys)
{
    auto const result = run("create_keys", {}, options);
    EXPECT_EQ(result.exitCode, EXIT_SUCCESS);
    EXPECT_NE(
        result.out.find(std::format("Validator keys stored in {}", options.keyFile.string())),
        std::string::npos);
    EXPECT_NE(loadKeys(options).toJson()["secret_key"].asString(), "external");
    EXPECT_EQ(
        commandError("create_keys", {}, options),
        std::format("Refusing to overwrite existing key file: {}", options.keyFile.string()));
}

TEST_F(CommandsTest, create_external)
{
    SigningKeys const external(KeyType::Ed25519);
    auto const& key = external.publicKey();

    // A secp256k1 master key is written with its own key type.
    SigningKeys const secp(KeyType::Secp256k1);
    ToolOptions const secpOptions = optionsFor(file("external-secp256k1.json"));
    EXPECT_EQ(
        run("create_external", {toBase58(TokenType::NodePublic, secp.publicKey())}, secpOptions)
            .exitCode,
        EXIT_SUCCESS);
    json::Value written;
    ASSERT_TRUE(json::Reader().parse(required(readFile(secpOptions.keyFile)), written));
    EXPECT_EQ(written["key_type"].asString(), "secp256k1");
    auto const loadedSecp = loadKeys(secpOptions);
    EXPECT_EQ(loadedSecp.toJson()["secret_key"].asString(), "external");
    EXPECT_EQ(loadedSecp.publicKey(), secp.publicKey());
    EXPECT_EQ(publicKeyType(loadedSecp.publicKey()), KeyType::Secp256k1);

    auto badHex = strHex(key);
    badHex.insert(badHex.size() / 2, "n");
    EXPECT_EQ(
        commandError("create_external", {badHex}, options),
        std::format("Unable to parse public key: {}", badHex));
    auto const trailing = std::format("{}!", base64Encode(key.data(), key.size()));
    EXPECT_EQ(
        commandError("create_external", {trailing}, options),
        std::format("Unable to parse public key: {}", trailing));
    EXPECT_EQ(run("create_external", {strHex(key)}, options).exitCode, EXIT_SUCCESS);
    auto const loaded = loadKeys(options);
    EXPECT_EQ(loaded.toJson()["secret_key"].asString(), "external");
    EXPECT_EQ(loaded.publicKey(), key);
    EXPECT_EQ(
        commandError("create_external", {strHex(key)}, options),
        std::format("Refusing to overwrite existing key file: {}", options.keyFile.string()));
}

TEST_F(CommandsTest, create_token)
{
    EXPECT_EQ(
        commandError("create_token", {}, options),
        fileError("Failed to open file", options.keyFile, ENOENT));
    // A missing directory is reported as the missing key file, not as a lock failure.
    auto const inMissingDir = file("missing") / "k.json";
    EXPECT_EQ(
        commandError("create_token", {}, optionsFor(inMissingDir)),
        fileError("Failed to open file", inMissingDir, ENOENT));
    ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, options));

    auto const result = run("create_token", {}, options);
    EXPECT_EQ(result.exitCode, EXIT_SUCCESS);
    auto const token = required(loadValidatorToken({blockBody(result.out, "validator_token")}));
    auto const manifest = required(deserializeManifest(base64Decode(token.manifest)));
    EXPECT_EQ(manifest.sequence, 1u);
    EXPECT_EQ(
        required(manifest.signingKey), derivePublicKey(KeyType::Secp256k1, token.validationSecret));

    // Written to a file readable by the owner only, as an ed25519 token.
    ToolOptions toFile = options;
    toFile.tokenKeyType = KeyType::Ed25519;
    toFile.outFile = file("token.txt");
    EXPECT_NE(run("create_token", {}, toFile).out.find("written to"), std::string::npos);
    auto const written = required(loadTokenFile(*toFile.outFile));
    auto const writtenManifest = required(deserializeManifest(base64Decode(written.manifest)));
    EXPECT_EQ(
        required(writtenManifest.signingKey),
        derivePublicKey(KeyType::Ed25519, written.validationSecret));
    EXPECT_TRUE(isOwnerOnly(*toFile.outFile));
    EXPECT_EQ(loadKeys(options).sequence(), 2u);

    // A symlink is not written through.
    ToolOptions linked = options;
    linked.outFile = file("link.txt");
    std::filesystem::create_symlink(file("elsewhere.txt"), *linked.outFile);
    EXPECT_EQ(
        commandError("create_token", {}, linked),
        std::format("Refusing to write through a symlink: {}", linked.outFile->string()));
    EXPECT_EQ(loadKeys(options).sequence(), 2u);

    // The output may not replace the key file.
    ToolOptions aliased = options;
    aliased.outFile = options.keyFile;
    EXPECT_EQ(
        commandError("create_token", {}, aliased),
        std::format("--out names an input file: {}", options.keyFile.string()));
    EXPECT_EQ(loadKeys(options).sequence(), 2u);

    {
        auto const keyPair = generateKeyPair(KeyType::Ed25519, randomSeed());
        required(saveKeyFile(
            options.keyFile,
            SigningKeys(
                KeyType::Ed25519, keyPair.second, std::numeric_limits<std::uint32_t>::max() - 1)));
        EXPECT_EQ(commandError("create_token", {}, options), kExhausted);
    }
    ASSERT_NO_FATAL_FAILURE(mustRun("revoke_keys", {}, options));
    EXPECT_EQ(commandError("create_token", {}, options), kRevoked);
}

TEST_F(CommandsTest, external_token)
{
    // The holder stands in for the hardware holding the master key.
    SigningKeys const holder(KeyType::Ed25519);
    ASSERT_NO_FATAL_FAILURE(
        mustRun("create_external", {toBase58(TokenType::NodePublic, holder.publicKey())}, options));
    std::string const askMaster =
        "Sign the bytes above with the master key and enter the signature, as hex or base64:\n";
    // The token a command printed. The name is qualified: inside a TEST_F body, plain `Run` names
    // testing::Test::Run.
    auto const tokenOf = [](xrpl::tools::test::Run const& result) {
        return required(loadValidatorToken({blockBody(result.out, "validator_token")}));
    };

    // The command prints the bytes, asks on stderr and reads the signature,
    // as hex or as base64, with any line end.
    auto const hex = run("create_token", {}, options, {signedBy(holder)});
    EXPECT_EQ(hex.exitCode, EXIT_SUCCESS);
    EXPECT_EQ(hex.err, askMaster);
    EXPECT_EQ(required(deserializeManifest(base64Decode(tokenOf(hex).manifest))).sequence, 1u);
    auto const base64 =
        run("create_token",
            {},
            options,
            {
                [&](std::string const& bytes) {
                    auto const signature = required(strUnHex(signHex(holder, bytes)));
                    return std::format("  {}\r", base64Encode(signature.data(), signature.size()));
                },
            });
    EXPECT_EQ(required(deserializeManifest(base64Decode(tokenOf(base64).manifest))).sequence, 2u);

    // No signature, one that does not decode and one over other bytes make
    // no token and leave the key file as it was.
    auto const before = required(readFile(options.keyFile));
    EXPECT_EQ(commandError("create_token", {}, options), "No signature given");
    EXPECT_EQ(
        commandError(
            "create_token", {}, options, {[](std::string const&) { return "bad signature"; }}),
        "Invalid signature encoding");
    EXPECT_EQ(
        commandError("create_token", {}, options, {[&](std::string const&) {
                         return required(holder.sign("foo"));
                     }}),
        kBadManifest);
    EXPECT_EQ(readFile(options.keyFile), before);

    // A signing key held outside too: the bytes once, the master's signature
    // first, and a manifest without a secret, printed as base64 for a list
    // publisher's --manifest-file.
    SigningKeys const signingKey(KeyType::Ed25519);
    ToolOptions withSigningKey = options;
    withSigningKey.signingKey = signingKey.publicKey();
    auto const both =
        run("create_token", {}, withSigningKey, {signedBy(holder), signedBy(signingKey)});
    EXPECT_EQ(both.exitCode, EXIT_SUCCESS);
    EXPECT_EQ(both.err, std::format("{}{}", askMaster, kAskSigning));
    EXPECT_NE(both.out.find("--manifest-file"), std::string::npos);
    EXPECT_EQ(both.out.find('['), std::string::npos);
    {
        // The manifest is the last line the command printed.
        auto const output = trimWhitespace(both.out);
        auto const printed =
            required(deserializeManifest(base64Decode(output.substr(output.rfind('\n') + 1))));
        EXPECT_EQ(required(printed.signingKey), signingKey.publicKey());
        EXPECT_EQ(printed.sequence, 3u);
    }

    // The two signatures in each other's place, the current manifest's
    // signing key, and a key type for a key the tool does not make.
    SigningKeys const signingKey2(KeyType::Ed25519);
    EXPECT_EQ(
        commandError("create_token", {}, withSigningKey, {signedBy(holder), signedBy(signingKey)}),
        "The signing key is the current manifest's; a server rejects a manifest that reuses it");
    withSigningKey.signingKey = signingKey2.publicKey();
    EXPECT_EQ(
        commandError("create_token", {}, withSigningKey, {signedBy(signingKey2), signedBy(holder)}),
        kBadManifest);
    ToolOptions typed = withSigningKey;
    typed.tokenKeyType = KeyType::Ed25519;
    EXPECT_EQ(
        commandError("create_token", {}, typed),
        "Syntax error: --token-key-type does not apply with --signing-key");

    // With --out the manifest goes to the file as the base64 alone, and a
    // refused signature leaves no file.
    ToolOptions manifestOut = withSigningKey;
    manifestOut.outFile = file("manifest.txt");
    EXPECT_EQ(
        commandError("create_token", {}, manifestOut, {signedBy(holder), signedBy(holder)}),
        kBadManifest);
    EXPECT_FALSE(std::filesystem::exists(*manifestOut.outFile));
    EXPECT_NE(
        run("create_token", {}, manifestOut, {signedBy(holder), signedBy(signingKey2)})
            .out.find("The manifest written to"),
        std::string::npos);
    auto const manifest = required(loadManifestFile(*manifestOut.outFile));
    EXPECT_EQ(required(manifest.signingKey), signingKey2.publicKey());
    EXPECT_EQ(manifest.sequence, 4u);
    EXPECT_EQ(
        readFile(*manifestOut.outFile), std::format("{}\n", base64Encode(manifest.serialized)));

    // A master key in the key file signs for itself: only the signing key's
    // signature is asked for.
    ToolOptions own = optionsFor(file("own.json"));
    ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, own));
    own.signingKey = signingKey.publicKey();
    EXPECT_EQ(run("create_token", {}, own, {signedBy(signingKey)}).err, kAskSigning);

    // `set_domain` and `attest_domain` need the master secret.
    EXPECT_EQ(run("attest_domain", {}, options).out.find("No attestation is necessary"), 0u);
    EXPECT_EQ(commandError("set_domain", {"validator.example.com"}, options), kNoSecret);
    EXPECT_EQ(loadKeys(options).domain(), std::nullopt);

    // Revocation.
    EXPECT_EQ(
        commandError("revoke_keys", {}, options, {[&](std::string const&) {
                         return required(holder.sign("foo"));
                     }}),
        kBadManifest);
    EXPECT_FALSE(loadKeys(options).isRevoked());
    ToolOptions toFile = options;
    toFile.outFile = file("revocation.txt");
    EXPECT_EQ(commandError("revoke_keys", {}, toFile), "No signature given");
    EXPECT_FALSE(std::filesystem::exists(*toFile.outFile));
    auto const revoked = run("revoke_keys", {}, toFile, {signedBy(holder)});
    EXPECT_NE(revoked.err.find("This will revoke"), std::string::npos);
    EXPECT_NE(revoked.out.find("written to"), std::string::npos);
    EXPECT_NE(
        required(readFile(*toFile.outFile)).find("[validator_key_revocation]"), std::string::npos);
    EXPECT_TRUE(loadKeys(options).isRevoked());
    EXPECT_NE(
        run("revoke_keys", {}, options, {signedBy(holder)}).err.find("already been revoked"),
        std::string::npos);
    EXPECT_EQ(commandError("create_token", {}, options, {signedBy(holder)}), kRevoked);
}

TEST_F(CommandsTest, external_attest_domain_prints_up_to_signature)
{
    // A key file with an external master key and a domain.
    SigningKeys const holder(KeyType::Ed25519);
    auto keyFile = SigningKeys(holder.publicKey(), 0).toJson();
    ASSERT_EQ(keyFile["secret_key"].asString(), "external");
    keyFile["domain"] = "validator.example.com";
    writeFile(options.keyFile, keyFile.toStyledString());

    std::ostringstream out;
    std::ostringstream err;
    std::istringstream in;
    EXPECT_EQ(
        errorOf([&] { return runCommand("attest_domain", {}, options, in, out, err); }), kNoSecret);
    EXPECT_EQ(
        out.str(),
        std::format(
            "The domain attestation for validator {} is:\n\nattestation=\"",
            toBase58(TokenType::NodePublic, holder.publicKey())));
    EXPECT_EQ(err.str(), "");
}

// An exception of a library the tool calls ends the command with its message.
// A signature too long to serialize makes one.
TEST_F(CommandsTest, library_exception_exits_with_its_message)
{
    SigningKeys const holder(KeyType::Ed25519);
    std::string const key = options.keyFile.string();
    ASSERT_EQ(
        runBinary(dir, {"--keyfile", key, "create_external", strHex(holder.publicKey())}).exitCode,
        EXIT_SUCCESS);

    Answer const oversized = [](std::string const&) {
        return std::string(kOversizedSignatureHex, '0');
    };
    auto const result =
        runBinary(dir, {"--keyfile", key, "create_token"}, std::nullopt, {oversized});
    EXPECT_EQ(result.exitCode, EXIT_FAILURE);
    EXPECT_TRUE(result.err.ends_with("addEncoded: length is too large to encode\n")) << result.err;
    EXPECT_FALSE(loadKeys(options).toJson().isMember("manifest"));
}

TEST_F(CommandsWithKeysTest, output_failure)
{
    std::ostringstream out;
    out.setstate(std::ios::badbit);
    std::ostringstream err;
    std::istringstream in;
    EXPECT_EQ(
        errorOf([&] { return runCommand("create_token", {}, options, in, out, err); }),
        "Cannot write the output");
}

TEST_F(CommandsWithKeysTest, out_prepared_before_state)
{
    // An --out the tool cannot write fails before the key file changes.
    ToolOptions unwritable = options;
    unwritable.outFile = file("missing/token.txt");
    auto const keyFile = required(readFile(options.keyFile));
    EXPECT_EQ(
        commandError("create_token", {}, unwritable),
        fileError("Cannot write output file", *unwritable.outFile, ENOENT));
    EXPECT_EQ(readFile(options.keyFile), keyFile);

    // A directory at --out fails first too: the temporary file beside it
    // could be written, and only the rename over it would fail.
    ToolOptions directory = options;
    directory.outFile = file("out-dir");
    std::filesystem::create_directory(*directory.outFile);
    EXPECT_EQ(
        commandError("create_token", {}, directory),
        fileError("Cannot write output file", *directory.outFile, EISDIR));
    EXPECT_EQ(readFile(options.keyFile), keyFile);

    // With a master key held outside, the same failure comes before the
    // tool asks for a signature.
    SigningKeys const holder(KeyType::Ed25519);
    ToolOptions const external = optionsFor(file("external.json"));
    ASSERT_NO_FATAL_FAILURE(mustRun(
        "create_external", {toBase58(TokenType::NodePublic, holder.publicKey())}, external));
    ToolOptions externalOut = external;
    externalOut.outFile = unwritable.outFile;
    bool asked = false;
    EXPECT_EQ(
        commandError("create_token", {}, externalOut, {[&](std::string const& bytes) {
                         asked = true;
                         return signHex(holder, bytes);
                     }}),
        fileError("Cannot write output file", *unwritable.outFile, ENOENT));
    EXPECT_FALSE(asked);
    EXPECT_EQ(loadKeys(external).sequence(), 0u);
}

TEST_F(CommandsTest, save_key_file)
{
    namespace fs = std::filesystem;
    SigningKeys const first(KeyType::Ed25519);
    SigningKeys const second(KeyType::Ed25519);

    // Missing directories are made; the file is owner-only and reads back.
    auto const nested = fs::path(file("a/b/validator_keys.json"));
    required(saveKeyFile(nested, first));
    EXPECT_TRUE(isOwnerOnly(nested));
    EXPECT_EQ(required(loadKeyFile(nested)).toJson(), first.toJson());
    required(saveKeyFile(nested, second));
    EXPECT_EQ(required(loadKeyFile(nested)).toJson(), second.toJson());
    EXPECT_EQ(entryCount(nested.parent_path()), 1);

    // The parent path is a file.
    auto const blocked = nested / "keys.json";
    EXPECT_EQ(
        errorOf([&] { return saveKeyFile(blocked, first); }),
        std::format("Cannot create directory: {}", nested.string()));

    // The target is a directory.
    auto const directory = fs::path(file("dir"));
    fs::create_directory(directory);
    EXPECT_EQ(
        errorOf([&] { return saveKeyFile(directory, first); }),
        fileError("Cannot write key file", directory, EISDIR));

    // The target is a symlink: rename would leave the linked file unchanged.
    auto const linked = fs::path(file("linked.json"));
    fs::create_symlink(nested, linked);
    EXPECT_EQ(
        errorOf([&] { return saveKeyFile(linked, first); }),
        std::format("Refusing to write through a symlink: {}", linked.string()));

    // A bare file name is written in the working directory.
    {
        auto const workingDirectory = fs::current_path();
        std::string error;
        {
            fs::current_path(dir.path());
            ScopeExit const restoreDirectory{[&] {
                std::error_code restoreError;
                fs::current_path(workingDirectory, restoreError);
            }};
            error = errorOf([&] { return saveKeyFile("bare.json", first); });
        }
        EXPECT_EQ(error, "");
        EXPECT_EQ(required(loadKeyFile(file("bare.json"))).toJson(), first.toJson());
    }

    // A write the file size limit stops fails with its reason, as root too,
    // and leaves the previous file and no temporary file.
    {
        rlimit before{};
        ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &before), 0);
        std::string error;
        {
            auto const handler = std::signal(SIGXFSZ, SIG_IGN);
            ScopeExit const restoreLimit{[&] {
                ::setrlimit(RLIMIT_FSIZE, &before);
                std::signal(SIGXFSZ, handler);
            }};
            rlimit const limited{.rlim_cur = 1, .rlim_max = before.rlim_max};
            ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &limited), 0);
            error = errorOf([&] { return saveKeyFile(nested, first); });
        }
        EXPECT_EQ(error, fileError("Cannot write key file", nested, EFBIG));
        EXPECT_EQ(required(loadKeyFile(nested)).toJson(), second.toJson());
        EXPECT_EQ(entryCount(nested.parent_path()), 1);
    }

    // A write that fails leaves the previous file and no temporary file;
    // skipped as root, which writes into a 0500 directory regardless.
    if (::geteuid() != 0)
    {
        {
            auto const folder = nested.parent_path();
            fs::permissions(folder, fs::perms::owner_read | fs::perms::owner_exec);
            ScopeExit const restorePermissions{[&] {
                std::error_code restoreError;
                fs::permissions(folder, fs::perms::owner_all, restoreError);
            }};
            EXPECT_EQ(
                errorOf([&] { return saveKeyFile(nested, first); }),
                fileError("Cannot write key file", nested, EACCES));
        }
        EXPECT_EQ(required(loadKeyFile(nested)).toJson(), second.toJson());
        EXPECT_EQ(entryCount(nested.parent_path()), 1);
    }
}

TEST_F(CommandsTest, create_key_file)
{
    namespace fs = std::filesystem;
    SigningKeys const first(KeyType::Ed25519);
    SigningKeys const second(KeyType::Ed25519);

    auto const keyFile = fs::path(file("new/validator_keys.json"));
    required(createKeyFile(keyFile, first));
    EXPECT_TRUE(isOwnerOnly(keyFile));
    EXPECT_EQ(
        errorOf([&] { return createKeyFile(keyFile, second); }),
        std::format("Refusing to overwrite existing key file: {}", keyFile.string()));
    EXPECT_EQ(required(loadKeyFile(keyFile)).toJson(), first.toJson());
    // The directory made for the key file is its owner's alone, and no
    // temporary file stays in it.
    EXPECT_EQ(fs::status(keyFile.parent_path()).permissions(), fs::perms::owner_all);
    EXPECT_EQ(entryCount(keyFile.parent_path()), 1);

    // A directory at the path is refused.
    auto const directory = fs::path(file("new/dir"));
    fs::create_directory(directory);
    EXPECT_EQ(
        errorOf([&] { return createKeyFile(directory, second); }),
        std::format("Refusing to overwrite existing key file: {}", directory.string()));

    // A file that takes the name after the check is not replaced.
    {
        auto const raced = fs::path(file("new/raced.json"));
        auto temp = required(TempFile::create(raced, "key file", FileMode::OwnerOnly));
        required(temp.write("new"));
        writeFile(raced, "taken");
        EXPECT_EQ(
            errorOf([&] { return temp.commitNew(); }),
            std::format("Refusing to overwrite existing key file: {}", raced.string()));
        EXPECT_EQ(readFile(raced), "taken");
    }

    // A link that fails for another reason than a taken name is reported:
    // here the temporary file is gone.
    {
        auto const lost = fs::path(file("lost/key.json"));
        fs::create_directory(lost.parent_path());
        auto temp = required(TempFile::create(lost, "key file", FileMode::OwnerOnly));
        required(temp.write("new"));
        fs::remove(*fs::directory_iterator(lost.parent_path()));
        EXPECT_EQ(
            errorOf([&] { return temp.commitNew(); }),
            fileError("Cannot write key file", lost, ENOENT));
        EXPECT_FALSE(fs::exists(lost));
    }

    // A rename that fails is reported the same way.
    {
        auto const lost = fs::path(file("renamed/key.json"));
        fs::create_directory(lost.parent_path());
        auto temp = required(TempFile::create(lost, "key file", FileMode::OwnerOnly));
        required(temp.write("new"));
        fs::remove(*fs::directory_iterator(lost.parent_path()));
        EXPECT_EQ(
            errorOf([&] { return temp.commit(); }),
            fileError("Cannot write key file", lost, ENOENT));
        EXPECT_FALSE(fs::exists(lost));
    }
    EXPECT_EQ(entryCount(keyFile.parent_path()), 3);

    // A symlink at the path is refused, even one to no file.
    auto const dangling = fs::path(file("dangling.json"));
    fs::create_symlink(file("nowhere.json"), dangling);
    EXPECT_EQ(
        errorOf([&] { return createKeyFile(dangling, first); }),
        std::format("Refusing to overwrite existing key file: {}", dangling.string()));
    EXPECT_FALSE(fs::exists(file("nowhere.json")));

    // A name the file system holds but the temporary name beside it exceeds
    // fails with its reason, as root too, and creates no file.
    auto const longName = fs::path(file(std::string(kLongFileNameLength, 'k')));
    EXPECT_EQ(
        errorOf([&] { return createKeyFile(longName, first); }),
        fileError("Cannot write key file", longName, ENAMETOOLONG));
    EXPECT_FALSE(fs::exists(longName));

    if (::geteuid() != 0)
    {
        auto const sealed = fs::path(file("sealed"));
        fs::create_directory(sealed);
        fs::permissions(sealed, fs::perms::owner_read | fs::perms::owner_exec);
        ScopeExit const restorePermissions{[&] {
            std::error_code restoreError;
            fs::permissions(sealed, fs::perms::owner_all, restoreError);
        }};
        EXPECT_EQ(
            errorOf([&] { return createKeyFile(sealed / "keys.json", first); }),
            fileError("Cannot write key file", sealed / "keys.json", EACCES));
    }
}

TEST_F(CommandsTest, default_key_file)
{
    std::filesystem::path const home = dir.path();
    auto const keyFile = home / ".xrpld" / "validator-keys.json";
    auto const legacy = home / ".ripple" / "validator-keys.json";
    EXPECT_EQ(defaultKeyFile(home), keyFile);

    std::filesystem::create_directories(legacy.parent_path());
    writeFile(legacy, "{}");
    EXPECT_EQ(defaultKeyFile(home), legacy);

    std::filesystem::create_directories(keyFile.parent_path());
    writeFile(keyFile, "{}");
    EXPECT_EQ(defaultKeyFile(home), keyFile);
}

TEST_F(CommandsWithKeysTest, revoke_keys)
{
    // An unwritable output path fails before the keys are revoked.
    ToolOptions unwritable = options;
    unwritable.outFile = file("missing/revocation.txt");
    EXPECT_EQ(
        commandError("revoke_keys", {}, unwritable),
        fileError("Cannot write output file", *unwritable.outFile, ENOENT));
    EXPECT_FALSE(loadKeys(options).isRevoked());

    // The revocation goes to the output file.
    ToolOptions toFile = options;
    toFile.outFile = file("revocation.txt");
    auto const first = run("revoke_keys", {}, toFile);
    EXPECT_NE(first.err.find("This will revoke"), std::string::npos);
    EXPECT_NE(first.out.find("written to"), std::string::npos);
    EXPECT_NE(
        required(readFile(*toFile.outFile)).find("[validator_key_revocation]"), std::string::npos);
    EXPECT_TRUE(loadKeys(options).isRevoked());

    auto const again = run("revoke_keys", {}, options);
    EXPECT_NE(again.err.find("already been revoked"), std::string::npos);
    EXPECT_NE(again.out.find("[validator_key_revocation]"), std::string::npos);
    EXPECT_EQ(commandError("set_domain", {"validator.example.com"}, options), kRevokedOperation);
    EXPECT_EQ(commandError("attest_domain", {}, options), kRevokedOperation);
    EXPECT_NE(run("sign", {"data"}, options).err.find("have been revoked"), std::string::npos);
}

TEST_F(CommandsWithKeysTest, revocation_loads)
{
    // The printed revocation revokes the master key in a server's manifest cache.
    auto const masterKey = loadKeys(options).publicKey();
    auto const printed = run("revoke_keys", {}, options);
    auto revocation = required(
        deserializeManifest(base64Decode(blockBody(printed.out, "validator_key_revocation"))));
    EXPECT_TRUE(revocation.revoked());
    EXPECT_EQ(revocation.masterKey, masterKey);

    ManifestCache cache;
    EXPECT_EQ(
        cache.applyManifest(std::move(revocation), ManifestRateLimitCapPolicy::Uncapped),
        ManifestDisposition::Accepted);
    EXPECT_TRUE(cache.revoked(masterKey));
}

TEST_F(CommandsWithKeysTest, domain)
{
    EXPECT_NE(run("show_manifest", {"hex"}, options).out.find("unavailable"), std::string::npos);
    EXPECT_NE(run("clear_domain", {}, options).out.find("already cleared"), std::string::npos);
    // An empty domain clears the domain, as `clear_domain` does.
    EXPECT_EQ(run("set_domain", {""}, options).out, "The domain name was already cleared!\n");

    auto const set = run("set_domain", {"validator.example.com"}, options);
    EXPECT_NE(set.out.find("has been set to: validator.example.com"), std::string::npos);
    EXPECT_NE(set.out.find("attestation=\""), std::string::npos);
    EXPECT_NE(set.out.find("[validator_token]"), std::string::npos);
    EXPECT_NE(
        run("set_domain", {"validator.example.com"}, options).out.find("already set"),
        std::string::npos);
    // Each attestation printed is the master key's signature over the attestation data.
    auto const loaded = loadKeys(options);
    for (auto const& out : {set.out, run("attest_domain", {}, options).out})
    {
        std::string const open = "attestation=\"";
        auto const begin = out.find(open);
        ASSERT_NE(begin, std::string::npos) << out;
        auto const end = out.find('"', begin + open.size());
        ASSERT_NE(end, std::string::npos) << out;
        auto const signature =
            required(strUnHex(out.substr(begin + open.size(), end - begin - open.size())));
        EXPECT_TRUE(
            verify(loaded.publicKey(), makeSlice(loaded.attestationData()), makeSlice(signature)))
            << out;
    }
    EXPECT_NE(run("show_manifest", {"base64"}, options).out.find("(Base64)"), std::string::npos);
    EXPECT_NE(run("show_manifest", {}, options).out.find("(Base64)"), std::string::npos);
    EXPECT_NE(run("show_manifest", {"hex"}, options).out.find("(Hex)"), std::string::npos);
    EXPECT_NE(run("clear_domain", {}, options).out.find("has been cleared"), std::string::npos);
    ASSERT_NO_FATAL_FAILURE(mustRun("set_domain", {"validator.example.com"}, options));
    EXPECT_EQ(run("set_domain", {""}, options).out.find("The domain name has been cleared.\n"), 0u);
    EXPECT_FALSE(loadKeys(options).domain());
    EXPECT_EQ(commandError("set_domain", {"-bad.example"}, options), kDomainFormat);

    auto const keyPair = generateKeyPair(KeyType::Ed25519, randomSeed());
    required(saveKeyFile(
        options.keyFile,
        SigningKeys(
            KeyType::Ed25519, keyPair.second, std::numeric_limits<std::uint32_t>::max() - 1)));
    EXPECT_EQ(commandError("set_domain", {"other.example.com"}, options), kExhausted);
}

TEST_F(CommandsWithKeysTest, ed25519_token_is_for_publishers)
{
    ToolOptions ed25519 = options;
    ed25519.tokenKeyType = KeyType::Ed25519;
    auto const created = run("create_token", {}, ed25519).out;
    EXPECT_EQ(created.find(kUpdateConfig), std::string::npos) << created;
    EXPECT_NE(created.find(kForPublishers), std::string::npos) << created;
    EXPECT_NE(created.find("[validator_token]"), std::string::npos) << created;

    // A secp256k1 token keeps the xrpld.cfg instructions.
    ToolOptions secp256k1 = options;
    secp256k1.tokenKeyType = KeyType::Secp256k1;
    auto const createdSecp = run("create_token", {}, secp256k1).out;
    EXPECT_NE(createdSecp.find(kUpdateConfig), std::string::npos) << createdSecp;
    EXPECT_EQ(createdSecp.find(kForPublishers), std::string::npos) << createdSecp;

    // `set_domain` makes a secp256k1 token, as `create_token` does by default.
    auto const domainSecp = run("set_domain", {"other.example.com"}, options).out;
    EXPECT_NE(domainSecp.find(kUpdateConfig), std::string::npos) << domainSecp;
    EXPECT_NE(domainSecp.find(kAlsoUpdateConfig), std::string::npos) << domainSecp;
    EXPECT_EQ(domainSecp.find(kForPublishers), std::string::npos) << domainSecp;
}

TEST_F(CommandsWithKeysTest, block_line_wrapping)
{
    // An ed25519 token's body length depends on the domain length alone; the
    // first domain whose body fills whole 72-character lines is printed
    // without an empty line inside the block.
    ToolOptions ed25519 = options;
    ed25519.tokenKeyType = KeyType::Ed25519;

    constexpr std::string_view suffix = ".example.com";
    constexpr std::size_t shortestDomain = suffix.size() + 1;
    std::string out;
    std::string body;
    for (std::size_t length = shortestDomain; length <= kLongestDomain; ++length)
    {
        // Labels of 'a' of at most kMaxDnsLabel characters joined by '.',
        // never an empty label.
        std::string domain;
        for (std::size_t remaining = length - suffix.size(); remaining > 0;)
        {
            std::size_t label = std::min(kMaxDnsLabel, remaining);
            if (remaining - label == 1)
                --label;
            domain.append(label, 'a');
            remaining -= label;
            if (remaining > 0)
            {
                domain.push_back('.');
                --remaining;
            }
        }
        domain += suffix;
        ASSERT_EQ(domain.size(), length);

        auto const set = run("set_domain", {domain}, ed25519);
        ASSERT_EQ(set.exitCode, EXIT_SUCCESS) << domain;
        body = blockBody(set.out, "validator_token");
        if (!body.empty() && body.size() % kBlockLineLength == 0)
        {
            out = set.out;
            break;
        }
    }
    ASSERT_FALSE(out.empty()) << std::format(
        "no domain length from {} to {} gives a body of whole lines",
        shortestDomain,
        kLongestDomain);

    std::string lines;
    for (std::size_t offset = 0; offset < body.size(); offset += kBlockLineLength)
    {
        std::format_to(std::back_inserter(lines), "{}\n", body.substr(offset, kBlockLineLength));
    }
    auto const expected = std::format(
        "# validator public key: {}\n\n[validator_token]\n{}\n",
        toBase58(TokenType::NodePublic, loadKeys(options).publicKey()),
        lines);

    auto const header = out.find("# validator public key: ");
    ASSERT_NE(header, std::string::npos) << out;
    EXPECT_EQ(out.substr(header), expected);
}

TEST_F(CommandsWithKeysTest, ed25519_token_file_is_for_publishers)
{
    ToolOptions toFile = options;
    toFile.tokenKeyType = KeyType::Ed25519;
    toFile.outFile = file("token.txt");
    auto const out = run("create_token", {}, toFile).out;
    auto const written = out.find("written to");
    ASSERT_NE(written, std::string::npos) << out;
    EXPECT_NE(out.find(kForPublishers, written), std::string::npos) << out;
    EXPECT_EQ(out.find(kUpdateConfig), std::string::npos) << out;
    EXPECT_NE(required(readFile(*toFile.outFile)).find("[validator_token]"), std::string::npos);
}

TEST_F(CommandsWithKeysTest, sign)
{
    EXPECT_EQ(
        commandError("sign", {""}, options), "Syntax error: Must specify data string to sign");
    auto const loaded = loadKeys(options);
    EXPECT_EQ(
        run("sign", {"data"}, options).out, std::format("{}\n", required(loaded.sign("data"))));
}

TEST_F(CommandsWithKeysTest, key_type_of_a_new_key_file)
{
    // Without the option the master key is ed25519.
    EXPECT_EQ(publicKeyType(loadKeys(options).publicKey()), KeyType::Ed25519);

    // A secp256k1 master key makes tokens, attests a domain and is revoked.
    auto secp256k1 = optionsFor(file("secp256k1.json"));
    secp256k1.keyType = KeyType::Secp256k1;
    ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, secp256k1));
    EXPECT_EQ(publicKeyType(loadKeys(secp256k1).publicKey()), KeyType::Secp256k1);
    secp256k1.keyType.reset();
    auto const token = required(
        loadValidatorToken({blockBody(run("create_token", {}, secp256k1).out, "validator_token")}));
    auto const manifest = required(deserializeManifest(base64Decode(token.manifest)));
    EXPECT_TRUE(manifest.verify());
    EXPECT_EQ(manifest.masterKey, loadKeys(secp256k1).publicKey());
    ASSERT_NO_FATAL_FAILURE(mustRun("set_domain", {"validator.example.com"}, secp256k1));
    EXPECT_NE(run("attest_domain", {}, secp256k1).out.find("attestation=\""), std::string::npos);
    ASSERT_NO_FATAL_FAILURE(mustRun("revoke_keys", {}, secp256k1));
    EXPECT_TRUE(loadKeys(secp256k1).isRevoked());
}

TEST_F(CommandsTest, token_sequence_of_a_new_key_file)
{
    // The last sequence that leaves room for one token below the revocation.
    auto last = options;
    last.tokenSequence = std::numeric_limits<std::uint32_t>::max() - 2;
    ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, last));
    EXPECT_EQ(loadKeys(last).sequence(), std::numeric_limits<std::uint32_t>::max() - 2);
    ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, last));
    EXPECT_EQ(loadKeys(last).sequence(), std::numeric_limits<std::uint32_t>::max() - 1);

    auto external = optionsFor(file("external.json"));
    external.tokenSequence = 7;
    ASSERT_NO_FATAL_FAILURE(
        mustRun("create_external", {strHex(randomKeyPair(KeyType::Ed25519).first)}, external));
    EXPECT_EQ(loadKeys(external).sequence(), 7u);
}

TEST_F(CommandsWithKeysTest, show_manifest_names_the_manifests_sequence)
{
    // The encoding is checked before the key file has a manifest.
    EXPECT_EQ(commandError("show_manifest", {"other"}, options), "Unknown encoding 'other'");

    ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, options));
    EXPECT_TRUE(run("show_manifest", {}, options).out.starts_with("Manifest #1 (Base64):\n"));
    ASSERT_NO_FATAL_FAILURE(mustRun("revoke_keys", {}, options));
    EXPECT_TRUE(
        run("show_manifest", {"hex"}, options).out.starts_with("Manifest #4294967295 (Hex):\n"));
}

TEST_F(CommandsWithKeysTest, sign_list_refuses_a_document_verify_list_cannot_read)
{
    auto signer = options;
    signer.tokenKeyType = KeyType::Ed25519;
    signer.outFile = file("token.txt");
    ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, signer));

    // Keys without manifests, so the list fits the read limit and its
    // base64 blob does not.
    std::string entries;
    for (std::size_t count = 0; count < kLargeListKeys; ++count)
    {
        std::format_to(
            std::back_inserter(entries),
            R"({}{{"validation_public_key":"{}"}})",
            entries.empty() ? "" : ",",
            strHex(randomKeyPair(KeyType::Ed25519).first));
    }
    auto const list = file("large.json");
    writeFile(
        list,
        std::format(
            R"({{"sequence":1,"expiration":{},"validators":[{}]}})",
            required(netClockNow()) + kOneHour,
            entries));
    auto large = optionsFor(options.keyFile);
    large.tokenFile = file("token.txt");
    large.outFile = file("large-signed.json");
    EXPECT_EQ(
        commandError("sign_list", {list.string()}, large),
        std::format("The signed list is larger than {} bytes", kMaxFileBytes));
    EXPECT_FALSE(std::filesystem::exists(*large.outFile));
}

TEST_F(CommandsWithPublisherTokenTest, list_commands)
{
    auto const master = loadKeys(publisher).publicKey();

    // Three lists with rising sequences, over the same validators.
    auto const validators = makeValidators(2);
    auto const now = required(netClockNow());
    auto const unsignedList = file("unsigned.json");
    auto const unsignedList2 = file("unsigned2.json");
    auto const unsignedList3 = file("unsigned3.json");
    writeFile(unsignedList, unsignedListText(validators, 2'026'091'301, now + kOneHour));
    writeFile(unsignedList2, unsignedListText(validators, 2'026'091'302, now + kOneHour));
    writeFile(unsignedList3, unsignedListText(validators, 2'026'091'303, now + kOneHour));

    EXPECT_EQ(commandError("sign_list", {unsignedList.string()}, publisher), kSignListSource);

    // Sign to a file readable by everyone, then verify with every check on.
    ToolOptions signer = listSigner;
    signer.outFile = file("vl.json");
    EXPECT_NE(
        run("sign_list", {unsignedList.string()}, signer).out.find("written to"),
        std::string::npos);
    EXPECT_EQ(
        std::filesystem::status(*signer.outFile).permissions() &
            std::filesystem::perms::others_read,
        std::filesystem::perms::others_read);

    ToolOptions verifier = optionsFor(publisher.keyFile);
    verifier.validatorsFile = unsignedList;
    verifier.expectedKey = master;
    auto const verified = run("verify_list", {signer.outFile->string()}, verifier);
    EXPECT_EQ(verified.exitCode, EXIT_SUCCESS) << verified.out;
    {
        ToolOptions wrong = verifier;
        wrong.expectedKey = SigningKeys(KeyType::Ed25519).publicKey();
        auto const refused = run("verify_list", {signer.outFile->string()}, wrong);
        EXPECT_EQ(refused.exitCode, EXIT_FAILURE);
        EXPECT_TRUE(reportsError(required(parseJson(refused.out)), kWrongMasterKey)) << refused.out;
    }
    {
        // Without --validators the list is verified without a roster to compare.
        ToolOptions noRoster = verifier;
        noRoster.validatorsFile.reset();
        auto const result = run("verify_list", {signer.outFile->string()}, noRoster);
        EXPECT_EQ(result.exitCode, EXIT_SUCCESS) << result.out;
    }

    // To stdout without --out.
    {
        auto const result = run("sign_list", {unsignedList.string()}, listSigner);
        json::Reader reader;
        json::Value signedList;
        ASSERT_TRUE(reader.parse(result.out, signedList)) << result.out;
        EXPECT_EQ(signedList[jss::public_key].asString(), strHex(master));
    }

    // Version 2, the next list appended in place; after a key rotation the
    // document under the older manifest is refused.
    ToolOptions version2Signer = signer;
    version2Signer.listVersion = kListVersion2;
    version2Signer.outFile = file("vl2.json");
    ASSERT_NO_FATAL_FAILURE(mustRun("sign_list", {unsignedList.string()}, version2Signer));
    version2Signer.appendFile = version2Signer.outFile;
    EXPECT_EQ(run("sign_list", {unsignedList2.string()}, version2Signer).exitCode, EXIT_SUCCESS);
    {
        auto const result = run("verify_list", {version2Signer.outFile->string()}, verifier);
        EXPECT_EQ(result.exitCode, EXIT_SUCCESS) << result.out;
        json::Reader reader;
        json::Value report;
        ASSERT_TRUE(reader.parse(result.out, report)) << result.out;
        EXPECT_EQ(report["blobs"].size(), 2u);
    }
    {
        ToolOptions rotated = tokenOut;
        rotated.outFile = file("publisher-token-2.txt");
        ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, rotated));
        ToolOptions append = version2Signer;
        append.tokenFile = rotated.outFile;
        append.appendFile = version2Signer.outFile;
        append.outFile = file("vl2c.json");
        EXPECT_EQ(commandError("sign_list", {unsignedList3.string()}, append), kOlderManifest);
    }

    // Output paths that cannot be opened, inputs that cannot be read.
    {
        ToolOptions bad = signer;
        bad.outFile = file("missing/vl.json");
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, bad),
            fileError("Cannot write output file", *bad.outFile, ENOENT));

        // A failed command leaves an existing output as it was.
        bad.outFile = file("kept.json");
        writeFile(*bad.outFile, "previous");
        EXPECT_EQ(
            commandError("sign_list", {file("missing.json").string()}, bad),
            fileError("Failed to open file", file("missing.json"), ENOENT));
        EXPECT_EQ(readFile(*bad.outFile), "previous");
        for (auto const& entry : std::filesystem::directory_iterator(bad.outFile->parent_path()))
        {
            EXPECT_FALSE(entry.path().filename().string().starts_with("kept.json."))
                << entry.path();
        }

        // The output may not replace the token it signs with.
        bad.outFile = tokenFile;
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, bad),
            std::format("--out names an input file: {}", tokenFile.string()));
    }
    EXPECT_EQ(
        commandError("verify_list", {file("missing.json").string()}, verifier),
        fileError("Failed to open file", file("missing.json"), ENOENT));
    writeFile(file("not.json"), "nope\n");
    EXPECT_EQ(
        commandError("verify_list", {file("not.json").string()}, verifier),
        std::format("Not a JSON document: {}", file("not.json").string()));

    // Tokens that cannot sign a list: an invalid manifest, a secret of another key.
    auto const writeToken = [&](std::filesystem::path const& path, ValidatorToken const& token) {
        writeFile(path, std::format("[validator_token]\n{}\n", tokenToBase64(token)));
    };
    auto const secret = generateSecretKey(KeyType::Ed25519, randomSeed());
    {
        ToolOptions badManifest = signer;
        badManifest.tokenFile = file("bad-manifest-token.txt");
        writeToken(
            *badManifest.tokenFile, ValidatorToken{.manifest = "AAAA", .validationSecret = secret});
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, badManifest),
            "The token's manifest is not valid");

        // A manifest that deserializes but whose master signature does not verify.
        auto const forger = generateKeyPair(KeyType::Ed25519, randomSeed());
        auto const signing = generateKeyPair(KeyType::Ed25519, randomSeed());
        auto const forged =
            makeManifest(forger.first, randomSecretKey(), signing.first, signing.second, 1);
        ASSERT_TRUE(deserializeManifest(forged));
        ToolOptions unverified = signer;
        unverified.tokenFile = file("unverified-token.txt");
        writeToken(
            *unverified.tokenFile,
            ValidatorToken{.manifest = base64Encode(forged), .validationSecret = signing.second});
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, unverified),
            "The token's manifest is not valid");

        // A revocation carries no signing key.
        auto const revocation = required(SigningKeys(KeyType::Ed25519, forger.second, 0).revoke());
        ASSERT_TRUE(required(deserializeManifest(base64Decode(revocation))).verify());
        ToolOptions revoked = signer;
        revoked.tokenFile = file("revocation-token.txt");
        writeToken(
            *revoked.tokenFile, ValidatorToken{.manifest = revocation, .validationSecret = secret});
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, revoked),
            "The token's manifest is not valid");
        ToolOptions wrongSecret = signer;
        wrongSecret.tokenFile = file("wrong-secret-token.txt");
        writeToken(
            *wrongSecret.tokenFile,
            ValidatorToken{
                .manifest = required(loadTokenFile(tokenFile)).manifest,
                .validationSecret = secret,
            });
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, wrongSecret),
            "The token's secret does not match its manifest");
    }
}

TEST_F(CommandsWithPublisherTokenTest, sign_list_refuses_expired_list)
{
    // An external signing key delegated by a second master key.
    ToolOptions const delegator = optionsFor(file("delegator.json"));
    ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, delegator));
    SigningKeys const external(KeyType::Ed25519);
    ToolOptions delegate = delegator;
    delegate.signingKey = external.publicKey();
    delegate.outFile = file("manifest.txt");
    ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, delegate, {signedBy(external)}));

    auto const validators = makeValidators(2);
    auto const now = required(netClockNow());
    auto const current = file("current.json");
    auto const stale = file("expired.json");
    writeFile(current, unsignedListText(validators, 1, now + kOneHour));
    writeFile(stale, unsignedListText(validators, 2, now - 1));

    ToolOptions signer = listSigner;
    signer.outFile = file("vl.json");
    EXPECT_EQ(commandError("sign_list", {stale.string()}, signer), kExpiredList);
    EXPECT_FALSE(std::filesystem::exists(*signer.outFile));

    // The list is refused before the tool asks the signing key's holder.
    ToolOptions hardware = optionsFor(delegator.keyFile);
    hardware.manifestFile = delegate.outFile;
    hardware.outFile = file("vl-external.json");
    bool asked = false;
    EXPECT_EQ(
        commandError("sign_list", {stale.string()}, hardware, {[&](std::string const& bytes) {
                         asked = true;
                         return signHex(external, bytes);
                     }}),
        kExpiredList);
    EXPECT_FALSE(asked);
    EXPECT_FALSE(std::filesystem::exists(*hardware.outFile));

    // A version 2 document holding a current list refuses an expired one appended.
    ToolOptions version2Signer = listSigner;
    version2Signer.listVersion = kListVersion2;
    version2Signer.outFile = file("vl2.json");
    ASSERT_EQ(run("sign_list", {current.string()}, version2Signer).exitCode, EXIT_SUCCESS);
    version2Signer.appendFile = version2Signer.outFile;
    version2Signer.outFile = file("vl2b.json");
    EXPECT_EQ(commandError("sign_list", {stale.string()}, version2Signer), kExpiredList);
    EXPECT_FALSE(std::filesystem::exists(*version2Signer.outFile));
}

// Network time counts seconds from 2000 in 32 bits, so it ends in 2136.
TEST_F(CommandsTest, net_clock_range)
{
    using namespace std::chrono;
    system_clock::time_point const year1970{};
    EXPECT_EQ(errorOf([&] { return netClockNow(year1970); }), kClockRange);
    EXPECT_EQ(errorOf([&] { return netClockNow(year1970 + years{170}); }), kClockRange);
    EXPECT_EQ(required(netClockNow(year1970 + kEpochOffset)), 0u);
}

// Each command that reads the time refuses a clock outside network time.
TEST_F(CommandsWithPublisherTokenTest, list_commands_refuse_a_clock_before_2000)
{
    // An external signing key delegated by the publisher's master key.
    SigningKeys const external(KeyType::Ed25519);
    ToolOptions delegate = publisher;
    delegate.signingKey = external.publicKey();
    delegate.outFile = file("manifest.txt");
    ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, delegate, {signedBy(external)}));
    ToolOptions hardware = optionsFor(publisher.keyFile);
    hardware.manifestFile = delegate.outFile;

    auto const list = file("unsigned.json");
    writeFile(list, unsignedListText(makeValidators(2), 1, required(netClockNow()) + kOneHour));

    auto const errorIn1970 = [&](std::string const& command, ToolOptions const& toolOptions) {
        std::ostringstream out;
        std::ostringstream err;
        std::istringstream in;
        return errorOf([&] {
            return runCommand(command, {list.string()}, toolOptions, in, out, err, [] {
                return std::chrono::system_clock::time_point{};
            });
        });
    };
    EXPECT_EQ(errorIn1970("sign_list", listSigner), kClockRange);
    EXPECT_EQ(errorIn1970("sign_list", hardware), kClockRange);
    EXPECT_EQ(errorIn1970("verify_list", publisher), kClockRange);
}

TEST_F(CommandsTest, external_list_signing)
{
    ToolOptions const publisher = optionsFor(file("publisher.json"));
    ASSERT_NO_FATAL_FAILURE(mustRun("create_keys", {}, publisher));

    // The master key delegates to a signing key it never holds; that key's
    // holder then signs each list.
    SigningKeys const external(KeyType::Ed25519);
    ToolOptions delegate = publisher;
    delegate.signingKey = external.publicKey();
    delegate.outFile = file("manifest.txt");
    ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, delegate, {signedBy(external)}));

    auto const validators = makeValidators(2);
    auto const now = required(netClockNow());
    auto const unsignedList = file("unsigned.json");
    auto const unsignedList2 = file("unsigned2.json");
    auto const unsignedList3 = file("unsigned3.json");
    writeFile(unsignedList, unsignedListText(validators, 2'026'091'301, now + kOneHour));
    writeFile(unsignedList2, unsignedListText(validators, 2'026'091'302, now + kOneHour));
    writeFile(unsignedList3, unsignedListText(validators, 2'026'091'303, now + kOneHour));

    // A list is signed with a token or with a manifest, and not with both.
    ToolOptions hardware = optionsFor(publisher.keyFile);
    hardware.manifestFile = delegate.outFile;
    ToolOptions both = hardware;
    both.tokenFile = file("token.txt");
    EXPECT_EQ(commandError("sign_list", {unsignedList.string()}, both), kSignListSource);

    // The bytes the tool asks a signature for are the list's.
    hardware.outFile = file("vl.json");
    std::string asked;
    auto const signedList =
        run("sign_list",
            {unsignedList.string()},
            hardware,
            {
                [&](std::string const& bytes) {
                    asked = bytes;
                    return signHex(external, bytes);
                },
            });
    EXPECT_EQ(signedList.exitCode, EXIT_SUCCESS);
    EXPECT_EQ(asked, strHex(makeSlice(required(loadUnsignedList(unsignedList)).bytes)));
    EXPECT_EQ(signedList.err, kAskSigning);

    // No signature and the master key's signature write no list.
    hardware.outFile = file("vl-refused.json");
    EXPECT_EQ(commandError("sign_list", {unsignedList.string()}, hardware), "No signature given");
    auto const master = loadKeys(publisher);
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, hardware, {signedBy(master)}),
        "The signature does not verify under the manifest's signing key");
    EXPECT_FALSE(std::filesystem::exists(*hardware.outFile));
    hardware.outFile = file("vl.json");

    ToolOptions aliasedManifest = hardware;
    aliasedManifest.outFile = *hardware.manifestFile;
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, aliasedManifest, {signedBy(external)}),
        std::format("--out names an input file: {}", hardware.manifestFile->string()));
    ToolOptions aliasedList = hardware;
    aliasedList.outFile = unsignedList;
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, aliasedList, {signedBy(external)}),
        std::format("--out names an input file: {}", unsignedList.string()));
    ToolOptions verifier = optionsFor(publisher.keyFile);
    verifier.validatorsFile = unsignedList;
    EXPECT_EQ(run("verify_list", {hardware.outFile->string()}, verifier).exitCode, EXIT_SUCCESS);

    // A version 2 append under the same manifest works; after a rotation the
    // document under the older manifest is refused.
    ToolOptions version2Signer = hardware;
    version2Signer.listVersion = kListVersion2;
    version2Signer.outFile = file("vl2.json");
    ASSERT_NO_FATAL_FAILURE(
        mustRun("sign_list", {unsignedList.string()}, version2Signer, {signedBy(external)}));
    version2Signer.appendFile = version2Signer.outFile;
    version2Signer.outFile = file("vl2b.json");
    ASSERT_NO_FATAL_FAILURE(
        mustRun("sign_list", {unsignedList2.string()}, version2Signer, {signedBy(external)}));
    EXPECT_EQ(
        run("verify_list", {version2Signer.outFile->string()}, verifier).exitCode, EXIT_SUCCESS);
    {
        ToolOptions rotated = publisher;
        rotated.outFile = file("token.txt");
        ASSERT_NO_FATAL_FAILURE(mustRun("create_token", {}, rotated));
        ToolOptions append = version2Signer;
        append.manifestFile.reset();
        append.tokenFile = rotated.outFile;
        append.appendFile = version2Signer.outFile;
        append.outFile = file("vl2c.json");
        EXPECT_EQ(commandError("sign_list", {unsignedList3.string()}, append), kOlderManifest);
    }

    // A revoked manifest signs nothing.
    SigningKeys revokedKeys(KeyType::Ed25519);
    ToolOptions revoked = optionsFor(publisher.keyFile);
    revoked.manifestFile = file("revoked-manifest.txt");
    writeFile(*revoked.manifestFile, std::format("{}\n", required(revokedKeys.revoke())));
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, revoked, {signedBy(external)}),
        "The manifest is revoked");
}

TEST_F(CommandsTest, cli)
{
    constexpr int usageExitCode = 2;
    auto const version = runBinary(dir, {"--version"});
    EXPECT_EQ(version.exitCode, EXIT_SUCCESS);
    EXPECT_NE(version.out.find("validator-keys version"), std::string::npos);

    auto const help = runBinary(dir, {"--help"});
    EXPECT_EQ(help.exitCode, EXIT_SUCCESS);
    EXPECT_NE(help.out.find("Commands:"), std::string::npos);
    EXPECT_NE(help.out.find("  sign_list <unsigned list>\n"), std::string::npos);

    auto const noCommand = runBinary(dir, {});
    EXPECT_EQ(noCommand.exitCode, usageExitCode);
    EXPECT_NE(noCommand.err.find("Commands:"), std::string::npos);

    auto const bogus = runBinary(dir, {"--bogus"});
    EXPECT_EQ(bogus.exitCode, usageExitCode);
    EXPECT_NE(bogus.err.find("validator-keys: unrecognised option '--bogus'"), std::string::npos)
        << bogus.err;

    auto const badNumber = runBinary(dir, {"--list-version", "x", "sign_list", "l"});
    EXPECT_EQ(badNumber.exitCode, usageExitCode);
    EXPECT_NE(badNumber.err.find("list-version"), std::string::npos) << badNumber.err;

    auto const usage = [&](std::vector<std::string> const& args, std::string_view message) {
        auto const result = runBinary(dir, args);
        EXPECT_EQ(result.exitCode, usageExitCode) << result.err;
        EXPECT_EQ(result.err, std::format("{}\n", message));
    };
    std::string const key = options.keyFile.string();
    usage({"--keyfile", key, "unknown"}, "Unknown command: unknown");
    usage({"--keyfile", key, "create_keys", "x"}, "Syntax error: Wrong number of arguments");
    usage({"--keyfile", key, "--token-key-type", "foo", "create_token"}, "Unknown key type: foo");
    usage({"--list-version", "3", "sign_list", "l"}, "Unknown list version: 3");
    for (auto const* version : {"1", "2"})
    {
        auto const known = runBinary(dir, {"--list-version", version, "sign_list", "l"});
        EXPECT_EQ(known.exitCode, usageExitCode);
        EXPECT_EQ(known.err, std::format("{}\n", kSignListSource));
    }
    usage(
        {"--keyfile", key, "--token-sequence", "4294967294", "create_keys"},
        "The token sequence is too high for another token: 4294967294");
    usage(
        {"--keyfile", key, "--token-sequence", "1", "create_token"},
        "Syntax error: --token-sequence does not apply to create_token");
    usage(
        {"--keyfile", key, "create_token", "--signing-key", "nope"},
        "Unable to parse public key: nope");
    usage(
        {
            "--keyfile",
            key,
            "create_keys",
            "--signing-key",
            strHex(randomKeyPair(KeyType::Ed25519).first),
        },
        "Syntax error: --signing-key does not apply to create_keys");
    usage({"--keyfile", key, "--key-type", "uov", "create_keys"}, "Unknown key type: uov");
    // Of two refused values the first is reported, and an unknown command
    // before either.
    usage(
        {"--keyfile", key, "--key-type", "foo", "--token-sequence", "4294967295", "create_keys"},
        "Unknown key type: foo");
    usage(
        {"--keyfile", key, "--signing-key", "x", "--token-key-type", "foo", "create_token"},
        "Unable to parse public key: x");
    usage({"--keyfile", key, "--key-type", "foo", "nope"}, "Unknown command: nope");
    {
        auto const typed = runBinary(
            dir, {"--keyfile", file("typed.json"), "--key-type", "secp256k1", "create_keys"});
        EXPECT_EQ(typed.exitCode, EXIT_SUCCESS) << typed.err;
        EXPECT_EQ(
            publicKeyType(required(loadKeyFile(file("typed.json"))).publicKey()),
            KeyType::Secp256k1);
    }
    usage(
        {
            "--keyfile",
            key,
            "--token-key-type",
            "ed25519",
            "create_token",
            "--signing-key",
            strHex(randomKeyPair(KeyType::Ed25519).first),
        },
        "Syntax error: --token-key-type does not apply with --signing-key");
    usage(
        {"--keyfile", key, "--key-type", "ed25519", "create_token"},
        "Syntax error: --key-type does not apply to create_token");
    usage(
        {"--keyfile", key, "attest_domain", "--out", "o"},
        "Syntax error: --out does not apply to attest_domain");
    usage(
        {"verify_list", "l", "--token-file", "t"},
        "Syntax error: --token-file does not apply to verify_list");
    usage(
        {"verify_list", "l", "--keyfile", key},
        "Syntax error: --keyfile does not apply to verify_list");
    usage(
        {"--keyfile", key, "--token-key-type", "secp256k1", "create_keys"},
        "Syntax error: --token-key-type does not apply to create_keys");
    EXPECT_FALSE(std::filesystem::exists(options.keyFile));

    // A command that uses the key file needs HOME or --keyfile.
    auto const noHome = runBinary(dir, {"create_keys"}, std::vector<std::string>{"PATH=/usr/bin"});
    EXPECT_EQ(noHome.exitCode, usageExitCode);
    EXPECT_EQ(noHome.err, "HOME is not set; give --keyfile\n");
    auto const emptyHome =
        runBinary(dir, {"create_keys"}, std::vector<std::string>{"PATH=/usr/bin", "HOME="});
    EXPECT_EQ(emptyHome.exitCode, usageExitCode);
    EXPECT_EQ(emptyHome.err, "HOME is not set; give --keyfile\n");

    // Without --keyfile the key file is the default one under HOME.
    auto const home = std::filesystem::path(file("home"));
    auto const withHome = runBinary(
        dir,
        {"create_keys"},
        std::vector<std::string>{"PATH=/usr/bin", std::format("HOME={}", home.string())});
    EXPECT_EQ(withHome.exitCode, EXIT_SUCCESS) << withHome.err;
    EXPECT_EQ(
        withHome.out.find(
            std::format(
                "Validator keys stored in {}", (home / ".xrpld" / "validator-keys.json").string())),
        0u);
    EXPECT_FALSE(required(loadKeyFile(home / ".xrpld" / "validator-keys.json")).isRevoked());

    // A refused command exits 1.
    auto const missing = runBinary(dir, {"--keyfile", key, "create_token"});
    EXPECT_EQ(missing.exitCode, EXIT_FAILURE);
    EXPECT_EQ(missing.err, std::format("{}\n", fileError("Failed to open file", key, ENOENT)));
}

// Every call xrpld-publisher makes, in its argument order, and the output it
// parses from each.
TEST_F(CommandsTest, publisher_contract)
{
    auto const call = [&](std::vector<std::string> const& args) {
        auto result = runBinary(dir, args);
        EXPECT_EQ(result.exitCode, EXIT_SUCCESS) << result.err;
        return result;
    };
    auto const shownManifest = [&](std::string const& keyFile) {
        auto const out = call({"--keyfile", keyFile, "show_manifest", "base64"}).out;
        auto const manifestStart = out.find("Manifest #");
        EXPECT_NE(manifestStart, std::string::npos) << out;
        return out.substr(manifestStart, out.find("\n\n", manifestStart) - manifestStart);
    };
    auto const jsonOf = [](std::string const& text) { return required(parseJson(text)); };

    // `init` and `create-validator` with a key file the tool keeps.
    std::string const key = file("key.json");
    call({"--keyfile", key, "create_keys"});
    call({
        "--keyfile",
        key,
        "create_token",
        "--token-key-type",
        "ed25519",
        "--out",
        file("token.txt"),
    });
    EXPECT_NE(required(readFile(file("token.txt"))).find("[validator_token]\n"), std::string::npos);
    EXPECT_TRUE(shownManifest(key).starts_with("Manifest #1 "));
    call({"--keyfile", key, "set_domain", "example.com"});
    auto const attest = call({"--keyfile", key, "attest_domain"}).out;
    EXPECT_NE(attest.find("attestation=\""), std::string::npos) << attest;

    // A key made elsewhere whose manifest in use has sequence 10.
    std::string const migrated = file("migrated.json");
    call({"--keyfile", migrated, "--token-sequence", "10", "create_keys"});
    call({
        "--keyfile",
        migrated,
        "create_token",
        "--token-key-type",
        "ed25519",
        "--out",
        file("migrated-token.txt"),
    });
    EXPECT_TRUE(shownManifest(migrated).starts_with("Manifest #11 "));

    // `sign` and `verify` with the token file.
    auto const validators = makeValidators(2);
    auto const now = required(netClockNow());
    std::string const blob = file("unsigned.json");
    std::string const blob2 = file("unsigned2.json");
    writeFile(blob, unsignedListText(validators, 2'026'120'401, now + kOneHour));
    writeFile(blob2, unsignedListText(validators, 2'026'120'402, now + kOneHour));
    call({"sign_list", blob, "--token-file", file("token.txt"), "--out", file("signed.json")});
    call({
        "sign_list",
        blob,
        "--token-file",
        file("token.txt"),
        "--list-version",
        "2",
        "--out",
        file("signed-v2.json"),
    });
    call({
        "sign_list",
        blob2,
        "--token-file",
        file("token.txt"),
        "--list-version",
        "2",
        "--append",
        file("signed-v2.json"),
        "--out",
        file("signed-v2b.json"),
    });

    auto const master = required(loadKeyFile(key)).publicKey();
    auto const roster = file("roster.json");
    auto const masterHex = [](ValidatorToken const& validator) {
        return strHex(required(deserializeManifest(base64Decode(validator.manifest))).masterKey);
    };
    writeFile(
        roster,
        std::format(
            R"({{"sequence":1,"expiration":1,"validators":[)"
            R"({{"validation_public_key":"{}"}},{{"validation_public_key":"{}"}}]}})",
            masterHex(validators[0]),
            masterHex(validators[1])));
    for (auto const& signedFile : {file("signed.json"), file("signed-v2b.json")})
    {
        auto const report = jsonOf(runBinary(
                                       dir,
                                       {
                                           "verify_list",
                                           signedFile,
                                           "--validators",
                                           roster,
                                           "--expected-key",
                                           strHex(master),
                                       })
                                       .out);
        EXPECT_TRUE(report["ok"].asBool()) << report.toStyledString();
        EXPECT_TRUE(report["errors"].isArray());
        EXPECT_EQ(report["public_key"].asString(), strHex(master));
        EXPECT_TRUE(report["signing_key"].isString());
        EXPECT_TRUE(report["manifest_sequence"].isIntegral());
        EXPECT_TRUE(report["version"].isIntegral());
        for (auto const& entry : report["blobs"])
        {
            EXPECT_TRUE(entry["sequence"].isIntegral());
            EXPECT_EQ(entry["validators"].asUInt(), validators.size());
            EXPECT_TRUE(entry["expiration"].isIntegral());
            EXPECT_FALSE(entry["expired"].asBool());
        }
    }
    auto const wrongKey = runBinary(
        dir,
        {
            "verify_list",
            file("signed.json"),
            "--expected-key",
            strHex(derivePublicKey(KeyType::Ed25519, randomSecretKey())),
        });
    auto const wrongKeyReport = jsonOf(wrongKey.out);
    EXPECT_FALSE(wrongKeyReport["ok"].asBool());
    EXPECT_TRUE(reportsError(wrongKeyReport, kWrongMasterKey)) << wrongKey.out;

    // `init` with a hardware master and a hardware signing key.
    auto const [hardwareMaster, hardwareMasterSecret] = randomKeyPair(KeyType::Ed25519);
    auto const [hardwareSigning, hardwareSigningSecret] = randomKeyPair(KeyType::Ed25519);
    std::string const hardwareKeyFile = file("hw-key.json");
    call({"--keyfile", hardwareKeyFile, "create_external", strHex(hardwareMaster)});
    EXPECT_EQ(
        jsonOf(required(readFile(hardwareKeyFile)))["public_key"].asString(),
        toBase58(TokenType::NodePublic, hardwareMaster));
    // A hardware key's part: it signs the bytes the tool printed.
    auto const signerFor = [](PublicKey const& key, SecretKey const& secret) {
        return [=](std::string const& bytesHex) {
            return signatureHex(makeSlice(required(strUnHex(bytesHex))), key, secret);
        };
    };
    auto const signedCall = [&](std::vector<std::string> const& args,
                                std::vector<Answer> const& answers) {
        auto result = runBinary(dir, args, std::nullopt, answers);
        EXPECT_EQ(result.exitCode, EXIT_SUCCESS) << result.err;
        return result;
    };
    signedCall(
        {
            "--keyfile",
            hardwareKeyFile,
            "create_token",
            "--signing-key",
            strHex(hardwareSigning),
            "--out",
            file("manifest.txt"),
        },
        {
            signerFor(hardwareMaster, hardwareMasterSecret),
            signerFor(hardwareSigning, hardwareSigningSecret),
        });
    auto const hardwareManifest =
        deserializeManifest(base64Decode(trimWhitespace(required(readFile(file("manifest.txt"))))));
    ASSERT_TRUE(hardwareManifest);
    EXPECT_EQ(hardwareManifest->masterKey, hardwareMaster);
    EXPECT_EQ(hardwareManifest->signingKey, hardwareSigning);

    // `sign` with the hardware signing key.
    signedCall(
        {
            "sign_list",
            blob,
            "--manifest-file",
            file("manifest.txt"),
            "--out",
            file("signed-hw.json"),
        },
        {signerFor(hardwareSigning, hardwareSigningSecret)});
    auto const hardwareReport = jsonOf(
        runBinary(
            dir, {"verify_list", file("signed-hw.json"), "--expected-key", strHex(hardwareMaster)})
            .out);
    EXPECT_TRUE(hardwareReport["ok"].asBool()) << hardwareReport.toStyledString();

    // `init` with a hardware master and a signing key the tool generates.
    std::string const secondHardwareKeyFile = file("hw-key2.json");
    call({"--keyfile", secondHardwareKeyFile, "create_external", strHex(hardwareMaster)});
    signedCall(
        {
            "--keyfile",
            secondHardwareKeyFile,
            "--token-key-type",
            "ed25519",
            "create_token",
            "--out",
            file("token2.txt"),
        },
        {signerFor(hardwareMaster, hardwareMasterSecret)});
    EXPECT_NE(
        required(readFile(file("token2.txt"))).find("[validator_token]\n"), std::string::npos);

    // `revoke` with the hardware master, and with no signature.
    auto const unsignedRevoke = runBinary(dir, {"--keyfile", secondHardwareKeyFile, "revoke_keys"});
    EXPECT_EQ(unsignedRevoke.exitCode, EXIT_FAILURE);
    EXPECT_NE(unsignedRevoke.err.find("No signature given\n"), std::string::npos);
    signedCall(
        {"--keyfile", secondHardwareKeyFile, "revoke_keys", "--out", file("hw-revocation.txt")},
        {signerFor(hardwareMaster, hardwareMasterSecret)});
    EXPECT_NE(
        required(readFile(file("hw-revocation.txt"))).find("[validator_key_revocation]\n"),
        std::string::npos);

    // `revoke` with the key file the tool keeps.
    call({"--keyfile", key, "revoke_keys", "--out", file("revocation.txt")});
    EXPECT_NE(
        required(readFile(file("revocation.txt"))).find("[validator_key_revocation]\n"),
        std::string::npos);
}

}  // namespace xrpl::tools::test
