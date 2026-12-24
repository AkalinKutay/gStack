# OFF in the release presets: the cell binary has no trace and debug messages of the real-time
# modules (platform.md 4.4).
option(GSTACK_LOG_RT_DEBUG "Compile trace and debug messages of the real-time modules" ON)

gstack_add_module(gstack_common DEPS Threads::Threads REQUIRES fmt::fmt)
target_compile_definitions(gstack_common PUBLIC
  GSTACK_LOG_RT_DEBUG=$<BOOL:${GSTACK_LOG_RT_DEBUG}>)
