#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "backend.h"

static NSString *string(const uint8_t *text, size_t length) {
    if (length == 0) return @"";
    return [[NSString alloc] initWithBytes:text length:length encoding:NSUTF8StringEncoding] ?: @"";
}

#if __MAC_OS_X_VERSION_MAX_ALLOWED < 260000
#error "blood-native needs the macOS 26 SDK or later to build. Update the Xcode Command Line Tools."
#endif

static BOOL translucent(void) { return !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceTransparency; }

// For tests on a machine someone is using: show the window without taking the keyboard.
static BOOL background(void) { return getenv("BLOOD_NATIVE_BACKGROUND") != NULL; }

static void fill(NSView *view, NSView *container, NSWindowOrderingMode order) {
    view.translatesAutoresizingMaskIntoConstraints = NO;
    [container addSubview:view positioned:order relativeTo:nil];
    [NSLayoutConstraint activateConstraints:@[
        [view.leadingAnchor constraintEqualToAnchor:container.leadingAnchor],
        [view.trailingAnchor constraintEqualToAnchor:container.trailingAnchor],
        [view.topAnchor constraintEqualToAnchor:container.topAnchor],
        [view.bottomAnchor constraintEqualToAnchor:container.bottomAnchor],
    ]];
}

@interface BNNode : NSObject
@property uint32_t kind, parent;
@property NSView *view;
@end

@implementation BNNode
@end

// Whether a control wants the space left over by its siblings.
@protocol BNGrowing
- (BOOL)growsAlong:(NSLayoutConstraintOrientation)axis;
@end

static BOOL grows(NSView *view, NSLayoutConstraintOrientation axis) {
    return [view conformsToProtocol:@protocol(BNGrowing)] && [(id<BNGrowing>)view growsAlong:axis];
}

@interface BNSpacer : NSView <BNGrowing>
@end

@implementation BNSpacer
- (BOOL)growsAlong:(NSLayoutConstraintOrientation)axis {
    NSStackView *stack = (NSStackView *)self.superview;
    return [stack isKindOfClass:NSStackView.class] && (NSInteger)stack.orientation == (NSInteger)axis;
}
@end

@interface BNField : NSTextField <BNGrowing>
@end

@implementation BNField
- (BOOL)growsAlong:(NSLayoutConstraintOrientation)axis { return axis == NSLayoutConstraintOrientationHorizontal; }
@end

static void showWindowGlass(BOOL glass);

@interface BNStack : NSStackView <BNGrowing>
@property(nonatomic) CGFloat padding;
@property(nonatomic) BOOL glass;
@property BOOL fillsWindow;
@property NSView *filler, *pane;
@property NSArray<NSLayoutConstraint *> *fits;
- (instancetype)initWithOrientation:(NSUserInterfaceLayoutOrientation)orientation;
- (void)insert:(NSView *)view at:(NSUInteger)index;
- (void)take:(NSView *)view;
- (void)refresh;
- (void)refreshPane;
@end

@implementation BNStack

- (instancetype)initWithOrientation:(NSUserInterfaceLayoutOrientation)orientation {
    self = [super initWithFrame:NSZeroRect];
    self.orientation = orientation;
    self.alignment = orientation == NSUserInterfaceLayoutOrientationVertical ? NSLayoutAttributeLeading : NSLayoutAttributeCenterY;
    self.distribution = NSStackViewDistributionFill;
    self.spacing = 0;
    self.filler = [NSView new];
    self.filler.translatesAutoresizingMaskIntoConstraints = NO;
    [self addArrangedSubview:self.filler];
    return self;
}

- (NSArray<NSView *> *)children {
    NSMutableArray *all = [self.arrangedSubviews mutableCopy];
    [all removeObject:self.filler];
    return all;
}

- (BOOL)growsAlong:(NSLayoutConstraintOrientation)axis {
    for (NSView *child in self.children) if (grows(child, axis)) return YES;
    return NO;
}

- (void)setPadding:(CGFloat)padding {
    _padding = padding;
    self.edgeInsets = NSEdgeInsetsMake(padding, padding, padding, padding);
    [self refresh];
}

- (void)setGlass:(BOOL)glass {
    _glass = glass;
    [self refreshPane];
}

