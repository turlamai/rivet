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
