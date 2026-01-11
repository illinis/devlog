#include <algorithm>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <set>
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

static std::string join(const std::vector<std::string>& v, const std::string& sep) {
    std::ostringstream oss;
    for (size_t i = 0; i < v.size(); i++) {
        if (i) oss << sep;
        oss << v[i];
    }
    return oss.str();
}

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

static fs::path devlogDir() { return fs::current_path() / ".devlog"; }
static fs::path eventsFile() { return devlogDir() / "events.jsonl"; }

static void ensureInit() {
    if (!fs::exists(devlogDir())) fs::create_directories(devlogDir());
    if (!fs::exists(eventsFile())) {
        std::ofstream out(eventsFile());
        out << "";
    }
}

static std::optional<std::string> getArgValue(int argc, char** argv, const std::string& key) {
    for (int i = 0; i < argc; i++) {
        if (std::string(argv[i]) == key && i + 1 < argc) return std::string(argv[i + 1]);
    }
    return std::nullopt;
}

static bool hasFlag(int argc, char** argv, const std::string& key) {
    for (int i = 0; i < argc; i++) if (std::string(argv[i]) == key) return true;
    return false;
}

// ---------------------------
// Minimal JSON scanning/parsing (only for our own emitted JSON)
// ---------------------------
static bool jsonHasKey(const std::string& line, const std::string& key) {
    std::string needle = "\"" + key + "\":";
    return line.find(needle) != std::string::npos;
}

static std::optional<std::string> findJsonString(const std::string& line, const std::string& key) {
    std::string needle = "\"" + key + "\":";
    auto pos = line.find(needle);
    if (pos == std::string::npos) return std::nullopt;
    pos += needle.size();
    while (pos < line.size() && std::isspace((unsigned char)line[pos])) pos++;
    if (pos >= line.size() || line[pos] != '"') return std::nullopt;
    pos++;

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
                default:  out += e; break;
            }
        } else if (c == '"') {
            return out;
        } else out += c;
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
            } else val += c;
        }

        while (pos < line.size() && std::isspace((unsigned char)line[pos])) pos++;
        if (pos < line.size() && line[pos] == ',') pos++;
    }
    return out;
}

// ---------------------------
// Domain
// ---------------------------
static bool isValidStatus(const std::string& s) {
    static std::set<std::string> ok = {"todo","doing","blocked","done","canceled"};
    return ok.count(s) > 0;
}

static int prioRank(const std::string& p) {
    // smaller = more important
    if (p == "P0") return 0;
    if (p == "P1") return 1;
    if (p == "P2") return 2;
    if (p == "P3") return 3;
    return 9;
}

struct Task {
    int id{};
    std::string created_ts;
    std::string updated_ts;

    std::string title;
    std::string desc;
    std::string prio = "P2";
    std::string status = "todo";
    std::string due;          // YYYY-MM-DD
    std::vector<std::string> tags;
    std::string block_reason; // if blocked
};

struct LogEntry {
    int id{};
    std::string ts;
    int task_id{};
    std::string type; // note/risk/vuln/decision/obs/debug
    std::string msg;
};

struct State {
    std::map<int, Task> tasks;
    std::vector<LogEntry> logs;
    int max_task_id = 0;
    int max_log_id = 0;
};

static void writeEventLine(const std::string& jsonLine) {
    std::ofstream out(eventsFile(), std::ios::app);
    if (!out) throw std::runtime_error("Could not open events file for append.");
    out << jsonLine << "\n";
}

static std::string tagsToJsonArray(const std::vector<std::string>& tags) {
    std::ostringstream oss;
    oss << "[";
    for (size_t i = 0; i < tags.size(); i++) {
        if (i) oss << ",";
        oss << "\"" << jsonEscape(tags[i]) << "\"";
    }
    oss << "]";
    return oss.str();
}

