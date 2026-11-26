// std::app's iOS glue (KR-281 decisions 4, 5 and 6): UIKit's half of the loop, compiled into an iOS app that imports
// std::app (the driver adds it; any other build compiles no Swift). It knows nothing of kama. kama_app.h's iOS arm hands
// it three callbacks and makes every decision (the pace, what is due, the fibers' pass); this file makes Apple's calls:
//
//   kama__ios_main      `run`: UIApplicationMain with the delegates below. It does not return (decision 4a).
//   kama__ios_set_link  the display link: every refresh, at most a rate, or paused (decision 4g).
//   kama__ios_wake      from any thread: C's `woken` runs on the main thread soon after, which takes what woke it.
//   kama__ios_watch     the isolate's kqueue as a source of the main run loop (decision 5b, route A of probe P12), and
//                       the one timer for the earliest deadline (5c), re-armed after each pass.
//
// The scene's states map onto `Lifecycle` here (decision 4c), as Android's map in its arm of kama_app.h:
//   the first sceneDidBecomeActive after a connect  Resumed, then SurfaceReady with the layer
//   sceneWillResignActive                           Suspended ("Games should use this method to pause the game")
//   sceneDidBecomeActive after that                 Resumed
//   sceneDidEnterBackground, WillEnterForeground    nothing: the app is already Suspended
//   sceneDidDisconnect                              SurfaceLost, then the window and its layer go
//   a memory warning                                LowMemory
// One scene (4f): kama's Info.plist says UIApplicationSupportsMultipleScenes NO, and the app delegate names the scene
// delegate in code, so the plist names no class and the object holding both is the one `kama__ios_main` pulls out of
// the program's archive (probe P19: a class the plist alone names is dead-stripped).
import UIKit
import QuartzCore

// kama_app.h's `Lifecycle` and `Pace` discriminants (lib/std/app/app.kama).
private let resumed: Int32 = 0, suspended: Int32 = 1, surfaceReady: Int32 = 2, surfaceLost: Int32 = 3, lowMemory: Int32 = 6
private let everyRefresh: Int32 = 0, atMost: Int32 = 1

// C's callbacks, set once by kama__ios_main before UIKit runs; and the link's state, which C sets on the main thread.
nonisolated(unsafe) private var frameFn: (@convention(c) () -> Void)?
nonisolated(unsafe) private var eventFn: (@convention(c) (Int32, UnsafeMutableRawPointer?) -> Void)?
nonisolated(unsafe) private var wokenFn: (@convention(c) () -> Void)?
nonisolated(unsafe) private var linkPace: Int32 = 2      // paused until C says otherwise
nonisolated(unsafe) private var linkRate: Float = 0
nonisolated(unsafe) private var link: CADisplayLink?
nonisolated(unsafe) private var maxRate: Float = 60
nonisolated(unsafe) private var watched: CFFileDescriptor?
nonisolated(unsafe) private var watchedFd: Int32 = -1
nonisolated(unsafe) private var timer: CFRunLoopTimer?

// The pace on the link: every bound at the screen's maximum (sokol's), a rate from ⅔ of it to it (SDL's), or paused.
@MainActor private func applyLink() {
    guard let link else { return }
    if linkPace == everyRefresh || linkPace == atMost {
        let r = linkPace == atMost ? min(linkRate, maxRate) : maxRate
        link.preferredFrameRateRange = CAFrameRateRange(minimum: linkPace == atMost ? r * 2 / 3 : r, maximum: r, preferred: r)
        link.isPaused = false
    } else {
        link.isPaused = true
    }
}

// The link's target: one frame, which C turns into a pass and, when one is due, a tick.
private final class Ticker: NSObject {
    @objc func frame(_ link: CADisplayLink) { frameFn?() }
}

// The view whose layer a GPU package draws to: a CAMetalLayer (probe P5).
private final class MetalView: UIView {
    override class var layerClass: AnyClass { CAMetalLayer.self }
}

