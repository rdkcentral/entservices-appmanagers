#include "ServiceUtility.h"
#include "RuntimeManagerImplementation.h"

namespace WPEFramework
{
    namespace Plugin
    {
        std::string ServiceUtility::getAdditionalURL(RuntimeManagerImplementation const *runtimeManager, const std::string &dialId)
        {
            XCastAdditionalData xcastData;
            if (!dialId.empty() && XCastDataProvider::GetAdditionalDataURL(
                                       runtimeManager->mCurrentservice, dialId, xcastData))
            {
                if (!xcastData.dataUrl.empty())
                    return xcastData.dataUrl;
            }
            return "";
        }
    } // namespace Plugin
} // namespace WPEFramework