static State loadState() {
    State st;
    std::ifstream in(eventsFile());
    if (!in) return st;

    std::string line;
    while (std::getline(in, line)) {
        auto etype = findJsonString(line, "etype");
        if (!etype) continue;

        if (*etype == "task.create") {
            auto id = findJsonInt(line, "id");
            auto ts = findJsonString(line, "ts");
            auto title = findJsonString(line, "title");
            if (!id || !ts || !title) continue;

            Task t;
            t.id = *id;
            t.created_ts = *ts;
            t.updated_ts = *ts;
            t.title = *title;
            t.desc = findJsonString(line, "desc").value_or("");
            t.prio = findJsonString(line, "prio").value_or("P2");
            t.status = findJsonString(line, "status").value_or("todo");
            t.due = findJsonString(line, "due").value_or("");
            t.tags = findJsonStringArray(line, "tags");

            st.tasks[t.id] = t;
            st.max_task_id = std::max(st.max_task_id, t.id);
        } else if (*etype == "task.edit") {
            auto id = findJsonInt(line, "id");
            auto ts = findJsonString(line, "ts");
            if (!id || !ts) continue;
            auto it = st.tasks.find(*id);
            if (it == st.tasks.end()) continue;

            Task& t = it->second;
            t.updated_ts = *ts;

            if (jsonHasKey(line, "title")) t.title = findJsonString(line, "title").value_or(t.title);
            if (jsonHasKey(line, "desc"))  t.desc  = findJsonString(line, "desc").value_or(t.desc);
            if (jsonHasKey(line, "prio"))  t.prio  = findJsonString(line, "prio").value_or(t.prio);
            if (jsonHasKey(line, "due"))   t.due   = findJsonString(line, "due").value_or(t.due);
            if (jsonHasKey(line, "tags"))  t.tags  = findJsonStringArray(line, "tags");
        } else if (*etype == "task.status") {
            auto id = findJsonInt(line, "id");
            auto ts = findJsonString(line, "ts");
            auto status = findJsonString(line, "status");
            if (!id || !ts || !status) continue;
            auto it = st.tasks.find(*id);
            if (it == st.tasks.end()) continue;

            Task& t = it->second;
            t.updated_ts = *ts;
            t.status = *status;

            // block reason optional
            if (t.status == "blocked") {
                t.block_reason = findJsonString(line, "reason").value_or(t.block_reason);
            } else {
                t.block_reason.clear();
            }
        } else if (*etype == "log.add") {
            auto lid = findJsonInt(line, "log_id");
            auto ts = findJsonString(line, "ts");
            auto tid = findJsonInt(line, "task_id");
            auto ltype = findJsonString(line, "ltype");
            auto msg = findJsonString(line, "msg");
            if (!lid || !ts || !tid || !ltype || !msg) continue;

            LogEntry le;
            le.id = *lid;
            le.ts = *ts;
            le.task_id = *tid;
            le.type = *ltype;
            le.msg = *msg;

            st.logs.push_back(le);
            st.max_log_id = std::max(st.max_log_id, le.id);
        }
    }
    return st;
}

static std::string tagsHuman(const std::vector<std::string>& tags) {
    return tags.empty() ? "-" : join(tags, ", ");
}

static bool containsText(const Task& t, const std::string& qLower) {
    std::string blob = toLower(t.title + "\n" + t.desc + "\n" + tagsHuman(t.tags) + "\n" + t.status + "\n" + t.prio);
    return blob.find(qLower) != std::string::npos;
}

static bool containsText(const LogEntry& l, const std::string& qLower) {
    std::string blob = toLower(l.type + "\n" + l.msg);
    return blob.find(qLower) != std::string::npos;
}

