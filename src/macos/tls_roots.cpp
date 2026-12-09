#include "../core/tls_roots.h"

namespace zenny::core
{
void loadSystemTlsRoots(boost::asio::ssl::context &context)
{
    context.set_default_verify_paths();
}
} // namespace zenny::core
