#include "cli/memory.hpp"
#include "cli/history.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <algorithm>
#include <set>

namespace fh::cli {
namespace {
fs::path database(const fs::path& home, const fs::path& cwd) {
    return home / ("memory-" + digest(utf8(fs::canonical(cwd))) + ".json");
}
Json load(const fs::path& path) {
    auto notes = fs::exists(path) ? Json::parse(read_file(path)) : Json::array();
    if (!notes.is_array()) throw std::runtime_error("Invalid memory file.");
    return notes;
}
std::vector<std::string> terms(std::string_view query, size_t limit = 16) {
    static const std::set<std::string> ignore{"the","this","that","with","from","for","and","are","what","how","you",
        "please","can","our","have","was","should","about","could","into","would","implement","using","when"};
    std::vector<std::string> result;
    std::string word;
    for (size_t i = 0; i <= query.size() && result.size() < limit; ++i) {
        auto c = static_cast<unsigned char>(i == query.size() ? 0 : query[i]);
        if (c >= 128 || isalnum(c)) word += static_cast<char>(tolower(c));
        else {
            if (word.size() >= 3 && word.size() <= 64 && !ignore.contains(word) &&
                std::find(result.begin(),result.end(),word) == result.end()) result.push_back(word);
            word.clear();
        }
    }
    return result;
}
}

std::string memory_command(const fs::path& home, const fs::path& cwd, const std::string& command) {
    auto file = database(home,cwd);
    auto split = command.find(' ');
    auto op = command.substr(0,split), rest = split == command.npos ? "" : command.substr(split+1);
    if (op == "search") {
        if (rest.empty()) throw std::invalid_argument("Use /memory search WORDS.");
        auto result = recall_memory(home,cwd,rest,true);
        return result.empty() ? "No relevant memory.\n" : result + "\n";
    }
    auto lock = file; lock += L".lock";
    HANDLE h = CreateFileW(lock.c_str(),GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("Project memory busy.");
    std::unique_ptr<void,decltype(&CloseHandle)> guard(h,CloseHandle);
    auto notes = load(file);
    if (op.empty() || op == "list") {
        std::string text = "Project memory (local notes)\n";
        for (auto& note : notes) text += note.at("id").get<std::string>() + (note.value("pinned",false) ? " * " : "   ") +
            excerpt(note.at("text"),600) + "\n";
        return text + "/memory save TEXT | edit ID TEXT | pin ID | unpin ID | forget ID | search WORDS | auto notes|history|off\n";
    }
    auto space = rest.find(' ');
    auto id = rest.substr(0,space);
    auto it = std::find_if(notes.begin(),notes.end(),[&](const Json& n){ return n.at("id") == id; });
    if (op == "save" || op == "edit") {
        auto text = op == "save" ? rest : space == rest.npos ? "" : rest.substr(space+1);
        if (text.find_first_not_of(" \t\r\n") == text.npos || text.size() > 600)
            throw std::invalid_argument("Provide a note (1-600 bytes). Do not save secrets.");
        if (op == "save") {
            if (notes.size() >= 500) throw std::runtime_error("Project memory full (500 notes).");
            id = unique_id().substr(0,12);
            notes.push_back({{"id",id},{"text",text},{"pinned",false}});
        } else if (it != notes.end()) (*it)["text"] = text;
        else throw std::invalid_argument("Unknown memory ID.");
    } else if (it != notes.end() && space == rest.npos && op == "forget") notes.erase(it);
    else if (it != notes.end() && space == rest.npos && (op == "pin" || op == "unpin")) (*it)["pinned"] = op == "pin";
    else throw std::invalid_argument("Invalid memory operation or ID. See /memory.");
    atomic_write(file,notes.dump(2));
    return "Memory updated: " + id + "\n";
}

std::string recall_memory(const fs::path& home, const fs::path& cwd, const std::string& query,
                          bool include_history, const std::string& exclude_session) {
    auto words = terms(query);
    std::vector<std::pair<size_t,Json>> ranked;
    for (auto& note : load(database(home,cwd))) {
        auto text = terms(note.at("text").get_ref<const std::string&>(),200);
        size_t score = note.value("pinned",false) ? 100 : 0;
        for (auto& w : words) if (std::find(text.begin(),text.end(),w) != text.end()) ++score;
        if (score) ranked.emplace_back(score,note);
    }
    std::stable_sort(ranked.begin(),ranked.end(),[](auto& a,auto& b){ return a.first > b.first; });
    std::string result;
    auto add = [&](const Json& item) {
        auto line = item.dump() + "\n";
        if (line.size() + result.size() <= 2400) result += line;
    };
    for (size_t i = 0; i < std::min<size_t>(4,ranked.size()); ++i) add(ranked[i].second);
    if (include_history && !words.empty()) {
        std::set<std::string> seen;
        for (auto& row : ranked_history(home,cwd,words)) {
            auto session = row.at("session").get<std::string>();
            if (session == exclude_session || !seen.insert(session).second) continue;
            add(row);
            if (seen.size() == 3) break;
        }
    }
    return result;
}
}
