#import <Cocoa/Cocoa.h>

@protocol DropZoneDelegate <NSObject>
- (void)dropZoneDidReceiveFile:(NSString *)path;
@end

@interface DropZoneView : NSView
@property (weak) id<DropZoneDelegate> delegate;
@property (assign) BOOL highlighted;
@property (strong) NSTextField *titleLabel;
@property (strong) NSTextField *pathLabel;
@end

@implementation DropZoneView
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
        self.titleLabel = [NSTextField labelWithString:@"Drop a Windows .exe (or Linux ELF64 / Mach-O i386) here"];
        self.titleLabel.alignment = NSTextAlignmentCenter;
        self.titleLabel.font = [NSFont boldSystemFontOfSize:15.0];
        self.titleLabel.frame = NSMakeRect(16, frame.size.height / 2 + 4, frame.size.width - 32, 24);
        self.titleLabel.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin | NSViewMaxYMargin;
        [self addSubview:self.titleLabel];

        self.pathLabel = [NSTextField labelWithString:@"No file selected"];
        self.pathLabel.alignment = NSTextAlignmentCenter;
        self.pathLabel.textColor = [NSColor secondaryLabelColor];
        self.pathLabel.font = [NSFont systemFontOfSize:12.0];
        self.pathLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
        self.pathLabel.frame = NSMakeRect(16, frame.size.height / 2 - 22, frame.size.width - 32, 20);
        self.pathLabel.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin | NSViewMaxYMargin;
        [self addSubview:self.pathLabel];
    }
    return self;
}

- (void)drawRect:(NSRect)dirtyRect {
    [super drawRect:dirtyRect];
    NSRect r = NSInsetRect(self.bounds, 4, 4);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:10 yRadius:10];
    [(self.highlighted ? [[NSColor controlAccentColor] colorWithAlphaComponent:0.12]
                       : [[NSColor windowBackgroundColor] colorWithAlphaComponent:0.5]) setFill];
    [p fill];
    CGFloat dash[2] = {6.0, 4.0};
    [p setLineDash:dash count:2 phase:0.0];
    [p setLineWidth:self.highlighted ? 2.5 : 1.5];
    [(self.highlighted ? [NSColor controlAccentColor] : [NSColor separatorColor]) setStroke];
    [p stroke];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    self.highlighted = YES;
    [self setNeedsDisplay:YES];
    return NSDragOperationCopy;
}

- (void)draggingExited:(id<NSDraggingInfo>)sender {
    self.highlighted = NO;
    [self setNeedsDisplay:YES];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    self.highlighted = NO;
    [self setNeedsDisplay:YES];
    NSURL *url = [NSURL URLFromPasteboard:[sender draggingPasteboard]];
    if (url && url.isFileURL && self.delegate) {
        [self.delegate dropZoneDidReceiveFile:url.path];
        return YES;
    }
    return NO;
}
@end

@interface AppController : NSObject <NSApplicationDelegate, DropZoneDelegate>
@property (strong) NSWindow *window;
@property (strong) DropZoneView *dropZone;
@property (strong) NSTextView *logView;
@property (strong) NSButton *chooseBtn;
@property (strong) NSButton *auditBtn;
@property (strong) NSButton *buildBtn;
@property (strong) NSProgressIndicator *spinner;
@property (strong) NSString *selectedPath;
@property (strong) NSString *repoRoot;
@property (strong) NSTask *activeTask;
@end

@implementation AppController
- (NSString *)resolveRepoRoot {
    const char *env = getenv("X64_RECOMP_ROOT");
    if (env && env[0]) return [NSString stringWithUTF8String:env];
    NSString *bundleDir = [[[NSBundle mainBundle] bundlePath] stringByDeletingLastPathComponent];
    NSString *cand1 = [bundleDir stringByDeletingLastPathComponent];
    if ([[NSFileManager defaultManager] fileExistsAtPath:[cand1 stringByAppendingPathComponent:@"tools/recomp_exe.py"]]) {
        return cand1;
    }
    if ([[NSFileManager defaultManager] fileExistsAtPath:[bundleDir stringByAppendingPathComponent:@"tools/recomp_exe.py"]]) {
        return bundleDir;
    }
    return [[NSFileManager defaultManager] currentDirectoryPath];
}

- (void)appendLog:(NSString *)text {
    dispatch_async(dispatch_get_main_queue(), ^{
        NSAttributedString *as = [[NSAttributedString alloc]
            initWithString:text
                attributes:@{
                    NSFontAttributeName: [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular],
                    NSForegroundColorAttributeName: [NSColor labelColor],
                }];
        [self.logView.textStorage appendAttributedString:as];
        [self.logView scrollRangeToVisible:NSMakeRange(self.logView.string.length, 0)];
    });
}

- (void)setBusy:(BOOL)busy {
    dispatch_async(dispatch_get_main_queue(), ^{
        self.chooseBtn.enabled = !busy;
        self.auditBtn.enabled  = !busy && self.selectedPath != nil;
        self.buildBtn.enabled  = !busy && self.selectedPath != nil;
        if (busy) [self.spinner startAnimation:nil];
        else      [self.spinner stopAnimation:nil];
    });
}

- (void)dropZoneDidReceiveFile:(NSString *)path {
    self.selectedPath = path;
    self.dropZone.pathLabel.stringValue = path;
    self.auditBtn.enabled = YES;
    self.buildBtn.enabled = YES;
    [self appendLog:[NSString stringWithFormat:@"Selected: %@\n", path]];
}

