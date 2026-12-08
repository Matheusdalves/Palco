// Janela do Palco com GLFW + OpenGL 3 (Mac; no Windows só com -DPALCO_UI_GLFW=ON, para testar).
// O Windows normal continua com main_win32.cpp (Win32 + DirectX 11). Tudo o que é do sistema
// (janelas de arquivo, pastas, fontes) passa pela camada Platform.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "Platform.h"
#include "TesterApp.h"
#include "Theme.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_opengl3_loader.h"  // funções do OpenGL (as mesmas que o backend carrega)

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#ifdef _WIN32
#define STBI_WINDOWS_UTF8  // caminhos UTF-8 (acentos) no Windows
#endif
#include "stb_image.h"

namespace fs = std::filesystem;

namespace {

TesterApp* g_app = nullptr;

std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

// Lê PNG/JPG em RGBA (caminho UTF-8; no Windows o stb abre UTF-8 com STBI_WINDOWS_UTF8).
unsigned char* loadRgba(const std::string& path, int& w, int& h) {
    int n = 0;
    return stbi_load(path.c_str(), &w, &h, &n, 4);
}

// Reduz pela média de blocos até caber em maxSide (fica nítido sem mipmaps).
std::vector<unsigned char> shrink(const unsigned char* px, int& w, int& h, int maxSide) {
    std::vector<unsigned char> out(px, px + size_t(w) * h * 4);
    const int k = std::max(1, (std::max(w, h) + maxSide - 1) / maxSide);
    if (k == 1) return out;
    const int tw = std::max(1, w / k), th = std::max(1, h / k);
    std::vector<unsigned char> r(size_t(tw) * th * 4);
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x)
            for (int c = 0; c < 4; ++c) {
                unsigned sum = 0;
                for (int dy = 0; dy < k; ++dy)
                    for (int dx = 0; dx < k; ++dx) sum += px[(size_t(y * k + dy) * w + size_t(x * k + dx)) * 4 + c];
                r[(size_t(y) * tw + x) * 4 + c] = static_cast<unsigned char>(sum / unsigned(k * k));
            }
    w = tw;
    h = th;
    return r;
}

void* uploadTexture(const unsigned char* px, int w, int h) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return reinterpret_cast<void*>(static_cast<intptr_t>(tex));
}

// Foto de uma interface (Devices): no máximo 512 px.
void* loadTexture(const std::string& path, int& w, int& h) {
    unsigned char* px = loadRgba(path, w, h);
    if (!px) return nullptr;
    const std::vector<unsigned char> s = shrink(px, w, h, 512);
    stbi_image_free(px);
    return uploadTexture(s.data(), w, h);
}

std::string resourceFile(const char* name) {
    std::error_code ec;
    for (const fs::path& d : {fs::u8path(platform::resourceDir()), fs::u8path(platform::exeDir())}) {
        const fs::path p = d / name;
        if (fs::exists(p, ec)) return u8(p);
    }
    return "";
}

void onClose(GLFWwindow* w) {  // X / Cmd+Q: com arranjo não salvo, o Palco pergunta antes
    if (g_app && !g_app->requestClose()) glfwSetWindowShouldClose(w, GLFW_FALSE);
}

}  // namespace

int main(int, char**) {
    const std::string dataDir = platform::dataDir();
    {
        fs::path root = fs::u8path(dataDir);
        if (root.parent_path().filename() == fs::u8path("Versões")) root = root.parent_path().parent_path();
        platform::installCrashHandler(u8(root / "falhas"));
    }
    glfwSetErrorCallback([](int code, const char* msg) { std::fprintf(stderr, "GLFW %d: %s\n", code, msg); });
    if (!glfwInit()) return 1;
#ifdef __APPLE__
    const char* glsl = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
    glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_TRUE);
#else
    const char* glsl = "#version 130";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
#endif
    glfwWindowHint(GLFW_MAXIMIZED, std::getenv("PALCO_JANELA_PEQUENA") ? GLFW_FALSE : GLFW_TRUE);
    GLFWwindow* window = glfwCreateWindow(1280, 800, "Palco", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    glfwSetWindowCloseCallback(window, onClose);
    glfwSetWindowSizeLimits(window, 960, 600, GLFW_DONT_CARE, GLFW_DONT_CARE);

    // Ícone da janela (Windows/Linux; no Mac o ícone vem do Palco.icns do bundle).
    const std::string logoPath = resourceFile("palco-icon-256.png");
#ifndef __APPLE__
    if (!logoPath.empty()) {
        int w = 0, h = 0;
        if (unsigned char* px = loadRgba(logoPath, w, h)) {
            GLFWimage img{w, h, px};
            glfwSetWindowIcon(window, 1, &img);
            stbi_image_free(px);
        }
    }
#endif

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    float xs = 1, ys = 1;
    glfwGetWindowContentScale(window, &xs, &ys);
#ifdef __APPLE__
    // Mac: medidas em pontos (o sistema dobra no Retina); as fontes são rasterizadas na densidade da tela.
    const float scale = 1.0f, density = std::max(1.0f, xs);
#else
    const float scale = std::max(1.0f, xs), density = 1.0f;
#endif
    applyTheme(scale, density);
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init(glsl);

#ifdef _WIN32
    platform::setOwnerWindow(glfwGetWin32Window(window));
#endif
    {
        TesterApp app([] { return platform::pickFolder("Escolha a pasta do VS (um arquivo de áudio por instrumento)"); },
                      u8(fs::u8path(dataDir) / "palco_tester_config.txt"));
        app.setImageHooks([] { return platform::pickFile("Escolha uma foto da interface", "Imagens (PNG, JPG)", {"png", "jpg", "jpeg"}); }, loadTexture);
        app.setSetlistFileHook([](bool save, const std::string& def) {
            return save ? platform::saveFile("Exportar setlist", "Setlist do Palco", "setlist", def)
                        : platform::pickFile("Importar setlist", "Setlist do Palco", {"setlist"});
        });
        if (!logoPath.empty()) {
            int w = 0, h = 0;
            if (unsigned char* px = loadRgba(logoPath, w, h)) {
                const std::vector<unsigned char> s = shrink(px, w, h, 128);  // logo da barra lateral: ~40 px na tela
                stbi_image_free(px);
                app.setLogo(uploadTexture(s.data(), w, h));
            }
        }
        g_app = &app;
        // PALCO_SAIR_EM=<segundos>: fecha sozinho (teste automático do build GLFW)
        const char* quitEnv = std::getenv("PALCO_SAIR_EM");
        const double quitAt = quitEnv ? std::atof(quitEnv) : 0;
        while (!glfwWindowShouldClose(window)) {
            glfwPollEvents();
            if (glfwGetWindowAttrib(window, GLFW_ICONIFIED)) {  // minimizado: não desenha (o áudio segue na thread dele)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplGlfw_NewFrame();
            ImGui::NewFrame();
            app.draw();
            ImGui::Render();
            int fw = 0, fh = 0;
            glfwGetFramebufferSize(window, &fw, &fh);
            glViewport(0, 0, fw, fh);
            float clear[4];
            themeClearColor(clear);
            glClearColor(clear[0], clear[1], clear[2], clear[3]);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            glfwSwapBuffers(window);
            if (app.closeApproved()) break;  // respondeu à pergunta de fechar
            if (quitAt > 0 && glfwGetTime() > quitAt) break;
        }
        g_app = nullptr;
    }
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}

#if defined(_WIN32)
// Build com subsistema WINDOWS (sem console): entra por aqui.
#include <windows.h>
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { return main(0, nullptr); }
#endif
