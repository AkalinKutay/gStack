# Radio drivers. Each directory adds a target of its own: gstack_radio_api, gstack_radio_<driver>.
gstack_add_subdirectories()

# make_radio() links every driver that is built, so it comes after them.
if(TARGET gstack_radio_api)
  add_subdirectory(api/factory)
endif()
