#include <atomic>
#include <cstdio>
#include <semaphore>

#include "ultramodern/ultramodern.hpp"

namespace {
constexpr int32_t guest_base = INT32_MIN;
constexpr int32_t audio_thread = guest_base + 0x100;
constexpr int32_t parked_thread = guest_base + 0x200;
constexpr int32_t mailbox = guest_base + 0x300;
alignas(OSThread) uint8_t memory[0x1000]{};

std::atomic_bool quitting{false};
std::binary_semaphore audio_started{0};
std::binary_semaphore parked_exited{0};
std::atomic_int workers_exited{0};
std::atomic_bool unexpected_guest_execution{false};

struct ExitObserver {
    bool parked = false;
    ~ExitObserver() {
        ++workers_exited;
        if (parked) parked_exited.release();
    }
};

std::string observe_worker(const OSThread* thread) {
    thread_local ExitObserver observer;
    observer.parked = thread->id == 2;
    return observer.parked ? "parked" : "audio";
}
}

// The executable normally supplies the quit flag and translated guest entry.
bool ultramodern::is_quitting() { return quitting.load(); }

void run_thread_function(uint8_t* rdram, uint64_t, uint64_t, uint64_t arg) {
    if (arg == 1) {
        audio_started.release();
        // Keep the audio worker alive until shutdown wakes the never-started
        // worker. Its next guest message poll must unwind to the thread cleaner.
        parked_exited.acquire();
        osRecvMesg(rdram, mailbox, NULLPTR, OS_MESG_NOBLOCK);
    }
    unexpected_guest_execution = true;
}

int main() {
    ultramodern::threads::set_callbacks({observe_worker});
    ultramodern::init_thread_cleanup();
    osCreateMesgQueue(memory, mailbox, guest_base + 0x380, 1);
    osCreateThread(memory, parked_thread, 2, 0, 2, guest_base + 0x800, 1);
    osCreateThread(memory, audio_thread, 3, 0, 1, guest_base + 0xF00, 1);
    osStartThread(memory, audio_thread);
    audio_started.acquire();

    quitting = true;
    ultramodern::join_thread_cleaner_thread();
    // The real runtime can release guest RAM from here onward.
    if (workers_exited.load() != 2 || unexpected_guest_execution.load()) {
        std::fprintf(stderr, "Shutdown returned with %d/2 workers exited, unexpected guest execution=%d\n",
            workers_exited.load(), unexpected_guest_execution.load());
        return 1;
    }
    return 0;
}
