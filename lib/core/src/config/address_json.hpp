/** @file address_json.hpp nlohmann's serializers for the two address types a section struct holds — declared here for
    the section decoders, defined in address.cpp. Neither has an empty value, so each is decoded through a serializer
    specialization; MetricsBind is decoded by the root parser from its string, because no section struct holds one. */

#ifndef CORE_SRC_CONFIG_ADDRESS_JSON_HPP
#define CORE_SRC_CONFIG_ADDRESS_JSON_HPP

#include "core/config/address.hpp"

#include <nlohmann/json.hpp>

namespace nlohmann {

template <>
struct adl_serializer<aw::smlq_sfw::core::Endpoint> {
    /* The JSON holds the text, the type proves it. The section parser checks the text before the DOM is decoded, so
       the throw here is the type's own contract: a document that reaches it another way fails as a config error
       instead of carrying an unchecked address. */
    static aw::smlq_sfw::core::Endpoint from_json(const json& j);
    static void to_json(json& j, const aw::smlq_sfw::core::Endpoint& value);
};

template <>
struct adl_serializer<aw::smlq_sfw::core::TcpEndpoint> {
    static aw::smlq_sfw::core::TcpEndpoint from_json(const json& j);
    static void to_json(json& j, const aw::smlq_sfw::core::TcpEndpoint& value);
};

} // namespace nlohmann

#endif // CORE_SRC_CONFIG_ADDRESS_JSON_HPP
