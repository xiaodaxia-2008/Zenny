#pragma once
#include <boost/asio/ssl/context.hpp>

namespace zenny::core
{
void loadSystemTlsRoots(boost::asio::ssl::context &context);
}
