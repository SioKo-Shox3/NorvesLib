add_executable(PackageBenchmark Main.cpp)
target_link_libraries(PackageBenchmark PRIVATE Core)
set_target_properties(PackageBenchmark PROPERTIES FOLDER "Tools")
norves_apply_app_manifest(PackageBenchmark)
