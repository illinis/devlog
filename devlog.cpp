#include <algorithm>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// ---------------------------
// Helpers
// ---------------------------
static std::string trim(std::string s) {
    auto isspace_ = [](unsigned char c){ return std::isspace(c); };
    while (!s.empty() && isspace_(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isspace_(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

static std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    return s;
}

static std::vector<std::string> splitCSV(const std::string& csv) {
    std::vector<std::string> out;
    std::stringstream ss(csv);
    std::string item;
    while (std::getline(ss, item, ',')) {
        item = trim(item);
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

// Minimal JSON escaping
static std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    std::ostringstream oss;
                    oss << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << (int)(unsigned char)c;
                    out += oss.str();
                } else out += c;
        }
    }
    return out;
}

static std::string nowTimestamp() {
    using namespace std::chrono;
    auto t = system_clock::to_time_t(system_clock::now());
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y-%m-%dT%H:%M:%S");
    return oss.str();
}

static fs::path repoRootOrCwd() {
    return fs::current_path();
}

static fs::path devlogDir() {
    return repoRootOrCwd() / ".devlog";
}

static fs::path logFile() {
    return devlogDir() / "log.jsonl";
}

// ---------------------------
// Very small "parser"
// We only need id/title/comments/tags/risk/ts from our own lines.
// We'll parse by searching keys in the JSON line.
// This avoids bringing a JSON library.
// ---------------------------
static std::optional<std::string> findJsonString(const std::string& line, const std::string& key) {
    // looks for: "key":"...".
    std::string needle = "\"" + key + "\":";
    auto pos = line.find(needle);
    if (pos == std::string::npos) return std::nullopt;
    pos += needle.size();

    // skip spaces
    while (pos < line.size() && std::isspace((unsigned char)line[pos])) pos++;

    if (pos >= line.size() || line[pos] != '"') return std::nullopt;
    pos++; // after opening quote

    std::string out;
    while (pos < line.size()) {
        char c = line[pos++];
        if (c == '\\') {
            if (pos >= line.size()) break;
            char e = line[pos++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                default:  out += e; break; // simplistic
            }
        } else if (c == '"') {
            return out;
        } else {
            out += c;
        }
    }
    return std::nullopt;
}

static std::optional<int> findJsonInt(const std::string& line, const std::string& key) {
    std::string needle = "\"" + key + "\":";
    auto pos = line.find(needle);
    if (pos == std::string::npos) return std::nullopt;
    pos += needle.size();
    while (pos < line.size() && std::isspace((unsigned char)line[pos])) pos++;

    std::string num;
    while (pos < line.size() && (std::isdigit((unsigned char)line[pos]) || line[pos] == '-')) {
        num += line[pos++];
    }
    if (num.empty()) return std::nullopt;
    return std::stoi(num);
}

static std::vector<std::string> findJsonStringArray(const std::string& line, const std::string& key) {
    // looks for: "tags":["a","b"]
    std::vector<std::string> out;
    std::string needle = "\"" + key + "\":";
    auto pos = line.find(needle);
    if (pos == std::string::npos) return out;
    pos += needle.size();
    while (pos < line.size() && std::isspace((unsigned char)line[pos])) pos++;
    if (pos >= line.size() || line[pos] != '[') return out;
    pos++;

    while (pos < line.size()) {
        while (pos < line.size() && std::isspace((unsigned char)line[pos])) pos++;
        if (pos < line.size() && line[pos] == ']') break;
        if (pos >= line.size() || line[pos] != '"') break;
        pos++;

        std::string val;
        while (pos < line.size()) {
            char c = line[pos++];
            if (c == '\\') {
                if (pos >= line.size()) break;
                char e = line[pos++];
                switch (e) {
                    case '"': val += '"'; break;
                    case '\\': val += '\\'; break;
                    case 'n': val += '\n'; break;
                    case 'r': val += '\r'; break;
                    case 't': val += '\t'; break;
                    default:  val += e; break;
                }
            } else if (c == '"') {
                out.push_back(val);
                break;
            } else {
                val += c;
            }
        }

        while (pos < line.size() && std::isspace((unsigned char)line[pos])) pos++;
        if (pos < line.size() && line[pos] == ',') pos++;
    }
    return out;
}

// ---------------------------
// Domain model
// ---------------------------
struct Entry {
    int id{};
    std::string ts;
    std::string title;
    std::string comments;
    std::vector<std::string> tags;
    std::string risk;
};

static std::optional<Entry> parseEntryLine(const std::string& line) {
    auto id = findJsonInt(line, "id");
    auto ts = findJsonString(line, "ts");
    auto title = findJsonString(line, "title");
    if (!id || !ts || !title) return std::nullopt;

    Entry e;
    e.id = *id;
    e.ts = *ts;
    e.title = *title;
    e.comments = findJsonString(line, "comments").value_or("");
    e.risk = findJsonString(line, "risk").value_or("");
    e.tags = findJsonStringArray(line, "tags");
    return e;
}

static std::vector<Entry> loadAll() {
    std::vector<Entry> items;
    std::ifstream in(logFile());
    if (!in) return items;
    std::string line;
    while (std::getline(in, line)) {
        if (auto e = parseEntryLine(line)) items.push_back(*e);
    }
    return items;
}

static int nextId(const std::vector<Entry>& items) {
    int maxId = 0;
    for (const auto& e : items) maxId = std::max(maxId, e.id);
    return maxId + 1;
}

static void ensureInit() {
    fs::path dir = devlogDir();
    if (!fs::exists(dir)) fs::create_directories(dir);

    fs::path lf = logFile();
    if (!fs::exists(lf)) {
        std::ofstream out(lf);
        out << ""; // create empty file
    }
}

static void writeEntry(const Entry& e) {
    std::ofstream out(logFile(), std::ios::app);
    if (!out) throw std::runtime_error("Could not open log file for append.");

    out << "{"
        << "\"id\":" << e.id << ","
        << "\"ts\":\"" << jsonEscape(e.ts) << "\","
        << "\"title\":\"" << jsonEscape(e.title) << "\","
        << "\"comments\":\"" << jsonEscape(e.comments) << "\","
        << "\"tags\":[";
    for (size_t i = 0; i < e.tags.size(); i++) {
        if (i) out << ",";
        out << "\"" << jsonEscape(e.tags[i]) << "\"";
    }
    out << "],"
        << "\"risk\":\"" << jsonEscape(e.risk) << "\""
        << "}\n";
}

// ---------------------------
// Output formatting
// ---------------------------
static std::string joinTags(const std::vector<std::string>& tags) {
    if (tags.empty()) return "-";
    std::ostringstream oss;
    for (size_t i = 0; i < tags.size(); i++) {
        if (i) oss << ", ";
        oss << tags[i];
    }
    return oss.str();
}

static void printList(const std::vector<Entry>& items, size_t limit = 0) {
    // newest last (append-only). We'll print newest first.
    std::cout << "DevLog entries (" << items.size() << ")\n";
    std::cout << "------------------------------------------------------------\n";
    size_t shown = 0;
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        const auto& e = *it;
        std::cout << "#" << e.id << "  [" << e.ts << "]  " << e.title << "\n";
        std::cout << "     tags: " << joinTags(e.tags) << "\n";
        if (!trim(e.risk).empty())
            std::cout << "     risk: " << e.risk << "\n";
        if (!trim(e.comments).empty()) {
            std::string c = e.comments;
            if (c.size() > 120) c = c.substr(0, 117) + "...";
            std::cout << "     note: " << c << "\n";
        }
        std::cout << "\n";
        shown++;
        if (limit && shown >= limit) break;
    }
}

