add_executable(Server)

target_sources(Server
    PRIVATE
        src/main.cpp
        src/Server.cpp
)

target_include_directories(Server
    PRIVATE
	    ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(Server
    PRIVATE
        enet_static
        Shared
)

if (WIN32)
    target_compile_definitions(Server PRIVATE PLATFORM_WINDOWS)
    target_compile_definitions(Shared
    PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        PLATFORM_WINDOWS
    )
    set(CPACK_GENERATOR "ZIP")
elseif (UNIX)
    target_compile_definitions(Server PRIVATE PLATFORM_LINUX)
    target_compile_definitions(Shared PRIVATE PLATFORM_LINUX)
    set(CPACK_GENERATOR "TGZ")
endif()

install(TARGETS Server
    RUNTIME DESTINATION .
)
install(FILES server.ini DESTINATION .)
install(DIRECTORY packages DESTINATION .)
# Seed a local runtime without overwriting an operator's edited configuration.
if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/server.ini")
    configure_file(server.ini server.ini COPYONLY)
endif()
file(COPY packages DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")

if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(SessionTest tests/SessionTest.cpp)
    target_link_libraries(SessionTest PRIVATE Shared)
    add_test(NAME network COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/run.py
        $<TARGET_FILE:Server> $<TARGET_FILE:SessionTest>)
    set_tests_properties(network PROPERTIES TIMEOUT 30)
endif()
