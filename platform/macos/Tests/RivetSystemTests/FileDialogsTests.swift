import AppKit
import Testing
@testable import RivetSystem

@Test func fileDialogFiltersNormalizeExtensionsAndRejectPatterns() {
    let filter = RivetFileDialogFilter(
        label: "Images",
        extensions: ["PNG", ".jpg", " *.gif", "folder/png", "", "."]
    )
    #expect(filter.label == "Images")
    #expect(filter.extensions == ["png", "jpg"])
}

@MainActor
@Test func fileDialogCancellationOwnsTerminalResponse() async {
    let session = RivetFileDialogSession()
    var cancels = 0
    let response: NSApplication.ModalResponse = await withCheckedContinuation { continuation in
        session.start(continuation: continuation, cancel: {
            cancels += 1
            // AppKit may synchronously deliver a completion during cancel.
            session.finish(.OK)
        })
        session.cancel()
        session.cancel()
        session.finish(.OK)
    }
    #expect(response == .cancel)
    #expect(cancels == 1)
}

@MainActor
@Test func fileDialogCompletionIgnoresLateCancellation() async {
    let session = RivetFileDialogSession()
    var cancels = 0
    let response: NSApplication.ModalResponse = await withCheckedContinuation { continuation in
        session.start(continuation: continuation, cancel: { cancels += 1 })
        session.finish(.OK)
        session.cancel()
        session.finish(.cancel)
    }
    #expect(response == .OK)
    #expect(cancels == 0)
}

@MainActor
@Test func preCancelledFileDialogTasksReturnWithoutPresenting() async {
    let open = Task { @MainActor in
        await RivetFileDialogs.openFiles()
    }
    open.cancel()
    let save = Task { @MainActor in
        await RivetFileDialogs.saveFile()
    }
    save.cancel()
    #expect(await open.value == nil)
    #expect(await save.value == nil)
}