private final class SceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?
    private var fresh = false      // connected and not yet active: the next activation brings the surface
    private var surfaced = false   // SurfaceReady said, SurfaceLost not yet

    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options connectionOptions: UIScene.ConnectionOptions) {
        guard let ws = scene as? UIWindowScene else { return }
        let window = UIWindow(windowScene: ws)
        let controller = UIViewController()
        controller.view = MetalView(frame: window.bounds)
        window.rootViewController = controller
        window.makeKeyAndVisible()
        self.window = window
        fresh = true
        maxRate = Float(ws.screen.maximumFramesPerSecond)
        if link == nil {
            let l = CADisplayLink(target: Ticker(), selector: #selector(Ticker.frame(_:)))
            l.isPaused = true
            l.add(to: .main, forMode: .common)   // so UIKit's tracking mode does not stop it (sokol's)
            link = l
        }
        applyLink()
    }
    func sceneDidBecomeActive(_ scene: UIScene) {
        eventFn?(resumed, nil)
        if fresh, let layer = window?.rootViewController?.view.layer {
            fresh = false
            surfaced = true
            eventFn?(surfaceReady, Unmanaged.passUnretained(layer).toOpaque())
        }
    }
    func sceneWillResignActive(_ scene: UIScene) { eventFn?(suspended, nil) }
    func sceneDidDisconnect(_ scene: UIScene) {
        if surfaced, let layer = window?.rootViewController?.view.layer {
            surfaced = false
            eventFn?(surfaceLost, Unmanaged.passUnretained(layer).toOpaque())
        }
        fresh = false
        window = nil
    }
}

private final class AppDelegate: UIResponder, UIApplicationDelegate {
    func application(_ application: UIApplication, configurationForConnecting session: UISceneSession,
                     options: UIScene.ConnectionOptions) -> UISceneConfiguration {
        let c = UISceneConfiguration(name: nil, sessionRole: session.role)
        c.delegateClass = SceneDelegate.self
        return c
    }
    func applicationDidReceiveMemoryWarning(_ application: UIApplication) { eventFn?(lowMemory, nil) }
}

// `run` on iOS: called by kama_app.h on the main thread, and it does not return.
@c(kama__ios_main)
public func iosMain(_ frame: @convention(c) () -> Void, _ event: @convention(c) (Int32, UnsafeMutableRawPointer?) -> Void,
                    _ woken: @convention(c) () -> Void) -> Int32 {
    frameFn = frame; eventFn = event; wokenFn = woken
    return UIApplicationMain(CommandLine.argc, CommandLine.unsafeArgv, nil, NSStringFromClass(AppDelegate.self))
}

// On the main thread, from C: the pace the link runs at (0 every refresh, 1 at most `hz`, 2 paused).
@c(kama__ios_set_link)
public func iosSetLink(_ pace: Int32, _ hz: Float) {
    linkPace = pace; linkRate = hz
    MainActor.assumeIsolated { applyLink() }
}

// From any thread: C's `woken` runs on the main thread, after whatever runs there now, so a wake that lands while the
// loop decides to pause is seen once it has (the loop's own coalescing is C's).
@c(kama__ios_wake)
public func iosWake() {
    DispatchQueue.main.async { wokenFn?() }
}

// On the main thread, from C after each pass: watch `fd` (the isolate's kqueue, once it has one) and fire `woken` in
// `delay` nanoseconds (-1: never). A CFFileDescriptor's callback is one-shot, so it is enabled again each time.
@c(kama__ios_watch)
public func iosWatch(_ fd: Int32, _ delay: Int64) {
    if fd != watchedFd {
        if let w = watched { CFFileDescriptorInvalidate(w); watched = nil }
        watchedFd = fd
        if fd >= 0, let w = CFFileDescriptorCreate(kCFAllocatorDefault, fd, false, { _, _, _ in wokenFn?() }, nil) {
            let source = CFFileDescriptorCreateRunLoopSource(kCFAllocatorDefault, w, 0)
            CFRunLoopAddSource(CFRunLoopGetMain(), source, .commonModes)
            watched = w
        }
    }
    if let w = watched { CFFileDescriptorEnableCallBacks(w, kCFFileDescriptorReadCallBack) }
    if timer == nil {
        // Repeating at the longest interval, so a fire never invalidates it, and re-armed by its next fire date (Chromium's).
        timer = CFRunLoopTimerCreate(kCFAllocatorDefault, Double.greatestFiniteMagnitude, Double.greatestFiniteMagnitude, 0, 0,
                                     { _, _ in wokenFn?() }, nil)
        CFRunLoopAddTimer(CFRunLoopGetMain(), timer, .commonModes)
    }
    CFRunLoopTimerSetNextFireDate(timer, delay < 0 ? Double.greatestFiniteMagnitude
                                                   : CFAbsoluteTimeGetCurrent() + Double(delay) / 1e9)
}
