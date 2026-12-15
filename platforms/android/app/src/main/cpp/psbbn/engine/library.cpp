// Game library: scans ROM folders and presents them to the PSBBN scripts as rows of the sce_game table
// (the table the Game Collection reads with datSQLExec). Each game gets a pseudo HDD-app URI
// "pfs:/PP.ROMnnnn", which the boot natives map back to the file to hand to ARMSX2 / ARMSX1.
#include "engine.h"
#include "log.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>

namespace bn {

namespace {
std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

std::string ext(const std::string& name) {
    size_t d = name.rfind('.');
    return d == std::string::npos ? "" : lower(name.substr(d + 1));
}

// "Ico (USA) [!].iso" -> "Ico"
std::string cleanTitle(const std::string& file) {
    std::string t = file.substr(0, file.rfind('.'));
    if (lower(t).size() > 4 && lower(t).substr(t.size() - 4) == ".iso") t = t.substr(0, t.size() - 4); // .iso.gz
    std::string out;
    int depth = 0;
    for (char ch : t) {
        if (ch == '(' || ch == '[') { depth++; continue; }
        if (ch == ')' || ch == ']') { if (depth) depth--; continue; }
        if (!depth) out += ch == '_' ? ' ' : ch;
    }
    while (!out.empty() && isspace((unsigned char)out.back())) out.pop_back();
    while (!out.empty() && isspace((unsigned char)out.front())) out.erase(out.begin());
    return out.empty() ? t : out;
}

// SQL string literal escaping is not needed (rows are built directly), but titles must not contain the
// characters the scripts use as separators in their own sprintf'd strings.
std::string safe(std::string s) { for (auto& c : s) if (c == '\'' ) c = '`'; return s; }

int platformOfDir(const std::string& dirName) {
    std::string d = lower(dirName);
    if (d.find("ps2") != std::string::npos || d.find("playstation 2") != std::string::npos || d == "pcsx2" || d == "armsx2") return 2;
    if (d.find("psx") != std::string::npos || d.find("ps1") != std::string::npos || d == "psone" ||
        d.find("playstation") != std::string::npos) return 1;
    return 0;
}

bool isFile(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode); }

// Cover art: "<name>.png|jpg" beside the ROM, or in a "covers" / "media/covers" folder beside it
// (also matching the title without the "(USA)" style tags).
std::string findCover(const std::string& dir, const std::string& file) {
    std::string stem = file.substr(0, file.rfind('.'));
    if (lower(stem).size() > 4 && lower(stem).substr(stem.size() - 4) == ".iso") stem = stem.substr(0, stem.size() - 4);
    std::string title = cleanTitle(file);
    for (const char* sub : {"", "/covers", "/Covers", "/media/covers", "/boxart"})
        for (const std::string& base : {stem, title})
            for (const char* e : {".png", ".jpg", ".jpeg", ".webp", ".PNG", ".JPG"}) {
                std::string p = dir + sub + "/" + base + e;
                if (isFile(p)) return p;
            }
    return "";
}

void scanDir(const std::string& dir, int platform, int depth, std::vector<GameEntry>& out) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) return;
    std::vector<std::string> names;
    while (dirent* e = readdir(dp)) {
        if (e->d_name[0] == '.') continue;
        names.push_back(e->d_name);
    }
    closedir(dp);
    std::sort(names.begin(), names.end());
    // a folder holding .cue / .m3u files: skip the .bin tracks they reference
    bool hasCue = false;
    for (auto& n : names) { std::string x = ext(n); if (x == "cue" || x == "m3u") hasCue = true; }
    for (auto& n : names) {
        std::string path = dir + "/" + n;
        struct stat st;
        if (stat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            std::string ln = lower(n);
            if (ln == "covers" || ln == "media" || ln == "boxart") continue;
            if (depth < 3) {
                int p = platformOfDir(n);
                scanDir(path, p ? p : platform, depth + 1, out);
            }
            continue;
        }
        std::string x = ext(n);
        int p = 0;
        if (x == "iso" || x == "cso" || x == "zso" || x == "gz" || x == "elf") p = platform == 1 ? 1 : 2;
        else if (x == "cue" || x == "pbp" || x == "m3u" || x == "ecm" || x == "img" || x == "mdf") p = 1;
        else if (x == "bin" && !hasCue) p = 1;
        else if (x == "chd") p = platform ? platform : 2;
        if (!p) continue;
        GameEntry g;
        g.cover = findCover(dir, n);
        g.title = cleanTitle(n);
        g.path = path;
        g.platform = p;
        g.mtime = (long long)st.st_mtime;
        out.push_back(g);
    }
}
} // namespace