- (void)onChoose:(id)sender {
    (void)sender;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        [self dropZoneDidReceiveFile:panel.URL.path];
    }
}

- (void)runRecompArgs:(NSArray<NSString *> *)args {
    if (!self.selectedPath || self.activeTask) return;
    NSString *script = [self.repoRoot stringByAppendingPathComponent:@"tools/recomp_exe.py"];
    if (![[NSFileManager defaultManager] fileExistsAtPath:script]) {
        [self appendLog:[NSString stringWithFormat:@"Error: tools/recomp_exe.py not found under %@\n", self.repoRoot]];
        return;
    }
    [self setBusy:YES];
    self.logView.string = @"";
    [self appendLog:[NSString stringWithFormat:@"$ python3 %@ %@\n\n", script, [args componentsJoinedByString:@" "]]];

    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/python3"];
    task.arguments = [@[script] arrayByAddingObjectsFromArray:args];
    task.currentDirectoryURL = [NSURL fileURLWithPath:self.repoRoot];
    NSMutableDictionary *env = [NSMutableDictionary dictionaryWithDictionary:[[NSProcessInfo processInfo] environment]];
    env[@"PATH"] = @"/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin";
    env[@"PYTHONUNBUFFERED"] = @"1";
    task.environment = env;

    NSPipe *pipe = [NSPipe pipe];
    task.standardOutput = pipe;
    task.standardError  = pipe;
    pipe.fileHandleForReading.readabilityHandler = ^(NSFileHandle *fh) {
        NSData *data = [fh availableData];
        if (data.length > 0) {
            NSString *s = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
            if (s) [self appendLog:s];
        }
    };
    __weak AppController *weakSelf = self;
    task.terminationHandler = ^(NSTask *t) {
        pipe.fileHandleForReading.readabilityHandler = nil;
        [weakSelf appendLog:[NSString stringWithFormat:@"\n--- Finished (exit code %d) ---\n", t.terminationStatus]];
        weakSelf.activeTask = nil;
        [weakSelf setBusy:NO];
    };
    NSError *err = nil;
    if ([task launchAndReturnError:&err]) {
        self.activeTask = task;
    } else {
        [self appendLog:[NSString stringWithFormat:@"Launch error: %@\n", err.localizedDescription]];
        [self setBusy:NO];
    }
}

- (void)onAudit:(id)sender {
    (void)sender;
    if (!self.selectedPath) return;
    [self runRecompArgs:@[self.selectedPath, @"--audit"]];
}

- (void)onBuildDmg:(id)sender {
    (void)sender;
    if (!self.selectedPath) return;
    NSString *stem = [[self.selectedPath lastPathComponent] stringByDeletingPathExtension];
    NSString *dmg = [[NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"]
                     stringByAppendingPathComponent:[stem stringByAppendingString:@".dmg"]];
    [self runRecompArgs:@[self.selectedPath, @"--dmg", dmg]];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    self.repoRoot = [self resolveRepoRoot];
    NSRect frame = NSMakeRect(0, 0, 680, 480);
    self.window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                         NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = @"x64-mac-recomp — Apple Silicon Static Recompiler";
    [self.window center];

    NSView *cv = self.window.contentView;
    self.dropZone = [[DropZoneView alloc] initWithFrame:NSMakeRect(16, 360, 648, 104)];
    self.dropZone.delegate = self;
    self.dropZone.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [cv addSubview:self.dropZone];

    self.chooseBtn = [NSButton buttonWithTitle:@"Choose File..." target:self action:@selector(onChoose:)];
    self.chooseBtn.frame = NSMakeRect(16, 318, 120, 32);
    self.chooseBtn.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
    [cv addSubview:self.chooseBtn];

    self.auditBtn = [NSButton buttonWithTitle:@"Audit" target:self action:@selector(onAudit:)];
    self.auditBtn.frame = NSMakeRect(144, 318, 96, 32);
    self.auditBtn.enabled = NO;
    self.auditBtn.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
    [cv addSubview:self.auditBtn];

    self.buildBtn = [NSButton buttonWithTitle:@"Build .dmg" target:self action:@selector(onBuildDmg:)];
    self.buildBtn.bezelStyle = NSBezelStyleRounded;
    self.buildBtn.keyEquivalent = @"\r";
    self.buildBtn.frame = NSMakeRect(248, 318, 120, 32);
    self.buildBtn.enabled = NO;
    self.buildBtn.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
    [cv addSubview:self.buildBtn];

    self.spinner = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(380, 326, 18, 18)];
    self.spinner.style = NSProgressIndicatorStyleSpinning;
    self.spinner.displayedWhenStopped = NO;
    self.spinner.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
    [cv addSubview:self.spinner];

    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(16, 16, 648, 292)];
    scroll.hasVerticalScroller = YES;
    scroll.borderType = NSBezelBorder;
    scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.logView = [[NSTextView alloc] initWithFrame:scroll.bounds];
    self.logView.editable = NO;
    self.logView.autoresizingMask = NSViewWidthSizable;
    scroll.documentView = self.logView;
    [cv addSubview:scroll];

    [self appendLog:[NSString stringWithFormat:@"x64-mac-recomp ready (root: %@)\nDrop any Windows .exe (PE64/PE32), Linux ELF64, or macOS Mach-O i386 binary above.\n", self.repoRoot]];
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
    (void)sender;
    return YES;
}
@end

int main(int argc, const char *argv[]) {
    (void)argc; (void)argv;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppController *ctrl = [[AppController alloc] init];
        app.delegate = ctrl;
        [app run];
    }
    return 0;
}
