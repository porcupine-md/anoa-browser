// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// macOS backend: AppKit window + WKWebView. Compiled as Objective-C++ with ARC.

#import <AppKit/AppKit.h>
#import <Network/Network.h>
#import <WebKit/WebKit.h>
#import <objc/message.h>

#include <map>

#include "../browser.hpp"
#include "../launch.hpp"

static CGFloat kToolbar = 36;   // 0 in headless mode (no address bar)
class MacTab;

static NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }
static std::string str(NSString* s) { return s ? std::string(s.UTF8String) : std::string(); }

/// Accept the first click even when the window is not active: automation must not depend on focus.
@interface AnoaWebView : WKWebView
@end
@implementation AnoaWebView
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
@end

/// Headless windows are borderless (so they can live off-screen) but must still take key status.
@interface AnoaWindow : NSWindow
@property BOOL forceKey;
@end
@implementation AnoaWindow
- (BOOL)isKeyWindow { return _forceKey || [super isKeyWindow]; }
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

/// One script message handler per user content controller, routing by web view.
@interface AnoaRouter : NSObject <WKScriptMessageHandler>
@property(strong) NSMapTable<WKUserContentController*, NSMutableSet*>* registered;
@end

@interface AnoaDelegate : NSObject <WKNavigationDelegate, WKUIDelegate, NSWindowDelegate, NSTextFieldDelegate> {
@public
    MacTab* tab;
}
@end

static AnoaRouter* gRouter;

/// Downloads outlive the tab that started them, so one delegate holds them all.
@interface AnoaDownloads : NSObject <WKDownloadDelegate>
@property(strong) NSMutableArray<WKDownload*>* active;
@end
static AnoaDownloads* gDownloads;

class MacTab : public Tab {
public:
    NSWindow* window;
    AnoaWebView* webView;
    NSTextField* urlField;
    AnoaDelegate* del;
    WKNavigation* initialNav = nil;
    WKNavigation* startedNav = nil;   // the last navigation WebKit reported a provisional start for
    bool firstLoad = true, leftDown = false, observing = false;
    bool ownsController;   // popups share the opener's user content controller (and its scripts)

    MacTab(BrowserContext* c, WKWebViewConfiguration* config) {
        ctx = c;
        ownsController = config == nil;
        WKWebViewConfiguration* cfg = config;
        if (!cfg) {
            cfg = [WKWebViewConfiguration new];
            cfg.websiteDataStore = (__bridge WKWebsiteDataStore*)c->store;
            cfg.preferences.elementFullscreenEnabled = YES;
        }
        webView = [[AnoaWebView alloc] initWithFrame:NSZeroRect configuration:cfg];
        NSWindowStyleMask style = gBrowser.headless ? NSWindowStyleMaskBorderless
            : NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        window = [[AnoaWindow alloc] initWithContentRect:NSMakeRect(0, 0, gLaunch.width, gLaunch.height + kToolbar) styleMask:style backing:NSBackingStoreBuffered defer:NO];
        window.releasedWhenClosed = NO;
        window.acceptsMouseMovedEvents = YES;
        // WebKit ignores mouse moves in an inactive window. A headless window is never really key, so it says it
        // is from the start, before the web view reads its activity state (WebKit's own tests do the same).
        ((AnoaWindow*)window).forceKey = gBrowser.headless;
        window.title = @"New Tab";
        del = [AnoaDelegate new];
        del->tab = this;
        window.delegate = del;
        webView.navigationDelegate = del;
        webView.UIDelegate = del;
        webView.inspectable = YES;
        webView.allowsBackForwardNavigationGestures = YES;
        // Keep rendering/rAF running when the window is covered (WebKit SPI); automation must not depend on visibility.
        if ([webView respondsToSelector:NSSelectorFromString(@"_setWindowOcclusionDetectionEnabled:")])
            [webView setValue:@NO forKey:@"windowOcclusionDetectionEnabled"];
        buildUI();
        registerWorld("");
        [webView addObserver:del forKeyPath:@"title" options:0 context:nil];
        [webView addObserver:del forKeyPath:@"URL" options:0 context:nil];
        observing = true;
    }

    ~MacTab() override {
        del->tab = nullptr;
        if (observing) {
            [webView removeObserver:del forKeyPath:@"title"];
            [webView removeObserver:del forKeyPath:@"URL"];
        }
    }

