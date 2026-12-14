/** @file mcp_provider.cpp The MCP servers' tools in the catalog: discovery on a refresh thread, the bounded reduce
    and merge, and the one route's call — no MCP failure fails the start, the channel or a reply */

#include "providers/mcp_provider.hpp"

#include "providers/tool_json.hpp"
#include "telemetry/logger.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

constexpr std::size_t kMaxToolNameBytes = 64;

/* The catalog's name shape: lowercase ASCII letters, digits and underscores, each run of anything else one
   underscore and no leading or trailing one. A name that normalizes empty is no name at all. */
[[nodiscard]] std::string normalize_component(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char byte : raw) {
        const auto value = static_cast<unsigned char>(byte);
        if ((value >= 'a' && value <= 'z') || (value >= '0' && value <= '9')) {
            out.push_back(byte);
        } else if (value >= 'A' && value <= 'Z') {
            out.push_back(static_cast<char>(value - 'A' + 'a'));
        } else if (!out.empty() && out.back() != '_') {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.back() == '_')
        out.pop_back();
    return out;
}

/* `mcp__<server>__<tool>` after both components are normalized: at most 64 bytes, and nullopt when either side has no
   usable characters or the whole spelling would exceed the bound. */
[[nodiscard]] std::optional<std::string> catalog_name(std::string_view server, std::string_view tool) {
    const auto normalized_server = normalize_component(server);
    const auto normalized_tool = normalize_component(tool);
    if (normalized_server.empty() || normalized_tool.empty()) return std::nullopt;
    std::string name = "mcp__";
    name += normalized_server;
    name += "__";
    name += normalized_tool;
    if (name.size() > kMaxToolNameBytes) return std::nullopt;
    return name;
}

[[nodiscard]] std::string first_code_points(std::string_view text, std::size_t count) {
    std::size_t seen = 0;
    std::size_t cut = 0;
    while (cut < text.size() && seen < count) {
        ++cut;
        while (cut < text.size() && (static_cast<unsigned char>(text.at(cut)) & 0xC0U) == 0x80U)
            ++cut;
        ++seen;
    }
    return std::string{text.substr(0, cut)};
}

/* A one-line description at most `max` code points: whitespace and control bytes become single spaces, leading and
   trailing ones gone, and a longer text is cut inside the bound with an ellipsis. */
