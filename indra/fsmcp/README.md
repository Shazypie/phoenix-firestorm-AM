# Firestorm MCP server

The program that Firestorm starts when the MCP server is turned on in Preferences > MCP. It lets AI agents
on the same computer use the running viewer. `tools.md` lists the tools; their Firestorm side is in
`indra/newview/fsmcp*.cpp`.

Every viewer build compiles it and packs it into the app (`indra/cmake/FSMCP.cmake`, `viewer_manifest.py`).
That needs the .NET 10 SDK from https://dotnet.microsoft.com/download. Use Microsoft's SDK for builds you give
to others: Homebrew's makes programs that need Homebrew's own libraries. `-DFS_MCP_SERVER:BOOL=OFF` builds
the viewer without the server.

To run the tests: `dotnet test indra/fsmcp`

## Extension for the Claude app

The Claude app reaches custom connectors from the internet over HTTPS, so it rejects this server's local
`http://127.0.0.1` address. `mcpb/` is an extension that Claude runs on this computer instead; it passes every
message on to this server, which still checks the token and permissions and asks the user.

`indra/fsmcp/mcpb/build.sh` packs it into `indra/fsmcp/dist/firestorm-viewer.mcpb`. That needs Node.js and downloads
Anthropic's packer. To run its tests: `node --test indra/fsmcp/mcpb/tests/bridge.test.js`

Mac and Windows builds of the viewer pack it too, next to this server. To install it, turn on the server in Firestorm,
choose the Claude app in Preferences > MCP > Connect and press Install. Then press Install in Claude, paste the access
token, which Firestorm copied, check the port and turn the extension on.

After making a new token or changing the port in Firestorm, change it in the extension's settings too.

## Other apps

The same Install button writes this server's address and token into `~/.codex/config.toml` for the ChatGPT desktop app
and Codex, or into `~/.gemini/settings.json` for Gemini CLI (`AppInstaller.cs`). It keeps the other settings, and the
previous file as `*.firestorm-backup`. Press Install again after making a new token or changing the port.

License: LGPL-2.1-only, see `LICENSE` in the root of this repository. It uses the packages
[ModelContextProtocol.AspNetCore](https://github.com/modelcontextprotocol/csharp-sdk) and
[LibreMetaverse.StructuredData](https://github.com/cinderblocks/libremetaverse), and contains the .NET runtime,
each under its own license.
