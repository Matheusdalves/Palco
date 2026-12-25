// Janela nativa de escolher pasta no Mac (NSOpenPanel). Abre na hora, sem o osascript (que leva segundos para iniciar).
// O NSOpenPanel precisa da thread principal; o Palco chama de outra thread. Se a thread principal não atender
// em 3 s, devolve false e quem chamou usa o osascript como reserva.
#import <Cocoa/Cocoa.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>

namespace platform {
namespace {
struct PickState {
    std::mutex m;
    std::condition_variable cv;
    bool started = false, abandoned = false, done = false;
    std::string path;
};
}  // namespace

bool pickFolderNative(const std::string& title, std::string& out) {
    out.clear();
    auto st = std::make_shared<PickState>();
    NSString* msg = [NSString stringWithUTF8String:title.c_str()];
    void (^show)(void) = ^{
        {
            std::lock_guard<std::mutex> lk(st->m);
            if (st->abandoned) return;
            st->started = true;
        }
        std::string result;
        @autoreleasepool {
            NSOpenPanel* panel = [NSOpenPanel openPanel];
            panel.canChooseFiles = NO;
            panel.canChooseDirectories = YES;
            panel.allowsMultipleSelection = NO;
            panel.canCreateDirectories = YES;
            if (msg) panel.message = msg;
            [NSApp activateIgnoringOtherApps:YES];
            if ([panel runModal] == NSModalResponseOK && panel.URL) {
                const char* p = panel.URL.path.UTF8String;
                if (p) result = p;
            }
        }
        std::lock_guard<std::mutex> lk(st->m);
        st->path = result;
        st->done = true;
        st->cv.notify_all();
    };
    if ([NSThread isMainThread]) {
        show();
    } else {
        dispatch_async(dispatch_get_main_queue(), show);
        std::unique_lock<std::mutex> lk(st->m);
        if (!st->cv.wait_for(lk, std::chrono::seconds(3), [&] { return st->started || st->done; })) {
            st->abandoned = true;  // a thread principal não atendeu: o bloco não abre nada depois
            return false;
        }
        st->cv.wait(lk, [&] { return st->done; });
    }
    std::lock_guard<std::mutex> lk(st->m);
    out = st->path;
    while (out.size() > 1 && out.back() == '/') out.pop_back();
    return true;
}
}  // namespace platform
