// Small (Pawn predecessor) abstract machine, file/amx version 6, as used by PSBBN's bn engine.
// Single-threaded and resumable: a script yields with `sleep` (HALT 12) and is continued next frame.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <functional>

namespace bn {

using cell = int32_t;
using ucell = uint32_t;

enum AmxErr {
    AMX_ERR_NONE = 0, AMX_ERR_EXIT = 1, AMX_ERR_ASSERT = 2, AMX_ERR_STACKERR = 3, AMX_ERR_BOUNDS = 4,
    AMX_ERR_MEMACCESS = 5, AMX_ERR_INVINSTR = 6, AMX_ERR_STACKLOW = 7, AMX_ERR_HEAPLOW = 8,
    AMX_ERR_CALLBACK = 9, AMX_ERR_NATIVE = 10, AMX_ERR_DIVIDE = 11, AMX_ERR_SLEEP = 12,
    AMX_ERR_FORMAT = 17, AMX_ERR_NOTFOUND = 19, AMX_ERR_INDEX = 20,
};

constexpr int AMX_EXEC_MAIN = -1;
constexpr int AMX_EXEC_CONT = -2;

class Amx;
// Native: params[0] = argument byte count, params[1..] = arguments. Return value goes to PRI.
// A native may call amx.raise(code) to abort/suspend execution after it returns.
using Native = std::function<cell(Amx&, const cell* params)>;

class Amx {
public:
    bool load(const std::vector<uint8_t>& file, std::string* err = nullptr);

    // Runs `index` (AMX_EXEC_MAIN, a public index, or AMX_EXEC_CONT to resume a sleeping script).
    // Returns an AmxErr. AMX_ERR_SLEEP means the script yielded and can be continued.
    int exec(cell* retval, int index);
    // Pushes a cell argument for the next exec() of a public function (pushed in reverse order by caller).
    void push(cell v);
    // Allocates a string on the heap and pushes its address (for public calls with string args).
    void pushString(const std::string& s);

    int findPublic(const std::string& name) const;
    int findNative(const std::string& name) const;
    const std::vector<std::string>& nativeNames() const { return natNames_; }
    void bindNative(int index, Native fn) { natives_[index] = std::move(fn); }

    // Memory access (data-segment relative addresses). Returns nullptr if out of range.
    cell* addr(cell a);
    std::string getString(cell a);                       // handles packed and unpacked
    void setString(cell a, const std::string& s, bool packed, int maxCells);
    void raise(int code) { pendingError_ = code; }

    // Script-defined user data slots (mirrors bn's amx_SetUserData tags such as 'HOBJ').
    std::unordered_map<uint32_t, intptr_t> userData;

    bool sleeping() const { return sleeping_; }
    cell pubVar(const std::string& name, bool* found = nullptr);
    bool setPubVar(const std::string& name, cell v);
    std::string name; // for logs

private:
    std::vector<uint8_t> code_;   // expanded code segment (bytes, cell aligned)
    std::vector<uint8_t> data_;   // data + heap + stack (size = stp)
    std::vector<std::string> natNames_;
    std::vector<Native> natives_;
    std::vector<std::pair<std::string, ucell>> publics_;
    std::vector<std::pair<std::string, ucell>> pubvars_;
    ucell cipMain_ = 0; bool hasMain_ = false;
    cell hea_ = 0, hlw_ = 0, stp_ = 0, stk_ = 0, frm_ = 0;
    // saved state for continuation
    cell pri_ = 0, alt_ = 0, cip_ = 0;
    cell resetStk_ = 0, resetHea_ = 0;
    bool sleeping_ = false;
    int pendingError_ = 0;
    int pushedArgs_ = 0;
    int run(cell* retval);
};

} // namespace bn