// ---------------------------
// Output
// ---------------------------
static void printTaskRow(const Task& t) {
    std::cout << "#" << t.id << " [" << t.status << "] " << t.title;
    if (!trim(t.prio).empty()) std::cout << " (" << t.prio << ")";
    if (!trim(t.due).empty()) std::cout << " due:" << t.due;
    std::cout << "\n";
    std::cout << "    tags: " << tagsHuman(t.tags) << "\n";
    if (!trim(t.desc).empty()) {
        std::string d = t.desc;
        if (d.size() > 140) d = d.substr(0, 137) + "...";
        std::cout << "    desc: " << d << "\n";
    }
    if (t.status == "blocked" && !trim(t.block_reason).empty()) {
        std::cout << "  reason: " << t.block_reason << "\n";
    }
}

static void printTaskFull(const Task& t, const std::vector<LogEntry>& logs) {
    std::cout << "#" << t.id << " [" << t.status << "] " << t.title << "\n";
    std::cout << "prio: " << t.prio << "\n";
    std::cout << "due:  " << (trim(t.due).empty() ? "-" : t.due) << "\n";
    std::cout << "tags: " << tagsHuman(t.tags) << "\n";
    std::cout << "created: " << t.created_ts << "\n";
    std::cout << "updated: " << t.updated_ts << "\n";
    if (t.status == "blocked" && !trim(t.block_reason).empty())
        std::cout << "blocked reason: " << t.block_reason << "\n";
    if (!trim(t.desc).empty())
        std::cout << "\n" << t.desc << "\n";

    std::cout << "\nLogs:\n";
    bool any = false;
    for (const auto& l : logs) {
        if (l.task_id == t.id) {
            any = true;
            std::cout << "  - L" << l.id << " [" << l.ts << "] (" << l.type << ") " << l.msg << "\n";
        }
    }
    if (!any) std::cout << "  (none)\n";
}

static bool isOverdue(const Task& t) {
    // Very lightweight: compare strings YYYY-MM-DD lexicographically
    // (works when format is correct)
    if (trim(t.due).empty()) return false;
    std::string today = nowTimestamp().substr(0, 10);
    return t.due < today && (t.status != "done" && t.status != "canceled");
}

static void cmdStatus(const State& st) {
    std::map<std::string, int> counts;
    for (const auto& [id, t] : st.tasks) counts[t.status]++;

    std::cout << "DevLog status\n";
    std::cout << "------------------------------------------------------------\n";
    std::cout << "Tasks: " << st.tasks.size()
              << " | todo " << counts["todo"]
              << " | doing " << counts["doing"]
              << " | blocked " << counts["blocked"]
              << " | done " << counts["done"]
              << " | canceled " << counts["canceled"] << "\n\n";

    // In progress
    std::cout << "In progress\n";
    std::cout << "------------------------------------------------------------\n";
    bool any = false;
    for (const auto& [id, t] : st.tasks) {
        if (t.status == "doing") { printTaskRow(t); std::cout << "\n"; any = true; }
    }
    if (!any) std::cout << "(none)\n\n";

    // Blocked
    std::cout << "Blocked\n";
    std::cout << "------------------------------------------------------------\n";
    any = false;
    for (const auto& [id, t] : st.tasks) {
        if (t.status == "blocked") { printTaskRow(t); std::cout << "\n"; any = true; }
    }
    if (!any) std::cout << "(none)\n\n";

    // Overdue / due soon
    std::cout << "Overdue\n";
    std::cout << "------------------------------------------------------------\n";
    any = false;
    for (const auto& [id, t] : st.tasks) {
        if (isOverdue(t)) { printTaskRow(t); std::cout << "\n"; any = true; }
    }
    if (!any) std::cout << "(none)\n\n";

    // Top todo by priority
    std::cout << "Top todo\n";
    std::cout << "------------------------------------------------------------\n";
    std::vector<Task> todos;
    for (const auto& [id, t] : st.tasks) if (t.status == "todo") todos.push_back(t);
    std::sort(todos.begin(), todos.end(), [](const Task& a, const Task& b){
        if (prioRank(a.prio) != prioRank(b.prio)) return prioRank(a.prio) < prioRank(b.prio);
        if (a.due != b.due) return a.due < b.due;
        return a.id < b.id;
    });
    if (todos.empty()) std::cout << "(none)\n\n";
    else {
        size_t limit = std::min<size_t>(5, todos.size());
        for (size_t i = 0; i < limit; i++) { printTaskRow(todos[i]); std::cout << "\n"; }
    }

    // Recent logs (last N)
    std::cout << "Recent activity\n";
    std::cout << "------------------------------------------------------------\n";
    if (st.logs.empty()) {
        std::cout << "(none)\n";
        return;
    }
    int shown = 0;
    for (auto it = st.logs.rbegin(); it != st.logs.rend() && shown < 8; ++it) {
        const auto& l = *it;
        std::cout << "L" << l.id << " [" << l.ts << "] task #" << l.task_id << " (" << l.type << "): " << l.msg << "\n";
        shown++;
    }
}

