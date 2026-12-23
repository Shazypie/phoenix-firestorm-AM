# -*- cmake -*-
# Builds the MCP server (indra/fsmcp) into ${CMAKE_BINARY_DIR}/fsmcp, where viewer_manifest.py
# picks it up. This runs while configuring, so a problem shows before the long viewer build.
include_guard()

option(FS_MCP_SERVER "Build the MCP server and pack it into the viewer" ON)

set(FS_MCP_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../fsmcp")
set(FS_MCP_OUTPUT_DIR "${CMAKE_BINARY_DIR}/fsmcp")
file(REMOVE_RECURSE "${FS_MCP_OUTPUT_DIR}")

if(FS_MCP_SERVER)
  find_program(DOTNET_EXECUTABLE dotnet HINTS ENV DOTNET_ROOT)
  if(NOT DOTNET_EXECUTABLE)
    message(FATAL_ERROR "The MCP server needs the .NET 10 SDK: https://dotnet.microsoft.com/download\n"
      "Install it, or build without the server using -DFS_MCP_SERVER:BOOL=OFF")
  endif()

  # Pairs of a .NET platform name and the folder below mcp/ that the viewer looks in.
  if(WINDOWS)
    set(fs_mcp_platforms "win-x64=.")
  elseif(DARWIN)
    set(fs_mcp_platforms "")
    foreach(arch IN LISTS CMAKE_OSX_ARCHITECTURES)
      if(arch STREQUAL "arm64")
        list(APPEND fs_mcp_platforms "osx-arm64=arm64")
      else()
        list(APPEND fs_mcp_platforms "osx-x64=x86_64")
      endif()
    endforeach()
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(fs_mcp_platforms "linux-arm64=.")
  else()
    set(fs_mcp_platforms "linux-x64=.")
  endif()

  foreach(pair IN LISTS fs_mcp_platforms)
    string(REPLACE "=" ";" pair "${pair}")
    list(GET pair 0 rid)
    list(GET pair 1 folder)
    message(STATUS "Building the MCP server for ${rid}")
    # Build scripts set an environment variable "platform", which .NET would take as its own Platform.
    # A virus scanner can briefly lock the new files, so try a second time.
    foreach(attempt RANGE 1 2)
      execute_process(
        COMMAND "${DOTNET_EXECUTABLE}" publish "${FS_MCP_SOURCE_DIR}/src/FirestormMcp/FirestormMcp.csproj"
          -c Release -r ${rid} --self-contained -p:Platform=AnyCPU
          -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -p:DebugType=none
          --artifacts-path "${CMAKE_BINARY_DIR}/fsmcp-build" -o "${FS_MCP_OUTPUT_DIR}/${folder}"
        RESULT_VARIABLE result)
      if(result EQUAL 0)
        break()
      endif()
    endforeach()
    if(WINDOWS)
      set(program "${FS_MCP_OUTPUT_DIR}/${folder}/FirestormMcp.exe")
    else()
      set(program "${FS_MCP_OUTPUT_DIR}/${folder}/FirestormMcp")
    endif()
    if(NOT result EQUAL 0 OR NOT EXISTS "${program}")
      message(FATAL_ERROR "The MCP server could not be built for ${rid}")
    endif()
  endforeach()

  # The extension for the Claude app is a zip file. The viewer opens it from Preferences > MCP > Connect.
  if(WINDOWS OR DARWIN)
    set(fs_mcp_extension "${CMAKE_BINARY_DIR}/fsmcp-extension")
    file(REMOVE_RECURSE "${fs_mcp_extension}")
    file(COPY "${FS_MCP_SOURCE_DIR}/mcpb/manifest.json" "${FS_MCP_SOURCE_DIR}/mcpb/server"
      "${FS_MCP_SOURCE_DIR}/../../LICENSE" DESTINATION "${fs_mcp_extension}")
    configure_file("${FS_MCP_SOURCE_DIR}/../newview/icons/release/firestorm_256.png" "${fs_mcp_extension}/icon.png" COPYONLY)
    execute_process(
      COMMAND "${CMAKE_COMMAND}" -E tar cf "${FS_MCP_OUTPUT_DIR}/firestorm-viewer.mcpb" --format=zip
        manifest.json server LICENSE icon.png
      WORKING_DIRECTORY "${fs_mcp_extension}"
      RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
      message(FATAL_ERROR "The Claude extension could not be packed")
    endif()
  endif()

  # Configure again, and so rebuild the server, when its source changes.
  file(GLOB fs_mcp_sources CONFIGURE_DEPENDS "${FS_MCP_SOURCE_DIR}/src/FirestormMcp/*.cs*"
    "${FS_MCP_SOURCE_DIR}/mcpb/manifest.json" "${FS_MCP_SOURCE_DIR}/mcpb/server/*.js")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${fs_mcp_sources})
endif()
