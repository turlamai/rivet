import Foundation
import Testing
import RivetRuntime
@testable import RivetUI

private enum StateRPCError: Error { case rejected }

private actor StateRPC: RivetRPCClient {
    private var calls: [CheckedContinuation<RivetValue, Error>] = []
    private var observers: [(Int, CheckedContinuation<Void, Never>)] = []
    func call(_ name: String, arguments: [RivetValue]) async throws -> RivetValue {
        try await withCheckedThrowingContinuation { continuation in
            calls.append(continuation)
            let ready = observers.filter { $0.0 <= calls.count }
            observers.removeAll { $0.0 <= calls.count }
            for (_, observer) in ready { observer.resume() }
        }
    }
    func waitForCall(_ count: Int = 1) async {
        if calls.count >= count { return }
        await withCheckedContinuation { observers.append((count, $0)) }
    }
    func reply(_ value: RivetValue, at index: Int = 0) {
        calls.remove(at: index).resume(returning: value)
    }
    func fail() {
        calls.removeFirst().resume(throwing: StateRPCError.rejected)
    }
}

@MainActor @Test func stateEventSupersedesOutstandingRefresh() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let refresh = Task { try await store.refresh("count") }
    await rpc.waitForCall()
    #expect(store.receive(eventName: "$state", value: .list([.string("count"), .int64(7)])))
    await rpc.reply(.int64(3))
    #expect(try await refresh.value == .int64(3))
    #expect(store.value(for: "count") == .int64(7))
    #expect(!store.receive(eventName: "other", value: .int64(0)))
    #expect(!store.receive(eventName: "$state", value: .list([.string("count")])))
}

@MainActor @Test func stateStoreUsesConfirmedValueAndResetInvalidatesReply() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let write = Task { try await store.set("count", value: .int64(8)) }
    await rpc.waitForCall()
    await rpc.reply(.int64(6))
    #expect(try await write.value == .int64(6))
    #expect(store.value(for: "count") == .int64(6))
    let refresh = Task { try await store.refresh("count") }
    await rpc.waitForCall()
    store.reset()
    await rpc.reply(.int64(99))
    #expect(try await refresh.value == .int64(99))
    #expect(store.values.isEmpty)
}

@MainActor @Test func newerRefreshWinsEvenWhenOlderReplyArrivesLast() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let old = Task { try await store.refresh("count") }
    await rpc.waitForCall()
    let newer = Task { try await store.refresh("count") }
    await rpc.waitForCall(2)
    await rpc.reply(.int64(20), at: 1)
    #expect(try await newer.value == .int64(20))
    await rpc.reply(.int64(10))
    #expect(try await old.value == .int64(10))
    #expect(store.value(for: "count") == .int64(20))
}

@MainActor @Test func cancelledAndFailedWritesPreserveProjection() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    store.apply(.init(name: "count", value: .int64(1)))
    let cancelled = Task { try await store.set("count", value: .int64(2)) }
    await rpc.waitForCall()
    cancelled.cancel()
    await rpc.reply(.int64(2))
    do {
        _ = try await cancelled.value
        Issue.record("cancelled write returned successfully")
    } catch is CancellationError {}
    #expect(store.value(for: "count") == .int64(1))

    let failed = Task { try await store.set("count", value: .int64(3)) }
    await rpc.waitForCall()
    await rpc.fail()
    do {
        _ = try await failed.value
        Issue.record("rejected write returned successfully")
    } catch StateRPCError.rejected {}
    #expect(store.value(for: "count") == .int64(1))

    let retry = Task { try await store.refresh("count") }
    await rpc.waitForCall()
    await rpc.reply(.int64(4))
    #expect(try await retry.value == .int64(4))
    #expect(store.value(for: "count") == .int64(4))
}

@MainActor @Test func unrelatedKeysDoNotInvalidateEachOther() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let first = Task { try await store.refresh("first") }
    await rpc.waitForCall()
    let second = Task { try await store.refresh("second") }
    await rpc.waitForCall(2)
    store.apply(.init(name: "first", value: .int64(10)))
    await rpc.reply(.int64(20), at: 1)
    await rpc.reply(.int64(0))
    _ = try await first.value
    _ = try await second.value
    #expect(store.value(for: "first") == .int64(10))
    #expect(store.value(for: "second") == .int64(20))
}

