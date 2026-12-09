set(WS_STREAMING_INSTALL OFF)

set(WS_STREAMING_ENABLE_TLS ${${REPO_OPTION_PREFIX}_ENABLE_TLS})

opendaq_dependency(
    NAME                ws-streaming
    REQUIRED_VERSION    3.3.0
    GIT_REPOSITORY      https://github.com/openDAQ/ws-streaming
    GIT_REF             3f180eda6eb5accd8e8e208fab8d84947a19f17b
    GIT_SHALLOW         OFF
    EXPECT_TARGET       ws-streaming::ws-streaming
)
