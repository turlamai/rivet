import AppKit
import Darwin
import Foundation
import Security
import ServiceManagement
import UserNotifications

public enum RivetSystemError: Error, CustomStringConvertible {
    case posix(String, Int32)
    case keychain(OSStatus)
    case invalidUTF8
    case notificationsUnavailable

    public var description: String {
        switch self {
        case .posix(let operation, let code): return "\(operation) failed (errno \(code))"
        case .keychain(let status):
            return SecCopyErrorMessageString(status, nil) as String? ?? "Keychain error \(status)"
        case .invalidUTF8: return "stored secret is not valid UTF-8"
        case .notificationsUnavailable:
            return "macOS notifications require a packaged .app bundle with an application identifier"
        }
    }
}

/// A process-wide lock backed by flock(2). A persistent Application Support
/// lock is the source of truth. Keep the previous Caches lock as a second
/// lease so older hosts that still hold the original cache inode cannot
/// also win. If the old lock file was already unlinked while an unmodified
/// older host is running, that host cannot recognize the new persistent lock.
/// Both descriptors remain open until process exit and flock releases them on
/// crash. Do not delete a lock file: unlinking a held file permits a new
/// inode to be locked by another process.
public final class RivetSingleInstance: @unchecked Sendable {
    private let descriptor: Int32
    private let legacyDescriptor: Int32
    public let isPrimary: Bool

    public init(applicationID: String) throws {
        let manager = FileManager.default
        let persistentRoot = manager.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Rivet/InstanceLocks", isDirectory: true)
        let legacyRoot = manager.urls(for: .cachesDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Rivet/InstanceLocks", isDirectory: true)
        try manager.createDirectory(at: persistentRoot, withIntermediateDirectories: true)
        try manager.createDirectory(at: legacyRoot, withIntermediateDirectories: true)

        let safeID = applicationID.replacingOccurrences(of: "/", with: "_")
        let persistentPath = persistentRoot.appendingPathComponent(safeID + ".lock").path
        let legacyPath = legacyRoot.appendingPathComponent(safeID + ".lock").path

        let persistentFD = Darwin.open(persistentPath, O_CREAT | O_RDWR | O_CLOEXEC,
                                      S_IRUSR | S_IWUSR)
        guard persistentFD >= 0 else { throw RivetSystemError.posix("open", errno) }
        let cacheFD = Darwin.open(legacyPath, O_CREAT | O_RDWR | O_CLOEXEC,
                                  S_IRUSR | S_IWUSR)
        guard cacheFD >= 0 else {
            let openError = errno
            _ = Darwin.close(persistentFD)
            throw RivetSystemError.posix("open", openError)
        }

        descriptor = persistentFD
        legacyDescriptor = cacheFD
        // Lock the old path first: old hosts still check only this inode.
        let legacyAcquired = flock(legacyDescriptor, LOCK_EX | LOCK_NB) == 0
        isPrimary = legacyAcquired && flock(descriptor, LOCK_EX | LOCK_NB) == 0
        if legacyAcquired && !isPrimary {
            _ = flock(legacyDescriptor, LOCK_UN)
        }
    }

    deinit {
        if isPrimary {
            _ = flock(descriptor, LOCK_UN)
            _ = flock(legacyDescriptor, LOCK_UN)
        }
        _ = Darwin.close(descriptor)
        _ = Darwin.close(legacyDescriptor)
    }
}

public enum RivetSecureStorage {
    public static func set(service: String, account: String, secret: Data) throws {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account
        ]
        let attributes: [String: Any] = [kSecValueData as String: secret]
        let updated = SecItemUpdate(query as CFDictionary, attributes as CFDictionary)
        if updated == errSecItemNotFound {
            var inserted = query
            inserted[kSecValueData as String] = secret
            let status = SecItemAdd(inserted as CFDictionary, nil)
            guard status == errSecSuccess else { throw RivetSystemError.keychain(status) }
        } else if updated != errSecSuccess {
            throw RivetSystemError.keychain(updated)
        }
    }

    public static func get(service: String, account: String) throws -> Data? {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne
        ]
        var result: CFTypeRef?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        if status == errSecItemNotFound { return nil }
        guard status == errSecSuccess else { throw RivetSystemError.keychain(status) }
        return result as? Data
    }

    public static func remove(service: String, account: String) throws {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account
        ]
        let status = SecItemDelete(query as CFDictionary)
        guard status == errSecSuccess || status == errSecItemNotFound else {
            throw RivetSystemError.keychain(status)
        }
    }
}

