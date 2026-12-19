# Firestorm MCP server

The program that Firestorm starts when the MCP server is turned on in Preferences > MCP. It lets AI agents
on the same computer use the running viewer. `tools.md` lists the tools; their Firestorm side is in
`indra/newview/fsmcp*.cpp`.

Every viewer build compiles it and packs it into the app (`indra/cmake/FSMCP.cmake`, `viewer_manifest.py`).
That needs the .NET 10 SDK from https://dotnet.microsoft.com/download. Use Microsoft's SDK for builds you give
to others: Homebrew's makes programs that need Homebrew's own libraries. `-DFS_MCP_SERVER:BOOL=OFF` builds
the viewer without the server.

To run the tests: `dotnet test indra/fsmcp`

License: LGPL-2.1-only, see `LICENSE` in the root of this repository. It uses the packages
[ModelContextProtocol.AspNetCore](https://github.com/modelcontextprotocol/csharp-sdk) and
[LibreMetaverse.StructuredData](https://github.com/cinderblocks/libremetaverse), and contains the .NET runtime,
each under its own license.
