add_executable(ExrToDisplay Main.cpp)
target_link_libraries(ExrToDisplay PRIVATE Core)
set_target_properties(ExrToDisplay PROPERTIES FOLDER "Tools")
norves_apply_app_manifest(ExrToDisplay)
