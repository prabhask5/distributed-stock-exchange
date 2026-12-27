# dse-all-in-one (§ Deployment): the supervisor that runs the three services as one exchange, in the
# gateway's image. It shares no code with them: it starts programs and waits.
add_executable(dse-all-in-one all_in_one.cpp)
target_link_libraries(dse-all-in-one PRIVATE dse_warnings)
