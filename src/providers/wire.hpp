#pragma once
#include "fh.hpp"
#include <vector>

namespace fh::wire {
std::string_view image_part(std::string_view api);
// Responses items are the internal checkpoint format. A paper run projects
// them into exactly the messages seen by its provider for transcript edits.
// Optional map from each native message to its first checkpoint item.
Json messages(std::string_view api, const Json& items, std::vector<size_t>* starts = nullptr);
Json items(std::string_view api, const Json& messages);
Json request(std::string_view api, const Json& body);
Json response(std::string_view api, const Json& result);
}