// The column that fills the window hands its glass to the window.
- (void)refreshPane {
    if (!self.superview) return;
    if (self.fillsWindow) {
        showWindowGlass(self.glass && translucent());
        return;
    }
    [self.pane removeFromSuperview];
    self.pane = nil;
    if (!self.glass) return;
    if (@available(macOS 26, *)) {
        NSGlassEffectView *pane = [NSGlassEffectView new];
        pane.cornerRadius = 16;
        self.pane = pane;
    } else {
        NSBox *pane = [NSBox new];
        pane.boxType = NSBoxCustom;
        pane.titlePosition = NSNoTitle;
        pane.cornerRadius = 12;
        pane.borderColor = NSColor.separatorColor;
        pane.fillColor = NSColor.controlBackgroundColor;
        self.pane = pane;
    }
    fill(self.pane, self, NSWindowBelow);
}

- (void)viewDidMoveToSuperview {
    [super viewDidMoveToSuperview];
    [self refreshPane];
}

- (void)insert:(NSView *)view at:(NSUInteger)index {
    if (view.superview == self) [self removeArrangedSubview:view];
    [self insertArrangedSubview:view atIndex:MIN(index, self.arrangedSubviews.count - 1)];
    [self refresh];
}

- (void)take:(NSView *)view {
    [self removeArrangedSubview:view];
    [view removeFromSuperview];
    [self refresh];
}

// Children that grow share the leftover space. Without one, an invisible filler at the end takes
// it, so a lone button keeps its natural size.
- (void)refresh {
    BOOL vertical = self.orientation == NSUserInterfaceLayoutOrientationVertical;
    NSArray<NSView *> *children = self.children;
    self.filler.hidden = [self growsAlong:(NSLayoutConstraintOrientation)self.orientation];
    for (NSView *child in children) [self setCustomSpacing:NSStackViewSpacingUseDefault afterView:child];
    if (children.count) [self setCustomSpacing:0 afterView:children.lastObject];

    for (int axis = 0; axis < 2; axis++) {
        NSLayoutPriority hugging = [self growsAlong:axis] ? 1 : 200;
        [self setHuggingPriority:hugging forOrientation:axis];
    }

    [NSLayoutConstraint deactivateConstraints:self.fits ?: @[]];
    NSMutableArray *fits = [NSMutableArray array];
    for (NSView *child in children) {
        if (vertical) {
            BOOL fill = [child isKindOfClass:BNStack.class] || grows(child, NSLayoutConstraintOrientationHorizontal);
            NSLayoutXAxisAnchor *edge = self.trailingAnchor;
            [fits addObject:fill ? [child.trailingAnchor constraintEqualToAnchor:edge constant:-self.padding]
                                 : [child.trailingAnchor constraintLessThanOrEqualToAnchor:edge constant:-self.padding]];
        } else {
            [fits addObject:[child.topAnchor constraintGreaterThanOrEqualToAnchor:self.topAnchor constant:self.padding]];
            [fits addObject:[child.bottomAnchor constraintLessThanOrEqualToAnchor:self.bottomAnchor constant:-self.padding]];
            BOOL column = [child isKindOfClass:BNStack.class] && ((BNStack *)child).orientation == NSUserInterfaceLayoutOrientationVertical;
            if (column || grows(child, NSLayoutConstraintOrientationVertical))
                [fits addObject:[child.heightAnchor constraintEqualToAnchor:self.heightAnchor constant:-2 * self.padding]];
        }
    }
    [NSLayoutConstraint activateConstraints:fits];
    self.fits = fits;
    if ([self.superview isKindOfClass:BNStack.class]) [(BNStack *)self.superview refresh];
}

@end

@interface BNList : NSBox <BNGrowing, NSTableViewDataSource, NSTableViewDelegate>
@property NSTableView *table;
@property(nonatomic) BOOL clear;
@property NSMutableArray<NSView *> *rows;
- (void)insert:(NSView *)view at:(NSUInteger)index;
- (void)take:(NSView *)view;
@end

