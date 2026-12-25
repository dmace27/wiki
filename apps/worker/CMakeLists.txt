# The helper process that runs the Mac app's long jobs; see apps/mac/ENGINE.md.
add_executable(kc-worker main.cpp)
target_link_libraries(kc-worker PRIVATE kc::service kc_project_options Threads::Threads)