static void usage() {
    std::cout <<
R"(devlog - tiny per-project task tracker + dev journal

Setup:
  devlog init

Tasks:
  devlog task add "Title" [--desc "..."] [--prio P0|P1|P2|P3] [--due YYYY-MM-DD] [--tags "a,b,c"]
  devlog task list [--status todo|doing|blocked|done|canceled] [--tag X] [--text "query"] [--overdue]
  devlog task show <id>
  devlog task start <id>
  devlog task done <id> [--note "message"]
  devlog task block <id> --reason "..."
  devlog task cancel <id> [--reason "..."]
  devlog task edit <id> [--title "..."] [--desc "..."] [--prio P0|P1|P2|P3] [--due YYYY-MM-DD] [--tags "a,b,c"]

Logs:
  devlog note <task_id> "message" [--type note|risk|vuln|decision|obs|debug]
  devlog log list [--task <id>] [--type <type>] [--text "query"]

Overview:
  devlog status
  devlog search "query"

Examples:
  devlog task add "Refactor auth" --prio P1 --tags backend,security
  devlog task start 3
  devlog note 3 "Add rate limiting to login" --type risk
  devlog status
)";
}

// ---------------------------
// Commands: Task + Log events
// ---------------------------
static void emitTaskCreate(int id, const std::string& title, const std::string& desc,
                           const std::string& prio, const std::string& due,
                           const std::vector<std::string>& tags) {
    std::string ts = nowTimestamp();
    std::ostringstream oss;
    oss << "{"
        << "\"etype\":\"task.create\","
        << "\"id\":" << id << ","
        << "\"ts\":\"" << jsonEscape(ts) << "\","
        << "\"title\":\"" << jsonEscape(title) << "\","
        << "\"desc\":\"" << jsonEscape(desc) << "\","
        << "\"prio\":\"" << jsonEscape(prio) << "\","
        << "\"status\":\"todo\","
        << "\"due\":\"" << jsonEscape(due) << "\","
        << "\"tags\":" << tagsToJsonArray(tags)
        << "}";
    writeEventLine(oss.str());
}

static void emitTaskEdit(int id, const std::optional<std::string>& title,
                         const std::optional<std::string>& desc,
                         const std::optional<std::string>& prio,
                         const std::optional<std::string>& due,
                         const std::optional<std::vector<std::string>>& tags) {
    std::string ts = nowTimestamp();
    std::ostringstream oss;
    oss << "{"
        << "\"etype\":\"task.edit\","
        << "\"id\":" << id << ","
        << "\"ts\":\"" << jsonEscape(ts) << "\"";

    if (title) oss << ",\"title\":\"" << jsonEscape(*title) << "\"";
    if (desc)  oss << ",\"desc\":\"" << jsonEscape(*desc) << "\"";
    if (prio)  oss << ",\"prio\":\"" << jsonEscape(*prio) << "\"";
    if (due)   oss << ",\"due\":\"" << jsonEscape(*due) << "\"";
    if (tags)  oss << ",\"tags\":" << tagsToJsonArray(*tags);

    oss << "}";
    writeEventLine(oss.str());
}