@implementation BNList

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    self.rows = [NSMutableArray array];
    self.table = [NSTableView new];
    self.table.style = NSTableViewStyleInset;
    self.table.headerView = nil;
    self.table.selectionHighlightStyle = NSTableViewSelectionHighlightStyleNone;
    self.table.usesAutomaticRowHeights = YES;
    self.table.intercellSpacing = NSZeroSize;
    self.table.gridStyleMask = NSTableViewSolidHorizontalGridLineMask;
    self.table.columnAutoresizingStyle = NSTableViewUniformColumnAutoresizingStyle;
    [self.table addTableColumn:[[NSTableColumn alloc] initWithIdentifier:@"row"]];
    self.table.dataSource = self;
    self.table.delegate = self;
    NSScrollView *scroll = [NSScrollView new];
    scroll.documentView = self.table;
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.wantsLayer = YES;
    scroll.layer.cornerRadius = 7;
    scroll.layer.masksToBounds = YES;
    self.boxType = NSBoxCustom;
    self.titlePosition = NSNoTitle;
    self.contentViewMargins = NSZeroSize;
    self.cornerRadius = 8;
    self.borderWidth = 1;
    self.borderColor = NSColor.separatorColor;
    self.contentView = scroll;
    [self.heightAnchor constraintGreaterThanOrEqualToConstant:96].active = YES;
    [self.widthAnchor constraintGreaterThanOrEqualToConstant:120].active = YES;
    return self;
}

- (void)setClear:(BOOL)clear {
    _clear = clear;
    self.table.backgroundColor = clear ? NSColor.clearColor : NSColor.controlBackgroundColor;
    ((NSScrollView *)self.contentView).drawsBackground = !clear;
}

- (BOOL)growsAlong:(NSLayoutConstraintOrientation)axis { return YES; }

- (NSTableViewAnimationOptions)motion {
    BOOL still = !self.window.visible || NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
    return still ? NSTableViewAnimationEffectNone : NSTableViewAnimationEffectFade | NSTableViewAnimationSlideUp;
}

- (void)insert:(NSView *)view at:(NSUInteger)index {
    NSUInteger from = [self.rows indexOfObjectIdenticalTo:view];
    if (from != NSNotFound) {
        [self.rows removeObjectAtIndex:from];
        [self.rows insertObject:view atIndex:index];
        [self.table moveRowAtIndex:from toIndex:index];
        return;
    }
    [self.rows insertObject:view atIndex:index];
    [self.table insertRowsAtIndexes:[NSIndexSet indexSetWithIndex:index] withAnimation:self.motion];
}

- (void)take:(NSView *)view {
    NSUInteger index = [self.rows indexOfObjectIdenticalTo:view];
    if (index == NSNotFound) return;
    [self.rows removeObjectAtIndex:index];
    [self.table removeRowsAtIndexes:[NSIndexSet indexSetWithIndex:index] withAnimation:self.motion];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)table { return (NSInteger)self.rows.count; }

- (BOOL)tableView:(NSTableView *)table shouldSelectRow:(NSInteger)row { return NO; }

- (NSView *)tableView:(NSTableView *)table viewForTableColumn:(NSTableColumn *)column row:(NSInteger)row {
    NSView *content = self.rows[(NSUInteger)row];
    NSTableCellView *cell = [NSTableCellView new];
    [cell addSubview:content];
    [NSLayoutConstraint activateConstraints:@[
        [content.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor],
        [content.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor],
        [content.topAnchor constraintEqualToAnchor:cell.topAnchor constant:6],
        [content.bottomAnchor constraintEqualToAnchor:cell.bottomAnchor constant:-6],
    ]];
    return cell;
}

@end

@interface BNApp : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextFieldDelegate, NSOpenSavePanelDelegate>
@property NSWindow *window;
@property NSMutableDictionary<NSNumber *, BNNode *> *nodes;
@property NSMutableArray<NSValue *> *events;
@property NSView *backdrop;
@property NSData *answer;
@property NSArray<NSString *> *extensions;
@property NSWindow *alert;
@end

static BNApp *app;

// Controls report through the queue. The empty system event wakes `bn_wait` when the report came
// from the run loop, as it does for VoiceOver and Apple events.
static void emit(uint32_t kind, uint32_t id) {
    BNEvent event = { kind, id };
    [app.events addObject:[NSValue valueWithBytes:&event objCType:@encode(BNEvent)]];
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                       timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:NO];
}

