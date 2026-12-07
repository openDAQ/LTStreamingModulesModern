set(WS_STREAMING_INSTALL OFF)

set(WS_STREAMING_ENABLE_TLS ${${REPO_OPTION_PREFIX}_ENABLE_TLS})

opendaq_dependency(
    NAME                ws-streaming
    REQUIRED_VERSION    3.2.2
    GIT_REPOSITORY      https://github.com/openDAQ/ws-streaming
    GIT_REF             17b3d8050c50e8590e263c4cf7c8f3054c824dbc
    GIT_SHALLOW         OFF
    EXPECT_TARGET       ws-streaming::ws-streaming
)
