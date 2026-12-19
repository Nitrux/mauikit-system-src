find_package(Qt6 REQUIRED COMPONENTS Gui Test)
set(CMAKE_AUTOMOC ON)
add_executable(systemlifetimetest
    systemlifetimetest.cpp
    ../libs/notifications/src/code/notificationimagesstorage.cpp)
target_compile_features(systemlifetimetest PRIVATE cxx_std_20)
target_link_libraries(systemlifetimetest PRIVATE MauiKitSystem::Control Qt6::Gui Qt6::Test)
add_test(NAME systemlifetimetest COMMAND systemlifetimetest)
set_tests_properties(systemlifetimetest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
