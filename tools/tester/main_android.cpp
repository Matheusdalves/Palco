// Palco no Android (tablet e celular): a mesma interface (TesterApp + Dear ImGui) com OpenGL ES 3.
// Aqui fica só o que é do Android: janela (NativeActivity + EGL), toque, teclado da tela, fontes
// tiradas do APK e o seletor de pastas (PalcoActivity.java copia a pasta escolhida para o app).
// Os VS ficam em Android/data/com.palco.app/files/Palco/VS (dá para copiar pelo cabo USB do PC).
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/asset_manager.h>
#include <android/configuration.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <jni.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Platform.h"
#include "TesterApp.h"
#include "Theme.h"
#include "imgui.h"
#include "imgui_impl_android.h"
#include "imgui_impl_opengl3.h"

namespace fs = std::filesystem;

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "Palco", __VA_ARGS__)

namespace {

android_app* g_app = nullptr;
EGLDisplay g_display = EGL_NO_DISPLAY;
EGLSurface g_surface = EGL_NO_SURFACE;
EGLContext g_context = EGL_NO_CONTEXT;
EGLConfig g_config = nullptr;
bool g_imguiReady = false;
std::unique_ptr<TesterApp> g_palco;
bool g_keyboardShown = false;

// ---------- chamadas Java (PalcoActivity)

// Chama um método void/int da PalcoActivity de qualquer thread.
template <typename F>
auto withActivity(F f) {
    JavaVM* vm = g_app->activity->vm;
    JNIEnv* env = nullptr;
    const bool attach = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attach) vm->AttachCurrentThread(&env, nullptr);
    jobject act = g_app->activity->clazz;
    jclass cls = env->GetObjectClass(act);
    auto r = f(env, act, cls);
    env->DeleteLocalRef(cls);
    if (attach) vm->DetachCurrentThread();
    return r;
}

void showKeyboard(bool show) {
    withActivity([show](JNIEnv* env, jobject act, jclass cls) {
        env->CallVoidMethod(act, env->GetMethodID(cls, "showKeyboard", "(Z)V"), jboolean(show));
        return 0;
    });
}

void pollUnicodeChars() {
    withActivity([](JNIEnv* env, jobject act, jclass cls) {
        const jmethodID m = env->GetMethodID(cls, "pollUnicodeChar", "()I");
        ImGuiIO& io = ImGui::GetIO();
        for (int c; (c = env->CallIntMethod(act, m)) != 0;) io.AddInputCharacter(unsigned(c));
        return 0;
    });
}

// Seletor de pasta/arquivo: a thread do TesterApp pede e espera; o Java responde em nativePicked.
std::mutex g_pickMu;
std::condition_variable g_pickCv;
bool g_pickDone = false;
std::string g_pickResult;

std::string runPicker(bool folder) {
    {
        std::lock_guard<std::mutex> lk(g_pickMu);
        g_pickDone = false;
        g_pickResult.clear();
    }
    withActivity([folder](JNIEnv* env, jobject act, jclass cls) {
        env->CallVoidMethod(act, env->GetMethodID(cls, folder ? "pickFolder" : "pickFile", "()V"));
        return 0;
    });
    std::unique_lock<std::mutex> lk(g_pickMu);
    g_pickCv.wait(lk, [] { return g_pickDone; });
    return g_pickResult;
}

// Fontes (Inter + Material Icons) vêm dentro do APK; o ImGui lê de arquivo, então vão para a pasta do app.
std::string extractAssets() {
    const fs::path dir = fs::path(g_app->activity->internalDataPath) / "res";
    std::error_code ec;
    fs::create_directories(dir / "fonts", ec);
    AAssetManager* am = g_app->activity->assetManager;
    if (AAssetDir* d = AAssetManager_openDir(am, "fonts")) {
        while (const char* name = AAssetDir_getNextFileName(d)) {
            const fs::path out = dir / "fonts" / name;
            AAsset* a = AAssetManager_open(am, (std::string("fonts/") + name).c_str(), AASSET_MODE_STREAMING);
            if (!a) continue;
            const off_t len = AAsset_getLength(a);
            if (!fs::exists(out, ec) || off_t(fs::file_size(out, ec)) != len) {
                if (FILE* f = std::fopen(out.c_str(), "wb")) {
                    char buf[65536];
                    int n;
                    while ((n = AAsset_read(a, buf, sizeof buf)) > 0) std::fwrite(buf, 1, size_t(n), f);
                    std::fclose(f);
                }
            }
            AAsset_close(a);
        }
        AAssetDir_close(d);
    }
    return dir.string();
}