static void printEntryFull(const Entry& e) {
    std::cout << "#" << e.id << "  [" << e.ts << "]\n";
    std::cout << e.title << "\n";
    std::cout << "tags: " << joinTags(e.tags) << "\n";
    if (!trim(e.risk).empty()) std::cout << "risk: " << e.risk << "\n";
    if (!trim(e.comments).empty()) std::cout << "comments:\n" << e.comments << "\n";
}

// ---------------------------
// CLI parsing
// ---------------------------
static void usage() {
    std::cout <<
R"(devlog - a tiny project development log

Usage:
  devlog init
  devlog add --title "..." [--comments "..."] [--tags "a,b,c"] [--risk "..."]
  devlog list [--limit N]
  devlog show <id>
  devlog search <text>
  devlog export [--out CHANGELOG.md]

Examples:
  devlog init
  devlog add --title "Add login endpoint" --comments "Check brute force limits" --tags "api,security" --risk "Rate limit required"
  devlog list --limit 20
  devlog show 3
  devlog search upload
  devlog export --out DEVLOG.md
)";
}

static std::optional<std::string> getArgValue(int argc, char** argv, const std::string& key) {
    for (int i = 0; i < argc; i++) {
        if (argv[i] == key && i + 1 < argc) return std::string(argv[i + 1]);
    }
    return std::nullopt;
}

