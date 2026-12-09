#include "../core/tls_roots.h"
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <stdexcept>
#include <wincrypt.h>
#include <windows.h>

namespace zenny::core
{
void loadSystemTlsRoots(boost::asio::ssl::context &context)
{
    HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
    if (!store) {
        throw std::runtime_error("cannot open Windows root certificate store");
    }
    X509_STORE *target = SSL_CTX_get_cert_store(context.native_handle());
    PCCERT_CONTEXT cert = nullptr;
    while ((cert = CertEnumCertificatesInStore(store, cert)) != nullptr) {
        const unsigned char *p = cert->pbCertEncoded;
        X509 *x509 = d2i_X509(nullptr, &p, cert->cbCertEncoded);
        if (x509) {
            X509_STORE_add_cert(target, x509);
            X509_free(x509);
        }
    }
    CertCloseStore(store, 0);
}
} // namespace zenny::core
