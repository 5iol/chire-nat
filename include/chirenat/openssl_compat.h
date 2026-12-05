#ifndef CHIRENAT_OPENSSL_COMPAT_H
#define CHIRENAT_OPENSSL_COMPAT_H

#include <string>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/crypto.h>

// OpenSSL 3.x / 4.x initialization compatibility
#if defined(OPENSSL_VERSION_MAJOR) && OPENSSL_VERSION_MAJOR >= 3
    #define SSL_INIT_COMPAT() do { } while(0)
    #define SSL_ADD_ALL_ALGORITHMS() do { } while(0)
    #define SSL_LOAD_ERROR_STRINGS() do { } while(0)
    #define EVP_CLEANUP() do { } while(0)
    #define ERR_FREE_STRINGS() do { } while(0)
#else
    #define SSL_INIT_COMPAT() SSL_library_init()
    #define SSL_ADD_ALL_ALGORITHMS() OpenSSL_add_all_algorithms()
    #define SSL_LOAD_ERROR_STRINGS() SSL_load_error_strings()
    #define EVP_CLEANUP() EVP_cleanup()
    #define ERR_FREE_STRINGS() ERR_free_strings()
#endif

namespace chirenat {
namespace openssl {

inline void init() {
    SSL_INIT_COMPAT();
    SSL_ADD_ALL_ALGORITHMS();
    SSL_LOAD_ERROR_STRINGS();
}

inline void cleanup() {
    ERR_FREE_STRINGS();
    EVP_CLEANUP();
}

inline std::string get_error_string() {
    char buf[256];
    unsigned long err = ERR_get_error();
    if (err == 0) {
        return "No error";
    }
    ERR_error_string_n(err, buf, sizeof(buf));
    return std::string(buf);
}

} // namespace openssl
} // namespace chirenat

#endif // CHIRENAT_OPENSSL_COMPAT_H