public enum RivetNotifications {
    /// UserNotifications raises an Objective-C exception, rather than a Swift
    /// error, when invoked by a command-line executable outside an app bundle.
    /// Check the process identity before crossing that framework boundary.
    public static var isAvailable: Bool {
        isAvailable(
            bundleURL: Bundle.main.bundleURL,
            bundleIdentifier: Bundle.main.bundleIdentifier
        )
    }

    static func isAvailable(bundleURL: URL, bundleIdentifier: String?) -> Bool {
        bundleURL.pathExtension.caseInsensitiveCompare("app") == .orderedSame
            && !(bundleIdentifier?.isEmpty ?? true)
    }

    public static func requestAuthorization() async throws -> Bool {
        guard isAvailable else { return false }
        return try await UNUserNotificationCenter.current()
            .requestAuthorization(options: [.alert, .badge, .sound])
    }

    public static func show(title: String, body: String, identifier: String = UUID().uuidString) async throws {
        guard isAvailable else { throw RivetSystemError.notificationsUnavailable }
        let content = UNMutableNotificationContent()
        content.title = title
        content.body = body
        let request = UNNotificationRequest(identifier: identifier, content: content, trigger: nil)
        try await UNUserNotificationCenter.current().add(request)
    }
}

@available(macOS 13.0, *)
public enum RivetLoginItem {
    public static var enabled: Bool { SMAppService.mainApp.status == .enabled }

    public static func setEnabled(_ enabled: Bool) throws {
        if enabled {
            if SMAppService.mainApp.status != .enabled { try SMAppService.mainApp.register() }
        } else if SMAppService.mainApp.status == .enabled {
            try SMAppService.mainApp.unregister()
        }
    }
}

/// One entry of a status-bar menu. `.separator` renders an `NSMenuItem.separator()`
/// and never carries an action; `.action` entries dispatch by `identifier`.
public enum RivetMenuItem {
    case action(label: String, identifier: String, handler: () -> Void)
    case separator
}

@MainActor
public final class RivetMenuBarController: NSObject {
    private var item: NSStatusItem?
    private var menu: NSMenu?
    private var actions: [String: () -> Void] = [:]
    private var currentItems: [RivetMenuItem] = []
    private var currentToolTip: String?
    // AppKit does not send the button action while NSStatusItem.menu is set.
    // Click-action mode therefore detaches (but retains) the menu.
    private var clickHandler: (() -> Void)?

    public func install(title: String, menuItems: [(String, String, () -> Void)]) {
        install(
            title: title,
            items: menuItems.map {
                .action(label: $0.0, identifier: $0.1, handler: $0.2)
            })
    }

    public func install(title: String, items: [RivetMenuItem]) {
        installStatusItem(length: NSStatusItem.variableLength) { button in
            button.image = nil
            button.imagePosition = .noImage
            button.title = title
        }
        rebuild(items: items)
    }

    /// Template image in place of a text title; rendered as a template so it
    /// follows the menu bar's light/dark appearance.
    public func install(icon: NSImage, items: [RivetMenuItem]) {
        // An icon-only item occupies one system-standard square, independent
        // of menu contents or the current template image's intrinsic width.
        installStatusItem(length: NSStatusItem.squareLength) { button in
            button.title = ""
            button.imagePosition = .imageOnly
            icon.isTemplate = true
            button.image = icon
        }
        rebuild(items: items)
    }

    /// Replace the image without recreating the status item or menu. The
    /// square slot stays stable across idle, notification and focus glyphs.
    public func setIcon(_ icon: NSImage) {
        guard let item, let button = item.button else { return }
        icon.isTemplate = true
        item.length = NSStatusItem.squareLength
        button.title = ""
        button.imagePosition = .imageOnly
        button.image = icon
    }

    /// Replace every menu entry in place (labels, handlers, separators),
    /// keeping the status item, title/icon, and tooltip.
    public func update(items: [RivetMenuItem]) {
        rebuild(items: items)
    }

