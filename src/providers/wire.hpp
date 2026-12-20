#pragma once
#include "fh.hpp"

namespace fh::wire {
std::string_view image_part(std::string_view api);
// Responses items are the internal checkpoint format. A paper run projects
// them into exactly the messages seen by its provider for transcript edits.
Json messages(std::string_view api, const Json& items);
Json items(std::string_view api, const Json& messages);
Json request(std::string_view api, const Json& body);
Json response(std::string_view api, const Json& result);
}