[[nodiscard]] std::string one_line_capped(std::string_view text, std::size_t max) {
    std::string out;
    out.reserve(text.size());
    bool pending_space = false;
    for (const char byte : text) {
        const auto value = static_cast<unsigned char>(byte);
        if (value <= 0x20U || value == 0x7fU) {
            pending_space = !out.empty();
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        out.push_back(byte);
    }
    if (code_points(out) <= max) return out;
    if (max == 0) return {};
    if (max == 1) return "…";
    return first_code_points(out, max - 1) + "…";
}

[[nodiscard]] bool valid_property_type(const std::string& kind) {
    return kind == "string" || kind == "number" || kind == "integer" || kind == "boolean";
}

[[nodiscard]] bool enum_value_matches(const std::string& kind, const nlohmann::json& value) {
    if (kind == "string") return value.is_string();
    if (kind == "number") return value.is_number();
    if (kind == "integer") return value.is_number_integer();
    return value.is_boolean();
}

/* The safe subset of a JSON Schema the model's grammar accepts. Only the allowed keywords survive; an unsupported
   structural form — a root that is not an object, a property that is not a scalar, an unreadable enum or a required
   name without a property — refuses the whole schema, and so does a compact result over 2 KiB. */
[[nodiscard]] std::optional<std::string> reduce_schema(std::string_view text) {
    const auto doc = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    for (const auto* key : {"oneOf", "anyOf", "allOf", "not", "$ref"}) {
        if (doc.contains(key)) return std::nullopt;
    }
    if (const auto type = doc.find("type"); type != doc.end()) {
        if (!type->is_string() || type->get<std::string>() != "object") return std::nullopt;
    }
    nlohmann::json properties = nlohmann::json::object();
    if (const auto listed = doc.find("properties"); listed != doc.end()) {
        if (!listed->is_object()) return std::nullopt;
        for (const auto& [name, value] : listed->items()) {
            if (!value.is_object()) return std::nullopt;
            const auto type = value.find("type");
            if (type == value.end() || !type->is_string()) return std::nullopt;
            const auto kind = type->get<std::string>();
            if (!valid_property_type(kind)) return std::nullopt;
            nlohmann::json reduced{{"type", kind}};
            if (const auto description = value.find("description");
                description != value.end() && description->is_string()) {
                reduced.emplace("description",
                                one_line_capped(description->get<std::string>(), kMaxMcpDescriptionChars));
            }
            if (const auto allowed = value.find("enum"); allowed != value.end()) {
                if (!allowed->is_array() || allowed->empty()) return std::nullopt;
                for (const auto& item : *allowed) {
                    if (!enum_value_matches(kind, item)) return std::nullopt;
                }
                reduced.emplace("enum", *allowed);
            }
            properties.emplace(name, std::move(reduced));
        }
    }
    nlohmann::json reduced{{"type", "object"}, {"properties", properties}, {"additionalProperties", false}};
    if (const auto required = doc.find("required"); required != doc.end()) {
        if (!required->is_array()) return std::nullopt;
        nlohmann::json names = nlohmann::json::array();
        for (const auto& item : *required) {
            if (!item.is_string()) return std::nullopt;
            const auto& name = item.get_ref<const std::string&>();
            if (!properties.contains(name)) return std::nullopt;
            names.push_back(name);
        }
        if (!names.empty()) reduced.emplace("required", std::move(names));
    }
    if (const auto description = doc.find("description"); description != doc.end() && description->is_string()) {
        reduced.emplace("description", one_line_capped(description->get<std::string>(), kMaxMcpDescriptionChars));
    }
    if (reduced.dump().size() > kMaxMcpSchemaBytes) return std::nullopt;
    return reduced.dump();
}

[[nodiscard]] bool same_spec(const core::ToolSpec& left, const core::ToolSpec& right) {
    return left.name == right.name && left.description == right.description &&
           left.parameters_json == right.parameters_json && left.search_text == right.search_text;
}

[[nodiscard]] bool same_entries(const std::vector<McpToolEntry>& left, const std::vector<McpToolEntry>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (!same_spec(left.at(index).spec, right.at(index).spec) || left.at(index).route != right.at(index).route) {
            return false;
        }
    }
    return true;
}

} // namespace

McpToolProvider::McpToolProvider(std::shared_ptr<core::IMcpClient> client, std::shared_ptr<core::ITelemetry> telemetry,
                                 clock_fn clock, ToolRegistry& registry)
    : client_(std::move(client)),
      telemetry_(std::move(telemetry)),
      clock_(std::move(clock)),
      registry_(registry) {}

McpToolProvider::~McpToolProvider() {
    try {
        stop();
    } catch (...) {
        (void)0;
    }
}

void McpToolProvider::start() {
    std::scoped_lock lock(wake_mutex_);
    if (thread_.joinable()) return;
    stop_requested_ = false;
    thread_ = std::thread([this] { run(); });
}

