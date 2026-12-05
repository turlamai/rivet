import Carbon.HIToolbox
import Foundation
import Testing
@testable import RivetSystem

@Suite(.serialized)  // shares the Carbon application event target
@MainActor
struct RivetGlobalShortcutsTests {
    @Test func parseAcceptsModifiersAndKeys() {
        let cmdShiftSpace = RivetGlobalShortcuts.parse("Cmd+Shift+Space")
        #expect(cmdShiftSpace?.modifiers == UInt32(cmdKey | shiftKey))
        #expect(cmdShiftSpace?.keyCode == UInt32(kVK_Space))

        let ctrlAltT = RivetGlobalShortcuts.parse("CTRL+alt+t")
        #expect(ctrlAltT?.modifiers == UInt32(controlKey | optionKey))
        #expect(ctrlAltT?.keyCode == UInt32(kVK_ANSI_T))

        #expect(RivetGlobalShortcuts.parse("cmd+1")?.keyCode == UInt32(kVK_ANSI_1))
        #expect(RivetGlobalShortcuts.parse("super+f13")?.keyCode == UInt32(kVK_F13))
        #expect(RivetGlobalShortcuts.parse("option+delete")?
            .keyCode == UInt32(kVK_ForwardDelete))
        #expect(RivetGlobalShortcuts.parse("shift+backspace")?
            .keyCode == UInt32(kVK_Delete))
        #expect(RivetGlobalShortcuts.parse("win+left")?.modifiers == UInt32(cmdKey))

        let bare = RivetGlobalShortcuts.parse("a")
        #expect(bare?.modifiers == 0)
        #expect(bare?.keyCode == UInt32(kVK_ANSI_A))
    }

    @Test func allFunctionKeysUseExactCarbonCodes() {
        let expected = [kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5,
                        kVK_F6, kVK_F7, kVK_F8, kVK_F9, kVK_F10,
                        kVK_F11, kVK_F12, kVK_F13, kVK_F14, kVK_F15,
                        kVK_F16, kVK_F17, kVK_F18, kVK_F19, kVK_F20]
        for (offset, code) in expected.enumerated() {
            #expect(RivetGlobalShortcuts.parse("ctrl+f\(offset + 1)")?.keyCode == UInt32(code))
        }
    }

    @Test func parseRejectsMalformedTriggers() {
        #expect(RivetGlobalShortcuts.parse("") == nil)
        #expect(RivetGlobalShortcuts.parse("cmd+") == nil)
        #expect(RivetGlobalShortcuts.parse("cmd") == nil)
        #expect(RivetGlobalShortcuts.parse("foo+a") == nil)
        #expect(RivetGlobalShortcuts.parse("a+b") == nil)
        #expect(RivetGlobalShortcuts.parse("+a") == nil)
        #expect(RivetGlobalShortcuts.parse("cmd+shift+ctrl+alt+meta+hyper+a") == nil)
        #expect(RivetGlobalShortcuts.parse("f25") == nil)
        #expect(RivetGlobalShortcuts.parse("f0") == nil)
        #expect(RivetGlobalShortcuts.parse("cmd+home+l") == nil)
    }

    @Test func controllerIdentitiesDoNotOverlapOrReuse() throws {
        let first = RivetGlobalShortcuts()
        let second = RivetGlobalShortcuts()
        try #require(first.register(shortcutID: "same", trigger: "ctrl+alt+shift+f19"))
        try #require(second.register(shortcutID: "same", trigger: "ctrl+alt+shift+f20"))
        let firstID = try #require(first.registeredEventID(shortcutID: "same"))
        let secondID = try #require(second.registeredEventID(shortcutID: "same"))
        #expect(firstID != secondID)
        try #require(first.unregister(shortcutID: "same"))
        try #require(first.register(shortcutID: "same", trigger: "ctrl+alt+shift+f19"))
        let replacementID = try #require(first.registeredEventID(shortcutID: "same"))
        #expect(replacementID != firstID)
        #expect(replacementID != secondID)
        #expect(first.unregister(shortcutID: "same"))
        #expect(second.unregister(shortcutID: "same"))
    }

    private final class ActivationLog: @unchecked Sendable {
        private let lock = NSLock()
        private var entries: [String] = []
        func append(_ id: String) {
            lock.lock()
            defer { lock.unlock() }
            entries.append(id)
        }
        func snapshot() -> [String] {
            lock.lock()
            defer { lock.unlock() }
            return entries
        }
    }

    // Construct an actual Carbon event and deliver it through the installed
    // application event handlers, without synthesizing a physical keystroke.
    private func dispatchHotKey(_ id: UInt32) throws -> OSStatus {
        var event: EventRef?
        let status = CreateEvent(nil, OSType(kEventClassKeyboard),
                                 UInt32(kEventHotKeyPressed),
                                 GetCurrentEventTime(), 0, &event)
        try #require(status == noErr)
        let created = try #require(event)
        defer { ReleaseEvent(created) }
        var identifier = EventHotKeyID(signature: 0x52565453, id: id)
        let parameterStatus = SetEventParameter(
            created, EventParamName(kEventParamDirectObject),
            EventParamType(typeEventHotKeyID),
            MemoryLayout<EventHotKeyID>.size, &identifier)
        try #require(parameterStatus == noErr)
        return SendEventToEventTarget(created, GetApplicationEventTarget())
    }

    @Test func routesCarbonEventsToOwningController() throws {
        let first = RivetGlobalShortcuts()
        let second = RivetGlobalShortcuts()
        let firstLog = ActivationLog()
        let secondLog = ActivationLog()
        first.setActivationHandler { id, _, _ in firstLog.append(id) }
        second.setActivationHandler { id, _, _ in secondLog.append(id) }
        try #require(first.register(shortcutID: "first", trigger: "ctrl+alt+shift+f19"))
        try #require(second.register(shortcutID: "second", trigger: "ctrl+alt+shift+f20"))
        let firstID = try #require(first.registeredEventID(shortcutID: "first"))
        let secondID = try #require(second.registeredEventID(shortcutID: "second"))
        #expect(try dispatchHotKey(firstID) == noErr)
        #expect(try dispatchHotKey(secondID) == noErr)
        #expect(firstLog.snapshot() == ["first"])
        #expect(secondLog.snapshot() == ["second"])
        try #require(first.unregister(shortcutID: "first"))
        try #require(first.register(shortcutID: "replacement", trigger: "ctrl+alt+shift+f19"))
        let replacement = try #require(first.registeredEventID(shortcutID: "replacement"))
        _ = try dispatchHotKey(firstID)
        #expect(firstLog.snapshot() == ["first"])
        #expect(secondLog.snapshot() == ["second"])
        #expect(try dispatchHotKey(replacement) == noErr)
        #expect(firstLog.snapshot() == ["first", "replacement"])
        #expect(secondLog.snapshot() == ["second"])
    }

    @Test func registrationLifecycleRoundTrips() {
        // Beyond every shipped Apple keyboard; registering it cannot shadow
        // a real user shortcut during the test.
        let shortcuts = RivetGlobalShortcuts()
        #expect(RivetGlobalShortcuts.available())
        #expect(shortcuts.register(shortcutID: "obscure", trigger: "Ctrl+Alt+Shift+F20"))
        // Duplicate ids and duplicate live triggers are refused.
        #expect(!shortcuts.register(shortcutID: "obscure", trigger: "Ctrl+Alt+Shift+F19"))
        #expect(!shortcuts.register(shortcutID: "other", trigger: "ctrl+alt+shift+f20"))
        #expect(shortcuts.unregister(shortcutID: "obscure"))
        #expect(!shortcuts.unregister(shortcutID: "obscure"))
        // The freed trigger is registerable again under another id.
        #expect(shortcuts.register(shortcutID: "other", trigger: "ctrl+alt+shift+f20"))
        #expect(shortcuts.unregister(shortcutID: "other"))
    }
}
