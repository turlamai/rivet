import Foundation
import RivetRuntime

/// Bridges a serial transport callback to the main actor without launching
/// one independent task per event. Create one relay per host session.
public final class RivetStateEventRelay: @unchecked Sendable {
    private let lock = NSLock()
    private let capacity: Int
    private let deliver: @MainActor @Sendable (RivetStateChange) -> Void
    private let overflow: @MainActor @Sendable () -> Void
    private var queued: [RivetStateChange] = []
    private var scheduled = false
    private var closed = false
    private var lost = false

    @MainActor
    public init(
        store: RivetStateStore,
        capacity: Int = 256,
        onOverflow: @escaping @MainActor @Sendable () -> Void
    ) {
        precondition(capacity > 0)
        self.capacity = capacity
        self.deliver = { [weak store] change in store?.apply(change) }
        self.overflow = onOverflow
    }

    /// Returns false for unrelated/malformed events or a closed relay.
    /// Overflow invalidates the stream; the host must reconnect or refresh
    /// through a new relay instead of silently accepting a partial stream.
    @discardableResult
    public func receive(eventName: String, value: RivetValue) -> Bool {
        guard let change = RivetClient.stateChange(eventName: eventName, value: value) else {
            return false
        }
        lock.lock()
        guard !closed, !lost else { lock.unlock(); return false }
        if queued.count == capacity {
            queued.removeAll()
            lost = true
        } else {
            queued.append(change)
        }
        let shouldSchedule = !scheduled
        scheduled = true
        lock.unlock()
        if shouldSchedule {
            Task { @MainActor [weak self] in self?.drain() }
        }
        return true
    }

    /// Call on the main actor before resetting/replacing the store. No
    /// subsequent queued event can update it after close returns.
    @MainActor
    public func close() {
        lock.lock()
        closed = true
        queued.removeAll()
        lock.unlock()
    }

    private func takeBatch() -> (changes: [RivetStateChange], overflow: Bool) {
        lock.lock()
        defer { lock.unlock() }
        scheduled = false
        guard !closed else { return ([], false) }
        let batch = queued
        queued.removeAll()
        return (batch, lost)
    }

    @MainActor
    private func drain() {
        let batch = takeBatch()
        if batch.overflow {
            close()
            overflow()
            return
        }
        for change in batch.changes {
            lock.lock()
            let valid = !closed && !lost
            lock.unlock()
            guard valid else { return }
            deliver(change)
        }
    }
}
