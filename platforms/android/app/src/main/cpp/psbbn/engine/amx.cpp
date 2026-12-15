#include "amx.h"
#include "log.h"
#include <cstring>

namespace bn {

namespace {
enum Op {
    OP_NONE, OP_LOAD_PRI, OP_LOAD_ALT, OP_LOAD_S_PRI, OP_LOAD_S_ALT, OP_LREF_PRI, OP_LREF_ALT, OP_LREF_S_PRI,
    OP_LREF_S_ALT, OP_LOAD_I, OP_LODB_I, OP_CONST_PRI, OP_CONST_ALT, OP_ADDR_PRI, OP_ADDR_ALT, OP_STOR_PRI,
    OP_STOR_ALT, OP_STOR_S_PRI, OP_STOR_S_ALT, OP_SREF_PRI, OP_SREF_ALT, OP_SREF_S_PRI, OP_SREF_S_ALT,
    OP_STOR_I, OP_STRB_I, OP_LIDX, OP_LIDX_B, OP_IDXADDR, OP_IDXADDR_B, OP_ALIGN_PRI, OP_ALIGN_ALT,
    OP_LCTRL, OP_SCTRL, OP_MOVE_PRI, OP_MOVE_ALT, OP_XCHG, OP_PUSH_PRI, OP_PUSH_ALT, OP_PUSH_R, OP_PUSH_C,
    OP_PUSH, OP_PUSH_S, OP_POP_PRI, OP_POP_ALT, OP_STACK, OP_HEAP, OP_PROC, OP_RET, OP_RETN, OP_CALL,
    OP_CALL_PRI, OP_JUMP, OP_JREL, OP_JZER, OP_JNZ, OP_JEQ, OP_JNEQ, OP_JLESS, OP_JLEQ, OP_JGRTR, OP_JGEQ,
    OP_JSLESS, OP_JSLEQ, OP_JSGRTR, OP_JSGEQ, OP_SHL, OP_SHR, OP_SSHR, OP_SHL_C_PRI, OP_SHL_C_ALT,
    OP_SHR_C_PRI, OP_SHR_C_ALT, OP_SMUL, OP_SDIV, OP_SDIV_ALT, OP_UMUL, OP_UDIV, OP_UDIV_ALT, OP_ADD,
    OP_SUB, OP_SUB_ALT, OP_AND, OP_OR, OP_XOR, OP_NOT, OP_NEG, OP_INVERT, OP_ADD_C, OP_SMUL_C, OP_ZERO_PRI,
    OP_ZERO_ALT, OP_ZERO, OP_ZERO_S, OP_SIGN_PRI, OP_SIGN_ALT, OP_EQ, OP_NEQ, OP_LESS, OP_LEQ, OP_GRTR,
    OP_GEQ, OP_SLESS, OP_SLEQ, OP_SGRTR, OP_SGEQ, OP_EQ_C_PRI, OP_EQ_C_ALT, OP_INC_PRI, OP_INC_ALT, OP_INC,
    OP_INC_S, OP_INC_I, OP_DEC_PRI, OP_DEC_ALT, OP_DEC, OP_DEC_S, OP_DEC_I, OP_MOVS, OP_CMPS, OP_FILL,
    OP_HALT, OP_BOUNDS, OP_SYSREQ_PRI, OP_SYSREQ_C, OP_FILE, OP_LINE, OP_SYMBOL, OP_SRANGE, OP_JUMP_PRI,
    OP_SWITCH, OP_CASETBL, OP_SWAP_PRI, OP_SWAP_ALT, OP_PUSHADDR, OP_NOP, OP_SYSREQ_D, OP_SYMTAG, OP_BREAK,
    OP_NUM
};

uint32_t rd32(const std::vector<uint8_t>& d, size_t o) { uint32_t v; memcpy(&v, d.data() + o, 4); return v; }
uint16_t rd16(const std::vector<uint8_t>& d, size_t o) { uint16_t v; memcpy(&v, d.data() + o, 2); return v; }

// Expands Small "compact" encoding: each cell is a big-endian series of 7-bit groups,
// bit 7 = more bytes follow, bit 6 of the first byte = sign.
std::vector<uint8_t> expand(const std::vector<uint8_t>& in, uint32_t cod) {
    std::vector<uint8_t> out(in.begin(), in.begin() + cod);
    size_t i = cod;
    while (i < in.size()) {
        uint32_t c = (in[i] & 0x40) ? 0xffffffffu : 0;
        uint8_t b;
        do { b = in[i++]; c = (c << 7) | (b & 0x7f); } while ((b & 0x80) && i < in.size());
        out.resize(out.size() + 4);
        memcpy(out.data() + out.size() - 4, &c, 4);
    }
    return out;
}
} // namespace

bool Amx::load(const std::vector<uint8_t>& raw, std::string* err) {
    auto fail = [&](const char* m) { if (err) *err = m; return false; };
    if (raw.size() < 0x38 || rd16(raw, 4) != 0xF1E0) return fail("not an AMX");
    uint16_t flags = rd16(raw, 8), defsize = rd16(raw, 10);
    uint32_t cod = rd32(raw, 12), dat = rd32(raw, 16), hea = rd32(raw, 20), stp = rd32(raw, 24);
    int32_t cip = (int32_t)rd32(raw, 28);
    uint32_t pubs = rd32(raw, 32), nats = rd32(raw, 36), libs = rd32(raw, 40), pubv = rd32(raw, 44), tags = rd32(raw, 48);
    std::vector<uint8_t> img = (flags & 4) ? expand(raw, cod) : raw;
    if (img.size() < hea) return fail("expanded image too small");
    auto tbl = [&](uint32_t a, uint32_t b, std::vector<std::pair<std::string, ucell>>& out) {
        for (uint32_t o = a; o + defsize <= b; o += defsize) {
            const char* s = (const char*)img.data() + o + 4;
            out.emplace_back(std::string(s, strnlen(s, defsize - 4)), rd32(img, o));
        }
    };
    std::vector<std::pair<std::string, ucell>> nat;
    tbl(pubs, nats, publics_); tbl(nats, libs, nat); tbl(pubv, tags, pubvars_);
    for (auto& n : nat) natNames_.push_back(n.first);
    natives_.assign(natNames_.size(), nullptr);
    code_.assign(img.begin() + cod, img.begin() + dat);
    data_.assign(stp - dat, 0);
    memcpy(data_.data(), img.data() + dat, hea - dat);
    hea_ = hlw_ = hea - dat;
    stp_ = stp - dat - 4;
    stk_ = frm_ = stp_;
    hasMain_ = cip >= 0; cipMain_ = cip;
    return true;
}

cell* Amx::addr(cell a) {
    if (a < 0 || (size_t)a + 4 > data_.size() || (a & 3)) return nullptr;
    return reinterpret_cast<cell*>(data_.data() + a);
}

std::string Amx::getString(cell a) {
    std::string s;
    cell* p = addr(a);
    if (!p) return s;
    if ((ucell)*p > 0xFFFFFFu) { // packed: 4 chars per cell, first char in the high byte
        for (; addr(a); a += 4) {
            ucell c = (ucell)*addr(a);
            for (int sh = 24; sh >= 0; sh -= 8) { char ch = (char)((c >> sh) & 0xff); if (!ch) return s; s += ch; }
        }
    } else {
        for (; addr(a) && *addr(a); a += 4) s += (char)(*addr(a) & 0xff);
    }
    return s;
}

void Amx::setString(cell a, const std::string& s, bool packed, int maxCells) {
    if (maxCells <= 0) return;
    if (packed) {
        int maxChars = maxCells * 4 - 1;
        size_t n = std::min<size_t>(s.size(), maxChars);
        for (size_t i = 0; i <= n; i += 4) {
            ucell c = 0;
            for (int k = 0; k < 4; k++) { uint8_t ch = (i + k < n) ? (uint8_t)s[i + k] : 0; c |= (ucell)ch << (24 - 8 * k); }
            if (cell* p = addr(a + (cell)i)) *p = (cell)c;
        }
    } else {
        size_t n = std::min<size_t>(s.size(), maxCells - 1);
        for (size_t i = 0; i < n; i++) if (cell* p = addr(a + 4 * (cell)i)) *p = (uint8_t)s[i];
        if (cell* p = addr(a + 4 * (cell)n)) *p = 0;
    }
}

int Amx::findPublic(const std::string& n) const {
    for (size_t i = 0; i < publics_.size(); i++) if (publics_[i].first == n) return (int)i;
    return -1;
}
int Amx::findNative(const std::string& n) const {
    for (size_t i = 0; i < natNames_.size(); i++) if (natNames_[i] == n) return (int)i;
    return -1;
}
cell Amx::pubVar(const std::string& n, bool* found) {
    for (auto& v : pubvars_) if (v.first == n) { if (found) *found = true; cell* p = addr(v.second); return p ? *p : 0; }
    if (found) *found = false;
    return 0;
}
bool Amx::setPubVar(const std::string& n, cell val) {
    for (auto& v : pubvars_) if (v.first == n) { if (cell* p = addr(v.second)) { *p = val; return true; } }
    return false;
}

void Amx::push(cell v) {
    stk_ -= 4;
    if (cell* p = addr(stk_)) *p = v;
    pushedArgs_++;
}
void Amx::pushString(const std::string& s) {
    cell a = hea_;
    int cells = (int)s.size() + 1;
    hea_ += cells * 4;
    setString(a, s, false, cells);
    push(a);
}

int Amx::exec(cell* retval, int index) {
    if (index == AMX_EXEC_CONT) {
        if (!sleeping_) return AMX_ERR_NONE;
        sleeping_ = false;
        return run(retval);
    }
    ucell entry;
    if (index == AMX_EXEC_MAIN) {
        if (!hasMain_) return AMX_ERR_NOTFOUND;
        entry = cipMain_;
    } else {
        if (index < 0 || index >= (int)publics_.size()) return AMX_ERR_INDEX;
        entry = publics_[index].second;
    }
    resetStk_ = stk_ + pushedArgs_ * 4;
    resetHea_ = hea_;
    push(pushedArgs_ * 4);   // byte count of the arguments
    push(0);                 // return address 0 -> the compiler's `halt 0` at code offset 0
    pushedArgs_ = 0;
    cip_ = (cell)entry;
    return run(retval);
}

int Amx::run(cell* retval) {
    cell pri = pri_, alt = alt_, cip = cip_, stk = stk_, frm = frm_, hea = hea_;
    const cell* code = reinterpret_cast<const cell*>(code_.data());
    const cell codeSize = (cell)code_.size();
    uint8_t* data = data_.data();
    const cell dataSize = (cell)data_.size();

#define M(a) (*reinterpret_cast<cell*>(data + (a)))
#define CHK(a) do { if ((ucell)(a) + 4 > (ucell)dataSize) { err = AMX_ERR_MEMACCESS; goto abort; } } while (0)
#define PARAM() (code[(cip += 4) / 4 - 1])
#define PUSH(v) do { stk -= 4; if (stk <= hea) { err = AMX_ERR_STACKERR; goto abort; } M(stk) = (v); } while (0)
#define POP(v) do { (v) = M(stk); stk += 4; } while (0)

    int err = AMX_ERR_NONE;
    cell offs, tmp;
    long budget = 20000000; // a slice that runs this long without sleeping is a runaway loop
    for (;;) {
        if (--budget == 0) { LOGE("[%s] runaway script (no sleep), aborting", name.c_str()); err = AMX_ERR_EXIT; goto abort; }
        if (cip < 0 || cip >= codeSize) { err = AMX_ERR_MEMACCESS; goto abort; }
        int op = code[cip / 4];
        cip += 4;
        switch (op) {
        case OP_LOAD_PRI: offs = PARAM(); CHK(offs); pri = M(offs); break;
        case OP_LOAD_ALT: offs = PARAM(); CHK(offs); alt = M(offs); break;
        case OP_LOAD_S_PRI: offs = PARAM(); pri = M(frm + offs); break;
        case OP_LOAD_S_ALT: offs = PARAM(); alt = M(frm + offs); break;
        case OP_LREF_PRI: offs = PARAM(); offs = M(offs); CHK(offs); pri = M(offs); break;
        case OP_LREF_ALT: offs = PARAM(); offs = M(offs); CHK(offs); alt = M(offs); break;
        case OP_LREF_S_PRI: offs = PARAM(); offs = M(frm + offs); CHK(offs); pri = M(offs); break;
        case OP_LREF_S_ALT: offs = PARAM(); offs = M(frm + offs); CHK(offs); alt = M(offs); break;
        case OP_LOAD_I: CHK(pri); pri = M(pri); break;
        case OP_LODB_I:
            offs = PARAM();
            if ((ucell)pri + offs > (ucell)dataSize) { err = AMX_ERR_MEMACCESS; goto abort; }
            if (offs == 1) pri = data[pri]; else if (offs == 2) { uint16_t v; memcpy(&v, data + pri, 2); pri = v; } else pri = M(pri);
            break;
        case OP_CONST_PRI: pri = PARAM(); break;
        case OP_CONST_ALT: alt = PARAM(); break;
        case OP_ADDR_PRI: pri = frm + PARAM(); break;
        case OP_ADDR_ALT: alt = frm + PARAM(); break;
        case OP_STOR_PRI: offs = PARAM(); CHK(offs); M(offs) = pri; break;
        case OP_STOR_ALT: offs = PARAM(); CHK(offs); M(offs) = alt; break;
        case OP_STOR_S_PRI: offs = PARAM(); M(frm + offs) = pri; break;
        case OP_STOR_S_ALT: offs = PARAM(); M(frm + offs) = alt; break;
        case OP_SREF_PRI: offs = PARAM(); offs = M(offs); CHK(offs); M(offs) = pri; break;
        case OP_SREF_ALT: offs = PARAM(); offs = M(offs); CHK(offs); M(offs) = alt; break;
        case OP_SREF_S_PRI: offs = PARAM(); offs = M(frm + offs); CHK(offs); M(offs) = pri; break;
        case OP_SREF_S_ALT: offs = PARAM(); offs = M(frm + offs); CHK(offs); M(offs) = alt; break;
        case OP_STOR_I: CHK(alt); M(alt) = pri; break;
        case OP_STRB_I:
            offs = PARAM();
            if ((ucell)alt + offs > (ucell)dataSize) { err = AMX_ERR_MEMACCESS; goto abort; }
            if (offs == 1) data[alt] = (uint8_t)pri; else if (offs == 2) { uint16_t v = (uint16_t)pri; memcpy(data + alt, &v, 2); } else M(alt) = pri;
            break;
        case OP_LIDX: offs = alt + pri * 4; CHK(offs); pri = M(offs); break;
        case OP_LIDX_B: tmp = PARAM(); offs = alt + (pri << tmp); CHK(offs); pri = M(offs); break;
        case OP_IDXADDR: pri = alt + pri * 4; break;
        case OP_IDXADDR_B: tmp = PARAM(); pri = alt + (pri << tmp); break;
        case OP_ALIGN_PRI: offs = PARAM(); if (offs < 4) pri ^= 4 - offs; break;
        case OP_ALIGN_ALT: offs = PARAM(); if (offs < 4) alt ^= 4 - offs; break;
        case OP_LCTRL:
            offs = PARAM();
            switch (offs) {
            case 0: case 1: pri = 0; break;
            case 2: pri = hea; break;
            case 3: pri = stp_; break;
            case 4: pri = stk; break;
            case 5: pri = frm; break;
            case 6: pri = cip; break;
            }
            break;
        case OP_SCTRL:
            offs = PARAM();
            switch (offs) {
            case 2: hea = pri; break;
            case 4: stk = pri; break;
            case 5: frm = pri; break;
            case 6: cip = pri; break;
            }
            break;
        case OP_MOVE_PRI: pri = alt; break;
        case OP_MOVE_ALT: alt = pri; break;
        case OP_XCHG: tmp = pri; pri = alt; alt = tmp; break;
        case OP_PUSH_PRI: PUSH(pri); break;
        case OP_PUSH_ALT: PUSH(alt); break;
        case OP_PUSH_R: offs = PARAM(); while (offs-- > 0) PUSH(pri); break;
        case OP_PUSH_C: PUSH(PARAM()); break;
        case OP_PUSH: offs = PARAM(); CHK(offs); PUSH(M(offs)); break;
        case OP_PUSH_S: offs = PARAM(); PUSH(M(frm + offs)); break;
        case OP_PUSHADDR: offs = PARAM(); PUSH(frm + offs); break;
        case OP_POP_PRI: POP(pri); break;
        case OP_POP_ALT: POP(alt); break;
        case OP_STACK: offs = PARAM(); alt = stk; stk += offs; if (stk <= hea) { err = AMX_ERR_STACKERR; goto abort; } break;
        case OP_HEAP: offs = PARAM(); alt = hea; hea += offs; if (stk <= hea) { err = AMX_ERR_HEAPLOW; goto abort; } break;
        case OP_PROC: PUSH(frm); frm = stk; break;
        case OP_RET: POP(frm); POP(cip); break;
        case OP_RETN: POP(frm); POP(cip); stk += M(stk) + 4; break;
        case OP_CALL: offs = PARAM(); PUSH(cip); cip = offs; break;
        case OP_CALL_PRI: PUSH(cip); cip = pri; break;
        case OP_JUMP: cip = PARAM(); break;
        case OP_JREL: offs = PARAM(); cip += offs; break;
        case OP_JZER: offs = PARAM(); if (pri == 0) cip = offs; break;
        case OP_JNZ: offs = PARAM(); if (pri != 0) cip = offs; break;
        case OP_JEQ: offs = PARAM(); if (pri == alt) cip = offs; break;
        case OP_JNEQ: offs = PARAM(); if (pri != alt) cip = offs; break;
        case OP_JLESS: offs = PARAM(); if ((ucell)pri < (ucell)alt) cip = offs; break;
        case OP_JLEQ: offs = PARAM(); if ((ucell)pri <= (ucell)alt) cip = offs; break;
        case OP_JGRTR: offs = PARAM(); if ((ucell)pri > (ucell)alt) cip = offs; break;
        case OP_JGEQ: offs = PARAM(); if ((ucell)pri >= (ucell)alt) cip = offs; break;
        case OP_JSLESS: offs = PARAM(); if (pri < alt) cip = offs; break;
        case OP_JSLEQ: offs = PARAM(); if (pri <= alt) cip = offs; break;
        case OP_JSGRTR: offs = PARAM(); if (pri > alt) cip = offs; break;
        case OP_JSGEQ: offs = PARAM(); if (pri >= alt) cip = offs; break;
        case OP_SHL: pri = (cell)((ucell)pri << (alt & 31)); break;
        case OP_SHR: pri = (cell)((ucell)pri >> (alt & 31)); break;
        case OP_SSHR: pri >>= (alt & 31); break;
        case OP_SHL_C_PRI: pri = (cell)((ucell)pri << PARAM()); break;
        case OP_SHL_C_ALT: alt = (cell)((ucell)alt << PARAM()); break;
        case OP_SHR_C_PRI: pri = (cell)((ucell)pri >> PARAM()); break;
        case OP_SHR_C_ALT: alt = (cell)((ucell)alt >> PARAM()); break;
        case OP_SMUL: pri = (cell)((int64_t)pri * alt); break;
        case OP_SDIV:
        case OP_SDIV_ALT: {
            cell dividend = op == OP_SDIV ? pri : alt, divisor = op == OP_SDIV ? alt : pri;
            if (divisor == 0) { err = AMX_ERR_DIVIDE; goto abort; }
            cell q = dividend / divisor, r = dividend % divisor;
            if (r != 0 && ((r ^ divisor) < 0)) { q--; r += divisor; } // floored division
            pri = q; alt = r;
            break;
        }
        case OP_UMUL: pri = (cell)((ucell)pri * (ucell)alt); break;
        case OP_UDIV:
        case OP_UDIV_ALT: {
            ucell dividend = op == OP_UDIV ? pri : alt, divisor = op == OP_UDIV ? alt : pri;
            if (divisor == 0) { err = AMX_ERR_DIVIDE; goto abort; }
            pri = (cell)(dividend / divisor); alt = (cell)(dividend % divisor);
            break;
        }
        case OP_ADD: pri += alt; break;
        case OP_SUB: pri -= alt; break;
        case OP_SUB_ALT: pri = alt - pri; break;
        case OP_AND: pri &= alt; break;
        case OP_OR: pri |= alt; break;
        case OP_XOR: pri ^= alt; break;
        case OP_NOT: pri = !pri; break;
        case OP_NEG: pri = -pri; break;
        case OP_INVERT: pri = ~pri; break;
        case OP_ADD_C: pri += PARAM(); break;
        case OP_SMUL_C: pri *= PARAM(); break;
        case OP_ZERO_PRI: pri = 0; break;
        case OP_ZERO_ALT: alt = 0; break;
        case OP_ZERO: offs = PARAM(); CHK(offs); M(offs) = 0; break;
        case OP_ZERO_S: offs = PARAM(); M(frm + offs) = 0; break;
        case OP_SIGN_PRI: if (pri & 0x80) pri |= ~0xff; break;
        case OP_SIGN_ALT: if (alt & 0x80) alt |= ~0xff; break;
        case OP_EQ: pri = pri == alt; break;
        case OP_NEQ: pri = pri != alt; break;
        case OP_LESS: pri = (ucell)pri < (ucell)alt; break;
        case OP_LEQ: pri = (ucell)pri <= (ucell)alt; break;
        case OP_GRTR: pri = (ucell)pri > (ucell)alt; break;
        case OP_GEQ: pri = (ucell)pri >= (ucell)alt; break;
        case OP_SLESS: pri = pri < alt; break;
        case OP_SLEQ: pri = pri <= alt; break;
        case OP_SGRTR: pri = pri > alt; break;
        case OP_SGEQ: pri = pri >= alt; break;
        case OP_EQ_C_PRI: pri = pri == PARAM(); break;
        case OP_EQ_C_ALT: pri = alt == PARAM(); break;
        case OP_INC_PRI: pri++; break;
        case OP_INC_ALT: alt++; break;
        case OP_INC: offs = PARAM(); CHK(offs); M(offs)++; break;
        case OP_INC_S: offs = PARAM(); M(frm + offs)++; break;
        case OP_INC_I: CHK(pri); M(pri)++; break;
        case OP_DEC_PRI: pri--; break;
        case OP_DEC_ALT: alt--; break;
        case OP_DEC: offs = PARAM(); CHK(offs); M(offs)--; break;
        case OP_DEC_S: offs = PARAM(); M(frm + offs)--; break;
        case OP_DEC_I: CHK(pri); M(pri)--; break;
        case OP_MOVS:
            offs = PARAM();
            if ((ucell)pri + offs > (ucell)dataSize || (ucell)alt + offs > (ucell)dataSize) { err = AMX_ERR_MEMACCESS; goto abort; }
            memmove(data + alt, data + pri, offs);
            break;
        case OP_CMPS:
            offs = PARAM();
            if ((ucell)pri + offs > (ucell)dataSize || (ucell)alt + offs > (ucell)dataSize) { err = AMX_ERR_MEMACCESS; goto abort; }
            pri = memcmp(data + alt, data + pri, offs);
            break;
        case OP_FILL:
            offs = PARAM();
            if ((ucell)alt + offs > (ucell)dataSize) { err = AMX_ERR_MEMACCESS; goto abort; }
            for (tmp = alt; offs >= 4; offs -= 4, tmp += 4) M(tmp) = pri;
            break;
        case OP_HALT:
            offs = PARAM();
            if (retval) *retval = pri;
            if (offs == AMX_ERR_SLEEP) {
                pri_ = pri; alt_ = alt; cip_ = cip; stk_ = stk; frm_ = frm; hea_ = hea;
                sleeping_ = true;
                return AMX_ERR_SLEEP;
            }
            err = offs;
            goto done;
        case OP_BOUNDS: offs = PARAM(); if ((ucell)pri > (ucell)offs) { err = AMX_ERR_BOUNDS; goto abort; } break;
        case OP_SYSREQ_PRI:
        case OP_SYSREQ_C: {
            offs = op == OP_SYSREQ_C ? PARAM() : pri;
            if (offs < 0 || offs >= (cell)natives_.size() || !natives_[offs]) {
                LOGE("[%s] unbound native #%d %s", name.c_str(), offs,
                     offs >= 0 && offs < (cell)natNames_.size() ? natNames_[offs].c_str() : "?");
                err = AMX_ERR_NOTFOUND; goto abort;
            }
            stk_ = stk; hea_ = hea; frm_ = frm; pendingError_ = 0;
            pri = natives_[offs](*this, reinterpret_cast<cell*>(data + stk));
            hea = hea_;
            if (pendingError_ == AMX_ERR_SLEEP) {
                pri_ = pri; alt_ = alt; cip_ = cip; stk_ = stk; frm_ = frm; hea_ = hea;
                sleeping_ = true; pendingError_ = 0;
                return AMX_ERR_SLEEP;
            }
            if (pendingError_) { err = pendingError_; pendingError_ = 0; goto abort; }
            break;
        }
        case OP_FILE: case OP_SYMBOL: err = AMX_ERR_INVINSTR; goto abort;
        case OP_LINE: cip += 8; break;
        case OP_SRANGE: cip += 8; break;
        case OP_JUMP_PRI: cip = pri; break;
        case OP_SWITCH: {
            offs = PARAM();                       // address of CASETBL opcode
            const cell* tbl = code + offs / 4 + 1; // num, default, (value, addr)*
            cell num = tbl[0];
            cip = tbl[1];
            for (cell k = 0; k < num; k++) if (tbl[2 + 2 * k] == pri) { cip = tbl[3 + 2 * k]; break; }
            break;
        }
        case OP_CASETBL: err = AMX_ERR_INVINSTR; goto abort;
        case OP_SWAP_PRI: tmp = M(stk); M(stk) = pri; pri = tmp; break;
        case OP_SWAP_ALT: tmp = M(stk); M(stk) = alt; alt = tmp; break;
        case OP_NOP: case OP_BREAK: break;
        case OP_SYMTAG: cip += 4; break;
        case OP_SYSREQ_D: err = AMX_ERR_INVINSTR; goto abort;
        default: err = AMX_ERR_INVINSTR; goto abort;
        }
    }
abort:
    LOGE("[%s] AMX error %d at cip %06x", name.c_str(), err, cip - 4);
done:
    // reset to the state before the call so the script can be called again
    stk_ = resetStk_; hea_ = resetHea_; frm_ = frm; pri_ = pri; alt_ = alt; cip_ = 0;
    sleeping_ = false;
    return err;
#undef M
#undef CHK
#undef PARAM
#undef PUSH
#undef POP
}

} // namespace bn