void McpToolProvider::stop() {
    {
        std::scoped_lock lock(wake_mutex_);
        stop_requested_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void McpToolProvider::run() {
    auto pass = [this] {
        try {
            refresh();
        } catch (...) {
            /* A refresh that threw is the same fail-open answer as one that could not list: the catalog stays what it
               was, and the next pass tries again. */
            (void)0;
        }
    };
    pass();
    while (true) {
        std::unique_lock lock(wake_mutex_);
        if (wake_.wait_for(lock, std::chrono::seconds{1}, [this] { return stop_requested_; })) break;
        lock.unlock();
        pass();
    }
}

std::vector<McpToolEntry> McpToolProvider::listed_entries(const std::string& server,
                                                          const std::vector<core::McpToolSpec>& listed) {
    std::vector<McpToolEntry> entries;
    std::size_t accepted = 0;
    for (const auto& tool : listed) {
        const auto name = catalog_name(server, tool.name);
        if (!name) {
            tel::Warn("tools: mcp server={} rejected a tool name reason={}", server,
                      core::mcp_tool_reject_reason_name(core::McpToolRejectReason::name));
            telemetry_->mcp_tool_rejected(core::McpToolRejectReason::name);
            continue;
        }
        const auto schema = reduce_schema(tool.input_schema_json);
        if (!schema) {
            telemetry_->mcp_tool_rejected(core::McpToolRejectReason::schema);
            continue;
        }
        if (accepted >= kMaxMcpToolsPerServer) {
            telemetry_->mcp_tool_rejected(core::McpToolRejectReason::bound);
            continue;
        }
        ++accepted;
        core::ToolSpec spec;
        spec.name = *name;
        spec.description = one_line_capped(tool.description, kMaxMcpDescriptionChars);
        spec.parameters_json = *schema;
        entries.push_back(McpToolEntry{std::move(spec), McpRoute{server, tool.name}});
    }
    return entries;
}

void McpToolProvider::refresh() {
    std::scoped_lock guard(refresh_mutex_);
    const auto statuses = client_->servers();
    std::vector<std::string> names;
    names.reserve(statuses.size());
    for (const auto& status : statuses)
        names.push_back(status.name);
    for (auto it = books_.begin(); it != books_.end();) {
        if (std::ranges::find(names, it->first) == names.end()) {
            it = books_.erase(it);
        } else {
            ++it;
        }
    }
    const auto now = clock_();
    for (const auto& status : statuses) {
        auto& book = books_[status.name];
        /* A server in any state but connected is down: its own tools leave the catalog, and a later successful list
           brings them back. The attempt window still bounds how often it is retried. */
        if (status.state != core::McpServerState::connected) {
            book.entries.clear();
            book.has_revision = false;
        }
        const bool due = !book.attempted || now - book.last_attempt >= kMcpRefreshWindow;
        if (!due || status.state == core::McpServerState::disabled) continue;
        book.attempted = true;
        book.last_attempt = now;
        std::optional<std::vector<core::McpToolSpec>> listed;
        try {
            auto answered = client_->list_tools(status.name).result();
            if (!answered) continue;
            listed = std::move(*answered);
        } catch (...) {
            continue;
        }
        std::uint64_t revision = 0;
        try {
            const auto after = client_->servers();
            const auto found = std::ranges::find_if(
                after, [&](const core::McpServerStatus& server) { return server.name == status.name; });
            if (found == after.end() || found->state == core::McpServerState::disabled) continue;
            revision = found->revision;
        } catch (...) {
            continue;
        }
        if (book.has_revision && revision == book.revision) continue;
        book.entries = listed_entries(status.name, *listed);
        book.revision = revision;
        book.has_revision = true;
    }
    std::vector<McpToolEntry> desired;
    for (const auto& status : statuses) {
        const auto book = books_.find(status.name);
        if (book == books_.end()) continue;
        desired.insert(desired.end(), book->second.entries.begin(), book->second.entries.end());
    }
    if (has_applied_ && same_entries(applied_, desired)) return;
    const auto report = registry_.replace_mcp(desired);
    for (std::size_t index = 0; index < report.rejected_name; ++index) {
        telemetry_->mcp_tool_rejected(core::McpToolRejectReason::name);
    }
    for (std::size_t index = 0; index < report.rejected_bound; ++index) {
        telemetry_->mcp_tool_rejected(core::McpToolRejectReason::bound);
    }
    telemetry_->set_mcp_tools_discovered(report.accepted);
    applied_ = std::move(desired);
    has_applied_ = true;
}

aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
McpToolProvider::call(std::string server, std::string remote_tool, core::ToolInvocation invocation,
                      nlohmann::json arguments, aw::tpl::threading::CancellationToken) {
    const auto trace = invocation.trace_id;
    const auto statuses = client_->servers();
    const auto found =
        std::ranges::find_if(statuses, [&](const core::McpServerStatus& status) { return status.name == server; });
    if (found == statuses.end() || found->state == core::McpServerState::disabled) {
        co_return refusal("the MCP server is not configured and enabled", code_name(core::ErrorCode::mcp_unavailable));
    }
    auto answered = co_await client_->call_tool(std::move(server), std::move(remote_tool), arguments.dump());
    if (!answered) {
        auto error = std::move(answered.error());
        if (error.trace_id.empty()) error.trace_id = trace;
        tel::Debug("tools: mcp call failed trace_id={} server={} code={}", trace, error.trace_id, error.code_name());
        co_return refusal(error.message, code_name(error.code));
    }
    co_return core::ToolResult{std::string{}, std::move(answered->content), answered->is_error};
}

} // namespace aw::smlq_sfw::tools