    void buildUI() {
        NSView* content = [[NSView alloc] initWithFrame:[window contentRectForFrameRect:window.frame]];
        CGFloat w = content.bounds.size.width, h = content.bounds.size.height;
        if (gBrowser.headless) {
            webView.frame = content.bounds;
            webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
            [content addSubview:webView];
            window.contentView = content;
            return;
        }
        NSView* bar = [[NSView alloc] initWithFrame:NSMakeRect(0, h - kToolbar, w, kToolbar)];
        bar.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        NSArray* icons = @[ @"chevron.left", @"chevron.right", @"arrow.clockwise" ];
        SEL actions[] = {@selector(goBack:), @selector(goForward:), @selector(reload:)};
        for (int i = 0; i < 3; i++) {
            NSButton* b = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:icons[i] accessibilityDescription:nil] target:webView action:actions[i]];
            b.bordered = NO;
            b.frame = NSMakeRect(8 + i * 30, 6, 26, 24);
            [bar addSubview:b];
        }
        urlField = [[NSTextField alloc] initWithFrame:NSMakeRect(104, 7, w - 112, 22)];
        urlField.autoresizingMask = NSViewWidthSizable;
        urlField.placeholderString = @"Search or enter address";
        urlField.bezelStyle = NSTextFieldRoundedBezel;
        urlField.target = del;
        urlField.action = @selector(go:);
        [bar addSubview:urlField];
        webView.frame = NSMakeRect(0, 0, w, h - kToolbar);
        webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [content addSubview:bar];
        [content addSubview:webView];
        window.contentView = content;
    }

    WKContentWorld* world(int i) { return i == 0 ? WKContentWorld.pageWorld : [WKContentWorld worldWithName:ns(worldNames[i])]; }

    // ---- Tab ops ----
    void load(const std::string& u, const std::string& referrer) override {
        NSURL* url = [NSURL URLWithString:ns(u)];
        if (!url) return onFail("net::ERR_INVALID_URL", false);
        NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:url];
        if (!referrer.empty()) [req setValue:ns(referrer) forHTTPHeaderField:@"Referer"];
        for (auto& [k, v] : extraHeaders.items()) if (v.is_string()) [req setValue:ns(v.get<std::string>()) forHTTPHeaderField:ns(k)];
        WKNavigation* nav = [webView loadRequest:req];
        // The very first about:blank is silent, like Chrome's initial document.
        if (firstLoad && u == "about:blank") initialNav = nav;
        firstLoad = false;
    }
    void reload(bool ignoreCache) override { ignoreCache ? (void)[webView reloadFromOrigin] : (void)[webView reload]; }
    void stop() override { [webView stopLoading]; }
    std::vector<HistoryItem> history(int& current) override {
        std::vector<HistoryItem> v;
        WKBackForwardList* l = webView.backForwardList;
        for (WKBackForwardListItem* i in l.backList) v.push_back({str(i.URL.absoluteString), str(i.title)});
        current = (int)v.size();
        if (l.currentItem) v.push_back({str(l.currentItem.URL.absoluteString), str(l.currentItem.title)});
        for (WKBackForwardListItem* i in l.forwardList) v.push_back({str(i.URL.absoluteString), str(i.title)});
        return v;
    }
    void goToHistory(int index) override {
        WKBackForwardList* l = webView.backForwardList;
        NSMutableArray* all = [NSMutableArray arrayWithArray:l.backList];
        if (l.currentItem) [all addObject:l.currentItem];
        [all addObjectsFromArray:l.forwardList];
        if (index < 0 || index >= (int)all.count) return;
        WKNavigation* nav = [webView goToBackForwardListItem:all[index]];
        DLOG("[nav %.3f] goToHistory %d/%d -> %p\n", mono(), index, (int)all.count, nav);
        if (!nav && awaitingStart && navReply) { auto r = navReply; navReply = nullptr; awaitingStart = false; r(std::nullopt); }
    }

    // JS calls still running in the current document. A document that goes into the back/forward cache is
    // suspended with its promises, and WebKit never calls their completion handlers: a commit answers them,
    // as Chrome does, or the CDP call behind them hangs until the client gives up (30 s for the CLI).
    struct PendingJS { bool answered = false; std::function<void(bool, std::string, bool)> cb; };
    std::vector<std::shared_ptr<PendingJS>> pendingJS;
    void dropPendingJS() {
        auto gone = std::move(pendingJS);
        pendingJS.clear();
        for (auto& p : gone)
            if (!p->answered) { p->answered = true; p->cb(false, "Execution context was destroyed.", true); }
    }
    void callJS(int w, const std::string& body, const std::string& arg, std::function<void(bool, std::string, bool)> cb) override {
        auto p = std::make_shared<PendingJS>();
        p->cb = std::move(cb);
        pendingJS.push_back(p);
        std::string tid = id;
        [webView callAsyncJavaScript:ns(body) arguments:@{@"__wkPj" : ns(arg)} inFrame:nil inContentWorld:world(w)
                   completionHandler:^(::id result, NSError* err) {
                       if (p->answered) return;
                       p->answered = true;
                       if (gBrowser.tab(tid) == this) std::erase(pendingJS, p);   // the tab may be gone
                       if (!err) return p->cb(true, [result isKindOfClass:NSString.class] ? str(result) : "", false);
                       bool jsExc = [err.domain isEqualToString:WKErrorDomain] && err.code == WKErrorJavaScriptExceptionOccurred;
                       NSString* msg = err.userInfo[@"WKJavaScriptExceptionMessage"] ?: err.localizedDescription;
                       p->cb(false, str(msg), jsExc);
                   }];
    }
    void evalJS(int w, const std::string& src) override {
        [webView evaluateJavaScript:ns(src) inFrame:nil inContentWorld:world(w) completionHandler:nil];
    }
    void applyScripts() override {
        if (!ownsController) return;
        WKUserContentController* u = webView.configuration.userContentController;
        [u removeAllUserScripts];
        for (auto& [src, w] : allScripts())
            [u addUserScript:[[WKUserScript alloc] initWithSource:ns(src) injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                 forMainFrameOnly:YES inContentWorld:world(w)]];
    }
    void registerWorld(const std::string& name) override {
        WKUserContentController* u = webView.configuration.userContentController;
        NSMutableSet* set = [gRouter.registered objectForKey:u];
        if (!set) { set = [NSMutableSet set]; [gRouter.registered setObject:set forKey:u]; }
        if ([set containsObject:ns(name)]) return;
        [set addObject:ns(name)];
        [u addScriptMessageHandler:gRouter contentWorld:name.empty() ? WKContentWorld.pageWorld : [WKContentWorld worldWithName:ns(name)] name:@"anoa"];
    }
    void screenshot(ViewRect r, double scale, const std::string& fmt_, int quality, std::function<void(bool, std::string)> cb) override {
        NSRect rect = r.w > 0 && r.h > 0 ? NSMakeRect(r.x, r.y, r.w, r.h) : webView.bounds;
        NSRect snapRect = rect;
        if (!webView.isFlipped) snapRect.origin.y = webView.bounds.size.height - NSMaxY(rect);
        WKSnapshotConfiguration* cfg = [WKSnapshotConfiguration new];
        cfg.rect = snapRect;
        cfg.afterScreenUpdates = YES;
        double dpr = this->scale();
        // A block captures a C++ reference as a reference: copy, or the async handler reads a dead string.
        std::string fmt = fmt_;
        [webView takeSnapshotWithConfiguration:cfg completionHandler:^(NSImage* img, NSError* err) {
            if (!img) return cb(false, err ? str(err.localizedDescription) : "Unable to capture screenshot");
            cb(true, encode(img, rect.size.width * dpr * scale, rect.size.height * dpr * scale, fmt, quality));
        }];
    }
    /// `img` drawn at pw × ph pixels, as base64 PNG or JPEG.
    static std::string encode(NSImage* img, double pw_, double ph_, const std::string& fmt, int quality) {
        NSInteger pw = MAX(1, (NSInteger)llround(pw_)), ph = MAX(1, (NSInteger)llround(ph_));
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nil pixelsWide:pw pixelsHigh:ph bitsPerSample:8 samplesPerPixel:4
                                                                          hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        rep.size = NSMakeSize(pw, ph);
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
        [img drawInRect:NSMakeRect(0, 0, pw, ph)];
        [NSGraphicsContext restoreGraphicsState];
        NSData* d = fmt == "jpeg" ? [rep representationUsingType:NSBitmapImageFileTypeJPEG properties:@{NSImageCompressionFactor : @(quality / 100.0)}]
                                  : [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        return str([d base64EncodedStringWithOptions:0]);
    }
    /// Screencast frames come from the window server: the compositor's output, so CSS animations driven by the
    /// compositor show (WebKit's own snapshot renders the layer model and freezes them). Needs the window on a
    /// display — headless windows sit below the desktop picture for this (showTab). Falls back to the snapshot.
    void castCapture(const std::string& fmt, int quality, double scale, std::function<void(bool, std::string)> cb) override {
        static SEL sel = NSSelectorFromString(@"_windowSnapshotInRect:withOptions:");
        if (window.isVisible && !window.isMiniaturized && [webView respondsToSelector:sel]) {
            // The rect is in the window server's global space: origin at the top left of the primary display.
            NSRect onScreen = [window convertRectToScreen:[webView convertRect:webView.bounds toView:nil]];
            CGFloat top = NSMaxY(NSScreen.screens.firstObject.frame);
            CGRect r = CGRectMake(onScreen.origin.x, top - NSMaxY(onScreen), onScreen.size.width, onScreen.size.height);
            NSImage* img = ((NSImage * (*)(::id, SEL, CGRect, CGWindowImageOption)) objc_msgSend)(
                webView, sel, r, kCGWindowImageBoundsIgnoreFraming | kCGWindowImageNominalResolution);
            if (img && img.size.width > 0) return cb(true, encode(img, webView.bounds.size.width * scale, webView.bounds.size.height * scale, fmt, quality));
        }
        screenshot(ViewRect{}, scale, fmt, quality, std::move(cb));
    }
    void pdf(std::function<void(bool, std::string)> cb) override {
        [webView createPDFWithConfiguration:[WKPDFConfiguration new] completionHandler:^(NSData* d, NSError* err) {
            if (!d) return cb(false, str(err.localizedDescription));
            cb(true, std::string((const char*)d.bytes, d.length));
        }];
    }
    void focus() override {
        if (window.isKeyWindow) return;
        if (gBrowser.headless) return [window makeKeyWindow];   // never steal focus from the user
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
    static NSEventModifierFlags flags(int m) {
        NSEventModifierFlags f = 0;
        if (m & 1) f |= NSEventModifierFlagOption;
        if (m & 2) f |= NSEventModifierFlagControl;
        if (m & 4) f |= NSEventModifierFlagCommand;
        if (m & 8) f |= NSEventModifierFlagShift;
        return f;
    }
    void mouse(const std::string& type, double x, double y, const std::string& button, int buttons, int clicks, int mods) override {
        if (button == "middle" || button == "back" || button == "forward") return;
        focus();
        NSPoint pt = [webView convertPoint:NSMakePoint(x, webView.isFlipped ? y : webView.bounds.size.height - y) toView:nil];
        NSEventType et;
        if (type == "mousePressed") { et = button == "right" ? NSEventTypeRightMouseDown : NSEventTypeLeftMouseDown; if (button != "right") leftDown = true; }
        else if (type == "mouseReleased") { et = button == "right" ? NSEventTypeRightMouseUp : NSEventTypeLeftMouseUp; if (button != "right") leftDown = false; }
        else et = (leftDown || (buttons & 1)) ? NSEventTypeLeftMouseDragged : NSEventTypeMouseMoved;
        bool down = et == NSEventTypeLeftMouseDown || et == NSEventTypeRightMouseDown || et == NSEventTypeLeftMouseDragged;
        NSEvent* ev = [NSEvent mouseEventWithType:et location:pt modifierFlags:flags(mods) timestamp:NSProcessInfo.processInfo.systemUptime
                                     windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:MAX(1, clicks) pressure:down ? 1 : 0];
        if (!ev) return;
        if (et == NSEventTypeMouseMoved) {
            // A plain move never reaches the view through sendEvent: (WKWebView takes moves from its tracking area).
            static SEL move = NSSelectorFromString(@"_simulateMouseMove:");
            if ([webView respondsToSelector:move]) ((void (*)(::id, SEL, NSEvent*))objc_msgSend)(webView, move, ev);
            return;
        }
        [window sendEvent:ev];
    }
    bool wheel(double x, double y, double dx, double dy) override {
        focus();
        NSPoint win = [webView convertPoint:NSMakePoint(x, webView.isFlipped ? y : webView.bounds.size.height - y) toView:nil];
        CGEventRef cg = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitPixel, 2, (int32_t)llround(-dy), (int32_t)llround(-dx));
        if (!cg) return false;
        // An NSEvent made from a CGEvent belongs to no window, so its locationInWindow is the CG point read in
        // AppKit's bottom-left space. Place it so that reading gives the point in our window.
        CGEventSetLocation(cg, CGPointMake(win.x, NSMaxY(NSScreen.screens.firstObject.frame) - win.y));
        NSEvent* ev = [NSEvent eventWithCGEvent:cg];
        CFRelease(cg);
        if (!ev) return false;
        [webView scrollWheel:ev];
        return true;
    }
    void key(const std::string& type, const std::string& key, const std::string& code, const std::string& text0,
             const std::string& unmodified, int mods, bool repeat) override {
        static const std::map<std::string, unsigned short> codes = {
            {"KeyA", 0}, {"KeyS", 1}, {"KeyD", 2}, {"KeyF", 3}, {"KeyH", 4}, {"KeyG", 5}, {"KeyZ", 6}, {"KeyX", 7}, {"KeyC", 8}, {"KeyV", 9},
            {"KeyB", 11}, {"KeyQ", 12}, {"KeyW", 13}, {"KeyE", 14}, {"KeyR", 15}, {"KeyY", 16}, {"KeyT", 17}, {"Digit1", 18}, {"Digit2", 19},
            {"Digit3", 20}, {"Digit4", 21}, {"Digit6", 22}, {"Digit5", 23}, {"Equal", 24}, {"Digit9", 25}, {"Digit7", 26}, {"Minus", 27},
            {"Digit8", 28}, {"Digit0", 29}, {"BracketRight", 30}, {"KeyO", 31}, {"KeyU", 32}, {"BracketLeft", 33}, {"KeyI", 34}, {"KeyP", 35},
            {"Enter", 36}, {"KeyL", 37}, {"KeyJ", 38}, {"Quote", 39}, {"KeyK", 40}, {"Semicolon", 41}, {"Backslash", 42}, {"Comma", 43},
            {"Slash", 44}, {"KeyN", 45}, {"KeyM", 46}, {"Period", 47}, {"Tab", 48}, {"Space", 49}, {"Backquote", 50}, {"Backspace", 51},
            {"Escape", 53}, {"Delete", 117}, {"Home", 115}, {"End", 119}, {"PageUp", 116}, {"PageDown", 121}, {"ArrowLeft", 123},
            {"ArrowRight", 124}, {"ArrowDown", 125}, {"ArrowUp", 126}};
        static const std::map<std::string, unichar> special = {
            {"Enter", 0x0d}, {"Tab", 0x09}, {"Backspace", 0x7f}, {"Escape", 0x1b}, {"ArrowUp", 0xF700}, {"ArrowDown", 0xF701},
            {"ArrowLeft", 0xF702}, {"ArrowRight", 0xF703}, {"Delete", 0xF728}, {"Home", 0xF729}, {"End", 0xF72B}, {"PageUp", 0xF72C}, {"PageDown", 0xF72D}};
        if (key == "Shift" || key == "Control" || key == "Alt" || key == "Meta" || key == "CapsLock") return;   // carried in modifier flags
        focus();
        NSResponder* fr = window.firstResponder;
        if (fr != webView && !([fr isKindOfClass:NSView.class] && [(NSView*)fr isDescendantOf:webView])) [window makeFirstResponder:webView];
        NSString* text = ns(text0);
        if (auto s = special.find(key); s != special.end()) text = [NSString stringWithCharacters:&s->second length:1];
        else if (text.length == 0 && [ns(key) length] == 1) text = ns(key);
        NSString* unmod = unmodified.empty() ? text : ns(unmodified);
        unsigned short kc = codes.count(code) ? codes.at(code) : codes.count(key) ? codes.at(key) : 0;
        NSEventType et = type == "keyUp" ? NSEventTypeKeyUp : NSEventTypeKeyDown;
        NSEvent* ev = [NSEvent keyEventWithType:et location:NSZeroPoint modifierFlags:flags(mods) timestamp:NSProcessInfo.processInfo.systemUptime
                                   windowNumber:window.windowNumber context:nil characters:text charactersIgnoringModifiers:unmod isARepeat:repeat keyCode:kc];
        if (!ev) return;
        if ((mods & 4) && et == NSEventTypeKeyDown && [webView performKeyEquivalent:ev]) return;
        [window sendEvent:ev];
    }
    void flushInput(std::function<void()> cb) override {
        // A JS round-trip queues behind the event IPC, so the page has handled the input when it returns.
        [webView evaluateJavaScript:@"0" inFrame:nil inContentWorld:WKContentWorld.defaultClientWorld completionHandler:^(::id, NSError*) { cb(); }];
    }
    void setViewport(double w, double h) override {
        if (w <= 0 || h <= 0) return;
        [window setContentSize:NSMakeSize(w, h + kToolbar)];
        // setContentSize keeps the top edge where it was, which lifts a shorter headless window off the bottom of
        // the display; the window server then refreshed it at ~12 fps instead of ~90 (measured, viewport 800x600).
        // Back to where showTab put it.
        if (gBrowser.headless) [window setFrameOrigin:NSScreen.screens.firstObject.frame.origin];
    }
    double backingScale() override { return window.backingScaleFactor; }
    bool loading() override { return webView.loading; }
    void setUserAgent(const std::string& ua) override { webView.customUserAgent = ua.empty() ? nil : ns(ua); }
    void setMedia(const std::string& m) override { webView.mediaType = m.empty() ? nil : ns(m); }
    void setColorScheme(const std::string& s) override {
        webView.appearance = s == "dark" ? [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua] : s == "light" ? [NSAppearance appearanceNamed:NSAppearanceNameAqua] : nil;
    }
    bool nativeColorScheme() override { return true; }
    void setJSEnabled(bool on) override { webView.configuration.defaultWebpagePreferences.allowsContentJavaScript = on; }
    void close() override { [window close]; }
    json bounds() override {
        NSRect f = window.frame;
        CGFloat sh = window.screen ? window.screen.frame.size.height : NSMaxY(f);
        return {{"left", (int)f.origin.x}, {"top", (int)(sh - NSMaxY(f))}, {"width", (int)f.size.width}, {"height", (int)f.size.height},
                {"windowState", window.isMiniaturized ? "minimized" : "normal"}};
    }
    void setBounds(const json& b) override {
        if (b.value("windowState", "") == "minimized") return [window miniaturize:nil];
        if (window.isMiniaturized) [window deminiaturize:nil];
        NSRect f = window.frame;
        CGFloat sh = window.screen ? window.screen.frame.size.height : NSMaxY(f);
        double top = b.contains("top") ? b["top"].get<double>() : sh - NSMaxY(f);
        if (b.contains("width")) f.size.width = b["width"].get<double>();
        if (b.contains("height")) f.size.height = b["height"].get<double>();
        if (b.contains("left")) f.origin.x = b["left"].get<double>();
        f.origin.y = sh - top - f.size.height;
        [window setFrame:f display:YES];
    }
    long windowId() override { return window.windowNumber; }
    std::string url() override { return str(webView.URL.absoluteString); }
    std::string title() override { return str(webView.title); }
};

