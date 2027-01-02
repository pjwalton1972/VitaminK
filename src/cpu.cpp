// SPDX-License-Identifier: GPL-3.0-or-later
#include "cpu.h"
#include <functional>
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/coprocessor.h>
#include <dynarmic/interface/exclusive_monitor.h>

namespace A = Dynarmic::A32;
static constexpr auto STOP = Dynarmic::HaltReason::UserDefined1;

// The coprocessors. User mode can see cp15's thread pointer and old-style barriers; using anything else is the program's fault.
struct Coprocessors final : A::Coprocessor {
    explicit Coprocessors(bool is_15) : cp15(is_15) {}
    bool cp15; u32 tls = 0, sink = 0; std::function<void()> refuse;
    Callback no() { return {+[](void* me, u32, u32) -> u64 { static_cast<Coprocessors*>(me)->refuse(); return 0; }, this}; }
    using R = A::CoprocReg;
    std::optional<Callback> CompileInternalOperation(bool, unsigned, R, R, R, unsigned) override { return no(); }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned op1, R n, R m, unsigned op2) override {
        if (cp15 && !two && !op1 && n == R::C7 && ((m == R::C5 && op2 == 4) || (m == R::C10 && (op2 == 4 || op2 == 5)))) return &sink;
        return no();
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, R) override { return no(); }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned op1, R n, R m, unsigned op2) override {
        if (cp15 && !two && !op1 && n == R::C13 && m == R::C0 && op2 == 3) return &tls; // TPIDRURO
        return no();
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, R) override { return no(); }
    std::optional<Callback> CompileLoadWords(bool, bool, R, std::optional<u8>) override { return no(); }
    std::optional<Callback> CompileStoreWords(bool, bool, R, std::optional<u8>) override { return no(); }
};

struct Cpu::Impl final : A::UserCallbacks {
    Cpu& cpu; Memory& mem;
    std::shared_ptr<Coprocessors> cp15 = std::make_shared<Coprocessors>(true), others = std::make_shared<Coprocessors>(false);
    Dynarmic::ExclusiveMonitor monitor{1};
    std::unique_ptr<A::Jit> jit;
    u64 left = 0; bool faulted = false;

    bool exact = false;
    Impl(Cpu& c, Memory& m) : cpu(c), mem(m) { make(); }
    void make() {
        A::UserConfig cfg;
        cfg.callbacks = this;
        cfg.global_monitor = &monitor;
        cfg.arch_version = A::ArchVersion::v7;
        cfg.fastmem_pointer = reinterpret_cast<uintptr_t>(mem.base());
        for (auto& c15 : cfg.coprocessors) c15 = others;
        cfg.coprocessors[15] = cp15; cp15->refuse = others->refuse = [this] { fault("an instruction for a coprocessor that isn't there"); };
        cfg.define_unpredictable_behaviour = true;
        cfg.always_little_endian = true;
        cfg.code_cache_size = 64 << 20;
        cfg.check_halt_on_memory_access = exact = cpu.exact;
        jit = std::make_unique<A::Jit>(cfg);
    }
    void fault(const std::string& what, const u32* address = nullptr) {
        if (faulted) return;
        faulted = true;
        // Data faults don't say exactly which instruction, only which block.
        cpu.on_fault(jit->Regs()[15], what, address);
        jit->HaltExecution(STOP);
    }
    // Only reached when the direct access didn't work, so usually a genuine fault.
    template <class T> T load(u32 a) {
        if (mem.valid(a, sizeof(T))) { T v; std::memcpy(&v, mem.base() + a, sizeof v); return v; }
        fault(fmt("read of %08x", a), &a); return 0;
    }
    template <class T> void store(u32 a, T v) {
        if (mem.valid(a, sizeof(T))) std::memcpy(mem.base() + a, &v, sizeof v);
        else fault(fmt("write to %08x", a), &a);
    }
    template <class T> bool exclusive(u32 a, T v, T expected) {
        if (load<T>(a) != expected) return false;
        store(a, v); return true;
    }
    std::optional<u32> MemoryReadCode(u32 a) override {
        if (!mem.valid(a, 4)) return {};
        // A page with one value all through isn't a program. A stray jump into empty memory would otherwise be
        // recompiled to its very end as a single piece, which takes gigabytes.
        const u8* p = mem.base() + a;
        if (!(a & 0xFFF) && mem.valid(a, 0x1000) && !std::memcmp(p, p + 4, 0xFFC)) return {};
        u32 v; std::memcpy(&v, p, 4); return v;
    }
    u8 MemoryRead8(u32 a) override { return load<u8>(a); }
    u16 MemoryRead16(u32 a) override { return load<u16>(a); }
    u32 MemoryRead32(u32 a) override { return load<u32>(a); }
    u64 MemoryRead64(u32 a) override { return load<u64>(a); }
    void MemoryWrite8(u32 a, u8 v) override { store(a, v); }
    void MemoryWrite16(u32 a, u16 v) override { store(a, v); }
    void MemoryWrite32(u32 a, u32 v) override { store(a, v); }
    void MemoryWrite64(u32 a, u64 v) override { store(a, v); }
    bool MemoryWriteExclusive8(u32 a, u8 v, u8 e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive16(u32 a, u16 v, u16 e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive32(u32 a, u32 v, u32 e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive64(u32 a, u64 v, u64 e) override { return exclusive(a, v, e); }
    void InterpreterFallback(u32 pc, size_t) override { fault(fmt("no translation for the instruction at %08x", pc)); }
    void CallSVC(u32 n) override { cpu.on_svc(n); }
    void ExceptionRaised(u32 pc, A::Exception e) override {
        switch (e) {
        case A::Exception::UndefinedInstruction: return fault(fmt("undefined instruction at %08x", pc));
        case A::Exception::UnpredictableInstruction: return fault(fmt("unpredictable instruction at %08x", pc));
        case A::Exception::DecodeError: return fault(fmt("can't decode the instruction at %08x", pc));
        case A::Exception::Breakpoint: return fault(fmt("breakpoint at %08x", pc));
        case A::Exception::NoExecuteFault: return fault(fmt("jump to %08x, where there's no code", pc), &pc);
        default: return; // hints
        }
    }
    void AddTicks(u64 t) override { left -= std::min(left, t); }
    u64 GetTicksRemaining() override { return left; }
};

Cpu::Cpu(Memory& mem) : p(std::make_unique<Impl>(*this, mem)) {}
Cpu::~Cpu() = default;
u64 Cpu::run(CpuContext& c, u64 ticks) {
    if (exact != p->exact) p->make();
    auto& j = *p->jit;
    j.Regs() = c.r; j.ExtRegs() = c.vfp; j.SetCpsr(c.cpsr); j.SetFpscr(c.fpscr);
    p->cp15->tls = c.tls;
    j.ClearExclusiveState();
    p->monitor.ClearProcessor(0);
    p->left = ticks; p->faulted = false;
    j.Run();
    j.ClearHalt(STOP);
    c.r = j.Regs(); c.vfp = j.ExtRegs(); c.cpsr = j.Cpsr(); c.fpscr = j.Fpscr();
    return ticks - p->left;
}
void Cpu::stop() { p->jit->HaltExecution(STOP); }
void Cpu::invalidate(u32 a, u32 n) { p->jit->InvalidateCacheRange(a, n); }
std::array<u32, 16>& Cpu::regs() { return p->jit->Regs(); }
std::array<u32, 64>& Cpu::vfp() { return p->jit->ExtRegs(); }
