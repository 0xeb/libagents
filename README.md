# libagents

C++ library for building AI-powered agents with tool support. Provides a unified interface for Claude and GitHub Copilot providers.

## Features

- **Multi-provider**: Claude (via Claude Code CLI) and GitHub Copilot
- **Tool registration**: Define tools the AI can invoke
- **Type-safe tool builder**: `make_tool()` with automatic JSON schema generation
- **Session management**: Conversation continuity with session IDs
- **Event callbacks**: Streaming content, completed messages, tool activity, and idle notifications
- **BYOK support**: Bring your own API keys

## Quick Start

```cpp
#include <libagents/libagents.hpp>

int main() {
    // Create agent
    auto agent = libagents::create_agent(libagents::ProviderType::Claude);

    // Register a tool
    agent->register_tool(libagents::make_tool(
        "calculate", "Evaluate a math expression",
        [](std::string expr) { return std::to_string(eval(expr)); },
        {"expression"}
    ));

    // Initialize and query
    agent->set_system_prompt("You are a calculator assistant.");
    agent->initialize();

    std::string response = agent->query("What is 2 + 2 * 3?");
    std::cout << response << std::endl;
}
```

## Building

```bash
cmake -B build
cmake --build build
```

Requires: C++20, CMake 3.20+

Version 0.1.3 uses Copilot SDK C++ 0.4.11 (Copilot CLI 1.0.118-2, SDK protocol 4),
Claude Agent SDK C++ 0.2.152, and Fastmcpp 3.4.11.1. Copilot queries enable
streaming on new and resumed sessions; child-agent completion events do not
finish the parent query. A Copilot BYOK provider is sent as the session's named
default provider with the GitHub CAPI backend disabled, as the CLI requires since 1.0.115.

## Integration

```cmake
add_subdirectory(libagents)
target_link_libraries(myapp PRIVATE libagents)
```

## Providers

| Provider | Backend | Auth |
|----------|---------|------|
| Claude | Claude Code CLI (`claude`) | Claude CLI login or BYOK |
| Copilot | GitHub Copilot CLI (`copilot`) | Copilot CLI login or BYOK |

## API Overview

```cpp
// High-level agent interface
auto agent = libagents::create_agent(ProviderType::Claude);
agent->register_tool(tool);
agent->set_system_prompt("...");
agent->set_response_timeout(std::chrono::minutes(2));
agent->initialize();

std::string response = agent->query("Hello");
std::string response = agent->query_streaming(msg, callback);
std::string response = agent->query_hosted(msg, host_context);

agent->clear_session();
agent->set_session_id(id);
```

## Peer Sessions (experimental, Copilot only)

Agents in separate programs on one machine (sharing the Copilot config directory) can
find each other by name and exchange messages. A delivered message wakes an idle peer,
which runs a turn on it. Claude reports `supports_peers() == false`.

```cpp
agent->set_session_name("reviewer");          // before or after initialize()
agent->on_peer_message([](const libagents::PeerMessage& m) {
    // m.sender_session_id, m.sender_name, m.content (called on an SDK thread)
});
agent->initialize();
agent->enable_peers();                        // opt in; enable_peers(true, true) = this process only

for (const auto& peer : agent->list_peers())  // live, opted-in peers; optional exact cwd filter
    std::cout << peer.name << " " << peer.state << "\n";
agent->send_to_peer_named("builder", "Tests are green, please package.");
```

`send_to_peer*` returns true once the message is queued — it is not a reply.
Name, opt-in and the peer callback are re-applied when the session is recreated or resumed.

## Type-Safe Tools

```cpp
// Automatic JSON schema generation from lambda signature
auto tool = libagents::make_tool(
    "greet", "Greet someone",
    [](std::string name, std::optional<std::string> title) {
        return title ? "Hello, " + *title + " " + name
                     : "Hello, " + name;
    },
    {"name", "title"}  // "title" is optional in schema
);
```

## Examples

```bash
./basic_agent [claude|copilot]   # Minimal example
./hosted_query [claude|copilot]  # Main-thread tool dispatch
./events [claude|copilot]        # Event callbacks
./multi_tool [claude|copilot]    # Multiple tools
```

## Projects Using This Library

| Project | Description |
|---------|-------------|
| [windbg_copilot](https://github.com/0xeb/windbg_copilot) | WinDbg extension for AI-assisted debugging |
| [lldb_copilot](https://github.com/0xeb/lldb_copilot) | LLDB plugin for AI-assisted debugging |

Want to add your project? Open a PR!

## Author

Elias Bachaalany ([@0xeb](https://github.com/0xeb))

Pair-programmed with Claude Code and Codex.

## License

MIT License - see [LICENSE](LICENSE) for details.