static void emitTaskStatus(int id, const std::string& status, const std::string& reason = "") {
    std::string ts = nowTimestamp();
    std::ostringstream oss;
    oss << "{"
        << "\"etype\":\"task.status\","
        << "\"id\":" << id << ","
        << "\"ts\":\"" << jsonEscape(ts) << "\","
        << "\"status\":\"" << jsonEscape(status) << "\"";
    if (!trim(reason).empty()) oss << ",\"reason\":\"" << jsonEscape(reason) << "\"";
    oss << "}";
    writeEventLine(oss.str());
}

static void emitLogAdd(int log_id, int task_id, const std::string& type, const std::string& msg) {
    std::string ts = nowTimestamp();
    std::ostringstream oss;
    oss << "{"
        << "\"etype\":\"log.add\","
        << "\"log_id\":" << log_id << ","
        << "\"ts\":\"" << jsonEscape(ts) << "\","
        << "\"task_id\":" << task_id << ","
        << "\"ltype\":\"" << jsonEscape(type) << "\","
        << "\"msg\":\"" << jsonEscape(msg) << "\""
        << "}";
    writeEventLine(oss.str());
}

// ---------------------------
// Implement CLI
// ---------------------------
static void cmdInit() {
    ensureInit();
    std::cout << "Initialized " << devlogDir().string() << "\n";
}

static void cmdTaskAdd(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task title.\n"; return; }

    std::string title = trim(argv[3]);
    if (title.empty()) { std::cerr << "Error: task title cannot be empty.\n"; return; }

    std::string desc = getArgValue(argc, argv, "--desc").value_or("");
    std::string prio = getArgValue(argc, argv, "--prio").value_or("P2");
    std::string due  = getArgValue(argc, argv, "--due").value_or("");
    std::vector<std::string> tags = splitCSV(getArgValue(argc, argv, "--tags").value_or(""));

    State st = loadState();
    int id = st.max_task_id + 1;

    emitTaskCreate(id, title, desc, prio, due, tags);
    std::cout << "Added task #" << id << "\n";
}

static void cmdTaskList(int argc, char** argv) {
    ensureInit();
    State st = loadState();

    std::optional<std::string> status = getArgValue(argc, argv, "--status");
    std::optional<std::string> tag = getArgValue(argc, argv, "--tag");
    std::optional<std::string> text = getArgValue(argc, argv, "--text");
    bool overdueOnly = hasFlag(argc, argv, "--overdue");

    std::vector<Task> out;
    for (const auto& [id, t] : st.tasks) {
        if (status && t.status != *status) continue;
        if (tag) {
            bool ok = false;
            for (const auto& tg : t.tags) if (toLower(tg) == toLower(*tag)) ok = true;
            if (!ok) continue;
        }
        if (text && !containsText(t, toLower(*text))) continue;
        if (overdueOnly && !isOverdue(t)) continue;
        out.push_back(t);
    }

    std::sort(out.begin(), out.end(), [](const Task& a, const Task& b){
        // show doing first, then blocked, then todo, then done/canceled
        auto bucket = [](const std::string& s){
            if (s == "doing") return 0;
            if (s == "blocked") return 1;
            if (s == "todo") return 2;
            if (s == "done") return 3;
            if (s == "canceled") return 4;
            return 9;
        };
        if (bucket(a.status) != bucket(b.status)) return bucket(a.status) < bucket(b.status);
        if (prioRank(a.prio) != prioRank(b.prio)) return prioRank(a.prio) < prioRank(b.prio);
        if (a.due != b.due) return a.due < b.due;
        return a.id < b.id;
    });

    std::cout << "Tasks (" << out.size() << ")\n";
    std::cout << "------------------------------------------------------------\n";
    if (out.empty()) { std::cout << "(none)\n"; return; }
    for (const auto& t : out) {
        printTaskRow(t);
        std::cout << "\n";
    }
}