// Glass behind the whole window, title bar included, under a light frost of the window colour so
// that text stays readable over a busy desktop.
static void showWindowGlass(BOOL glass) {
    if (glass == (app.backdrop != nil)) return;
    NSWindow *window = app.window;
    [app.backdrop removeFromSuperview];
    app.backdrop = nil;
    if (glass) {
        NSView *surface;
        if (@available(macOS 26, *)) {
            surface = [NSGlassEffectView new];
        } else {
            NSVisualEffectView *blur = [NSVisualEffectView new];
            blur.material = NSVisualEffectMaterialUnderWindowBackground;
            surface = blur;
        }
        NSBox *frost = [NSBox new];
        frost.boxType = NSBoxCustom;
        frost.titlePosition = NSNoTitle;
        frost.borderWidth = 0;
        frost.fillColor = [NSColor colorWithName:nil dynamicProvider:^(NSAppearance *appearance) {
            __block NSColor *colour;
            [appearance performAsCurrentDrawingAppearance:^{
                colour = [[NSColor.windowBackgroundColor colorUsingColorSpace:NSColorSpace.sRGBColorSpace] colorWithAlphaComponent:0.3];
            }];
            return colour;
        }];
        app.backdrop = [NSView new];
        fill(surface, app.backdrop, NSWindowAbove);
        fill(frost, app.backdrop, NSWindowAbove);
        fill(app.backdrop, window.contentView, NSWindowBelow);
    }
    window.opaque = !glass;
    window.backgroundColor = glass ? NSColor.clearColor : NSColor.windowBackgroundColor;
    window.titlebarAppearsTransparent = glass;
    // Changing the style keeps the size of the content. Keep the size of the window instead.
    NSRect frame = window.frame;
    if (glass) window.styleMask |= NSWindowStyleMaskFullSizeContentView;
    else window.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
    [window setFrame:frame display:NO];
    for (BNNode *node in app.nodes.allValues)
        if (node.kind == BN_LIST) ((BNList *)node.view).clear = glass;
}

static NSView *control(uint32_t id) { return app.nodes[@(id)].view; }

@implementation BNApp

- (void)press:(NSControl *)sender { emit(BN_PRESS, (uint32_t)sender.tag); }
- (void)change:(NSControl *)sender { emit(BN_CHANGE, (uint32_t)sender.tag); }
- (void)submit:(NSControl *)sender { emit(BN_SUBMIT, (uint32_t)sender.tag); }
- (void)controlTextDidChange:(NSNotification *)note { emit(BN_CHANGE, (uint32_t)((NSControl *)note.object).tag); }

// Return reaches the field here first. Handling it keeps the field focused, where its own action
// would end editing and select the text.
- (BOOL)control:(NSControl *)field textView:(NSTextView *)editor doCommandBySelector:(SEL)command {
    if (command != @selector(insertNewline:)) return NO;
    emit(BN_SUBMIT, (uint32_t)field.tag);
    return YES;
}

- (void)displayOptionsChanged:(NSNotification *)note {
    for (BNNode *node in self.nodes.allValues)
        if ([node.view isKindOfClass:BNStack.class]) [(BNStack *)node.view refreshPane];
}

- (void)quit:(id)sender { emit(BN_QUIT, 0); }

- (BOOL)windowShouldClose:(NSWindow *)window {
    emit(BN_QUIT, 0);
    return NO;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    emit(BN_QUIT, 0);
    return NSTerminateCancel;
}

// Quit from the Dock and logging out. Cancelling `terminate:` would cancel the logout, so take the
// request here and let `main` return.
- (void)quitEvent:(NSAppleEventDescriptor *)event reply:(NSAppleEventDescriptor *)reply { emit(BN_QUIT, 0); }

// A panel's own file types are looser: "txt" would let every kind of plain text through.
- (BOOL)panel:(NSOpenPanel *)panel shouldEnableURL:(NSURL *)url {
    NSNumber *folder, *package;
    [url getResourceValue:&folder forKey:NSURLIsDirectoryKey error:nil];
    [url getResourceValue:&package forKey:NSURLIsPackageKey error:nil];
    if (folder.boolValue && !package.boolValue) return YES;
    return [self.extensions containsObject:url.pathExtension.lowercaseString];
}

@end

static NSMenuItem *item(NSMenu *menu, NSString *title, SEL action, NSString *key) {
    return [menu addItemWithTitle:title action:action keyEquivalent:key];
}

static NSMenu *submenu(NSMenu *bar, NSString *title) {
    NSMenu *menu = [[NSMenu alloc] initWithTitle:title];
    [bar addItemWithTitle:title action:nil keyEquivalent:@""].submenu = menu;
    return menu;
}