static bool hasFlag(int argc, char** argv, const std::string& key) {
    for (int i = 0; i < argc; i++) if (argv[i] == key) return true;
    return false;
}

static void cmdInit() {
    ensureInit();
    std::cout << "Initialized " << devlogDir().string() << "\n";
}

static void cmdAdd(int argc, char** argv) {
    ensureInit();
    auto title = getArgValue(argc, argv, std::string("--title"));
    if (!title || trim(*title).empty()) {
        std::cerr << "Error: --title is required.\n";
        return;
    }

    auto comments = getArgValue(argc, argv, std::string("--comments")).value_or("");
    auto tagsCsv  = getArgValue(argc, argv, std::string("--tags")).value_or("");
    auto risk     = getArgValue(argc, argv, std::string("--risk")).value_or("");

    auto items = loadAll();
    Entry e;
    e.id = nextId(items);
    e.ts = nowTimestamp();
    e.title = trim(*title);
    e.comments = comments;
    e.tags = splitCSV(tagsCsv);
    e.risk = risk;

    writeEntry(e);
    std::cout << "Added entry #" << e.id << "\n";
}

static void cmdList(int argc, char** argv) {
    ensureInit();
    auto items = loadAll();

    size_t limit = 0;
    if (auto s = getArgValue(argc, argv, std::string("--limit"))) {
        limit = static_cast<size_t>(std::stoul(*s));
    }
    printList(items, limit);
}

static void cmdShow(int argc, char** argv) {
    ensureInit();
    if (argc < 3) { std::cerr << "Error: missing <id>\n"; return; }
    int id = std::stoi(argv[2]);

    auto items = loadAll();
    for (const auto& e : items) {
        if (e.id == id) {
            printEntryFull(e);
            return;
        }
    }
    std::cerr << "Entry not found: " << id << "\n";
}

static void cmdSearch(int argc, char** argv) {
    ensureInit();
    if (argc < 3) { std::cerr << "Error: missing <text>\n"; return; }
    std::string q = toLower(argv[2]);

    auto items = loadAll();
    std::vector<Entry> matches;
    for (const auto& e : items) {
        std::string blob = toLower(e.title + "\n" + e.comments + "\n" + e.risk);
        if (blob.find(q) != std::string::npos) matches.push_back(e);
    }

    if (matches.empty()) {
        std::cout << "No matches for: " << argv[2] << "\n";
        return;
    }
    printList(matches, 0);
}

static void cmdExport(int argc, char** argv) {
    ensureInit();
    auto outPath = getArgValue(argc, argv, std::string("--out")).value_or("DEVLOG.md");

    auto items = loadAll();
    std::ofstream out(outPath);
    if (!out) { std::cerr << "Could not write to " << outPath << "\n"; return; }

    out << "# DevLog\n\n";
    // oldest first for changelog readability
    for (const auto& e : items) {
        out << "## #" << e.id << " — " << e.title << "\n\n";
        out << "- Time: " << e.ts << "\n";
        out << "- Tags: " << joinTags(e.tags) << "\n";
        if (!trim(e.risk).empty()) out << "- Risk: " << e.risk << "\n";
        if (!trim(e.comments).empty()) out << "\n" << e.comments << "\n";
        out << "\n";
    }

    std::cout << "Exported to " << outPath << "\n";
}

int main(int argc, char** argv) {
    if (argc < 2) { usage(); return 1; }

    std::string cmd = argv[1];
    if (cmd == "init") cmdInit();
    else if (cmd == "add") cmdAdd(argc, argv);
    else if (cmd == "list") cmdList(argc, argv);
    else if (cmd == "show") cmdShow(argc, argv);
    else if (cmd == "search") cmdSearch(argc, argv);
    else if (cmd == "export") cmdExport(argc, argv);
    else { usage(); return 1; }

    return 0;
}
