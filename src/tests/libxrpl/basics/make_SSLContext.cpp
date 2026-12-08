#include <xrpl/basics/make_SSLContext.h>

#include <gtest/gtest.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>
#include <openssl/types.h>

#include <memory>
#include <string>

using namespace xrpl;

namespace {

struct SslDeleter
{
    void
    operator()(SSL* ssl) const
    {
        SSL_free(ssl);
    }
};
using Ssl = std::unique_ptr<SSL, SslDeleter>;

/**
 * Runs a TLS handshake between two contexts of makeSslContext over a memory BIO pair.
 *
 * @param clientGroups when not empty, the only groups the client offers.
 * @return the group the client negotiated, or empty when the handshake fails.
 */
std::string
negotiatedGroup(std::string const& clientGroups)
{
    auto const serverContext = makeSslContext("");
    auto const clientContext = makeSslContext("");
    Ssl const server(SSL_new(serverContext->native_handle()));
    Ssl const client(SSL_new(clientContext->native_handle()));
    if (!clientGroups.empty() && SSL_set1_groups_list(client.get(), clientGroups.c_str()) != 1)
        return {};

    BIO* serverBio = nullptr;
    BIO* clientBio = nullptr;
    if (BIO_new_bio_pair(&serverBio, 0, &clientBio, 0) != 1)
        return {};
    SSL_set_bio(server.get(), serverBio, serverBio);
    SSL_set_bio(client.get(), clientBio, clientBio);
    SSL_set_accept_state(server.get());
    SSL_set_connect_state(client.get());

    for (int round = 0; round != 16; ++round)
    {
        int const c = SSL_do_handshake(client.get());
        int const s = SSL_do_handshake(server.get());
        if (c == 1 && s == 1)
        {
            char const* name = SSL_get0_group_name(client.get());
            return name != nullptr ? name : "";
        }
    }
    return {};
}

}  // namespace

TEST(MakeSslContext, nodes_agree_on_ml_kem_1024)
{
    EXPECT_EQ(negotiatedGroup(""), "SecP384r1MLKEM1024");
}

TEST(MakeSslContext, client_with_only_p256_connects)
{
    EXPECT_EQ(negotiatedGroup("secp256r1"), "secp256r1");
}
