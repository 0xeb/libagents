#pragma once

/// @file agent.hpp
/// @brief High-level agent interface for AI-powered applications
///
/// This is the primary interface for building AI agents. It abstracts away
/// provider-specific details and provides a unified way to:
/// - Register tools
/// - Set system prompts
/// - Send queries and receive responses
///
/// Example usage:
/// @code
/// #include <libagents/agent.hpp>
///
/// // Create agent with preferred provider
/// auto agent = libagents::create_agent(libagents::ProviderType::Copilot);
///
/// // Register a calculator tool
/// agent->register_tool({
///     .name = "calculate",
///     .description = "Evaluate a mathematical expression",
///     .parameters_schema = R"({
///         "type": "object",
///         "properties": {
///             "expression": {"type": "string", "description": "Math expression to evaluate"}
///         },
///         "required": ["expression"]
///     })",
///     .handler = [](const std::string& args) {
///         auto j = libagents::json::parse(args);
///         auto expr = j["expression"].get<std::string>();
///         double result = evaluate_expression(expr);  // your math parser
///         return std::to_string(result);
///     }
/// });
///
/// // Set system prompt
/// agent->set_system_prompt("You are a helpful calculator assistant.");
///
/// // Initialize the agent
/// agent->initialize();
///
/// // Send query - agent calls the calculator tool automatically
/// auto response = agent->query("What is 2 + 2 * 3?");
/// // Agent calls calculate({"expression": "2 + 2 * 3"}) -> "8"
/// // response: "The result of 2 + 2 * 3 is 8."
/// @endcode

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "config.hpp"
#include "events.hpp"
#include "provider.hpp"

namespace libagents
{

/// Host context for hosted queries (output + cancel)
struct HostContext
{
    EventCallback on_event;             // Optional streaming/event output
    std::function<bool()> should_abort; // Optional cancel predicate
};

/// A live peer session that opted into session management (see IAgent::enable_peers).
struct PeerSession
{
    std::string session_id;
    std::string name;
    std::string cwd;
    std::string state;             // "idle", "busy" or "" when unknown
    std::string model;             // empty until the peer's first turn
    std::string parent_session_id; // set when the peer was created by another session
};

/// Text received from a peer session.
struct PeerMessage
{
    std::string sender_session_id;
    std::string sender_name;
    std::string content;
};

/// Called for every peer message delivered to this agent's session (on an SDK thread).
using PeerMessageCallback = std::function<void(const PeerMessage&)>;

/// High-level agent interface - provider agnostic
class IAgent
{
  public:
    virtual ~IAgent() = default;

    // ─────────────────────────────────────────────────────────────────────────
    // Configuration (before initialize)
    // ─────────────────────────────────────────────────────────────────────────

    /// Register a tool that the AI can call
    /// @param tool Tool definition including handler
    virtual void register_tool(const Tool& tool) = 0;

    /// Set the system prompt for the AI
    /// @param prompt System prompt text
    virtual void set_system_prompt(const std::string& prompt) = 0;

    /// Set the model to use (empty = provider default)
    /// @param model Model identifier (e.g., "gpt-4", "claude-sonnet-4-5-20250514")
    virtual void set_model(const std::string& model) = 0;

    /// Set provider-specific option
    /// @param key Option name
    /// @param value Option value
    virtual void set_option(const std::string& key, const std::string& value) = 0;

    /// Configure BYOK (Bring Your Own Key) - call before initialize()
    /// This bypasses the default provider authentication and uses custom API keys
    /// @param config BYOK configuration with API key, base URL, model, etc.
    virtual void set_byok(const BYOKConfig& config) = 0;

    /// Set the maximum time to wait for a response before timing out
    /// @param timeout Timeout duration (default is typically 60 seconds)
    virtual void set_response_timeout(std::chrono::milliseconds timeout) = 0;

    // ─────────────────────────────────────────────────────────────────────────
    // Lifecycle
    // ─────────────────────────────────────────────────────────────────────────

