# With GSTACK_ONLY as in ../rrc_codec, and ran/rrc_cell.
gstack_add_test(ran_rrc_cell_test DEPS gstack_ran_rrc)
target_compile_definitions(ran_rrc_cell_test PRIVATE
  GSTACK_CONFIGS_DIR="${PROJECT_SOURCE_DIR}/configs")
