// Palco no iPad e no iPhone: a mesma interface (TesterApp + Dear ImGui) desenhada com Metal.
// Aqui fica só o que é do iOS: janela, toque, teclado da tela, sessão de áudio e o seletor de pastas.
// Os VS ficam em Documentos do app (Arquivos > No meu iPad > Palco > Palco > VS).
#import <AVFoundation/AVFoundation.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <cfloat>
#include <memory>
#include <string>
#include <vector>

#include "Platform.h"
#include "TesterApp.h"
#include "Theme.h"
#include "imgui.h"
#include "imgui_impl_metal.h"

namespace {

std::string toStd(NSString* s) { return s ? std::string(s.UTF8String) : std::string(); }

NSString* documentsPath() {
    return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
}

// Sessão de áudio de app de música: toca com a chave de silencioso ligada e com a tela travada,
// e pede todas as saídas da interface USB (click e guia num lado, banda no outro).
void setupAudioSession() {
    AVAudioSession* s = [AVAudioSession sharedInstance];
    NSError* err = nil;
    [s setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeDefault options:0 error:&err];
    [s setPreferredSampleRate:48000 error:&err];
    [s setPreferredIOBufferDuration:0.005 error:&err];
    [s setActive:YES error:&err];
    const NSInteger maxCh = s.maximumOutputNumberOfChannels;
    if (maxCh > 2) [s setPreferredOutputNumberOfChannels:maxCh error:&err];
}

}  // namespace

// ---------------------------------------------------------------- tela (Metal + toque + teclado)

@interface PalcoView : MTKView <UIKeyInput>
@end

@implementation PalcoView
- (BOOL)canBecomeFirstResponder { return YES; }
- (BOOL)hasText { return NO; }
- (void)insertText:(NSString*)text {
    ImGuiIO& io = ImGui::GetIO();
    if ([text isEqualToString:@"\n"]) {
        io.AddKeyEvent(ImGuiKey_Enter, true);
        io.AddKeyEvent(ImGuiKey_Enter, false);
        return;
    }
    io.AddInputCharactersUTF8(text.UTF8String);
}
- (void)deleteBackward {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiKey_Backspace, true);
    io.AddKeyEvent(ImGuiKey_Backspace, false);
}
- (UITextAutocorrectionType)autocorrectionType { return UITextAutocorrectionTypeNo; }
- (UITextAutocapitalizationType)autocapitalizationType { return UITextAutocapitalizationTypeNone; }
@end

@interface PalcoViewController : UIViewController <MTKViewDelegate, UIDocumentPickerDelegate>
@end

@implementation PalcoViewController {
    PalcoView* _mtk;
    id<MTLCommandQueue> _queue;
    std::unique_ptr<TesterApp> _app;
    // seletor de pasta: o pedido vem da thread do TesterApp, que espera no semáforo
    dispatch_semaphore_t _pickSem;
    std::string _pickResult;
    BOOL _pickFolder;
    NSString* _pickTitle;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    float clear[4] = {0, 0, 0, 1};

    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    _queue = [device newCommandQueue];
    _mtk = [[PalcoView alloc] initWithFrame:self.view.bounds device:device];
    _mtk.delegate = self;
    _mtk.preferredFramesPerSecond = 60;
    _mtk.multipleTouchEnabled = YES;
    _mtk.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:_mtk];
    // a tela do Palco fica dentro da área segura (fora do entalhe e da barra de início)
    UILayoutGuide* safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [_mtk.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [_mtk.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [_mtk.topAnchor constraintEqualToAnchor:safe.topAnchor],
        [_mtk.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],
    ]];

    UITapGestureRecognizer* twoFinger = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(twoFingerTap:)];
    twoFinger.numberOfTouchesRequired = 2;
    twoFinger.cancelsTouchesInView = NO;
    [_mtk addGestureRecognizer:twoFinger];
    UIPanGestureRecognizer* scroll = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(twoFingerPan:)];
    scroll.minimumNumberOfTouches = 2;
    scroll.maximumNumberOfTouches = 2;
    scroll.cancelsTouchesInView = NO;
    [_mtk addGestureRecognizer:scroll];

    _pickSem = dispatch_semaphore_create(0);
    [self setupPlatform];

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_IsTouchScreen;
    // medidas em pontos (o iOS dobra/triplica na tela Retina); fontes rasterizadas na densidade da tela
    applyTheme(1.0f, float(UIScreen.mainScreen.scale));
    ImGui_ImplMetal_Init(device);

    setupAudioSession();
    UIApplication.sharedApplication.idleTimerDisabled = YES;  // no palco a tela não apaga sozinha

    const std::string dataDir = platform::dataDir();
    __weak PalcoViewController* weakSelf = self;
    _app = std::make_unique<TesterApp>(
        [weakSelf] {
            PalcoViewController* s = weakSelf;
            return s ? [s runPicker:YES title:@"Escolha a pasta do VS"] : std::string();
        },
        dataDir + "/palco_tester_config.txt");
    _app->setSetlistFileHook([weakSelf](bool save, const std::string& def) -> std::string {
        if (save) return platform::saveFile("Exportar setlist", "Setlist do Palco", "setlist", def);
        PalcoViewController* s = weakSelf;
        return s ? [s runPicker:NO title:@"Importar setlist"] : std::string();
    });

    themeClearColor(clear);
    self.view.backgroundColor = [UIColor colorWithRed:clear[0] green:clear[1] blue:clear[2] alpha:1];
    _mtk.clearColor = MTLClearColorMake(clear[0], clear[1], clear[2], clear[3]);

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(audioInterrupted:)
                                                 name:AVAudioSessionInterruptionNotification
                                               object:nil];
}

