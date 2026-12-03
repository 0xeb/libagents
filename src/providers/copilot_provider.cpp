#include <copilot/copilot.hpp>
#include <libagents/internal/response_waiter.hpp>
#include <libagents/providers/copilot_provider.hpp>

#include <iostream>
#include <string>
#include <vector>

namespace libagents
{

CopilotProvider::CopilotProvider() = default;

CopilotProvider::~CopilotProvider()
{
    shutdown();
}

bool CopilotProvider::initialize(const ProviderConfig& config)
{
    (void)config; // Not used yet, copilot_config_ used instead

    if (initialized_)
        return true;

    last_error_.clear(); // Clear any previous error

    // Don't start the client here - defer until first query (lazy initialization)
    // This matches Claude's behavior and avoids initialization failures in restricted
    // environments like WinDbg's DLL load context
    initialized_ = true;
    return true;
}

void CopilotProvider::shutdown()
{
    // Destroy session first
    drop_session();

    if (client_ && initialized_)
    {
        try
        {
            client_->stop().get();
        }
        catch (...)
        {
        }
        client_.reset();
    }
    initialized_ = false;
}

void CopilotProvider::clear_session()
{
    // Destroy current session to start fresh
    drop_session();
    session_id_.clear();
}

std::unique_ptr<ISession> CopilotProvider::create_session(const SessionConfig& config)
{
    // TODO: Implement proper ISession wrapper
    // For now, use send_query() as the main interface
    (void)config;
    return nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
// Configuration
// ─────────────────────────────────────────────────────────────────────────────

void CopilotProvider::register_tools(const std::vector<Tool>& tools)
{
    // Store tools and handlers
    registered_tools_ = tools;
    current_tool_handlers_.clear();

    for (const auto& tool : tools)
    {
        if (tool.handler)
        {
            current_tool_handlers_[tool.name] = tool.handler;
        }
    }

    // If we have an active session, it needs to be recreated to use new tools
    drop_session();
}

void CopilotProvider::set_system_prompt(const std::string& prompt)
{
    system_prompt_ = prompt;
}

void CopilotProvider::set_response_timeout(std::chrono::milliseconds timeout)
{
    response_timeout_ = timeout;
}

void CopilotProvider::set_session_id(const std::string& session_id)
{
    session_id_ = session_id;
}

void CopilotProvider::set_byok(const BYOKConfig& config)
{
    byok_ = config;
}

// ─────────────────────────────────────────────────────────────────────────────
// Query Interface
// ─────────────────────────────────────────────────────────────────────────────

bool CopilotProvider::ensure_session()
{
    if (session_)
        return true;

    if (!initialized_)
        return false;

    // Start client if not already started (lazy initialization)
    if (!client_)
    {
        try
        {
            copilot::ClientOptions opts;
            // Convert string log_level to enum
            static const std::unordered_map<std::string, copilot::LogLevel> log_level_map = {
                {"none", copilot::LogLevel::None},
                {"error", copilot::LogLevel::Error},
                {"warning", copilot::LogLevel::Warning},
                {"info", copilot::LogLevel::Info},
                {"debug", copilot::LogLevel::Debug},
                {"all", copilot::LogLevel::All},
            };
            auto it_ll = log_level_map.find(copilot_config_.log_level);
            opts.observability.log_level =
                (it_ll != log_level_map.end()) ? it_ll->second : copilot::LogLevel::Info;
            opts.runtime = copilot_config_.use_stdio
                               ? copilot::RuntimeConnection::for_spawned_stdio(
                                     std::nullopt, copilot_config_.cli_args
                                 )
                               : copilot::RuntimeConnection::for_spawned_tcp(
                                     0, std::nullopt, std::nullopt, copilot_config_.cli_args
                                 );

            client_ = std::make_unique<copilot::Client>(opts);
            client_->start().get();
        }
        catch (const std::exception& e)
        {
            last_error_ = e.what();
            std::cerr << "[CopilotProvider] Failed to start client: " << e.what() << std::endl;
            return false;
        }
    }

    // Convert registered tools to SDK tools
    std::vector<copilot::Tool> sdk_tools;
    for (const auto& tool : registered_tools_)
    {
        copilot::Tool sdk_tool;
        sdk_tool.name = tool.name;
        sdk_tool.description = tool.description;

        // Use the actual schema if provided, otherwise create a generic one
        if (!tool.parameters_schema.empty())
        {
            try
            {
                sdk_tool.parameters_schema = copilot::json::parse(tool.parameters_schema);
            }
            catch (...)
            {
                // Fallback to generic schema
                sdk_tool.parameters_schema = copilot::json{
                    {"type", "object"},
                    {"properties", {{"args", {{"type", "string"}}}}},
                };
            }
        }

        // Set up handler
        sdk_tool.handler = [this, name = tool.name](const copilot::ToolInvocation& inv)
            -> copilot::ToolResultObject
        {
            copilot::ToolResultObject result;
            auto it = current_tool_handlers_.find(name);
            if (it != current_tool_handlers_.end())
            {
                std::string args_str = inv.arguments ? inv.arguments->dump() : "{}";
                result.text_result_for_llm = it->second(args_str);
            }
            else
            {
                result.result_type = copilot::ToolResultType::Failure;
                result.error = "Tool handler not found";
            }
            return result;
        };

        sdk_tools.push_back(sdk_tool);
    }

    // Explicit BYOK wins; otherwise fall back to COPILOT_SDK_BYOK_* environment variables.
    std::optional<copilot::NamedProviderConfig> byok_provider;
    std::optional<std::string> byok_model;
    if (byok_.is_configured())
    {
        copilot::NamedProviderConfig provider;
        provider.name = copilot::ProviderConfig::ENV_PROVIDER_NAME;
        provider.api_key = byok_.api_key;
        provider.base_url = byok_.base_url.empty() ? "https://api.openai.com/v1" : byok_.base_url;
        provider.type = byok_.provider_type.empty() ? "openai" : byok_.provider_type;
        byok_provider = std::move(provider);
        if (!byok_.model.empty())
            byok_model = byok_.model;
    }
    else if (auto env_provider = copilot::ProviderConfig::from_env())
    {
        byok_provider = std::move(env_provider);
        byok_model = copilot::ProviderConfig::model_from_env();
    }
    auto apply_byok = [&](auto& options)
    {
        if (!byok_provider)
            return;
        options.inference.providers = std::vector<copilot::NamedProviderConfig>{*byok_provider};
        options.inference.default_provider = byok_provider->name;
        // The CLI rejects a BYOK default provider while the GitHub CAPI backend is enabled.
        if (!options.github.capi)
            options.github.capi = copilot::CapiSessionOptions{};
        options.github.capi->enabled = false;
        if (byok_model)
            options.model = *byok_model;
    };

    // Try to resume if we have a session_id
    if (!session_id_.empty())
    {
        try
        {
            copilot::ResumeSessionOptions resume_options;
            resume_options.events.streaming = true;
            resume_options.tools.definitions = sdk_tools;
            apply_byok(resume_options);
            session_ = client_->resume_session(session_id_, std::move(resume_options)).get();
            session_id_ = session_->session_id();
            apply_peer_settings();
            return true;
        }
        catch (...)
        {
            session_.reset();
            // Fall through to create new session
        }
    }

    // Create new session
    try
    {
        copilot::CreateSessionOptions config;
        config.events.streaming = true;
        config.tools.definitions = sdk_tools;
        config.system_message = copilot::SystemMessageConfig{
            .mode = copilot::SystemMessageMode::Replace, .content = system_prompt_};
        config.name = session_name_;
        apply_byok(config);

        session_ = client_->create_session(config).get();
        session_id_ = session_->session_id();
        apply_peer_settings();
        return true;
    }
    catch (const std::exception& e)
    {
        last_error_ = e.what();
        return false;
    }
    catch (...)
    {
        return false;
    }
}

std::string CopilotProvider::send_query(const std::string& query)
{
    // Delegate to callback version with no-op callback
    return send_query(query, nullptr);
}

std::string CopilotProvider::send_query(const std::string& query, EventCallback callback)
{
    if (!ensure_session())
    {
        std::string error_msg = "Error: Failed to create session";
        if (!last_error_.empty())
        {
            error_msg += " - " + last_error_;
        }
        return error_msg;
    }

    // Event handling for collecting response
    detail::ResponseWaiter waiter;

    auto sub = session_->on(
        [&](const copilot::SessionEvent& event)
        {
            if (auto* delta = event.try_as<copilot::AssistantMessageDeltaData>())
            {
                if (callback)
                {
                    Event ev;
                    ev.type = EventType::ContentDelta;
                    ev.content = delta->delta_content;
                    callback(ev);
                }
            }
            else if (auto* msg = event.try_as<copilot::AssistantMessageData>())
            {
                waiter.append_response(msg->content);
                if (callback)
                {
                    Event ev;
                    ev.type = EventType::ContentComplete;
                    ev.content = msg->content;
                    callback(ev);
                }
            }
            else if (auto* tool_start = event.try_as<copilot::ToolExecutionStartData>())
            {
                // Emit ToolCall event
                if (callback)
                {
                    Event ev;
                    ev.type = EventType::ToolCall;
                    ev.tool_name = tool_start->tool_name;
                    ev.tool_call_id = tool_start->tool_call_id;
                    if (tool_start->arguments)
                    {
                        ev.tool_args = tool_start->arguments->dump();
                    }
                    callback(ev);
                }
            }
            else if (auto* tool_complete = event.try_as<copilot::ToolExecutionCompleteData>())
            {
                // Emit ToolResult event
                if (callback)
                {
                    Event ev;
                    ev.type = EventType::ToolResult;
                    ev.tool_call_id = tool_complete->tool_call_id;
                    if (tool_complete->result)
                    {
                        ev.tool_result = tool_complete->result->content;
                    }
                    if (tool_complete->error)
                    {
                        ev.tool_result = "Error: " + tool_complete->error->message;
                    }
                    callback(ev);
                }
            }
            else if (auto* error = event.try_as<copilot::SessionErrorData>())
            {
                waiter.set_error(error->message);
            }
            else if (auto* abort_data = event.try_as<copilot::AbortData>())
            {
                waiter.set_error("Aborted: " + abort_data->reason);
            }
            else if (event.type == copilot::SessionEventType::SessionIdle)
            {
                if (callback)
                {
                    Event ev;
                    ev.type = EventType::SessionIdle;
                    callback(ev);
                }
                waiter.mark_done();
            }
        }, true); // Child-agent events must not complete the root query.

    // Send query
    copilot::MessageOptions msg_opts;
    msg_opts.prompt = query;
    session_->send(msg_opts).get();

    // Wait for completion
    auto result = waiter.wait_for(response_timeout_);

    if (!result.completed)
        return "Error: Timed out waiting for response";

    if (!result.error_message.empty())
        return "Error: " + result.error_message;

    return result.response;
}

void CopilotProvider::abort()
{
    if (session_)
    {
        try
        {
            session_->abort().get();
        }
        catch (...)
        {
        }
    }
}

std::string CopilotProvider::get_session_id() const
{
    return session_id_;
}

// ─────────────────────────────────────────────────────────────────────────────
// Peer sessions (session.management.*, experimental)
// ─────────────────────────────────────────────────────────────────────────────

void CopilotProvider::drop_session()
{
    peer_subscription_.reset();
    if (session_)
    {
        try
        {
            session_->destroy().get();
        }
        catch (...)
        {
        }
        session_.reset();
    }
}

void CopilotProvider::apply_peer_settings()
{
    if (!session_)
        return;
    peer_subscription_ = std::make_unique<copilot::Subscription>(session_->on(
        [mutex = peer_mutex_, callback = peer_callback_](const copilot::SessionEvent& event)
        {
            auto peer = copilot::peer_message_from_event(event);
            if (!peer)
                return;
            PeerMessageCallback handler;
            {
                std::lock_guard<std::mutex> lock(*mutex);
                handler = *callback;
            }
            if (handler)
                handler({peer->sender_session_id, peer->sender_name, peer->content});
        }
    ));
    try
    {
        // A resumed session keeps its stored name unless one was requested.
        if (session_name_)
            session_->name().set(*session_name_).get();
        if (peers_)
        {
            copilot::SessionManagementConfigureOptions options;
            options.enabled = peers_->first;
            options.scope = peers_->second ? copilot::SessionManagementScope::InProcess
                                           : copilot::SessionManagementScope::All;
            session_->management().configure(options).get();
        }
    }
    catch (const std::exception& e)
    {
        last_error_ = e.what();
    }
}

bool CopilotProvider::set_session_name(const std::string& name)
{
    session_name_ = name;
    if (!session_)
        return true;
    try
    {
        session_->name().set(name).get();
        return true;
    }
    catch (const std::exception& e)
    {
        last_error_ = e.what();
        return false;
    }
}

bool CopilotProvider::enable_peers(bool enabled, bool in_process_only)
{
    peers_ = std::make_pair(enabled, in_process_only);
    if (!ensure_session())
        return false;
    try
    {
        copilot::SessionManagementConfigureOptions options;
        options.enabled = enabled;
        options.scope = in_process_only ? copilot::SessionManagementScope::InProcess
                                        : copilot::SessionManagementScope::All;
        auto policy = session_->management().configure(options).get();
        return policy.enabled == enabled;
    }
    catch (const std::exception& e)
    {
        last_error_ = e.what();
        return false;
    }
}

std::vector<PeerSession> CopilotProvider::list_peers(const std::string& cwd)
{
    std::vector<PeerSession> peers;
    if (!ensure_session())
        return peers;
    try
    {
        auto live = session_->management()
                        .list(cwd.empty() ? std::nullopt : std::optional<std::string>(cwd))
                        .get();
        for (const auto& info : live)
        {
            PeerSession peer;
            peer.session_id = info.session_id;
            peer.name = info.name;
            peer.cwd = info.cwd;
            if (info.state == copilot::ManagedSessionState::Idle)
                peer.state = "idle";
            else if (info.state == copilot::ManagedSessionState::Busy)
                peer.state = "busy";
            peer.model = info.model.value_or("");
            peer.parent_session_id = info.parent_session_id.value_or("");
            peers.push_back(std::move(peer));
        }
    }
    catch (const std::exception& e)
    {
        last_error_ = e.what();
    }
    return peers;
}

bool CopilotProvider::send_to_peer(const std::string& session_id, const std::string& message)
{
    if (!ensure_session())
        return false;
    try
    {
        return session_->management().message(session_id, message).get().accepted;
    }
    catch (const std::exception& e)
    {
        last_error_ = e.what();
        return false;
    }
}

void CopilotProvider::on_peer_message(PeerMessageCallback callback)
{
    std::lock_guard<std::mutex> lock(*peer_mutex_);
    *peer_callback_ = std::move(callback);
}

} // namespace libagents