@MainActor @Test func typedStateKeysDistinguishMissingAndInvalidValues() throws {
    let store = RivetStateStore(client: StateRPC())
    let count = RivetStateKey<Int64>.int64("count")
    #expect(try store.value(for: count) == nil)
    store.apply(.init(name: "count", value: .int64(12)))
    #expect(try store.value(for: count) == 12)
    store.apply(.init(name: "count", value: .string("invalid")))
    do {
        _ = try store.value(for: count)
        Issue.record("incompatible value was accepted")
    } catch let error as RivetStateCodecError {
        #expect(error == .typeMismatch(name: "count", expected: "int64"))
    }
    let title = RivetStateKey<String>.string("title")
    store.apply(.init(name: "title", value: .string("")))
    #expect(try store.value(for: title) == "")
}

@MainActor @Test func typedWriteReturnsDecodedAuthoritativeValue() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let count = RivetStateKey<Int64>.int64("count")
    let write = Task { try await store.set(count, value: 100) }
    await rpc.waitForCall()
    await rpc.reply(.int64(50))
    #expect(try await write.value == 50)
    #expect(try store.value(for: count) == 50)
    let read = Task { try await store.refresh(count) }
    await rpc.waitForCall()
    await rpc.reply(.int64(42))
    #expect(try await read.value == 42)
}

@MainActor @Test func customStateCodecSupportsApplicationTypes() throws {
    struct Pair: Sendable, Equatable { let left: Int64; let right: Int64 }
    let key = RivetStateKey<Pair>("pair", encode: {
        .list([.int64($0.left), .int64($0.right)])
    }, decode: {
        guard case .list(let fields) = $0, fields.count == 2,
              case .int64(let left) = fields[0],
              case .int64(let right) = fields[1] else {
            throw RivetStateCodecError.typeMismatch(name: "pair", expected: "pair")
        }
        return Pair(left: left, right: right)
    })
    let store = RivetStateStore(client: StateRPC())
    let pair = Pair(left: 1, right: 2)
    store.apply(.init(name: key.name, value: try key.encode(pair)))
    #expect(try store.value(for: key) == pair)
}

@Test func primitiveAndComposedStateCodecs() throws {
    let enabled = RivetStateKey<Bool>.bool("enabled")
    #expect(try enabled.encode(false) == .bool(false))
    #expect(try enabled.decode(.bool(true)))
    #expect(throws: RivetStateCodecError.self) { try enabled.decode(.int64(1)) }
    let bytes = RivetStateKey<Data>.bytes("payload")
    let payload = Data([0, 255])
    #expect(try bytes.decode(bytes.encode(payload)) == payload)
    let any = RivetStateKey<RivetValue>.any("raw")
    #expect(try any.decode(.null) == .null)
    let key = RivetStateKey<Int64>.int64("numbers").list().optional()
    #expect(try key.encode(nil) == .null)
    #expect(try key.decode(.null) == nil)
    #expect(try key.decode(.list([])) == [])
    #expect(try key.decode(key.encode([Int64.min, Int64.max])) == [Int64.min, Int64.max])
    #expect(throws: RivetStateCodecError.self) { try key.decode(.bool(false)) }
    #expect(throws: RivetStateCodecError.self) { try key.decode(.list([.string("bad")])) }
}

@MainActor @Test func optionalStateDistinguishesUnloadedFromLoadedNull() throws {
    let store = RivetStateStore(client: StateRPC())
    let key = RivetStateKey<String>.string("selection").optional()
    let unloaded = try store.value(for: key)
    if case .none = unloaded {} else { Issue.record("expected unloaded state") }
    store.apply(.init(name: "selection", value: .null))
    let loaded = try store.value(for: key)
    if case .some(.none) = loaded {} else { Issue.record("expected loaded null") }
    store.apply(.init(name: "selection", value: .string("")))
    let selected = try store.value(for: key)
    if case .some(.some("")) = selected {} else { Issue.record("expected loaded empty string") }
}