static void cmdTaskShow(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task id.\n"; return; }
    int id = std::stoi(argv[3]);
    State st = loadState();

    auto it = st.tasks.find(id);
    if (it == st.tasks.end()) { std::cerr << "Task not found: " << id << "\n"; return; }
    printTaskFull(it->second, st.logs);
}

static void cmdTaskStart(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task id.\n"; return; }
    int id = std::stoi(argv[3]);
    State st = loadState();
    if (!st.tasks.count(id)) { std::cerr << "Task not found: " << id << "\n"; return; }

    emitTaskStatus(id, "doing");
    std::cout << "Task #" << id << " -> doing\n";
}

static void cmdTaskDone(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task id.\n"; return; }
    int id = std::stoi(argv[3]);

    State st = loadState();
    if (!st.tasks.count(id)) { std::cerr << "Task not found: " << id << "\n"; return; }

    emitTaskStatus(id, "done");
    std::cout << "Task #" << id << " -> done\n";

    auto note = getArgValue(argc, argv, "--note");
    if (note && !trim(*note).empty()) {
        emitLogAdd(st.max_log_id + 1, id, "note", *note);
        std::cout << "Added note L" << (st.max_log_id + 1) << "\n";
    }
}

static void cmdTaskBlock(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task id.\n"; return; }
    int id = std::stoi(argv[3]);

    auto reason = getArgValue(argc, argv, "--reason");
    if (!reason || trim(*reason).empty()) { std::cerr << "Error: --reason is required.\n"; return; }

    State st = loadState();
    if (!st.tasks.count(id)) { std::cerr << "Task not found: " << id << "\n"; return; }

    emitTaskStatus(id, "blocked", *reason);
    std::cout << "Task #" << id << " -> blocked\n";
}

static void cmdTaskCancel(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task id.\n"; return; }
    int id = std::stoi(argv[3]);

    State st = loadState();
    if (!st.tasks.count(id)) { std::cerr << "Task not found: " << id << "\n"; return; }

    auto reason = getArgValue(argc, argv, "--reason").value_or("");
    emitTaskStatus(id, "canceled", reason);
    std::cout << "Task #" << id << " -> canceled\n";
}

static void cmdTaskEdit(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task id.\n"; return; }
    int id = std::stoi(argv[3]);

    State st = loadState();
    if (!st.tasks.count(id)) { std::cerr << "Task not found: " << id << "\n"; return; }

    std::optional<std::string> title = getArgValue(argc, argv, "--title");
    std::optional<std::string> desc  = getArgValue(argc, argv, "--desc");
    std::optional<std::string> prio  = getArgValue(argc, argv, "--prio");
    std::optional<std::string> due   = getArgValue(argc, argv, "--due");
    std::optional<std::vector<std::string>> tags;

    if (auto t = getArgValue(argc, argv, "--tags")) {
        tags = splitCSV(*t);
    }

    if (!title && !desc && !prio && !due && !tags) {
        std::cerr << "Nothing to edit. Provide at least one of: --title --desc --prio --due --tags\n";
        return;
    }

    emitTaskEdit(id, title, desc, prio, due, tags);
    std::cout << "Edited task #" << id << "\n";
}

static void cmdNote(int argc, char** argv) {
    ensureInit();
    if (argc < 4) { std::cerr << "Error: missing task id.\n"; return; }
    if (argc < 5) { std::cerr << "Error: missing message.\n"; return; }

    int task_id = std::stoi(argv[2 + 1]); // argv[3] but keep clarity
    std::string msg = argv[4];

    std::string type = getArgValue(argc, argv, "--type").value_or("note");
    State st = loadState();
    if (!st.tasks.count(task_id)) { std::cerr << "Task not found: " << task_id << "\n"; return; }

    int log_id = st.max_log_id + 1;
    emitLogAdd(log_id, task_id, type, msg);
    std::cout << "Added log L" << log_id << " to task #" << task_id << "\n";
}