static MacTab* tabFor(WKWebView* wv) {
    for (auto& t : gBrowser.tabs) {
        auto* m = static_cast<MacTab*>(t.get());
        if (m->webView == wv) return m;
    }
    return nullptr;
}

static void showTab(MacTab* t, bool background) {
    if (gBrowser.headless) {
        // On a display, so the window server composites it (screencast frames come from there, animations
        // included), but below the desktop picture: nobody sees it, the mouse goes through it, and Mission
        // Control and Cmd-` leave it out. Off every display (the old -30000,-30000) it renders but is never
        // composited, and the window server hands back a blank frame.
        NSRect screen = NSScreen.screens.firstObject.frame;
        [t->window setFrameOrigin:screen.origin];
        t->window.level = CGWindowLevelForKey(kCGDesktopWindowLevelKey) - 1;
        t->window.ignoresMouseEvents = YES;
        t->window.collectionBehavior = NSWindowCollectionBehaviorTransient | NSWindowCollectionBehaviorIgnoresCycle |
                                       NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorFullScreenAuxiliary;
        [t->window orderFrontRegardless];
        return;
    }
    if (!gBrowser.tabs.empty()) {
        auto* last = static_cast<MacTab*>(gBrowser.tabs.back().get());
        NSRect f = last->window.frame;
        [t->window setFrameTopLeftPoint:[t->window cascadeTopLeftFromPoint:NSMakePoint(f.origin.x, NSMaxY(f))]];
    } else {
        [t->window center];
    }
    if (background) [t->window orderFront:nil];
    else [t->window makeKeyAndOrderFront:nil];
}