@MainActor @Test func stateActivitySurvivesEventsAndOlderCompletions() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    #expect(store.activity(for: "count") == nil)
    let read = Task { try await store.refresh("count") }
    await rpc.waitForCall()
    #expect(store.activity(for: "count") == .refreshing)
    let write = Task { try await store.set("count", value: .int64(8)) }
    await rpc.waitForCall(2)
    #expect(store.activity(for: "count") == .writing)
    await rpc.reply(.int64(1))
    _ = try await read.value
    #expect(store.activity(for: "count") == .writing)
    store.apply(.init(name: "count", value: .int64(7)))
    #expect(store.activity(for: "count") == .writing)
    await rpc.reply(.int64(8))
    _ = try await write.value
    #expect(store.activity(for: "count") == nil)
    #expect(store.value(for: "count") == .int64(7))
}

@MainActor @Test func stateActivityResetDoesNotRetireNewOperation() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let old = Task { try await store.refresh("count") }
    await rpc.waitForCall()
    store.reset()
    #expect(store.activities.isEmpty)
    let newer = Task { try await store.refresh("count") }
    await rpc.waitForCall(2)
    await rpc.reply(.int64(1))
    _ = try await old.value
    #expect(store.activity(for: "count") == .refreshing)
    await rpc.fail()
    do {
        _ = try await newer.value
        Issue.record("expected backend failure")
    } catch StateRPCError.rejected {}
    #expect(store.activities.isEmpty)
    #expect(store.values.isEmpty)
}

@MainActor @Test func stateEditorPreservesEditsMadeDuringSubmission() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let editor = RivetStateEditor(store: store, key: .int64("count"), initialValue: 1)
    editor.binding.wrappedValue = 10
    #expect(editor.isDirty)
    let submission = Task { try await editor.submit() }
    await rpc.waitForCall()
    #expect(editor.isSubmitting)
    editor.edit(20)
    do {
        _ = try await editor.submit()
        Issue.record("concurrent submission accepted")
    } catch RivetStateEditorError.alreadySubmitting {}
    await rpc.reply(.int64(8))
    #expect(try await submission.value == 8)
    #expect(editor.baseline == 8)
    #expect(editor.draft == 20)
    #expect(editor.isDirty)
    #expect(!editor.isSubmitting)
    editor.discard()
    #expect(editor.draft == 8)
    #expect(!editor.isDirty)
}

@MainActor @Test func stateEditorSyncAndFailedWritePreserveDraft() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let editor = RivetStateEditor(store: store, key: .string("title"), initialValue: "initial")
    store.apply(.init(name: "title", value: .string("remote")))
    #expect(try editor.synchronize())
    #expect(editor.draft == "remote")
    editor.edit("local")
    store.apply(.init(name: "title", value: .string("new remote")))
    #expect(try editor.synchronize())
    #expect(editor.baseline == "new remote")
    #expect(editor.draft == "local")
    let submission = Task { try await editor.submit() }
    await rpc.waitForCall()
    await rpc.fail()
    do {
        _ = try await submission.value
        Issue.record("expected rejection")
    } catch StateRPCError.rejected {}
    #expect(editor.draft == "local")
    #expect(editor.isDirty)
    #expect(!editor.isSubmitting)
    #expect(try editor.synchronize(discardEdits: true))
    #expect(editor.draft == "new remote")
}

@MainActor
private func awaitRelayCondition(_ condition: () -> Bool) async throws {
    let clock = ContinuousClock()
    let deadline = clock.now.advanced(by: .seconds(5))
    while !condition() {
        guard clock.now < deadline else { throw RelayTestError.deadline }
        try await clock.sleep(for: .milliseconds(5))
    }
}

private enum RelayTestError: Error { case deadline }