    /// Initialize the agent (connects to provider)
    /// @return true if successful
    virtual bool initialize() = 0;

    /// Shutdown the agent
    virtual void shutdown() = 0;

    /// Check if initialized
    virtual bool is_initialized() const = 0;

    // ─────────────────────────────────────────────────────────────────────────
    // Query Interface
    // ─────────────────────────────────────────────────────────────────────────

    /// Send a query and get response (blocking)
    /// Tools are called automatically during processing
    /// @param message User's message/question
    /// @return AI's response text
    virtual std::string query(const std::string& message) = 0;

    /// Send a query with streaming callback
    /// @param message User's message/question
    /// @param callback Called for each event (content deltas, tool calls, etc.)
    /// @return Final response text
    virtual std::string query_streaming(const std::string& message, EventCallback callback) = 0;

    /// Send a query with libagents-hosted tooling dispatch
    /// Tools execute on the caller thread; events delivered via HostContext
    virtual std::string query_hosted(const std::string& message, const HostContext& host) = 0;

    /// Abort current query
    virtual void abort() = 0;

    // ─────────────────────────────────────────────────────────────────────────
    // Session Management
    // ─────────────────────────────────────────────────────────────────────────

    /// Clear conversation history (start fresh)
    virtual void clear_session() = 0;

    /// Get current session ID (for persistence)
    virtual std::string get_session_id() const = 0;

    /// Resume a previous session
    /// @param session_id Session ID from get_session_id()
    virtual void set_session_id(const std::string& session_id) = 0;

    // ─────────────────────────────────────────────────────────────────────────
    // Peer sessions (experimental; Copilot only)
    //
    // Agents in separate programs on one machine that share the Copilot config
    // directory can find each other by name and exchange messages. A delivered
    // message wakes an idle peer, which runs a turn on it. Providers without
    // support report false / empty results and set get_last_error().
    // ─────────────────────────────────────────────────────────────────────────

    /// Whether this provider supports peer sessions.
    virtual bool supports_peers() const { return false; }

    /// Name this agent's session so peers can address it (call before or after initialize()).
    virtual bool set_session_name(const std::string& name)
    {
        (void)name;
        return false;
    }

    /// Opt in (or out) of peer discovery and messaging.
    /// @param in_process_only Visible only to sessions in this process.
    virtual bool enable_peers(bool enabled = true, bool in_process_only = false)
    {
        (void)enabled;
        (void)in_process_only;
        return false;
    }

    /// Live opted-in peers (this session excluded). Optional exact cwd filter.
    virtual std::vector<PeerSession> list_peers(const std::string& cwd = "")
    {
        (void)cwd;
        return {};
    }

    /// Send text to a peer by session id. Returns true once delivered or queued; not a reply.
    virtual bool send_to_peer(const std::string& session_id, const std::string& message)
    {
        (void)session_id;
        (void)message;
        return false;
    }

    /// Find a live peer by exact name and send it text.
    virtual bool send_to_peer_named(const std::string& name, const std::string& message)
    {
        for (const auto& peer : list_peers())
            if (peer.name == name)
                return send_to_peer(peer.session_id, message);
        return false;
    }

    /// Receive peer messages (replaces any previous callback; empty to stop).
    virtual void on_peer_message(PeerMessageCallback callback) { (void)callback; }

    // ─────────────────────────────────────────────────────────────────────────
    // Info
    // ─────────────────────────────────────────────────────────────────────────

    /// Get provider name (e.g., "claude", "copilot")
    virtual std::string provider_name() const = 0;

    /// Check if busy processing a query
    virtual bool is_busy() const = 0;

    /// Get last error message (if initialization or query failed)
    virtual std::string get_last_error() const = 0;
};

/// Create an agent with the specified provider
/// @param type Provider type (Claude, Copilot)
/// @return Agent instance
std::unique_ptr<IAgent> create_agent(ProviderType type);

} // namespace libagents