- (void)setupPlatform {
    NSString* docs = documentsPath();
    NSString* support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
    platform::MobileHooks h;
    h.resourceDir = toStd(NSBundle.mainBundle.resourcePath);
    h.dataDir = toStd([support stringByAppendingPathComponent:@"Palco"]);
    h.documentsDir = toStd(docs);
    platform::setMobileHooks(h);
}

// Ligação ou alarme no meio da música: o iOS corta o áudio. Ao terminar, reativa a sessão
// (o Palco não volta a tocar sozinho: quem decide é o músico).
- (void)audioInterrupted:(NSNotification*)n {
    const NSUInteger type = [n.userInfo[AVAudioSessionInterruptionTypeKey] unsignedIntegerValue];
    if (type == AVAudioSessionInterruptionTypeEnded) [[AVAudioSession sharedInstance] setActive:YES error:nil];
}

- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }

// ---------- toque -> mouse do ImGui

- (void)sendTouches:(NSSet<UITouch*>*)touches down:(BOOL)down up:(BOOL)up {
    UITouch* t = touches.anyObject;
    if (!t) return;
    ImGuiIO& io = ImGui::GetIO();
    const CGPoint p = [t locationInView:_mtk];
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    io.AddMousePosEvent(float(p.x), float(p.y));
    if (down) io.AddMouseButtonEvent(0, true);
    if (up) {
        io.AddMouseButtonEvent(0, false);
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // sem "mouse parado em cima" depois de soltar
    }
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e { [self sendTouches:touches down:YES up:NO]; }
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e { [self sendTouches:touches down:NO up:NO]; }
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e { [self sendTouches:touches down:NO up:YES]; }
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e { [self sendTouches:touches down:NO up:YES]; }

// Toque com dois dedos = botão direito (menus e caixas que no computador abrem com o direito).
- (void)twoFingerTap:(UITapGestureRecognizer*)g {
    ImGuiIO& io = ImGui::GetIO();
    const CGPoint p = [g locationInView:_mtk];
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    io.AddMousePosEvent(float(p.x), float(p.y));
    io.AddMouseButtonEvent(1, true);
    io.AddMouseButtonEvent(1, false);
}

// Arrastar com dois dedos = rolar listas.
- (void)twoFingerPan:(UIPanGestureRecognizer*)g {
    const CGPoint d = [g translationInView:_mtk];
    [g setTranslation:CGPointZero inView:_mtk];
    ImGuiIO& io = ImGui::GetIO();
    const CGPoint p = [g locationInView:_mtk];
    io.AddMousePosEvent(float(p.x), float(p.y));
    io.AddMouseWheelEvent(float(d.x) / 40.0f, float(d.y) / 40.0f);
    if (g.state == UIGestureRecognizerStateEnded || g.state == UIGestureRecognizerStateCancelled)
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
}

// ---------- quadro

- (void)mtkView:(MTKView*)view drawableSizeWillChange:(CGSize)size {}

- (void)drawInMTKView:(MTKView*)view {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(view.bounds.size.width), float(view.bounds.size.height));
    const CGFloat scale = view.contentScaleFactor;
    io.DisplayFramebufferScale = ImVec2(float(scale), float(scale));
    static CFTimeInterval last = CACurrentMediaTime();
    const CFTimeInterval now = CACurrentMediaTime();
    io.DeltaTime = float(std::max(1.0 / 240.0, now - last));
    last = now;

    // teclado da tela: aparece quando um campo de texto do Palco está ativo
    if (io.WantTextInput && !_mtk.isFirstResponder) [_mtk becomeFirstResponder];
    else if (!io.WantTextInput && _mtk.isFirstResponder) [_mtk resignFirstResponder];

    MTLRenderPassDescriptor* rp = view.currentRenderPassDescriptor;
    if (!rp) return;
    id<MTLCommandBuffer> cb = [_queue commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    ImGui_ImplMetal_NewFrame(rp);
    ImGui::NewFrame();
    _app->draw();
    ImGui::Render();
    ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), cb, enc);
    [enc endEncoding];
    [cb presentDrawable:view.currentDrawable];
    [cb commit];
}