static void cmdLogList(int argc, char** argv) {
    ensureInit();
    State st = loadState();

    std::optional<int> task_id;
    if (auto s = getArgValue(argc, argv, "--task")) task_id = std::stoi(*s);
    std::optional<std::string> type = getArgValue(argc, argv, "--type");
    std::optional<std::string> text = getArgValue(argc, argv, "--text");

    std::cout << "Logs (" << st.logs.size() << " total)\n";
    std::cout << "------------------------------------------------------------\n";
    bool any = false;
    for (auto it = st.logs.rbegin(); it != st.logs.rend(); ++it) {
        const auto& l = *it;
        if (task_id && l.task_id != *task_id) continue;
        if (type && toLower(l.type) != toLower(*type)) continue;
        if (text && !containsText(l, toLower(*text))) continue;

        any = true;
        std::cout << "L" << l.id << " [" << l.ts << "] task #" << l.task_id
                  << " (" << l.type << "): " << l.msg << "\n";
    }
    if (!any) std::cout << "(none)\n";
}

static void cmdSearch(int argc, char** argv) {
    ensureInit();
    if (argc < 3) { std::cerr << "Error: missing query.\n"; return; }
    std::string q = toLower(argv[2]);
    State st = loadState();

    std::cout << "Search: \"" << argv[2] << "\"\n";
    std::cout << "------------------------------------------------------------\n";

    // Tasks
    std::vector<Task> tasks;
    for (const auto& [id, t] : st.tasks) if (containsText(t, q)) tasks.push_back(t);
    std::sort(tasks.begin(), tasks.end(), [](const Task& a, const Task& b){ return a.id < b.id; });

    std::cout << "Tasks matched: " << tasks.size() << "\n";
    for (const auto& t : tasks) {
        std::cout << "  #" << t.id << " [" << t.status << "] " << t.title << "\n";
    }
    std::cout << "\n";

    // Logs
    int logMatches = 0;
    for (const auto& l : st.logs) if (containsText(l, q)) logMatches++;
    std::cout << "Logs matched: " << logMatches << "\n";
    for (auto it = st.logs.rbegin(); it != st.logs.rend(); ++it) {
        const auto& l = *it;
        if (!containsText(l, q)) continue;
        std::cout << "  L" << l.id << " task #" << l.task_id << " (" << l.type << "): " << l.msg << "\n";
    }
}

int main(int argc, char** argv) {
    if (argc < 2) { usage(); return 1; }

    std::string cmd = argv[1];

    try {
        if (cmd == "init") {
            cmdInit();
            return 0;
        }

        // Overview
        if (cmd == "status") {
            ensureInit();
            cmdStatus(loadState());
            return 0;
        }

        if (cmd == "search") {
            cmdSearch(argc, argv);
            return 0;
        }

        // Task namespace
        if (cmd == "task") {
            if (argc < 3) { usage(); return 1; }
            std::string sub = argv[2];

            if (sub == "add") cmdTaskAdd(argc, argv);
            else if (sub == "list") cmdTaskList(argc, argv);
            else if (sub == "show") cmdTaskShow(argc, argv);
            else if (sub == "start") cmdTaskStart(argc, argv);
            else if (sub == "done") cmdTaskDone(argc, argv);
            else if (sub == "block") cmdTaskBlock(argc, argv);
            else if (sub == "cancel") cmdTaskCancel(argc, argv);
            else if (sub == "edit") cmdTaskEdit(argc, argv);
            else usage();
            return 0;
        }

        // Logs
        if (cmd == "note") {
            // devlog note <task_id> "message" [--type ...]
            cmdNote(argc, argv);
            return 0;
        }

        if (cmd == "log") {
            if (argc < 3) { usage(); return 1; }
            std::string sub = argv[2];
            if (sub == "list") cmdLogList(argc, argv);
            else usage();
            return 0;
        }

        usage();
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "Fatal: " << ex.what() << "\n";
        return 2;
    }
}