@implementation AnoaRouter
- (void)userContentController:(WKUserContentController*)ucc didReceiveScriptMessage:(WKScriptMessage*)m {
    MacTab* t = tabFor(m.webView);
    if (!t || t->initialNav || ![m.body isKindOfClass:NSString.class]) return;
    t->onMessage(str(m.world.name), str(m.body));
}
@end

@implementation AnoaDelegate
- (void)go:(id)sender {
    if (!tab) return;
    auto u = normalizeURL(str(tab->urlField.stringValue));
    if (u.empty()) return;
    tab->load(u, "");
    [tab->window makeFirstResponder:tab->webView];
}
- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary*)change context:(void*)context {
    if (!tab) return;
    if ([keyPath isEqualToString:@"title"]) {
        NSString* t = tab->webView.title;
        tab->window.title = t.length ? t : (tab->webView.URL.absoluteString ?: @"New Tab");
        tab->onTitle();
    } else if (tab->window.firstResponder != tab->urlField.currentEditor) {
        NSString* u = tab->webView.URL.absoluteString;
        tab->urlField.stringValue = [u isEqualToString:@"about:blank"] ? @"" : (u ?: @"");
    }
}
- (void)windowWillClose:(NSNotification*)n {
    if (!tab) return;
    MacTab* t = tab;
    [t->webView stopLoading];
    t->onClosed();   // deletes the tab
}

