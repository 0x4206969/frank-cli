#pragma once
#include "fh.hpp"

namespace fh {
// Fixed plumbing commands only. No shell, inherited Git overrides or output logs.
enum class Plumbing { root, branch, head, parents, tree, index, sizes, blobs };
struct GitReader {
    fs::path exe, cwd, scratch;
    std::string run(Plumbing command, std::string_view input = {}, size_t limit = 32 << 20) const;
};
}