static NSMenu *menus(NSString *name) {
    NSMenu *bar = [NSMenu new];

    NSMenu *main = submenu(bar, name);
    item(main, [@"About " stringByAppendingString:name], @selector(orderFrontStandardAboutPanel:), @"");
    [main addItem:NSMenuItem.separatorItem];
    NSMenu *services = [[NSMenu alloc] initWithTitle:@"Services"];
    item(main, @"Services", nil, @"").submenu = services;
    NSApp.servicesMenu = services;
    [main addItem:NSMenuItem.separatorItem];
    item(main, [@"Hide " stringByAppendingString:name], @selector(hide:), @"h");
    item(main, @"Hide Others", @selector(hideOtherApplications:), @"h").keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
    item(main, @"Show All", @selector(unhideAllApplications:), @"");
    [main addItem:NSMenuItem.separatorItem];
    item(main, [@"Quit " stringByAppendingString:name], @selector(quit:), @"q").target = app;

    NSMenu *file = submenu(bar, @"File");
    item(file, @"Close Window", @selector(performClose:), @"w");

    NSMenu *edit = submenu(bar, @"Edit");
    item(edit, @"Undo", @selector(undo:), @"z");
    item(edit, @"Redo", @selector(redo:), @"Z");
    [edit addItem:NSMenuItem.separatorItem];
    item(edit, @"Cut", @selector(cut:), @"x");
    item(edit, @"Copy", @selector(copy:), @"c");
    item(edit, @"Paste", @selector(paste:), @"v");
    item(edit, @"Delete", @selector(delete:), @"");
    item(edit, @"Select All", @selector(selectAll:), @"a");

    NSMenu *window = submenu(bar, @"Window");
    item(window, @"Minimize", @selector(performMiniaturize:), @"m");
    item(window, @"Zoom", @selector(performZoom:), @"");
    [window addItem:NSMenuItem.separatorItem];
    item(window, @"Bring All to Front", @selector(arrangeInFront:), @"");
    NSApp.windowsMenu = window;
    return bar;
}

uint32_t bn_open(const uint8_t *title, size_t length, uint32_t width, uint32_t height) {
    @autoreleasepool {
        NSString *name = string(title, length);
        // Outside an .app bundle the menu bar would show the file name of the program.
        NSBundle *bundle = NSBundle.mainBundle;
        if (!bundle.bundleIdentifier && [bundle.infoDictionary isKindOfClass:NSMutableDictionary.class])
            ((NSMutableDictionary *)bundle.infoDictionary)[@"CFBundleName"] = name;

        [NSApplication sharedApplication];
        if (!NSScreen.screens.count) return 0;
        app = [BNApp new];
        app.nodes = [NSMutableDictionary dictionary];
        app.events = [NSMutableArray array];
        NSApp.delegate = app;
        // Files can't be picked in the background: the open panel cancels. An accessory app could, but
        // its panels come to the front.
        [NSApp setActivationPolicy:background() ? NSApplicationActivationPolicyProhibited : NSApplicationActivationPolicyRegular];
        NSApp.mainMenu = menus(name);

        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        app.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, width, height) styleMask:style
                                                   backing:NSBackingStoreBuffered defer:YES];
        app.window.releasedWhenClosed = NO;
        app.window.title = name;
        app.window.delegate = app;
        app.window.tabbingMode = NSWindowTabbingModeDisallowed;
        [NSApp finishLaunching];
        [NSAppleEventManager.sharedAppleEventManager setEventHandler:app andSelector:@selector(quitEvent:reply:)
                                                       forEventClass:kCoreEventClass andEventID:kAEQuitApplication];
        [NSWorkspace.sharedWorkspace.notificationCenter addObserver:app selector:@selector(displayOptionsChanged:)
                                                               name:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification object:nil];
        return 1;
    }
}

static NSView *make(uint32_t kind) {
    switch (kind) {
        case BN_COLUMN: return [[BNStack alloc] initWithOrientation:NSUserInterfaceLayoutOrientationVertical];
        case BN_ROW: return [[BNStack alloc] initWithOrientation:NSUserInterfaceLayoutOrientationHorizontal];
        case BN_LABEL: return [NSTextField labelWithString:@""];
        case BN_BUTTON: return [NSButton buttonWithTitle:@"" target:app action:@selector(press:)];
        case BN_CHECKBOX: return [NSButton checkboxWithTitle:@"" target:app action:@selector(change:)];
        case BN_LIST: {
            BNList *list = [[BNList alloc] initWithFrame:NSZeroRect];
            list.clear = app.backdrop != nil;
            return list;
        }
        case BN_TEXT_FIELD: {
            BNField *field = [BNField textFieldWithString:@""];
            field.delegate = app;
            field.target = app;
            field.action = @selector(submit:);
            field.cell.sendsActionOnEndEditing = NO;
            field.usesSingleLineMode = YES;
            [field.widthAnchor constraintGreaterThanOrEqualToConstant:80].active = YES;
            return field;
        }
        default: return [BNSpacer new];
    }
}

