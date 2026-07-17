cmake_minimum_required(VERSION 3.16)
project(ChireNat)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(WIN32)
    set(OPENSSL_ROOT_DIR "C:/OpenSSL-Win64")
    set(OPENSSL_INCLUDE_DIR "${OPENSSL_ROOT_DIR}/include")
    set(OPENSSL_LIBRARIES 
        "${OPENSSL_ROOT_DIR}/lib/libssl.lib"
        "${OPENSSL_ROOT_DIR}/lib/libcrypto.lib"
    )
endif()

find_package(OpenSSL REQUIRED)

include_directories(include)

if(EXISTS "${CMAKE_SOURCE_DIR}/lib")
    link_directories("${CMAKE_SOURCE_DIR}/lib")
endif()

add_executable(nat_client 
    src/client/nat_client.cpp
)
target_link_libraries(nat_client PRIVATE 
    OpenSSL::SSL 
    OpenSSL::Crypto 
    ws2_32 
    crypt32 
    user32 
    shell32
)

add_executable(nat_server 
    src/server/nat_server.cpp
)
target_link_libraries(nat_server PRIVATE 
    OpenSSL::SSL 
    OpenSSL::Crypto 
    ws2_32 
    crypt32
)

if(UNIX AND NOT APPLE)
    target_link_libraries(nat_server PRIVATE pthread)
    target_link_libraries(nat_client PRIVATE pthread)
endif()

install(TARGETS nat_client nat_server
    RUNTIME DESTINATION bin
)