#pragma once

#include <test/jtx/envconfig.h>

#include <xrpld/core/Config.h>

#include <xrpl/config/Constants.h>

#include <tests/libxrpl/helpers/ThrowingNodeStore.h>

#include <memory>

namespace xrpl::test {

/**
 * @brief A throwing node store backend type that also builds Env configurations.
 *
 * An Env configured with config() keeps its nodes in a memory backend, and every read of that
 * backend throws while the object is armed.
 *
 * @note Declare the object before the Env that uses it, so that it outlives the Env.
 */
class ThrowingNodeStore final : public ThrowingBackendFactory
{
public:
    /**
     * @brief Make an Env configuration keep its nodes in a backend of this type.
     *
     * The node database keeps a cache in front of the backend. A test that must read an object
     * it stored earlier from the backend needs the cache age at zero, so that a sweep of the node
     * database drops every cached object that nothing else holds. This function sets it, and
     * the backend stores a copy of each object for the same reason. A test that arms the object
     * before it stores anything does not depend on either.
     *
     * @param cfg The configuration to change.
     * @return The changed configuration.
     */
    [[nodiscard]] std::unique_ptr<Config>
    config(std::unique_ptr<Config> cfg) const
    {
        cfg->overwrite(Sections::kNodeDatabase, Keys::kType, getName());
        cfg->overwrite(Sections::kNodeDatabase, Keys::kCacheAge, "0");
        return cfg;
    }

    /**
     * @brief Make the configuration of an Env that keeps its nodes in a backend of this type.
     *
     * @return The default Env configuration, changed by config().
     */
    [[nodiscard]] std::unique_ptr<Config>
    makeConfig() const
    {
        return config(jtx::envconfig());
    }
};

}  // namespace xrpl::test