std::vector<GameEntry> scanGameLibrary(const std::vector<std::string>& roots) {
    std::vector<GameEntry> out;
    std::vector<std::pair<dev_t, ino_t>> seen; // "ROMs" and "roms" are one folder on case-insensitive storage
    for (const std::string& r : roots) {
        struct stat st;
        if (stat(r.c_str(), &st) != 0) continue;
        if (std::find(seen.begin(), seen.end(), std::make_pair(st.st_dev, st.st_ino)) != seen.end()) continue;
        seen.push_back({st.st_dev, st.st_ino});
        size_t s = r.find_last_of('/');
        std::string base = s == std::string::npos ? r : r.substr(s + 1);
        scanDir(r, platformOfDir(base), 0, out);
    }
    // de-duplicate (same file reachable through two roots)
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.path < b.path; });
    out.erase(std::unique(out.begin(), out.end(), [](auto& a, auto& b) { return a.path == b.path; }), out.end());
    LOGI("library: %zu games", out.size());
    return out;
}

void Engine::setGameLibrary(std::vector<GameEntry> games) {
    library = std::move(games);
    gameTable.clear();
    for (size_t i = 0; i < library.size(); i++) {
        const GameEntry& g = library[i];
        char uri[32], res[40], date[32];
        snprintf(uri, sizeof uri, "pfs:/PP.ROM%04zu", i);
        snprintf(res, sizeof res, "%s/res", uri);
        time_t t = (time_t)g.mtime;
        struct tm tmv;
        gmtime_r(&t, &tmv);
        strftime(date, sizeof date, "%Y%m%d%H%M%S", &tmv);
        // column layout from bn's "create table sce_game(...)" (31 columns); values modelled on the
        // Definitive Project's HDD-app rows (e.g. its "Launch Disc" entry)
        std::vector<std::string> row = {
            "0", "0", "128", safe(g.title), "", "0", "", "", "", "", "",
            date, "4096", "1", uri, res, "0", "0", "1", "600", "0", "0",
            g.platform == 1 ? "PlayStation" : "PlayStation 2", "1", "0", "0", "E", "0", "255", "0", "0"};
        gameTable.push_back(std::move(row));
        library[i].uri = uri;
    }
}

const GameEntry* Engine::gameByUri(const std::string& uri) const {
    for (auto& g : library) if (g.uri == uri) return &g;
    // scripts may pass the uri with or without the "pfs:" prefix / slashes
    for (auto& g : library) if (uri.find(g.uri.substr(5)) != std::string::npos) return &g;
    return nullptr;
}

// Minimal SQL for the queries the PSBBN scripts issue against sce_game:
//   select * from sce_game where content_attr = N [order by install_date asc|desc]
//   insert into sce_game values(...)       (settings rows, e.g. content_attr 256)
//   delete / update ...                    (accepted, no effect on scanned games)
bool Engine::execSql(const std::string& sqlIn, std::vector<std::vector<std::string>>& rows) {
    rows.clear();
    std::string sql = lower(sqlIn);
    if (sql.find("sce_game") == std::string::npos) return true; // other tables: empty result
    if (sql.rfind("select", 0) == 0) {
        int attr = -1;
        size_t p = sql.find("content_attr");
        if (p != std::string::npos) {
            p = sql.find('=', p);
            if (p != std::string::npos) attr = atoi(sql.c_str() + p + 1);
        }
        for (auto* table : {&gameTable, &gameExtraRows})
            for (auto& r : *table)
                if (attr < 0 || (r.size() == 31 && atoi(r[30].c_str()) == attr)) rows.push_back(r);
        if (sql.find("order by install_date") != std::string::npos) {
            bool asc = sql.find("install_date asc") != std::string::npos;
            std::stable_sort(rows.begin(), rows.end(), [&](auto& a, auto& b) { return asc ? a[11] < b[11] : a[11] > b[11]; });
        } else if (sql.find("order by title") != std::string::npos) {
            std::stable_sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return lower(a[3]) < lower(b[3]); });
        }
        return true;
    }
    if (sql.rfind("insert", 0) == 0) {
        size_t a = sqlIn.find('('), b = sqlIn.rfind(')');
        if (a == std::string::npos || b == std::string::npos || b <= a) return false;
        std::vector<std::string> row;
        std::string cur;
        bool q = false;
        for (size_t i = a + 1; i < b; i++) {
            char ch = sqlIn[i];
            if (ch == '\'') { if (q && i + 1 < b && sqlIn[i + 1] == '\'') { cur += '\''; i++; } else q = !q; continue; }
            if (ch == ',' && !q) { row.push_back(cur); cur.clear(); continue; }
            if (!q && isspace((unsigned char)ch)) continue;
            cur += ch;
        }
        row.push_back(cur);
        if (row.size() == 31) gameExtraRows.push_back(row);
        return true;
    }
    return true; // delete / update / begin / commit
}

} // namespace bn