@MainActor @Test func relayPreservesSerialTransportOrder() async throws {
    let store = RivetStateStore(client: StateRPC())
    let relay = RivetStateEventRelay(store: store, capacity: 16) {
        Issue.record("unexpected overflow")
    }
    defer { relay.close() }
    let accepted = await Task.detached {
        var accepted = true
        for value in 0..<10 {
            if !relay.receive(eventName: "$state", value: .list([.string("count"), .int64(Int64(value))])) {
                accepted = false
            }
        }
        return accepted
    }.value
    #expect(accepted)
    try await awaitRelayCondition { store.value(for: "count") == .int64(9) }
    #expect(!relay.receive(eventName: "other", value: .null))
    #expect(!relay.receive(eventName: "$state", value: .list([.string("count")])))
}

@MainActor @Test func relayOverflowRejectsPartialBatchAndNotifiesOnce() async throws {
    let store = RivetStateStore(client: StateRPC())
    var notifications = 0
    let relay = RivetStateEventRelay(store: store, capacity: 2) {
        notifications += 1
    }
    defer { relay.close() }
    // No suspension before overflow: the scheduled main-actor drain cannot
    // run until all assertions on this batch have been made.
    #expect(relay.receive(eventName: "$state", value: .list([.string("count"), .int64(1)])))
    #expect(relay.receive(eventName: "$state", value: .list([.string("count"), .int64(2)])))
    #expect(!relay.receive(eventName: "$state", value: .list([.string("count"), .int64(3)])))
    #expect(!relay.receive(eventName: "$state", value: .list([.string("count"), .int64(4)])))
    try await awaitRelayCondition { notifications == 1 }
    #expect(store.values.isEmpty)
    #expect(!relay.receive(eventName: "$state", value: .list([.string("count"), .int64(5)])))
    #expect(notifications == 1)
}

@MainActor @Test func closedRelayCannotUpdateReplacementSession() async throws {
    let store = RivetStateStore(client: StateRPC())
    let old = RivetStateEventRelay(store: store) {
        Issue.record("unexpected old relay overflow")
    }
    #expect(old.receive(eventName: "$state", value: .list([.string("old"), .int64(1)])))
    old.close()
    old.close()
    store.reset()
    #expect(!old.receive(eventName: "$state", value: .list([.string("old"), .int64(2)])))
    let fresh = RivetStateEventRelay(store: store) {
        Issue.record("unexpected new relay overflow")
    }
    defer { fresh.close() }
    #expect(fresh.receive(eventName: "$state", value: .list([.string("new"), .int64(3)])))
    try await awaitRelayCondition { store.value(for: "new") == .int64(3) }
    #expect(store.value(for: "old") == nil)
}

@MainActor @Test func relayAndEditorIntegrateWithTypedStateProjection() async throws {
    let rpc = StateRPC()
    let store = RivetStateStore(client: rpc)
    let relay = RivetStateEventRelay(store: store) {
        Issue.record("unexpected overflow")
    }
    defer { relay.close() }
    let key = RivetStateKey<Int64>.int64("counter")
    let editor = RivetStateEditor(store: store, key: key, initialValue: 0)

    #expect(relay.receive(eventName: "$state", value: .list([.string("counter"), .int64(1)])))
    try await awaitRelayCondition { store.value(for: "counter") == .int64(1) }
    #expect(try editor.synchronize())
    #expect(editor.draft == 1)

    editor.binding.wrappedValue = 5
    let submission = Task { try await editor.submit() }
    await rpc.waitForCall()
    #expect(store.activity(for: "counter") == .writing)
    #expect(relay.receive(eventName: "$state", value: .list([.string("counter"), .int64(4)])))
    try await awaitRelayCondition { store.value(for: "counter") == .int64(4) }
    await rpc.reply(.int64(3))
    #expect(try await submission.value == 3)
    #expect(editor.baseline == 4)
    #expect(editor.draft == 4)
    #expect(!editor.isDirty)
    #expect(store.activities.isEmpty)

    relay.close()
    store.reset()
    #expect(!relay.receive(eventName: "$state", value: .list([.string("counter"), .int64(99)])))
    #expect(store.values.isEmpty)
}
