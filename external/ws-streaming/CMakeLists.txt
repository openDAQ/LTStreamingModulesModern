set(WS_STREAMING_INSTALL OFF)

set(WS_STREAMING_ENABLE_TLS ${${REPO_OPTION_PREFIX}_ENABLE_TLS})

opendaq_dependency(
    NAME                ws-streaming
    REQUIRED_VERSION    3.2.4
    GIT_REPOSITORY      https://github.com/openDAQ/ws-streaming
    GIT_REF             f4e04f558bf258f92c2e075d3d56fa23ec261629
    GIT_SHALLOW         OFF
    EXPECT_TARGET       ws-streaming::ws-streaming
)