// ---- navigation ----
- (void)webView:(WKWebView*)wv didStartProvisionalNavigation:(WKNavigation*)nav {
    DLOG("[nav %.3f] start %p %s\n", mono(), nav, wv.URL.absoluteString.UTF8String);
    if (!tab || nav == tab->initialNav) return;
    tab->startedNav = nav;
    tab->onProvisionalStart();
}
- (void)webView:(WKWebView*)wv decidePolicyForNavigationResponse:(WKNavigationResponse*)r decisionHandler:(void (^)(WKNavigationResponsePolicy))decide {
    if (tab && r.isForMainFrame && !tab->initialNav) {
        NSHTTPURLResponse* http = [r.response isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse*)r.response : nil;
        json headers = json::object();
        for (id k in http.allHeaderFields) headers[str([k description])] = str([http.allHeaderFields[k] description]);
        tab->onResponse(http ? (int)http.statusCode : 200, headers, str(r.response.MIMEType), str(r.response.URL.absoluteString));
    }
    decide(r.canShowMIMEType ? WKNavigationResponsePolicyAllow : WKNavigationResponsePolicyDownload);
}
- (void)webView:(WKWebView*)wv decidePolicyForNavigationAction:(WKNavigationAction*)a decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
    decide(a.shouldPerformDownload ? WKNavigationActionPolicyDownload : WKNavigationActionPolicyAllow);
}
- (void)adopt:(WKDownload*)download url:(NSURL*)url {
    download.delegate = gDownloads;
    [gDownloads.active addObject:download];
    gBrowser.downloadBegan(tab, str(url.absoluteString), "", (__bridge void*)download);
}
- (void)webView:(WKWebView*)wv navigationResponse:(WKNavigationResponse*)r didBecomeDownload:(WKDownload*)download {
    [self adopt:download url:r.response.URL];
}
- (void)webView:(WKWebView*)wv navigationAction:(WKNavigationAction*)a didBecomeDownload:(WKDownload*)download {
    [self adopt:download url:a.request.URL];
}
- (void)webView:(WKWebView*)wv didCommitNavigation:(WKNavigation*)nav {
    DLOG("[nav %.3f] commit %p %s\n", mono(), nav, wv.URL.absoluteString.UTF8String);
    if (!tab || nav == tab->initialNav) return;
    // A back/forward cache restore can commit without a provisional start; without one the
    // pending Page.navigateToHistoryEntry never learns the load is its own and never answers.
    if (nav != tab->startedNav) tab->onProvisionalStart();
    tab->startedNav = nil;
    tab->dropPendingJS();
    tab->onCommit();
}
- (void)webView:(WKWebView*)wv didFinishNavigation:(WKNavigation*)nav {
    DLOG("[nav %.3f] finish %p %s\n", mono(), nav, wv.URL.absoluteString.UTF8String);
    if (!tab) return;
    if (nav == tab->initialNav) { tab->initialNav = nil; tab->dclFired = true; return; }
    tab->onFinish();
}
- (void)fail:(WKNavigation*)nav error:(NSError*)e {
    DLOG("[nav %.3f] fail %p %ld\n", mono(), nav, (long)e.code);
    if (!tab) return;
    if (nav == tab->initialNav) { tab->initialNav = nil; return; }
    tab->onFail(netErrorText(e.code, str(e.domain)), e.code == NSURLErrorCancelled);
}
- (void)webView:(WKWebView*)wv didFailProvisionalNavigation:(WKNavigation*)nav withError:(NSError*)e { [self fail:nav error:e]; }
- (void)webView:(WKWebView*)wv didFailNavigation:(WKNavigation*)nav withError:(NSError*)e { [self fail:nav error:e]; }
- (void)webViewWebContentProcessDidTerminate:(WKWebView*)wv { if (tab) tab->onCrash(); }

