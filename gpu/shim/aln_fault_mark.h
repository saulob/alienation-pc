// ALN-EXMWMN: names a guest thread in the stall snapshot while the GPU cache handles its fault on GPU memory.
#pragma once
#include <atomic>
#include <cstdint>

extern "C" void runtime_thread_fault_enter(std::uintptr_t address, int write);
extern "C" void runtime_thread_fault_leave(void);

namespace AlnFaultMark {
using Enter = void (*)(std::uintptr_t address, int write);
using Leave = void (*)();

// Installed by the VideoOut driver, which already links the runtime; GPU-only programs leave them empty.
inline std::atomic<Enter> enter_hook{nullptr};
inline std::atomic<Leave> leave_hook{nullptr};

inline void Install(Enter enter, Leave leave) {
    leave_hook.store(leave, std::memory_order_release);
    enter_hook.store(enter, std::memory_order_release);
}

class Scope {
public:
    Scope(std::uintptr_t address, bool write) {
        const Enter enter = enter_hook.load(std::memory_order_acquire);
        leave = leave_hook.load(std::memory_order_acquire);
        if (enter && leave) {
            enter(address, write ? 1 : 0);
        } else {
            leave = nullptr;
        }
    }
    ~Scope() {
        if (leave) {
            leave();
        }
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Leave leave;
};
} // namespace AlnFaultMark