void setupPlatform() {
    platform::MobileHooks h;
    h.resourceDir = extractAssets();
    h.dataDir = std::string(g_app->activity->internalDataPath) + "/Palco";
    // pasta "externa" do app: visível pelo cabo USB no PC (Android/data/com.palco.app/files)
    const char* ext = g_app->activity->externalDataPath;
    h.documentsDir = ext && *ext ? ext : g_app->activity->internalDataPath;
    h.pickFolder = [](const std::string&) { return runPicker(true); };
    h.pickFile = [](const std::string&, const std::vector<std::string>&) { return runPicker(false); };
    platform::setMobileHooks(h);
}

// ---------- EGL / ImGui

bool initDisplay() {
    if (g_display == EGL_NO_DISPLAY) {
        g_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        eglInitialize(g_display, nullptr, nullptr);
        const EGLint attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8,
                                  EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_NONE};
        EGLint n = 0;
        eglChooseConfig(g_display, attribs, &g_config, 1, &n);
        if (n < 1) return false;
        const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        g_context = eglCreateContext(g_display, g_config, EGL_NO_CONTEXT, ctxAttribs);
    }
    g_surface = eglCreateWindowSurface(g_display, g_config, g_app->window, nullptr);
    eglMakeCurrent(g_display, g_surface, g_surface, g_context);
    return g_surface != EGL_NO_SURFACE;
}

void initPalco() {
    if (g_imguiReady) {
        ImGui_ImplAndroid_Init(g_app->window);  // janela nova (voltou do segundo plano)
        return;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_IsTouchScreen;
    // densidade da tela: 160 dpi = 1x
    const float scale = std::max(1.0f, float(AConfiguration_getDensity(g_app->config)) / 160.0f);
    applyTheme(scale, 1.0f);
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui_ImplAndroid_Init(g_app->window);
    ImGui_ImplOpenGL3_Init("#version 300 es");
    g_imguiReady = true;

    setupPlatform();
    const std::string dataDir = platform::dataDir();
    g_palco = std::make_unique<TesterApp>([] { return platform::pickFolder("Escolha a pasta do VS"); },
                                          dataDir + "/palco_tester_config.txt");
    g_palco->setSetlistFileHook([](bool save, const std::string& def) {
        return save ? platform::saveFile("Exportar setlist", "Setlist do Palco", "setlist", def)
                    : platform::pickFile("Importar setlist", "Setlist do Palco", {"setlist"});
    });
}

void drawFrame() {
    if (g_surface == EGL_NO_SURFACE || !g_palco) return;
    ImGuiIO& io = ImGui::GetIO();
    pollUnicodeChars();
    if (io.WantTextInput != g_keyboardShown) {
        g_keyboardShown = io.WantTextInput;
        showKeyboard(g_keyboardShown);
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplAndroid_NewFrame();
    ImGui::NewFrame();
    g_palco->draw();
    ImGui::Render();
    glViewport(0, 0, int(io.DisplaySize.x), int(io.DisplaySize.y));
    float clear[4];
    themeClearColor(clear);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    eglSwapBuffers(g_display, g_surface);
}

void onAppCmd(android_app* app, int32_t cmd) {
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (app->window && initDisplay()) initPalco();
            break;
        case APP_CMD_TERM_WINDOW:  // a tela some (app em segundo plano): o áudio continua na thread dele
            if (g_imguiReady) ImGui_ImplAndroid_Shutdown();
            if (g_surface != EGL_NO_SURFACE) {
                eglMakeCurrent(g_display, EGL_NO_SURFACE, EGL_NO_SURFACE, g_context);
                eglDestroySurface(g_display, g_surface);
                g_surface = EGL_NO_SURFACE;
            }
            break;
        default:
            break;
    }
}

int32_t onInput(android_app*, AInputEvent* e) {
    // "Voltar" não fecha o Palco no meio da música
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY && AKeyEvent_getKeyCode(e) == AKEYCODE_BACK) return 1;
    return g_imguiReady ? ImGui_ImplAndroid_HandleInputEvent(e) : 0;
}

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_com_palco_app_PalcoActivity_nativePicked(JNIEnv* env, jclass, jstring path) {
    const char* s = path ? env->GetStringUTFChars(path, nullptr) : nullptr;
    {
        std::lock_guard<std::mutex> lk(g_pickMu);
        g_pickResult = s ? s : "";
        g_pickDone = true;
    }
    if (s) env->ReleaseStringUTFChars(path, s);
    g_pickCv.notify_all();
}

void android_main(android_app* app) {
    g_app = app;
    app->onAppCmd = onAppCmd;
    app->onInputEvent = onInput;
    while (true) {
        int events = 0;
        android_poll_source* source = nullptr;
        // com a tela ligada, desenha sem esperar; em segundo plano, só espera eventos
        while (ALooper_pollOnce(g_surface != EGL_NO_SURFACE ? 0 : -1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) source->process(app, source);
            if (app->destroyRequested) {
                g_palco.reset();
                if (g_imguiReady) {
                    ImGui_ImplOpenGL3_Shutdown();
                    ImGui::DestroyContext();
                }
                return;
            }
        }
        drawFrame();
    }
}