// ---------- seletor de pasta/arquivo (chamado da thread do TesterApp)

- (std::string)runPicker:(BOOL)folder title:(NSString*)title {
    if (NSThread.isMainThread) return "";  // nunca trava a tela esperando o seletor
    dispatch_async(dispatch_get_main_queue(), ^{
        self->_pickResult.clear();
        self->_pickFolder = folder;
        self->_pickTitle = title;
        NSArray<UTType*>* types = folder ? @[ UTTypeFolder ] : @[ UTTypeData ];
        UIDocumentPickerViewController* p = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:!folder];
        p.delegate = self;
        p.allowsMultipleSelection = NO;
        [self presentViewController:p animated:YES completion:nil];
    });
    dispatch_semaphore_wait(_pickSem, DISPATCH_TIME_FOREVER);
    return _pickResult;
}

// A pasta escolhida pode estar no iCloud, num pen drive ou em outro app: copia para
// Documentos/Palco/VS/<nome> (o motor lê os WAV direto do disco do app). Se já existe, usa a cópia.
- (void)documentPicker:(UIDocumentPickerViewController*)c didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    NSURL* url = urls.firstObject;
    std::string result;
    if (url && _pickFolder) {
        NSFileManager* fm = NSFileManager.defaultManager;
        NSString* vsDir = [[documentsPath() stringByAppendingPathComponent:@"Palco"] stringByAppendingPathComponent:@"VS"];
        [fm createDirectoryAtPath:vsDir withIntermediateDirectories:YES attributes:nil error:nil];
        NSString* dest = [vsDir stringByAppendingPathComponent:url.lastPathComponent];
        if ([url.path hasPrefix:documentsPath()]) {
            result = toStd(url.path);  // já está dentro do Palco
        } else {
            const BOOL scoped = [url startAccessingSecurityScopedResource];
            NSError* err = nil;
            if ([fm fileExistsAtPath:dest] || [fm copyItemAtURL:url toURL:[NSURL fileURLWithPath:dest] error:&err]) result = toStd(dest);
            if (scoped) [url stopAccessingSecurityScopedResource];
        }
    } else if (url) {
        result = toStd(url.path);  // arquivo: o iOS já entregou uma cópia
    }
    _pickResult = result;
    dispatch_semaphore_signal(_pickSem);
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)c {
    _pickResult.clear();
    dispatch_semaphore_signal(_pickSem);
}

@end

// ---------------------------------------------------------------- app

@interface PalcoAppDelegate : UIResponder <UIApplicationDelegate>
@property(strong, nonatomic) UIWindow* window;
@end

@implementation PalcoAppDelegate
- (BOOL)application:(UIApplication*)app didFinishLaunchingWithOptions:(NSDictionary*)opts {
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController = [[PalcoViewController alloc] init];
    [self.window makeKeyAndVisible];
    return YES;
}
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([PalcoAppDelegate class]));
    }
}