    /// Swap one entry's label without rebuilding the whole menu.
    public func setItem(_ identifier: String, label: String) {
        guard let menu else { return }
        for entry in menu.items
        where entry.representedObject as? String == identifier {
            entry.title = label
        }
        currentItems = currentItems.map { current in
            guard case let .action(_, currentIdentifier, handler) = current,
                  currentIdentifier == identifier
            else { return current }
            return .action(label: label, identifier: currentIdentifier, handler: handler)
        }
    }

    public func setToolTip(_ text: String?) {
        currentToolTip = text
        item?.button?.toolTip = text
    }

    /// Switch between click-action and menu modes. AppKit does not dispatch a
    /// status-button action while a menu is attached, so a non-nil handler
    /// temporarily hides the menu. Pass nil to restore menu-at-click.
    public func setClickAction(_ handler: (() -> Void)?) {
        clickHandler = handler
        guard let item, let button = item.button else { return }
        if handler != nil {
            item.menu = nil
            button.target = self
            button.action = #selector(handleClick(_:))
        } else {
            button.target = nil
            button.action = nil
            item.menu = menu
        }
    }

    public func remove() {
        if let item { NSStatusBar.system.removeStatusItem(item) }
        item = nil
        menu = nil
        actions.removeAll()
        currentItems = []
        currentToolTip = nil
        clickHandler = nil
    }

    /// Test hook: the live NSMenu backing the status item.
    var menuForTesting: NSMenu? { item?.menu }
    var retainedMenuForTesting: NSMenu? { menu }
    var buttonForTesting: NSStatusBarButton? { item?.button }

    // MARK: internals

    private func installStatusItem(length: CGFloat, _ configure: (NSStatusBarButton) -> Void) {
        if let existing = item {
            NSStatusBar.system.removeStatusItem(existing)
        }
        let statusItem = NSStatusBar.system.statusItem(withLength: length)
        if let button = statusItem.button {
            configure(button)
            button.toolTip = currentToolTip
            if clickHandler != nil {
                button.action = #selector(handleClick(_:))
                button.target = self
            }
        }
        item = statusItem
    }

    private func rebuild(items: [RivetMenuItem]) {
        let menu = NSMenu()
        actions.removeAll()
        for entry in items {
            switch entry {
            case let .action(label, identifier, action):
                actions[identifier] = action
                let item = NSMenuItem(
                    title: label, action: #selector(invoke(_:)), keyEquivalent: "")
                item.representedObject = identifier
                item.target = self
                menu.addItem(item)
            case .separator:
                menu.addItem(NSMenuItem.separator())
            }
        }
        self.menu = menu
        item?.menu = clickHandler == nil ? menu : nil
        currentItems = items
    }

    @objc private func invoke(_ sender: NSMenuItem) {
        guard let identifier = sender.representedObject as? String else { return }
        actions[identifier]?()
    }

    @objc private func handleClick(_ sender: NSStatusBarButton) {
        clickHandler?()
    }
}

/// Buffers early URL/file-open events until the native host installs its
/// application callback. Keep all access on the AppKit/SwiftUI main actor.
/// This router does not invoke Racket itself: products decide which typed RPC
/// (if any) should receive a validated activation after backend startup.
@MainActor
public final class RivetActivationRouter {
    /// Bound pre-handler memory even when the product never installs a callback.
    public static let pendingLimit = 64

    public var onURLs: (([URL]) -> Void)? {
        didSet { deliverPendingIfReady() }
    }

    /// Events discarded because a missing callback filled the startup buffer.
    /// The newest activations are retained; hosts can report this diagnostic.
    public private(set) var droppedURLCount = 0
    public var pendingURLCount: Int { pendingURLs.count }

    private var pendingURLs: [URL] = []

    public init() {}

    public func handle(_ urls: [URL]) {
        guard !urls.isEmpty else { return }
        if let onURLs {
            onURLs(urls)
            return
        }

        for url in urls {
            if pendingURLs.count == Self.pendingLimit {
                pendingURLs.removeFirst()
                droppedURLCount += 1
            }
            pendingURLs.append(url)
        }
    }

    private func deliverPendingIfReady() {
        guard let onURLs, !pendingURLs.isEmpty else { return }
        // Clear before invoking product code: a reentrant activation cannot
        // replay the same URL, and later activations stay in arrival order.
        let toDeliver = pendingURLs
        pendingURLs.removeAll()
        onURLs(toDeliver)
    }
}
