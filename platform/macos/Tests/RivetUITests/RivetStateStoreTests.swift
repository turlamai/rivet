import Testing
import RivetRuntime
@testable import RivetUI

private actor StateRPC: RivetRPCClient {
    private var calls: [CheckedContinuation<RivetValue, Error>] = []
    private var observers: [CheckedContinuation<Void, Never>] = []
    func call(_ name: String, arguments: [RivetValue]) async throws -> RivetValue {
        try await withCheckedThrowingContinuation { continuation in
            calls.append(continuation)
            let ready = observers
            observers.removeAll()
            for observer in ready { observer.resume() }
        }
    }
    func waitForCall() async {
        if !calls.isEmpty { return }
        await withCheckedContinuation { observers.append($0) }
    }
    func reply(_ value: RivetValue) {
        calls.removeFirst().resume(returning: value)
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
