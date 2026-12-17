set(WS_STREAMING_INSTALL OFF)

set(WS_STREAMING_ENABLE_TLS ${${REPO_OPTION_PREFIX}_ENABLE_TLS})

opendaq_dependency(
    NAME                ws-streaming
    REQUIRED_VERSION    3.2.4
    GIT_REPOSITORY      https://github.com/openDAQ/ws-streaming
    GIT_REF             7caeb7b03834760e9d0a840ce9f1a02ac80fdcd3
    GIT_SHALLOW         OFF
    EXPECT_TARGET       ws-streaming::ws-streaming
)