void bn_create(uint32_t id, uint32_t kind) {
    @autoreleasepool {
        NSView *view = make(kind);
        view.translatesAutoresizingMaskIntoConstraints = NO;
        if ([view isKindOfClass:NSControl.class]) {
            NSControl *control = (NSControl *)view;
            control.tag = id;
            control.lineBreakMode = kind == BN_TEXT_FIELD ? NSLineBreakByClipping : NSLineBreakByTruncatingTail;
            for (int axis = 0; axis < 2; axis++) [view setContentHuggingPriority:750 forOrientation:axis];
            // Long text gives way before the window does.
            if (kind == BN_LABEL || kind == BN_CHECKBOX)
                [view setContentCompressionResistancePriority:250 forOrientation:NSLayoutConstraintOrientationHorizontal];
        }
        BNNode *node = [BNNode new];
        node.kind = kind;
        node.view = view;
        app.nodes[@(id)] = node;
    }
}

void bn_set_text(uint32_t id, uint32_t property, const uint8_t *text, size_t length) {
    @autoreleasepool {
        NSView *view = control(id);
        NSString *value = string(text, length);
        if ([view isKindOfClass:NSButton.class]) {
            ((NSButton *)view).title = value;
        } else if (property == BN_HINT) {
            ((NSTextField *)view).placeholderString = value;
        } else {
            NSTextField *field = (NSTextField *)view;
            NSText *editor = field.currentEditor;
            NSRange selection = editor.selectedRange;
            field.stringValue = value;
            if (!editor) return;
            NSUInteger start = MIN(selection.location, value.length);
            editor.selectedRange = NSMakeRange(start, MIN(selection.length, value.length - start));
        }
    }
}

// AppKit only colours destructive buttons in alerts, so do it here: a red button, or red text for a
// quiet one.
static void tint(NSButton *button) {
    NSColor *red = button.hasDestructiveAction ? NSColor.systemRedColor : nil;
    button.bezelColor = button.bordered ? red : nil;
    button.contentTintColor = button.bordered ? nil : red;
}

void bn_set_number(uint32_t id, uint32_t property, uint32_t value) {
    @autoreleasepool {
        NSView *view = control(id);
        switch (property) {
            case BN_ENABLED: ((NSControl *)view).enabled = value != 0; break;
            case BN_CHECKED: ((NSButton *)view).state = value ? NSControlStateValueOn : NSControlStateValueOff; break;
            case BN_ROLE:
                ((NSButton *)view).keyEquivalent = value == 1 ? @"\r" : @"";
                ((NSButton *)view).hasDestructiveAction = value == 2;
                tint((NSButton *)view);
                break;
            case BN_QUIET:
                ((NSButton *)view).bordered = value == 0;
                tint((NSButton *)view);
                break;
            case BN_GLASS:
                if ([view isKindOfClass:BNStack.class]) ((BNStack *)view).glass = value != 0;
                else if (@available(macOS 26, *)) ((NSButton *)view).bezelStyle = value ? NSBezelStyleGlass : NSBezelStylePush;
                break;
            case BN_SPACING: ((BNStack *)view).spacing = value; break;
            case BN_PADDING: ((BNStack *)view).padding = value; break;
            case BN_LOOK: {
                NSTextField *label = (NSTextField *)view;
                CGFloat title = [NSFont preferredFontForTextStyle:NSFontTextStyleTitle2 options:@{}].pointSize;
                label.font = value == 1 ? [NSFont boldSystemFontOfSize:title]
                           : [NSFont systemFontOfSize:value == 2 ? NSFont.smallSystemFontSize : NSFont.systemFontSize];
                label.textColor = value == 2 ? NSColor.secondaryLabelColor : NSColor.labelColor;
                break;
            }
        }
    }
}

