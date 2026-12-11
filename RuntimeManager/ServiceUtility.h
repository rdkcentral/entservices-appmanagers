#pragma once
#include "XCastDataProvider.h"

namespace WPEFramework
{

    namespace Plugin
    {
        class RuntimeManagerImplementation;

        class ServiceUtility
        {
        public:
            static std::string getAdditionalURL(RuntimeManagerImplementation const &runtimeManager, const std::string &dialId);
        };
    } // namespace Plugin
} // namespace WPEFramework