// ---- UI: popups, dialogs, file chooser ----
- (WKWebView*)webView:(WKWebView*)wv createWebViewWithConfiguration:(WKWebViewConfiguration*)config forNavigationAction:(WKNavigationAction*)action windowFeatures:(WKWindowFeatures*)features {
    if (!tab) return nil;
    tab->onWindowOpen(str(action.request.URL.absoluteString));
    auto* t = new MacTab(tab->ctx, config);
    t->openerId = tab->id;
    t->firstLoad = false;
    showTab(t, false);
    gBrowser.added(t, true);
    return t->webView;
}
- (void)webViewDidClose:(WKWebView*)wv { if (tab) [tab->window close]; }
- (void)dialog:(NSString*)type message:(NSString*)msg default:(NSString*)def reply:(void (^)(BOOL, NSString*))reply {
    if (gBrowser.wantsDialogs(tab)) {
        tab->onDialog(str(type), str(msg), str(def), [reply](bool ok, std::string text) { reply(ok, ns(text)); });
        return;
    }
    // Driven but nobody handles dialogs (agent commands), or nobody can see one: answer it so the page
    // never blocks — confirm is accepted, prompt gets its default.
    if (gBrowser.headless || gBrowser.isAttached(tab)) return reply(YES, def);
    NSAlert* a = [NSAlert new];
    a.messageText = msg;
    [a addButtonWithTitle:@"OK"];
    if (![type isEqualToString:@"alert"]) [a addButtonWithTitle:@"Cancel"];
    NSTextField* field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    if ([type isEqualToString:@"prompt"]) { field.stringValue = def ?: @""; a.accessoryView = field; }
    [a beginSheetModalForWindow:tab->window completionHandler:^(NSModalResponse r) { reply(r == NSAlertFirstButtonReturn, field.stringValue); }];
}
- (void)webView:(WKWebView*)wv runJavaScriptAlertPanelWithMessage:(NSString*)msg initiatedByFrame:(WKFrameInfo*)f completionHandler:(void (^)(void))done {
    if (!tab) return done();
    [self dialog:@"alert" message:msg default:@"" reply:^(BOOL, NSString*) { done(); }];
}
- (void)webView:(WKWebView*)wv runJavaScriptConfirmPanelWithMessage:(NSString*)msg initiatedByFrame:(WKFrameInfo*)f completionHandler:(void (^)(BOOL))done {
    if (!tab) return done(NO);
    [self dialog:@"confirm" message:msg default:@"" reply:^(BOOL ok, NSString*) { done(ok); }];
}
- (void)webView:(WKWebView*)wv runJavaScriptTextInputPanelWithPrompt:(NSString*)prompt defaultText:(NSString*)def initiatedByFrame:(WKFrameInfo*)f completionHandler:(void (^)(NSString*))done {
    if (!tab) return done(nil);
    [self dialog:@"prompt" message:prompt default:def ?: @"" reply:^(BOOL ok, NSString* text) { done(ok ? (text ?: def ?: @"") : nil); }];
}
- (void)webView:(WKWebView*)wv runOpenPanelWithParameters:(WKOpenPanelParameters*)params initiatedByFrame:(WKFrameInfo*)f completionHandler:(void (^)(NSArray<NSURL*>*))done {
    if (!tab) return done(nil);
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.allowsMultipleSelection = params.allowsMultipleSelection;
    panel.canChooseDirectories = params.allowsDirectories;
    [panel beginSheetModalForWindow:tab->window completionHandler:^(NSModalResponse r) { done(r == NSModalResponseOK ? panel.URLs : nil); }];
}
@end