static void detach(BNNode *node) {
    NSView *parent = control(node.parent);
    if ([parent isKindOfClass:BNStack.class]) [(BNStack *)parent take:node.view];
    if ([parent isKindOfClass:BNList.class]) [(BNList *)parent take:node.view];
}

void bn_place(uint32_t parent, uint32_t id, uint32_t index) {
    @autoreleasepool {
        BNNode *node = app.nodes[@(id)];
        node.parent = parent;
        NSView *container = parent ? control(parent) : app.window.contentView;
        if ([container isKindOfClass:BNStack.class]) {
            [(BNStack *)container insert:node.view at:index];
        } else if ([container isKindOfClass:BNList.class]) {
            [(BNList *)container insert:node.view at:index];
        } else {
            ((BNStack *)node.view).fillsWindow = YES;
            NSLayoutGuide *safe = container.safeAreaLayoutGuide;
            [container addSubview:node.view];
            [NSLayoutConstraint activateConstraints:@[
                [node.view.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
                [node.view.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
                [node.view.topAnchor constraintEqualToAnchor:safe.topAnchor],
                [node.view.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],
            ]];
        }
    }
}

void bn_remove(uint32_t id) {
    @autoreleasepool {
        detach(app.nodes[@(id)]);
        [app.nodes removeObjectForKey:@(id)];
    }
}

static NSTextField *firstField(NSView *view) {
    if ([view isKindOfClass:BNField.class] && ((BNField *)view).enabled) return (NSTextField *)view;
    for (NSView *child in view.subviews) {
        NSTextField *found = firstField(child);
        if (found) return found;
    }
    return nil;
}

void bn_show(void) {
    @autoreleasepool {
        [app.window layoutIfNeeded];
        [app.window center];
        if (background()) [app.window orderFrontRegardless];
        else [app.window makeKeyAndOrderFront:nil];
        NSTextField *field = firstField(app.window.contentView);
        if (field) [app.window makeFirstResponder:field];
        if (!background()) [NSApp activateIgnoringOtherApps:YES];
    }
}

void bn_focus(uint32_t id) {
    @autoreleasepool {
        NSView *view = control(id);
        // Focusing a field that's being edited would select its text.
        if ([view isKindOfClass:NSTextField.class] && ((NSTextField *)view).currentEditor) return;
        [app.window makeFirstResponder:view];
    }
}

void bn_wait(BNEvent *event) {
    while (!app.events.count) {
        @autoreleasepool {
            NSEvent *next = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:NSDate.distantFuture
                                                  inMode:NSDefaultRunLoopMode dequeue:YES];
            // A button can have one key, and AppKit gives Escape to nothing but a button called Cancel.
            if (next.type == NSEventTypeKeyDown && next.keyCode == 53 && app.alert && next.window == app.alert)
                [app.window endSheet:app.alert returnCode:0];
            else if (next) [NSApp sendEvent:next];
            [NSApp updateWindows];
        }
    }
    @autoreleasepool {
        [app.events.firstObject getValue:event size:sizeof *event];
        [app.events removeObjectAtIndex:0];
    }
}

size_t bn_read_text(uint32_t id, uint8_t *buffer, size_t capacity) {
    @autoreleasepool {
        NSData *text = [((NSTextField *)control(id)).stringValue dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES];
        if (text.length <= capacity) [text getBytes:buffer length:text.length];
        return text.length;
    }
}

uint32_t bn_read_checked(uint32_t id) {
    @autoreleasepool { return ((NSButton *)control(id)).state == NSControlStateValueOn; }
}

void bn_close(void) {
    @autoreleasepool {
        NSWindow *sheet = app.window.attachedSheet;
        if (sheet) [app.window endSheet:sheet returnCode:NSModalResponseAbort];
        [app.window orderOut:nil];
        [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:app];
        app.window.delegate = nil;
        NSApp.delegate = nil;
        app = nil;
    }
}

// The dialog may also end because the app is quitting.
static void answer(uint32_t number, NSData *text) {
    if (!app) return;
    app.answer = text;
    emit(BN_ANSWER, number);
}

static NSArray<NSString *> *split(const uint8_t *texts, size_t length) {
    NSMutableArray *all = [[string(texts, length) componentsSeparatedByString:@"\0"] mutableCopy];
    [all removeLastObject];
    return all;
}

void bn_alert(uint32_t style, const uint8_t *title, size_t title_length, const uint8_t *message, size_t message_length,
              const uint8_t *labels, size_t labels_length, const uint32_t *roles, size_t count) {
    @autoreleasepool {
        NSAlert *alert = [NSAlert new];
        alert.alertStyle = style == BN_ERROR ? NSAlertStyleCritical : style == BN_WARNING ? NSAlertStyleWarning : NSAlertStyleInformational;
        alert.messageText = string(title, title_length);
        alert.informativeText = string(message, message_length);
        // The first button gets the place of the default one, and Cancel comes last.
        NSArray<NSString *> *titles = split(labels, labels_length);
        for (size_t i = 1; i <= count; i++) {
            size_t label = i % count;
            NSButton *button = [alert addButtonWithTitle:titles[label]];
            button.tag = (NSInteger)label;
            button.keyEquivalent = roles[label] == 1 ? @"\r" : @"";
            button.hasDestructiveAction = roles[label] == 2;
        }
        [alert beginSheetModalForWindow:app.window completionHandler:^(NSModalResponse response) {
            app.alert = nil;
            answer(response < 0 ? 0 : (uint32_t)response, nil);
        }];
        app.alert = alert.window;
    }
}

void bn_pick(uint32_t kind, const uint8_t *name, size_t name_length, const uint8_t *extensions, size_t extensions_length) {
    @autoreleasepool {
        NSMutableArray<NSString *> *allowed = [NSMutableArray array];
        for (NSString *extension in split(extensions, extensions_length)) [allowed addObject:extension.lowercaseString];
        app.extensions = allowed;
        NSSavePanel *panel;
        if (kind == BN_PICK_SAVE) {
            panel = [NSSavePanel savePanel];
            panel.nameFieldStringValue = string(name, name_length);
            NSMutableArray<UTType *> *types = [NSMutableArray array];
            for (NSString *extension in allowed) [types addObject:[UTType typeWithFilenameExtension:extension] ?: UTTypeData];
            panel.allowedContentTypes = types;
        } else {
            NSOpenPanel *open = [NSOpenPanel openPanel];
            open.canChooseFiles = kind != BN_PICK_FOLDER;
            open.canChooseDirectories = kind == BN_PICK_FOLDER;
            open.canCreateDirectories = kind == BN_PICK_FOLDER;
            open.allowsMultipleSelection = kind == BN_PICK_FILES;
            if (allowed.count) open.delegate = app;
            panel = open;
        }
        [panel beginSheetModalForWindow:app.window completionHandler:^(NSModalResponse response) {
            if (response != NSModalResponseOK) {
                answer(0, nil);
                return;
            }
            NSMutableData *paths = [NSMutableData data];
            for (NSURL *url in kind == BN_PICK_SAVE ? @[panel.URL] : ((NSOpenPanel *)panel).URLs) {
                [paths appendData:[url.path dataUsingEncoding:NSUTF8StringEncoding]];
                [paths appendBytes:"" length:1];
            }
            answer(1, paths);
        }];
    }
}

void bn_write_clipboard(const uint8_t *text, size_t length) {
    @autoreleasepool {
        [NSPasteboard.generalPasteboard clearContents];
        [NSPasteboard.generalPasteboard setString:string(text, length) forType:NSPasteboardTypeString];
    }
}

void bn_read_clipboard(void) {
    @autoreleasepool {
        NSString *text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
        text = [text stringByReplacingOccurrencesOfString:@"\r\n" withString:@"\n"];
        answer(text != nil, [text dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES]);
    }
}

void bn_launch(uint32_t kind, const uint8_t *target, size_t length) {
    @autoreleasepool {
        NSString *text = string(target, length);
        NSURL *url = kind == BN_LAUNCH_URL ? [NSURL URLWithString:text] : text.length ? [NSURL fileURLWithPath:text] : nil;
        if (!url) {
            answer(0, nil);
            return;
        }
        [NSWorkspace.sharedWorkspace openURL:url configuration:[NSWorkspaceOpenConfiguration configuration]
                           completionHandler:^(NSRunningApplication *opened, NSError *error) {
            dispatch_async(dispatch_get_main_queue(), ^{ answer(error == nil, nil); });
        }];
    }
}

size_t bn_read_answer(uint8_t *buffer, size_t capacity) {
    @autoreleasepool {
        NSData *text = app.answer;
        if (text.length <= capacity) [text getBytes:buffer length:text.length];
        return text.length;
    }
}