@implementation AnoaDownloads
- (void)download:(WKDownload*)download decideDestinationUsingResponse:(NSURLResponse*)response suggestedFilename:(NSString*)name
    completionHandler:(void (^)(NSURL*))done {
    Download* d = gBrowser.downloadFor((__bridge void*)download);
    std::string path = gBrowser.downloadPath(str(name));
    [NSFileManager.defaultManager createDirectoryAtPath:[ns(path) stringByDeletingLastPathComponent] withIntermediateDirectories:YES attributes:nil error:nil];
    if (d) {
        d->suggested = str(name);
        d->path = path;
        if (response.expectedContentLength > 0) d->total = response.expectedContentLength;
        gBrowser.downloadUpdated(*d);
    }
    done([NSURL fileURLWithPath:ns(path)]);
}
- (void)downloadDidFinish:(WKDownload*)download {
    if (Download* d = gBrowser.downloadFor((__bridge void*)download)) {
        NSDictionary* attrs = [NSFileManager.defaultManager attributesOfItemAtPath:ns(d->path) error:nil];
        d->received = attrs ? [attrs fileSize] : d->total;
        if (d->total <= 0) d->total = d->received;
        d->state = "completed";
        gBrowser.downloadUpdated(*d);
    }
    [self.active removeObject:download];
}
- (void)download:(WKDownload*)download didFailWithError:(NSError*)error resumeData:(NSData*)resumeData {
    if (Download* d = gBrowser.downloadFor((__bridge void*)download)) {
        d->state = error.code == NSURLErrorCancelled ? "cancelled" : "interrupted";
        gBrowser.downloadUpdated(*d);
    }
    [self.active removeObject:download];
}
@end

// ---------------- App ----------------

@interface AnoaApp : NSObject <NSApplicationDelegate>
@end
@implementation AnoaApp
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)s { return gBrowser.port < 0; }
- (MacTab*)keyTab {
    for (auto& t : gBrowser.tabs) if (static_cast<MacTab*>(t.get())->window.isKeyWindow) return static_cast<MacTab*>(t.get());
    return static_cast<MacTab*>(gBrowser.keyTab());
}
- (void)newWindow:(id)s {
    auto* t = static_cast<MacTab*>(gBrowser.newTab("about:blank"));
    [t->window makeFirstResponder:t->urlField];
}
- (void)openLocation:(id)s { if (MacTab* t = [self keyTab]) { [t->window makeKeyAndOrderFront:nil]; [t->window makeFirstResponder:t->urlField]; } }
- (void)reloadPage:(id)s { if (MacTab* t = [self keyTab]) [t->webView reload]; }
- (void)back:(id)s { if (MacTab* t = [self keyTab]) [t->webView goBack]; }
- (void)forward:(id)s { if (MacTab* t = [self keyTab]) [t->webView goForward]; }
@end

static AnoaApp* gApp;

static void buildMenu() {
    NSMenu* main = [NSMenu new];
    auto menu = [&](NSString* title, NSArray* items) {
        NSMenuItem* item = [NSMenuItem new];
        NSMenu* m = [[NSMenu alloc] initWithTitle:title];
        for (NSArray* i in items) {
            NSMenuItem* mi = [[NSMenuItem alloc] initWithTitle:i[0] action:NSSelectorFromString(i[1]) keyEquivalent:i[2]];
            if ([i count] > 3) mi.target = gApp;
            [m addItem:mi];
        }
        item.submenu = m;
        [main addItem:item];
    };
    menu(@"anoa", @[ @[ @"Hide anoa", @"hide:", @"h" ], @[ @"Quit anoa", @"terminate:", @"q" ] ]);
    menu(@"File", @[ @[ @"New Window", @"newWindow:", @"n", @1 ], @[ @"Open Location…", @"openLocation:", @"l", @1 ], @[ @"Close Window", @"performClose:", @"w" ] ]);
    menu(@"Edit", @[ @[ @"Undo", @"undo:", @"z" ], @[ @"Redo", @"redo:", @"Z" ], @[ @"Cut", @"cut:", @"x" ], @[ @"Copy", @"copy:", @"c" ],
                     @[ @"Paste", @"paste:", @"v" ], @[ @"Select All", @"selectAll:", @"a" ] ]);
    menu(@"View", @[ @[ @"Reload", @"reloadPage:", @"r", @1 ], @[ @"Back", @"back:", @"[", @1 ], @[ @"Forward", @"forward:", @"]", @1 ] ]);
    NSApp.mainMenu = main;
}

namespace platform {

void init() {
    // Tab reaches buttons and links as it does in Chrome, whatever the user's Keyboard Navigation setting;
    // registered defaults sit under the user's, and only for this process.
    [NSUserDefaults.standardUserDefaults registerDefaults:@{@"AppleKeyboardUIMode" : @2, @"WebKitTabToLinksPreferenceKey" : @YES}];
    [NSApplication sharedApplication];
    NSApp.activationPolicy = gBrowser.headless ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular;
    if (gBrowser.headless) kToolbar = 0;
    gApp = [AnoaApp new];
    NSApp.delegate = gApp;
    gRouter = [AnoaRouter new];
    gRouter.registered = [NSMapTable weakToStrongObjectsMapTable];
    gDownloads = [AnoaDownloads new];
    gDownloads.active = [NSMutableArray array];
    buildMenu();
}

void run() {
    if (!gBrowser.headless) [NSApp activateIgnoringOtherApps:YES];
    [NSApp run];
}

void quit() { [NSApp terminate:nil]; }

void post(std::function<void()> fn) {
    dispatch_async(dispatch_get_main_queue(), ^{ fn(); });
}

void busy(bool on) {
    static int count = 0;
    static id<NSObject> activity;
    count += on ? 1 : -1;
    if (count == 1 && on && !activity)
        activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                                                                reason:@"anoa screencast"];
    if (count <= 0 && activity) { [NSProcessInfo.processInfo endActivity:activity]; activity = nil; count = 0; }
}

void later(int ms, std::function<void()> fn) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)ms * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ fn(); });
}

Tab* createTab(BrowserContext* ctx, const std::string& url, bool background) {
    auto* t = new MacTab(ctx, nil);
    t->startURL = url;
    t->background = background;
    showTab(t, background);
    gBrowser.added(t, false);
    return t;
}

/// --proxy / --proxy-bypass on one data store.
API_AVAILABLE(macos(14.0)) static void applyProxy(WKWebsiteDataStore* s) {
    const ProxyUrl& p = gLaunch.proxyUrl;
    nw_endpoint_t ep = nw_endpoint_create_host(p.host.c_str(), std::to_string(p.port).c_str());
    nw_proxy_config_t cfg = p.scheme == "socks5" ? nw_proxy_config_create_socksv5(ep)
                          : nw_proxy_config_create_http_connect(ep, p.scheme == "https" ? nw_tls_create_options() : nil);
    if (!p.user.empty()) nw_proxy_config_set_username_and_password(cfg, p.user.c_str(), p.pass.c_str());
    // An excluded domain covers its subdomains already: "*.internal" is "internal".
    for (auto& h : proxyBypassHosts()) nw_proxy_config_add_excluded_domain(cfg, (startsWith(h, "*.") ? h.substr(2) : h).c_str());
    s.proxyConfigurations = @[ cfg ];
}

void* createStore(bool persistent, const std::string& profile) {
    WKWebsiteDataStore* s;
    // WKWebView keeps a store's files itself, keyed by a UUID: a named profile and --user-data-dir / --profile-dir each
    // get their own, derived from the name and the directory so it is the same one on every run.
    std::string key = gLaunch.dataDir.empty() ? profile : profile.empty() ? gLaunch.dataDir : gLaunch.dataDir + "/" + profile;
    if (!persistent) s = [WKWebsiteDataStore nonPersistentDataStore];
    else if (!key.empty()) {
        if (@available(macOS 14.0, *)) {
            uint8_t u[16] = {0};
            for (size_t i = 0; i < key.size(); i++) u[i % 16] = (uint8_t)(u[i % 16] * 31 + key[i]);
            s = [WKWebsiteDataStore dataStoreForIdentifier:[[NSUUID alloc] initWithUUIDBytes:u]];
        } else {
            fprintf(stderr, "anoa: named profiles (--profile, --profile-dir, --user-data-dir) need macOS 14 or later\n");
            exit(2);
        }
    } else s = [WKWebsiteDataStore defaultDataStore];
    if (!gLaunch.proxy.empty()) {
        if (@available(macOS 14.0, *)) applyProxy(s);
        else {
            fprintf(stderr, "anoa: --proxy needs macOS 14 or later (WKWebsiteDataStore.proxyConfigurations)\n");
            exit(2);
        }
    }
    return (__bridge_retained void*)s;
}

void destroyStore(void* store) { if (store) CFBridgingRelease(store); }

void cancelDownload(void* handle) { [(__bridge WKDownload*)handle cancel:nil]; }

static WKHTTPCookieStore* jar(BrowserContext* ctx) { return ((__bridge WKWebsiteDataStore*)ctx->store).httpCookieStore; }

void getCookies(BrowserContext* ctx, std::function<void(std::vector<Cookie>)> cb) {
    [jar(ctx) getAllCookies:^(NSArray<NSHTTPCookie*>* all) {
        std::vector<Cookie> v;
        for (NSHTTPCookie* c in all) {
            Cookie k;
            k.name = str(c.name); k.value = str(c.value); k.domain = str(c.domain); k.path = str(c.path);
            k.expires = c.expiresDate ? c.expiresDate.timeIntervalSince1970 : -1;
            k.httpOnly = c.HTTPOnly; k.secure = c.secure;
            if (c.sameSitePolicy) k.sameSite = [c.sameSitePolicy isEqualToString:NSHTTPCookieSameSiteStrict] ? "Strict" : "Lax";
            v.push_back(k);
        }
        cb(v);
    }];
}

static NSHTTPCookie* toNS(const Cookie& c) {
    NSMutableDictionary* p = [@{NSHTTPCookieName : ns(c.name), NSHTTPCookieValue : ns(c.value), NSHTTPCookiePath : ns(c.path.empty() ? "/" : c.path),
                                NSHTTPCookieDomain : ns(c.domain)} mutableCopy];
    if (!c.url.empty()) p[NSHTTPCookieOriginURL] = [NSURL URLWithString:ns(c.url)];
    if (c.secure) p[NSHTTPCookieSecure] = @"TRUE";
    if (c.httpOnly) p[@"HttpOnly"] = @"TRUE";
    if (c.expires > 0) p[NSHTTPCookieExpires] = [NSDate dateWithTimeIntervalSince1970:c.expires];
    if (c.sameSite == "Strict") p[NSHTTPCookieSameSitePolicy] = NSHTTPCookieSameSiteStrict;
    else if (c.sameSite == "Lax") p[NSHTTPCookieSameSitePolicy] = NSHTTPCookieSameSiteLax;
    return [NSHTTPCookie cookieWithProperties:p];
}

void setCookies(BrowserContext* ctx, const std::vector<Cookie>& list, std::function<void()> cb) {
    dispatch_group_t g = dispatch_group_create();
    for (auto& c : list) {
        NSHTTPCookie* k = toNS(c);
        if (!k) continue;
        dispatch_group_enter(g);
        [jar(ctx) setCookie:k completionHandler:^{ dispatch_group_leave(g); }];
    }
    dispatch_group_notify(g, dispatch_get_main_queue(), ^{ cb(); });
}

void deleteCookies(BrowserContext* ctx, const std::vector<Cookie>& doomed, std::function<void()> cb) {
    WKHTTPCookieStore* j = jar(ctx);
    std::vector<Cookie> list = doomed;   // the block runs after the caller's vector is gone
    [j getAllCookies:^(NSArray<NSHTTPCookie*>* all) {
        dispatch_group_t g = dispatch_group_create();
        for (NSHTTPCookie* c in all) {
            for (auto& d : list) {
                if (str(c.name) == d.name && str(c.domain) == d.domain && str(c.path) == d.path) {
                    dispatch_group_enter(g);
                    [j deleteCookie:c completionHandler:^{ dispatch_group_leave(g); }];
                    break;
                }
            }
        }
        dispatch_group_notify(g, dispatch_get_main_queue(), ^{ cb(); });
    }];
}

}  // namespace platform
